// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* ui.c — wires reactive flush, node, layout, and paint passes together */
#include "../platform/platform.h"
#include "ui.h"
#include "node.h"
#include "motion.h"
#include "layout.h"
#include "paint.h"
#include "widget.h"
#include "webview.h"
#include "text_input.h"
#include "css.h"
#include "title_bar.h"
#include "menu_storage.h"
#include "font.h"
#include "../platform/window.h"

#include <string.h>

/* Saved geometry for incremental layout invalidation. */
typedef struct {
    float x, y, w, h, cw, ch;
    bool scrollbar_x_visible;
    bool scrollbar_y_visible;
} NodeRect;

/* Scale every already-resolved pixel field in a descriptor.  `font_size` is
   intentionally author-space: paint/layout use ui_scale when selecting the
   atlas tier, so scaling it here would double-count zoom. */
static void rescale_desc(Ca_NodeDesc *d, float ratio)
{
    if (!d) return;
    if (!d->width_pct  && d->width  > 0.0f) d->width  *= ratio;
    if (!d->height_pct && d->height > 0.0f) d->height *= ratio;
    if (d->min_w   > 0.0f) d->min_w   *= ratio;
    if (d->max_w   > 0.0f) d->max_w   *= ratio;
    if (d->min_h   > 0.0f) d->min_h   *= ratio;
    if (d->max_h   > 0.0f) d->max_h   *= ratio;
    d->padding_top    *= ratio;
    d->padding_right  *= ratio;
    d->padding_bottom *= ratio;
    d->padding_left   *= ratio;
    d->margin_top     *= ratio;
    d->margin_right   *= ratio;
    d->margin_bottom  *= ratio;
    d->margin_left    *= ratio;
    d->gap            *= ratio;
    d->row_gap        *= ratio;
    d->column_gap     *= ratio;
    d->flex_basis     *= ratio;
    d->line_height    *= ratio;
    d->letter_spacing *= ratio;
    d->word_spacing   *= ratio;
    d->corner_radius  *= ratio;
    d->border_radius_tl *= ratio;
    d->border_radius_tr *= ratio;
    d->border_radius_br *= ratio;
    d->border_radius_bl *= ratio;
    if (!(d->position_percent & 1u)) d->pos_x      *= ratio;
    if (!(d->position_percent & 2u)) d->pos_right  *= ratio;
    if (!(d->position_percent & 4u)) d->pos_y      *= ratio;
    if (!(d->position_percent & 8u)) d->pos_bottom *= ratio;
    d->translate_x    *= ratio;
    d->translate_y    *= ratio;
    d->outline_width  *= ratio;
    d->outline_offset *= ratio;
    d->border_width   *= ratio;
    d->border_top_w   *= ratio;
    d->border_right_w *= ratio;
    d->border_bottom_w *= ratio;
    d->border_left_w  *= ratio;
    d->shadow_offset_x *= ratio;
    d->shadow_offset_y *= ratio;
    d->shadow_blur    *= ratio;
    d->backdrop_blur  *= ratio;
    d->glow_radius    *= ratio;
    d->scrollbar_width *= ratio;
    d->scrollbar_radius *= ratio;
    d->scrollbar_track_border_width *= ratio;
    d->scrollbar_thumb_border_width *= ratio;
}

/* Recursively rescale all resolved dimension values in a node subtree by
   `ratio`, so static nodes (built once, never reconciled) pick up a new
   ui_scale. */
static void rescale_nodes(Ca_Node *node, float ratio)
{
    if (!node || !node->in_use) return;
    rescale_desc(&node->desc, ratio);
    if (node->has_base_desc)
        rescale_desc(&node->base_desc, ratio);
    if (node->widget_type == CA_WIDGET_SPLITTER && node->widget) {
        Ca_Splitter *sp = node->widget;
        if (sp->ui_scale > 0.0f && sp->ui_scale != node->window->ui_scale) {
            float split_ratio = node->window->ui_scale / sp->ui_scale;
            sp->bar_size *= split_ratio;
            sp->fixed_px *= split_ratio;
            sp->ui_scale = node->window->ui_scale;
        }
    }
    node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
    for (uint32_t ci = 0; ci < node->child_count; ci++)
        rescale_nodes(node->children[ci], ratio);
}

/* Switching ui_scale and rescaling the tree in one step keeps every node
   resolved at the current ui_scale. If the two were separated, nodes built or
   restyled in between would already use the new scale and be scaled twice. */
void ca_ui_commit_scale(Ca_Window *win)
{
    if (!win || win->pending_ui_scale <= 0.0f) return;
    const float old_scale = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    const float scale = win->pending_ui_scale;
    win->pending_ui_scale = 0.0f;
    win->ui_scale = scale;
    if (scale == old_scale) return;

    win->titlebar_needs_rebuild = true;
    if (win->content_root) rescale_nodes(win->content_root, scale / old_scale);

    /* Recompute status bar height from the stored raw (unscaled) height. */
    if (win->status_bar_node && win->status_bar_raw_height > 0.0f) {
        win->status_bar_height = win->status_bar_raw_height * scale;
        win->status_bar_node->desc.height = win->status_bar_height;
        win->status_bar_node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
        win->statusbar_needs_rebuild = true;
    }
    if (win->root) win->root->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
}

void ca_ui_init(Ca_Instance *inst)
{
    (void)inst;
}

void ca_ui_shutdown(Ca_Instance *inst)
{
    (void)inst;
}

/** Initializes all CPU-side UI state for one window. */
bool ca_ui_window_init(Ca_Window *win)
{
    if (!ca_dyn_array_init(&win->geometry_snapshot, sizeof(NodeRect)) ||
        !ca_node_system_init(win)) {
        ca_dyn_array_destroy(&win->geometry_snapshot);
        return false;
    }
    ca_title_bar_init(win);
    return true;
}

void ca_ui_window_shutdown(Ca_Window *win)
{
    ca_drag_preview_clear(win);
    ca_menu_storage_destroy(&win->titlebar_menu_storage,
                            &win->titlebar_menus);
    ca_node_system_shutdown(win);
    ca_dyn_array_destroy(&win->geometry_snapshot);
}

/* Snapshot geometry before layout, run layout, then invalidate only
   nodes whose position, size, or content size actually changed.
   Returns true if any node was invalidated (paint pass needed). */
static void mark_subtree_content_dirty(Ca_Node *node);

static bool layout_and_invalidate(Ca_Window *win)
{
    size_t node_slots = ca_pool_slot_count(&win->node_pool);
    if (!ca_dyn_array_resize(&win->geometry_snapshot, node_slots)) {
        ca_layout_pass(win);
        mark_subtree_content_dirty(win->root);
        return true;
    }
    NodeRect *prev = win->geometry_snapshot.data;

    for (size_t j = 0; j < node_slots; ++j) {
        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, j);
        if (n->in_use)
            prev[j] = (NodeRect){ n->x, n->y, n->w, n->h,
                                  n->content_w, n->content_h,
                                  n->scrollbar_x_visible,
                                  n->scrollbar_y_visible };
    }

    ca_node_propagate_layout(win);
    ca_layout_pass(win);

    bool any_dirty = false;
    for (size_t j = 0; j < node_slots; ++j) {
        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, j);
        if (!n->in_use) continue;
        n->dirty &= ~(CA_DIRTY_LAYOUT | CA_DIRTY_CHILDREN);

        if (n->x != prev[j].x  || n->y  != prev[j].y  ||
            n->w != prev[j].w  || n->h  != prev[j].h  ||
            n->content_w != prev[j].cw ||
            n->content_h != prev[j].ch ||
            n->scrollbar_x_visible != prev[j].scrollbar_x_visible ||
            n->scrollbar_y_visible != prev[j].scrollbar_y_visible)
        {
            n->dirty |= CA_DIRTY_CONTENT;
            n->cache_count      = 0;
            n->cache_post_count = 0;
            if (n->desc.overflow_x >= 1 || n->desc.overflow_y >= 1) {
                for (uint32_t i = 0; i < n->child_count; ++i)
                    mark_subtree_content_dirty(n->children[i]);
            }
            any_dirty = true;
        }
    }

    return any_dirty;
}

static void mark_subtree_content_dirty(Ca_Node *node)
{
    if (!node || !node->in_use) return;
    node->dirty |= CA_DIRTY_CONTENT;
    node->cache_count = 0;
    node->cache_post_count = 0;
    for (uint32_t i = 0; i < node->child_count; ++i)
        mark_subtree_content_dirty(node->children[i]);
}

/* Scan the window's node pool for pending layout/content dirty work and run
   a layout pass if any node needs one. Called after each stage that can
   dirty nodes (input, on_frame_fn, titlebar/statusbar rebuild) — each call
   observes a genuinely different point in time (dirty flags set by the
   stage that just ran), so this is not a redundant repeat of the same
   check; only the scan loop itself was previously duplicated per call site.

   win          Window to scan.
   any_content  In/out — set to true if any node has CA_DIRTY_CONTENT,
                either already or as a result of the layout pass. */
static void rescan_and_layout_if_dirty(Ca_Window *win, bool *any_content)
{
    bool needs_layout = false;
    for (uint32_t j = 0; j < ca_pool_slot_count(&win->node_pool); ++j) {
        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, j);
        if (!n->in_use) continue;
        if (n->dirty & (CA_DIRTY_LAYOUT | CA_DIRTY_CHILDREN)) needs_layout = true;
        if (n->dirty & CA_DIRTY_CONTENT) *any_content = true;
    }
    if (needs_layout && layout_and_invalidate(win))
        *any_content = true;
}

void ca_ui_update(Ca_Instance *inst)
{
    ca_profile_begin(inst, "Platform UI Font");
    if (inst && inst->font)
        ca_font_begin_frame(inst->font);
    ca_profile_end(inst, "Platform UI Font");

    /* Builder rebuilds happen during ca_reactive_flush (called by
       ca_instance_tick before this function) so the new tree is already
       in place by the time we run layout. */
    for (size_t i = 0; i < ca_pool_slot_count(&inst->windows); ++i) {
        Ca_Window *win = CA_POOL_AT(inst->windows, Ca_Window, i);
        if (!win->in_use || !win->root || ca_pool_slot_count(&win->node_pool) == 0) continue;

        /* 1. Scale change requested during a drag — applied on the first
              frame after the drag ends. */
        if (!win->drag_node) ca_ui_commit_scale(win);

        /* 2. Transition tick — update animated properties, mark dirty */
        ca_profile_begin(inst, "Platform UI Transitions");
        double now = ca_platform_time();
        bool any_transitions = false;
        uint32_t trans_count = 0;
        for (uint32_t j = 0; j < ca_pool_slot_count(&win->node_pool); ++j) {
            Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, j);
            if (!n->in_use) continue;
            bool layout_affected = false;
            if (ca_motion_tick(n, now, &layout_affected)) {
                any_transitions = true;
                n->dirty |= CA_DIRTY_CONTENT;
                if (layout_affected) n->dirty |= CA_DIRTY_LAYOUT;
                trans_count++;
            }
        }
        ca_motion_window_tick(win, now);
        if (ca_tabbar_tick(win, now)) any_transitions = true;
        win->dbg_transition_count = trans_count;
        ca_profile_end(inst, "Platform UI Transitions");

        ca_text_input_blink(win);

        /* 3. Check what kind of work this window needs */
        bool any_layout  = false;
        bool any_content = false;
        win->dbg_layout_count = 0;

        for (uint32_t j = 0; j < ca_pool_slot_count(&win->node_pool); ++j) {
            Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, j);
            if (!n->in_use) continue;
            if (n->dirty & (CA_DIRTY_LAYOUT | CA_DIRTY_CHILDREN)) any_layout  = true;
            if (n->dirty & CA_DIRTY_CONTENT)                       any_content = true;
        }

        /* 4. Layout pass — recompute rects, only dirty moved nodes */
        if (any_layout) {
            ca_profile_begin(inst, "Platform UI Layout");
            win->dbg_layout_count = 1;
            if (layout_and_invalidate(win))
                any_content = true;
            ca_profile_end(inst, "Platform UI Layout");
        }
        ca_window_sync_size_signals(win);

        /* 5. Resize pass — handle edge/corner drag for undecorated windows.
              Must run before input pass so that a resize drag suppresses
              normal widget hit-testing on the same click. */
        ca_platform_window_resize_pass(win);

        bool titlebar_dragging = false;
        if (!win->resize_active)
            titlebar_dragging = ca_platform_titlebar_drag_pass(win);

        /* 6. Input pass — hit-test buttons and fire click callbacks.
              Run BEFORE paint so that input-driven dirty flags are
              picked up in the same frame's paint pass.
              Skip while a resize or title-bar drag is active so those
              clicks don't also trigger widgets underneath.  */
        Ca_Node *prev_hovered = win->hovered_node;
        Ca_Node *prev_focused = win->focused_node;
        Ca_Node *prev_drag    = win->drag_node;
        ca_profile_begin(inst, "Platform UI Input");
        if (!win->resize_active && !titlebar_dragging)
            ca_widget_input_pass(win);

        /* Mark interactive state changes so paint catches them.
           Any CSS rule may use :hover / :focus / :focus-within / :active
           on any element, so the safe rule is: when hovered_node /
           focused_node / drag_node changes, walk the OLD and NEW ancestor
           chains and (a) re-resolve CSS in-place for every node along
           them via ca_widget_reapply_css, and (b) the reapply call
           internally sets CA_DIRTY_CONTENT / CA_DIRTY_LAYOUT only when
           the resolved desc actually changed.

           Why (a) is required:
             paint_node_content reads node->desc.background directly — it
             does NOT re-resolve CSS. The :hover / :focus / :active values
             are baked into node->desc by apply_css at widget creation
             time. For panels built with immediate-mode rebuild
             (ca_reconcile_begin every frame inside on_frame_fn), apply_css
             re-runs each frame and pseudo-state changes propagate. For
             panels built with ca_div_set_builder, the builder effect
             only re-runs when its tracked signals change. Without
             ca_widget_reapply_css here, apply_css never re-runs when only
             the hover/focus state changes, so pseudo-state CSS rules
             (e.g. :hover) appear stuck.

             ca_widget_reapply_css resets node->desc from the saved
             base_desc, re-runs ca_style_resolve + ca_style_apply_to_node,
             then diffs to set dirty flags — no subtree rebuild, no node
             allocation. Chains are short (≤ widget tree depth, typically
             5–10), so this is cheap and only repaints nodes whose CSS
             actually changed. */
        if (win->hovered_node != prev_hovered) {
            for (Ca_Node *n = prev_hovered; n; n = n->parent)
                ca_widget_reapply_css(n);
            for (Ca_Node *n = win->hovered_node; n; n = n->parent)
                ca_widget_reapply_css(n);
        }
        if (win->focused_node != prev_focused) {
            /* :focus is exact-match, :focus-within walks ancestors. */
            for (Ca_Node *n = prev_focused; n; n = n->parent)
                ca_widget_reapply_css(n);
            for (Ca_Node *n = win->focused_node; n; n = n->parent)
                ca_widget_reapply_css(n);
        }
        if (win->drag_node != prev_drag) {
            /* :active matches drag_node and its ancestors. */
            for (Ca_Node *n = prev_drag; n; n = n->parent)
                ca_widget_reapply_css(n);
            for (Ca_Node *n = win->drag_node; n; n = n->parent)
                ca_widget_reapply_css(n);
        }
        ca_profile_end(inst, "Platform UI Input");

        /* Re-scan for content dirty after input (widget state changes may
           have dirtied nodes that weren't dirty before).
           Also check for new layout dirty — click callbacks can change
           widget visibility (hidden), which requires a layout reflow
           before the paint pass runs. */
        rescan_and_layout_if_dirty(win, &any_content);

        /* Per-frame user callback — runs after input pass (scroll_y is
           updated) and before paint so any label changes are painted
           in the same frame.  Build context is activated so that
           widget creation (ca_div_clear + rebuild) works. */
        if (win->on_frame_fn) {
            ca_profile_begin(inst, "Platform UI Callback");
            ca_widget_ctx_enter(win);
            win->on_frame_fn(win->on_frame_data);
            ca_widget_ctx_leave();
            ca_profile_end(inst, "Platform UI Callback");

            /* The callback may have dirtied nodes (label text, hidden, etc.)
               or triggered a layout change.  Re-scan so the paint pass below
               picks them up in the same frame. */
            rescan_and_layout_if_dirty(win, &any_content);
        }

        /* Title bar rebuild — runs after on_frame_fn so any menu changes
           from the frame callback are reflected in the same frame.        */
        if (win->titlebar_needs_rebuild) {
            ca_widget_ctx_enter(win);
            ca_title_bar_rebuild(win);
            ca_widget_ctx_leave();
            win->titlebar_needs_rebuild = false;
            rescan_and_layout_if_dirty(win, &any_content);
        }

        /* Status bar rebuild — same pattern as title bar. */
        if (win->statusbar_needs_rebuild) {
            ca_widget_ctx_enter(win);
            ca_status_bar_rebuild(win);
            ca_widget_ctx_leave();
            win->statusbar_needs_rebuild = false;
            rescan_and_layout_if_dirty(win, &any_content);
        }

        /* 6. Incremental paint pass — only dirty nodes are repainted;
              clean nodes reuse cached draw commands.
              The one-shot dbg_force_repaint flag forces a single paint pass
              when the debug overlay is toggled (so the panel appears/disappears). */

        /* Guard: if the cache pool is more than 75 % full, compact it
           so that cache_commands() doesn't silently drop entries (which
           would make clean nodes invisible on subsequent frames).
           Compaction reclaims dead/orphaned slots WITHOUT marking any
           node dirty — only nodes that genuinely changed will repaint. */
        if (win->paint_cache_storage.capacity > 0 &&
            win->paint_cache_used >
                win->paint_cache_storage.capacity * 3u / 4u) {
            ca_paint_cache_compact(win);
        }

        if (any_content || win->dbg_force_repaint) {
            /* Count dirty nodes for debug display */
            if (win->debug_overlay) {
                uint32_t dc = 0;
                for (uint32_t j = 0; j < ca_pool_slot_count(&win->node_pool); ++j)
                    if (CA_POOL_AT(win->node_pool, Ca_Node, j)->in_use &&
                        (CA_POOL_AT(win->node_pool, Ca_Node, j)->dirty & CA_DIRTY_CONTENT))
                        dc++;
                win->dbg_dirty_count = dc;
            }
            ca_profile_begin(inst, "Platform UI Paint");
            ca_paint_pass(inst, win);
            ca_profile_end(inst, "Platform UI Paint");
            win->dbg_force_repaint = false;
            win->needs_render = true;
        } else {
            win->dbg_dirty_count = 0;
        }

        ca_webview_sync_window(win);

        /* 7. Request another tick for active transitions so we don't stall
              waiting for events while animations are running.  */
        if (any_transitions)
            ca_instance_wake();
    }
}

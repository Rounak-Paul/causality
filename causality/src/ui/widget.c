// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* widget.c — HTML-like declarative UI elements
 *
 * Every element can nest children, just like HTML.
 * An implicit parent stack tracks hierarchy automatically.
 *
 *     ca_ui_begin(window, &(Ca_DivDesc){ ... });
 *       ca_text(&(Ca_TextDesc){ .text = "Hello" });
 *       ca_btn_begin(&(Ca_BtnDesc){ .on_click = fn });
 *         ca_text(&(Ca_TextDesc){ .text = "Click me" });
 *       ca_btn_end();
 *       ca_list_begin(NULL);
 *         ca_li_begin(NULL);
 *           ca_text(&(Ca_TextDesc){ .text = "Item 1" });
 *         ca_li_end();
 *       ca_list_end();
 *     ca_ui_end();
 */
#include "../platform/platform.h"
#include "widget.h"
#include "node.h"
#include "motion.h"
#include "style.h"
#include "font.h"
#include "scrollbar.h"
#include "menu_storage.h"
#include "../../include/ca_reactive.h"
#include "viewport.h"
#include "webview.h"
#include "../platform/window.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>


/* Scroll distance of one wheel notch, in author pixels (scaled by ui_scale). */

static float glyph_adv(Ca_FontTier *tier, uint32_t cp,
                       float cs, float desired_size)
{
    Ca_FontTier *glyph_tier = tier;
    Ca_Glyph *g = ca_font_glyph_from_tier(tier, cp, &glyph_tier);
    if (!g) return 0.0f;
    float cs_eff = ca_font_glyph_cs_eff(glyph_tier, desired_size, cs);
    return g->xadvance / cs_eff;
}

/* Measure the pixel width of a text string using the instance font.
   Returns 0 if no font is available. */
static float measure_text_px(Ca_Window *win, const char *text)
{
    if (!text || text[0] == '\0') return 0.0f;
    Ca_Font *font = win->instance->font;
    if (!font) return 0.0f;
    float ui_s = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    float cs   = font->content_scale / ui_s;
    Ca_FontTier *tier = ca_font_tier(font, font->default_size * ui_s);
    float w = 0.0f;
    const char *p = text;
    while (*p) {
        uint32_t cp = ca_utf8_decode(&p);
        w += glyph_adv(tier, cp, cs, font->default_size);
    }
    return w;
}

/* Public variant of measure_text_px: same logic but lets the caller
   pick the font size, so widget code that renders text at a non-default
   point size (e.g. a 12 px editor buffer when the UI default is 14) can
   still get an accurate pixel width.

   Icons and text use the same dynamic font page, so each glyph computes its
   advance from the tier that actually supplied it. */
float ca_measure_text_px(Ca_Window *win, const char *text, float font_size)
{
    if (!win || !text || text[0] == '\0') return 0.0f;
    Ca_Font *font = win->instance->font;
    if (!font) return 0.0f;
    float ui_s = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    float cs   = font->content_scale / ui_s;
    float desired = font_size > 0.0f ? font_size : font->default_size;
    Ca_FontTier *tier = ca_font_tier(font, desired * ui_s);
    float w = 0.0f;
    const char *p = text;
    while (*p) {
        uint32_t cp = ca_utf8_decode(&p);
        w += glyph_adv(tier, cp, cs, desired);
    }
    return w;
}

bool ca_button_get_click_pos(const Ca_Button *button,
                             float *out_x, float *out_y)
{
    if (!button || !button->last_click_valid) return false;
    if (out_x) *out_x = button->last_click_x;
    if (out_y) *out_y = button->last_click_y;
    return true;
}

bool ca_font_line_metrics(Ca_Window *win, float font_size,
                          float *out_ascent, float *out_descent)
{
    if (!win) return false;
    Ca_Font *font = win->instance->font;
    if (!font) return false;
    float ui_s = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    float desired = font_size > 0.0f ? font_size : font->default_size;
    /* Select the best atlas tier for the visual size, return metrics in
       layout space (CSS px * ui_scale) so callers can use them directly
       as Ca_DivDesc positional values. */
    Ca_FontTier *tier = ca_font_tier(font, desired * ui_s);
    if (!tier) return false;
    float font_scale = desired / tier->logical_px;
    if (out_ascent)  *out_ascent  = tier->ascent  * font_scale * ui_s;
    if (out_descent) *out_descent = tier->descent * font_scale * ui_s;
    return true;
}

/* ============================================================
   INTERNAL — convert descriptors to Ca_NodeDesc (scaled)
   ============================================================ */

static Ca_Direction dir_from_int(int direction)
{
    return (direction == CA_VERTICAL) ? CA_DIR_COLUMN : CA_DIR_ROW;
}

/* Forward-declared; defined after g_ctx. */
static Ca_NodeDesc div_to_nd(const Ca_DivDesc *d);
static float s(float v);

/* ============================================================
   INTERNAL — pool allocators (label + button only)
   ============================================================ */

static Ca_Label *alloc_label(Ca_Window *win)
{
    return ca_pool_acquire(&win->label_pool);
}

static Ca_Button *alloc_button(Ca_Window *win)
{
    return ca_pool_acquire(&win->button_pool);
}

static Ca_TextInput *alloc_input(Ca_Window *win)
{
    return ca_pool_acquire(&win->input_pool);
}

#define ALLOC_POOL_FN(name, type, pool)        \
static type *alloc_##name(Ca_Window *win) {    \
    return ca_pool_acquire(&win->pool);        \
}
ALLOC_POOL_FN(checkbox,  Ca_Checkbox,  checkbox_pool)
ALLOC_POOL_FN(radio,     Ca_Radio,     radio_pool)
ALLOC_POOL_FN(slider,    Ca_Slider,    slider_pool)
ALLOC_POOL_FN(toggle,    Ca_Toggle,    toggle_pool)
ALLOC_POOL_FN(color_picker, Ca_ColorPicker, color_picker_pool)
ALLOC_POOL_FN(progress,  Ca_Progress,  progress_pool)
ALLOC_POOL_FN(select,    Ca_Select,    select_pool)
ALLOC_POOL_FN(tabbar,    Ca_TabBar,    tabbar_pool)
ALLOC_POOL_FN(treenode,  Ca_TreeNode,  treenode_pool)
ALLOC_POOL_FN(table,     Ca_Table,     table_pool)
ALLOC_POOL_FN(tooltip,   Ca_Tooltip,   tooltip_pool)
ALLOC_POOL_FN(ctxmenu,   Ca_CtxMenu,   ctxmenu_pool)
ALLOC_POOL_FN(modal,     Ca_Modal,     modal_pool)
ALLOC_POOL_FN(splitter,  Ca_Splitter,  splitter_pool)
ALLOC_POOL_FN(menubar,   Ca_MenuBar,   menubar_pool)

/* ============================================================
   INTERNAL — reactive field helpers

   Every widget that uses claim_child MUST update its stored value via these
   macros instead of bare assignments.  They compare the incoming value against
   whatever is already stored: if it changed AND the node was reused, they mark
   CA_DIRTY_CONTENT so the paint pass re-renders that node automatically.

   This is the single, consistent pattern used by every built-in widget.  When
   adding a new custom widget that calls claim_child, follow the same pattern.

   WIDGET_SET_TEXT  – for const char * / char-buffer text fields (uses strcmp)
   WIDGET_SET       – for scalar fields (bool, int, float, uint32_t …)
   ============================================================ */

/* Compare-write-dirty for a char-buffer text field. */
#define WIDGET_SET_TEXT(node, reused, buf, bufsize, new_text)                  \
    do {                                                                        \
        const char *_wt = (new_text) ? (new_text) : "";                        \
        if (!(reused) || strcmp((buf), _wt) != 0) {                            \
            snprintf((buf), (bufsize), "%s", _wt);                             \
            if (reused) {                                                       \
                (node)->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;           \
                if ((node)->parent)                                             \
                    (node)->parent->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT; \
            }                                                                   \
        }                                                                       \
    } while (0)

/* Compare-write-dirty for any scalar field. */
#define WIDGET_SET(node, reused, field, new_val)                               \
    do {                                                                        \
        if (!(reused) || (field) != (new_val)) {                               \
            (field) = (new_val);                                                \
            if (reused) (node)->dirty |= CA_DIRTY_CONTENT;                     \
        }                                                                       \
    } while (0)

/* ============================================================
   INTERNAL — node creation helpers
   ============================================================ */

/* Create a container node (used by div, span, ul, ol, li, btn_begin) */
static Ca_Node *add_container(Ca_Node *parent, const Ca_NodeDesc *nd)
{
    return ca_node_add(parent, nd);
}

/* Create a label under a parent node */
static Ca_Label *add_label(Ca_Window *win, Ca_Node *parent, const Ca_TextDesc *desc)
{
    Ca_Label *slot = alloc_label(win);
    if (!slot) return NULL;

    Ca_NodeDesc nd = {0};
    nd.width     = s(desc->width);
    nd.height    = s(desc->height);  /* 0 if not user-set; CSS or default fills later */
    nd.text_wrap = desc->wrap ? 1 : 0;

    Ca_Node *node = ca_node_add(parent, &nd);
    if (!node) return NULL;

    slot->node   = node;
    slot->in_use = true;
    slot->color  = desc->color;
    slot->inline_color = desc->color;
    node->widget_type = CA_WIDGET_LABEL;
    node->widget      = slot;
    if (desc->text)
        snprintf(slot->text, CA_LABEL_TEXT_MAX, "%s", desc->text);
    return slot;
}

/* Create a button under a parent node */
static Ca_Button *add_button(Ca_Window *win, Ca_Node *parent, const Ca_BtnDesc *desc)
{
    Ca_Button *slot = alloc_button(win);
    if (!slot) return NULL;

    Ca_NodeDesc nd   = {0};
    nd.width         = s(desc->width);   /* 0 if not user-set; CSS or default fills later */
    nd.height        = s(desc->height);
    nd.background    = desc->background;
    nd.corner_radius = s(desc->corner_radius);
    nd.padding_top   = s(desc->padding[0]);
    nd.padding_right = s(desc->padding[1]);
    nd.padding_bottom= s(desc->padding[2]);
    nd.padding_left  = s(desc->padding[3]);
    nd.gap           = s(desc->gap);
    nd.direction     = dir_from_int(desc->direction);

    Ca_Node *node = ca_node_add(parent, &nd);
    if (!node) return NULL;

    slot->node       = node;
    slot->in_use     = true;
    slot->text_color = desc->text_color;
    node->widget_type = CA_WIDGET_BUTTON;
    node->widget      = slot;
    if (desc->text)
        snprintf(slot->text, CA_BUTTON_TEXT_MAX, "%s", desc->text);
    if (desc->on_click) {
        slot->on_click   = desc->on_click;
        slot->click_data = desc->click_data;
    }
    return slot;
}

/* ============================================================
   IMPLICIT PARENT STACK — stores Ca_Node* directly
   ============================================================ */

typedef struct Ca_BuildFrame {
    Ca_Node *node;
    uint32_t child_cursor;
    bool reconcile;
} Ca_BuildFrame;

typedef struct Ca_BuildContext {
    Ca_Instance *instance;
    Ca_Window *window;
    Ca_DynArray frame_storage;
    Ca_BuildFrame *frames;
    char       next_key[CA_NODE_ID_MAX];
    char       consumed_key[CA_NODE_ID_MAX];
    int        depth;    /* index of top; -1 = empty */
    bool       active;
    bool       auto_ctx; /* true when ca_div_clear auto-entered the context */
} Ca_BuildContext;

static Ca_BuildContext g_ctx;

/** Resets a build context while retaining its demand-grown frame storage. */
static void ctx_reset(Ca_Window *window)
{
    Ca_DynArray storage = g_ctx.frame_storage;
    if (storage.element_size == 0)
        storage = (Ca_DynArray)CA_DYN_ARRAY_INIT(Ca_BuildFrame);
    else
        ca_dyn_array_clear(&storage);
    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.frame_storage = storage;
    g_ctx.frames = storage.data;
    g_ctx.instance = window ? window->instance : NULL;
    g_ctx.window = window;
    g_ctx.depth = -1;
    g_ctx.active = true;
}

/* Pending pre-CSS desc snapshot: set in claim_child/ca_ui_begin just before
   node->desc is overwritten with the (sparse, pre-CSS) new descriptor.
   Consumed inside apply_css to diff old CSS-resolved vs new CSS-resolved desc
   and set dirty flags only when something actually changed. */
static Ca_NodeDesc  s_pre_css_desc;
static Ca_Node     *s_pre_css_node;

/** Releases retained build state before its owning instance destroys windows. */
void ca_widget_ctx_release_instance(Ca_Instance *instance)
{
    if (!instance || g_ctx.instance != instance)
        return;
    ca_dyn_array_destroy(&g_ctx.frame_storage);
    memset(&g_ctx, 0, sizeof(g_ctx));
    memset(&s_pre_css_desc, 0, sizeof(s_pre_css_desc));
    s_pre_css_node = NULL;
}

static Ca_Node *ctx_top(void)
{
    assert(g_ctx.active && g_ctx.depth >= 0);
    return g_ctx.frames[g_ctx.depth].node;
}

static bool ctx_top_reconcile(void)
{
    return g_ctx.active && g_ctx.depth >= 0 &&
           g_ctx.frames[g_ctx.depth].reconcile;
}

static uint32_t *ctx_top_cursor(void)
{
    assert(g_ctx.active && g_ctx.depth >= 0);
    return &g_ctx.frames[g_ctx.depth].child_cursor;
}

/* Resolve the last emitted child; retained siblings beyond the build cursor are not current. */
static Ca_Node *ctx_attachment_target(bool parent_fallback)
{
    Ca_Node *parent = ctx_top();
    if (parent->widget_type == CA_WIDGET_TREENODE && parent->child_count)
        return parent->children[0];
    uint32_t emitted = *ctx_top_cursor();
    if (emitted && emitted <= parent->child_count)
        return parent->children[emitted - 1];
    return parent_fallback ? parent : NULL;
}

static void ctx_push(Ca_Node *node)
{
    Ca_BuildFrame frame = { .node = node };
    if (!ca_dyn_array_push(&g_ctx.frame_storage, &frame)) return;
    g_ctx.frames = g_ctx.frame_storage.data;
    g_ctx.depth = (int)g_ctx.frame_storage.count - 1;
}

static void ctx_push_mode(Ca_Node *node, bool reconcile)
{
    Ca_BuildFrame frame = { .node = node, .reconcile = reconcile };
    if (!ca_dyn_array_push(&g_ctx.frame_storage, &frame)) return;
    g_ctx.frames = g_ctx.frame_storage.data;
    g_ctx.depth = (int)g_ctx.frame_storage.count - 1;
}

static void ctx_pop(void)
{
    assert(g_ctx.depth >= 0);
    if (g_ctx.frames[g_ctx.depth].reconcile) {
        Ca_Node *node = g_ctx.frames[g_ctx.depth].node;
        ca_node_trim_children(node, g_ctx.frames[g_ctx.depth].child_cursor);
    }
    ca_dyn_array_pop(&g_ctx.frame_storage, NULL);
    g_ctx.frames = g_ctx.frame_storage.data;
    g_ctx.depth = (int)g_ctx.frame_storage.count - 1;
}

static const char *consume_next_key(void)
{
    if (!g_ctx.next_key[0]) return NULL;
    snprintf(g_ctx.consumed_key, sizeof(g_ctx.consumed_key), "%s",
             g_ctx.next_key);
    g_ctx.next_key[0] = '\0';
    return g_ctx.consumed_key;
}

static void reorder_child_to_cursor(Ca_Node *parent, uint32_t from, uint32_t to)
{
    if (from == to || from >= parent->child_count || to >= parent->child_count) return;
    Ca_Node *picked = parent->children[from];
    if (from > to) {
        for (uint32_t i = from; i > to; --i)
            parent->children[i] = parent->children[i - 1];
        parent->children[to] = picked;
    }
}

static bool node_key_eq(const Ca_Node *node, const char *key)
{
    if (!key || !key[0]) return false;
    return node->id[0] && strcmp(node->id, key) == 0;
}

static bool node_kind_match(const Ca_Node *node, uint8_t widget_type,
                            Ca_ElementType elem_type)
{
    if (widget_type != CA_WIDGET_NONE && node->widget_type != widget_type)
        return false;
    /* CA_ELEM_DIV == 0, so the old "!= 0" shortcut incorrectly skipped
       the elem_type check for divs, letting a SPLITTER node be claimed
       in place of a div when the split layout is replaced by a plain
       buffer area.  Always check elem_type — no caller uses 0 as a
       "don't care" sentinel. */
    if (node->elem_type != (uint8_t)elem_type)
        return false;
    return true;
}

/* Modal backdrop when the descriptor sets no overlay color. */
#define CA_MODAL_OVERLAY_DEFAULT 0x00000080u

static Ca_Node *claim_child(const Ca_NodeDesc *nd, uint8_t widget_type,
                            Ca_ElementType elem_type, const char *key,
                            bool *out_reused)
{
    Ca_Node *parent = ctx_top();
    uint32_t *cursor = ctx_top_cursor();
    uint32_t idx = *cursor;
    Ca_Node *node = NULL;
    *out_reused = false;

    if (!ctx_top_reconcile()) {
        node = ca_node_add(parent, nd);
        if (!node) return NULL;
        *cursor = (uint16_t)(*cursor + 1);
        return node;
    }

    if (idx < parent->child_count) {
        Ca_Node *cand = parent->children[idx];
        bool key_ok = key ? node_key_eq(cand, key) : !cand->id[0];
        if (key_ok && node_kind_match(cand, widget_type, elem_type))
            node = cand;
    }

    if (!node && key && key[0]) {
        for (uint32_t i = idx + 1; i < parent->child_count; ++i) {
            Ca_Node *cand = parent->children[i];
            if (!node_key_eq(cand, key)) continue;
            if (!node_kind_match(cand, widget_type, elem_type)) continue;
            reorder_child_to_cursor(parent, i, idx);
            node = parent->children[idx];
            break;
        }
    }

    if (node) {
        /* Snapshot the old CSS-resolved desc BEFORE overwriting with the sparse
           incoming nd.  apply_css will compare post-CSS nd against this snapshot
           and set dirty flags only when visuals or layout actually changed. */
        s_pre_css_desc = node->desc;
        s_pre_css_node = node;
        node->desc     = *nd;   /* bare assign – no dirty, CSS hasn't run yet */
        *out_reused = true;
    } else {
        node = ca_node_add(parent, nd);
        if (!node) return NULL;
        reorder_child_to_cursor(parent, parent->child_count - 1, idx);
    }

    *cursor = (uint16_t)(*cursor + 1);
    return node;
}

/* Scale a value by the window's UI scale factor */
static float s(float v) { return v * g_ctx.window->ui_scale; }

/* Scale every pixel-valued resolved CSS field for a target window. */
static void scale_resolved_style(Ca_ResolvedStyle *style, float scale)
{
    if (!style) return;
    if (!style->width_pct) style->width *= scale;
    if (!style->height_pct) style->height *= scale;
    if (!style->left_pct) style->left *= scale;
    if (!style->right_pct) style->right *= scale;
    if (!style->top_pct) style->top *= scale;
    if (!style->bottom_pct) style->bottom *= scale;
    style->min_width *= scale; style->max_width *= scale;
    style->min_height *= scale; style->max_height *= scale;
    for (size_t i = 0u; i < 4u; ++i) {
        style->padding[i] *= scale;
        style->margin[i] *= scale;
    }
    style->gap *= scale;
    style->row_gap *= scale;
    style->translate_x *= scale;
    style->translate_y *= scale;
    style->column_gap *= scale;
    style->border_radius *= scale;
    style->border_radius_tl *= scale;
    style->border_radius_tr *= scale;
    style->border_radius_br *= scale;
    style->border_radius_bl *= scale;
    style->border_width *= scale;
    style->border_top_w *= scale;
    style->border_right_w *= scale;
    style->border_bottom_w *= scale;
    style->border_left_w *= scale;
    style->outline_width *= scale;
    style->outline_offset *= scale;
    style->shadow_offset_x *= scale;
    style->shadow_offset_y *= scale;
    style->shadow_blur *= scale;
    style->backdrop_blur *= scale;
    style->glow_radius *= scale;
    /* font_size is intentionally left in author (CSS) space here — see the
       identical comment on rescale_desc() in ui.c. Every consumer of
       node->desc.font_size (layout.c's text measurement, paint.c's three
       glyph-drawing functions, and Sol's caret math in text_view.c) treats
       it as raw CSS px and multiplies by ui_scale itself when selecting the
       atlas tier (`desired_size * ui_s`). Scaling it here as well silently
       double-applies ui_scale for every text node, which is invisible at
       ui_scale==1.0 (the default) but at any other scale shifts the atlas
       tier selected for painting away from the tier the caret/measurement
       code assumes, producing a systematic (non-per-character-compounding)
       mismatch between where text is drawn and where the caret/selection/
       click-hit-test math thinks each character boundary is — e.g. the
       caret rendering partway through a glyph instead of at a cell edge. */
    style->line_height *= scale;
    style->letter_spacing *= scale;
    style->word_spacing *= scale;
    style->flex_basis *= scale;
    style->scrollbar_width *= scale;
    style->scrollbar_radius *= scale;
    style->scrollbar_track_border_width *= scale;
    style->scrollbar_thumb_border_width *= scale;
}

/* Store a resolved foreground color in widgets that own text paint state. */
static void apply_widget_text_color(Ca_Node *node, uint32_t color)
{
    if (!node) return;
    if (color != 0u && node->parent &&
        node->parent->widget_type == CA_WIDGET_MENUBAR) {
        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child && child->widget_type == CA_WIDGET_LABEL && child->widget)
                ((Ca_Label *)child->widget)->color = color;
        }
    }
    if (!node->widget) return;
    if (node->widget_type == CA_WIDGET_LABEL) {
        Ca_Label *lbl = (Ca_Label *)node->widget;
        lbl->color = lbl->inline_color ? lbl->inline_color : color;
        return;
    }
    if (node->widget_type == CA_WIDGET_TABBAR && node->elem_type == CA_ELEM_TAB) {
        Ca_TabBar *tb = (Ca_TabBar *)node->widget;
        for (int i = 0; i < tb->count; ++i)
            if (tb->tab_nodes[i] == node) {
                if (tb->text_colors[i] != color) node->dirty |= CA_DIRTY_CONTENT;
                tb->text_colors[i] = color;
                break;
            }
        return;
    }
    if (color == 0u) return;
    switch (node->widget_type) {
    case CA_WIDGET_BUTTON: ((Ca_Button *)node->widget)->text_color = color; break;
    case CA_WIDGET_TEXT_INPUT: ((Ca_TextInput *)node->widget)->text_color = color; break;
    case CA_WIDGET_CHECKBOX: ((Ca_Checkbox *)node->widget)->text_color = color; break;
    case CA_WIDGET_RADIO: ((Ca_Radio *)node->widget)->text_color = color; break;
    case CA_WIDGET_TREENODE: ((Ca_TreeNode *)node->widget)->text_color = color; break;
    case CA_WIDGET_PROGRESS: ((Ca_Progress *)node->widget)->bar_color = color; break;
    default: break;
    }
}

/* Resolve CSS styles and apply to a node descriptor + set node metadata.
   Inline (nonzero) descriptor values take precedence over CSS.

   inline_css: raw style="..." attribute text (NULL for widget types that
   never carry one through this bridge — see the two real call sites in
   ca_div_begin/ca_text vs. the ~18 widget call sites that pass NULL).
   Applied via ca_css_apply_inline AFTER the class/selector cascade, so it
   correctly wins per real CSS precedence, and is deliberately never
   folded into ca_style_resolve_layers' per-node cache (see that
   function's own doc comment) since it's unique per node, not shareable
   across every node with the same classes. */
static void apply_css(Ca_Node *node, Ca_NodeDesc *nd,
                      Ca_ElementType elem_type, const char *classes,
                      const char *id, uint32_t *out_color,
                      const char *inline_css)
{
    node->elem_type = (uint8_t)elem_type;
    if (classes)
        snprintf(node->classes, CA_NODE_CLASS_MAX, "%s", classes);
    else
        node->classes[0] = '\0';
    if (id)
        snprintf(node->id, CA_NODE_ID_MAX, "%s", id);
    else
        node->id[0] = '\0';

    /* Snapshot the fully-formed sparse pre-CSS desc.  Widgets routinely
       mutate node->desc between claim_child and this call (setting
       hidden / disabled / position / etc.), so this is the only place
       where we know the COMPLETE pre-CSS desc.  ca_widget_reapply_css
       uses this snapshot to re-resolve CSS in-place on pseudo-state
       changes without losing those widget-specific writes. */
    node->base_desc     = *nd;
    node->has_base_desc = true;

    Ca_Instance *instance = g_ctx.window->instance;
    bool have_sheet = instance->system_stylesheet || instance->stylesheet;
    if (!have_sheet && !inline_css) return;

    Ca_ResolvedStyle rs = {0};
    if (have_sheet)
        ca_style_resolve_layers(instance->system_stylesheet, instance->stylesheet,
                                node, elem_type, node->classes, &rs);
    if (inline_css)
        ca_css_apply_inline(inline_css, &rs);

    scale_resolved_style(&rs, g_ctx.window->ui_scale);

    ca_style_apply_to_node(&rs, nd, out_color);
    apply_widget_text_color(node, out_color ? *out_color : 0u);

    /* Store transition config on the node */
    ca_motion_store(node, &rs);

    /* Post-CSS dirty detection: compare the fully-resolved *nd against the
       snapshot saved before claim_child/ca_ui_begin wrote the sparse desc.
       This fires only when a node was reused (s_pre_css_node != NULL).
       New nodes are always dirty via ca_node_add, so no extra check needed. */
    if (s_pre_css_node == node) {
        if (content_desc_changed(&s_pre_css_desc, nd)) node->dirty |= CA_DIRTY_CONTENT;
        if (layout_desc_changed(&s_pre_css_desc, nd))  node->dirty |= CA_DIRTY_LAYOUT;
        s_pre_css_node = NULL;
    }
}

void ca_widget_reapply_css(Ca_Node *node)
{
    if (!node || !node->in_use || !node->window) return;
    if (!node->has_base_desc) return; /* never ran apply_css — nothing to reapply */
    Ca_Instance *instance = node->window->instance;
    if (!instance || (!instance->system_stylesheet && !instance->stylesheet)) return;

    Ca_NodeDesc old = node->desc;
    const uint32_t old_text = ca_widget_text_color(node);
    /* The style this node resolved to last (cached per pseudo-state), to see
       which layout properties a pseudo-state change really moved. */
    const bool have_prev = node->style_cache_valid;
    Ca_ResolvedStyle prev = {0};
    if (have_prev) prev = node->style_cache;

    /* Conservative reset: only zero out the *visual* fields that pseudo-state
       CSS rules (:hover / :focus / :active) commonly drive.  Layout fields
       (width / height / padding / margin / font_size / direction / overflow /
       position / flex_*) are LEFT ALONE because:
         - apply_css's zero-field-write semantics mean these are already
           composited from inline + CSS, and
         - several call sites (title_bar.c, ca_node_graph.c, etc.) mutate
           layout fields on node->desc AFTER apply_css ran; those writes
           are not tracked in base_desc and must be preserved.
       Pseudo-state layout changes (e.g. :hover { padding: 8px } when base
       had padding: 4px) are NOT supported here — they'd require subtree
       relayout anyway. That tradeoff is acceptable for a pure-visual hover
       feedback path. */
    Ca_NodeDesc *nd = &node->desc;
    const Ca_NodeDesc *bd = &node->base_desc;
    nd->background      = bd->background;
    nd->border_color    = bd->border_color;
    nd->border_width    = bd->border_width;
    nd->border_top_w    = bd->border_top_w;
    nd->border_right_w  = bd->border_right_w;
    nd->border_bottom_w = bd->border_bottom_w;
    nd->border_left_w   = bd->border_left_w;
    nd->border_top_c    = bd->border_top_c;
    nd->border_right_c  = bd->border_right_c;
    nd->border_bottom_c = bd->border_bottom_c;
    nd->border_left_c   = bd->border_left_c;
    nd->corner_radius   = bd->corner_radius;
    nd->border_radius_tl = bd->border_radius_tl;
    nd->border_radius_tr = bd->border_radius_tr;
    nd->border_radius_br = bd->border_radius_br;
    nd->border_radius_bl = bd->border_radius_bl;
    nd->glow_color      = bd->glow_color;
    nd->glow_radius     = bd->glow_radius;
    nd->shadow_color    = bd->shadow_color;
    nd->shadow_blur     = bd->shadow_blur;
    nd->shadow_offset_x = bd->shadow_offset_x;
    nd->shadow_offset_y = bd->shadow_offset_y;
    nd->shadow_inset    = bd->shadow_inset;
    nd->opacity         = bd->opacity;

    Ca_ResolvedStyle rs;
    ca_style_resolve_layers(instance->system_stylesheet, instance->stylesheet,
                            node, (Ca_ElementType)node->elem_type,
                            node->classes, &rs);

    /* Scale CSS-resolved pixel values (matches apply_css). Use the node's
       own window scale directly since g_ctx may not be active here. */
    scale_resolved_style(&rs, node->window->ui_scale);
    ca_motion_store(node, &rs);

    /* ca_style_apply_to_node uses zero-fill semantics — it writes layout
       fields (width/height/padding/margin/gap) whenever the current value
       is <= 0.  Several widgets (notably ca_tree_node_begin) deliberately
       zero out layout fields AFTER initial apply_css to override CSS-
       driven sizing (e.g. lifting CSS height onto a child header so the
       container auto-sizes).  On reapply we must preserve those post-CSS
       layout writes; otherwise pseudo-state CSS reapplication (triggered
       e.g. by hover) will resurrect the CSS height and collapse the
       container back to its CSS size, causing siblings to overlap. */
    float saved_w    = nd->width,   saved_h    = nd->height;
    uint8_t saved_wp = nd->width_pct, saved_hp = nd->height_pct;
    float saved_minw = nd->min_w, saved_maxw = nd->max_w;
    float saved_minh = nd->min_h, saved_maxh = nd->max_h;
    float saved_pt = nd->padding_top,    saved_pr = nd->padding_right;
    float saved_pb = nd->padding_bottom, saved_pl = nd->padding_left;
    float saved_mt = nd->margin_top,     saved_mr = nd->margin_right;
    float saved_mb = nd->margin_bottom,  saved_ml = nd->margin_left;
    float saved_gap = nd->gap, saved_rg = nd->row_gap, saved_cg = nd->column_gap;

    uint32_t out_color = 0;
    ca_style_apply_to_node(&rs, nd, &out_color);

    nd->width = saved_w;    nd->height = saved_h;
    nd->width_pct = saved_wp; nd->height_pct = saved_hp;
    nd->min_w = saved_minw; nd->max_w = saved_maxw;
    nd->min_h = saved_minh; nd->max_h = saved_maxh;
    nd->padding_top = saved_pt;    nd->padding_right  = saved_pr;
    nd->padding_bottom = saved_pb; nd->padding_left   = saved_pl;
    nd->margin_top = saved_mt;     nd->margin_right   = saved_mr;
    nd->margin_bottom = saved_mb;  nd->margin_left    = saved_ml;
    nd->gap = saved_gap; nd->row_gap = saved_rg; nd->column_gap = saved_cg;
    nd->flex_grow = old.flex_grow; nd->flex_shrink = old.flex_shrink;
    nd->flex_basis = old.flex_basis; nd->flex_order = old.flex_order;
    nd->flex_wrap = old.flex_wrap;

    /* Layout properties are not re-resolved wholesale (widgets override some
       after CSS), but one a pseudo-state rule moved is followed, so :hover
       { padding / width / ... } takes effect and can transition. */
    if (have_prev) {
        Ca_NodeDesc prev_css = {0}, now_css = {0};
        uint32_t unused_text = 0u;
        scale_resolved_style(&prev, node->window->ui_scale);
        ca_style_apply_to_node(&prev, &prev_css, &unused_text);
        ca_style_apply_to_node(&rs, &now_css, &unused_text);
        ca_motion_follow_layout(node, &prev_css, &now_css, &rs);
    }

    /* Propagate text color for widget types that store it separately. */
    apply_widget_text_color(node, out_color);

    /* Diff against pre-reapply desc — only dirty when CSS resolution
       actually changed a visual field, so a hover-cross between siblings
       doesn't dirty unrelated ancestors. */
    if (content_desc_changed(&old, nd)) node->dirty |= CA_DIRTY_CONTENT;
    if (layout_desc_changed(&old, nd)) node->dirty |= CA_DIRTY_LAYOUT;

    /* Pseudo-state fades: a transition started mid-fade continues from the
       interpolated value `old` still holds. */
    ca_motion_begin_transitions(node, &old, old_text, ca_widget_text_color(node));
    ca_motion_reassert(node, ca_platform_time());
}

void ca_widget_refresh_css(Ca_Node *node)
{
    if (!node || !node->in_use || !node->window || !node->has_base_desc) return;
    Ca_Instance *instance = node->window->instance;
    if (!instance || (!instance->system_stylesheet && !instance->stylesheet)) return;

    /* Called only from ca_instance_refresh_styles (a global stylesheet
       swap/hot-reload, not a per-frame path) — the per-node style cache
       keys on hover/active/focus/disabled/scoped-stylesheet/classes, not on
       the author/system stylesheet contents, so a cache hit here would
       silently keep pre-swap resolved values on any node whose pseudo-state
       happens to match what was cached before. Force a fresh resolve. */
    node->style_cache_valid = false;

    const Ca_NodeDesc old = node->desc;
    node->desc = node->base_desc;

    Ca_ResolvedStyle resolved;
    ca_style_resolve_layers(instance->system_stylesheet, instance->stylesheet,
                            node, (Ca_ElementType)node->elem_type,
                            node->classes, &resolved);
    scale_resolved_style(&resolved, node->window->ui_scale);

    uint32_t text_color = 0u;
    ca_style_apply_to_node(&resolved, &node->desc, &text_color);
    apply_widget_text_color(node, text_color);
    ca_motion_store(node, &resolved);

    node->desc.hidden = old.hidden;
    node->desc.disabled = old.disabled;
    if (node->widget_type == CA_WIDGET_TREENODE)
        node->desc.height = old.height;

    const float scale = node->window->ui_scale;
    if (node->widget_type == CA_WIDGET_LABEL && node->desc.height <= 0.0f &&
        !node->desc.text_wrap) {
        float default_height = 16.0f;
        if (node->elem_type == CA_ELEM_H1) default_height = 36.0f;
        else if (node->elem_type == CA_ELEM_H2) default_height = 28.0f;
        else if (node->elem_type == CA_ELEM_H3) default_height = 24.0f;
        else if (node->elem_type == CA_ELEM_H4) default_height = 20.0f;
        else if (node->elem_type == CA_ELEM_H5 || node->elem_type == CA_ELEM_H6)
            default_height = 18.0f;
        node->desc.height = default_height * scale +
                            node->desc.padding_top + node->desc.padding_bottom;
    }
    if (node->widget_type == CA_WIDGET_TEXT_INPUT) {
        if (node->desc.width <= 0.0f) node->desc.width = 160.0f * scale;
        if (node->desc.height <= 0.0f) node->desc.height = 24.0f * scale;
        if (node->desc.padding_left <= 0.0f) node->desc.padding_left = 4.0f * scale;
        if (node->desc.padding_right <= 0.0f) node->desc.padding_right = 4.0f * scale;
    }
    if (node->elem_type == CA_ELEM_HR && node->desc.height <= 0.0f)
        node->desc.height = scale;

    if (content_desc_changed(&old, &node->desc)) node->dirty |= CA_DIRTY_CONTENT;
    if (layout_desc_changed(&old, &node->desc)) node->dirty |= CA_DIRTY_LAYOUT;
}

static Ca_NodeDesc div_to_nd(const Ca_DivDesc *d)
{
    Ca_NodeDesc nd = {0};
    if (!d) return nd;
    nd.width          = s(d->width);
    nd.height         = s(d->height);
    nd.padding_top    = s(d->padding[0]);
    nd.padding_right  = s(d->padding[1]);
    nd.padding_bottom = s(d->padding[2]);
    nd.padding_left   = s(d->padding[3]);
    nd.gap            = s(d->gap);
    nd.direction      = dir_from_int(d->direction);
    nd.background     = d->background;
    nd.corner_radius  = s(d->corner_radius);
    nd.position       = (uint8_t)d->position;
    nd.pos_x          = s(d->pos_x);
    nd.pos_y          = s(d->pos_y);
    nd.border_width   = s(d->border_width);
    nd.border_color   = d->border_color;
    nd.shadow_offset_x = d->shadow_offset_x;
    nd.shadow_offset_y = d->shadow_offset_y;
    nd.shadow_blur    = d->shadow_blur;
    nd.shadow_color   = d->shadow_color;
    nd.glow_radius    = s(d->glow_radius);
    nd.glow_color     = d->glow_color;
    nd.z_index        = (int16_t)d->z_index;
    nd.hidden         = d->hidden;
    nd.disabled       = d->disabled;
    nd.no_hover       = d->no_hover;
    nd.overflow_x     = d->clip_content ? 1u : 0u;
    nd.overflow_y     = d->clip_content ? 1u : 0u;
    nd.rotation       = d->rotation;
    nd.scale_bias_x   = d->scale_bias_x;
    nd.scale_bias_y   = d->scale_bias_y;
    nd.pivot_off_x    = d->pivot_off_x;
    nd.pivot_off_y    = d->pivot_off_y;
    nd.inline_flow    = d->inline_flow;
    return nd;
}

/* ============================================================
   PUBLIC — tree root
   ============================================================ */

void ca_ui_begin(Ca_Window *window, const Ca_DivDesc *root_desc)
{
    assert(window);
    assert(!g_ctx.active && "ca_ui_begin called without matching ca_ui_end");

    ctx_reset(window);
    g_ctx.next_key[0] = '\0';

    Ca_NodeDesc nd = div_to_nd(root_desc);
    Ca_Node *root  = window->content_root;
    assert(root && "ca_ui_begin: content_root not initialised (ca_ui_window_init not called?)");

    /* Apply same pending-desc pattern as claim_child so root is only dirtied
       when its CSS-resolved desc actually changes between frames. */
    s_pre_css_desc = root->desc;
    s_pre_css_node = root;
    root->desc     = nd;

    /* Apply CSS to root */
    uint32_t dummy_color = 0;
    apply_css(root, &root->desc, CA_ELEM_DIV,
              root_desc ? root_desc->style : NULL,
              root_desc ? root_desc->id : NULL, &dummy_color,
              root_desc ? root_desc->inline_style : NULL);

    /* The window's content_root is a system-managed flex slot between
       the title bar and (optional) status bar. User-supplied width/
       height/percent values would hijack the strip layout, so force
       flex-grow=1 along the window's main axis and clear any explicit
       main-axis sizing the user (or their CSS) just installed. The
       cross axis is left untouched so width:100% / stretch still works. */
    root->desc.flex_grow  = 1.0f;
    root->desc.height     = 0.0f;
    root->desc.height_pct = false;

    /* Default: root is vertically scrollable (like HTML body).
       Users can override via CSS (e.g. overflow: hidden). */
    if (root->desc.overflow_y == 0)
        root->desc.overflow_y = 2; /* scroll */

    ctx_push(root);

}

Ca_Div *ca_window_content_div(Ca_Window *window)
{
    return window && window->in_use ? (Ca_Div *)window->content_root : NULL;
}

void ca_ui_end(void)
{
    assert(g_ctx.active && "ca_ui_end called without ca_ui_begin");
    assert(g_ctx.depth == 0 && "mismatched begin / end calls");
    g_ctx.active = false;
    g_ctx.depth  = -1;
}

/* ============================================================
   INTERNAL — build context enter / leave (called by ui.c)
   ============================================================ */

void ca_widget_ctx_enter(Ca_Window *win)
{
    assert(win);
    ctx_reset(win);
    g_ctx.next_key[0] = '\0';
}

void ca_widget_ctx_leave(void)
{
    assert(g_ctx.active);
    assert(g_ctx.depth == -1 && "unclosed ca_div_begin / ca_div_clear");
    g_ctx.active = false;
}

void ca_reconcile_key(const char *key)
{
    assert(g_ctx.active);
    if (!key || !key[0]) {
        g_ctx.next_key[0] = '\0';
        return;
    }
    snprintf(g_ctx.next_key, sizeof(g_ctx.next_key), "%s", key);
}

/** Removes div and all owned widgets and reactive builders. */
void ca_div_destroy(Ca_Div *div)
{
    if (div) ca_node_remove((Ca_Node *)div);
}

void ca_reconcile_begin(Ca_Div *div)
{
    assert(g_ctx.active);
    assert(div);
    ctx_push_mode((Ca_Node *)div, true);
}

/* ============================================================
   PUBLIC — <div>
   ============================================================ */

Ca_Div *ca_div_begin(const Ca_DivDesc *desc)
{
    assert(g_ctx.active);
    Ca_NodeDesc nd = div_to_nd(desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_DIV, id, &reused);
    assert(node);

    Ca_Stylesheet *stylesheet = desc ? desc->stylesheet : NULL;
    if (node->scoped_stylesheet != stylesheet) {
        Ca_Stylesheet *retained = ca_css_retain(stylesheet);
        ca_css_destroy(node->scoped_stylesheet);
        node->scoped_stylesheet = retained;
        node->style_cache_valid = false;
    }

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_DIV,
              desc ? desc->style : NULL,
              id, &dummy, desc ? desc->inline_style : NULL);

    /* Store drag callbacks on the node */
    if (desc) {
        node->drag_fn_start = (void *)desc->on_drag_start;
        node->drag_fn_move  = (void *)desc->on_drag;
        node->drag_fn_end   = (void *)desc->on_drag_end;
        node->drag_data     = desc->drag_data;
        node->drag_preview  = desc->drag_preview;
        node->drag_buttons  = desc->drag_buttons;
        node->scroll_fn     = (void *)desc->on_scroll;
        node->scroll_data   = desc->scroll_data;
    }

    ctx_push_mode(node, ctx_top_reconcile());
    return (Ca_Div *)node;
}

void ca_div_end(void)
{
    assert(g_ctx.active && g_ctx.depth >= 0);
    ctx_pop();

    /* Auto-leave when a ca_div_clear-initiated context pops back to root. */
    if (g_ctx.auto_ctx && g_ctx.depth == -1) {
        g_ctx.active   = false;
        g_ctx.auto_ctx = false;
    }
}

void ca_btn_end(void)        { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_list_end(void)       { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_li_end(void)         { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_tree_end(void)       { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_table_end(void)      { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_table_row_end(void)  { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_modal_end(void)      { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }
void ca_split_end(void)      { assert(g_ctx.active && g_ctx.depth > 0); ctx_pop(); }

void ca_tree_node_end(void)
{
    assert(g_ctx.active && g_ctx.depth > 0);
    /* If a collapsed tree node is being closed, hide all children except
       the header row. */
    Ca_Node *node = ctx_top();
    if (node && node->widget_type == CA_WIDGET_TREENODE) {
        Ca_TreeNode *tn = (Ca_TreeNode *)node->widget;
        if (tn && !tn->expanded) {
            for (uint32_t i = 1; i < node->child_count; ++i)
                node->children[i]->desc.hidden = true;
        }
    }
    ctx_pop();
}

/* ============================================================
   PUBLIC — <p> / <text>  (self-closing leaf)
   ============================================================ */

Ca_Label *ca_text(const Ca_TextDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width     = s(desc->width);
    nd.height    = s(desc->height);
    nd.text_wrap = desc->wrap ? 1 : 0;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_LABEL, CA_ELEM_TEXT, id, &reused);
    if (!node) return NULL;

    Ca_Label *lbl = NULL;
    if (reused && node->widget_type == CA_WIDGET_LABEL && node->widget)
        lbl = (Ca_Label *)node->widget;
    if (!lbl) {
        lbl = alloc_label(g_ctx.window);
        if (!lbl) return NULL;
        memset(lbl, 0, sizeof(*lbl));
        lbl->in_use = true;
        node->widget_type = CA_WIDGET_LABEL;
        node->widget = lbl;
    }

    lbl->node = node;
    lbl->in_use = true;
    WIDGET_SET_TEXT(node, reused, lbl->text, CA_LABEL_TEXT_MAX, desc->text);

    if (lbl && lbl->node) {
        if (desc->hidden) lbl->node->desc.hidden = true;
        /* Snapshot old color, reset to 0 so CSS is always re-resolved from
           the current classes, then dirty the node if the color changed.
           lbl->color is NOT part of node->desc so content_desc_changed() never
           catches color-only changes — we must do it manually here. */
        uint32_t old_color = lbl->color;
        /* apply_css consumes the pre-CSS snapshot, so take the previous
           frame's resolved decoration colour before it runs. */
        const uint32_t old_decoration_color = (s_pre_css_node == lbl->node)
            ? s_pre_css_desc.text_decoration_color
            : lbl->node->desc.text_decoration_color;
        lbl->color = 0;
        lbl->inline_color = desc->color;
        apply_css(lbl->node, &lbl->node->desc, CA_ELEM_TEXT,
                  desc->style, id, &lbl->color, desc->inline_style);
        if (desc->decoration_color)
            lbl->node->desc.text_decoration_color = desc->decoration_color;
        if (reused && (lbl->color != old_color ||
                       lbl->node->desc.text_decoration_color != old_decoration_color))
            lbl->node->dirty |= CA_DIRTY_CONTENT;
        /* Default height if neither user nor CSS set it.
           Skip for wrapped labels — their height is computed at layout time
           from the actual wrapped line count. */
        if (lbl->node->desc.height <= 0.0f && !lbl->node->desc.text_wrap) {
            float pad_v = lbl->node->desc.padding_top
                        + lbl->node->desc.padding_bottom;
            lbl->node->desc.height = s(16.0f) + pad_v;
        }
    }
    return lbl;
}

/* ============================================================
   PUBLIC — <button>  (nestable; close with ca_btn_end)
   ============================================================ */

/* Nestable: ca_btn pushes the button onto the stack so children
   (text, icons, other elements) are laid out inside the button rect. */
Ca_Button *ca_btn_begin(const Ca_BtnDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd   = {0};
    nd.width         = s(desc->width);
    nd.height        = s(desc->height);
    nd.background    = desc->background;
    nd.corner_radius = s(desc->corner_radius);
    nd.padding_top   = s(desc->padding[0]);
    nd.padding_right = s(desc->padding[1]);
    nd.padding_bottom= s(desc->padding[2]);
    nd.padding_left  = s(desc->padding[3]);
    nd.gap           = s(desc->gap);
    nd.direction     = dir_from_int(desc->direction);
    nd.text_align    = 1; /* center, matching HTML <button> user-agent default */
    nd.no_hover      = desc->no_hover;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_BUTTON, CA_ELEM_BUTTON, id, &reused);
    assert(node);

    Ca_Button *btn = NULL;
    if (reused && node->widget_type == CA_WIDGET_BUTTON && node->widget)
        btn = (Ca_Button *)node->widget;
    if (!btn) {
        btn = alloc_button(g_ctx.window);
        if (!btn) return NULL;
        memset(btn, 0, sizeof(*btn));
        btn->in_use = true;
        node->widget_type = CA_WIDGET_BUTTON;
        node->widget = btn;
    }

    btn->node = node;
    btn->in_use = true;
    WIDGET_SET_TEXT(node, reused, btn->text, CA_BUTTON_TEXT_MAX, desc->text);
    btn->text_color = desc->text_color;
    btn->on_click = desc->on_click;
    btn->click_data = desc->click_data;
    btn->keyboard_focusable = !desc->skip_keyboard_focus;

    if (desc->hidden)   btn->node->desc.hidden   = true;
    if (desc->disabled) btn->node->desc.disabled = true;
    apply_css(btn->node, &btn->node->desc, CA_ELEM_BUTTON,
              desc->style, id, &btn->text_color, desc->inline_style);
    /* Nestable buttons auto-size from children; only apply fallback
       if no CSS sets the dimension either. */
    ctx_push_mode(btn->node, ctx_top_reconcile());
    return btn;
}


/* ============================================================
   PUBLIC — <list>  (vertical container, default gap 4)
   ============================================================ */

void ca_list_begin(const Ca_DivDesc *desc)
{
    assert(g_ctx.active);
    Ca_NodeDesc nd = div_to_nd(desc);
    nd.direction = CA_DIR_COLUMN;
    if (!desc || nd.gap <= 0.0f) nd.gap = s(2.0f);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_LIST, id, &reused);
    assert(node);

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_LIST,
              desc ? desc->style : NULL,
              id, &dummy, NULL);

    ctx_push_mode(node, ctx_top_reconcile());
}


/* ============================================================
   PUBLIC — <li>  (list item — horizontal container, default gap 8)
   ============================================================ */

void ca_li_begin(const Ca_DivDesc *desc)
{
    assert(g_ctx.active);
    Ca_NodeDesc nd = div_to_nd(desc);
    nd.direction = CA_DIR_ROW;
    if (!desc || nd.gap <= 0.0f) nd.gap = s(4.0f);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_LI, id, &reused);
    assert(node);

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_LI,
              desc ? desc->style : NULL,
              id, &dummy, NULL);

    ctx_push_mode(node, ctx_top_reconcile());
}


/* ============================================================
   PUBLIC — <hr>  (horizontal rule — self-closing)
   ============================================================ */

void ca_hr(const Ca_HrDesc *desc)
{
    assert(g_ctx.active);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    Ca_NodeDesc nd = {0};
    /* Only set user-specified values; leave zeros for CSS to fill */
    if (desc && desc->thickness > 0.0f) nd.height = s(desc->thickness);
    if (desc && desc->color) nd.background = desc->color;
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_HR, id, &reused);
    if (node) {
        uint32_t dummy = 0;
        apply_css(node, &node->desc, CA_ELEM_HR,
                  desc ? desc->style : NULL,
                  id, &dummy, NULL);
        if (node->desc.height <= 0.0f) node->desc.height = s(1.0f);
    }
}

/* ============================================================
   PUBLIC — spacer  (invisible spacing element)
   ============================================================ */

void ca_spacer(const Ca_SpacerDesc *desc)
{
    assert(g_ctx.active);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    Ca_NodeDesc nd = {0};
    if (desc) {
        nd.width  = s(desc->width);
        nd.height = s(desc->height);
    }
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_SPACER, id, &reused);
    if (node) {
        uint32_t dummy = 0;
        apply_css(node, &node->desc, CA_ELEM_SPACER,
                  desc ? desc->style : NULL,
                  id, &dummy, NULL);
    }
}

/* ============================================================
   PUBLIC — <input>  (text input field — self-closing leaf)
   ============================================================ */

Ca_TextInput *ca_input(const Ca_InputDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width          = s(desc->width);
    nd.height         = s(desc->height);
    nd.background     = desc->background;
    nd.corner_radius  = s(desc->corner_radius);
    nd.padding_top    = s(desc->padding[0]);
    nd.padding_right  = s(desc->padding[1]);
    nd.padding_bottom = s(desc->padding[2]);
    nd.padding_left   = s(desc->padding[3]);
    nd.no_hover       = desc->no_hover;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_TEXT_INPUT, CA_ELEM_INPUT, id, &reused);
    if (!node) return NULL;

    Ca_TextInput *inp = NULL;
    if (reused && node->widget_type == CA_WIDGET_TEXT_INPUT && node->widget)
        inp = (Ca_TextInput *)node->widget;
    if (!inp) {
        inp = alloc_input(g_ctx.window);
        if (!inp) return NULL;
        memset(inp, 0, sizeof(*inp));
        inp->in_use = true;
        node->widget_type = CA_WIDGET_TEXT_INPUT;
        node->widget = inp;
    }

    inp->node       = node;
    inp->in_use     = true;
    inp->text_color = desc->text_color;
    if (inp->input_mode != desc->input_mode)
        inp->password_visible = false;
    inp->input_mode = desc->input_mode;
    inp->multiline = desc->multiline && desc->input_mode == CA_INPUT_TEXT;
    inp->max_length = desc->max_length && desc->max_length < CA_INPUT_TEXT_MAX ? desc->max_length : CA_INPUT_TEXT_MAX - 1;
    inp->drag_speed = desc->drag_speed > 0.0f
        ? desc->drag_speed
        : (desc->input_mode == CA_INPUT_FLOAT ? 0.1f : 1.0f);
    const bool text_changed = strcmp(inp->text, desc->text ? desc->text : "") != 0;
    WIDGET_SET_TEXT(node, reused, inp->text, CA_INPUT_TEXT_MAX, desc->text);

    if (desc->placeholder)
        snprintf(inp->placeholder, sizeof(inp->placeholder), "%s", desc->placeholder);
    else
        inp->placeholder[0] = '\0';

    /* Preserve editing positions on redraw; replacement text resets them. */
    if (!reused || text_changed) {
        inp->cursor    = (int)strlen(inp->text);
        inp->sel_start = -1;
    }

    if (desc->on_change) {
        inp->on_change   = desc->on_change;
        inp->change_data = desc->change_data;
    }

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;

    apply_css(node, &node->desc, CA_ELEM_INPUT,
              desc->style, id, &inp->text_color, desc->inline_style);

    if (inp->multiline) {node->desc.overflow_x = 1; node->desc.overflow_y = 1;}
    /* Default size if neither user nor CSS set it */
    if (node->desc.width  <= 0.0f) node->desc.width  = s(160.0f);
    if (node->desc.height <= 0.0f) node->desc.height = s(24.0f);
    /* Default padding if none */
    if (node->desc.padding_left <= 0.0f)  node->desc.padding_left  = s(4.0f);
    if (node->desc.padding_right <= 0.0f) node->desc.padding_right = s(4.0f);

    return inp;
}

/* ============================================================
   PUBLIC — headings  (convenience wrappers around ca_text)
   ============================================================ */

static Ca_Label *heading(const Ca_TextDesc *desc, float default_height,
                         float default_font_size, Ca_ElementType elem_type)
{
    assert(g_ctx.active && desc);
    Ca_Label *lbl = add_label(g_ctx.window, ctx_top(), desc);
    if (lbl && lbl->node) {
        apply_css(lbl->node, &lbl->node->desc, elem_type,
                  desc->style, desc->id, &lbl->color, desc->inline_style);
        /* Default heading height if neither user nor CSS set it */
        if (lbl->node->desc.height <= 0.0f)
            lbl->node->desc.height = s(default_height);
        /* Default heading font size if neither user nor CSS set it */
        if (lbl->node->desc.font_size <= 0.0f)
            lbl->node->desc.font_size = default_font_size;
    }
    return lbl;
}

Ca_Label *ca_h1(const Ca_TextDesc *desc) { return heading(desc, 36.0f, 28.0f, CA_ELEM_H1); }
Ca_Label *ca_h2(const Ca_TextDesc *desc) { return heading(desc, 28.0f, 22.0f, CA_ELEM_H2); }
Ca_Label *ca_h3(const Ca_TextDesc *desc) { return heading(desc, 24.0f, 18.0f, CA_ELEM_H3); }
Ca_Label *ca_h4(const Ca_TextDesc *desc) { return heading(desc, 20.0f, 16.0f, CA_ELEM_H4); }
Ca_Label *ca_h5(const Ca_TextDesc *desc) { return heading(desc, 18.0f, 14.0f, CA_ELEM_H5); }
Ca_Label *ca_h6(const Ca_TextDesc *desc) { return heading(desc, 16.0f, 12.0f, CA_ELEM_H6); }

/* ============================================================
   PUBLIC — runtime setters
   ============================================================ */

/* Old per-widget setters removed — see unified ca__set_text / ca__set_color /
   ca__set_background / ca__get_text below. */

/* ============================================================
   RUNTIME SETTERS — unified ca_set_style / ca_set_hidden / ca_set_disabled
   ============================================================ */

/* Internal helpers */

/* Re-resolve CSS classes on a node at runtime.
   out_text_color is optional — pass the widget's text_color field address
   for widgets that carry their own text colour (button, checkbox, etc.),
   or NULL for widgets that don't (div, slider, progress, etc.). */
static void node_set_style(Ca_Node *node, const char *style,
                            uint32_t *out_text_color)
{
    const char *new_classes = style ? style : "";
    if (strcmp(node->classes, new_classes) == 0) return;

    /* Snapshot pre-CSS desc for dirty detection */
    Ca_NodeDesc old_desc = node->desc;

    /* Reset desc so CSS values aren't blocked by stale inline values.
       Preserve hidden/disabled which are orthogonal to CSS classes. */
    bool was_hidden   = node->desc.hidden;
    bool was_disabled = node->desc.disabled;
    memset(&node->desc, 0, sizeof(node->desc));
    node->desc.hidden   = was_hidden;
    node->desc.disabled = was_disabled;

    /* Reset text color so CSS can re-apply it */
    uint32_t old_text_color = out_text_color ? *out_text_color : 0;
    if (out_text_color) *out_text_color = 0;

    /* Update classes and re-resolve CSS */
    snprintf(node->classes, CA_NODE_CLASS_MAX, "%s", new_classes);

    Ca_Instance *instance = node->window->instance;
    if (instance && (instance->system_stylesheet || instance->stylesheet)) {
        Ca_ResolvedStyle rs;
        float scale = node->window->ui_scale;
        ca_style_resolve_layers(instance->system_stylesheet, instance->stylesheet,
                                node, (Ca_ElementType)node->elem_type,
                                node->classes, &rs);
        scale_resolved_style(&rs, scale);

        uint32_t dummy_color = 0;
        ca_style_apply_to_node(&rs, &node->desc,
                               out_text_color ? out_text_color : &dummy_color);

        ca_motion_store(node, &rs);

        if ((rs.set_mask & (1ULL << CA_CSS_PROP_DISPLAY)) &&
            rs.display == CA_CSS_DISPLAY_NONE)
            node->desc.hidden = true;
    }

    /* Dirty detection against old state */
    if (content_desc_changed(&old_desc, &node->desc))
        node->dirty |= CA_DIRTY_CONTENT;
    if (layout_desc_changed(&old_desc, &node->desc))
        node->dirty |= CA_DIRTY_LAYOUT;

    /* Text color changed — mark content dirty for repaint */
    if (out_text_color && *out_text_color != old_text_color)
        node->dirty |= CA_DIRTY_CONTENT;

    ca_motion_begin_transitions(node, &old_desc, old_text_color,
                                out_text_color ? *out_text_color : 0u);
    ca_motion_reassert(node, ca_platform_time());
}

static void mark_subtree_content_dirty(Ca_Node *node);

static void node_set_hidden(Ca_Node *node, bool hidden)
{
    if (node->desc.hidden != hidden) {
        node->desc.hidden = hidden;
        node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
        /* Painting skips hidden subtrees and clears their dirty flags, so anything built or changed
           while hidden has no draw commands yet: repaint the whole subtree when it is shown. */
        if (!hidden) {
            mark_subtree_content_dirty(node);
            ca_motion_tick_shown(node, ca_platform_time());
        }
        if (node->parent)
            node->parent->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
    }
}

static void node_set_disabled(Ca_Node *node, bool disabled)
{
    if (node->desc.disabled != disabled) {
        node->desc.disabled = disabled;
        node->dirty |= CA_DIRTY_CONTENT;
    }
}

/* Resolve the text_color field pointer from the node's widget back-pointer.
   Returns NULL for widget types that don't carry a text colour. */
static uint32_t *resolve_text_color(Ca_Node *node)
{
    if (!node->widget) return NULL;
    switch (node->widget_type) {
    case CA_WIDGET_LABEL:      return &((Ca_Label *)node->widget)->color;
    case CA_WIDGET_BUTTON:     return &((Ca_Button *)node->widget)->text_color;
    case CA_WIDGET_TEXT_INPUT:  return &((Ca_TextInput *)node->widget)->text_color;
    case CA_WIDGET_CHECKBOX:   return &((Ca_Checkbox *)node->widget)->text_color;
    case CA_WIDGET_RADIO:      return &((Ca_Radio *)node->widget)->text_color;
    case CA_WIDGET_TREENODE:   return &((Ca_TreeNode *)node->widget)->text_color;
    case CA_WIDGET_MENUBAR:    return &((Ca_MenuBar *)node->widget)->text_color;
    default:                   return NULL;
    }
}

/** Index of `node` among its tab bar's headers, or -1 when it is not a tab header. */
static int tab_header_index(const Ca_Node *node)
{
    if (node->widget_type != CA_WIDGET_TABBAR || node->elem_type != CA_ELEM_TAB || !node->widget) return -1;
    const Ca_TabBar *tb = node->widget;
    for (int i = 0; i < tb->count; ++i)
        if (tb->tab_nodes[i] == node) return i;
    return -1;
}

uint32_t ca_widget_text_color(const Ca_Node *node)
{
    const int tab = tab_header_index(node);
    if (tab >= 0) return ((const Ca_TabBar *)node->widget)->text_colors[tab];
    const uint32_t *color = resolve_text_color((Ca_Node *)node);
    return color ? *color : 0u;
}

uint32_t ca_widget_default_text_color(const Ca_Node *node)
{
    const Ca_Palette *palette = &node->window->instance->palette;
    const int tab = tab_header_index(node);
    if (tab >= 0) return tab == ((const Ca_TabBar *)node->widget)->active ? palette->text_bright
                                                                          : palette->text_dim;
    return palette->text_bright;
}

void ca_widget_set_text_color(Ca_Node *node, uint32_t color)
{
    apply_widget_text_color(node, color);
    node->dirty |= CA_DIRTY_CONTENT;
}

void ca_widget_resolve_keyframe(const Ca_Node *node, const Ca_Stylesheet *owner,
                                const Ca_CssDecl *decls, int count,
                                Ca_ResolvedStyle *rs, Ca_NodeDesc *desc, uint32_t *text)
{
    memset(rs, 0, sizeof(*rs));
    memset(desc, 0, sizeof(*desc));
    *text = 0u;
    const Ca_Instance *instance = node->window ? node->window->instance : NULL;
    const Ca_VarScope scope = { { instance ? instance->stylesheet : NULL,
                                  instance ? instance->system_stylesheet : NULL, NULL }, 2 };
    for (int i = 0; i < count; ++i) {
        const Ca_CssValue value = ca_style_resolve_value(&scope, owner, &decls[i].value);
        if (value.type == CA_CSS_VAL_NONE) continue;
        ca_style_apply_one_declaration(rs, decls[i].prop, &value);
    }
    scale_resolved_style(rs, node->window ? node->window->ui_scale : 1.0f);
    ca_style_apply_to_node(rs, desc, text);
}

/* ---- Unified public API (backing functions for _Generic macros) ---- */

void ca__set_style_node(Ca_Div *div, const char *style)
{
    Ca_Node *n = (Ca_Node *)div;
    assert(n);
    node_set_style(n, style, resolve_text_color(n));
}

void ca__set_style_widget(void *widget, const char *style)
{
    Ca_Node *n = *(Ca_Node **)widget;
    assert(n);
    node_set_style(n, style, resolve_text_color(n));
}

void ca__set_hidden_node(Ca_Div *div, bool hidden)
{
    assert(div);
    node_set_hidden((Ca_Node *)div, hidden);
}

void ca__set_hidden_widget(void *widget, bool hidden)
{
    Ca_Node *n = *(Ca_Node **)widget;
    assert(n);
    node_set_hidden(n, hidden);
}

void ca__set_disabled_node(Ca_Div *div, bool disabled)
{
    assert(div);
    node_set_disabled((Ca_Node *)div, disabled);
}

void ca__set_disabled_widget(void *widget, bool disabled)
{
    Ca_Node *n = *(Ca_Node **)widget;
    assert(n);
    node_set_disabled(n, disabled);
}

const char *ca_input_text(const Ca_TextInput *input)
{
    return input ? input->text : "";
}

void ca_input_set_password_visible(Ca_TextInput *input, bool visible)
{
    if (!input || !input->node || input->input_mode != CA_INPUT_PASSWORD ||
        input->password_visible == visible)
        return;

    input->password_visible = visible;
    input->node->dirty |= CA_DIRTY_CONTENT;
    ca_instance_request_frame_after(input->node->window->instance, 0);
}

/* ---- Focus query ---- */

bool ca_input_is_focused(const Ca_TextInput *input)
{
    if (!input || !input->node) return false;
    Ca_Window *win = input->node->window;
    return win && win->focused_node == input->node;
}

void ca_input_focus(Ca_TextInput *input)
{
    if (!input || !input->node) return;
    Ca_Window *win = input->node->window;
    if (!win) return;
    Ca_Node *old = win->focused_node;
    win->focused_node = input->node;
    if (old && old != input->node) old->dirty |= CA_DIRTY_CONTENT;
    input->node->dirty |= CA_DIRTY_CONTENT;
    /* Select all text for convenient overwrite */
    input->sel_start = 0;
    input->cursor    = (int)strlen(input->text);
}

/* Returns true if the given key was pressed (or held) this frame on the
   window that owns this input.  Useful for callers that want to react to
   Enter / Escape without needing access to Ca_Window internals. */
bool ca_input_key_pressed(const Ca_TextInput *input, Ca_Key key)
{
    if (!input || !input->node) return false;
    Ca_Window *win = input->node->window;
    if (!win) return false;
    for (uint32_t i = 0; i < win->key_count; ++i) {
        if (win->key_buf[i] == (int)key && win->key_action_buf[i] != CA_RELEASE)
            return true;
    }
    return false;
}

/* ---- Unified ca_set_text / ca_get_text ---- */

void ca__set_text(void *widget, const char *text)
{
    Ca_Node *n = *(Ca_Node **)widget;
    assert(n);
    if (!text) text = "";
    switch (n->widget_type) {
    case CA_WIDGET_LABEL: {
        Ca_Label *lbl = (Ca_Label *)widget;
        const char *cur = lbl->dyn_text ? lbl->dyn_text : lbl->text;
        if (strcmp(cur, text) == 0) return;
        size_t len = strlen(text);
        if (len < CA_LABEL_TEXT_MAX) {
            memcpy(lbl->text, text, len + 1);
            CA_FREE(lbl->dyn_text);
            lbl->dyn_text = NULL;
        } else {
            char *buf = (char *)CA_REALLOC(lbl->dyn_text, len + 1);
            if (buf) { memcpy(buf, text, len + 1); lbl->dyn_text = buf; }
        }
        n->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        if (n->parent)
            n->parent->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        break;
    }
    case CA_WIDGET_BUTTON: {
        Ca_Button *btn = (Ca_Button *)widget;
        if (strcmp(btn->text, text) == 0) return;
        snprintf(btn->text, CA_BUTTON_TEXT_MAX, "%s", text);
        n->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        if (n->parent)
            n->parent->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        break;
    }
    case CA_WIDGET_TEXT_INPUT: {
        Ca_TextInput *inp = (Ca_TextInput *)widget;
        if (strcmp(inp->text, text) == 0) return;
        snprintf(inp->text, CA_INPUT_TEXT_MAX, "%s", text);
        inp->cursor = (int)strlen(inp->text);
        inp->sel_start = -1;
        n->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        if (n->parent)
            n->parent->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        break;
    }
    case CA_WIDGET_CHECKBOX: {
        Ca_Checkbox *cb = (Ca_Checkbox *)widget;
        if (strcmp(cb->text, text) == 0) return;
        snprintf(cb->text, CA_LABEL_TEXT_MAX, "%s", text);
        n->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        if (n->parent)
            n->parent->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        break;
    }
    case CA_WIDGET_TREENODE: {
        Ca_TreeNode *tn = (Ca_TreeNode *)widget;
        if (strcmp(tn->text, text) == 0) return;
        snprintf(tn->text, CA_LABEL_TEXT_MAX, "%s", text);
        n->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        if (n->parent)
            n->parent->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
        break;
    }
    default:
        assert(!"ca_set_text: widget type does not support text");
        break;
    }
}

const char *ca__get_text(const void *widget)
{
    const Ca_Node *n = *(const Ca_Node *const *)widget;
    assert(n);
    switch (n->widget_type) {
    case CA_WIDGET_LABEL: {
        const Ca_Label *lbl = (const Ca_Label *)widget;
        return lbl->dyn_text ? lbl->dyn_text : lbl->text;
    }
    case CA_WIDGET_BUTTON:
        return ((const Ca_Button *)widget)->text;
    case CA_WIDGET_TEXT_INPUT:
        return ((const Ca_TextInput *)widget)->text;
    case CA_WIDGET_CHECKBOX:
        return ((const Ca_Checkbox *)widget)->text;
    case CA_WIDGET_TREENODE:
        return ((const Ca_TreeNode *)widget)->text;
    default:
        assert(!"ca_get_text: widget type does not support text");
        return "";
    }
}

/* ---- Unified ca_set_color ---- */

void ca__set_color(void *widget, uint32_t color)
{
    Ca_Node *n = *(Ca_Node **)widget;
    assert(n);
    uint32_t *tc = resolve_text_color(n);
    if (!tc) {
        assert(!"ca_set_color: widget type does not have text color");
        return;
    }
    if (*tc != color) {
        *tc = color;
        n->dirty |= CA_DIRTY_CONTENT;
    }
}

/* ---- Unified ca_set_background ---- */

static void node_set_background(Ca_Node *n, uint32_t color)
{
    if (n->desc.background != color) {
        const Ca_NodeDesc old = n->desc;
        n->desc.background = color;
        n->dirty |= CA_DIRTY_CONTENT;
        ca_motion_begin_transitions(n, &old, 0u, 0u);
    }
}

void ca__set_background_node(Ca_Div *div, uint32_t color)
{
    assert(div);
    node_set_background((Ca_Node *)div, color);
}

void ca_div_set_width(Ca_Div *div, float width)
{
    assert(div);
    Ca_Node *n = (Ca_Node *)div;
    if (n->desc.width != width) {
        n->desc.width = width;
        n->dirty |= CA_DIRTY_LAYOUT;
    }
}

float ca_div_get_layout_width(const Ca_Div *div)
{
    assert(div);
    return ((const Ca_Node *)div)->w;
}

float ca_div_get_layout_height(const Ca_Div *div)
{
    assert(div);
    return ((const Ca_Node *)div)->h;
}

void ca_div_screen_rect(const Ca_Div *div,
                        float *x, float *y, float *w, float *h)
{
    const Ca_Node *node = (const Ca_Node *)div;
    if (!node || !node->in_use) {
        if (x) *x = 0.0f;
        if (y) *y = 0.0f;
        if (w) *w = 0.0f;
        if (h) *h = 0.0f;
        return;
    }
    if (x) *x = node->x;
    if (y) *y = node->y;
    if (w) *w = node->w;
    if (h) *h = node->h;
}

void ca_div_content_screen_rect(const Ca_Div *div,
                                float *x, float *y, float *w, float *h)
{
    const Ca_Node *node = (const Ca_Node *)div;
    if (!node || !node->in_use) {
        if (x) *x = 0.0f;
        if (y) *y = 0.0f;
        if (w) *w = 0.0f;
        if (h) *h = 0.0f;
        return;
    }
    float width = ca_scrollbar_viewport_width(node) -
                  node->desc.padding_left - node->desc.padding_right;
    float height = ca_scrollbar_viewport_height(node) -
                   node->desc.padding_top - node->desc.padding_bottom;
    if (x) *x = node->x + node->desc.padding_left;
    if (y) *y = node->y + node->desc.padding_top;
    if (w) *w = width > 0.0f ? width : 0.0f;
    if (h) *h = height > 0.0f ? height : 0.0f;
}

void ca_div_set_absolute_rect(Ca_Div *div,
                              float x, float y, float width, float height)
{
    Ca_Node *node = (Ca_Node *)div;
    if (!node || !node->in_use || !isfinite(x) || !isfinite(y) ||
        !isfinite(width) || !isfinite(height))
        return;
    node->desc.position = CA_POSITION_ABSOLUTE;
    node->desc.pos_x = x;
    node->desc.pos_y = y;
    node->desc.width = width > 0.0f ? width : 0.0f;
    node->desc.height = height > 0.0f ? height : 0.0f;
    node->desc.width_pct = false;
    node->desc.height_pct = false;
    node->desc.position_offsets = 1u | 4u;
    node->desc.position_percent = 0u;
    node->dirty |= CA_DIRTY_LAYOUT;
}

/* Marks a node and every descendant as needing repaint. A transform change
   is inherited by the whole subtree, so repainting only the node itself
   would leave children drawn with the previous transform. */
static void mark_subtree_content_dirty(Ca_Node *node)
{
    if (!node || !node->in_use) return;
    node->dirty |= CA_DIRTY_CONTENT;
    for (uint32_t i = 0; i < node->child_count; ++i)
        mark_subtree_content_dirty(node->children[i]);
}

void ca_div_set_transform(Ca_Div *div, float rotation,
                          float scale_x, float scale_y,
                          float pivot_x, float pivot_y)
{
    Ca_Node *node = (Ca_Node *)div;
    if (!node || !node->in_use || !isfinite(rotation) ||
        !isfinite(scale_x) || !isfinite(scale_y) ||
        !isfinite(pivot_x) || !isfinite(pivot_y))
        return;

    node->desc.rotation     = rotation;
    node->desc.scale_bias_x = scale_x - 1.0f;
    node->desc.scale_bias_y = scale_y - 1.0f;
    node->desc.pivot_off_x  = pivot_x - 0.5f;
    node->desc.pivot_off_y  = pivot_y - 0.5f;
    mark_subtree_content_dirty(node);
}

void ca_btn_get_layout_inner_size(const Ca_Button *btn, float *out_w, float *out_h)
{
    assert(btn);
    const Ca_Node *n = btn->node;
    if (!n) {
        if (out_w) *out_w = 0.0f;
        if (out_h) *out_h = 0.0f;
        return;
    }
    if (out_w) {
        float w = n->w - n->desc.padding_left - n->desc.padding_right;
        *out_w = w < 0.0f ? 0.0f : w;
    }
    if (out_h) {
        float h = n->h - n->desc.padding_top - n->desc.padding_bottom;
        *out_h = h < 0.0f ? 0.0f : h;
    }
}

void ca__set_background_widget(void *widget, uint32_t color)
{
    Ca_Node *n = *(Ca_Node **)widget;
    assert(n);
    node_set_background(n, color);
}

void ca_div_clear(Ca_Div *div)
{
    Ca_Node *node = (Ca_Node *)div;
    assert(node);

    /* Auto-enter a build context if not inside ca_ui_begin / ca_ui_end. */
    if (!g_ctx.active) {
        assert(node->window);
        ctx_reset(node->window);
        g_ctx.auto_ctx = true;
        g_ctx.next_key[0] = '\0';
    }

    ca_node_clear(node);
    ctx_push(node);
}

/* Effect body installed by ca_div_set_builder. Re-runs whenever any
   signal the user's builder reads via ca_signal_get changes, or when
   the effect is manually invalidated via ca_effect_invalidate.

   Uses reconcile mode (not ca_div_clear) so that existing keyed
   children are *reused* across re-runs instead of being freed and
   re-allocated. This preserves child Ca_Node pointers, which is
   critical because:
     - win->hovered_node / focused_node / drag_node point into the
       subtree. If the builder is invalidated while a child is hovered
       (e.g. by the chain dirty-walk in ca_ui_update on hover-state
       change), freeing the children would NULL those pointers and
       drop the pseudo-state mid-frame.
     - apply_css runs for every reused child during the rebuild,
       picking up the *current* :hover / :focus / :active state — so
       a builder-driven panel (toolbar, project settings) now responds
       to pseudo-state changes the same way immediate-mode panels do.
     - ctx_pop in reconcile mode auto-trims unused children, so the
       reactive rebuild still drops elements removed by the user's
       builder logic. */
static void div_builder_effect_fn(void *user)
{
    Ca_Node *node = (Ca_Node *)user;
    if (!node || !node->in_use || !node->builder_fn) return;

    /* Signal writes flush effects synchronously, including while another
       window's frame callback owns the global build context. Rebuild in an
       isolated context for this node's window so newly allocated widgets
       enter the same window pools as their nodes, then resume the interrupted
       build exactly where it was. */
    assert(node->window);
    const Ca_BuildContext suspended_ctx = g_ctx;
    const Ca_NodeDesc suspended_pre_css_desc = s_pre_css_desc;
    Ca_Node *const suspended_pre_css_node = s_pre_css_node;

    g_ctx = (Ca_BuildContext){0};
    ctx_reset(node->window);

    ca_reconcile_begin((Ca_Div *)node);
    node->builder_fn((Ca_Div *)node, node->builder_data);
    ca_div_end();
    assert(g_ctx.depth == -1);

    ca_dyn_array_destroy(&g_ctx.frame_storage);
    g_ctx = suspended_ctx;
    s_pre_css_desc = suspended_pre_css_desc;
    s_pre_css_node = suspended_pre_css_node;
}

Ca_Effect *ca_div_set_builder(Ca_Div *div,
                              void (*fn)(Ca_Div *div, void *user_data),
                              void *user_data)
{
    Ca_Node *node = (Ca_Node *)div;
    assert(node && node->in_use && node->window && node->window->instance);
    node->builder_fn   = fn;
    node->builder_data = user_data;
    if (node->builder_effect) {
        ca_effect_destroy(node->builder_effect);
        node->builder_effect = NULL;
    }
    if (!fn) return NULL;
    node->builder_effect =
        ca_effect(node->window->instance, div_builder_effect_fn, node);
    if (g_ctx.active && g_ctx.depth >= 0 && g_ctx.frames[g_ctx.depth].node == node)
        g_ctx.frames[g_ctx.depth].child_cursor = node->child_count;
    return node->builder_effect;
}

void ca_div_invalidate(Ca_Div *div)
{
    Ca_Node *node = (Ca_Node *)div;
    assert(node && node->in_use);
    if (node->builder_effect)
        ca_effect_invalidate(node->builder_effect);
}

/* ---- Scroll container helpers (look up node by CSS id) ---- */

static Ca_Node *find_node_by_id(Ca_Window *window, const char *id)
{
    if (!window || !id || ca_pool_slot_count(&window->node_pool) == 0)
        return NULL;
    for (size_t i = 0; i < ca_pool_slot_count(&window->node_pool); ++i) {
        Ca_Node *n = CA_POOL_AT(window->node_pool, Ca_Node, i);
        if (n->in_use && n->id[0] && strcmp(n->id, id) == 0)
            return n;
    }
    return NULL;
}

/* Mirrors n->scroll_y into its lazily-created scroll_y_signal, if one has
   ever been requested via ca_get_scroll_y_signal. No-op (and no signal
   allocation) for nodes nothing has ever asked to observe reactively —
   the overwhelming majority of scroll containers in a typical UI. */
void ca_node_sync_scroll_y_signal(Ca_Node *n)
{
    if (n && n->scroll_y_signal)
        ca_signal_set_float(n->scroll_y_signal, n->scroll_y);
}

void ca_node_sync_scroll_x_signal(Ca_Node *node)
{
    if (node && node->scroll_x_signal) ca_signal_set_float(node->scroll_x_signal, node->scroll_x);
}

void ca_scroll_to_top(Ca_Window *window, const char *id)
{
    Ca_Node *n = find_node_by_id(window, id);
    if (!n) return;
    n->scroll_y = 0.0f;
    n->dirty |= CA_DIRTY_LAYOUT;
    ca_node_sync_scroll_y_signal(n);
}

void ca_scroll_to_bottom(Ca_Window *window, const char *id)
{
    Ca_Node *n = find_node_by_id(window, id);
    if (!n) return;
    n->scroll_y = ca_scrollbar_max_y(n);
    n->dirty |= CA_DIRTY_LAYOUT;
    ca_node_sync_scroll_y_signal(n);
}

float ca_get_scroll_y(Ca_Window *window, const char *id)
{
    Ca_Node *n = find_node_by_id(window, id);
    return n ? n->scroll_y : 0.0f;
}

void ca_set_scroll_y(Ca_Window *window, const char *id, float y)
{
    Ca_Node *n = find_node_by_id(window, id);
    if (!n) return;
    float max_scroll = ca_scrollbar_max_y(n);
    if (y < 0.0f)          y = 0.0f;
    if (y > max_scroll)    y = max_scroll;
    n->scroll_y    = y;
    n->dirty      |= CA_DIRTY_LAYOUT;
    ca_node_sync_scroll_y_signal(n);
}

/* Scroll the requested axis by delta, clamped to its resolved overflow range. */
static void node_apply_wheel(Ca_Node *n, double delta, bool horizontal)
{
    const float ui_s = n->window && n->window->ui_scale > 0.0f ? n->window->ui_scale : 1.0f;
    float *offset = horizontal ? &n->scroll_x : &n->scroll_y;
    *offset -= (float)delta * CA_WHEEL_SCROLL_PX * ui_s;
    const float maximum = horizontal ? ca_scrollbar_max_x(n) : ca_scrollbar_max_y(n);
    if (*offset > maximum) *offset = maximum;
    if (*offset < 0.0f) *offset = 0.0f;
    n->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
    if (horizontal) ca_node_sync_scroll_x_signal(n);
    else ca_node_sync_scroll_y_signal(n);
}

void ca_scroll_wheel(Ca_Window *window, const char *id, double dy)
{
    Ca_Node *n = find_node_by_id(window, id);
    if (!n || n->desc.overflow_y < 2) return;
    node_apply_wheel(n, dy, false);
}

void ca_set_scroll_x(Ca_Window *window, const char *id, float x)
{
    Ca_Node *node = find_node_by_id(window, id);
    if (!node || !isfinite(x)) return;
    x = fminf(fmaxf(x, 0), ca_scrollbar_max_x(node));
    if (x == node->scroll_x) return;
    node->scroll_x = x;
    node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
    ca_node_sync_scroll_x_signal(node);
}

void ca_scroll_wheel_x(Ca_Window *window, const char *id, double dx)
{
    Ca_Node *node = find_node_by_id(window, id);
    if (node && node->desc.overflow_x >= 2) node_apply_wheel(node, dx, true);
}

Ca_Signal *ca_get_scroll_x_signal(Ca_Window *window, const char *id)
{
    Ca_Node *node = find_node_by_id(window, id);
    if (!node) return NULL;
    if (!node->scroll_x_signal) node->scroll_x_signal = ca_signal_float(window->instance, node->scroll_x);
    return node->scroll_x_signal;
}

Ca_Signal *ca_get_scroll_y_signal(Ca_Window *window, const char *id)
{
    Ca_Node *n = find_node_by_id(window, id);
    if (!n) return NULL;
    if (!n->scroll_y_signal)
        n->scroll_y_signal = ca_signal_float(window->instance, n->scroll_y);
    return n->scroll_y_signal;
}

/** Laid-out size of n in logical px. */
static Ca_DivSize node_logical_size(const Ca_Node *n)
{
    float ui_s = n->window && n->window->ui_scale > 0.0f ? n->window->ui_scale : 1.0f;
    return (Ca_DivSize){ n->w / ui_s, n->h / ui_s };
}

Ca_Signal *ca_div_size_signal(Ca_Div *div)
{
    Ca_Node *n = (Ca_Node *)div;
    if (!n || !n->in_use || !n->window) return NULL;
    if (!n->size_signal) {
        Ca_DivSize size = node_logical_size(n);
        n->size_signal = ca_signal_create(n->window->instance, sizeof(size), &size);
    }
    return n->size_signal;
}

void ca_window_sync_size_signals(Ca_Window *win)
{
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
        if (!n->in_use || !n->size_signal) continue;
        Ca_DivSize size = node_logical_size(n);
        const Ca_DivSize *prev = ca_signal_peek(n->size_signal);
        if (prev && prev->width == size.width && prev->height == size.height) continue;
        ca_signal_set(n->size_signal, &size);
    }
}

/*
 * Set the callback invoked on each scheduled frame for a window.
 *
 * window     Target window.
 * fn         Callback to install, or NULL to clear it.
 * user_data  Opaque callback data.
 */
void ca_window_set_on_frame(Ca_Window *window, void (*fn)(void *), void *user_data)
{
    if (!window) return;
    window->on_frame_fn   = fn;
    window->on_frame_data = user_data;
    if (window->instance) ca_instance_wake();
}

/* Old per-widget setters removed — see unified API below. */

/* ============================================================
   PUBLIC — Checkbox
   ============================================================ */

Ca_Checkbox *ca_checkbox(const Ca_CheckboxDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.direction = CA_DIR_ROW;
    nd.height = s(20.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_CHECKBOX, CA_ELEM_CHECKBOX, id, &reused);
    if (!node) return NULL;

    Ca_Checkbox *cb = NULL;
    if (reused && node->widget_type == CA_WIDGET_CHECKBOX && node->widget)
        cb = (Ca_Checkbox *)node->widget;
    if (!cb) {
        cb = alloc_checkbox(g_ctx.window);
        if (!cb) return NULL;
        memset(cb, 0, sizeof(*cb));
        cb->in_use = true;
        node->widget_type = CA_WIDGET_CHECKBOX;
        node->widget = cb;
    }

    cb->node = node;
    cb->in_use = true;
    WIDGET_SET(node, reused, cb->checked, desc->checked);
    cb->text_color = 0; /* default white */
    WIDGET_SET_TEXT(node, reused, cb->text, CA_LABEL_TEXT_MAX, desc->text);
    cb->on_change = desc->on_change;
    cb->change_data = desc->change_data;

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;
    if (desc->no_hover) node->desc.no_hover = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_CHECKBOX, desc->style, id, &cb->text_color, NULL);

    /* Auto-width from text */
    if (node->desc.width <= 0.0f) {
        float tw = measure_text_px(g_ctx.window, desc->text);
        node->desc.width = s(20.0f) + s(6.0f) + (tw > 0 ? tw : 0);
    }
    return cb;
}

void ca_checkbox_set(Ca_Checkbox *cb, bool checked)
{
    assert(cb && cb->in_use);
    cb->checked = checked;
    cb->node->dirty |= CA_DIRTY_CONTENT;
}

bool ca_checkbox_get(const Ca_Checkbox *cb)
{
    assert(cb && cb->in_use);
    return cb->checked;
}

/* ============================================================
   PUBLIC — Radio button
   ============================================================ */

Ca_Radio *ca_radio(const Ca_RadioDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.direction = CA_DIR_ROW;
    nd.height = s(20.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_RADIO, CA_ELEM_RADIO, id, &reused);
    if (!node) return NULL;

    Ca_Radio *r = NULL;
    if (reused && node->widget_type == CA_WIDGET_RADIO && node->widget)
        r = (Ca_Radio *)node->widget;
    if (!r) {
        r = alloc_radio(g_ctx.window);
        if (!r) return NULL;
        memset(r, 0, sizeof(*r));
        r->in_use = true;
        node->widget_type = CA_WIDGET_RADIO;
        node->widget = r;
    }

    r->node = node;
    r->in_use = true;
    WIDGET_SET(node, reused, r->group, desc->group);
    WIDGET_SET(node, reused, r->value, desc->value);
    r->text_color = 0;
    WIDGET_SET_TEXT(node, reused, r->text, CA_LABEL_TEXT_MAX, desc->text);
    r->on_change = desc->on_change;
    r->change_data = desc->change_data;

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;
    if (desc->no_hover) node->desc.no_hover = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_RADIO, desc->style, id, &r->text_color, NULL);

    if (node->desc.width <= 0.0f) {
        float tw = measure_text_px(g_ctx.window, desc->text);
        node->desc.width = s(20.0f) + s(6.0f) + (tw > 0 ? tw : 0);
    }
    return r;
}

int ca_radio_group_get(Ca_Window *win, int group)
{
    if (!win || ca_pool_slot_count(&win->radio_pool) == 0) return -1;
    /* Exactly one radio per group is selected (value == 1) at a time —
       return the pool index of that radio, or -1 if none is selected. */
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->radio_pool); ++i) {
        Ca_Radio *r = CA_POOL_AT(win->radio_pool, Ca_Radio, i);
        if (r->in_use && r->group == group && r->value == 1)
            return (int)i;
    }
    return -1;
}

/* ============================================================
   PUBLIC — Slider
   ============================================================ */

Ca_Slider *ca_slider(const Ca_SliderDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width  = desc->width > 0 ? s(desc->width) : s(160.0f);
    nd.height = s(20.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_SLIDER, CA_ELEM_SLIDER, id, &reused);
    if (!node) return NULL;

    Ca_Slider *sl = NULL;
    if (reused && node->widget_type == CA_WIDGET_SLIDER && node->widget)
        sl = (Ca_Slider *)node->widget;
    if (!sl) {
        sl = alloc_slider(g_ctx.window);
        if (!sl) return NULL;
        memset(sl, 0, sizeof(*sl));
        sl->in_use = true;
        node->widget_type = CA_WIDGET_SLIDER;
        node->widget = sl;
    }

    sl->node = node;
    sl->in_use = true;
    WIDGET_SET(node, reused, sl->min_val, desc->min);
    WIDGET_SET(node, reused, sl->max_val, desc->max);
    WIDGET_SET(node, reused, sl->value, desc->value);
    sl->on_change = desc->on_change;
    sl->change_data = desc->change_data;

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;
    if (desc->no_hover) node->desc.no_hover = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_SLIDER, desc->style, id, &dummy, NULL);
    return sl;
}

void ca_slider_set(Ca_Slider *s, float value)
{
    assert(s && s->in_use);
    if (value < s->min_val) value = s->min_val;
    if (value > s->max_val) value = s->max_val;
    s->value = value;
    s->node->dirty |= CA_DIRTY_CONTENT;
}

float ca_slider_get(const Ca_Slider *s)
{
    assert(s && s->in_use);
    return s->value;
}

/* ============================================================
   PUBLIC — Color picker
   ============================================================ */

void ca_hsv_to_rgb(float h, float s, float v, float out[3])
{
    h = (h - floorf(h)) * 6.0f;
    int   i = (int)h;
    float f = h - (float)i;
    float p = v * (1.0f - s), q = v * (1.0f - s * f), t = v * (1.0f - s * (1.0f - f));
    switch (i % 6) {
    case 0:  out[0] = v; out[1] = t; out[2] = p; break;
    case 1:  out[0] = q; out[1] = v; out[2] = p; break;
    case 2:  out[0] = p; out[1] = v; out[2] = t; break;
    case 3:  out[0] = p; out[1] = q; out[2] = v; break;
    case 4:  out[0] = t; out[1] = p; out[2] = v; break;
    default: out[0] = v; out[1] = p; out[2] = q; break;
    }
}

static float clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }

/* Derives HSV from p->rgba, keeping the previous hue (and saturation) where
   RGB no longer determines them. */
static void color_picker_sync_hsv(Ca_ColorPicker *p)
{
    float r = clamp01(p->rgba[0]), g = clamp01(p->rgba[1]), b = clamp01(p->rgba[2]);
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    p->v = mx;
    if (mx <= 0.0f) return;
    p->s = d / mx;
    if (d <= 0.0f) return;
    float h;
    if (mx == r)      h = (g - b) / d + (g < b ? 6.0f : 0.0f);
    else if (mx == g) h = (b - r) / d + 2.0f;
    else              h = (r - g) / d + 4.0f;
    p->h = h / 6.0f;
}

void ca_color_picker_rects(const Ca_ColorPicker *p, float ui_s, Ca_ColorPickerRects *r)
{
    const float gap = 6.0f * ui_s;
    memset(r, 0, sizeof(*r));
    r->swatch_h = 18.0f * ui_s;
    r->total_h  = r->swatch_h;
    if (!p->expanded) return;
    r->sv_y  = r->total_h + gap;          r->sv_h  = 120.0f * ui_s;
    r->hue_y = r->sv_y + r->sv_h + gap;   r->hue_h = 12.0f * ui_s;
    r->total_h = r->hue_y + r->hue_h;
    if (!p->alpha) return;
    r->alpha_y = r->total_h + gap;        r->alpha_h = 12.0f * ui_s;
    r->total_h = r->alpha_y + r->alpha_h;
}

static int color_picker_part_at(const Ca_ColorPicker *p, float local_y, float ui_s)
{
    Ca_ColorPickerRects r;
    ca_color_picker_rects(p, ui_s, &r);
    if (local_y < r.swatch_h) return CA_COLOR_PICKER_PART_SWATCH;
    if (!p->expanded) return CA_COLOR_PICKER_PART_NONE;
    if (local_y >= r.sv_y && local_y < r.sv_y + r.sv_h) return CA_COLOR_PICKER_PART_SV;
    if (local_y >= r.hue_y && local_y < r.hue_y + r.hue_h) return CA_COLOR_PICKER_PART_HUE;
    if (p->alpha && local_y >= r.alpha_y && local_y < r.alpha_y + r.alpha_h)
        return CA_COLOR_PICKER_PART_ALPHA;
    return CA_COLOR_PICKER_PART_NONE;
}

/* Applies the pointer position to the dragged part; true when the color changed. */
static bool color_picker_drag(Ca_ColorPicker *p, float mx, float my, float ui_s)
{
    Ca_ColorPickerRects r;
    ca_color_picker_rects(p, ui_s, &r);
    Ca_Node *n = p->node;
    float u = n->w > 0.0f ? clamp01((mx - n->x) / n->w) : 0.0f;
    float before[4];
    memcpy(before, p->rgba, sizeof(before));
    switch (p->drag_part) {
    case CA_COLOR_PICKER_PART_SV:
        p->s = u;
        p->v = 1.0f - clamp01((my - n->y - r.sv_y) / r.sv_h);
        break;
    case CA_COLOR_PICKER_PART_HUE:   p->h = fminf(u, 0.9999f); break;
    case CA_COLOR_PICKER_PART_ALPHA: p->rgba[3] = u;           break;
    default: return false;
    }
    ca_hsv_to_rgb(p->h, p->s, p->v, p->rgba);
    if (memcmp(before, p->rgba, sizeof(before)) == 0) return false;
    n->dirty |= CA_DIRTY_CONTENT;
    return true;
}

static void color_picker_set_expanded(Ca_ColorPicker *p, bool expanded, float ui_s)
{
    Ca_ColorPickerRects r;
    p->expanded = expanded;
    ca_color_picker_rects(p, ui_s, &r);
    p->node->desc.height = r.total_h;
    p->node->dirty |= CA_DIRTY_CONTENT | CA_DIRTY_LAYOUT;
    if (p->node->parent) p->node->parent->dirty |= CA_DIRTY_LAYOUT;
}

static bool is_effectively_disabled(Ca_Node *n);
static bool point_reaches_node(Ca_Node *n, float px, float py, int16_t top_z);

/* A click on the swatch toggles expansion; a press on a part starts a drag
   that reports on_change while moving and on_commit once on release. */
void ca_color_picker_input(Ca_Window *win, float mx, float my, bool down, bool click,
                           int16_t top_z, float ui_s)
{
    if (down && click && !win->drag_node) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->color_picker_pool); ++i) {
            Ca_ColorPicker *p = CA_POOL_AT(win->color_picker_pool, Ca_ColorPicker, i);
            if (!p->in_use || !p->node || is_effectively_disabled(p->node)) continue;
            if (!point_reaches_node(p->node, mx, my, top_z)) continue;
            int part = color_picker_part_at(p, my - p->node->y, ui_s);
            if (part == CA_COLOR_PICKER_PART_SWATCH) {
                color_picker_set_expanded(p, !p->expanded, ui_s);
            } else if (part != CA_COLOR_PICKER_PART_NONE) {
                win->drag_node = p->node;
                p->drag_part = (uint8_t)part;
                if (color_picker_drag(p, mx, my, ui_s) && p->on_change)
                    p->on_change(p, p->change_data);
            }
            break;
        }
    }
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->color_picker_pool); ++i) {
        Ca_ColorPicker *p = CA_POOL_AT(win->color_picker_pool, Ca_ColorPicker, i);
        if (!p->in_use || !p->drag_part) continue;
        if (down && win->drag_node == p->node) {
            if (color_picker_drag(p, mx, my, ui_s) && p->on_change)
                p->on_change(p, p->change_data);
            continue;
        }
        p->drag_part = CA_COLOR_PICKER_PART_NONE;
        if (win->drag_node == p->node) win->drag_node = NULL;
        if (p->on_commit) p->on_commit(p, p->change_data);
    }
}

Ca_ColorPicker *ca_color_picker(const Ca_ColorPickerDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width = s(desc->width > 0.0f ? desc->width : 200.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_COLOR_PICKER, CA_ELEM_COLOR_PICKER, id, &reused);
    if (!node) return NULL;

    Ca_ColorPicker *p = NULL;
    if (reused && node->widget_type == CA_WIDGET_COLOR_PICKER && node->widget)
        p = (Ca_ColorPicker *)node->widget;
    if (!p) {
        p = alloc_color_picker(g_ctx.window);
        if (!p) return NULL;
        memset(p, 0, sizeof(*p));
        node->widget_type = CA_WIDGET_COLOR_PICKER;
        node->widget = p;
        reused = false;
    }
    p->node        = node;
    p->in_use      = true;
    p->alpha       = desc->alpha;
    p->on_change   = desc->on_change;
    p->on_commit   = desc->on_commit;
    p->change_data = desc->change_data;
    if (!p->drag_part && (!reused || memcmp(p->rgba, desc->color, sizeof(p->rgba)) != 0)) {
        memcpy(p->rgba, desc->color, sizeof(p->rgba));
        color_picker_sync_hsv(p);
        if (reused) node->dirty |= CA_DIRTY_CONTENT;
    }

    Ca_ColorPickerRects r;
    ca_color_picker_rects(p, g_ctx.window->ui_scale, &r);
    node->desc.height = r.total_h;
    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_COLOR_PICKER, desc->style, id, &dummy, NULL);
    node->desc.height = r.total_h;
    return p;
}

void ca_color_picker_set(Ca_ColorPicker *p, const float rgba[4])
{
    assert(p && p->in_use && rgba);
    if (memcmp(p->rgba, rgba, sizeof(p->rgba)) == 0) return;
    memcpy(p->rgba, rgba, sizeof(p->rgba));
    color_picker_sync_hsv(p);
    p->node->dirty |= CA_DIRTY_CONTENT;
}

void ca_color_picker_get(const Ca_ColorPicker *p, float out_rgba[4])
{
    assert(p && p->in_use && out_rgba);
    memcpy(out_rgba, p->rgba, sizeof(p->rgba));
}

/* ============================================================
   PUBLIC — Toggle switch
   ============================================================ */

Ca_Toggle *ca_toggle(const Ca_ToggleDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width  = s(40.0f);
    nd.height = s(22.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_TOGGLE, CA_ELEM_TOGGLE, id, &reused);
    if (!node) return NULL;

    Ca_Toggle *t = NULL;
    if (reused && node->widget_type == CA_WIDGET_TOGGLE && node->widget)
        t = (Ca_Toggle *)node->widget;
    if (!t) {
        t = alloc_toggle(g_ctx.window);
        if (!t) return NULL;
        memset(t, 0, sizeof(*t));
        t->in_use = true;
        node->widget_type = CA_WIDGET_TOGGLE;
        node->widget = t;
    }

    t->node = node;
    t->in_use = true;
    WIDGET_SET(node, reused, t->on, desc->on);
    t->on_change = desc->on_change;
    t->change_data = desc->change_data;

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;
    if (desc->no_hover) node->desc.no_hover = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_TOGGLE, desc->style, id, &dummy, NULL);
    return t;
}

void ca_toggle_set(Ca_Toggle *t, bool on)
{
    assert(t && t->in_use);
    t->on = on;
    t->node->dirty |= CA_DIRTY_CONTENT;
}

bool ca_toggle_get(const Ca_Toggle *t)
{
    assert(t && t->in_use);
    return t->on;
}

/* ============================================================
   PUBLIC — Progress bar
   ============================================================ */

Ca_Progress *ca_progress(const Ca_ProgressDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width  = desc->width > 0 ? s(desc->width) : s(200.0f);
    nd.height = desc->height > 0 ? s(desc->height) : s(8.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_PROGRESS, CA_ELEM_PROGRESS, id, &reused);
    if (!node) return NULL;

    Ca_Progress *p = NULL;
    if (reused && node->widget_type == CA_WIDGET_PROGRESS && node->widget)
        p = (Ca_Progress *)node->widget;
    if (!p) {
        p = alloc_progress(g_ctx.window);
        if (!p) return NULL;
        memset(p, 0, sizeof(*p));
        p->in_use = true;
        node->widget_type = CA_WIDGET_PROGRESS;
        node->widget = p;
    }

    p->node = node;
    p->in_use = true;
    WIDGET_SET(node, reused, p->value, desc->value);
    WIDGET_SET(node, reused, p->bar_color, desc->bar_color);

    if (desc->hidden) node->desc.hidden = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_PROGRESS, desc->style, id, &dummy, NULL);
    return p;
}

void ca_progress_set(Ca_Progress *p, float value)
{
    assert(p && p->in_use);
    if (value < 0.0f) value = 0.0f;
    if (value > 1.0f) value = 1.0f;
    p->value = value;
    p->node->dirty |= CA_DIRTY_CONTENT;
}

void ca_progress_set_color(Ca_Progress *p, uint32_t color)
{
    assert(p && p->in_use);
    if (p->bar_color == color) return;
    p->bar_color = color;
    p->node->dirty |= CA_DIRTY_CONTENT;
}

/* ============================================================
   PUBLIC — Select / Dropdown
   ============================================================ */

Ca_Select *ca_select(const Ca_SelectDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.width  = desc->width > 0 ? s(desc->width) : 0.0f;
    nd.height = 0.0f; /* deferred to CSS; defaults to 26px below if unset */
    nd.corner_radius = s(3.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_SELECT, CA_ELEM_SELECT, id, &reused);
    if (!node) return NULL;

    Ca_Select *sel = NULL;
    if (reused && node->widget_type == CA_WIDGET_SELECT && node->widget)
        sel = (Ca_Select *)node->widget;
    if (!sel) {
        sel = alloc_select(g_ctx.window);
        if (!sel) return NULL;
        if (!ca_dyn_array_init(&sel->option_storage,
                               sizeof(Ca_OptionText))) {
            ca_pool_release(&g_ctx.window->select_pool, sel);
            return NULL;
        }
        sel->in_use = true;
        node->widget_type = CA_WIDGET_SELECT;
        node->widget = sel;
    }

    sel->node = node;
    sel->in_use = true;
    WIDGET_SET(node, reused, sel->selected, desc->selected);
    if (!reused)
        sel->open = false;
    {
        int new_count = desc->option_count > 0 && desc->options
            ? desc->option_count : 0;
        if (!ca_dyn_array_resize(&sel->option_storage, (size_t)new_count))
            return sel;
        sel->options = sel->option_storage.data;
        WIDGET_SET(node, reused, sel->option_count, new_count);
        for (int i = 0; i < sel->option_count; ++i)
            WIDGET_SET_TEXT(node, reused, sel->options[i], CA_OPTION_TEXT_MAX, desc->options[i]);
    }
    sel->on_change  = desc->on_change;
    sel->change_data = desc->change_data;
    sel->on_hover   = desc->on_hover;
    sel->hover_data  = desc->hover_data;
    if (!reused) sel->hover_item = -1;

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;
    if (desc->no_hover) node->desc.no_hover = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_SELECT, desc->style, id, &dummy, NULL);

    /* Sensible fallbacks if neither desc nor CSS supplied a size */
    if (node->desc.width  <= 0.0f && !node->desc.width_pct)
        node->desc.width  = s(140.0f);
    if (node->desc.height <= 0.0f && !node->desc.height_pct)
        node->desc.height = s(26.0f);

    return sel;
}

void ca_select_set(Ca_Select *s, int index)
{
    assert(s && s->in_use);
    if (index >= 0 && index < s->option_count) {
        s->selected = index;
        s->node->dirty |= CA_DIRTY_CONTENT;
    }
}

int ca_select_get(const Ca_Select *s)
{
    assert(s && s->in_use);
    return s->selected;
}

int ca_select_get_hover(const Ca_Select *s)
{
    assert(s && s->in_use);
    return s->hover_item;
}

/* ============================================================
   PUBLIC — Tab bar
   ============================================================ */

/* Writes a tab header's class list: the bar's tab_style plus `active` on
   the selected tab. */
static void tabbar_tab_classes(const Ca_TabBar *tb, bool active,
                               char out[CA_NODE_CLASS_MAX])
{
    if (tb->tab_style[0])
        snprintf(out, CA_NODE_CLASS_MAX, active ? "%s active" : "%s", tb->tab_style);
    else
        snprintf(out, CA_NODE_CLASS_MAX, "%s", active ? "active" : "");
}

/* Moves the `active` class to tab `index` and restyles both headers in place. */
static void tabbar_activate(Ca_TabBar *tb, int index)
{
    int previous = tb->active;
    tb->active = index;
    const int touched[2] = { previous, index };
    for (int i = 0; i < 2; ++i) {
        int ti = touched[i];
        if (ti < 0 || ti >= tb->count || !tb->tab_nodes[ti]) continue;
        tabbar_tab_classes(tb, ti == index, tb->tab_nodes[ti]->classes);
        ca_widget_reapply_css(tb->tab_nodes[ti]);
        tb->tab_nodes[ti]->dirty |= CA_DIRTY_CONTENT;
    }
}

/* Width reserved at a closable tab's trailing edge for its close glyph. */
float ca_tab_close_zone(const Ca_Node *tab_node)
{
    float fs = tab_node->desc.font_size > 0.0f ? tab_node->desc.font_size : 12.0f;
    return (fs + 8.0f) * tab_node->window->ui_scale;
}

/* Returns the drag owner and tab index, or -1 for the strip background. */
static Ca_TabBar *tabbar_drag_owner(Ca_Node *tab_node, int *out_index)
{
    Ca_TabBar *tb = (Ca_TabBar *)tab_node->widget;
    if (!tb || !tb->in_use) return NULL;
    if (tab_node == tb->node) { *out_index = -1; return tb; }
    for (int i = 0; i < tb->count; ++i) {
        if (tb->tab_nodes[i] != tab_node) continue;
        *out_index = i;
        return tb;
    }
    return NULL;
}

static void tabbar_drag_start(const Ca_DragEvent *event, void *tab_node)
{
    int index = -1;
    Ca_TabBar *tb = tabbar_drag_owner((Ca_Node *)tab_node, &index);
    Ca_Node *node = (Ca_Node *)tab_node;
    if (tb && index >= 0 && tb->closable && event->start_x >= node->x + node->w - ca_tab_close_zone(node)) return;
    if (tb && tb->on_drag_start) tb->on_drag_start(tb, index, event, tb->drag_data);
}

static void tabbar_drag_move(const Ca_DragEvent *event, void *tab_node)
{
    int index = -1;
    Ca_TabBar *tb = tabbar_drag_owner((Ca_Node *)tab_node, &index);
    if (tb && tb->on_drag) tb->on_drag(tb, index, event, tb->drag_data);
}

static void tabbar_drag_end(const Ca_DragEvent *event, void *tab_node)
{
    int index = -1;
    Ca_TabBar *tb = tabbar_drag_owner((Ca_Node *)tab_node, &index);
    if (tb && tb->on_drag_end) tb->on_drag_end(tb, index, event, tb->drag_data);
}

/** Scrolls overflowing tabs with either a wheel or a horizontal trackpad gesture. */
static void tabbar_scroll(double dx, double dy, void *user_data)
{
    Ca_TabBar *tabs = user_data;
    Ca_Node *node = tabs->node;
    if (node->desc.overflow_x == 0) return;
    float delta = (float)(fabs(dx) > fabs(dy) ? dx : dy);
    float scale = node->window->ui_scale > 0.0f ? node->window->ui_scale : 1.0f;
    float offset = node->scroll_x - delta * CA_WHEEL_SCROLL_PX * scale;
    offset = fminf(fmaxf(offset, 0.0f), ca_scrollbar_max_x(node));
    if (offset == node->scroll_x) return;
    node->scroll_x = offset;
    ca_node_sync_scroll_x_signal(node);
    node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
}

/** Keeps the selected tab inside the visible strip after selection or rebuilding. */
static void tabbar_reveal_active(Ca_TabBar *tabs)
{
    Ca_Node *node = tabs->node;
    if (!node || node->desc.overflow_x == 0 || node->w <= 0.0f || tabs->active < 0 || tabs->active >= tabs->count) return;
    float left = 0.0f;
    for (int i = 0; i < tabs->active; ++i) {
        if (!tabs->tab_nodes[i] || tabs->tab_nodes[i]->desc.width <= 0.0f) return;
        left += tabs->tab_nodes[i]->desc.width + node->desc.gap;
    }
    Ca_Node *tab = tabs->tab_nodes[tabs->active];
    if (!tab || tab->desc.width <= 0.0f) return;
    float width = node->w - node->desc.padding_left - node->desc.padding_right;
    if (width <= 0.0f) return;
    float right = left + tab->desc.width;
    float offset = node->scroll_x;
    if (right > offset + width) offset = right - width;
    if (left < offset) offset = left;
    offset = fmaxf(offset, 0.0f);
    if (offset == node->scroll_x) return;
    node->scroll_x = offset;
    ca_node_sync_scroll_x_signal(node);
    node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
}

/* Writes the indicator's current rect into its descriptors (live and CSS-base). */
static void tabbar_indicator_place(Ca_TabBar *tb)
{
    Ca_Node *ind = tb->indicator;
    if (!ind) return;
    Ca_NodeDesc *targets[2] = { &ind->desc, &ind->base_desc };
    for (int i = 0; i < 2; ++i) {
        Ca_NodeDesc *d = targets[i];
        d->position         = CA_POSITION_ABSOLUTE;
        d->position_offsets = 1u | 4u;
        d->position_percent = 0;
        d->pos_x            = tb->ind_cur[0];
        d->pos_y            = tb->ind_cur[1];
        d->width            = tb->ind_cur[2];
        d->height           = tb->ind_cur[3];
        d->width_pct        = false;
        d->height_pct       = false;
        d->no_hover         = true;
        d->hidden           = !tb->ind_valid;
    }
}

/**
 * Sets the indicator's current rect at progress t of a slide.
 *
 * With stretch 0 the pill moves rigidly along its CSS easing curve. With
 * stretch s > 0 the edge facing the direction of travel launches early and
 * the trailing edge lags and then catches up, so the pill stretches
 * mid-flight and relaxes on arrival (an easing that overshoots, such as
 * ease-out-back, makes it overshoot too); its height squashes while
 * stretched.
 *
 * @param tb Tab bar owning the indicator; ind_from / ind_to and the frozen
 *           ind_easing / ind_bezier / ind_stretch define the slide.
 * @param t  Linear progress in [0, 1]; 1 lands exactly on ind_to.
 */
static void tabbar_indicator_stretch(Ca_TabBar *tb, float t)
{
    if (t >= 1.0f) {
        memcpy(tb->ind_cur, tb->ind_to, sizeof(tb->ind_cur));
        return;
    }
    const float s = tb->ind_stretch;
    const float lead_p = fminf(t / (1.0f - 0.38f * fminf(s, 1.0f)), 1.0f);
    const float lag_delay = 0.14f * fminf(s, 1.0f);
    const float lag_p = fmaxf(0.0f, (t - lag_delay) / (1.0f - lag_delay));
    const float lead = ca_easing_eval(&tb->ind_easing, lead_p);
    const float lag  = ca_easing_eval(&tb->ind_easing, lag_p);

    const float from_l = tb->ind_from[0], from_r = tb->ind_from[0] + tb->ind_from[2];
    const float to_l   = tb->ind_to[0],   to_r   = tb->ind_to[0] + tb->ind_to[2];
    const bool rightward = (to_l + to_r) >= (from_l + from_r);
    const float l = from_l + (to_l - from_l) * (rightward ? lag : lead);
    const float r = from_r + (to_r - from_r) * (rightward ? lead : lag);
    const float min_w = fminf(tb->ind_from[2], tb->ind_to[2]) * 0.6f;

    const float rest_w = tb->ind_from[2] + (tb->ind_to[2] - tb->ind_from[2]) * lag;
    const float stretch = fmaxf(0.0f, ((r - l) - rest_w) / fmaxf(rest_w, 1.0f));
    const float squash = 1.0f / (1.0f + 0.35f * s * fminf(stretch, 1.0f));
    const float from_cy = tb->ind_from[1] + tb->ind_from[3] * 0.5f;
    const float to_cy   = tb->ind_to[1] + tb->ind_to[3] * 0.5f;
    const float cy = from_cy + (to_cy - from_cy) * lag;
    const float h = (tb->ind_from[3] + (tb->ind_to[3] - tb->ind_from[3]) * lag) * squash;

    tb->ind_cur[0] = l;
    tb->ind_cur[2] = fmaxf(r - l, min_w);
    tb->ind_cur[3] = h;
    tb->ind_cur[1] = cy - h * 0.5f;
}

bool ca_tabbar_tick(Ca_Window *win, double now)
{
    bool busy = false;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->tabbar_pool); ++i) {
        Ca_TabBar *tb = CA_POOL_AT(win->tabbar_pool, Ca_TabBar, i);
        if (!tb->in_use || !tb->indicator || !tb->node || !tb->node->in_use) continue;

        const Ca_Node *bar = tb->node;
        const Ca_Node *tab = (tb->active >= 0 && tb->active < tb->count && tb->tab_nodes)
                           ? tb->tab_nodes[tb->active] : NULL;
        if (!tab || !tab->in_use || tab->w <= 0.0f || tab->h <= 0.0f) {
            /* Freshly rebuilt tabs have no rect until layout runs. */
            if (tb->count > 0 && tb->ind_wait < 3) { tb->ind_wait++; busy = true; }
            continue;
        }
        tb->ind_wait = 0;

        const float target[4] = {
            tab->x - (bar->x + bar->desc.padding_left) + bar->scroll_x,
            tab->y - (bar->y + bar->desc.padding_top),
            tab->w, tab->h,
        };
        bool moved = false;
        for (int k = 0; k < 4; ++k)
            if (fabsf(target[k] - tb->ind_to[k]) > 0.5f) moved = true;

        bool changed = false;
        if (!tb->ind_valid) {
            memcpy(tb->ind_to, target, sizeof(target));
            memcpy(tb->ind_cur, target, sizeof(target));
            tb->ind_valid = true;
            tb->ind_anim  = false;
            changed = true;
        } else if (moved) {
            memcpy(tb->ind_from, tb->ind_cur, sizeof(tb->ind_cur));
            memcpy(tb->ind_to, target, sizeof(target));
            tb->ind_start = now;
            tb->ind_anim  = true;
            /* The slide's feel comes from the indicator's `transition` on `left`. */
            const Ca_Node *ind = tb->indicator;
            const Ca_TransitionSpec *spec = ca_motion_find_spec(ind, CA_CSS_PROP_LEFT);
            const bool styled = spec && spec->duration > 0.0f;
            tb->ind_duration = styled ? spec->duration : (float)CA_TABBAR_SLIDE_SECONDS;
            tb->ind_delay    = styled ? spec->delay : 0.0f;
            tb->ind_easing   = styled ? spec->easing
                                      : (Ca_EasingDef){ CA_EASING_BEZIER, { 0.0f, 0.0f, 0.58f, 1.0f } };
            tb->ind_stretch  = ind->transition_stretch;
        }
        if (tb->ind_anim) {
            float t = (float)((now - tb->ind_start - tb->ind_delay) / tb->ind_duration);
            if (t >= 1.0f) { t = 1.0f; tb->ind_anim = false; }
            if (t < 0.0f) t = 0.0f;
            tabbar_indicator_stretch(tb, t);
            changed = true;
            if (tb->ind_anim) busy = true;
        }
        if (changed) {
            tabbar_indicator_place(tb);
            tb->indicator->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
        }
    }
    return busy;
}

Ca_TabBar *ca_tabs(const Ca_TabBarDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.direction = CA_DIR_ROW;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_TABBAR, CA_ELEM_TABBAR, id, &reused);
    if (!node) return NULL;

    Ca_TabBar *tb = NULL;
    if (reused && node->widget_type == CA_WIDGET_TABBAR && node->widget)
        tb = (Ca_TabBar *)node->widget;
    if (!tb) {
        tb = alloc_tabbar(g_ctx.window);
        if (!tb) return NULL;
        if (!ca_dyn_array_init(&tb->tab_node_storage, sizeof(Ca_Node *)) ||
            !ca_dyn_array_init(&tb->label_storage, sizeof(Ca_OptionText)) ||
            !ca_dyn_array_init(&tb->text_color_storage, sizeof(uint32_t))) {
            ca_dyn_array_destroy(&tb->text_color_storage);
            ca_dyn_array_destroy(&tb->label_storage);
            ca_dyn_array_destroy(&tb->tab_node_storage);
            ca_pool_release(&g_ctx.window->tabbar_pool, tb);
            return NULL;
        }
        tb->in_use = true;
        node->widget_type = CA_WIDGET_TABBAR;
        node->widget = tb;
    }

    tb->node = node;
    tb->in_use = true;
    WIDGET_SET(node, reused, tb->active, desc->active);
    {
        int new_count = desc->count > 0 && desc->labels ? desc->count : 0;
        if (!ca_dyn_array_reserve(&tb->tab_node_storage, (size_t)new_count) ||
            !ca_dyn_array_reserve(&tb->label_storage, (size_t)new_count) ||
            !ca_dyn_array_reserve(&tb->text_color_storage, (size_t)new_count) ||
            !ca_dyn_array_resize(&tb->tab_node_storage, (size_t)new_count) ||
            !ca_dyn_array_resize(&tb->label_storage, (size_t)new_count) ||
            !ca_dyn_array_resize(&tb->text_color_storage, (size_t)new_count))
            return tb;
        tb->tab_nodes = tb->tab_node_storage.data;
        tb->labels = tb->label_storage.data;
        tb->text_colors = tb->text_color_storage.data;
        WIDGET_SET(node, reused, tb->count, new_count);
        for (int i = 0; i < tb->count; ++i) {
            WIDGET_SET_TEXT(node, reused, tb->labels[i], CA_OPTION_TEXT_MAX, desc->labels[i]);
            tb->tab_nodes[i] = NULL;
            tb->text_colors[i] = 0u;
        }
    }
    tb->on_change = desc->on_change;
    tb->change_data = desc->change_data;
    tb->closable = desc->closable;
    tb->on_close = desc->on_close;
    tb->close_data = desc->close_data;
    tb->on_drag_start = desc->on_drag_start;
    tb->on_drag = desc->on_drag;
    tb->on_drag_end = desc->on_drag_end;
    tb->drag_data = desc->drag_data;
    node->drag_fn_start = tb->on_drag_start ? (void *)tabbar_drag_start : NULL;
    node->drag_fn_move = tb->on_drag ? (void *)tabbar_drag_move : NULL;
    node->drag_fn_end = tb->on_drag_end ? (void *)tabbar_drag_end : NULL;
    node->drag_data = node;
    snprintf(tb->tab_style, sizeof(tb->tab_style), "%s", desc->tab_style ? desc->tab_style : "");

    if (desc->hidden)   node->desc.hidden   = true;
    if (desc->disabled) node->desc.disabled = true;
    if (desc->no_hover) node->desc.no_hover = true;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_TABBAR, desc->style, id, &dummy, NULL);

    node->scroll_fn = node->desc.overflow_x ? (void *)tabbar_scroll : NULL;
    node->scroll_data = tb;
    ca_node_trim_children(node, 0);

    tb->indicator = NULL;
    if (desc->indicator_style && desc->indicator_style[0]) {
        Ca_NodeDesc ind_nd = {0};
        Ca_Node *ind = ca_node_add(node, &ind_nd);
        if (ind) {
            uint32_t unused_color = 0;
            apply_css(ind, &ind->desc, CA_ELEM_DIV, desc->indicator_style, NULL, &unused_color, NULL);
            tb->indicator = ind;
            tabbar_indicator_place(tb);
        }
    }

    for (int i = 0; i < tb->count; ++i) {
        Ca_NodeDesc tnd = {0};
        tnd.font_size = node->desc.font_size;
        Ca_Node *tab_node = ca_node_add(node, &tnd);
        if (!tab_node) continue;
        tab_node->widget_type = CA_WIDGET_TABBAR;
        tab_node->widget      = tb;
        tb->tab_nodes[i] = tab_node;

        char classes[CA_NODE_CLASS_MAX];
        tabbar_tab_classes(tb, i == tb->active, classes);
        uint32_t text_color = 0;
        apply_css(tab_node, &tab_node->desc, CA_ELEM_TAB, classes, NULL, &text_color, NULL);

        /* Width follows the CSS-resolved font and padding; the safety margin
           keeps glyph overhang from clipping the last character. */
        Ca_NodeDesc *td = &tab_node->desc;
        if (tb->closable) {
            td->padding_right += ca_tab_close_zone(tab_node);
            tab_node->base_desc.padding_right = td->padding_right;
        }
        float tw = ca_measure_text_px(g_ctx.window, tb->labels[i], td->font_size);
        float min_w = (tw > 0.0f ? tw : s(40.0f)) + td->padding_left + td->padding_right + s(8.0f);
        if (desc->tabs_fill) {
            td->width = 0.0f;
            td->min_w = min_w;
            td->flex_grow = 1.0f;
            td->flex_shrink = 1.0f;
        } else {
            td->width = min_w;
        }
        if (tb->on_drag_start || tb->on_drag || tb->on_drag_end) {
            tab_node->drag_fn_start = tb->on_drag_start ? (void *)tabbar_drag_start : NULL;
            tab_node->drag_fn_move  = tb->on_drag ? (void *)tabbar_drag_move : NULL;
            tab_node->drag_fn_end   = tb->on_drag_end ? (void *)tabbar_drag_end : NULL;
            tab_node->drag_data     = tab_node;
        }
        tab_node->base_desc.width       = td->width;
        tab_node->base_desc.min_w       = td->min_w;
        tab_node->base_desc.flex_grow   = td->flex_grow;
        tab_node->base_desc.flex_shrink = td->flex_shrink;
    }
    tabbar_reveal_active(tb);
    return tb;
}

int ca_tabs_active(const Ca_TabBar *t)
{
    assert(t && t->in_use);
    return t->active;
}

bool ca_tabs_tab_rect(const Ca_TabBar *t, int index,
                      float *x, float *y, float *w, float *h)
{
    if (!t || !t->in_use || index < 0 || index >= t->count || !t->tab_nodes[index]) return false;
    const Ca_Node *tab = t->tab_nodes[index];
    if (x) *x = tab->x;
    if (y) *y = tab->y;
    if (w) *w = tab->w;
    if (h) *h = tab->h;
    return true;
}

void ca_tabs_set_active(Ca_TabBar *t, int index)
{
    assert(t && t->in_use);
    if (index < 0 || index >= t->count) return;
    if (index == t->active) { tabbar_reveal_active(t); return; }
    tabbar_activate(t, index);
    tabbar_reveal_active(t);
    if (t->on_change) t->on_change(t, t->change_data);
}

/* ============================================================
   PUBLIC — Tree view
   ============================================================ */

void ca_tree_begin(const Ca_DivDesc *desc)
{
    assert(g_ctx.active);
    Ca_NodeDesc nd = div_to_nd(desc);
    nd.direction = CA_DIR_COLUMN;
    if (nd.gap <= 0.0f) nd.gap = s(1.0f);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_TREE, id, &reused);
    assert(node);
    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_TREE,
              desc ? desc->style : NULL, id, &dummy, NULL);
    ctx_push_mode(node, ctx_top_reconcile());
}


Ca_TreeNode *ca_tree_node_begin(const Ca_TreeNodeDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.direction = CA_DIR_COLUMN;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_TREENODE, CA_ELEM_TREENODE, id, &reused);
    if (!node) return NULL;

    Ca_TreeNode *tn = NULL;
    if (reused && node->widget_type == CA_WIDGET_TREENODE && node->widget)
        tn = (Ca_TreeNode *)node->widget;
    if (!tn) {
        tn = alloc_treenode(g_ctx.window);
        if (!tn) return NULL;
        memset(tn, 0, sizeof(*tn));
        tn->in_use = true;
        node->widget_type = CA_WIDGET_TREENODE;
        node->widget = tn;
    }

    tn->node = node;
    tn->in_use = true;
    if (!reused) tn->expanded = desc->expanded;
    tn->text_color = 0;
    WIDGET_SET_TEXT(node, reused, tn->text, CA_LABEL_TEXT_MAX, desc->text);
    tn->on_toggle = desc->on_toggle;
    tn->toggle_data = desc->toggle_data;
    WIDGET_SET(node, reused, tn->is_leaf, desc->is_leaf);
    WIDGET_SET_TEXT(node, reused, tn->icon, sizeof(tn->icon), desc->icon);
    WIDGET_SET(node, reused, tn->icon_color, desc->icon_color);

    if (desc->hidden) node->desc.hidden = true;

    /* Inherit hidden state from a collapsed ancestor tree-node.  The click
       handler updates desc.hidden directly on children for immediate
       feedback, but claim_child resets node->desc on every rebuild — without
       this propagation, any builder re-run (reactive flush, hover-induced
       repaint with rebuild, etc.) would silently un-hide nested rows of a
       collapsed parent and lay them out on top of sibling rows. */
    {
        Ca_Node *pp = node->parent;
        while (pp) {
            if (pp->widget_type == CA_WIDGET_TREENODE && pp->widget) {
                Ca_TreeNode *ptn = (Ca_TreeNode *)pp->widget;
                if (!ptn->expanded) { node->desc.hidden = true; break; }
            }
            pp = pp->parent;
        }
    }

    /* Compute depth from parent chain (count tree node ancestors) */
    tn->depth = 0;
    Ca_Node *p = node->parent;
    while (p) {
        if (p->elem_type == CA_ELEM_TREENODE) tn->depth++;
        p = p->parent;
    }

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_TREENODE, desc->style, id, &tn->text_color, NULL);

    /* Create a header row node for the clickable label */
    Ca_NodeDesc hdr = {0};
    hdr.direction    = CA_DIR_ROW;
    /* The CSS height is meant for the header row, not the container.
       Lift it off the container so it auto-sizes when expanded. */
    hdr.height       = node->desc.height > 0.0f ? node->desc.height : s(20.0f);
    node->desc.height = 0.0f;
    hdr.font_size    = node->desc.font_size;  /* inherit from CSS */
    hdr.font_bold    = node->desc.font_bold;  /* inherit from CSS */
    hdr.padding_left = s(16.0f) * (float)tn->depth;
    hdr.text_align   = 0; /* left-aligned */
    /* Sensible defaults — CSS can override via the tree node style */
    hdr.corner_radius = 0.0f;
    Ca_Node *hdr_node = NULL;
    if (reused && node->child_count > 0)
        hdr_node = node->children[0];
    if (!hdr_node)
        hdr_node = ca_node_add(node, &hdr);

    /* Tag the header row with a built-in "tree-row" class so user CSS can
       give every tree row uniform hover/focus/active feedback without
       knowing the container's class name. The user may append additional
       row classes via desc->row_style. Re-resolve CSS on the header so
       :hover etc. actually paint on the correct (innermost) node. */
    if (hdr_node) {
        char row_classes[CA_NODE_CLASS_MAX];
        if (desc->row_style && desc->row_style[0])
            snprintf(row_classes, sizeof(row_classes), "tree-row %s", desc->row_style);
        else
            snprintf(row_classes, sizeof(row_classes), "tree-row");

        /* Snapshot the OLD CSS-resolved desc (from previous frame), then
           bare-assign the sparse inline desc.  apply_css resolves CSS for
           the current frame (including :hover / :focus / :active state)
           and diffs the post-CSS desc against the snapshot, marking
           CONTENT/LAYOUT dirty only when visuals actually changed.
           For newly added nodes the snapshot equals the just-assigned
           sparse desc, which is fine — new nodes are dirty via
           ca_node_add. */
        s_pre_css_desc = hdr_node->desc;
        s_pre_css_node = hdr_node;
        hdr_node->desc = hdr;
        uint32_t dummy = 0;
        apply_css(hdr_node, &hdr_node->desc, CA_ELEM_DIV, row_classes, NULL, &dummy, NULL);
        hdr_node->drag_fn_start = (void *)desc->on_drag_start;
        hdr_node->drag_fn_move = (void *)desc->on_drag;
        hdr_node->drag_fn_end = (void *)desc->on_drag_end;
        hdr_node->drag_data = desc->drag_data;
    }

    ctx_push_mode(node, ctx_top_reconcile());
    if (ctx_top_reconcile())
        *ctx_top_cursor() = 1;
    return tn;
}

bool ca_tree_node_screen_rect(const Ca_TreeNode *node,
                              float *x, float *y,
                              float *width, float *height)
{
    if (!node || !node->in_use || !node->node || node->node->child_count == 0)
        return false;
    const Ca_Node *row = node->node->children[0];
    if (!row || row->desc.hidden || row->w <= 0.0f || row->h <= 0.0f)
        return false;
    if (x) *x = row->x;
    if (y) *y = row->y;
    if (width) *width = row->w;
    if (height) *height = row->h;
    return true;
}

void ca_tree_node_set_drop_indicator(Ca_TreeNode *node,
                                     Ca_TreeDropIndicator indicator,
                                     uint32_t color)
{
    if (!node || !node->in_use || !node->node || node->node->child_count == 0)
        return;
    Ca_Node *row = node->node->children[0];
    if (!row || !row->in_use) return;
    row->tree_drop_indicator = (uint8_t)indicator;
    row->tree_drop_color = color;
    row->dirty |= CA_DIRTY_CONTENT;
}


bool ca_tree_node_expanded(const Ca_TreeNode *n)
{
    assert(n && n->in_use);
    return n->expanded;
}

void ca_tree_node_set_expanded(Ca_TreeNode *n, bool expanded)
{
    assert(n && n->in_use && n->node);
    if (n->expanded == expanded) return;
    n->expanded = expanded;
    /* Mirror the hide/show logic from the click handler */
    for (uint32_t ci = 1; ci < n->node->child_count; ++ci) {
        n->node->children[ci]->desc.hidden = !expanded;
        n->node->children[ci]->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
    }
    n->node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
}

/* ============================================================
   PUBLIC — Table
   ============================================================ */

void ca_table_begin(const Ca_TableDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.direction = CA_DIR_COLUMN;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_TABLE, CA_ELEM_TABLE, id, &reused);
    if (!node) return;

    Ca_Table *tbl = NULL;
    if (reused && node->widget_type == CA_WIDGET_TABLE && node->widget)
        tbl = (Ca_Table *)node->widget;
    if (!tbl) {
        tbl = alloc_table(g_ctx.window);
        if (!tbl) return;
        if (!ca_dyn_array_init(&tbl->column_width_storage, sizeof(float))) {
            ca_pool_release(&g_ctx.window->table_pool, tbl);
            return;
        }
        tbl->in_use = true;
        node->widget_type = CA_WIDGET_TABLE;
        node->widget = tbl;
    }

    tbl->node = node;
    tbl->in_use = true;
    tbl->column_count = desc->column_count > 0 ? desc->column_count : 0;
    if (!ca_dyn_array_resize(&tbl->column_width_storage,
                             (size_t)tbl->column_count))
        return;
    tbl->column_widths = tbl->column_width_storage.data;
    for (int i = 0; i < tbl->column_count; ++i)
        tbl->column_widths[i] = desc->column_widths ? s(desc->column_widths[i]) : s(80.0f);

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_TABLE, desc->style, id, &dummy, NULL);
    ctx_push_mode(node, ctx_top_reconcile());
}


void ca_table_row_begin(const Ca_DivDesc *desc)
{
    assert(g_ctx.active);
    Ca_NodeDesc nd = div_to_nd(desc);
    nd.direction = CA_DIR_ROW;
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : (desc ? desc->id : NULL);
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_NONE, CA_ELEM_TABLE_ROW, id, &reused);
    assert(node);
    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_TABLE_ROW,
              desc ? desc->style : NULL, id, &dummy, NULL);

    /* Apply column widths from the table ancestor */
    Ca_Node *p = node->parent;
    while (p) {
        if (p->elem_type == CA_ELEM_TABLE) break;
        p = p->parent;
    }

    ctx_push_mode(node, ctx_top_reconcile());
}


void ca_table_cell(const Ca_TextDesc *desc)
{
    assert(g_ctx.active && desc);

    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    /* Find the table ancestor and look up column width */
    Ca_Node *row = ctx_top();
    Ca_Node *tbl_node = row->parent;
    float cell_w = s(80.0f);
    if (tbl_node && tbl_node->elem_type == CA_ELEM_TABLE) {
        /* Find this table's pool entry to get column widths */
        Ca_Window *win = g_ctx.window;
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->table_pool); ++i) {
            Ca_Table *t = CA_POOL_AT(win->table_pool, Ca_Table, i);
            if (t->in_use && t->node == tbl_node) {
                int col = (int)row->child_count;
                if (col < t->column_count) cell_w = t->column_widths[col];
                break;
            }
        }
    }

    Ca_NodeDesc nd = {0};
    nd.width = cell_w;
    nd.height = s(24.0f);
    nd.padding_left = s(4.0f);
    nd.padding_right = s(4.0f);

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_LABEL, CA_ELEM_TABLE_CELL, id, &reused);
    if (!node) return;

    Ca_Label *lbl = NULL;
    if (reused && node->widget_type == CA_WIDGET_LABEL && node->widget)
        lbl = (Ca_Label *)node->widget;
    if (!lbl) {
        lbl = alloc_label(g_ctx.window);
        if (!lbl) return;
        memset(lbl, 0, sizeof(*lbl));
        lbl->in_use = true;
        node->widget_type = CA_WIDGET_LABEL;
        node->widget = lbl;
    }

    lbl->node = node;
    lbl->in_use = true;
    lbl->color = desc->color;
    lbl->inline_color = desc->color;
    WIDGET_SET_TEXT(node, reused, lbl->text, CA_LABEL_TEXT_MAX, desc->text);

    apply_css(node, &node->desc, CA_ELEM_TABLE_CELL, desc->style, id, &lbl->color, NULL);
}

/* ============================================================
   PUBLIC — Tooltip (attach to previously created element)
   ============================================================ */

static Ca_Tooltip *tooltip_for_node(Ca_Node *target, const Ca_TooltipDesc *desc)
{
    assert(g_ctx.active && desc);
    if (!target) return NULL;

    /* Reuse an existing tooltip already bound to this node so that
       reconcile rebuilds don't exhaust the pool each frame. */
    Ca_Tooltip *tt = NULL;
    Ca_Window  *win = g_ctx.window;
    if (win && ca_pool_slot_count(&win->tooltip_pool) > 0) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->tooltip_pool); ++i) {
            Ca_Tooltip *t = CA_POOL_AT(win->tooltip_pool, Ca_Tooltip, i);
            if (t->in_use && t->node == target) { tt = t; break; }
        }
    }
    if (!tt) tt = alloc_tooltip(win);
    if (!tt) return NULL;

    tt->node = target;
    tt->in_use = true;
    if (desc->text)  snprintf(tt->text,  CA_LABEL_TEXT_MAX, "%s", desc->text);
    else tt->text[0] = '\0';
    if (desc->style) snprintf(tt->style, CA_NODE_CLASS_MAX, "%s", desc->style);
    else tt->style[0] = '\0';

    /* Resolve CSS font-size once here (widget build time) rather than every
       frame in the renderer.  A one-element proxy node is used so that the
       same ca_style_resolve path used by every other widget applies. */
    tt->font_size = 0.0f;
    Ca_Instance *instance = win ? win->instance : NULL;
    if (instance && (instance->system_stylesheet || instance->stylesheet)) {
        Ca_Node proxy;
        memset(&proxy, 0, sizeof(proxy));
        proxy.in_use = true;
        proxy.window = win;
        if (tt->style[0])
            snprintf(proxy.classes, CA_NODE_CLASS_MAX, "%s", tt->style);
        Ca_ResolvedStyle rs;
        memset(&rs, 0, sizeof(rs));
        ca_style_resolve_layers(instance->system_stylesheet, instance->stylesheet,
                                &proxy, CA_ELEM_TOOLTIP, proxy.classes, &rs);
        tt->font_size = rs.font_size; /* 0 if no rule matched */
    }

    return tt;
}

Ca_Tooltip *ca_tooltip(const Ca_TooltipDesc *desc)
{
    assert(g_ctx.active && desc);

    Ca_Node *target = ctx_attachment_target(false);
    if (!target) return NULL;

    return tooltip_for_node(target, desc);
}

Ca_Tooltip *ca_tooltip_for_widget(void *widget, const Ca_TooltipDesc *desc)
{
    assert(g_ctx.active && desc);
    if (!widget) return NULL;
    Ca_Node *target = *(Ca_Node **)widget;
    return tooltip_for_node(target, desc);
}

void ca_tooltip_set_text(Ca_Tooltip *tooltip, const char *text)
{
    if (!tooltip || !tooltip->in_use) return;
    const char *next_text = text ? text : "";
    if (strcmp(tooltip->text, next_text) == 0) return;
    snprintf(tooltip->text, CA_LABEL_TEXT_MAX, "%s", next_text);
    if (tooltip->node)
        tooltip->node->dirty |= CA_DIRTY_CONTENT;
}

/* ============================================================
   PUBLIC — Menu bar
   ============================================================ */

void ca_menubar_dropdown_geometry(Ca_Window *win,
                                  const Ca_Node *header,
                                  float menu_w,
                                  float menu_h,
                                  float *out_x,
                                  float *out_y)
{
    float x = header ? header->x : 0.0f;
    float y = header ? header->y + header->h : 0.0f;
    float window_w = win && win->root ? win->root->w : 0.0f;
    float window_h = win && win->root ? win->root->h : 0.0f;
    if (window_w > 0.0f && x + menu_w > window_w) x = window_w - menu_w;
    if (window_h > 0.0f && y + menu_h > window_h) y = window_h - menu_h;
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
}

void ca_menubar_submenu_geometry(Ca_Window *win,
                                 float drop_x,
                                 float drop_y,
                                 float menu_w,
                                 float sub_w,
                                 float sub_h,
                                 float parent_offset_y,
                                 float *out_x,
                                 float *out_y)
{
    float window_w = win && win->root ? win->root->w : 0.0f;
    float window_h = win && win->root ? win->root->h : 0.0f;
    float x = drop_x + menu_w;
    float y = drop_y + parent_offset_y;
    if (window_w > 0.0f && x + sub_w > window_w) x = drop_x - sub_w;
    if (window_h > 0.0f && y + sub_h > window_h) y = window_h - sub_h;
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
}

Ca_MenuBar *ca_menu_bar(const Ca_MenuBarDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    /* Bar container — dimensions and styling driven by CSS */
    Ca_NodeDesc nd = {0};
    nd.direction = CA_DIR_ROW;

    bool reused = false;
    Ca_Node *bar = claim_child(&nd, CA_WIDGET_MENUBAR, CA_ELEM_DIV, id, &reused);
    if (!bar) return NULL;

    Ca_MenuBar *mb = NULL;
    if (reused && bar->widget_type == CA_WIDGET_MENUBAR && bar->widget)
        mb = (Ca_MenuBar *)bar->widget;
    if (!mb) {
        mb = alloc_menubar(g_ctx.window);
        if (!mb) return NULL;
        memset(mb, 0, sizeof(*mb));
        mb->in_use = true;
        bar->widget_type = CA_WIDGET_MENUBAR;
        bar->widget = mb;
    }

    mb->node = bar;
    mb->in_use = true;
    mb->active_menu = -1;
    mb->hover_item = -1;
    mb->hover_sub_item = -1;
    int requested_menus = desc->menu_count > 0 && desc->menus
        ? desc->menu_count : 0;
    if (!ca_menu_storage_resize(&mb->menu_storage, &mb->menus,
                                (size_t)requested_menus))
        return mb;
    mb->menu_count = requested_menus;

    /* Caller overrides; 0 resolves to the `--ca-*` palette at paint time. */
    mb->header_highlight = desc->header_highlight;
    mb->dropdown_bg      = desc->dropdown_bg;
    mb->dropdown_border  = desc->dropdown_border;
    mb->dropdown_hover   = desc->dropdown_hover;
    mb->dropdown_text    = desc->dropdown_text;
    mb->text_color       = desc->text_color;

    uint32_t dummy = 0;
    apply_css(bar, &bar->desc, CA_ELEM_DIV, desc->style, id, &dummy, NULL);
    /* Inline fallback: apply bar_height when no CSS class governs it */
    if (!desc->style && desc->bar_height > 0.0f) {
        bar->desc.height      = desc->bar_height;
        bar->desc.align_items = CA_ALIGN_CENTER;
    }

    ca_node_trim_children(bar, 0);

    for (int mi = 0; mi < mb->menu_count; ++mi) {
        const Ca_MenuDesc *mdesc = &desc->menus[mi];
        Ca_MenuBarMenu *menu = &mb->menus[mi];

        if (mdesc->label)
            snprintf(menu->label, CA_MENU_LABEL_MAX, "%s", mdesc->label);
        int item_count = mdesc->item_count > 0 && mdesc->items
            ? mdesc->item_count : 0;
        if (!ca_menu_item_storage_resize(menu, (size_t)item_count))
            continue;
        menu->active_sub = -1;
        for (int ii = 0; ii < menu->item_count; ++ii) {
            if (mdesc->items[ii].label)
                snprintf(menu->items[ii].label, CA_MENU_LABEL_MAX, "%s",
                         mdesc->items[ii].label);
            menu->items[ii].action      = mdesc->items[ii].action;
            menu->items[ii].action_data = mdesc->items[ii].action_data;
            menu->items[ii].separator   = mdesc->items[ii].separator;
            int nsub = mdesc->items[ii].sub_item_count > 0 &&
                       mdesc->items[ii].sub_items
                ? mdesc->items[ii].sub_item_count : 0;
            if (!ca_menu_sub_item_storage_resize(&menu->items[ii],
                                                 (size_t)nsub))
                continue;
            if (nsub > 0 && mdesc->items[ii].sub_items) {
                for (int si = 0; si < nsub; si++) {
                    const Ca_MenuItemDesc *sd = &mdesc->items[ii].sub_items[si];
                    if (sd->label)
                        snprintf(menu->items[ii].sub_items[si].label,
                                 CA_MENU_LABEL_MAX, "%s", sd->label);
                    menu->items[ii].sub_items[si].action      = sd->action;
                    menu->items[ii].sub_items[si].action_data = sd->action_data;
                }
            }
        }

        /* Header node — padding & alignment via caller-supplied item_style */
        Ca_NodeDesc hnd = {0};

        Ca_Node *hdr = ca_node_add(bar, &hnd);
        if (!hdr) continue;

        uint32_t header_color = 0u;
        apply_css(hdr, &hdr->desc, CA_ELEM_DIV, desc->item_style, NULL,
                  &header_color, NULL);
        /* Inline fallback: apply padding/font_size when no CSS class governs it */
        if (!desc->item_style) {
            if (desc->item_padding_lr > 0.0f) {
                hdr->desc.padding_left  = desc->item_padding_lr;
                hdr->desc.padding_right = desc->item_padding_lr;
            }
            if (desc->item_font_size > 0.0f)
                hdr->desc.font_size = desc->item_font_size;
        }

        /* Measure label at the font size the header will actually render at,
           not at the font atlas default size.  Measuring at the wrong size
           produces a header that is wider than the rendered text, which makes
           labels appear left-aligned instead of centred. */
        float render_fs = hdr->desc.font_size > 0.0f
                              ? hdr->desc.font_size
                              : (g_ctx.window->instance->font
                                     ? g_ctx.window->instance->font->default_size
                                     : 12.0f);
        float tw = ca_measure_text_px(g_ctx.window, menu->label, render_fs);

        hdr->desc.width = tw + hdr->desc.padding_left + hdr->desc.padding_right;
        /* Header should fill the bar's full vertical extent so that
           `align_items: center` actually has space to centre the label
           in. Without this the header collapses to label height (=
           font_size) and the menu label sits flush against the bar's
           top edge. Only override when neither caller CSS nor an
           explicit desc height has set one. */
        if (hdr->desc.height <= 0.0f && bar->desc.height > 0.0f) {
            hdr->desc.height = bar->desc.height;
        }

        /* Derive dropdown item font size from the header node's CSS font size */
        if (mb->item_font_size <= 0.0f && hdr->desc.font_size > 0.0f)
            mb->item_font_size = hdr->desc.font_size;

        menu->header_node = hdr;

        /* Label inside header.

           lnd.height is set explicitly to the font size so the label
           node hugs the glyph extent rather than auto-filling the
           header's full height. With auto-fill, the text inside the
           label paints at its bbox top, so labels look stuck to the
           top of the bar instead of vertically centred. Sizing the
           label to font_size lets the parent header's
           `align_items: center` line it up on the cross axis the way
           the user expects. */
        Ca_Label *lbl = alloc_label(g_ctx.window);
        if (lbl) {
            Ca_NodeDesc lnd = {0};
            lnd.width     = tw;
            lnd.height    = hdr->desc.font_size > 0.0f
                                ? hdr->desc.font_size : 12.0f;
            lnd.font_size = hdr->desc.font_size; /* render label at CSS-specified size */
            Ca_Node *ln = ca_node_add(hdr, &lnd);
            if (ln) {
                ln->widget_type = CA_WIDGET_LABEL;
                ln->widget = lbl;
                lbl->node = ln;
                lbl->in_use = true;
                lbl->color = header_color ? header_color : mb->text_color;
                snprintf(lbl->text, CA_LABEL_TEXT_MAX, "%s", menu->label);
            }
        }
    }

    return mb;
}

/* ============================================================
   PUBLIC — Context menu (attach to previously created element)
   ============================================================ */

void ca_context_menu(const Ca_CtxMenuDesc *desc)
{
    assert(g_ctx.active && desc);

    Ca_Node *target = ctx_attachment_target(true);

    /* Reuse an existing ctxmenu already bound to this node (reactive
       reconcile rebuilds invoke ca_context_menu every frame on the
       same reused node — without reuse the pool exhausts quickly). */
    Ca_CtxMenu *cm = NULL;
    Ca_Window  *win = g_ctx.window;
    if (win && ca_pool_slot_count(&win->ctxmenu_pool) > 0) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->ctxmenu_pool); ++i) {
            Ca_CtxMenu *c = CA_POOL_AT(win->ctxmenu_pool, Ca_CtxMenu, i);
            if (c->in_use && c->node == target) { cm = c; break; }
        }
    }
    bool reused = (cm != NULL);
    if (!cm) {
        cm = alloc_ctxmenu(win);
        if (cm && !ca_dyn_array_init(&cm->item_storage,
                                     sizeof(Ca_OptionText))) {
            ca_pool_release(&win->ctxmenu_pool, cm);
            cm = NULL;
        }
    }
    if (!cm) return;

    cm->node = target;
    cm->in_use = true;
    if (!reused) {
        cm->open = false;
        cm->hover_index = -1;
    }
    cm->item_count = desc->item_count > 0 && desc->items
        ? desc->item_count : 0;
    if (!ca_dyn_array_resize(&cm->item_storage,
                             (size_t)cm->item_count))
        return;
    cm->items = cm->item_storage.data;
    for (int i = 0; i < cm->item_count; ++i) {
        if (desc->items[i])
            snprintf(cm->items[i], CA_OPTION_TEXT_MAX, "%s", desc->items[i]);
    }
    cm->on_select = desc->on_select;
    cm->select_data = desc->select_data;
    cm->on_open = desc->on_open;
    cm->open_data = desc->open_data;
}

static void update_context_menu_hover(Ca_Window *win, float mx, float my,
                                      float ui_s)
{
    if (!win || ca_pool_slot_count(&win->ctxmenu_pool) == 0) return;

    const float item_h = 24.0f * ui_s;
    const float sep_h = 8.0f * ui_s;
    const float menu_w = 180.0f * ui_s;

    for (uint32_t i = 0; i < ca_pool_slot_count(&win->ctxmenu_pool); ++i) {
        Ca_CtxMenu *cm = CA_POOL_AT(win->ctxmenu_pool, Ca_CtxMenu, i);
        if (!cm->in_use || !cm->open) {
            continue;
        }
        if (cm->node && node_is_ancestor_hidden(cm->node)) {
            continue;
        }

        float menu_h = 6.0f * ui_s;
        for (int mi = 0; mi < cm->item_count; ++mi) {
            const bool is_sep =
                (cm->items[mi][0] == '-' && cm->items[mi][1] == '\0');
            menu_h += is_sep ? sep_h : item_h;
        }

        float x = cm->open_x;
        float y = cm->open_y;
        if (win->sc.extent.width > 0 &&
            x + menu_w > (float)win->sc.extent.width) {
            x = (float)win->sc.extent.width - menu_w;
        }
        if (win->sc.extent.height > 0 &&
            y + menu_h > (float)win->sc.extent.height) {
            y = (float)win->sc.extent.height - menu_h;
        }
        if (x < 0.0f) x = 0.0f;
        if (y < 0.0f) y = 0.0f;

        int hover_index = -1;
        if (mx >= x && mx <= x + menu_w && my >= y && my <= y + menu_h) {
            float item_y = y + 3.0f * ui_s;
            for (int mi = 0; mi < cm->item_count; ++mi) {
                const bool is_sep =
                    (cm->items[mi][0] == '-' && cm->items[mi][1] == '\0');
                const float row_h = is_sep ? sep_h : item_h;
                if (!is_sep && my >= item_y && my <= item_y + row_h) {
                    hover_index = mi;
                    break;
                }
                item_y += row_h;
            }
        }

        if (cm->hover_index != hover_index) {
            cm->hover_index = hover_index;
            if (cm->node) {
                cm->node->dirty |= CA_DIRTY_CONTENT;
            }
        }
    }
}

/* ============================================================
   PUBLIC — Modal / Dialog
   ============================================================ */

Ca_Modal *ca_modal_begin(const Ca_ModalDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    /* The modal takes full parent size, overlay renders in paint */
    nd.hidden = !desc->visible;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_MODAL, CA_ELEM_MODAL, id, &reused);
    if (!node) return NULL;

    Ca_Modal *m = NULL;
    if (reused && node->widget_type == CA_WIDGET_MODAL && node->widget)
        m = (Ca_Modal *)node->widget;
    if (!m) {
        m = alloc_modal(g_ctx.window);
        if (!m) return NULL;
        memset(m, 0, sizeof(*m));
        m->in_use = true;
        node->widget_type = CA_WIDGET_MODAL;
        node->widget = m;
    }

    m->node = node;
    m->in_use = true;
    m->visible = desc->visible;
    m->overlay_color = desc->overlay_color
        ? desc->overlay_color
        : CA_MODAL_OVERLAY_DEFAULT;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_MODAL, desc->style, id, &dummy, NULL);
    ctx_push_mode(node, ctx_top_reconcile());
    return m;
}


void ca_modal_set_visible(Ca_Modal *modal, bool visible)
{
    if (!modal || !modal->in_use) return;
    modal->visible = visible;
    if (modal->node)
        node_set_hidden(modal->node, !visible);
}

/* ============================================================
   PUBLIC — Splitter (resizable split container)
   ============================================================ */

float ca_split_clamp_first_size(const Ca_Splitter *sp, float pane_space, float first_px)
{
    const bool second = sp->fixed_pane == CA_SPLIT_FIXED_SECOND;
    float lo = pane_space * (second ? 1.0f - sp->max_ratio : sp->min_ratio);
    float hi = pane_space * (second ? 1.0f - sp->min_ratio : sp->max_ratio);
    if (sp->fixed_pane != CA_SPLIT_FIXED_NONE && sp->min_fixed_size > 0.0f) {
        lo = sp->min_fixed_size * sp->ui_scale;
        hi = fmaxf(hi, lo);
    }
    if (sp->fixed_pane != CA_SPLIT_FIXED_NONE && sp->max_fixed_size > 0.0f) {
        hi = sp->max_fixed_size * sp->ui_scale;
        lo = fminf(lo, hi);
    }
    float size = second ? pane_space - first_px : first_px;
    size = fminf(fmaxf(size, lo), hi);
    size = fminf(fmaxf(size, 0.0f), pane_space);
    return second ? pane_space - size : size;
}

Ca_Splitter *ca_split_begin(const Ca_SplitDesc *desc)
{
    assert(g_ctx.active && desc);
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    Ca_NodeDesc nd = {0};
    nd.direction = dir_from_int(desc->direction);
    nd.flex_grow = 1.0f;
    /* The splitter itself fills available space by default. */

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_SPLITTER, CA_ELEM_SPLITTER, id, &reused);
    if (!node) return NULL;

    Ca_Splitter *sp = NULL;
    if (reused && node->widget_type == CA_WIDGET_SPLITTER && node->widget)
        sp = (Ca_Splitter *)node->widget;
    if (!sp) {
        sp = alloc_splitter(g_ctx.window);
        if (!sp) return NULL;
        memset(sp, 0, sizeof(*sp));
        sp->in_use = true;
        node->widget_type = CA_WIDGET_SPLITTER;
        node->widget = sp;
    }

    sp->node      = node;
    sp->in_use    = true;
    sp->direction = desc->direction;
    /* The ratio is owned by the splitter widget once the user drags it.
       Only seed it from the desc on initial creation; subsequent rebuilds
       must preserve the dragged value. Callers that need to update the
       ratio programmatically should use ca_split_set_ratio(). */
    if (!reused) {
        sp->ratio = (desc->ratio > 0.0f && desc->ratio < 1.0f) ? desc->ratio : 0.5f;
    }
    sp->min_ratio = (desc->min_ratio > 0.0f) ? desc->min_ratio : 0.1f;
    sp->max_ratio = (desc->max_ratio > 0.0f) ? desc->max_ratio : 0.9f;
    sp->bar_size  = (desc->bar_size > 0.0f)  ? s(desc->bar_size)  : s(4.0f);
    sp->on_resize = desc->on_resize;
    sp->user_data = desc->user_data;
    const float scale = s(1.0f);
    if (reused && sp->ui_scale > 0.0f && sp->ui_scale != scale)
        sp->fixed_px *= scale / sp->ui_scale;
    sp->ui_scale = scale;
    if (sp->min_fixed_size != desc->min_fixed_size || sp->max_fixed_size != desc->max_fixed_size) {
        sp->min_fixed_size = desc->min_fixed_size;
        sp->max_fixed_size = desc->max_fixed_size;
        node->dirty |= CA_DIRTY_LAYOUT;
    }
    if (!reused) {
        const int fixed = desc->fixed_pane;
        sp->fixed_pane = (fixed == CA_SPLIT_FIXED_FIRST || fixed == CA_SPLIT_FIXED_SECOND)
                       ? fixed : CA_SPLIT_FIXED_NONE;
        sp->fixed_px = desc->fixed_size > 0.0f ? s(desc->fixed_size) : 0.0f;
    }
    /* Do NOT reset sp->dragging here — ca_widget_input_pass owns the
       dragging lifecycle.  ca_split_begin runs every frame (builders
       re-run on blink ticks etc.), so unconditionally clearing dragging
       kills an in-progress drag one frame after it starts.  New splitters
       get dragging=false via memset; reused ones must preserve it. */

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_SPLITTER,
              desc->style, id, &dummy, NULL);
    /* A stylesheet `gap` on the splitter widens the gutter between its panes. */
    if (node->desc.gap > 0.0f) sp->bar_size = node->desc.gap;

    ctx_push_mode(node, ctx_top_reconcile());
    return sp;
}


float ca_split_get_ratio(const Ca_Splitter *s)
{
    assert(s && s->in_use);
    return s->ratio;
}

void ca_split_set_ratio(Ca_Splitter *s, float ratio)
{
    assert(s && s->in_use);
    if (ratio < s->min_ratio) ratio = s->min_ratio;
    if (ratio > s->max_ratio) ratio = s->max_ratio;
    s->ratio = ratio;
    /* A fixed pane re-derives its size from the new ratio at next layout. */
    s->fixed_px = 0.0f;
    s->node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
}

void ca_split_set_fixed(Ca_Splitter *s, int fixed_pane, float size)
{
    assert(s && s->in_use);
    if (fixed_pane != CA_SPLIT_FIXED_FIRST && fixed_pane != CA_SPLIT_FIXED_SECOND)
        fixed_pane = CA_SPLIT_FIXED_NONE;
    s->fixed_px = size > 0.0f ? size * (s->ui_scale > 0.0f ? s->ui_scale : 1.0f) : 0.0f;
    s->fixed_pane = fixed_pane;
    s->node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
}

float ca_split_get_pane_size(const Ca_Splitter *s, int pane)
{
    if (!s || !s->in_use || pane < 0 || pane > 1) return 0.0f;
    const float scale = s->ui_scale > 0.0f ? s->ui_scale : 1.0f;
    return s->pane_px[pane] / scale;
}

bool ca_split_is_dragging(const Ca_Splitter *s)
{
    return s && s->in_use && s->dragging;
}

/* ============================================================
   IMAGE — textured quad widget
   ============================================================ */

#include "image.h"

Ca_Image *ca_image_create(Ca_Instance *instance,
                          const uint8_t *pixels, int width, int height)
{
    return ca_image_create_impl(instance, pixels, width, height);
}

void ca_image_destroy(Ca_Instance *instance, Ca_Image *image)
{
    ca_image_destroy_impl(instance, image);
}

void ca_image(const Ca_ImageDesc *desc)
{
    assert(g_ctx.active);
    if (!desc || !desc->image) return;

    Ca_Image *img = desc->image;
    float w = desc->width  > 0 ? s(desc->width)  : (float)img->width;
    float h = desc->height > 0 ? s(desc->height) : (float)img->height;

    Ca_NodeDesc nd = {0};
    nd.width  = w;
    nd.height = h;
    nd.corner_radius = s(desc->corner_radius);

    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;
    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_IMAGE, CA_ELEM_IMAGE, id, &reused);
    if (!node) return;

    if (reused && node->widget != (void *)img)
        node->dirty |= CA_DIRTY_CONTENT;
    node->widget_type = CA_WIDGET_IMAGE;
    node->widget      = (void *)img;

    uint32_t dummy = 0;
    apply_css(node, &node->desc, CA_ELEM_IMAGE, desc->style, id, &dummy, NULL);
}

/* ============================================================
   VIEWPORT — offscreen render target widget
   ============================================================ */

static Ca_Viewport *alloc_viewport(Ca_Window *win)
{
    return ca_pool_acquire(&win->viewport_pool);
}

Ca_Viewport *ca_viewport(const Ca_ViewportDesc *desc)
{
    assert(g_ctx.active);
    if (!desc) return NULL;

    Ca_Window *win = g_ctx.window;
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    float w = desc->width  > 0 ? s(desc->width)  : 0;
    float h = desc->height > 0 ? s(desc->height) : 0;

    Ca_NodeDesc nd = {0};
    nd.width  = w;
    nd.height = h;
    /* Let viewport fill available space when no size is given */
    if (w == 0) nd.flex_grow = 1.0f;
    if (h == 0) nd.flex_grow = 1.0f;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_VIEWPORT, CA_ELEM_DIV, id, &reused);
    if (!node) return NULL;
    if (reused && node->widget_type == CA_WIDGET_VIEWPORT && node->widget) {
        node->desc.hidden = false;
        if (id) snprintf(node->id, CA_NODE_ID_MAX, "%s", id);
        if (desc->style) snprintf(node->classes, CA_NODE_CLASS_MAX, "%s", desc->style);
        return (Ca_Viewport *)node->widget;
    }

    Ca_Viewport *vp = alloc_viewport(win);
    if (!vp) {
        ca_node_remove(node);
        return NULL;
    }
    memset(vp, 0, sizeof(*vp));

    VkFormat fmt = desc->format ? (VkFormat)desc->format : VK_FORMAT_B8G8R8A8_SRGB;

    /* Calculate initial pixel dimensions from content scale */
    float content_scale = 1.0f;
    ca_platform_content_scale(win, &content_scale, NULL);
    uint32_t px_w = (uint32_t)(w * content_scale);
    uint32_t px_h = (uint32_t)(h * content_scale);
    if (px_w < 1) px_w = 64;
    if (px_h < 1) px_h = 64;

    vp->instance    = win->instance;
    vp->node        = node;
    vp->on_render   = desc->on_render;
    vp->render_data = desc->render_data;
    vp->on_resize   = desc->on_resize;
    vp->resize_data = desc->resize_data;
    memcpy(vp->clear_color.float32, desc->clear_color, sizeof desc->clear_color);
    vp->in_use      = true;
    vp->needs_redraw = true;

    if (!ca_viewport_gpu_create(win->instance, vp, px_w, px_h, fmt)) {
        ca_pool_release(&win->viewport_pool, vp);
        ca_node_remove(node);
        return NULL;
    }

    node->widget_type = CA_WIDGET_VIEWPORT;
    node->widget      = (void *)vp;

    if (id)          snprintf(node->id, CA_NODE_ID_MAX, "%s", id);
    if (desc->style) snprintf(node->classes, CA_NODE_CLASS_MAX, "%s", desc->style);

    return vp;
}

/* ============================================================
   WEBVIEW — platform-native web engine hosted over a layout node
   ============================================================ */

Ca_WebView *ca_webview(const Ca_WebViewDesc *desc)
{
    assert(g_ctx.active);
    if (!desc) return NULL;
    if (!ca_webview_supported()) {
        ca_webview_popup_discard(desc->popup);
        return NULL;
    }

    Ca_Window *win = g_ctx.window;
    const char *next_key = consume_next_key();
    const char *id = next_key ? next_key : desc->id;

    float w = desc->width  > 0 ? s(desc->width)  : 0;
    float h = desc->height > 0 ? s(desc->height) : 0;

    Ca_NodeDesc nd = {0};
    nd.width  = w;
    nd.height = h;
    if (w == 0 || h == 0) nd.flex_grow = 1.0f;

    bool reused = false;
    Ca_Node *node = claim_child(&nd, CA_WIDGET_WEBVIEW, CA_ELEM_DIV, id, &reused);
    if (!node) {
        ca_webview_popup_discard(desc->popup);
        return NULL;
    }
    if (reused && node->widget_type == CA_WIDGET_WEBVIEW && node->widget) {
        Ca_WebView *view = node->widget;
        ca_webview_popup_discard(desc->popup);
        node->desc.hidden = false;
        if (id) snprintf(node->id, CA_NODE_ID_MAX, "%s", id);
        if (desc->style) snprintf(node->classes, CA_NODE_CLASS_MAX, "%s", desc->style);
        ca_webview_set_callbacks(view, desc->on_event, desc->on_navigate, desc->user_data);
        return view;
    }

    Ca_WebView *view = ca_pool_acquire(&win->webview_pool);
    if (!view) {
        ca_webview_popup_discard(desc->popup);
        ca_node_remove(node);
        return NULL;
    }
    memset(view, 0, sizeof(*view));
    if (!ca_webview_attach(view, node, desc)) {
        ca_pool_release(&win->webview_pool, view);
        ca_node_remove(node);
        return NULL;
    }

    node->widget_type = CA_WIDGET_WEBVIEW;
    node->widget      = view;
    if (id)          snprintf(node->id, CA_NODE_ID_MAX, "%s", id);
    if (desc->style) snprintf(node->classes, CA_NODE_CLASS_MAX, "%s", desc->style);
    return view;
}

VkCommandBuffer ca_viewport_cmd(Ca_Viewport *viewport)
{
    /* Only valid called from inside the on_render callback (the only actual
       caller — see ca_render_trampoline in qs_gpu.c), where frame_index still
       names the slot currently being recorded — see the frame_index cycling
       comment in ca_viewport_render_all. */
    return viewport ? viewport->frame[viewport->frame_index].cmd : VK_NULL_HANDLE;
}

uint32_t ca_viewport_width(const Ca_Viewport *viewport)
{
    return viewport ? viewport->width : 0;
}

uint32_t ca_viewport_height(const Ca_Viewport *viewport)
{
    return viewport ? viewport->height : 0;
}

VkImage ca_viewport_image(const Ca_Viewport *viewport)
{
    return viewport ? viewport->frame[viewport->frame_index].color_image : VK_NULL_HANDLE;
}

VkImageView ca_viewport_image_view(const Ca_Viewport *viewport)
{
    return viewport ? viewport->frame[viewport->frame_index].color_view : VK_NULL_HANDLE;
}

VkFormat ca_viewport_format(const Ca_Viewport *viewport)
{
    return viewport ? viewport->format : VK_FORMAT_UNDEFINED;
}

uint32_t ca_viewport_frame_index(const Ca_Viewport *viewport)
{
    return viewport ? viewport->frame_index : 0;
}

Ca_Instance *ca_viewport_instance(Ca_Viewport *viewport)
{
    return viewport ? viewport->instance : NULL;
}

void ca_viewport_set_max_dimension(Ca_Viewport *viewport, uint32_t max_dimension)
{
    if (!viewport || viewport->max_dimension == max_dimension) return;
    viewport->max_dimension = max_dimension;
    ca_viewport_request_redraw(viewport);
}

void ca_viewport_set_callbacks(Ca_Viewport *viewport,
                               Ca_ViewportRenderFn on_render, void *render_data,
                               Ca_ViewportResizeFn on_resize, void *resize_data)
{
    if (!viewport) return;
    viewport->on_render   = on_render;
    viewport->render_data = render_data;
    viewport->on_resize   = on_resize;
    viewport->resize_data = resize_data;
}

void ca_viewport_request_redraw(Ca_Viewport *viewport)
{
    if (!viewport) return;
    viewport->needs_redraw = true;
    if (viewport->node) viewport->node->dirty |= CA_DIRTY_CONTENT;
    ca_instance_request_frame_after(viewport->instance, 0);
}

void ca_viewport_screen_rect(const Ca_Viewport *viewport,
                              float *x, float *y, float *w, float *h)
{
    if (!viewport || !viewport->node) {
        if (x) *x = 0; if (y) *y = 0;
        if (w) *w = 0; if (h) *h = 0;
        return;
    }
    if (x) *x = viewport->node->x;
    if (y) *y = viewport->node->y;
    if (w) *w = viewport->node->w;
    if (h) *h = viewport->node->h;
}

/** Returns true when a node participates in an interactive UI gesture. */
static bool node_captures_input(const Ca_Node *node)
{
    if (!node || node_is_ancestor_hidden(node)) return false;
    if (node->drag_fn_start || node->drag_fn_move || node->drag_fn_end ||
        node->scroll_fn)
        return true;
    switch ((Ca_WidgetType)node->widget_type) {
    case CA_WIDGET_BUTTON:
    case CA_WIDGET_TEXT_INPUT:
    case CA_WIDGET_CHECKBOX:
    case CA_WIDGET_RADIO:
    case CA_WIDGET_SLIDER:
    case CA_WIDGET_COLOR_PICKER:
    case CA_WIDGET_TOGGLE:
    case CA_WIDGET_SELECT:
    case CA_WIDGET_TABBAR:
    case CA_WIDGET_TREENODE:
    case CA_WIDGET_MODAL:
    case CA_WIDGET_MENUBAR:
        return true;
    default:
        return false;
    }
}

/** Reports pointer and keyboard ownership for the completed UI input pass. */
void ca_window_input_capture(const Ca_Window *window,
                             bool *out_pointer,
                             bool *out_keyboard)
{
    bool pointer = false;
    bool keyboard = false;
    if (window) {
        for (const Ca_Node *node = window->hovered_node; node; node = node->parent) {
            if (node_captures_input(node) ||
                (node == window->hovered_node &&
                 node->widget_type == CA_WIDGET_SPLITTER)) {
                pointer = true;
                break;
            }
        }
        for (const Ca_Node *node = window->focused_node; node; node = node->parent) {
            if (node->widget_type == CA_WIDGET_TEXT_INPUT ||
                node->widget_type == CA_WIDGET_MODAL) {
                keyboard = true;
                break;
            }
        }
        for (uint32_t i = 0; !keyboard &&
             i < ca_pool_slot_count(&window->modal_pool); ++i) {
            const Ca_Modal *modal =
                CA_POOL_AT_CONST(window->modal_pool, Ca_Modal, i);
            if (modal->in_use && modal->visible && modal->node &&
                !node_is_ancestor_hidden(modal->node))
                keyboard = true;
        }
        if (window->drag_node || window->numeric_drag_input ||
            window->scrollbar_drag_node)
            pointer = true;
        for (uint32_t i = 0; !pointer &&
             i < ca_pool_slot_count(&window->splitter_pool); ++i) {
            const Ca_Splitter *splitter =
                CA_POOL_AT_CONST(window->splitter_pool, Ca_Splitter, i);
            if (splitter->in_use && splitter->dragging)
                pointer = true;
        }
    }
    if (out_pointer) *out_pointer = pointer;
    if (out_keyboard) *out_keyboard = keyboard;
}

bool ca_window_key_consumed(const Ca_Window *window, int key)
{
    return window && key >= 0 && key <= CA_KEY_MENU &&
           window->key_consumed[(int)key];
}

/* ============================================================
   INPUT PASS — hit-test, focus, keyboard
   ============================================================ */

/* Accumulated paint transform for a node, rebuilt by walking to the root.
   Hit-testing is a per-event operation on a single node path, not a
   per-frame walk over the whole tree, so recomputing here keeps the
   transform in exactly one place (paint owns the forward direction) rather
   than caching a second copy on every node that could fall out of sync. */
static Ca_Transform2D node_world_transform(const Ca_Node *n)
{
    if (!n) return ca_transform_identity();
    Ca_Transform2D parent_xf = node_world_transform(n->parent);
    return ca_transform_mul(parent_xf,
                            ca_transform_from_desc(&n->desc, n->x, n->y,
                                                   n->w, n->h));
}

/* True when any node on the path to the root carries a transform.
   point_in_node runs inside pool-wide scans over every node in the window
   (scroll targets, inputs, buttons, ...) on every mouse event, so the
   untransformed case — which is nearly every node, nearly always — must
   stay a plain AABB test with no matrix work and no allocation. This walk
   touches only the cheap desc flags and stops at the first hit. */
static bool node_has_transformed_ancestor(const Ca_Node *n)
{
    for (const Ca_Node *cur = n; cur; cur = cur->parent)
        if (ca_desc_has_transform(&cur->desc)) return true;
    return false;
}

/* True when a window-space point falls inside a node's box.
   Any rotation/scale on the node or its ancestors is undone first, so input
   follows what the user actually sees rather than the untransformed box. */
static bool point_in_node(Ca_Node *n, float px, float py)
{
    if (node_has_transformed_ancestor(n)) {
        Ca_Transform2D xf = node_world_transform(n);
        if (xf.active && !ca_transform_apply_inverse(xf, px, py, &px, &py))
            return false;
    }
    return px >= n->x && px <= n->x + n->w &&
           py >= n->y && py <= n->y + n->h;
}

/* Check that a point is not clipped out by any scroll/hidden ancestor.
   When scroll bakes the offset into child absolute coords, a row scrolled
   above its container can appear at any y on screen.  This walk rejects
   such hits by checking the point is inside every clipping ancestor. */
static bool point_within_clip_ancestors(Ca_Node *n, float px, float py)
{
    Ca_Node *p = n->parent;
    while (p) {
        bool clips = (p->desc.overflow_x != 0 || p->desc.overflow_y != 0);
        if (clips) {
            if (px < p->x ||
                px > p->x + ca_scrollbar_viewport_width(p) ||
                py < p->y ||
                py > p->y + ca_scrollbar_viewport_height(p))
                return false;
        }
        p = p->parent;
    }
    return true;
}

static int node_depth(Ca_Node *n)
{
    int depth = 0;
    while (n) {
        depth++;
        n = n->parent;
    }
    return depth;
}

/* Return the effective rendering z-index for a node: the first non-zero
   z_index found by walking up the ancestor chain (matching how paint.c
   propagates z_index to draw commands via apply_inherited_z). */
static int16_t node_effective_z(Ca_Node *n)
{
    for (Ca_Node *cur = n; cur; cur = cur->parent)
        if (cur->desc.z_index != 0)
            return cur->desc.z_index;
    return 0;
}

static bool node_paints_after(Ca_Node *candidate, Ca_Node *current)
{
    if (!current) return true;
    if (!candidate || candidate == current) return false;

    Ca_Node *a = candidate;
    Ca_Node *b = current;
    int da = node_depth(a);
    int db = node_depth(b);

    while (da > db && a) {
        if (a->parent == current) return true;
        a = a->parent;
        da--;
    }
    while (db > da && b) {
        if (b->parent == candidate) return false;
        b = b->parent;
        db--;
    }

    while (a && b && a->parent != b->parent) {
        a = a->parent;
        b = b->parent;
    }

    if (!a || !b || !a->parent) return false;

    Ca_Node *parent = a->parent;
    int candidate_index = -1;
    int current_index = -1;
    for (uint32_t i = 0; i < parent->child_count; ++i) {
        if (parent->children[i] == a) candidate_index = (int)i;
        if (parent->children[i] == b) current_index = (int)i;
    }

    return candidate_index > current_index;
}

/* Treat a node as input-inert if it (or any ancestor) is disabled or hidden.
   The hidden check matters because tabbed/collapsed panels whose builder
   doesn't re-run leave stale layout coords on descendants — without this,
   click hit-tests find buttons inside hidden panels and fire their
   callbacks (e.g. clicking the toolbar dispatches asset-row clicks when
   the Assets tab is hidden behind the Console tab). */
static bool is_effectively_disabled(Ca_Node *n)
{
    while (n) {
        if (n->desc.disabled || n->desc.hidden) return true;
        n = n->parent;
    }
    return false;
}

/* Check if a node is focusable (button or text input, and not disabled) */
static bool is_focusable_node(Ca_Window *win, Ca_Node *n)
{
    if (is_effectively_disabled(n)) return false;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->button_pool); ++i)
        if (CA_POOL_AT(win->button_pool, Ca_Button, i)->in_use &&
            CA_POOL_AT(win->button_pool, Ca_Button, i)->node == n &&
            CA_POOL_AT(win->button_pool, Ca_Button, i)->keyboard_focusable)
            return true;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->input_pool); ++i)
        if (CA_POOL_AT(win->input_pool, Ca_TextInput, i)->in_use && CA_POOL_AT(win->input_pool, Ca_TextInput, i)->node == n)
            return true;
    return false;
}

/* Find the Ca_TextInput for a given node (or NULL) */
static Ca_TextInput *input_for_node(Ca_Window *win, Ca_Node *n)
{
    if (ca_pool_slot_count(&win->input_pool) == 0) return NULL;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->input_pool); ++i)
        if (CA_POOL_AT(win->input_pool, Ca_TextInput, i)->in_use && CA_POOL_AT(win->input_pool, Ca_TextInput, i)->node == n)
            return CA_POOL_AT(win->input_pool, Ca_TextInput, i);
    return NULL;
}

/* Find the Ca_Button for a given node (or NULL) */
static Ca_Button *button_for_node(Ca_Window *win, Ca_Node *n)
{
    if (ca_pool_slot_count(&win->button_pool) == 0) return NULL;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->button_pool); ++i)
        if (CA_POOL_AT(win->button_pool, Ca_Button, i)->in_use && CA_POOL_AT(win->button_pool, Ca_Button, i)->node == n)
            return CA_POOL_AT(win->button_pool, Ca_Button, i);
    return NULL;
}

/*
 * Drop native keyboard focus and restyle the previously focused chain so
 * :focus / :focus-within rules stop matching immediately.
 *
 * window  Window whose focus is cleared.
 */
void ca_window_clear_focus(Ca_Window *window)
{
    if (!window || !window->focused_node) return;
    Ca_Node *old = window->focused_node;
    window->focused_node = NULL;
    old->dirty |= CA_DIRTY_CONTENT;
    for (Ca_Node *n = old; n; n = n->parent)
        ca_widget_reapply_css(n);
}

/*
 * Switch the window between native and application-owned keyboard routing.
 * Entering application mode evicts a focused button, which could otherwise
 * still be activated by Enter/Space typed into an application surface.
 *
 * window   Window to configure.
 * enabled  true when the application routes keyboard input itself.
 */
void ca_window_set_app_keyboard(Ca_Window *window, bool enabled)
{
    if (!window) return;
    window->app_keyboard = enabled;
    if (enabled && window->focused_node &&
        !input_for_node(window, window->focused_node))
        ca_window_clear_focus(window);
}

/** Collects all focusable nodes in document order into growable storage. */
static bool collect_focusable(Ca_Node *node, Ca_DynArray *out, Ca_Window *win)
{
    if (!node || !node->in_use || node->desc.hidden || node->desc.disabled)
        return true;
    if (is_focusable_node(win, node) && !ca_dyn_array_push(out, &node))
        return false;
    for (uint32_t i = 0; i < node->child_count; ++i) {
        if (!collect_focusable(node->children[i], out, win))
            return false;
    }
    return true;
}

/* Encode a Unicode codepoint as UTF-8, return bytes written (1-4) */
static int utf8_encode(uint32_t cp, char *buf)
{
    if (cp < 0x80) {
        buf[0] = (char)cp;
        return 1;
    } else if (cp < 0x800) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp < 0x10000) {
        buf[0] = (char)(0xE0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    } else {
        buf[0] = (char)(0xF0 | (cp >> 18));
        buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
}

/** Returns whether a typed codepoint is valid at the numeric input cursor. */
static bool numeric_input_accepts(const Ca_TextInput *input, uint32_t cp)
{
    if (!input || input->input_mode == CA_INPUT_TEXT ||
        input->input_mode == CA_INPUT_PASSWORD) return true;
    if (cp >= '0' && cp <= '9') return true;
    if (input->input_mode == CA_INPUT_UINT) return false;

    if ((cp == '-' || cp == '+') && input->cursor == 0)
        return input->text[0] != '-' && input->text[0] != '+';

    return input->input_mode == CA_INPUT_FLOAT && cp == '.' &&
           strchr(input->text, '.') == NULL;
}

/** Writes a dragged numeric value using the input mode's canonical format. */
static void numeric_input_set_drag_value(Ca_TextInput *input, double value)
{
    if (!input) return;

    char text[CA_INPUT_TEXT_MAX];
    switch (input->input_mode) {
    case CA_INPUT_FLOAT:
        snprintf(text, sizeof(text), "%.3f", value);
        break;
    case CA_INPUT_INT:
        snprintf(text, sizeof(text), "%.0f", value);
        break;
    case CA_INPUT_UINT:
        if (value < 0.0) value = 0.0;
        snprintf(text, sizeof(text), "%.0f", value);
        break;
    default:
        return;
    }

    if (strcmp(input->text, text) == 0) return;
    snprintf(input->text, sizeof(input->text), "%s", text);
    input->cursor = (int)strlen(input->text);
    input->sel_start = -1;
    input->node->dirty |= CA_DIRTY_CONTENT;
    if (input->on_change)
        input->on_change(input, input->change_data);
}

/** Removes the selected byte range and collapses the cursor to its beginning. */
static bool input_delete_selection(Ca_TextInput *input)
{
    if (input->sel_start < 0 || input->sel_start == input->cursor) return false;
    int begin = input->sel_start < input->cursor ? input->sel_start : input->cursor;
    int end = input->sel_start > input->cursor ? input->sel_start : input->cursor;
    memmove(input->text + begin, input->text + end, strlen(input->text + end) + 1);
    input->cursor = begin;
    input->sel_start = -1;
    return true;
}

/* Return the end of one visual row, wrapping at a space or a UTF-8 boundary. */
int ca_input_line_end(const Ca_TextInput *input, int start)
{
    const char *text = input->text;
    Ca_Node *node = input->node;
    float available = fmaxf(1.0f, node->w - node->desc.padding_left - node->desc.padding_right);
    float width = 0;
    int pos = start, space = -1;
    while (text[pos] && text[pos] != '\n') {
        int next = pos + 1;
        while (text[next] && ((unsigned char)text[next] & 0xc0) == 0x80) ++next;
        char glyph[5] = {0};
        memcpy(glyph, text + pos, (size_t)(next - pos));
        float advance = ca_measure_text_px(node->window, glyph, node->desc.font_size);
        if (width + advance > available && pos > start) return space > start ? space : pos;
        width += advance; pos = next;
        if (text[pos - 1] == ' ') space = pos;
    }
    return pos;
}

/* Return the logical line box height for input, including UI scale. */
float ca_input_line_height(const Ca_TextInput *input)
{
    Ca_Window *win = input->node->window;
    float scale = win->ui_scale > 0 ? win->ui_scale : 1;
    float size = input->node->desc.font_size > 0 ? input->node->desc.font_size : (win->instance->font ? win->instance->font->default_size : 14.0f);
    return size * scale * 1.6f;
}

/* Map a pointer position to the closest UTF-8 caret position in a wrapped input. */
int ca_input_hit(const Ca_TextInput *input, float x, float y)
{
    Ca_Node *node = input->node;
    int row = input->first_line + (int)floorf((y - node->y - node->desc.padding_top) / ca_input_line_height(input));
    if (row < 0) row = 0;
    int start = 0, end = 0;
    for (int i = 0; i <= row; ++i) {
        end = ca_input_line_end(input, start);
        if (i == row || !input->text[end]) break;
        start = end + (input->text[end] == '\n');
    }
    float target = x - node->x - node->desc.padding_left, width = 0;
    int pos = start;
    while (pos < end) {
        int next = pos + 1;
        while (next < end && ((unsigned char)input->text[next] & 0xc0) == 0x80) ++next;
        char glyph[5] = {0}; memcpy(glyph, input->text + pos, (size_t)(next - pos));
        float advance = ca_measure_text_px(node->window, glyph, node->desc.font_size);
        if (target < width + advance * 0.5f) break;
        width += advance; pos = next;
    }
    return pos;
}

/* Insert bounded UTF-8 text at the selection; reject overflow without destroying selected text. */
static bool input_insert(Ca_TextInput *input, const char *text)
{
    char normalized[CA_INPUT_TEXT_MAX];
    size_t size = 0;
    for (size_t i = 0; text[i]; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\r') {if (text[i + 1] == '\n') continue; c = '\n';}
        if (c == '\n' && !input->multiline) c = ' ';
        if (c < 32 && c != '\n' && c != '\t') continue;
        if (size + 1 >= sizeof(normalized)) return false;
        normalized[size++] = c == '\t' ? ' ' : (char)c;
    }
    normalized[size] = 0;
    int selected = input->sel_start < 0 ? 0 : abs(input->sel_start - input->cursor);
    size_t length = strlen(input->text);
    if (!size || length - (size_t)selected + size > input->max_length) return false;
    input_delete_selection(input);
    length = strlen(input->text);
    memmove(input->text + input->cursor + size, input->text + input->cursor, length - (size_t)input->cursor + 1);
    memcpy(input->text + input->cursor, normalized, size);
    input->cursor += (int)size; input->sel_start = -1;
    return true;
}

/* Handle keyboard input for a focused text input */
static void input_handle_keys(Ca_Window *win, Ca_TextInput *inp)
{
    int len = (int)strlen(inp->text);
    bool changed = false;

    /* Process key events */
    for (uint32_t i = 0; i < win->key_count; ++i) {
        int key  = win->key_buf[i];
        int mods = win->key_mods_buf[i];
        bool primary = (mods & (CA_MOD_CONTROL | CA_MOD_SUPER)) != 0;
        bool shift = (mods & CA_MOD_SHIFT) != 0;
        len = (int)strlen(inp->text);
        if (primary && (key == CA_KEY_C || key == CA_KEY_X)) {
            if (inp->sel_start >= 0 && inp->sel_start != inp->cursor) {
                int begin = inp->sel_start < inp->cursor ? inp->sel_start : inp->cursor;
                int end = inp->sel_start > inp->cursor ? inp->sel_start : inp->cursor;
                char copy[CA_INPUT_TEXT_MAX]; memcpy(copy, inp->text + begin, (size_t)(end - begin)); copy[end - begin] = 0;
                ca_clipboard_set_text(win, copy);
                if (key == CA_KEY_X) changed |= input_delete_selection(inp);
            }
            win->key_consumed[key] = true; continue;
        }
        if (primary && key == CA_KEY_V && inp->input_mode == CA_INPUT_TEXT) {
            const char *paste = ca_clipboard_get_text(win);
            if (paste) changed |= input_insert(inp, paste);
            win->key_consumed[key] = true; continue;
        }
        if (inp->multiline && key == CA_KEY_ENTER) {
            changed |= input_insert(inp, "\n"); win->key_consumed[key] = true; continue;
        }
        if (inp->multiline && (key == CA_KEY_UP || key == CA_KEY_DOWN)) {
            int row = 0, start = 0, end;
            while ((end = ca_input_line_end(inp, start)) < inp->cursor && inp->text[end]) {
                start = end + (inp->text[end] == '\n'); ++row;
            }
            if (shift && inp->sel_start < 0) inp->sel_start = inp->cursor;
            if (!shift) inp->sel_start = -1;
            char prefix[CA_INPUT_TEXT_MAX]; size_t bytes = (size_t)(inp->cursor - start);
            memcpy(prefix, inp->text + start, bytes); prefix[bytes] = 0;
            float x = inp->node->x + inp->node->desc.padding_left + ca_measure_text_px(win, prefix, inp->node->desc.font_size);
            int target = row + (key == CA_KEY_DOWN ? 1 : -1);
            if (target < 0) target = 0;
            inp->cursor = ca_input_hit(inp, x, inp->node->y + inp->node->desc.padding_top +
                ((float)(target - inp->first_line) + 0.5f) * ca_input_line_height(inp));
            inp->node->dirty |= CA_DIRTY_CONTENT; win->key_consumed[key] = true; continue;
        }
        if (primary && key == CA_KEY_A) {
            inp->sel_start = 0;
            inp->cursor = len;
            inp->node->dirty |= CA_DIRTY_CONTENT;
            continue;
        }
        if (key == CA_KEY_BACKSPACE || key == CA_KEY_DELETE) {
            if (input_delete_selection(inp)) { changed = true; continue; }
            inp->sel_start = -1;
        }
        if (key == CA_KEY_LEFT || key == CA_KEY_RIGHT || key == CA_KEY_HOME || key == CA_KEY_END) {
            if (shift && inp->sel_start < 0) inp->sel_start = inp->cursor;
            if (!shift) inp->sel_start = -1;
            inp->node->dirty |= CA_DIRTY_CONTENT;
        }

        if (key == CA_KEY_BACKSPACE) {
            if (inp->cursor > 0) {
                /* Delete one byte before cursor (ASCII-safe; for UTF-8 multi-byte
                   we'd need to walk back, but for the common case this works) */
                int del_pos = inp->cursor - 1;
                /* Walk back over UTF-8 continuation bytes */
                while (del_pos > 0 && (inp->text[del_pos] & 0xC0) == 0x80)
                    del_pos--;
                int del_len = inp->cursor - del_pos;
                memmove(inp->text + del_pos,
                        inp->text + inp->cursor,
                        (size_t)(len - inp->cursor + 1));
                inp->cursor = del_pos;
                changed = true;
            }
        } else if (key == CA_KEY_DELETE) {
            if (inp->cursor < len) {
                /* Find length of char at cursor */
                int char_len = 1;
                unsigned char c = (unsigned char)inp->text[inp->cursor];
                if (c >= 0xC0 && c < 0xE0) char_len = 2;
                else if (c >= 0xE0 && c < 0xF0) char_len = 3;
                else if (c >= 0xF0) char_len = 4;
                if (inp->cursor + char_len > len) char_len = len - inp->cursor;
                memmove(inp->text + inp->cursor,
                        inp->text + inp->cursor + char_len,
                        (size_t)(len - inp->cursor - char_len + 1));
                changed = true;
            }
        } else if (key == CA_KEY_LEFT) {
            if (inp->cursor > 0) {
                inp->cursor--;
                while (inp->cursor > 0 && (inp->text[inp->cursor] & 0xC0) == 0x80)
                    inp->cursor--;
            }
        } else if (key == CA_KEY_RIGHT) {
            if (inp->cursor < len) {
                inp->cursor++;
                while (inp->cursor < len && (inp->text[inp->cursor] & 0xC0) == 0x80)
                    inp->cursor++;
            }
        } else if (key == CA_KEY_HOME) {
            int start = 0, end;
            if (inp->multiline && !primary) while ((end = ca_input_line_end(inp, start)) < inp->cursor && inp->text[end])
                start = end + (inp->text[end] == '\n');
            inp->cursor = start;
        } else if (key == CA_KEY_END) {
            if (inp->multiline && !primary) {
                int start = 0, end;
                while ((end = ca_input_line_end(inp, start)) < inp->cursor && inp->text[end]) start = end + (inp->text[end] == '\n');
                inp->cursor = end;
            } else inp->cursor = len;
        }
    }

    /* Process typed characters */
    for (uint32_t i = 0; i < win->char_count; ++i) {
        uint32_t cp = win->char_buf[i];
        if (cp < 32) continue; /* skip control chars */
        if (!numeric_input_accepts(inp, cp)) continue;

        if (input_delete_selection(inp)) { changed = true; len = (int)strlen(inp->text); }
        inp->sel_start = -1;
        char encoded[4];
        int enc_len = utf8_encode(cp, encoded);
        if ((size_t)(len + enc_len) <= inp->max_length) {
            /* Insert at cursor */
            memmove(inp->text + inp->cursor + enc_len,
                    inp->text + inp->cursor,
                    (size_t)(len - inp->cursor + 1));
            memcpy(inp->text + inp->cursor, encoded, enc_len);
            inp->cursor += enc_len;
            len += enc_len;
            changed = true;
        }
    }

    if (inp->multiline && (win->key_count || win->char_count)) {
        int row = 0, start = 0, end;
        while ((end = ca_input_line_end(inp, start)) < inp->cursor && inp->text[end]) {
            start = end + (inp->text[end] == '\n'); ++row;
        }
        int visible = (int)((inp->node->h - inp->node->desc.padding_top - inp->node->desc.padding_bottom) / ca_input_line_height(inp));
        if (visible < 1) visible = 1;
        int first = inp->first_line;
        if (row < first) inp->first_line = row;
        if (row >= first + visible) inp->first_line = row - visible + 1;
        int rows = 1; start = 0;
        while (inp->text[(end = ca_input_line_end(inp, start))]) {start = end + (inp->text[end] == '\n'); ++rows;}
        int maximum = rows > visible ? rows - visible : 0;
        if (inp->first_line > maximum) inp->first_line = maximum;
        if (first != inp->first_line) inp->node->dirty |= CA_DIRTY_CONTENT;
    }
    if (changed) {
        inp->node->dirty |= CA_DIRTY_CONTENT;
        if (inp->on_change)
            inp->on_change(inp, inp->change_data);
    }
}

/** Test the shared hover/drag gutter of splitter node n at window point px, py. */
static bool point_in_splitter_handle(Ca_Node *n, float px, float py)
{
    Ca_Splitter *sp = n ? (Ca_Splitter *)n->widget : NULL;
    if (!sp || !sp->in_use || sp->divider_hidden || !n->in_use || n->desc.no_hover ||
        node_is_ancestor_hidden(n) || is_effectively_disabled(n) ||
        !point_within_clip_ancestors(n, px, py)) return false;
    float scale = n->window && n->window->ui_scale > 0.0f ? n->window->ui_scale : 1.0f;
    float expand = 4.0f * scale;
    bool horizontal = sp->direction == CA_HORIZONTAL;
    float total = horizontal ? n->w : n->h;
    if (total <= sp->bar_size || n->w <= 0.0f || n->h <= 0.0f) return false;
    float start = (horizontal ? n->x : n->y) + (total - sp->bar_size) * sp->ratio;
    float along = horizontal ? px : py;
    return px >= n->x && px <= n->x + n->w &&
           py >= n->y && py <= n->y + n->h &&
           along >= start - expand && along <= start + sp->bar_size + expand;
}

/* True when node n is a pointer hit-test candidate at (px, py): visible, not
   flagged no_hover or styled pointer-events: none, and under the point (splitters only in their handle
   gutter). no_hover nodes are transparent; their descendants still qualify. */
static bool node_is_pointer_candidate(Ca_Node *n, float px, float py)
{
    return n->in_use && !n->desc.hidden && !n->desc.no_hover &&
           n->desc.pointer_events != CA_CSS_POINTER_EVENTS_NONE &&
           point_in_node(n, px, py) && !node_is_ancestor_hidden(n) &&
           point_within_clip_ancestors(n, px, py) &&
           (n->widget_type != CA_WIDGET_SPLITTER || point_in_splitter_handle(n, px, py));
}

/* Highest effective z-index among pointer candidates at (px, py). Anything
   painted in a lower stacking layer is occluded at that point and must not
   receive clicks, wheel or drags (CSS stacking-context semantics). */
static int16_t pointer_top_z(Ca_Window *win, float px, float py)
{
    int16_t top_z = 0;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
        if (!node_is_pointer_candidate(n, px, py)) continue;
        int16_t ez = node_effective_z(n);
        if (ez > top_z) top_z = ez;
    }
    return top_z;
}

/* True when (px, py) lies inside n, is not clipped out by a scroll/overflow
   ancestor, and n belongs to the topmost stacking layer at that point
   (top_z from pointer_top_z). */
static bool point_reaches_node(Ca_Node *n, float px, float py, int16_t top_z)
{
    return node_effective_z(n) >= top_z && point_in_node(n, px, py) &&
           point_within_clip_ancestors(n, px, py);
}

/* Most specific (smallest) pointer candidate at (px, py) within layer top_z. */
static Ca_Node *pointer_top_node(Ca_Window *win, float px, float py, int16_t top_z)
{
    Ca_Node *best = NULL;
    float best_area = 1e18f;
    for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
        if (!node_is_pointer_candidate(n, px, py)) continue;
        if (node_effective_z(n) != top_z) continue;
        const float area = n->w * n->h;
        if (area < best_area) { best_area = area; best = n; }
    }
    return best;
}

bool ca_widget_splitter_hit_at(Ca_Window *window, float x, float y)
{
    if (!ca_pool_slot_count(&window->splitter_pool))
        return false;
    int16_t top_z = pointer_top_z(window, x, y);
    for (size_t i = 0; i < ca_pool_slot_count(&window->splitter_pool); ++i) {
        Ca_Splitter *splitter = CA_POOL_AT(window->splitter_pool, Ca_Splitter, i);
        Ca_Node *node = splitter->node;
        if (splitter->in_use && node && node_effective_z(node) >= top_z &&
            node_is_pointer_candidate(node, x, y))
            return true;
    }
    return false;
}

/* True when a wheel at (px, py) may reach scroll consumer n: n is under the
   point and either lies in the topmost layer or is an ancestor of top_hit. */
static bool wheel_reaches_node(Ca_Node *n, float px, float py,
                               int16_t top_z, Ca_Node *top_hit)
{
    if (node_is_ancestor_hidden(n) || !point_in_node(n, px, py)) return false;
    for (Ca_Node *p = top_hit; p; p = p->parent)
        if (p == n) return true;
    return !n->desc.no_hover && node_effective_z(n) >= top_z;
}

/** Find the topmost enabled drag receiver at x/y for the requested mouse button. */
static Ca_Node *drag_target(Ca_Window *win, float x, float y, int button)
{
    Ca_Node *best=NULL; int best_z=-32768;
    const int16_t top_z=pointer_top_z(win,x,y);
    for (uint32_t i=0;i<ca_pool_slot_count(&win->node_pool);++i) {
        Ca_Node *node=CA_POOL_AT(win->node_pool,Ca_Node,i);
        if (!node->in_use || node_is_ancestor_hidden(node) || is_effectively_disabled(node)) continue;
        if (!node->drag_fn_start && !node->drag_fn_move && !node->drag_fn_end) continue;
        unsigned buttons=node->drag_buttons ? node->drag_buttons : 1u;
        if (!(buttons & (1u << button))) continue;
        if (!point_within_clip_ancestors(node,x,y) || !point_reaches_node(node,x,y,top_z)) continue;
        int z=node_effective_z(node);
        if (!best || z>best_z || (z==best_z && node_paints_after(node,best))) {best=node;best_z=z;}
    }
    return best;
}

/** Dispatch a captured user drag callback with its original button and press coordinates. */
static void dispatch_drag(Ca_Window *win, Ca_Node *node, void *callback, float x, float y)
{
    if (!node || !callback) return;
    Ca_DragEvent event={.window=win,.button=win->user_drag_button,.x=x,.y=y,
        .start_x=win->user_drag_start_x,.start_y=win->user_drag_start_y,
        .dx=x-win->user_drag_start_x,.dy=y-win->user_drag_start_y,
        .local_x=x-node->x,.local_y=y-node->y,.node_w=node->w,.node_h=node->h};
    ((Ca_DragFn)callback)(&event,node->drag_data);
}

/* True when (mx, my) lies over an open overlay (select list, context menu,
   menu-bar dropdown/submenu, or any visible modal). Overlays are painted
   outside the node tree, so hover and pointer states of the nodes beneath
   them must be suppressed explicitly. */
static bool pointer_over_overlay(Ca_Window *win, float mx, float my, float ui_s)
{
    bool over_overlay = false;

    /* Ca_Select open dropdown */
    if (!over_overlay && ca_pool_slot_count(&win->select_pool) > 0) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->select_pool) && !over_overlay; ++i) {
            Ca_Select *sel = CA_POOL_AT(win->select_pool, Ca_Select, i);
            if (!sel->in_use || !sel->open || !sel->node) continue;
            Ca_Node *sn = sel->node;
            int visible = sel->option_count < CA_SELECT_MAX_VISIBLE
                          ? sel->option_count : CA_SELECT_MAX_VISIBLE;
            float drop_y = sn->y + sn->h;
            float drop_h = sn->h * (float)visible;
            if (mx >= sn->x && mx <= sn->x + sn->w &&
                my >= drop_y  && my <= drop_y + drop_h)
                over_overlay = true;
        }
    }

    /* Ca_CtxMenu open */
    if (!over_overlay && ca_pool_slot_count(&win->ctxmenu_pool) > 0) {
        const float cm_item_h = 24.0f * ui_s;
        const float cm_sep_h  =  8.0f * ui_s;
        const float cm_menu_w = 180.0f * ui_s;
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->ctxmenu_pool) && !over_overlay; ++i) {
            Ca_CtxMenu *cm = CA_POOL_AT(win->ctxmenu_pool, Ca_CtxMenu, i);
            if (!cm->in_use || !cm->open) continue;
            if (cm->node && node_is_ancestor_hidden(cm->node)) continue;
            float menu_h = 6.0f * ui_s;
            for (int mi = 0; mi < cm->item_count; ++mi) {
                bool is_sep = (cm->items[mi][0] == '-' && cm->items[mi][1] == '\0');
                menu_h += is_sep ? cm_sep_h : cm_item_h;
            }
            float cx = cm->open_x, cy = cm->open_y;
            if (win->sc.extent.width  > 0 && cx + cm_menu_w > (float)win->sc.extent.width)
                cx = (float)win->sc.extent.width  - cm_menu_w;
            if (win->sc.extent.height > 0 && cy + menu_h > (float)win->sc.extent.height)
                cy = (float)win->sc.extent.height - menu_h;
            if (cx < 0) cx = 0;
            if (cy < 0) cy = 0;
            if (mx >= cx && mx <= cx + cm_menu_w && my >= cy && my <= cy + menu_h)
                over_overlay = true;
        }
    }

    /* Ca_MenuBar active dropdown (and sub-menu) */
    if (!over_overlay && ca_pool_slot_count(&win->menubar_pool) > 0) {
        const float mb_item_h = 24.0f * ui_s;
        const float mb_sep_h  =  8.0f * ui_s;
        const float mb_menu_w = 180.0f * ui_s;
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->menubar_pool) && !over_overlay; ++i) {
            Ca_MenuBar *mb = CA_POOL_AT(win->menubar_pool, Ca_MenuBar, i);
            if (!mb->in_use || mb->active_menu < 0) continue;
            Ca_MenuBarMenu *am = &mb->menus[mb->active_menu];
            Ca_Node *hdr = am->header_node;
            if (!hdr) continue;
            float menu_h = 6.0f * ui_s;
            for (int ii = 0; ii < am->item_count; ++ii)
                menu_h += am->items[ii].separator ? mb_sep_h : mb_item_h;
            float drop_x = 0.0f;
            float drop_y = 0.0f;
            ca_menubar_dropdown_geometry(win, hdr, mb_menu_w, menu_h,
                                         &drop_x, &drop_y);
            if (mx >= drop_x && mx <= drop_x + mb_menu_w &&
                my >= drop_y  && my <= drop_y + menu_h)
                over_overlay = true;
            /* Sub-menu panel */
            if (!over_overlay && am->active_sub >= 0 && am->active_sub < am->item_count) {
                float parent_offset_y = 3.0f * ui_s;
                for (int jj = 0; jj < am->active_sub; ++jj)
                    parent_offset_y += am->items[jj].separator ? mb_sep_h : mb_item_h;
                float sub_h = mb_item_h * (float)am->items[am->active_sub].sub_item_count + 6.0f * ui_s;
                float sub_x = 0.0f;
                float sub_y = 0.0f;
                ca_menubar_submenu_geometry(win, drop_x, drop_y,
                                            mb_menu_w, mb_menu_w, sub_h,
                                            parent_offset_y,
                                            &sub_x, &sub_y);
                if (mx >= sub_x && mx <= sub_x + mb_menu_w &&
                    my >= sub_y  && my <= sub_y + sub_h)
                    over_overlay = true;
            }
        }
    }

    /* Ca_Modal visible — overlay covers the full window */
    if (!over_overlay && ca_pool_slot_count(&win->modal_pool) > 0) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->modal_pool) && !over_overlay; ++i) {
            Ca_Modal *m = CA_POOL_AT(win->modal_pool, Ca_Modal, i);
            if (m->in_use && m->visible) over_overlay = true;
        }
    }

    return over_overlay;
}

void ca_widget_input_pass(Ca_Window *win)
{
    float mx = (float)win->mouse_x;
    float my = (float)win->mouse_y;
    float ui_s = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    win->pointer_over_overlay = pointer_over_overlay(win, mx, my, ui_s);
    /* Query live OS button state where available.  The backend's per-window cached
       state can miss releases when borderless-window drags leave the content
       area, so use the platform window helper and clear stale cached state on
       physical release. */
    bool left_down = ca_platform_primary_button_held(win);
    if (!left_down) win->mouse_buttons[0] = false;
    const int16_t top_z =
        (left_down || win->mouse_buttons[1] ||
         win->mouse_click_this_frame || win->scroll_this_frame ||
         ca_pool_slot_count(&win->splitter_pool) > 0)
            ? pointer_top_z(win, mx, my) : 0;

    for (uint32_t i = 0; i < ca_pool_slot_count(&win->input_pool); ++i) {
        Ca_TextInput *input = CA_POOL_AT(win->input_pool, Ca_TextInput, i);
        if (!input->in_use || !input->selecting) continue;
        if (!left_down || input->node != win->focused_node) {input->selecting = false; continue;}
        int cursor = ca_input_hit(input, mx, my);
        if (cursor != input->cursor) {input->cursor = cursor; input->node->dirty |= CA_DIRTY_CONTENT;}
    }

    /* --- Scrollbar drag handling ---
       Scrollbars are paint-only overlays (no nodes).  We hit-test them here
       using the same geometry as paint_scrollbars, and drive scroll_x/scroll_y
       directly.  Scrollbar drag takes priority over wheel scroll and other drags.

       Geometry matches paint_scrollbars. CSS may replace the fallback width;
       both axes retain proportional thumbs and the existing minimum sizes.
    */
    if (ca_pool_slot_count(&win->node_pool) > 0) {
        const float SB_X_MARGIN = 2.0f * ui_s;
        const float SB_HIT_EXPAND = 2.0f * ui_s;

        /* --- Start drag on mouse-click in a scrollbar region --- */
        if (left_down && win->mouse_click_this_frame && !win->scrollbar_drag_node) {
            /* Find the innermost overflow-scroll node whose scrollbar was hit */
            float best_area = 1e18f;
            Ca_Node *best = NULL;
            bool best_y = true;

            for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
                Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
                if (!n->in_use || node_is_ancestor_hidden(n)) continue;
                if (node_effective_z(n) < top_z) continue;

                /* Y scrollbar */
                if (n->scrollbar_y_visible) {
                    float bar_w = ca_scrollbar_vertical_width(n);
                    float bar_x = n->x + n->w - bar_w;
                    if (mx >= bar_x - SB_HIT_EXPAND &&
                        mx <= bar_x + bar_w + SB_HIT_EXPAND &&
                        my >= n->y &&
                        my <= n->y + ca_scrollbar_viewport_height(n)) {
                        float area = n->w * n->h;
                        if (area < best_area) {
                            best_area = area;
                            best = n;
                            best_y = true;
                        }
                    }
                }

                /* X scrollbar */
                if (n->scrollbar_x_visible) {
                    float bar_h = ca_scrollbar_horizontal_height(n);
                    float bar_y = n->y + n->h - bar_h - SB_X_MARGIN;
                    if (my >= bar_y - SB_HIT_EXPAND &&
                        my <= bar_y + bar_h + SB_HIT_EXPAND &&
                        mx >= n->x + SB_X_MARGIN &&
                        mx <= n->x + ca_scrollbar_viewport_width(n) - SB_X_MARGIN) {
                        float area = n->w * n->h;
                        if (area < best_area) {
                            best_area = area;
                            best = n;
                            best_y = false;
                        }
                    }
                }
            }

            if (best) {
                win->scrollbar_drag_node  = best;
                win->scrollbar_drag_y     = best_y;
                win->mouse_click_this_frame = false; /* consume click — no focus/button activation */

                if (best_y) {
                    /* Compute grab offset from thumb top to mouse click */
                    float track_h  = ca_scrollbar_viewport_height(best);
                    float ratio    = track_h / best->content_h;
                    float thumb_h  = track_h * ratio;
                    if (thumb_h < 20.0f * ui_s) thumb_h = 20.0f * ui_s;
                    if (thumb_h > track_h) thumb_h = track_h;
                    float max_s    = ca_scrollbar_max_y(best);
                    float pct      = (max_s > 0.0f) ? best->scroll_y / max_s : 0.0f;
                    float thumb_y  = best->y + pct * (track_h - thumb_h);
                    /* If click is on the thumb, grab relative to its top.
                       If click is on the track, center the thumb on the mouse. */
                    if (my >= thumb_y && my <= thumb_y + thumb_h)
                        win->scrollbar_drag_grab = my - thumb_y;
                    else
                        win->scrollbar_drag_grab = thumb_h * 0.5f;
                } else {
                    float track_w  = ca_scrollbar_viewport_width(best) -
                                     SB_X_MARGIN * 2.0f;
                    if (track_w < 1.0f) track_w = 1.0f;
                    float ratio    = ca_scrollbar_viewport_width(best) /
                                     best->content_w;
                    float thumb_w  = track_w * ratio;
                    if (thumb_w < 16.0f * ui_s) thumb_w = 16.0f * ui_s;
                    if (thumb_w > track_w) thumb_w = track_w;
                    float max_s    = ca_scrollbar_max_x(best);
                    float pct      = (max_s > 0.0f) ? best->scroll_x / max_s : 0.0f;
                    float thumb_x  = best->x + SB_X_MARGIN + pct * (track_w - thumb_w);
                    if (mx >= thumb_x && mx <= thumb_x + thumb_w)
                        win->scrollbar_drag_grab = mx - thumb_x;
                    else
                        win->scrollbar_drag_grab = thumb_w * 0.5f;
                }
            }
        }

        /* --- Update scroll position while dragging --- */
        if (win->scrollbar_drag_node && left_down) {
            Ca_Node *n = win->scrollbar_drag_node;
            if (win->scrollbar_drag_y) {
                float track_h = ca_scrollbar_viewport_height(n);
                float ratio   = track_h / n->content_h;
                float thumb_h = track_h * ratio;
                if (thumb_h < 20.0f * ui_s) thumb_h = 20.0f * ui_s;
                if (thumb_h > track_h) thumb_h = track_h;
                float travel  = track_h - thumb_h;
                float thumb_y = my - win->scrollbar_drag_grab;
                float pct     = (travel > 0.0f) ? (thumb_y - n->y) / travel
                                                 : 0.0f;
                if (pct < 0.0f) pct = 0.0f;
                if (pct > 1.0f) pct = 1.0f;
                float max_s = ca_scrollbar_max_y(n);
                float new_scroll = pct * max_s;
                if (new_scroll != n->scroll_y) {
                    n->scroll_y = new_scroll;
                    n->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
                    ca_node_sync_scroll_y_signal(n);
                }
            } else {
                float track_w = ca_scrollbar_viewport_width(n) -
                                SB_X_MARGIN * 2.0f;
                if (track_w < 1.0f) track_w = 1.0f;
                float ratio   = ca_scrollbar_viewport_width(n) / n->content_w;
                float thumb_w = track_w * ratio;
                if (thumb_w < 16.0f * ui_s) thumb_w = 16.0f * ui_s;
                if (thumb_w > track_w) thumb_w = track_w;
                float travel  = track_w - thumb_w;
                float thumb_x = mx - win->scrollbar_drag_grab;
                float pct     = (travel > 0.0f)
                    ? (thumb_x - (n->x + SB_X_MARGIN)) / travel
                                                 : 0.0f;
                if (pct < 0.0f) pct = 0.0f;
                if (pct > 1.0f) pct = 1.0f;
                float max_s = ca_scrollbar_max_x(n);
                float new_scroll = pct * max_s;
                if (new_scroll != n->scroll_x) {
                    n->scroll_x = new_scroll;
                    ca_node_sync_scroll_x_signal(n);
                    n->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
                }
            }
        }

        /* --- End drag on mouse release --- */
        if (!left_down && win->scrollbar_drag_node) {
            if (win->scrollbar_drag_node) {
                /* Force repaint so thumb returns to normal color */
                win->scrollbar_drag_node->dirty |= CA_DIRTY_CONTENT;
            }
            win->scrollbar_drag_node = NULL;
        }
    }

    /* --- Draggable numeric inputs --- */
    if (ca_pool_slot_count(&win->input_pool) > 0) {
        if (win->numeric_drag_input &&
            (!win->numeric_drag_input->in_use ||
             !win->numeric_drag_input->node ||
             is_effectively_disabled(win->numeric_drag_input->node))) {
            ca_platform_set_default_cursor(win);
            win->numeric_drag_input = NULL;
            win->numeric_drag_active = false;
        }

        if (left_down && win->mouse_click_this_frame &&
            !win->numeric_drag_input) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->input_pool); ++i) {
                Ca_TextInput *input = CA_POOL_AT(win->input_pool, Ca_TextInput, i);
                if (!input->in_use || !input->node ||
                    input->input_mode == CA_INPUT_TEXT ||
                    input->input_mode == CA_INPUT_PASSWORD ||
                    is_effectively_disabled(input->node))
                    continue;
                if (!point_within_clip_ancestors(input->node, mx, my) ||
                    !point_reaches_node(input->node, mx, my, top_z))
                    continue;

                char *end = NULL;
                double value = strtod(input->text, &end);
                if (end == input->text || (end && *end != '\0')) value = 0.0;
                win->numeric_drag_input = input;
                win->numeric_drag_active = false;
                win->numeric_drag_start_x = mx;
                win->numeric_drag_start_value = value;
                break;
            }
        }

        if (left_down && win->numeric_drag_input) {
            Ca_TextInput *input = win->numeric_drag_input;
            float delta = mx - win->numeric_drag_start_x;
            if (delta <= -2.0f || delta >= 2.0f) {
                win->numeric_drag_active = true;
                ca_platform_set_horizontal_drag_cursor(win);
                double value = win->numeric_drag_start_value +
                               (double)delta * (double)input->drag_speed;
                numeric_input_set_drag_value(input, value);
            }
        }

        if (!left_down && win->numeric_drag_input) {
            if (win->numeric_drag_active) {
                if (win->focused_node == win->numeric_drag_input->node)
                    win->focused_node = NULL;
                ca_platform_set_default_cursor(win);
            }
            win->numeric_drag_input = NULL;
            win->numeric_drag_active = false;
        }
    }

    /* --- Scroll wheel handling (skipped if dragging scrollbar) --- */
    if (win->scroll_this_frame &&
        ca_pool_slot_count(&win->node_pool) > 0 &&
        !win->scrollbar_drag_node) {
        /* First: if any select dropdown is open and the cursor is over it, scroll its list */
        bool select_scroll_consumed = false;
        if (ca_pool_slot_count(&win->select_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->select_pool); ++i) {
                Ca_Select *sel = CA_POOL_AT(win->select_pool, Ca_Select, i);
                if (!sel->in_use || !sel->node || !sel->open) continue;
                /* Force-close if the host panel is hidden */
                if (node_is_ancestor_hidden(sel->node)) {
                    sel->open = false;
                    continue;
                }
                /* Hit-test the visible dropdown panel */
                float drop_y = sel->node->y + sel->node->h;
                int visible = sel->option_count < CA_SELECT_MAX_VISIBLE
                              ? sel->option_count : CA_SELECT_MAX_VISIBLE;
                float drop_h = sel->node->h * (float)visible;
                if (mx >= sel->node->x && mx <= sel->node->x + sel->node->w &&
                    my >= drop_y && my <= drop_y + drop_h) {
                    int max_offset = sel->option_count - visible;
                    if (max_offset < 0) max_offset = 0;
                    /* Accumulate fractional scroll for smooth trackpad support */
                    sel->scroll_accum += (float)win->scroll_dy;
                    int steps = (int)sel->scroll_accum;
                    if (steps != 0) {
                        sel->scroll_offset -= steps;
                        sel->scroll_accum  -= (float)steps;
                    }
                    if (sel->scroll_offset < 0) sel->scroll_offset = 0;
                    if (sel->scroll_offset > max_offset) sel->scroll_offset = max_offset;
                    sel->node->dirty |= CA_DIRTY_CONTENT;
                    select_scroll_consumed = true;
                    break;
                }
            }
        }

        /* Then: normal scroll container handling (skipped if dropdown consumed scroll) */
        if (!select_scroll_consumed) {
            /* Wheel bubbles like DOM wheel events: a scroll consumer is
               reachable when it sits in the topmost stacking layer or is an
               ancestor of the topmost hit, so an overlay's own descendants
               still scroll their container while occluded layers do not. */
            Ca_Node *top_hit = pointer_top_node(win, mx, my, top_z);

            /* First try custom scroll callbacks (e.g. node graph canvas zoom) */
            Ca_Node *scroll_cb_node = NULL;
            float min_area = 1e30f;
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
                Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
                if (!n->in_use || !n->scroll_fn) continue;
                if (!wheel_reaches_node(n, mx, my, top_z, top_hit)) continue;
                float area = n->w * n->h;
                if (area < min_area) { min_area = area; scroll_cb_node = n; }
            }
            Ca_TextInput *area = input_for_node(win, top_hit);
            if (area && area->multiline && win->scroll_dy != 0) {
                int count = 1, start = 0, end;
                while (area->text[(end = ca_input_line_end(area, start))]) {start = end + (area->text[end] == '\n'); ++count;}
                int visible = (int)((area->node->h - area->node->desc.padding_top - area->node->desc.padding_bottom) / ca_input_line_height(area));
                int maximum = count - (visible > 0 ? visible : 1);
                if (maximum < 0) maximum = 0;
                area->first_line -= (int)(win->scroll_dy * 3);
                if (area->first_line < 0) area->first_line = 0;
                if (area->first_line > maximum) area->first_line = maximum;
                area->node->dirty |= CA_DIRTY_CONTENT;
            } else if (scroll_cb_node) {
                ((Ca_ScrollFn)scroll_cb_node->scroll_fn)(
                    win->scroll_dx, win->scroll_dy, scroll_cb_node->scroll_data);
            } else {
                bool horizontal = fabs(win->scroll_dx) > fabs(win->scroll_dy);
                Ca_Node *scroll_target = NULL;
                for (int pass = 0; pass < (horizontal ? 1 : 2) && !scroll_target; ++pass) {
                    bool axis = pass == 0 ? horizontal : !horizontal;
                    for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
                        Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
                        if (!n->in_use || (axis ? n->desc.overflow_x : n->desc.overflow_y) < 2) continue;
                        if (!wheel_reaches_node(n, mx, my, top_z, top_hit)) continue;
                        if (!scroll_target || (n->w * n->h < scroll_target->w * scroll_target->h))
                            scroll_target = n;
                    }
                    if (scroll_target) {
                        double delta = horizontal ? win->scroll_dx : win->scroll_dy;
                        node_apply_wheel(scroll_target, delta, axis);
                    }
                }
            }
        }
    }

    /* --- Tab focus navigation --- */
    for (uint32_t ki = 0; !win->app_keyboard && ki < win->key_count; ++ki) {
        int key = win->key_buf[ki];
        if (key != CA_KEY_TAB) continue;

        Ca_DynArray focusable_storage = CA_DYN_ARRAY_INIT(Ca_Node *);
        bool collected = !win->root ||
                         collect_focusable(win->root, &focusable_storage, win);
        Ca_Node **focusable = focusable_storage.data;
        size_t fcount = focusable_storage.count;
        if (!collected || fcount == 0) {
            ca_dyn_array_destroy(&focusable_storage);
            break;
        }

        bool shift = (win->key_mods_buf[ki] & CA_MOD_SHIFT) != 0;
        size_t cur_idx = SIZE_MAX;
        for (size_t i = 0; i < fcount; ++i) {
            if (focusable[i] == win->focused_node) { cur_idx = i; break; }
        }

        size_t next_idx;
        if (shift)
            next_idx = (cur_idx == SIZE_MAX || cur_idx == 0) ? fcount - 1 : cur_idx - 1;
        else
            next_idx = (cur_idx == SIZE_MAX || cur_idx >= fcount - 1) ? 0 : cur_idx + 1;

        Ca_Node *old_focus = win->focused_node;
        win->focused_node = focusable[next_idx];
        if (old_focus != win->focused_node) {
            if (old_focus) old_focus->dirty |= CA_DIRTY_CONTENT;
            win->focused_node->dirty |= CA_DIRTY_CONTENT;
        }
        win->key_consumed[CA_KEY_TAB] = true;
        ca_dyn_array_destroy(&focusable_storage);
        break; /* consume only the first Tab */
    }

    /* --- Enter/Space to activate focused button --- */
    if (win->focused_node && !is_effectively_disabled(win->focused_node)) {
        Ca_Button *fbtn = win->app_keyboard
            ? NULL : button_for_node(win, win->focused_node);
        if (fbtn && fbtn->on_click) {
            for (uint32_t ki = 0; ki < win->key_count; ++ki) {
                int key = win->key_buf[ki];
                if (key == CA_KEY_ENTER || key == CA_KEY_SPACE) {
                    /* Keyboard activation has no spatial position; mark
                       the click pos invalid so handlers fall back to a
                       sensible default (typically end-of-line). */
                    fbtn->last_click_valid = false;
                    fbtn->last_click_x = 0.0f;
                    fbtn->last_click_y = 0.0f;
                    fbtn->on_click(fbtn, fbtn->click_data);
                    win->key_consumed[key] = true;
                    break;
                }
            }
        }

        /* --- Keyboard input for focused text input --- */
        Ca_TextInput *finp = input_for_node(win, win->focused_node);
        if (finp) {
            input_handle_keys(win, finp);
        }
    }

    /* --- Menu bar sub-menu hover tracking (runs every frame) --- */
    if (ca_pool_slot_count(&win->menubar_pool) > 0) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->menubar_pool); ++i) {
            Ca_MenuBar *mb = CA_POOL_AT(win->menubar_pool, Ca_MenuBar, i);
            if (!mb->in_use || !mb->node || mb->active_menu < 0) continue;
            Ca_MenuBarMenu *am = &mb->menus[mb->active_menu];
            Ca_Node *hdr = am->header_node;
            if (!hdr) continue;
            const float sep_h = 8.0f * ui_s;
            float item_h = 24.0f * ui_s;
            float menu_w = 180.0f * ui_s;
            float menu_h = 6.0f * ui_s;
            for (int ii = 0; ii < am->item_count; ++ii)
                menu_h += am->items[ii].separator ? sep_h : item_h;
            float drop_x = 0.0f;
            float drop_y = 0.0f;
            ca_menubar_dropdown_geometry(win, hdr, menu_w, menu_h,
                                         &drop_x, &drop_y);
            int new_sub  = -1;
            int hover_item = -1;
            int hover_sub_item = -1;
            float iy = drop_y + 3.0f * ui_s; /* 3px top inset — matches paint pass */
            for (int ii = 0; ii < am->item_count; ++ii) {
                float this_h = am->items[ii].separator ? sep_h : item_h;
                if (!am->items[ii].separator &&
                    mx >= drop_x && mx <= drop_x + menu_w &&
                    my >= iy && my <= iy + this_h) {
                    hover_item = ii;
                    if (am->items[ii].sub_item_count > 0) new_sub = ii;
                }
                iy += this_h;
            }
            /* Keep sub open when mouse is inside the sub-panel */
            if (new_sub < 0 && am->active_sub >= 0) {
                int   asi   = am->active_sub;
                float sub_w = 180.0f * ui_s;
                float parent_offset_y = 3.0f * ui_s;
                for (int jj = 0; jj < asi; ++jj)
                    parent_offset_y += am->items[jj].separator ? sep_h : item_h;
                float sub_h = item_h * (float)am->items[asi].sub_item_count + 6.0f * ui_s;
                float sub_x = 0.0f;
                float sub_y = 0.0f;
                ca_menubar_submenu_geometry(win, drop_x, drop_y,
                                            menu_w, sub_w, sub_h,
                                            parent_offset_y,
                                            &sub_x, &sub_y);
                if (mx >= sub_x && mx <= sub_x + sub_w &&
                    my >= sub_y && my <= sub_y + sub_h) {
                    new_sub = asi;
                    float sub_iy = sub_y + 3.0f * ui_s;
                    for (int si = 0; si < am->items[asi].sub_item_count; ++si) {
                        float siy = sub_iy + item_h * (float)si;
                        if (my >= siy && my <= siy + item_h) {
                            hover_sub_item = si;
                            break;
                        }
                    }
                }
            }
            if (mb->hover_item != hover_item ||
                mb->hover_sub_item != hover_sub_item ||
                am->active_sub != new_sub) {
                mb->hover_item = hover_item;
                mb->hover_sub_item = hover_sub_item;
                mb->node->dirty |= CA_DIRTY_CONTENT;
            }
            am->active_sub = new_sub;
        }
    }

    /* --- Click handling: focus + button activation --- */
    if (win->mouse_click_this_frame) {
        const float mx = (float)win->mouse_press_x;
        const float my = (float)win->mouse_press_y;
        const int16_t top_z = pointer_top_z(win, mx, my);
        /* Overlay priority: an open menu dropdown captures clicks that land
           on it (an item, a separator, or another menu header to switch
           to), same as the context-menu block below. A click anywhere else
           just closes the dropdown WITHOUT consuming the event, so it can
           still reach the tree node/button underneath — previously this
           set click_consumed unconditionally the instant any menu was
           open, so e.g. clicking the git panel's Commit button while a
           menu happened to be open silently only closed the menu and the
           button's own click never fired. */
        bool click_consumed = false;
        if (ca_pool_slot_count(&win->menubar_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->menubar_pool) && !click_consumed; ++i) {
                Ca_MenuBar *mb = CA_POOL_AT(win->menubar_pool, Ca_MenuBar, i);
                if (!mb->in_use || !mb->node || mb->active_menu < 0) continue;

                Ca_MenuBarMenu *am = &mb->menus[mb->active_menu];
                Ca_Node *hdr = am->header_node;
                if (hdr) {
                    const float sep_h = 8.0f * ui_s;
                    float item_h = 24.0f * ui_s;
                    float menu_w = 180.0f * ui_s;
                    float menu_h = 6.0f * ui_s;
                    for (int ii = 0; ii < am->item_count; ++ii)
                        menu_h += am->items[ii].separator ? sep_h : item_h;
                    float drop_x = 0.0f;
                    float drop_y = 0.0f;
                    ca_menubar_dropdown_geometry(win, hdr, menu_w, menu_h,
                                                 &drop_x, &drop_y);
                    bool item_hit = false;

                    /* Check click in open sub-menu panel first */
                    bool sub_hit = false;
                    if (am->active_sub >= 0) {
                        int   asi        = am->active_sub;
                        float sub_item_h = 24.0f * ui_s;
                        float sub_w      = 180.0f * ui_s;
                        float parent_offset_y = 3.0f * ui_s;
                        for (int jj = 0; jj < asi; ++jj)
                            parent_offset_y += am->items[jj].separator ? sep_h : item_h;
                        float sub_h = sub_item_h *
                                      (float)am->items[asi].sub_item_count +
                                      6.0f * ui_s;
                        float sub_x = 0.0f;
                        float sub_y = 0.0f;
                        ca_menubar_submenu_geometry(win, drop_x, drop_y,
                                                    menu_w, sub_w, sub_h,
                                                    parent_offset_y,
                                                    &sub_x, &sub_y);
                        float sub_iy = sub_y + 3.0f * ui_s;
                        for (int si = 0; si < am->items[asi].sub_item_count; ++si) {
                            float siy = sub_iy + sub_item_h * (float)si;
                            if (mx >= sub_x && mx <= sub_x + sub_w &&
                                my >= siy  && my <= siy + sub_item_h) {
                                Ca_MenuBarSubItem *sitem = &am->items[asi].sub_items[si];
                                am->active_sub  = -1;
                                mb->active_menu = -1;
                                mb->hover_item = -1;
                                mb->hover_sub_item = -1;
                                mb->node->dirty |= CA_DIRTY_CONTENT;
                                if (sitem->action)
                                    sitem->action(sitem->action_data);
                                sub_hit  = true;
                                item_hit = true;
                                break;
                            }
                        }
                    }

                    if (!sub_hit) {
                        float iy = drop_y + 3.0f * ui_s; /* 3px top inset — matches paint pass */
                        for (int ii = 0; ii < am->item_count; ++ii) {
                            float this_h = am->items[ii].separator ? sep_h : item_h;
                            if (mx >= drop_x && mx <= drop_x + menu_w &&
                                my >= iy && my <= iy + this_h) {
                                /* Separator: consume click but don't close */
                                if (am->items[ii].separator) {
                                    item_hit = true;
                                    break;
                                }
                                /* Item with sub-menu: hover handles it, click is a no-op */
                                if (am->items[ii].sub_item_count > 0) {
                                    item_hit = true;
                                    break;
                                }
                                am->active_sub  = -1;
                                mb->active_menu = -1;
                                mb->hover_item = -1;
                                mb->hover_sub_item = -1;
                                mb->node->dirty |= CA_DIRTY_CONTENT;
                                if (am->items[ii].action)
                                    am->items[ii].action(am->items[ii].action_data);
                                item_hit = true;
                                break;
                            }
                            iy += this_h;
                        }
                    }

                    if (!item_hit) {
                        /* Check if clicked another menu header */
                        bool switched = false;
                        for (int mi = 0; mi < mb->menu_count; ++mi) {
                            if (mi == mb->active_menu) continue;
                            if (mb->menus[mi].header_node &&
                                point_in_node(mb->menus[mi].header_node, mx, my)) {
                                am->active_sub  = -1;
                                mb->active_menu = mi;
                                mb->hover_item = -1;
                                mb->hover_sub_item = -1;
                                mb->node->dirty |= CA_DIRTY_CONTENT;
                                switched = true;
                                break;
                            }
                        }
                        if (!switched) {
                            /* Click landed outside the menu entirely: close
                               it but leave click_consumed false (set below
                               only for item_hit/switched) so the click
                               still reaches whatever is underneath. */
                            am->active_sub  = -1;
                            mb->active_menu = -1;
                            mb->hover_item = -1;
                            mb->hover_sub_item = -1;
                            mb->node->dirty |= CA_DIRTY_CONTENT;
                        } else {
                            click_consumed = true;
                        }
                    } else {
                        click_consumed = true;
                    }
                }
            }
        }

        if (!click_consumed &&
            ca_pool_slot_count(&win->ctxmenu_pool) > 0) {
            /* Context menu item clicks — checked before normal widget clicks.
               One menu can be open at a time.  If the click lands on a menu
               item we fire the callback and consume the event; if it lands
               outside we just close the menu without consuming, so the click
               can still reach the tree node / button underneath. */
            const float CTX_ITEM_H = 24.0f * ui_s;
            const float CTX_SEP_H  =  8.0f * ui_s;
            const float CTX_MENU_W = 180.0f * ui_s;
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->ctxmenu_pool); ++i) {
                Ca_CtxMenu *cm = CA_POOL_AT(win->ctxmenu_pool, Ca_CtxMenu, i);
                if (!cm->in_use || !cm->open) continue;

                /* Compute menu height (mirrors paint.c logic) */
                float menu_h = 6.0f * ui_s; /* top + bottom inset */
                for (int mi = 0; mi < cm->item_count; ++mi) {
                    bool is_sep = (cm->items[mi][0] == '-' && cm->items[mi][1] == '\0');
                    menu_h += is_sep ? CTX_SEP_H : CTX_ITEM_H;
                }

                /* Apply same screen-edge clamping as paint to get display bounds */
                float mx_pos = cm->open_x;
                float my_pos = cm->open_y;
                if ((int)win->sc.extent.width  > 0 && mx_pos + CTX_MENU_W > (float)win->sc.extent.width)
                    mx_pos = (float)win->sc.extent.width  - CTX_MENU_W;
                if ((int)win->sc.extent.height > 0 && my_pos + menu_h > (float)win->sc.extent.height)
                    my_pos = (float)win->sc.extent.height - menu_h;
                if (mx_pos < 0.0f) mx_pos = 0.0f;
                if (my_pos < 0.0f) my_pos = 0.0f;

                bool inside_menu = (mx >= mx_pos && mx <= mx_pos + CTX_MENU_W &&
                                    my >= my_pos && my <= my_pos + menu_h);

                cm->open = false;
                cm->hover_index = -1;
                if (cm->node) cm->node->dirty |= CA_DIRTY_CONTENT;

                if (inside_menu) {
                    float iy = my_pos + 3.0f * ui_s; /* top inset (mirrors paint) */
                    for (int mi = 0; mi < cm->item_count; ++mi) {
                        bool is_sep = (cm->items[mi][0] == '-' && cm->items[mi][1] == '\0');
                        float this_h = is_sep ? CTX_SEP_H : CTX_ITEM_H;
                        if (!is_sep && my >= iy && my <= iy + this_h) {
                            if (cm->on_select)
                                cm->on_select(mi, cm->select_data);
                            break;
                        }
                        iy += this_h;
                    }
                    click_consumed = true;
                }
                break; /* only one menu open at a time */
            }
        }

        if (!click_consumed && ca_pool_slot_count(&win->select_pool) > 0) {
            /* An open select list is an overlay: a click on an option picks it
               and a click on its own header closes it, both consumed so they
               never reach widgets underneath. A click elsewhere only closes
               the list and still reaches whatever it landed on. */
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->select_pool); ++i) {
                Ca_Select *sel = CA_POOL_AT(win->select_pool, Ca_Select, i);
                if (!sel->in_use || !sel->node || !sel->open) continue;
                if (node_is_ancestor_hidden(sel->node)) { sel->open = false; continue; }
                const float opt_y = sel->node->y + sel->node->h;
                const float opt_h = sel->node->h;
                int visible = sel->option_count < CA_SELECT_MAX_VISIBLE
                              ? sel->option_count : CA_SELECT_MAX_VISIBLE;
                int scroll = sel->scroll_offset;
                if (scroll > sel->option_count - visible) scroll = sel->option_count - visible;
                if (scroll < 0) scroll = 0;
                const bool in_x = mx >= sel->node->x && mx <= sel->node->x + sel->node->w;
                const bool on_list = in_x && my >= opt_y && my < opt_y + opt_h * (float)visible;
                const bool on_header = point_in_node(sel->node, mx, my);
                sel->open = false;
                sel->hover_item = -1;
                sel->scroll_accum = 0.0f;
                sel->node->dirty |= CA_DIRTY_CONTENT;
                if (on_list) {
                    sel->selected = scroll + (int)((my - opt_y) / opt_h);
                    if (sel->on_change) sel->on_change(sel, sel->change_data);
                }
                if (on_list || on_header) click_consumed = true;
            }
        }

        if (!click_consumed) {
        /* Click on an input or button focuses it */
        Ca_Node *clicked_focus = NULL;

        if (ca_pool_slot_count(&win->input_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->input_pool); ++i) {
                Ca_TextInput *inp = CA_POOL_AT(win->input_pool, Ca_TextInput, i);
                if (!inp->in_use || !inp->node) continue;
                if (is_effectively_disabled(inp->node)) continue;
                if (point_reaches_node(inp->node, mx, my, top_z)) {
                    clicked_focus = inp->node;
                    if (inp->multiline) {
                        int previous = inp->cursor;
                        inp->cursor = ca_input_hit(inp, mx, my);
                        if (!(win->mouse_mods & CA_MOD_SHIFT)) inp->sel_start = inp->cursor;
                        else if (inp->sel_start < 0) inp->sel_start = previous;
                        inp->selecting = true;
                        inp->node->dirty |= CA_DIRTY_CONTENT;
                    }
                    break;
                }
            }
        }

        if (!clicked_focus && !win->app_keyboard &&
            ca_pool_slot_count(&win->button_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->button_pool); ++i) {
                Ca_Button *btn = CA_POOL_AT(win->button_pool, Ca_Button, i);
                if (!btn->in_use || !btn->node) continue;
                if (!btn->keyboard_focusable) continue;
                if (is_effectively_disabled(btn->node)) continue;
                if (point_reaches_node(btn->node, mx, my, top_z)) {
                    clicked_focus = btn->node;
                    break;
                }
            }
        }

        /* Update focus */
        Ca_Node *old_focus = win->focused_node;
        win->focused_node = clicked_focus; /* NULL if clicked empty space = defocus */
        if (old_focus != win->focused_node) {
            if (old_focus) old_focus->dirty |= CA_DIRTY_CONTENT;
            if (win->focused_node) win->focused_node->dirty |= CA_DIRTY_CONTENT;
        }

        /* Fire one button callback — z-aware and area-aware.  Earlier this
           fired every button at the winning z-index under the cursor; when
           toolbar nodes were rebuilt or overlapped, multiple mutually
           exclusive buttons could run in one click and the later callback
           would overwrite the earlier state.  Match hover picking: highest
           stacking context first, then the most specific/smallest node. */
        if (ca_pool_slot_count(&win->button_pool) > 0) {
            int16_t best_z = INT16_MIN;
            Ca_Button *best_btn = NULL;
            float best_area = 1e18f;
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->button_pool); ++i) {
                Ca_Button *btn = CA_POOL_AT(win->button_pool, Ca_Button, i);
                if (!btn->in_use || !btn->on_click || !btn->node) continue;
                if (is_effectively_disabled(btn->node)) continue;
                if (!point_reaches_node(btn->node, mx, my, top_z)) continue;
                const int16_t btn_z = node_effective_z(btn->node);
                if (btn_z > best_z) {
                    best_z = btn_z;
                    best_area = btn->node->w * btn->node->h;
                    best_btn = btn;
                } else if (btn_z == best_z) {
                    float area = btn->node->w * btn->node->h;
                    if (!best_btn || area < best_area) {
                        best_area = area;
                        best_btn = btn;
                    }
                }
            }
            if (best_btn) {
                best_btn->last_click_x     = mx - best_btn->node->x;
                best_btn->last_click_y     = my - best_btn->node->y;
                best_btn->last_click_valid = true;
                best_btn->on_click(best_btn, best_btn->click_data);
            }
        }

        /* Checkbox toggle */
        if (ca_pool_slot_count(&win->checkbox_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->checkbox_pool); ++i) {
                Ca_Checkbox *cb = CA_POOL_AT(win->checkbox_pool, Ca_Checkbox, i);
                if (!cb->in_use || !cb->node) continue;
                if (is_effectively_disabled(cb->node)) continue;
                if (point_reaches_node(cb->node, mx, my, top_z)) {
                    cb->checked = !cb->checked;
                    cb->node->dirty |= CA_DIRTY_CONTENT;
                    if (cb->on_change) cb->on_change(cb, cb->change_data);
                }
            }
        }

        /* Radio select */
        if (ca_pool_slot_count(&win->radio_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->radio_pool); ++i) {
                Ca_Radio *r = CA_POOL_AT(win->radio_pool, Ca_Radio, i);
                if (!r->in_use || !r->node) continue;
                if (is_effectively_disabled(r->node)) continue;
                if (point_reaches_node(r->node, mx, my, top_z)) {
                    /* Deselect all radios in the same group */
                    for (uint32_t j = 0; j < ca_pool_slot_count(&win->radio_pool); ++j) {
                        Ca_Radio *o = CA_POOL_AT(win->radio_pool, Ca_Radio, j);
                        if (o->in_use && o->group == r->group && o->value) {
                            o->value = 0;
                            o->node->dirty |= CA_DIRTY_CONTENT;
                        }
                    }
                    r->value = 1;
                    r->node->dirty |= CA_DIRTY_CONTENT;
                    if (r->on_change) r->on_change((Ca_Checkbox*)r, r->change_data);
                }
            }
        }

        /* Toggle */
        if (ca_pool_slot_count(&win->toggle_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->toggle_pool); ++i) {
                Ca_Toggle *t = CA_POOL_AT(win->toggle_pool, Ca_Toggle, i);
                if (!t->in_use || !t->node) continue;
                if (is_effectively_disabled(t->node)) continue;
                if (point_reaches_node(t->node, mx, my, top_z)) {
                    t->on = !t->on;
                    t->node->dirty |= CA_DIRTY_CONTENT;
                    if (t->on_change) t->on_change(t, t->change_data);
                }
            }
        }

        /* Select dropdown — open on header click (open lists are resolved above) */
        if (ca_pool_slot_count(&win->select_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->select_pool); ++i) {
                Ca_Select *sel = CA_POOL_AT(win->select_pool, Ca_Select, i);
                if (!sel->in_use || !sel->node) continue;
                if (is_effectively_disabled(sel->node)) continue;
                if (node_is_ancestor_hidden(sel->node)) {
                    sel->open = false;
                    continue;
                }
                if (point_reaches_node(sel->node, mx, my, top_z)) {
                    sel->open = true;
                    /* Scroll so selected item is visible */
                    {
                        int visible = sel->option_count < CA_SELECT_MAX_VISIBLE
                                      ? sel->option_count : CA_SELECT_MAX_VISIBLE;
                        if (sel->selected >= sel->scroll_offset + visible)
                            sel->scroll_offset = sel->selected - visible + 1;
                        else if (sel->selected < sel->scroll_offset)
                            sel->scroll_offset = sel->selected;
                    }
                    sel->node->dirty |= CA_DIRTY_CONTENT;
                }
            }
        }

        /* Menu bar header clicks (no dropdown is open) */
        if (ca_pool_slot_count(&win->menubar_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->menubar_pool); ++i) {
                Ca_MenuBar *mb = CA_POOL_AT(win->menubar_pool, Ca_MenuBar, i);
                if (!mb->in_use || !mb->node || mb->active_menu >= 0) continue;
                for (int mi = 0; mi < mb->menu_count; ++mi) {
                    if (mb->menus[mi].header_node &&
                        point_reaches_node(mb->menus[mi].header_node, mx, my, top_z)) {
                        mb->active_menu = mi;
                        mb->hover_item = -1;
                        mb->hover_sub_item = -1;
                        mb->node->dirty |= CA_DIRTY_CONTENT;
                        break;
                    }
                }
            }
        }

        /* Tab bar clicks */
        if (ca_pool_slot_count(&win->tabbar_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->tabbar_pool); ++i) {
                Ca_TabBar *tb = CA_POOL_AT(win->tabbar_pool, Ca_TabBar, i);
                if (!tb->in_use || !tb->node) continue;
                if (is_effectively_disabled(tb->node)) continue;
                for (int ti = 0; ti < tb->count; ++ti) {
                    if (!tb->tab_nodes[ti]) continue;
                    if (point_reaches_node(tb->tab_nodes[ti], mx, my, top_z)) {
                        const Ca_Node *tab = tb->tab_nodes[ti];
                        if (tb->closable && tb->on_close &&
                            mx >= tab->x + tab->w - ca_tab_close_zone(tab)) {
                            tb->on_close(tb, ti, tb->close_data);
                            break;
                        }
                        if (tb->active != ti) {
                            tabbar_activate(tb, ti);
                            tabbar_reveal_active(tb);
                            if (tb->on_change) tb->on_change(tb, tb->change_data);
                        }
                        break;
                    }
                }
            }
        }

        /* Tree node expand/collapse */
        if (ca_pool_slot_count(&win->treenode_pool) > 0) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->treenode_pool); ++i) {
                Ca_TreeNode *tn = CA_POOL_AT(win->treenode_pool, Ca_TreeNode, i);
                if (!tn->in_use || !tn->node) continue;
                if (is_effectively_disabled(tn->node)) continue;
                /* Click on the first child (header row) */
                if (tn->node->child_count > 0) {
                    Ca_Node *hdr = tn->node->children[0];
                    if (point_reaches_node(hdr, mx, my, top_z)) {
                        if (!tn->is_leaf) {
                            tn->expanded = !tn->expanded;
                            /* Hide/show children after the header */
                            for (uint32_t ci = 1; ci < tn->node->child_count; ++ci) {
                                tn->node->children[ci]->desc.hidden = !tn->expanded;
                                tn->node->children[ci]->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
                            }
                            tn->node->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
                        }
                        if (tn->on_toggle) tn->on_toggle(tn, tn->toggle_data);
                    }
                }
            }
        }

        } /* end !click_consumed */

        /* Context menu — right-click detection is below */
    }

    /* Right-button gestures distinguish release context menus from thresholded drags. */
    bool right_now=win->mouse_buttons[1];
    bool right_pressed=win->right_click_this_frame || (right_now&&!win->prev_mouse_right);
    if (right_pressed) {
        if (!win->right_click_this_frame) {win->right_press_x=mx;win->right_press_y=my;}
        win->right_gesture_pending=true; win->right_gesture_moved=false;
    }
    if (win->right_gesture_pending) {
        double dx=mx-win->right_press_x,dy=my-win->right_press_y;
        if (dx*dx+dy*dy>16*ui_s*ui_s) win->right_gesture_moved=true;
    }
    if (right_pressed&&!win->user_drag_node&&!left_down) {
        float px=win->right_click_this_frame ? (float)win->right_press_x : mx;
        float py=win->right_click_this_frame ? (float)win->right_press_y : my;
        Ca_Node *target=drag_target(win,px,py,1);
        if (target) {
            win->user_drag_node=target; win->user_drag_button=1;
            win->user_drag_start_x=px; win->user_drag_start_y=py; win->user_drag_active=false;
        }
    }
    bool right_capture=win->user_drag_node&&win->user_drag_button==1;
    if (right_capture&&!win->user_drag_active) {
        float dx=mx-win->user_drag_start_x,dy=my-win->user_drag_start_y;
        if (dx*dx+dy*dy>16*ui_s*ui_s) {
            win->user_drag_active=true;
            dispatch_drag(win,win->user_drag_node,win->user_drag_node->drag_fn_start,mx,my);
        }
    }
    bool right_click_release=win->right_gesture_pending&&!right_now&&!win->right_gesture_moved;
    if (ca_pool_slot_count(&win->ctxmenu_pool) > 0) {
        if (right_pressed || right_click_release) {
            /* Close any currently-open context menu first */
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->ctxmenu_pool); ++i) {
                Ca_CtxMenu *cm = CA_POOL_AT(win->ctxmenu_pool, Ca_CtxMenu, i);
                if (cm->in_use && cm->open) {
                    cm->open = false;
                    cm->hover_index = -1;
                    if (cm->node) cm->node->dirty |= CA_DIRTY_CONTENT;
                }
            }
            /* Find the most specific (smallest-area) context menu under cursor.
               This ensures a tree-node menu wins over its parent container. */
            Ca_CtxMenu *best      = NULL;
            float       best_area = 1e30f;
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->ctxmenu_pool); ++i) {
                Ca_CtxMenu *cm = CA_POOL_AT(win->ctxmenu_pool, Ca_CtxMenu, i);
                if (!cm->in_use || !cm->node) continue;
                if (node_is_ancestor_hidden(cm->node)) continue;
                if (is_effectively_disabled(cm->node)) continue;
                if (!point_within_clip_ancestors(cm->node, mx, my)) continue;
                if (point_reaches_node(cm->node, mx, my, top_z)) {
                    float area = cm->node->w * cm->node->h;
                    if (area < best_area) { best_area = area; best = cm; }
                }
            }
            if (best && right_click_release && point_within_clip_ancestors(best->node,(float)win->right_press_x,(float)win->right_press_y) &&
                point_reaches_node(best->node,(float)win->right_press_x,(float)win->right_press_y,top_z)) {
                best->open   = true;
                best->hover_index = -1;
                best->open_x = mx;
                best->open_y = my;
                if (best->on_open) {
                    best->on_open(mx - best->node->x, my - best->node->y,
                                  mx, my, best->open_data);
                }
                if (best->node) best->node->dirty |= CA_DIRTY_CONTENT;
            }
        }
    }
    if (!right_now) win->right_gesture_pending=false;
    win->prev_mouse_right = right_now;

    update_context_menu_hover(win, mx, my, ui_s);

    /* --- Slider drag handling --- */
    if (ca_pool_slot_count(&win->slider_pool) > 0) {
        bool left_down = win->mouse_buttons[0];
        if (left_down && !win->drag_node) {
            /* Check if we're starting a drag on a slider */
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->slider_pool); ++i) {
                Ca_Slider *sl = CA_POOL_AT(win->slider_pool, Ca_Slider, i);
                if (!sl->in_use || !sl->node) continue;
                if (is_effectively_disabled(sl->node)) continue;
                if (point_reaches_node(sl->node, mx, my, top_z)) {
                    win->drag_node = sl->node;
                    win->drag_start_x = mx;
                    win->drag_start_value = sl->value;
                    break;
                }
            }
        }
        if (win->drag_node && left_down) {
            /* Update slider value from drag */
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->slider_pool); ++i) {
                Ca_Slider *sl = CA_POOL_AT(win->slider_pool, Ca_Slider, i);
                if (!sl->in_use || sl->node != win->drag_node) continue;
                float range = sl->max_val - sl->min_val;
                float pct = (mx - sl->node->x) / sl->node->w;
                if (pct < 0.0f) pct = 0.0f;
                if (pct > 1.0f) pct = 1.0f;
                float new_val = sl->min_val + pct * range;
                if (new_val != sl->value) {
                    sl->value = new_val;
                    sl->node->dirty |= CA_DIRTY_CONTENT;
                    if (sl->on_change) sl->on_change(sl, sl->change_data);
                }
                break;
            }
        }
        if (!left_down && win->drag_node) {
            win->drag_node = NULL;
        }
    }

    if (ca_pool_slot_count(&win->color_picker_pool) > 0)
        ca_color_picker_input(win, mx, my, win->mouse_buttons[0],
                              win->mouse_click_this_frame, top_z, ui_s);

    /* --- Splitter drag handling --- */
    if (ca_pool_slot_count(&win->splitter_pool) > 0) {
        bool left_down = win->mouse_buttons[0];

        /* Start splitter drag */
        if (left_down && win->mouse_click_this_frame) {
            for (uint32_t i = 0; i < ca_pool_slot_count(&win->splitter_pool); ++i) {
                Ca_Splitter *sp = CA_POOL_AT(win->splitter_pool, Ca_Splitter, i);
                if (!sp->in_use || !sp->node) continue;
                Ca_Node *n = sp->node;
                if (node_effective_z(n) >= top_z && point_in_splitter_handle(n, mx, my)) {
                    sp->drag_anchor = sp->direction == CA_HORIZONTAL ? mx : my;
                    sp->dragging = true;
                    n->dirty |= CA_DIRTY_CONTENT;
                }
            }
        }

        /* Track hover separately from the hovered node, since a pane can
           win hit testing inside the divider's expanded hit area. */
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->splitter_pool); ++i) {
            Ca_Splitter *sp = CA_POOL_AT(win->splitter_pool, Ca_Splitter, i);
            if (!sp->in_use || !sp->node) continue;
            bool now_hovered = !win->pointer_over_overlay &&
                               node_effective_z(sp->node) >= top_z &&
                               point_in_splitter_handle(sp->node, mx, my);
            if (now_hovered != sp->bar_hovered) {
                sp->bar_hovered = now_hovered;
                sp->node->dirty |= CA_DIRTY_CONTENT;
            }
            if (now_hovered) {
                const float along = sp->direction == CA_HORIZONTAL ? my : mx;
                if (sp->pointer_along != along) {
                    sp->pointer_along = along;
                    sp->node->dirty |= CA_DIRTY_CONTENT;
                }
            }
        }

        /* Update splitter ratio during drag */
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->splitter_pool); ++i) {
            Ca_Splitter *sp = CA_POOL_AT(win->splitter_pool, Ca_Splitter, i);
            if (!sp->in_use || !sp->dragging) continue;
            if (!left_down) {
                sp->dragging = false;
                if (sp->node) sp->node->dirty |= CA_DIRTY_CONTENT;
                continue;
            }
            Ca_Node *n = sp->node;
            bool is_h = (sp->direction == CA_HORIZONTAL);
            float total = is_h ? n->w : n->h;
            if (total <= sp->bar_size) continue;
            /* Center the bar under the cursor rather than placing its
               leading edge there — matches where the user actually grabbed
               the handle (its visual/hit-test center), instead of drifting
               the bar bar_size/2 to the right/below the cursor. */
            float cursor_x = mx, cursor_y = my;
            if (mx < 0.0f || my < 0.0f) {
                int window_x, window_y;
                if (!ca_window_cursor_screen_position(win, &cursor_x, &cursor_y)) continue;
                ca_window_get_rect(win, &window_x, &window_y, NULL, NULL);
                cursor_x -= window_x;
                cursor_y -= window_y;
            }
            const float along = is_h ? cursor_y : cursor_x;
            const float cross = is_h ? cursor_x : cursor_y;
            if (sp->pointer_along != along || sp->pointer_cross != cross) {
                sp->pointer_along = along;
                sp->pointer_cross = cross;
                n->dirty |= CA_DIRTY_CONTENT;
            }
            float local = cross - (is_h ? n->x : n->y) - sp->bar_size * 0.5f;
            const float space = total - sp->bar_size;
            const float first_px = ca_split_clamp_first_size(sp, space, local);
            const float new_ratio = first_px / space;
            if (new_ratio != sp->ratio) {
                sp->ratio = new_ratio;
                if (sp->fixed_pane != CA_SPLIT_FIXED_NONE)
                    sp->fixed_px = sp->fixed_pane == CA_SPLIT_FIXED_FIRST ? first_px : space - first_px;
                n->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
                if (sp->on_resize)
                    sp->on_resize(new_ratio, sp->user_data);
            }
        }
    }

    /* Generic drag interaction; left remains immediate, right waits for movement. */
    {
        if (win->mouse_click_this_frame && !win->user_drag_node) {
            float px=(float)win->mouse_press_x,py=(float)win->mouse_press_y;
            Ca_Node *best=drag_target(win,px,py,0);
            if (best) {
                ca_drag_preview_clear(win);
                win->user_drag_node=best; win->user_drag_button=0;
                win->user_drag_start_x=px; win->user_drag_start_y=py; win->user_drag_active=true;
                dispatch_drag(win,best,best->drag_fn_start,mx,my);
            }
        }
        Ca_Node *node=win->user_drag_node;
        bool down=win->mouse_buttons[win->user_drag_button];
        if (node&&win->user_drag_active&&down) {
            if (!win->user_drag_button) ca_drag_preview_update(win);
            dispatch_drag(win,node,node->drag_fn_move,mx,my);
        }
        if (!node&&win->user_drag_active) ca_drag_preview_clear(win);
        if (!down&&(node||win->user_drag_active)) {
            ca_drag_preview_clear(win);
            if (win->user_drag_active) dispatch_drag(win,node,node ? node->drag_fn_end : NULL,mx,my);
            win->user_drag_node=NULL; win->user_drag_active=false;
        }
    }

    /* --- Hover tracking --- */
    Ca_Node *previous_hovered = win->hovered_node;
    win->hovered_node = NULL;

    const bool over_overlay = win->pointer_over_overlay;

    if (!over_overlay && ca_pool_slot_count(&win->node_pool) > 0) {
        /* Find the deepest / smallest node under the cursor (most specific hit).
           When two nodes have identical area (common for an auto-sized
           parent that wraps a single child — e.g. a tree-node container
           around its header row), prefer the descendant so CSS :hover
           ancestor-walk semantics still light up classes on the inner
           node (.tree-row, etc.). Pool insertion order isn't reliable
           after frees/reuses so we explicitly test ancestry. */
        Ca_Node *best = NULL;
        float    best_area = 1e18f;

        /* Pass 1 — find the highest effective z-index among all hit nodes
           that are hover-eligible.  This implements CSS stacking-context
           semantics: every node in a z>0 subtree (e.g. the sticky overlay,
           z=5) renders visually above all z=0 content, so it must also win
           hover priority over any z=0 node regardless of area.
           Nodes marked no_hover (e.g. the full-window popup_host overlay)
           are excluded so they cannot inflate max_ez and block everything
           else when no popup is active. */
        const int16_t max_ez = pointer_top_z(win, mx, my);

        /* Pass 2 — among nodes whose effective z matches max_ez, pick the
           most-specific one using the original area + descendant logic. */
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
            Ca_Node *n = CA_POOL_AT(win->node_pool, Ca_Node, i);
            if (!node_is_pointer_candidate(n, mx, my)) continue;
            if (node_effective_z(n) != max_ez) continue;
            float area = n->w * n->h;
            if (area < best_area) {
                best_area = area; best = n;
            } else if (best && area == best_area) {
                /* Tie — prefer n if it's a descendant of best (deeper). */
                for (Ca_Node *p = n->parent; p; p = p->parent) {
                    if (p == best) { best = n; break; }
                }
            }
        }

        for (Ca_Node *n = best; n; n = n->parent) {
            if (n->widget_type == CA_WIDGET_SPLITTER &&
                node_effective_z(n) == max_ez && point_in_splitter_handle(n, mx, my)) {
                best = n;
                break;
            }
        }

        /* Tree-node containers wrap their clickable header row as
           children[0].  The container often auto-sizes to the same
           bounds as the header, producing an area-tie that the loop
           above resolves via descendant-preference — but with hidden
           children participating in layout, scroll baking offsets, or
           floating-point edge cases the container can still come out
           on top.  Descend to the header row whenever the deepest hit
           landed on a tree-node container so .tree-row :hover lights
           up reliably (and the geometric hover paint in paint.c picks
           up the resolved CSS background on every frame). */
        while (best && best->widget_type == CA_WIDGET_TREENODE &&
               best->child_count > 0 && best->children[0] &&
               !best->children[0]->desc.hidden &&
               point_in_node(best->children[0], mx, my)) {
            best = best->children[0];
        }
        win->hovered_node = best;
    }

    if (previous_hovered != win->hovered_node) {
        if (previous_hovered && previous_hovered->widget_type == CA_WIDGET_SPLITTER)
            previous_hovered->dirty |= CA_DIRTY_CONTENT;
        if (win->hovered_node && win->hovered_node->widget_type == CA_WIDGET_SPLITTER)
            win->hovered_node->dirty |= CA_DIRTY_CONTENT;
    }

    /* Mark any open select dropdown's node dirty every frame so paint_overlays
       runs and can update hover_item and fire on_hover during mouse motion.
       Dropdown items are overlay draw commands (not Ca_Nodes), so hovered_node
       never changes while the cursor is over them — without this, paint_overlays
       only runs when something else marks a node dirty, causing on_hover to stall. */
    if (ca_pool_slot_count(&win->select_pool) > 0) {
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->select_pool); ++i) {
            Ca_Select *sel = CA_POOL_AT(win->select_pool, Ca_Select, i);
            if (sel->in_use && sel->open && sel->node)
                sel->node->dirty |= CA_DIRTY_CONTENT;
        }
    }
}

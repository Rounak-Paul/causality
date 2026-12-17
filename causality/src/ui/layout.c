// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* layout.c — flexbox-inspired single-axis layout with full flex support */
#include "../platform/platform.h"
#include "layout.h"
#include "css.h"
#include "font.h"
#include "inline_layout.h"
#include "scrollbar.h"
#include "title_bar.h"
#include "widget.h"

static float node_ui_scale(const Ca_Node *node)
{
    return (node && node->window && node->window->ui_scale > 0.0f)
        ? node->window->ui_scale
        : 1.0f;
}

/** Translates descendants after an out-of-flow container resolves trailing anchors. */
static void translate_positioned_descendants(Ca_Node *node, float dx, float dy)
{
    if (!node || (dx == 0.0f && dy == 0.0f)) return;
    for (uint32_t i = 0; i < node->child_count; ++i) {
        Ca_Node *child = node->children[i];
        if (!child || child->desc.position == CA_POSITION_FIXED) continue;
        child->x += dx;
        child->y += dy;
        translate_positioned_descendants(child, dx, dy);
    }
}

static float glyph_adv(Ca_FontTier *tier, uint32_t cp,
                       float cs, float desired_size)
{
    Ca_FontTier *glyph_tier = tier;
    Ca_Glyph *g = ca_font_glyph_from_tier(tier, cp, &glyph_tier);
    if (!g) return 0.0f;
    float cs_eff = ca_font_glyph_cs_eff(glyph_tier, desired_size, cs);
    return g->xadvance / cs_eff;
}

/* Measure the height a wrapped text label will occupy given its laid-out width.
   Mirrors the first pass of paint_text_wrapped() in paint.c but returns early
   with just the line count × line height.  Returns 0 if not applicable. */
static float measure_wrapped_text_height(Ca_Node *node)
{
    if (node->widget_type != CA_WIDGET_LABEL || !node->widget)
        return 0.0f;
    if (!node->desc.text_wrap)
        return 0.0f;
    Ca_Label *lbl = (Ca_Label *)node->widget;
    const char *txt = ca_label_get_text(lbl);
    if (!lbl->in_use || txt[0] == '\0')
        return 0.0f;

    Ca_Window *win = node->window;
    if (!win || !win->instance || !win->instance->font)
        return 0.0f;
    Ca_Font *font = win->instance->font;

    float ui_s = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    float cs   = font->content_scale / ui_s;
    float desired_size = node->desc.font_size > 0.0f ? node->desc.font_size : font->default_size;
    Ca_FontTier *tier  = ca_font_select_tier_for_size(font, desired_size * ui_s, node->desc.font_bold);
    if (!tier) return 0.0f;
    float font_scale   = desired_size / tier->logical_px;
    float metric_scale = font_scale * ui_s;

    float line_height = (tier->ascent - tier->descent + tier->line_gap) * metric_scale;
    if (line_height < 1.0f) line_height = desired_size * ui_s * 1.3f;
    if (node->desc.line_height > 0.0f) line_height = node->desc.line_height;

    float max_w = node->w - node->desc.padding_left - node->desc.padding_right;
    if (max_w < 1.0f) return 0.0f;

    float space_adv = glyph_adv(tier, ' ', cs, desired_size);
    float cur_line_w = 0.0f;
    bool line_start = true;
    int line_count = 1;
    const char *p = txt;
    while (*p) {
        if (line_start) cur_line_w = ca_text_indent(&p, space_adv);
        bool joined = !line_start && cur_line_w > 0.0f;
        float room = line_start ? max_w - cur_line_w : max_w;
        const char *word_start = p;
        float word_w = 0.0f;
        while (*p && *p != ' ' && *p != '\n') {
            uint32_t cp = ca_utf8_decode(&p);
            word_w += glyph_adv(tier, cp, cs, desired_size);
        }
        float with_space = cur_line_w + (joined ? space_adv : 0.0f) + word_w;
        if (word_w > room) {
            /* A word wider than a line starts its own line, after any
               indentation, and breaks between glyphs, matching
               paint_text_wrapped(). */
            if (joined) {
                line_count++;
                cur_line_w = 0.0f;
            }
            for (const char *q = word_start; q < p;) {
                float adv = glyph_adv(tier, ca_utf8_decode(&q), cs, desired_size);
                if (cur_line_w > 0.0f && cur_line_w + adv > max_w) {
                    line_count++;
                    cur_line_w = 0.0f;
                }
                cur_line_w += adv;
            }
        } else if (joined && with_space > max_w) {
            line_count++;
            cur_line_w = word_w;
        } else {
            cur_line_w = with_space;
        }
        line_start = *p == '\n';
        if (line_start) line_count++;
        if (*p) p++;
    }

    return node->desc.padding_top + line_height * line_count + node->desc.padding_bottom;
}

static float measure_text_width(Ca_Node *node, const char *txt)
{
    if (!txt || txt[0] == '\0') return 0.0f;

    Ca_Window *win = node->window;
    if (!win || !win->instance || !win->instance->font)
        return 0.0f;
    Ca_Font *font = win->instance->font;

    float ui_s = win->ui_scale > 0.0f ? win->ui_scale : 1.0f;
    float cs   = font->content_scale / ui_s;
    float desired_size = node->desc.font_size > 0.0f ? node->desc.font_size : font->default_size;
    Ca_FontTier *tier  = ca_font_select_tier_for_size(font, desired_size * ui_s, node->desc.font_bold);
    if (!tier) return 0.0f;

    float line_w = 0.0f;
    float max_w = 0.0f;
    const char *p = txt;
    while (*p) {
        if (*p == '\n') {
            if (line_w > max_w) max_w = line_w;
            line_w = 0.0f;
            p++;
            continue;
        }
        uint32_t cp = ca_utf8_decode(&p);
        line_w += glyph_adv(tier, cp, cs, desired_size) + node->desc.letter_spacing;
    }
    if (line_w > max_w) max_w = line_w;

    return max_w;
}

static float measure_node_text_width(Ca_Node *node)
{
    const char *txt = NULL;
    float extra_w = 0.0f;
    float ui_s = node_ui_scale(node);

    switch (node->widget_type) {
    case CA_WIDGET_LABEL: {
        Ca_Label *lbl = (Ca_Label *)node->widget;
        if (lbl && lbl->in_use) txt = ca_label_get_text(lbl);
        break;
    }
    case CA_WIDGET_BUTTON: {
        Ca_Button *btn = (Ca_Button *)node->widget;
        if (btn && btn->in_use) txt = btn->text;
        break;
    }
    case CA_WIDGET_TEXT_INPUT: {
        Ca_TextInput *inp = (Ca_TextInput *)node->widget;
        if (inp && inp->in_use)
            txt = inp->text[0] ? inp->text : inp->placeholder;
        break;
    }
    case CA_WIDGET_CHECKBOX: {
        Ca_Checkbox *cb = (Ca_Checkbox *)node->widget;
        if (cb && cb->in_use) {
            txt = cb->text;
            float h = node->desc.height > 0.0f ? node->desc.height : 20.0f * ui_s;
            extra_w = h * 0.8f + 7.0f * ui_s;
        }
        break;
    }
    case CA_WIDGET_RADIO: {
        Ca_Radio *r = (Ca_Radio *)node->widget;
        if (r && r->in_use) {
            txt = r->text;
            float h = node->desc.height > 0.0f ? node->desc.height : 20.0f * ui_s;
            extra_w = h * 0.8f + 7.0f * ui_s;
        }
        break;
    }
    case CA_WIDGET_SELECT: {
        Ca_Select *sel = (Ca_Select *)node->widget;
        if (sel && sel->in_use && sel->selected >= 0 && sel->selected < sel->option_count) {
            txt = sel->options[sel->selected];
            extra_w = 18.0f * ui_s;
        }
        break;
    }
    case CA_WIDGET_TREENODE: {
        Ca_TreeNode *tn = (Ca_TreeNode *)node->widget;
        if (tn && tn->in_use) {
            txt = tn->text;
            float fs = node->desc.font_size > 0.0f ? node->desc.font_size : 12.0f;
            extra_w = fs * ui_s;
            if (tn->icon[0]) extra_w += fs * ui_s;
        }
        break;
    }
    default:
        break;
    }

    return measure_text_width(node, txt) + extra_w +
           node->desc.padding_left + node->desc.padding_right;
}

/* Estimate a node's natural size along a given axis (true=height, false=width).
   Used for auto-sizing children that have no explicit size and no flex-grow. */
/* Width a child will take inside a parent whose content box is avail_w wide,
   or 0 when the parent's width is not known yet. */
static float hint_width(const Ca_Node *child, float avail_w)
{
    float w = avail_w - child->desc.margin_left - child->desc.margin_right;
    if (child->desc.width > 0.0f)
        w = child->desc.width_pct ? avail_w * child->desc.width / 100.0f : child->desc.width;
    else if (child->desc.max_w > 0.0f && w > child->desc.max_w)
        w = child->desc.max_w;
    return w > 0.0f ? w : 0.0f;
}

/* Height of a wrapped label laid out at width, or 0 when it is not one. Before
   its first layout a label has no width of its own, so the width it is about to
   get must be supplied or every paragraph would measure as a single line. */
static float wrapped_height_at(Ca_Node *node, float width)
{
    float laid_out = node->w;
    if (width > 0.0f) node->w = width;
    float height = measure_wrapped_text_height(node);
    node->w = laid_out;
    return height;
}

/* Natural size of a node on one axis. For heights, avail_w is the width the
   node is expected to get (0 when unknown). */
static float content_size(Ca_Node *node, bool want_height, float avail_w)
{
    if (node->desc.hidden) return 0.0f;

    float sz = want_height ? node->desc.height : node->desc.width;
    if (sz > 0.0f) return sz;

    /* Scroll/auto overflow containers have bounded content: return 0 so the
       parent flex distribution can assign remaining space via flex-grow
       instead of inflating to the full scrollable content height.
       overflow:hidden (1) still sizes to its content — it only clips visually,
       matching standard CSS behaviour. */
    int ov = want_height ? node->desc.overflow_y : node->desc.overflow_x;
    if (ov > 1) return 0.0f;

    /* Leaf text-bearing widgets have intrinsic width, matching browser-like row sizing. */
    if (node->child_count == 0) {
        if (!want_height) return measure_node_text_width(node);
        float wrapped = wrapped_height_at(node, avail_w);
        return wrapped > 0.0f ? wrapped : 20.0f * node_ui_scale(node);
    }

    /* Inline formatting context: asking for height requires actually
       running the line-breaking pass (there is no way to predict wrapped
       line count without it, same reasoning as the flex-wrap row case
       just below). Asking for width falls through to the normal
       container width logic beneath — inline_flow containers are
       expected to be block-level with a width already resolved by their
       own parent (a paragraph-like container sized by its surrounding
       layout, not by its own wrapped content), so no special width
       simulation is attempted here. */
    if (node->desc.inline_flow && want_height) {
        float flow_w = node->desc.width > 0.0f ? node->desc.width : avail_w;
        if (flow_w <= 0.0f) flow_w = 9999.0f;
        float inner_w = flow_w - node->desc.padding_left - node->desc.padding_right;
        if (inner_w < 0.0f) inner_w = 0.0f;
        ca_inline_layout(node, inner_w);
        float content_h = node->inline_layout ? node->inline_layout->content_h : 0.0f;
        return node->desc.padding_top + content_h + node->desc.padding_bottom;
    }

    /* Container: compute from children */
    bool is_row  = (node->desc.direction == CA_DIR_ROW);
    bool do_wrap = (node->desc.flex_wrap == 1);
    float pad = want_height
        ? (node->desc.padding_top + node->desc.padding_bottom)
        : (node->desc.padding_left + node->desc.padding_right);
    float gap = node->desc.gap;

    /* The width this container's content box is expected to have. */
    float own_w = node->desc.width > 0.0f && !node->desc.width_pct ? node->desc.width : avail_w;
    if (node->desc.max_w > 0.0f && own_w > node->desc.max_w) own_w = node->desc.max_w;
    float content_w = own_w - node->desc.padding_left - node->desc.padding_right;
    if (content_w < 0.0f) content_w = 0.0f;

    /* For a wrapping row container, asking for height requires simulating
       line breaks to find how many lines there are. */
    if (do_wrap && is_row && want_height) {
        /* A percentage width is relative to the parent, so use the last laid-out width. */
        float row_w = node->desc.width_pct ? node->w : node->desc.width;
        if (row_w <= 0.0f) row_w = avail_w;
        if (row_w <= 0.0f) row_w = 9999.0f; /* will be constrained by parent later */
        float inner_w = row_w - node->desc.padding_left - node->desc.padding_right;
        if (inner_w < 0.0f) inner_w = 0.0f;

        float line_used = 0;
        uint32_t line_vis = 0;
        float line_cross = 0, total_cross = 0;
        uint32_t line_count = 0;

        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) continue;
            float cw = child->desc.width > 0.0f ? child->desc.width : content_size(child, false, 0.0f);
            if (cw <= 0.0f) cw = 20.0f * node_ui_scale(child);
            float ch = child->desc.height > 0.0f ? child->desc.height : content_size(child, true, cw);
            if (ch <= 0.0f) ch = 20.0f * node_ui_scale(child);

            float added = cw + (line_vis > 0 ? gap : 0);
            if (line_vis > 0 && line_used + added > inner_w) {
                total_cross += line_cross + (line_count > 0 ? gap : 0);
                line_count++;
                line_used = 0; line_vis = 0; line_cross = 0;
            }
            line_used += cw + (line_vis > 0 ? gap : 0);
            if (ch > line_cross) line_cross = ch;
            line_vis++;
        }
        if (line_vis > 0)
            total_cross += line_cross + (line_count > 0 ? gap : 0);

        return pad + total_cross;
    }

    /* For a wrapping column container, asking for width: similar logic */
    if (do_wrap && !is_row && !want_height) {
        float avail_h = node->desc.height_pct ? node->h : node->desc.height;
        if (avail_h <= 0.0f) avail_h = 9999.0f;
        float inner_h = avail_h - node->desc.padding_top - node->desc.padding_bottom;
        if (inner_h < 0.0f) inner_h = 0.0f;

        float line_used = 0;
        uint32_t line_vis = 0;
        float line_cross = 0, total_cross = 0;
        uint32_t line_count = 0;

        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) continue;
            float ch = child->desc.height > 0.0f ? child->desc.height
                : content_size(child, true, child->desc.width > 0.0f ? child->desc.width : child->w);
            if (ch <= 0.0f) ch = 20.0f * node_ui_scale(child);
            float cw = child->desc.width > 0.0f ? child->desc.width : content_size(child, false, 0.0f);
            if (cw <= 0.0f) cw = 20.0f * node_ui_scale(child);

            float added = ch + (line_vis > 0 ? gap : 0);
            if (line_vis > 0 && line_used + added > inner_h) {
                total_cross += line_cross + (line_count > 0 ? gap : 0);
                line_count++;
                line_used = 0; line_vis = 0; line_cross = 0;
            }
            line_used += ch + (line_vis > 0 ? gap : 0);
            if (cw > line_cross) line_cross = cw;
            line_vis++;
        }
        if (line_vis > 0)
            total_cross += line_cross + (line_count > 0 ? gap : 0);

        return pad + total_cross;
    }

    /*  Column + want_height  → sum child heights
        Row    + want_height  → max child heights
        Row    + want_width   → sum child widths
        Column + want_width   → max child widths */
    bool summing = (want_height && !is_row) || (!want_height && is_row);

    float total = 0.0f, max_val = 0.0f;
    uint32_t vis = 0;
    for (uint32_t i = 0; i < node->child_count; ++i) {
        Ca_Node *child = node->children[i];
        if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) continue;
        /* A column stretches its children; a row's widths are only known from the last layout. */
        float child_w = !want_height ? 0.0f
            : !is_row ? hint_width(child, content_w)
            : child->desc.width > 0.0f ? hint_width(child, content_w) : child->w;
        float csz = content_size(child, want_height, child_w);
        if (summing) total += csz; else if (csz > max_val) max_val = csz;
        vis++;
    }

    if (summing) {
        float gaps = (vis > 1) ? gap * (float)(vis - 1) : 0.0f;
        return pad + total + gaps;
    }
    return pad + max_val;
}

/* Compute the laid-out rect of a node given the available space.
   Recurses into children.  Supports:
     - flex-grow / flex-shrink
     - flex-wrap (wrap children to next line when main axis overflows)
     - align-items (start, center, end, stretch)
     - justify-content (start, center, end, space-between, space-around, space-evenly)
     - display: none  (hidden flag)
     - overflow: scroll (stores content_w/content_h for scroll range)     */

/* A flex line is a group of children that fit on one row/column in wrap mode. */
typedef struct {
    uint32_t start;          /* first child index in this line */
    uint32_t count;          /* number of visible children */
    float    total_fixed;    /* total fixed main-axis size + gaps */
    float    total_grow;     /* sum of flex-grow values */
    float    total_shrink;   /* sum of (flex_shrink_i * hypo_i) for CSS flex-shrink */
    float    cross_size;     /* max cross-axis size among children in this line */
} FlexLine;

typedef struct {
    uint32_t mark;
    float *child_hypo_main;
    float *child_margin_before;
    float *child_margin_after;
    float *child_margin_cross0;
    float *child_margin_cross1;
    float *cm_arr;
    float *cc_arr;
} LayoutScratch;

static bool layout_scratch_init(Ca_Window *win, LayoutScratch *scratch, uint32_t child_count)
{
    float *cursor;
    uint32_t next_used;

    if (!win || !win->layout_scratch)
        return false;
    if (child_count > win->layout_scratch_capacity - win->layout_scratch_used)
        return false;

    scratch->mark = win->layout_scratch_used;
    next_used = win->layout_scratch_used + child_count;
    cursor = win->layout_scratch + (size_t)scratch->mark * 7u;
    scratch->child_hypo_main = cursor; cursor += child_count;
    scratch->child_margin_before = cursor; cursor += child_count;
    scratch->child_margin_after = cursor; cursor += child_count;
    scratch->child_margin_cross0 = cursor; cursor += child_count;
    scratch->child_margin_cross1 = cursor; cursor += child_count;
    scratch->cm_arr = cursor; cursor += child_count;
    scratch->cc_arr = cursor;
    win->layout_scratch_used = next_used;
    return true;
}

static void layout_scratch_destroy(Ca_Window *win, const LayoutScratch *scratch)
{
    if (win)
        win->layout_scratch_used = scratch->mark;
}

static void layout_node(Ca_Node *node, float x, float y, float avail_w, float avail_h)
{
    /* display: none — zero size, recurse to clear children's dirty flags */
    if (node->desc.hidden) {
        node->x = x; node->y = y;
        node->w = 0; node->h = 0;
        node->dirty &= ~(CA_DIRTY_LAYOUT | CA_DIRTY_CHILDREN);
        for (uint32_t i = 0; i < node->child_count; ++i)
            layout_node(node->children[i], 0, 0, 0, 0);
        return;
    }

    /* Determine this node's own size — resolve percentages against available space */
    float w, h;
    bool auto_w, auto_h;
    if (node->desc.width_pct && node->desc.width > 0.0f) {
        w = avail_w * node->desc.width / 100.0f;
        auto_w = false;
    } else {
        w = (node->desc.width > 0.0f) ? node->desc.width : avail_w;
        auto_w = (node->desc.width <= 0.0f);
    }
    if (node->desc.height_pct && node->desc.height > 0.0f) {
        h = avail_h * node->desc.height / 100.0f;
        auto_h = false;
    } else {
        h = (node->desc.height > 0.0f) ? node->desc.height : avail_h;
        auto_h = (node->desc.height <= 0.0f);
    }

    if (node->desc.min_w > 0.0f && w < node->desc.min_w) w = node->desc.min_w;
    if (node->desc.max_w > 0.0f && w > node->desc.max_w) w = node->desc.max_w;
    if (node->desc.min_h > 0.0f && h < node->desc.min_h) h = node->desc.min_h;
    if (node->desc.max_h > 0.0f && h > node->desc.max_h) h = node->desc.max_h;

    /* aspect-ratio: if one axis is explicit and the other is auto, derive it */
    if (node->desc.aspect_ratio > 0.0f) {
        if (!auto_w && auto_h)       { h = w / node->desc.aspect_ratio; auto_h = false; }
        else if (auto_w && !auto_h)  { w = h * node->desc.aspect_ratio; auto_w = false; }
    }

    node->x = x;
    node->y = y;
    node->w = w;
    node->h = h;
    node->dirty &= ~(CA_DIRTY_LAYOUT | CA_DIRTY_CHILDREN);

    /* Pre-measure wrapped text labels so their height is known before
       the parent container's auto-sizing pass.  Must happen after
       node->w is set (needed for word-wrap line breaking). */
    if (auto_h && node->child_count == 0) {
        float mh = measure_wrapped_text_height(node);
        if (mh > 0.0f) {
            node->h = mh;
            node->content_h = mh;
            h = mh;
        }
    }

    /* --- Splitter custom layout: size two panes based on ratio --- */
    if (node->widget_type == CA_WIDGET_SPLITTER && node->widget) {
        Ca_Splitter *sp = (Ca_Splitter *)node->widget;
        bool is_h = (sp->direction == CA_HORIZONTAL);
        float total = is_h ? w : h;
        uint32_t visible_panes = 0;
        for (uint32_t i = 0; i < node->child_count && visible_panes < 2; ++i)
            visible_panes += !node->children[i]->desc.hidden;
        sp->divider_hidden = visible_panes < 2;
        if (sp->divider_hidden) {
            sp->dragging = false;
            sp->bar_hovered = false;
        }
        float bar_size = sp->divider_hidden ? 0.0f : sp->bar_size;
        float pane_space = total - bar_size;
        if (pane_space < 0.0f) pane_space = 0.0f;
        float pane1 = sp->divider_hidden ? pane_space : pane_space * sp->ratio;
        if (!sp->divider_hidden && sp->fixed_pane != CA_SPLIT_FIXED_NONE && pane_space > 0.0f) {
            /* The fixed pane keeps its size; the other absorbs the change.
               Clamping to the ratio bounds leaves fixed_px intact, so the
               pane recovers its size when the container grows back. */
            if (sp->fixed_px <= 0.0f)
                sp->fixed_px = pane_space * (sp->fixed_pane == CA_SPLIT_FIXED_FIRST ? sp->ratio : 1.0f - sp->ratio);
            pane1 = sp->fixed_pane == CA_SPLIT_FIXED_FIRST ? sp->fixed_px : pane_space - sp->fixed_px;
            pane1 = ca_split_clamp_first_size(sp, pane_space, pane1);
            sp->ratio = pane1 / pane_space;
        }
        float pane2 = pane_space - pane1;
        sp->pane_px[0] = visible_panes ? pane1 : 0.0f;
        sp->pane_px[1] = pane2;

        /* Lay out visible children: first two non-hidden become pane1 and pane2 */
        uint32_t pane_idx = 0;
        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden) {
                layout_node(child, 0, 0, 0, 0);
                continue;
            }
            if (pane_idx == 0) {
                if (is_h)
                    layout_node(child, x, y, pane1, h);
                else
                    layout_node(child, x, y, w, pane1);
            } else if (pane_idx == 1) {
                if (is_h)
                    layout_node(child, x + pane1 + bar_size, y, pane2, h);
                else
                    layout_node(child, x, y + pane1 + bar_size, w, pane2);
            } else {
                /* Extra children beyond two: hide them */
                layout_node(child, 0, 0, 0, 0);
            }
            pane_idx++;
        }
        node->content_w = w;
        node->content_h = h;
        return;
    }

    /* Count visible children that participate in flex flow.
       Children with position: absolute/fixed are out of flow. */
    uint32_t visible_count = 0;
    for (uint32_t i = 0; i < node->child_count; ++i) {
        Ca_Node *c = node->children[i];
        if (!c->desc.hidden && c->desc.position == CA_POSITION_RELATIVE)
            visible_count++;
    }
    if (visible_count == 0) goto out_of_flow;

    /* Inner area after padding */
    float inner_x = x + node->desc.padding_left;
    float inner_y = y + node->desc.padding_top;
    float inner_w = ca_scrollbar_viewport_width(node)
        - node->desc.padding_left - node->desc.padding_right;
    float inner_h = ca_scrollbar_viewport_height(node)
        - node->desc.padding_top - node->desc.padding_bottom;
    if (inner_w < 0.0f) inner_w = 0.0f;
    if (inner_h < 0.0f) inner_h = 0.0f;

    /* Inline formatting context: children are packed word-by-word onto
       wrapped lines instead of flexbox — see inline_layout.c. Children
       consumed into the resolved run list are NOT recursed into via the
       normal layout_node() call below (their content is positioned and
       later painted as part of the parent's inline layout, not as
       independently laid-out boxes), so this branches straight to
       out-of-flow (absolute/fixed children, which are unaffected by
       inline_flow, still resolve normally there). */
    if (node->desc.inline_flow) {
        ca_inline_layout(node, inner_w);
        node->content_w = inner_w + node->desc.padding_left + node->desc.padding_right;
        node->content_h = (node->inline_layout ? node->inline_layout->content_h : 0.0f)
            + node->desc.padding_top + node->desc.padding_bottom;
        if (auto_h && node->desc.overflow_y == 0 && node->content_h > 0.0f)
            node->h = node->content_h;

        /* In-flow (relative-position) children were consumed into the
           inline run list above and are never independently positioned
           — but their dirty flags still need clearing and their geometry
           still needs a defined (zeroed) value, exactly like the hidden-
           node branch at the top of this function, otherwise they'd
           perpetually re-trigger layout/paint dirty scans and read back
           stale or garbage x/y/w/h to anything that queries them
           directly (hit-testing, scrollbar math). Absolute/fixed
           children are unaffected by inline_flow and still resolve
           normally via the out_of_flow block below. */
        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.position == CA_POSITION_RELATIVE) {
                child->x = child->y = 0; child->w = child->h = 0;
                child->dirty &= ~(CA_DIRTY_LAYOUT | CA_DIRTY_CHILDREN);
            }
        }
        goto out_of_flow;
    }

    bool  is_row      = (node->desc.direction == CA_DIR_ROW);
    bool  do_wrap     = (node->desc.flex_wrap == 1);
    /* Prefer row_gap/column_gap; fall back to uniform gap */
    float main_gap  = is_row
        ? (node->desc.column_gap > 0.0f ? node->desc.column_gap : node->desc.gap)
        : (node->desc.row_gap    > 0.0f ? node->desc.row_gap    : node->desc.gap);
    float cross_gap = is_row
        ? (node->desc.row_gap    > 0.0f ? node->desc.row_gap    : node->desc.gap)
        : (node->desc.column_gap > 0.0f ? node->desc.column_gap : node->desc.gap);
    float gap         = main_gap;
    float avail_main  = is_row ? inner_w : inner_h;
    float avail_cross = is_row ? inner_h : inner_w;

    /* Per-child flex scratch lives off the call stack; layout_node recurses and
       the node child cap is intentionally large enough to overflow small stacks. */
    LayoutScratch scratch;
    if (!layout_scratch_init(node->window, &scratch, node->child_count))
        goto out_of_flow;
    float *child_hypo_main = scratch.child_hypo_main;
    float *child_margin_before = scratch.child_margin_before;
    float *child_margin_after = scratch.child_margin_after;
    float *child_margin_cross0 = scratch.child_margin_cross0;
    float *child_margin_cross1 = scratch.child_margin_cross1;
    float *cm_arr = scratch.cm_arr;
    float *cc_arr = scratch.cc_arr;

    for (uint32_t i = 0; i < node->child_count; ++i) {
        Ca_Node *child = node->children[i];
        if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) {
            child_hypo_main[i] = 0;
            child_margin_before[i] = child_margin_after[i] = 0;
            child_margin_cross0[i] = child_margin_cross1[i] = 0;
            continue;
        }
        if (is_row) {
            child_margin_before[i] = child->desc.margin_left;
            child_margin_after[i]  = child->desc.margin_right;
            child_margin_cross0[i] = child->desc.margin_top;
            child_margin_cross1[i] = child->desc.margin_bottom;
        } else {
            child_margin_before[i] = child->desc.margin_top;
            child_margin_after[i]  = child->desc.margin_bottom;
            child_margin_cross0[i] = child->desc.margin_left;
            child_margin_cross1[i] = child->desc.margin_right;
        }
        /* flex-basis takes priority over width/height on the main axis */
        float basis = child->desc.flex_basis;
        float ms = (basis > 0.0f) ? basis
                 : (is_row ? child->desc.width : child->desc.height);
        /* Resolve percentage main-axis values against parent space */
        if (basis <= 0.0f) {
            if (is_row && child->desc.width_pct && child->desc.width > 0.0f)
                ms = avail_main * child->desc.width / 100.0f;
            else if (!is_row && child->desc.height_pct && child->desc.height > 0.0f)
                ms = avail_main * child->desc.height / 100.0f;
        }
        if (ms > 0.0f) {
            child_hypo_main[i] = ms;
        } else {
            float nat = content_size(child, !is_row, is_row ? 0.0f : hint_width(child, inner_w));
            child_hypo_main[i] = nat > 0.0f ? nat : 0.0f;
        }
        /* The hypothetical size is clamped by max-width/max-height, so
           grow and shrink distribute only space the child can use. */
        float max_main = is_row ? child->desc.max_w : child->desc.max_h;
        if (max_main > 0.0f && child_hypo_main[i] > max_main)
            child_hypo_main[i] = max_main;
        /* Include margins in the hypothetical space consumption */
        child_hypo_main[i] += child_margin_before[i] + child_margin_after[i];
    }

    /* Build flex lines */
    Ca_DynArray flex_line_storage = CA_DYN_ARRAY_INIT(FlexLine);
    size_t maximum_line_count = node->child_count > 0
        ? node->child_count : 1u;
    if (!ca_dyn_array_resize(&flex_line_storage, maximum_line_count)) {
        layout_scratch_destroy(node->window, &scratch);
        goto out_of_flow;
    }
    FlexLine *lines = flex_line_storage.data;
    uint32_t line_count = 0;

    if (!do_wrap) {
        /* Single line — all children */
        FlexLine *ln = &lines[0];
        ln->start = 0;
        ln->count = 0;
        ln->total_fixed = 0;
        ln->total_grow = 0;
        ln->total_shrink = 0;
        ln->cross_size = avail_cross;

        uint32_t vis = 0;
        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) continue;
            vis++;
            ln->total_fixed += child_hypo_main[i];
            if (child->desc.flex_grow > 0.0f)
                ln->total_grow += child->desc.flex_grow;
            if (child->desc.flex_shrink > 0.0f)
                ln->total_shrink += child->desc.flex_shrink * child_hypo_main[i];
        }
        ln->count = vis;
        ln->total_fixed += (vis > 1) ? gap * (float)(vis - 1) : 0;
        line_count = 1;
    } else {
        /* Wrap mode — break into lines when main-axis overflows */
        float line_used = 0;
        uint32_t line_vis = 0;
        FlexLine *ln = &lines[0];
        ln->start = 0; ln->count = 0;
        ln->total_fixed = 0; ln->total_grow = 0; ln->total_shrink = 0; ln->cross_size = 0;

        for (uint32_t i = 0; i < node->child_count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) continue;

            float ms = child_hypo_main[i];
            if (ms <= 0.0f) ms = 20.0f * node_ui_scale(child); /* minimum for wrapping purposes */

            float added = ms + (line_vis > 0 ? gap : 0);
            if (line_vis > 0 && line_used + added > avail_main) {
                /* Finish current line, start a new one */
                ln->count = line_vis;
                ln->total_fixed += (line_vis > 1) ? gap * (float)(line_vis - 1) : 0;
                line_count++;
                ln = &lines[line_count];
                ln->start = i; ln->count = 0;
                ln->total_fixed = 0; ln->total_grow = 0; ln->total_shrink = 0; ln->cross_size = 0;
                line_used = 0; line_vis = 0;
            }

            line_used += ms + (line_vis > 0 ? gap : 0);
            line_vis++;

            float cs_val = is_row ? child->desc.height : child->desc.width;
            if (cs_val <= 0) cs_val = content_size(child, is_row, is_row ? child_hypo_main[i] : 0.0f);
            if (cs_val <= 0) cs_val = 20.0f * node_ui_scale(child);
            if (cs_val > ln->cross_size) ln->cross_size = cs_val;

            float hmain = child_hypo_main[i];
            ln->total_fixed += hmain;
            if (child->desc.flex_grow > 0.0f)
                ln->total_grow += child->desc.flex_grow;
            if (child->desc.flex_shrink > 0.0f)
                ln->total_shrink += child->desc.flex_shrink * hmain;
        }
        /* Finish last line */
        if (line_vis > 0) {
            ln->count = line_vis;
            ln->total_fixed += (line_vis > 1) ? gap * (float)(line_vis - 1) : 0;
            line_count++;
        }
    }

    /* Apply scroll offset */
    float scroll_off_x = node->scroll_x;
    float scroll_off_y = node->scroll_y;

    /* Now lay out each line */
    float cross_cursor = 0;
    float max_main_extent = 0;
    float max_cross_extent = 0;
    uint32_t child_idx = 0;

    for (uint32_t li = 0; li < line_count; ++li) {
        FlexLine *ln = &lines[li];
        float line_avail_main = avail_main;
        float line_avail_cross = do_wrap ? ln->cross_size : avail_cross;
        float remaining = line_avail_main - ln->total_fixed;
        float overflow  = (remaining < 0.0f) ? -remaining : 0.0f;
        if (remaining < 0.0f) remaining = 0.0f;

        /* Compute child main/cross sizes for this line */
        float total_main_used = 0;
        uint32_t vis_in_line = 0;
        uint32_t line_child_start = child_idx;

        for (uint32_t i = child_idx; i < node->child_count && vis_in_line < ln->count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) { cm_arr[i] = 0; cc_arr[i] = 0; continue; }

            float cm = child_hypo_main[i];
            float cc = is_row ? child->desc.height : child->desc.width;
            /* Resolve percentage cross-axis values */
            if (is_row && child->desc.height_pct && child->desc.height > 0.0f)
                cc = avail_cross * child->desc.height / 100.0f;
            else if (!is_row && child->desc.width_pct && child->desc.width > 0.0f)
                cc = avail_cross * child->desc.width / 100.0f;

            float grow = child->desc.flex_grow;
            if (grow > 0.0f && ln->total_grow > 0.0f && remaining > 0.0f)
                cm += remaining * grow / ln->total_grow;

            /* flex-shrink: when total_fixed > available, shrink proportionally.
               Each item's share = overflow * (flex_shrink * hypo) / total_shrink.
               Items with flex_shrink=0 (e.g. fixed headers) are never shrunk. */
            if (overflow > 0.0f && ln->total_shrink > 0.0f) {
                float shrink = child->desc.flex_shrink;
                if (shrink > 0.0f) {
                    float reduction = overflow * (shrink * child_hypo_main[i]) / ln->total_shrink;
                    cm -= reduction;
                    if (cm < 0.0f) cm = 0.0f;
                    /* Respect min-height / min-width lower bound */
                    float min_ms = is_row ? child->desc.min_w : child->desc.min_h;
                    if (min_ms > 0.0f && cm < min_ms) cm = min_ms;
                }
            }

            if (cc <= 0.0f) {
                /* CSS default cross-axis sizing depends on align-items:
                   "stretch" (the flex default) fills the line; any other
                   alignment (start/center/end) implies shrink-to-fit, so
                   the child's own natural size is used instead — matching
                   real browsers, where align-items:center on a column only
                   visibly centers content narrower than the container.
                   Without this, a centered child that has no explicit
                   width silently fills 100% of the cross axis and
                   "center" has no visible effect (there is no free space
                   left to center within). */
                Ca_Align align = (child->desc.align_self != 0)
                    ? child->desc.align_self
                    : node->desc.align_items;
                if (align == CA_ALIGN_CENTER || align == CA_ALIGN_END) {
                    float nat_cross = content_size(child, is_row, is_row ? child->w : 0.0f);
                    cc = nat_cross > 0.0f ? nat_cross : line_avail_cross;
                } else {
                    cc = line_avail_cross;
                }
            }

            /* Clamp the cross size by max-width/max-height before alignment,
               so a capped child is centered or end-aligned by its real size. */
            float max_cross = is_row ? child->desc.max_h : child->desc.max_w;
            if (max_cross > 0.0f && cc > max_cross) cc = max_cross;

            cm_arr[i] = cm;
            cc_arr[i] = cc;
            total_main_used += cm;
            vis_in_line++;
            child_idx = i + 1;
        }

        /* justify-content for this line */
        float jc_offset = 0;
        float jc_spacing = gap;
        float total_gaps = (vis_in_line > 1) ? gap * (float)(vis_in_line - 1) : 0;
        float total_children_main = total_main_used + total_gaps;
        float free_space = line_avail_main - total_children_main;
        if (free_space < 0) free_space = 0;

        Ca_Align jc = node->desc.justify_content;
        if (jc == CA_ALIGN_CENTER) {
            jc_offset = free_space * 0.5f;
        } else if (jc == CA_ALIGN_END) {
            jc_offset = free_space;
        } else if ((int)jc == CA_CSS_ALIGN_SPACE_BETWEEN && vis_in_line > 1) {
            jc_spacing = gap + free_space / (float)(vis_in_line - 1);
        } else if ((int)jc == CA_CSS_ALIGN_SPACE_AROUND && vis_in_line > 0) {
            float s = free_space / (float)(vis_in_line);
            jc_offset = s * 0.5f;
            jc_spacing = gap + s;
        } else if ((int)jc == CA_CSS_ALIGN_SPACE_EVENLY && vis_in_line > 0) {
            float s = free_space / (float)(vis_in_line + 1);
            jc_offset = s;
            jc_spacing = gap + s;
        }

        /* Position children in this line */
        float main_cursor = jc_offset;
        float line_used_cross = line_avail_cross;

        vis_in_line = 0;
        for (uint32_t i = line_child_start; i < node->child_count && vis_in_line < ln->count; ++i) {
            Ca_Node *child = node->children[i];
            if (child->desc.hidden || child->desc.position != CA_POSITION_RELATIVE) {
                if (child->desc.hidden) layout_node(child, 0, 0, 0, 0);
                continue;
            }

            float cm = cm_arr[i];
            float cc = cc_arr[i];

            /* Subtract margins from available child content size */
            float mb = child_margin_before[i];
            float ma = child_margin_after[i];
            float mc0 = child_margin_cross0[i];
            float mc1 = child_margin_cross1[i];
            float cm_content = cm - mb - ma;
            float cc_content = cc - mc0 - mc1;
            if (cm_content < 0) cm_content = 0;
            if (cc_content < 0) cc_content = 0;

            /* Align: per-child align_self overrides parent align_items */
            float cross_offset = mc0;
            Ca_Align align = (child->desc.align_self != 0)
                ? child->desc.align_self
                : node->desc.align_items;
            if (align == CA_ALIGN_CENTER)
                cross_offset = (line_avail_cross - cc_content - mc0 - mc1) * 0.5f + mc0;
            else if (align == CA_ALIGN_END)
                cross_offset = line_avail_cross - cc_content - mc1;

            float cx, cy, cw, ch;
            if (is_row) {
                cx = inner_x + main_cursor + mb - scroll_off_x;
                cy = inner_y + cross_cursor + cross_offset - scroll_off_y;
                cw = cm_content;  ch = cc_content;
            } else {
                cx = inner_x + cross_cursor + cross_offset - scroll_off_x;
                cy = inner_y + main_cursor + mb - scroll_off_y;
                cw = cc_content;  ch = cm_content;
            }

            /* cw/ch are already the child's resolved box (percentages were
               resolved against this container above); present them to
               layout_node as definite sizes so it does not resolve the
               percentage a second time against its own box. */
            const float authored_w = child->desc.width;
            const float authored_h = child->desc.height;
            const bool  authored_w_pct = child->desc.width_pct;
            const bool  authored_h_pct = child->desc.height_pct;
            /* A main size changed by flex-grow/shrink is authoritative even
               when the child authored an explicit size. */
            const bool flexed = cm != child_hypo_main[i];
            if (authored_w_pct || (is_row && flexed))  { child->desc.width  = cw; child->desc.width_pct  = false; }
            if (authored_h_pct || (!is_row && flexed)) { child->desc.height = ch; child->desc.height_pct = false; }
            layout_node(child, cx, cy, cw, ch);
            child->desc.width      = authored_w;
            child->desc.height     = authored_h;
            child->desc.width_pct  = authored_w_pct;
            child->desc.height_pct = authored_h_pct;

            /* Use the child's actual laid-out main-axis size for positioning.
               This is critical: if the child grew (e.g. flex-wrap creating
               multiple lines), we must respect its real size, not the
               hypothetical pre-computed size. */
            float child_cross = cross_offset + (is_row ? child->h : child->w) + mc1;
            if (child_cross > line_used_cross) line_used_cross = child_cross;
            float actual_cross = cross_cursor + child_cross;
            if (actual_cross > max_cross_extent) max_cross_extent = actual_cross;
            float actual_main = is_row ? child->w : child->h;
            float end = main_cursor + mb + actual_main + ma;
            if (end > max_main_extent) max_main_extent = end;
            main_cursor += mb + actual_main + ma + jc_spacing;
            vis_in_line++;
        }

        /* A wrapped line grows to its tallest child, e.g. a label that
           wrapped once its final width was known, so lines never overlap. */
        cross_cursor += (do_wrap ? line_used_cross : line_avail_cross) + cross_gap;
        float cross_end = cross_cursor - cross_gap;
        if (cross_end > max_cross_extent) max_cross_extent = cross_end;
    }

    /* Handle hidden children that were skipped entirely */
    for (uint32_t i = child_idx; i < node->child_count; ++i) {
        if (node->children[i]->desc.hidden)
            layout_node(node->children[i], 0, 0, 0, 0);
    }

    /* Store content size for scroll range computation.
       Include padding so content_h is comparable to node->h (which also includes padding). */
    float pad_main  = is_row ? (node->desc.padding_left + node->desc.padding_right)
                             : (node->desc.padding_top  + node->desc.padding_bottom);
    float pad_cross = is_row ? (node->desc.padding_top  + node->desc.padding_bottom)
                             : (node->desc.padding_left + node->desc.padding_right);
    if (is_row) {
        node->content_w = max_main_extent + pad_main;
        node->content_h = max_cross_extent + pad_cross;
    } else {
        node->content_w = max_cross_extent + pad_cross;
        node->content_h = max_main_extent + pad_main;
    }

    /* Auto-clamp scroll offsets: if content shrank (e.g. children hidden)
       the old scroll_y may now exceed the scrollable range, leaving
       content positioned above the visible clip area. Must mirror into
       scroll_y_signal on the y clamp — a ca_div_set_builder subscribed
       via ca_get_scroll_y_signal (e.g. root-row virtualization) otherwise
       keeps computing its visible slice from the stale pre-clamp value
       until the user happens to scroll again. */
    if (node->desc.overflow_y >= 1) {
        float max_sy = ca_scrollbar_max_y(node);
        if (node->scroll_y > max_sy) {
            node->scroll_y = max_sy;
            ca_node_sync_scroll_y_signal(node);
        }
    }
    if (node->desc.overflow_x >= 1) {
        float max_sx = ca_scrollbar_max_x(node);
        if (node->scroll_x > max_sx) {
            node->scroll_x = max_sx;
            ca_node_sync_scroll_x_signal(node);
        }
    }

    /* Post-layout auto-sizing: shrink the node to fit its actual content
       when no explicit size was set.  Scroll containers keep their size
       so overflow can scroll.  This is the key to making flex-wrap and
       other content-driven containers report correct sizes to their parent. */
    if (auto_h && node->child_count > 0 && node->desc.overflow_y == 0) {
        if (node->content_h > 0.0f)
            node->h = node->content_h;
    }
    if (auto_w && node->child_count > 0 && node->desc.overflow_x == 0) {
        if (node->content_w > 0.0f)
            node->w = node->content_w;
    }

    layout_scratch_destroy(node->window, &scratch);
    ca_dyn_array_destroy(&flex_line_storage);

out_of_flow:
    /* Position absolute/fixed children (they are out of the flex flow) */
    for (uint32_t i = 0; i < node->child_count; ++i) {
        Ca_Node *child = node->children[i];
        if (child->desc.hidden || child->desc.position == CA_POSITION_RELATIVE)
            continue;
        /* Available space for the absolute child = parent's content box.
           layout_node() itself will resolve width/height (including
           percentages) against this. Passing the literal width here
           would mis-resolve "width: 100%" as "100 pixels". */
        float avail_cw = ca_scrollbar_viewport_width(node)
            - node->desc.padding_left - node->desc.padding_right;
        float avail_ch = ca_scrollbar_viewport_height(node)
            - node->desc.padding_top  - node->desc.padding_bottom;
        if (avail_cw < 0.0f) avail_cw = 0.0f;
        if (avail_ch < 0.0f) avail_ch = 0.0f;
        float left = child->desc.pos_x;
        float right = child->desc.pos_right;
        float top = child->desc.pos_y;
        float bottom = child->desc.pos_bottom;
        if (child->desc.position_percent & 1u) left = avail_cw * left * 0.01f;
        if (child->desc.position_percent & 2u) right = avail_cw * right * 0.01f;
        if (child->desc.position_percent & 4u) top = avail_ch * top * 0.01f;
        if (child->desc.position_percent & 8u) bottom = avail_ch * bottom * 0.01f;
        float cx, cy;
        if (child->desc.position == CA_POSITION_ABSOLUTE) {
            /* Relative to parent's content box */
            cx = node->x + node->desc.padding_left + left;
            cy = node->y + node->desc.padding_top + top;
        } else { /* CA_POSITION_FIXED — relative to window origin */
            cx = left;
            cy = top;
        }
        float authored_width = child->desc.width;
        float authored_height = child->desc.height;
        bool authored_width_pct = child->desc.width_pct;
        bool authored_height_pct = child->desc.height_pct;
        if ((child->desc.position_offsets & 3u) == 3u && authored_width <= 0.0f)
            child->desc.width = fmaxf(0.0f, avail_cw - left - right);
        if ((child->desc.position_offsets & 12u) == 12u && authored_height <= 0.0f)
            child->desc.height = fmaxf(0.0f, avail_ch - top - bottom);
        layout_node(child, cx, cy, avail_cw, avail_ch);
        child->desc.width = authored_width;
        child->desc.height = authored_height;
        child->desc.width_pct = authored_width_pct;
        child->desc.height_pct = authored_height_pct;
        float laid_out_x = child->x;
        float laid_out_y = child->y;
        if (!(child->desc.position_offsets & 1u) &&
            (child->desc.position_offsets & 2u))
            child->x = (child->desc.position == CA_POSITION_FIXED
                ? avail_cw : node->x + node->desc.padding_left + avail_cw) -
                right - child->w;
        if (!(child->desc.position_offsets & 4u) &&
            (child->desc.position_offsets & 8u))
            child->y = (child->desc.position == CA_POSITION_FIXED
                ? avail_ch : node->y + node->desc.padding_top + avail_ch) -
                bottom - child->h;
        translate_positioned_descendants(
            child, child->x - laid_out_x, child->y - laid_out_y);
    }
}

void ca_layout_pass(Ca_Window *win)
{
    if (!win->root) return;
    size_t node_slots = ca_pool_slot_count(&win->node_pool);
    if (node_slots > UINT32_MAX || node_slots > SIZE_MAX / 7u ||
        !ca_dyn_array_reserve(&win->layout_scratch_storage,
                              node_slots * 7u))
        return;
    win->layout_scratch = win->layout_scratch_storage.data;
    win->layout_scratch_capacity = (uint32_t)node_slots;
    win->layout_scratch_used = 0;

    /* Use logical (window) size so widget coordinates stay in the same
       pixel space as user-specified sizes (padding, width, height).
       Drawable pixels can be denser than logical window coordinates. */
    int lw, lh;
    ca_platform_window_size(win, &lw, &lh);
    for (int pass = 0; pass < 3; ++pass) {
        layout_node(win->root, 0.0f, 0.0f, (float)lw, (float)lh);

        bool visibility_changed = false;
        for (uint32_t i = 0; i < ca_pool_slot_count(&win->node_pool); ++i) {
            Ca_Node *node = CA_POOL_AT(win->node_pool, Ca_Node, i);
            if (!node->in_use) continue;

            bool show_x = false;
            bool show_y = false;
            for (int resolve = 0; resolve < 2; ++resolve) {
                float viewport_w = node->w - (show_y
                    ? ca_scrollbar_vertical_width(node) : 0.0f);
                float viewport_h = node->h - (show_x
                    ? ca_scrollbar_horizontal_height(node) : 0.0f);
                if (viewport_w < 0.0f) viewport_w = 0.0f;
                if (viewport_h < 0.0f) viewport_h = 0.0f;
                show_x = ca_scrollbar_axis_enabled(node, false) &&
                         node->content_w > viewport_w;
                show_y = ca_scrollbar_axis_enabled(node, true) &&
                         node->content_h > viewport_h;
            }

            if (node->scrollbar_x_visible != show_x ||
                node->scrollbar_y_visible != show_y) {
                node->scrollbar_x_visible = show_x;
                node->scrollbar_y_visible = show_y;
                visibility_changed = true;
            }
        }
        if (!visibility_changed) break;
    }
    ca_title_bar_position_title(win);
}

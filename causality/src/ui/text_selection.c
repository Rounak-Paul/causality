// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* text_selection.c — pointer selection and copying of label text.

   A selection lives in one root: the outermost container styled `user-select: text` around the
   press. Its two ends are byte offsets into labels, ordered by the tree, so it survives layout,
   scrolling and reconciled rebuilds. Each label carries the range it has to highlight. */
#include "text_selection.h"
#include "inline_layout.h"
#include "scrollbar.h"
#include "text_input.h"
#include "widget.h"
#include "css.h"
#include "font.h"
#include "../platform/platform.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#define SELECTION_TO_END       UINT32_MAX
#define AUTOSCROLL_RATE        10.0f    /* pixels per second for each pixel past the edge */
#define AUTOSCROLL_SPEED_LIMIT 2400.0f
#define AUTOSCROLL_STEP_LIMIT  0.05     /* longest frame, in seconds, scrolled in one step */
#define AUTOSCROLL_INTERVAL    0.01

/* A run of one label's text on one visual line, trailing spaces included. */
typedef struct {
    Ca_Node *label;
    uint32_t begin, end;
    float x, y, w, h;
    float letter_spacing;
} Fragment;

typedef void (*FragmentFn)(const Fragment *fragment, void *context);

/* Visits a label; returning false ends the walk. */
typedef bool (*LabelFn)(Ca_Node *label, void *context);

/* Resolved font of one label. */
typedef struct {
    Ca_FontTier *tier;
    float content_scale, size, line_height;
} TextFont;

/* ---- Labels and tree order ---- */

/* Returns a label node's text, or NULL for any other node. */
static const char *label_text(const Ca_Node *node)
{
    if (node->widget_type != CA_WIDGET_LABEL || !node->widget) return NULL;
    const Ca_Label *label = node->widget;
    return label->in_use ? ca_label_get_text(label) : NULL;
}

/* Reports whether text holds anything besides spaces and private-use icon glyphs. */
static bool has_words(const char *text)
{
    while (*text) {
        uint32_t c = ca_utf8_decode(&text);
        bool icon = (c >= 0xE000 && c <= 0xF8FF) || c >= 0xF0000;
        if (!icon && c != ' ' && c != '\n' && c != '\t') return true;
    }
    return false;
}

/* Reports whether a node reacts to presses itself, which makes its text unselectable by default. */
static bool interactive(const Ca_Node *node)
{
    return node->widget_type != CA_WIDGET_NONE && node->widget_type != CA_WIDGET_LABEL &&
           node->widget_type != CA_WIDGET_SPLITTER;
}

/* Resolves `user-select` for a node given what its ancestors resolved to. */
static bool resolve_selectable(const Ca_Node *node, bool inherited)
{
    switch (node->desc.user_select) {
    case CA_CSS_USER_SELECT_NONE: return false;
    case CA_CSS_USER_SELECT_TEXT:
    case CA_CSS_USER_SELECT_ALL:  return true;
    default:                      return inherited && !interactive(node);
    }
}

/* Reports whether a node's inherited `user-select` lets its text be selected. */
static bool selectable(const Ca_Node *node)
{
    for (; node; node = node->parent) {
        if (resolve_selectable(node, false)) return true;
        if (!resolve_selectable(node, true)) return false;
    }
    return false;
}

/* Finds the container a press on target selects in, or NULL when it selects nothing. unit
   receives the innermost `user-select: all` node around the press, or NULL. */
static Ca_Node *selection_root(Ca_Node *target, Ca_Node **unit)
{
    Ca_Node *root = NULL;
    if (unit) *unit = NULL;
    for (Ca_Node *node = target; node; node = node->parent) {
        uint8_t mode = node->desc.user_select;
        if (mode == CA_CSS_USER_SELECT_NONE) break;
        if (!root && interactive(node)) return NULL;
        if (mode == CA_CSS_USER_SELECT_ALL && unit && !*unit) *unit = node;
        if (mode == CA_CSS_USER_SELECT_TEXT || mode == CA_CSS_USER_SELECT_ALL) root = node;
    }
    return root;
}

/* Visits every visible, selectable label under node in document order. */
static bool walk_labels(Ca_Node *node, bool inherited, LabelFn visit, void *context)
{
    if (!node || !node->in_use || node->desc.hidden) return true;
    bool allowed = resolve_selectable(node, inherited);
    const char *text = allowed ? label_text(node) : NULL;
    if (text && has_words(text) && !visit(node, context)) return false;
    for (uint32_t i = 0; i < node->child_count; ++i)
        if (!walk_labels(node->children[i], allowed, visit, context)) return false;
    return true;
}

/* Returns the node whose box and paint cache hold a label's text. */
static Ca_Node *text_block(Ca_Node *label)
{
    return label->parent && label->parent->desc.inline_flow &&
           label->desc.position == CA_POSITION_RELATIVE ? label->parent : label;
}

/* Returns the container that lays a label out among its siblings, looking through links. */
static Ca_Node *text_flow(Ca_Node *label)
{
    Ca_Node *parent = label->parent;
    return parent && parent->widget_type == CA_WIDGET_BUTTON && parent->parent
        ? parent->parent : parent;
}

/* Clamps an offset to a character boundary within text. */
static uint32_t clamp_offset(const char *text, uint32_t offset)
{
    size_t length = strlen(text);
    if (offset >= length) return (uint32_t)length;
    while (offset && ((unsigned char)text[offset] & 0xC0) == 0x80) --offset;
    return offset;
}

/* ---- Geometry ---- */

/* Resolves a label's font the way painting does. */
static bool resolve_font(const Ca_Node *label, TextFont *out)
{
    const Ca_Window *window = label->window;
    Ca_Font *font = window && window->instance ? window->instance->font : NULL;
    if (!font) return false;
    float scale = window->ui_scale > 0.0f ? window->ui_scale : 1.0f;
    out->content_scale = font->content_scale / scale;
    out->size = label->desc.font_size > 0.0f ? label->desc.font_size : font->default_size;
    out->tier = ca_font_select_tier_for_size(font, out->size * scale, label->desc.font_bold);
    if (!out->tier) return false;
    float metric = out->size / out->tier->logical_px * scale;
    out->line_height = (out->tier->ascent - out->tier->descent + out->tier->line_gap) * metric;
    if (out->line_height < 1.0f) out->line_height = out->size * scale * 1.3f;
    return true;
}

/* Returns one character's advance. */
static float advance(const TextFont *font, uint32_t codepoint)
{
    Ca_FontTier *tier = font->tier;
    Ca_Glyph *glyph = ca_font_glyph_from_tier(font->tier, codepoint, &tier);
    return glyph ? glyph->xadvance /
                   ca_font_glyph_cs_eff(tier, font->size, font->content_scale) : 0.0f;
}

/* Returns the width of [begin, end). */
static float span_width(const TextFont *font, const char *begin, const char *end, float spacing)
{
    float width = 0.0f;
    while (begin < end) width += advance(font, ca_utf8_decode(&begin)) + spacing;
    return width;
}

/* Reports a single-line label, positioned as paint_text() does. */
static void line_fragment(Ca_Node *label, const char *text, const TextFont *font,
                          FragmentFn report, void *context)
{
    const Ca_NodeDesc *desc = &label->desc;
    size_t length = strlen(text);
    float width = span_width(font, text, text + length, desc->letter_spacing);
    float left = label->x + desc->padding_left;
    float room = label->w - desc->padding_left - desc->padding_right;
    if (width <= label->w) {
        if (desc->text_align == 1) left += (room - width) * 0.5f;
        else if (desc->text_align == 2) left += room - width;
    }
    float center = label->y + (label->h + desc->padding_top - desc->padding_bottom) * 0.5f;
    report(&(Fragment){.label = label, .end = (uint32_t)length, .x = left,
        .y = center - font->line_height * 0.5f, .w = width, .h = font->line_height,
        .letter_spacing = desc->letter_spacing}, context);
}

/* Reports a wrapped label word by word, breaking lines as paint_text_wrapped() does. */
static void wrapped_fragments(Ca_Node *label, const char *text, const TextFont *font,
                              FragmentFn report, void *context)
{
    const Ca_NodeDesc *desc = &label->desc;
    float left = label->x + desc->padding_left;
    float room = label->w - desc->padding_left - desc->padding_right;
    if (room < 1.0f) return;
    float height = desc->line_height > 0.0f ? desc->line_height : font->line_height;
    float space = advance(font, ' ');
    float used = 0.0f;
    Fragment word = {.label = label, .x = left, .y = label->y + desc->padding_top, .h = height};
    float x = left;
    bool line_start = true;
    const char *p = text;
    while (*p) {
        const char *begin = p;
        if (line_start) used = ca_text_indent(&p, space);
        bool joined = !line_start && used > 0.0f;
        float available = line_start ? room - used : room;
        const char *end = p;
        float width = 0.0f;
        while (*end && *end != ' ' && *end != '\n') width += advance(font, ca_utf8_decode(&end));
        bool split = width > available;
        if (joined && (split || used + space + width > room)) {
            word.y += height;
            x = left;
            used = 0.0f;
        } else if (joined) {
            x += space;
            used += space;
        }
        word.begin = (uint32_t)(begin - text);
        word.x = x;
        if (line_start) x += used;
        while (p < end) {
            const char *next = p;
            float glyph = advance(font, ca_utf8_decode(&next));
            if (split && used > 0.0f && used + glyph > room) {
                word.end = (uint32_t)(p - text);
                word.w = x - word.x;
                report(&word, context);
                word.begin = word.end;
                word.y += height;
                word.x = x = left;
                used = 0.0f;
            }
            x += glyph;
            used += glyph;
            p = next;
        }
        const char *after = end;
        while (*after == ' ') ++after;
        word.end = (uint32_t)(after - text);
        word.w = fminf(x - word.x + space * (float)(after - end), left + room - word.x);
        if ((uint32_t)(end - text) > word.begin) report(&word, context);
        line_start = *p == '\n';
        if (line_start) {
            word.y += height;
            x = left;
        }
        if (*p) ++p;
    }
}

/* Reports the selectable words of an inline_flow container from its resolved layout. */
static void inline_fragments(Ca_Node *node, FragmentFn report, void *context)
{
    if (!node->inline_layout) return;
    float left = node->x + node->desc.padding_left - node->scroll_x;
    float top = node->y + node->desc.padding_top - node->scroll_y;
    float room = node->w - node->desc.padding_left - node->desc.padding_right;
    Ca_Node *label = NULL;
    const char *text = NULL;
    TextFont font;
    float space = 0.0f;
    for (uint32_t i = 0; i < node->inline_layout->run_count; ++i) {
        const Ca_InlineRun *run = &node->inline_layout->runs[i];
        if (!run->text_start) continue;
        if (run->child != label) {
            label = run->child;
            text = label_text(label);
            if (text && (!selectable(label) || !has_words(text) || !resolve_font(label, &font)))
                text = NULL;
            space = text ? advance(&font, ' ') : 0.0f;
        }
        if (!text) continue;
        const char *after = run->text_start + run->text_len;
        float width = run->w;
        if (*after == ' ') width += space;
        while (*after == ' ') ++after;
        report(&(Fragment){.label = label, .begin = (uint32_t)(run->text_start - text),
            .end = (uint32_t)(after - text), .x = left + run->x, .y = top + run->y,
            .w = fminf(width, fmaxf(run->w, room - run->x)), .h = run->h}, context);
    }
}

/* Reports the fragments of a text block in reading order. */
static void block_fragments(Ca_Node *block, FragmentFn report, void *context)
{
    if (block->desc.inline_flow) {
        inline_fragments(block, report, context);
        return;
    }
    TextFont font;
    const char *text = label_text(block);
    if (!text || !resolve_font(block, &font)) return;
    if (block->desc.text_wrap) wrapped_fragments(block, text, &font, report, context);
    else line_fragment(block, text, &font, report, context);
}

/* Returns the window x of an offset within a fragment. */
static float fragment_x(const Fragment *fragment, uint32_t offset)
{
    TextFont font;
    if (offset <= fragment->begin || !resolve_font(fragment->label, &font)) return fragment->x;
    if (offset >= fragment->end) return fragment->x + fragment->w;
    const char *text = label_text(fragment->label);
    return fragment->x + fminf(fragment->w, span_width(&font, text + fragment->begin,
                                                       text + offset, fragment->letter_spacing));
}

/* ---- Hit testing ---- */

/* The nearest text to a point, preferring the same line over the same column. */
typedef struct {
    float x, y;
    float distance_x, distance_y;
    Ca_Node *block;
    Fragment fragment;
    bool found;
} Nearest;

/* Returns how far a coordinate lies outside [start, start + size]. */
static float outside(float value, float start, float size)
{
    return fmaxf(0.0f, fmaxf(start - value, value - start - size));
}

/* Records a box when it lies nearer to the point than the best one so far. */
static bool nearer(Nearest *nearest, float x, float y, float w, float h)
{
    float dx = outside(nearest->x, x, w), dy = outside(nearest->y, y, h);
    if (nearest->found && (dy > nearest->distance_y ||
                           (dy == nearest->distance_y && dx >= nearest->distance_x)))
        return false;
    nearest->distance_x = dx;
    nearest->distance_y = dy;
    nearest->found = true;
    return true;
}

/* Considers a label's block while looking for the one under the point. */
static bool consider_label(Ca_Node *label, void *context)
{
    Nearest *nearest = context;
    Ca_Node *block = text_block(label);
    if (block != nearest->block && nearer(nearest, block->x, block->y, block->w, block->h))
        nearest->block = block;
    return true;
}

/* Considers one fragment of the chosen block. */
static void consider_fragment(const Fragment *fragment, void *context)
{
    Nearest *nearest = context;
    if (nearer(nearest, fragment->x, fragment->y, fragment->w, fragment->h))
        nearest->fragment = *fragment;
}

/**
 * Finds the text position nearest to a point inside root.
 * on_character Take the character under the point rather than the nearest gap between two.
 * Returns false when root shows no selectable text.
 */
static bool hit_test(Ca_Node *root, float x, float y, bool on_character,
                     Ca_Node **label, uint32_t *offset)
{
    Nearest nearest = {.x = x, .y = y};
    walk_labels(root, true, consider_label, &nearest);
    if (!nearest.block) return false;
    Nearest line = {.x = x, .y = y};
    block_fragments(nearest.block, consider_fragment, &line);
    TextFont font;
    if (!line.found || !resolve_font(line.fragment.label, &font)) return false;

    const char *text = label_text(line.fragment.label);
    const char *p = text + line.fragment.begin, *end = text + line.fragment.end;
    float position = line.fragment.x;
    while (p < end) {
        const char *next = p;
        float width = advance(&font, ca_utf8_decode(&next)) + line.fragment.letter_spacing;
        if (x < position + (on_character ? width : width * 0.5f)) break;
        position += width;
        p = next;
    }
    *label = line.fragment.label;
    *offset = (uint32_t)(p - text);
    return true;
}

/* ---- Selecting ---- */

/* The first and last labels of a subtree. */
typedef struct { Ca_Node *first, *last; } LabelSpan;

/* Extends a span with the next label in document order. */
static bool extend_span(Ca_Node *label, void *context)
{
    LabelSpan *span = context;
    if (!span->first) span->first = label;
    span->last = label;
    return true;
}

/* Selects all text under node, which lies in the selection's root. */
static void select_subtree(Ca_TextSelection *selection, Ca_Node *node)
{
    LabelSpan span = {0};
    walk_labels(node, selectable(node), extend_span, &span);
    if (!span.first) return;
    selection->anchor = span.first;
    selection->anchor_offset = 0;
    selection->focus = span.last;
    selection->focus_offset = SELECTION_TO_END;
}

/* Selects the word, space run or punctuation run around an offset. */
static void select_word(Ca_TextSelection *selection, Ca_Node *label, uint32_t offset)
{
    int begin, end;
    ca_text_word_range(label_text(label), (int)offset, &begin, &end);
    selection->anchor = selection->focus = label;
    selection->anchor_offset = (uint32_t)begin;
    selection->focus_offset = (uint32_t)end;
}

/* Selects the paragraph around an offset: a whole text flow, or one line of a plain label. */
static void select_paragraph(Ca_TextSelection *selection, Ca_Node *label, uint32_t offset)
{
    Ca_Node *flow = text_flow(label);
    if (flow && (flow->desc.inline_flow || flow->desc.flex_wrap)) {
        select_subtree(selection, flow);
        return;
    }
    const char *text = label_text(label);
    uint32_t begin = offset, end = offset;
    while (begin && text[begin - 1] != '\n') --begin;
    while (text[end] && text[end] != '\n') ++end;
    selection->anchor = selection->focus = label;
    selection->anchor_offset = begin;
    selection->focus_offset = end;
}

void ca_text_selection_press(Ca_Window *window, Ca_Node *target, float x, float y)
{
    Ca_TextSelection *selection = &window->selection;
    Ca_Node *unit, *root = selection_root(target, &unit);
    bool extend = root && root == selection->root && selection->anchor &&
                  (window->mouse_mods & CA_MOD_SHIFT);
    int clicks = root ? ca_pointer_click_count(window, x, y, root == selection->root) : 1;

    if (!extend) selection->anchor = selection->focus = NULL;
    selection->root = root;
    selection->dragging = false;
    if (!root) return;

    Ca_Node *label;
    uint32_t offset;
    if (!hit_test(root, x, y, clicks > 1, &label, &offset)) return;
    if (unit) {
        select_subtree(selection, unit);
    } else if (extend || clicks == 1) {
        selection->focus = label;
        selection->focus_offset = offset;
        if (!extend) {
            selection->anchor = label;
            selection->anchor_offset = offset;
        }
        selection->dragging = true;
        selection->drag_time = ca_platform_time();
    } else if (clicks == 2) {
        select_word(selection, label, offset);
    } else {
        select_paragraph(selection, label, offset);
    }
}

/* Returns the nearest ancestor that scrolls vertically, or NULL. */
static Ca_Node *scroll_ancestor(Ca_Node *node)
{
    while (node && (node->desc.overflow_y < 2 || ca_scrollbar_max_y(node) <= 0.0f))
        node = node->parent;
    return node;
}

/* Scrolls toward a pointer held past the viewport's edge. Returns y clamped into view. */
static float scroll_toward(Ca_Window *window, Ca_Node *scroller, float y)
{
    float top = scroller->y, bottom = top + ca_scrollbar_viewport_height(scroller);
    float beyond = y < top ? y - top : y > bottom ? y - bottom : 0.0f;
    double now = ca_platform_time();
    double elapsed = fmin(now - window->selection.drag_time, AUTOSCROLL_STEP_LIMIT);
    window->selection.drag_time = now;
    if (beyond == 0.0f) return y;

    float speed = fmaxf(-AUTOSCROLL_SPEED_LIMIT,
                        fminf(AUTOSCROLL_SPEED_LIMIT, beyond * AUTOSCROLL_RATE));
    float target = fmaxf(0.0f, fminf(ca_scrollbar_max_y(scroller),
                                     scroller->scroll_y + speed * (float)elapsed));
    if (target != scroller->scroll_y) {
        scroller->scroll_y = target;
        scroller->dirty |= CA_DIRTY_LAYOUT | CA_DIRTY_CONTENT;
        ca_node_sync_scroll_y_signal(scroller);
    }
    ca_instance_request_frame_after(window->instance, AUTOSCROLL_INTERVAL);
    return beyond < 0.0f ? top + 1.0f : bottom - 1.0f;
}

void ca_text_selection_drag(Ca_Window *window, float x, float y, bool held)
{
    Ca_TextSelection *selection = &window->selection;
    if (!selection->dragging) return;
    if (!held) {
        selection->dragging = false;
        return;
    }
    if (x < 0.0f && y < 0.0f) {
        int window_x, window_y;
        if (!ca_window_cursor_screen_position(window, &x, &y)) return;
        ca_window_get_rect(window, &window_x, &window_y, NULL, NULL);
        x -= (float)window_x;
        y -= (float)window_y;
    }
    Ca_Node *scroller = scroll_ancestor(selection->focus);
    if (scroller) y = scroll_toward(window, scroller, y);
    Ca_Node *label;
    uint32_t offset;
    if (!hit_test(selection->root, x, y, false, &label, &offset)) return;
    selection->focus = label;
    selection->focus_offset = offset;
}

void ca_text_selection_keys(Ca_Window *window, const Ca_TextInput *input)
{
    if (!window->selection.root) return;
    for (uint32_t i = 0; i < window->key_count; ++i) {
        int mods = window->key_mods_buf[i];
        if (!(mods & (CA_MOD_CONTROL | CA_MOD_SUPER)) || (mods & (CA_MOD_ALT | CA_MOD_SHIFT)))
            continue;
        int key = window->key_buf[i];
        if (key == CA_KEY_C) {
            if (input && ca_input_selection(input, NULL, NULL)) continue;
            if (ca_text_selection_copy(window)) window->key_consumed[key] = true;
        } else if (key == CA_KEY_A && !input) {
            select_subtree(&window->selection, window->selection.root);
            window->key_consumed[key] = true;
        }
    }
}

bool ca_text_selectable(const Ca_Node *node)
{
    if (!node || !selection_root((Ca_Node *)node, NULL)) return false;
    if (node->desc.inline_flow) return true;
    const char *text = label_text(node);
    return text && has_words(text);
}

/* ---- Highlighting ---- */

/* Sets the range a label highlights and repaints it on a change. */
static void set_range(Ca_Node *label, uint32_t begin, uint32_t end)
{
    if (begin >= end) begin = end = 0;
    if (label->select_begin == begin && label->select_end == end) return;
    label->select_begin = begin;
    label->select_end = end;
    text_block(label)->dirty |= CA_DIRTY_CONTENT;
}

/* Tracks which ends of the selection a document-order walk has passed. */
typedef struct {
    Ca_TextSelection *selection;
    int ends;
    bool marked;
} RangeWalk;

/* Gives one label its part of the selection. */
static bool mark_label(Ca_Node *label, void *context)
{
    RangeWalk *walk = context;
    Ca_TextSelection *selection = walk->selection;
    bool anchor = label == selection->anchor, focus = label == selection->focus;
    uint32_t begin = 0, end = walk->ends == 1 ? SELECTION_TO_END : 0;
    if (anchor || focus) {
        const char *text = label_text(label);
        uint32_t first = clamp_offset(text, anchor ? selection->anchor_offset
                                                   : selection->focus_offset);
        uint32_t second = clamp_offset(text, focus ? selection->focus_offset
                                                   : selection->anchor_offset);
        if (anchor && focus) {
            begin = first < second ? first : second;
            end = first < second ? second : first;
            walk->ends = 2;
        } else if (++walk->ends == 1) {
            begin = first;
            end = text[first] ? SELECTION_TO_END : first;
        } else {
            end = first;
        }
    }
    set_range(label, begin, end);
    walk->marked |= begin < end;
    return true;
}

void ca_text_selection_sync(Ca_Window *window)
{
    Ca_TextSelection *selection = &window->selection;
    RangeWalk walk = {.selection = selection};
    if (selection->anchor && !node_is_ancestor_hidden(selection->root))
        walk_labels(selection->root, true, mark_label, &walk);
    if (walk.ends != 2) {
        selection->anchor = selection->focus = NULL;
        selection->dragging = false;
        walk.marked = false;
        for (size_t i = 0; selection->marked && i < ca_pool_slot_count(&window->node_pool); ++i) {
            Ca_Node *node = CA_POOL_AT(window->node_pool, Ca_Node, i);
            if (node->in_use) set_range(node, 0, 0);
        }
    }
    selection->marked = walk.marked;
}

void ca_text_selection_forget(Ca_Window *window, const Ca_Node *node)
{
    Ca_TextSelection *selection = &window->selection;
    if (node != selection->root && node != selection->anchor && node != selection->focus) return;
    if (node == selection->root) selection->root = NULL;
    selection->anchor = selection->focus = NULL;
    selection->dragging = false;
}

/* Joins the selected parts of one line into a single span. */
typedef struct {
    Ca_SelectionRectFn report;
    void *context;
    float left, right, y, h;
    bool open, reaches_end;
} SpanJoin;

/* Reports the span collected so far. */
static void close_span(SpanJoin *join)
{
    if (join->open) join->report(join->left, join->y, join->right - join->left, join->h,
                                 join->context);
    join->open = false;
}

/* Adds a fragment's selected part to the current line's span, or starts a new one. */
static void highlight_fragment(const Fragment *fragment, void *context)
{
    SpanJoin *join = context;
    uint32_t begin = fragment->label->select_begin, end = fragment->label->select_end;
    if (begin < fragment->begin) begin = fragment->begin;
    if (end > fragment->end) end = fragment->end;
    if (begin >= end) {
        close_span(join);
        return;
    }
    float right = fragment_x(fragment, end);
    if (!join->open || !join->reaches_end || begin != fragment->begin || join->y != fragment->y) {
        close_span(join);
        join->open = true;
        join->left = fragment_x(fragment, begin);
        join->y = fragment->y;
        join->h = fragment->h;
    }
    join->right = right;
    join->reaches_end = end == fragment->end;
}

void ca_text_selection_rects(Ca_Node *node, Ca_SelectionRectFn report, void *context)
{
    bool selected = node->select_begin < node->select_end;
    for (uint32_t i = 0; node->desc.inline_flow && !selected && i < node->child_count; ++i)
        selected = node->children[i]->select_begin < node->children[i]->select_end;
    if (!selected) return;
    SpanJoin join = {.report = report, .context = context};
    block_fragments(node, highlight_fragment, &join);
    close_span(&join);
}

/* ---- Copying ---- */

/* Selected text under construction. */
typedef struct {
    char *text;
    size_t length, capacity;
    Ca_Node *previous;
    bool failed;
} TextBuilder;

/* Appends bytes and keeps the text terminated. */
static void append(TextBuilder *out, const char *bytes, size_t length)
{
    if (out->failed) return;
    if (length >= out->capacity - out->length) {
        size_t capacity = (out->length + length + 1) * 2;
        char *grown = CA_REALLOC(out->text, capacity);
        if (!grown) {
            out->failed = true;
            return;
        }
        out->text = grown;
        out->capacity = capacity;
    }
    memcpy(out->text + out->length, bytes, length);
    out->length += length;
    out->text[out->length] = '\0';
}

/* Reports whether node is ancestor itself or lies inside it. */
static bool within(const Ca_Node *node, const Ca_Node *ancestor)
{
    while (node && node != ancestor) node = node->parent;
    return node != NULL;
}

/* Reports whether two text flows sit in sibling rows, as list items and table rows do. */
static bool sibling_rows(const Ca_Node *a, const Ca_Node *b)
{
    const Ca_Node *row = a ? a->parent : NULL, *other = b ? b->parent : NULL;
    return row && other && row != other && row->parent == other->parent &&
           row->desc.direction == CA_DIR_ROW && other->desc.direction == CA_DIR_ROW;
}

/* Returns what separates two labels in copied text, judged by where they are laid out: nothing
   within a text flow, a space or tab along a row, and one or two line breaks down a column. */
static const char *separator(Ca_Node *previous, Ca_Node *next, char last)
{
    const Ca_Node *a = text_block(previous), *b = text_block(next);
    const Ca_Node *flow = text_flow(previous), *next_flow = text_flow(next);
    if (a == b) return "";
    float overlap = fminf(a->y + a->h, b->y + b->h) - fmaxf(a->y, b->y);
    bool same_line = overlap > 0.5f * fminf(a->h, b->h);
    if (flow == next_flow && flow && flow->desc.flex_wrap) {
        if (same_line) return b->x - a->x - a->w > 1.0f ? " " : "";
        return last == ' ' ? "" : "\n";
    }
    if (same_line) return within(flow, next_flow) || within(next_flow, flow) ? " " : "\t";
    if (sibling_rows(flow, next_flow) || sibling_rows(flow, next)) return "\n";
    float scale = next->window->ui_scale > 0.0f ? next->window->ui_scale : 1.0f;
    float size = next->desc.font_size > 0.0f ? next->desc.font_size : 14.0f;
    return b->y - a->y - a->h >= 0.5f * size * scale ? "\n\n" : "\n";
}

/* Appends a label's selected text after its separator. */
static bool append_label(Ca_Node *label, void *context)
{
    TextBuilder *out = context;
    const char *text = label_text(label);
    uint32_t begin = clamp_offset(text, label->select_begin);
    uint32_t end = clamp_offset(text, label->select_end);
    if (begin >= end) return true;
    if (out->previous) {
        const char *gap = separator(out->previous, label, out->text[out->length - 1]);
        append(out, gap, strlen(gap));
    }
    append(out, text + begin, end - begin);
    out->previous = label;
    return !out->failed;
}

char *ca_text_selection_build(Ca_Window *window)
{
    ca_text_selection_sync(window);
    if (!window->selection.marked) return NULL;
    TextBuilder out = {0};
    walk_labels(window->selection.root, true, append_label, &out);
    if (!out.failed) return out.text;
    CA_FREE(out.text);
    return NULL;
}

/* ---- Public ---- */

bool ca_text_selection_active(const Ca_Window *window)
{
    return window && (window->selection.marked || window->selection.dragging);
}

bool ca_text_selection_copy(Ca_Window *window)
{
    char *text = window ? ca_text_selection_build(window) : NULL;
    if (!text) return false;
    ca_clipboard_set_text(window, text);
    CA_FREE(text);
    return true;
}

void ca_text_selection_select_all(Ca_Div *container)
{
    Ca_Node *node = (Ca_Node *)container, *root = selection_root(node, NULL);
    if (!root) return;
    Ca_TextSelection *selection = &node->window->selection;
    selection->root = root;
    selection->dragging = false;
    select_subtree(selection, node);
    ca_text_selection_sync(node->window);
    ca_instance_request_frame_after(node->window->instance, 0);
}

void ca_text_selection_clear(Ca_Window *window)
{
    if (!window) return;
    window->selection.root = window->selection.anchor = window->selection.focus = NULL;
    ca_text_selection_sync(window);
}

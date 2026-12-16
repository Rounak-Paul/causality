// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* text_input.c — editing, selection, caret and history of single-line and wrapped inputs.
   Offsets are byte positions on UTF-8 boundaries. */
#include "text_input.h"
#include "widget.h"
#include "../platform/platform.h"
#include "font.h"

#include <ca_icons.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef __APPLE__
#define WORD_MODIFIER CA_MOD_ALT
#define LINE_MODIFIER CA_MOD_SUPER
#else
#define WORD_MODIFIER CA_MOD_CONTROL
#define LINE_MODIFIER 0
#endif

#define BLINK_HALF_PERIOD     0.53
#define MULTI_CLICK_SECONDS   0.5
#define MULTI_CLICK_DISTANCE  4.0f
#define HISTORY_LIMIT         100

/* What an edit did, so a run of the same kind undoes as one step. */
typedef enum { EDIT_NONE, EDIT_TYPE, EDIT_DELETE, EDIT_OTHER } EditKind;

/* Text and selection as they were before an edit. */
typedef struct {
    char *text;
    int cursor, sel_start;
} Snapshot;

/* A bounded stack of snapshots, newest last. */
typedef struct {
    Snapshot items[HISTORY_LIMIT];
    int count;
} SnapshotStack;

struct Ca_InputHistory {
    SnapshotStack undo, redo;
    EditKind last;
    int last_cursor;
};

/* ---- UTF-8 positions ---- */

/* Returns the boundary after the character at offset. */
static int next_offset(const char *text, int offset)
{
    if (!text[offset]) return offset;
    ++offset;
    while (((unsigned char)text[offset] & 0xc0) == 0x80) ++offset;
    return offset;
}

/* Returns the boundary before offset. */
static int previous_offset(const char *text, int offset)
{
    if (offset <= 0) return 0;
    --offset;
    while (offset > 0 && ((unsigned char)text[offset] & 0xc0) == 0x80) --offset;
    return offset;
}

/* Groups characters for word movement: letters and digits, spaces, or punctuation. */
static int character_class(char byte)
{
    unsigned char c = (unsigned char)byte;
    if (c >= 0x80 || c == '_' || (c >= '0' && c <= '9') ||
        (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return 0;
    return c == ' ' || c == '\n' || c == '\t' ? 1 : 2;
}

void ca_text_word_range(const char *text, int offset, int *begin, int *end)
{
    if (!text[offset]) offset = previous_offset(text, offset);
    *begin = *end = offset;
    if (!text[offset]) return;
    int kind = character_class(text[offset]);
    while (*begin > 0 && character_class(text[previous_offset(text, *begin)]) == kind)
        *begin = previous_offset(text, *begin);
    while (text[*end] && character_class(text[*end]) == kind) *end = next_offset(text, *end);
}

/* Returns the start of the word before offset. Passwords count as one word. */
static int word_before(const Ca_TextInput *input, int offset)
{
    if (input->input_mode == CA_INPUT_PASSWORD) return 0;
    const char *text = input->text;
    while (offset > 0 && character_class(text[previous_offset(text, offset)]) != 0)
        offset = previous_offset(text, offset);
    while (offset > 0 && character_class(text[previous_offset(text, offset)]) == 0)
        offset = previous_offset(text, offset);
    return offset;
}

/* Returns the end of the word after offset. Passwords count as one word. */
static int word_after(const Ca_TextInput *input, int offset)
{
    const char *text = input->text;
    if (input->input_mode == CA_INPUT_PASSWORD) return (int)strlen(text);
    while (text[offset] && character_class(text[offset]) != 0) offset = next_offset(text, offset);
    while (text[offset] && character_class(text[offset]) == 0) offset = next_offset(text, offset);
    return offset;
}

/* ---- Display and geometry ---- */

void ca_text_input_display(const Ca_TextInput *input, char *out, size_t capacity)
{
    if (!capacity) return;
    if (input->input_mode != CA_INPUT_PASSWORD || input->password_visible) {
        snprintf(out, capacity, "%s", input->text);
        return;
    }
    static const char mask[] = CA_ICON_NF_MD_RABBIT;
    const size_t length = sizeof(mask) - 1u;
    size_t written = 0u;
    for (int i = 0; input->text[i] && written + length + 1u <= capacity;
         i = next_offset(input->text, i)) {
        memcpy(out + written, mask, length);
        written += length;
    }
    out[written] = '\0';
}

/* Returns the width of the glyph shown for the character spanning [offset, next). */
static float glyph_width(const Ca_TextInput *input, int offset, int next)
{
    char glyph[8] = {0};
    if (input->input_mode == CA_INPUT_PASSWORD && !input->password_visible)
        snprintf(glyph, sizeof(glyph), "%s", CA_ICON_NF_MD_RABBIT);
    else
        memcpy(glyph, input->text + offset, (size_t)(next - offset < 4 ? next - offset : 4));
    return ca_measure_text_px(input->node->window, glyph, input->node->desc.font_size);
}

float ca_text_input_offset_x(const Ca_TextInput *input, int offset)
{
    float width = 0.0f;
    for (int i = 0; i < offset && input->text[i];) {
        int next = next_offset(input->text, i);
        width += glyph_width(input, i, next);
        i = next;
    }
    return width;
}

void ca_text_input_scroll(Ca_TextInput *input, bool focused)
{
    const Ca_Node *node = input->node;
    if (input->multiline || !focused) {
        input->scroll = 0.0f;
        return;
    }
    float scale = node->window->ui_scale > 0.0f ? node->window->ui_scale : 1.0f;
    float caret_width = 2.0f * scale;
    float visible = fmaxf(0.0f, node->w - node->desc.padding_left - node->desc.padding_right
                                    - caret_width);
    float caret = ca_text_input_offset_x(input, input->cursor);
    float end = ca_text_input_offset_x(input, (int)strlen(input->text));
    if (caret - input->scroll > visible) input->scroll = caret - visible;
    if (caret < input->scroll) input->scroll = caret;
    input->scroll = fmaxf(0.0f, fminf(input->scroll, end - visible));
}

/* ---- Wrapped rows ---- */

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
    if (!input->multiline) {
        float target = x - node->x - node->desc.padding_left + input->scroll, left = 0.0f;
        int pos = 0;
        while (input->text[pos]) {
            int next = next_offset(input->text, pos);
            float right = left + glyph_width(input, pos, next);
            if (target < (left + right) * 0.5f) break;
            left = right; pos = next;
        }
        return pos;
    }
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


/* ---- History ---- */

/* Frees every snapshot in a stack. */
static void stack_clear(SnapshotStack *stack)
{
    for (int i = 0; i < stack->count; ++i) CA_FREE(stack->items[i].text);
    stack->count = 0;
}

/* Pushes the input's current state, dropping the oldest when full. */
static void stack_push(SnapshotStack *stack, const Ca_TextInput *input)
{
    size_t size = strlen(input->text) + 1u;
    char *text = CA_MALLOC(size);
    if (!text) return;
    memcpy(text, input->text, size);
    if (stack->count == HISTORY_LIMIT) {
        CA_FREE(stack->items[0].text);
        memmove(stack->items, stack->items + 1,
                (HISTORY_LIMIT - 1) * sizeof(stack->items[0]));
        --stack->count;
    }
    stack->items[stack->count++] = (Snapshot){text, input->cursor, input->sel_start};
}

/* Records the state before an edit of the given kind. */
static void history_record(Ca_TextInput *input, EditKind kind)
{
    if (!input->history) {
        input->history = CA_MALLOC(sizeof(*input->history));
        if (!input->history) return;
        memset(input->history, 0, sizeof(*input->history));
    }
    Ca_InputHistory *history = input->history;
    if (kind == EDIT_OTHER || kind != history->last || input->cursor != history->last_cursor ||
        input->sel_start >= 0)
        stack_push(&history->undo, input);
    stack_clear(&history->redo);
    history->last = kind;
}

/* Notes where an edit left the caret, so a continuation can join it. */
static void history_settle(Ca_TextInput *input)
{
    if (input->history) input->history->last_cursor = input->cursor;
}

/* Moves one snapshot from a stack into the input, saving the current state on the other. */
static bool history_step(Ca_TextInput *input, bool redo)
{
    Ca_InputHistory *history = input->history;
    if (!history) return false;
    SnapshotStack *from = redo ? &history->redo : &history->undo;
    if (!from->count) return false;
    stack_push(redo ? &history->undo : &history->redo, input);
    Snapshot snapshot = from->items[--from->count];
    snprintf(input->text, sizeof(input->text), "%s", snapshot.text);
    input->cursor = snapshot.cursor;
    input->sel_start = snapshot.sel_start;
    history->last = EDIT_NONE;
    CA_FREE(snapshot.text);
    return true;
}

void ca_text_input_release(Ca_TextInput *input)
{
    if (!input->history) return;
    stack_clear(&input->history->undo);
    stack_clear(&input->history->redo);
    CA_FREE(input->history);
    input->history = NULL;
}

void ca_text_input_replaced(Ca_TextInput *input)
{
    ca_text_input_release(input);
    input->cursor = (int)strlen(input->text);
    input->sel_start = -1;
    input->scroll = 0.0f;
    input->selecting = false;
}

/* ---- Editing ---- */

/* Reports a non-empty selection and its ordered bounds. */
static bool selection(const Ca_TextInput *input, int *begin, int *end)
{
    if (input->sel_start < 0 || input->sel_start == input->cursor) return false;
    *begin = input->sel_start < input->cursor ? input->sel_start : input->cursor;
    *end = input->sel_start > input->cursor ? input->sel_start : input->cursor;
    return true;
}

/* Removes [begin, end) and leaves the caret at begin. */
static void remove_range(Ca_TextInput *input, int begin, int end)
{
    memmove(input->text + begin, input->text + end, strlen(input->text + end) + 1);
    input->cursor = begin;
    input->sel_start = -1;
}

/* Replaces the selection with bounded UTF-8 text; rejects overflow without losing text. */
static bool insert(Ca_TextInput *input, const char *text, EditKind kind)
{
    char normalized[CA_INPUT_TEXT_MAX];
    size_t size = 0;
    for (size_t i = 0; text[i]; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\r') { if (text[i + 1] == '\n') continue; c = '\n'; }
        if (c == '\n' && !input->multiline) c = ' ';
        if (c < 32 && c != '\n' && c != '\t') continue;
        if (size + 1 >= sizeof(normalized)) return false;
        normalized[size++] = c == '\t' ? ' ' : (char)c;
    }
    normalized[size] = 0;
    int begin = input->cursor, end = input->cursor;
    selection(input, &begin, &end);
    size_t length = strlen(input->text);
    if (!size || length - (size_t)(end - begin) + size > input->max_length) return false;
    history_record(input, kind);
    remove_range(input, begin, end);
    length = strlen(input->text);
    memmove(input->text + begin + size, input->text + begin, length - (size_t)begin + 1);
    memcpy(input->text + begin, normalized, size);
    input->cursor = begin + (int)size;
    history_settle(input);
    return true;
}

/* Copies the selection to the clipboard. Passwords are never copied. */
static bool copy_selection(Ca_Window *window, const Ca_TextInput *input)
{
    int begin, end;
    if (input->input_mode == CA_INPUT_PASSWORD || !selection(input, &begin, &end)) return false;
    char copy[CA_INPUT_TEXT_MAX];
    memcpy(copy, input->text + begin, (size_t)(end - begin));
    copy[end - begin] = 0;
    ca_clipboard_set_text(window, copy);
    return true;
}

/* Performs an editing command and reports whether the text changed. */
static bool perform(Ca_Window *window, Ca_TextInput *input, Ca_InputCommand command)
{
    int begin, end;
    bool editable_text = input->input_mode == CA_INPUT_TEXT ||
                         input->input_mode == CA_INPUT_PASSWORD;
    switch (command) {
    case CA_INPUT_COMMAND_COPY:
        copy_selection(window, input);
        return false;
    case CA_INPUT_COMMAND_CUT:
        if (!copy_selection(window, input)) return false;
        selection(input, &begin, &end);
        history_record(input, EDIT_OTHER);
        remove_range(input, begin, end);
        history_settle(input);
        return true;
    case CA_INPUT_COMMAND_PASTE: {
        const char *paste = editable_text ? ca_clipboard_get_text(window) : NULL;
        return paste && insert(input, paste, EDIT_OTHER);
    }
    case CA_INPUT_COMMAND_SELECT_ALL:
        input->sel_start = 0;
        input->cursor = (int)strlen(input->text);
        return false;
    case CA_INPUT_COMMAND_UNDO:
        return history_step(input, false);
    case CA_INPUT_COMMAND_REDO:
        return history_step(input, true);
    }
    return false;
}

/* Restarts the blink so the caret is solid right after the user acts. */
static void show_caret(Ca_Window *window)
{
    window->caret_epoch = ca_platform_time();
    window->caret_visible = true;
}

/* Repaints an input and reports a text change to its owner. */
static void settle(Ca_TextInput *input, bool changed)
{
    input->node->dirty |= CA_DIRTY_CONTENT;
    if (changed && input->on_change)
        input->on_change(input, input->change_data);
}

void ca_input_command(Ca_TextInput *input, Ca_InputCommand command)
{
    if (!input || !input->node || !input->node->window) return;
    Ca_Window *window = input->node->window;
    show_caret(window);
    settle(input, perform(window, input, command));
    ca_instance_wake();
}

void ca_input_set_selection(Ca_TextInput *input, int anchor, int cursor)
{
    if (!input || !input->node) return;
    int length = (int)strlen(input->text);
    int *positions[] = {&anchor, &cursor};
    for (int i = 0; i < 2; ++i) {
        if (*positions[i] < 0) *positions[i] = 0;
        if (*positions[i] > length) *positions[i] = length;
        while (*positions[i] > 0 &&
               ((unsigned char)input->text[*positions[i]] & 0xc0) == 0x80)
            --*positions[i];
    }
    input->cursor = cursor;
    input->sel_start = anchor == cursor ? -1 : anchor;
    input->node->dirty |= CA_DIRTY_CONTENT;
    ca_instance_wake();
}

bool ca_input_selection(const Ca_TextInput *input, int *begin, int *end)
{
    int first = input ? input->cursor : 0, last = first;
    bool selected = input && selection(input, &first, &last);
    if (begin) *begin = first;
    if (end) *end = last;
    return selected;
}

bool ca_input_complete(Ca_TextInput *input, const char *text)
{
    if (!input || !input->node || !text || input->sel_start >= 0) return false;
    size_t typed = strlen(input->text);
    size_t length = strlen(text);
    if (!typed || input->cursor != (int)typed || length <= typed || length > input->max_length)
        return false;
    for (size_t i = 0; i < typed; ++i) {
        char a = input->text[i], b = text[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    memcpy(input->text + typed, text + typed, length - typed + 1);
    input->sel_start = (int)typed;
    input->cursor = (int)length;
    input->node->dirty |= CA_DIRTY_CONTENT;
    ca_instance_wake();
    return true;
}

/* Moves the caret, extending the selection when shift is held. */
static void move_caret(Ca_TextInput *input, int target, bool extend)
{
    if (extend && input->sel_start < 0) input->sel_start = input->cursor;
    if (!extend) input->sel_start = -1;
    input->cursor = target;
}

/* Returns the start or end of the caret's visual row. */
static int row_edge(const Ca_TextInput *input, bool end_of_row)
{
    if (!input->multiline) return end_of_row ? (int)strlen(input->text) : 0;
    int start = 0, end;
    while ((end = ca_input_line_end(input, start)) < input->cursor && input->text[end])
        start = end + (input->text[end] == '\n');
    return end_of_row ? end : start;
}

/* Moves a wrapped input's caret to the row above or below. */
static void move_row(Ca_Window *window, Ca_TextInput *input, int direction, bool extend)
{
    int row = 0, start = 0, end;
    while ((end = ca_input_line_end(input, start)) < input->cursor && input->text[end]) {
        start = end + (input->text[end] == '\n');
        ++row;
    }
    char prefix[CA_INPUT_TEXT_MAX];
    size_t bytes = (size_t)(input->cursor - start);
    memcpy(prefix, input->text + start, bytes);
    prefix[bytes] = 0;
    float x = input->node->x + input->node->desc.padding_left +
              ca_measure_text_px(window, prefix, input->node->desc.font_size);
    int target = row + direction;
    if (target < 0) target = 0;
    move_caret(input, ca_input_hit(input, x, input->node->y + input->node->desc.padding_top +
        ((float)(target - input->first_line) + 0.5f) * ca_input_line_height(input)), extend);
}

/* Applies one key press and reports whether the text changed. */
static bool handle_key(Ca_Window *window, Ca_TextInput *input, int key, int mods, bool *submit)
{
    bool primary = (mods & (CA_MOD_CONTROL | CA_MOD_SUPER)) != 0;
    bool shift = (mods & CA_MOD_SHIFT) != 0;
    bool word = (mods & WORD_MODIFIER) != 0;
    bool line = (mods & LINE_MODIFIER) != 0;
    int length = (int)strlen(input->text);

    if (primary && !(mods & CA_MOD_ALT)) {
        Ca_InputCommand command;
        bool matched = true;
        if (key == CA_KEY_C) command = CA_INPUT_COMMAND_COPY;
        else if (key == CA_KEY_X) command = CA_INPUT_COMMAND_CUT;
        else if (key == CA_KEY_V) command = CA_INPUT_COMMAND_PASTE;
        else if (key == CA_KEY_A) command = CA_INPUT_COMMAND_SELECT_ALL;
        else if (key == CA_KEY_Z)
            command = shift ? CA_INPUT_COMMAND_REDO : CA_INPUT_COMMAND_UNDO;
        else if (key == CA_KEY_Y) command = CA_INPUT_COMMAND_REDO;
        else matched = false;
        if (matched) {
            window->key_consumed[key] = true;
            return perform(window, input, command);
        }
    }

    switch (key) {
    case CA_KEY_ENTER:
        if (input->on_submit && !(input->multiline && shift)) {
            window->key_consumed[key] = true;
            *submit = true;
            return false;
        }
        if (!input->multiline) return false;
        window->key_consumed[key] = true;
        return insert(input, "\n", EDIT_OTHER);
    case CA_KEY_UP:
    case CA_KEY_DOWN:
        if (input->multiline) {
            move_row(window, input, key == CA_KEY_DOWN ? 1 : -1, shift);
            window->key_consumed[key] = true;
        } else {
            move_caret(input, key == CA_KEY_DOWN ? length : 0, shift);
        }
        return false;
    case CA_KEY_LEFT:
    case CA_KEY_RIGHT: {
        bool right = key == CA_KEY_RIGHT;
        int begin, end, target;
        if (line) target = row_edge(input, right);
        else if (word) target = right ? word_after(input, input->cursor)
                                      : word_before(input, input->cursor);
        else if (!shift && selection(input, &begin, &end)) target = right ? end : begin;
        else target = right ? next_offset(input->text, input->cursor)
                            : previous_offset(input->text, input->cursor);
        move_caret(input, target, shift);
        return false;
    }
    case CA_KEY_HOME:
    case CA_KEY_END: {
        bool end = key == CA_KEY_END;
        move_caret(input, primary ? (end ? length : 0) : row_edge(input, end), shift);
        return false;
    }
    case CA_KEY_BACKSPACE:
    case CA_KEY_DELETE: {
        bool forward = key == CA_KEY_DELETE;
        int begin, end;
        EditKind kind = EDIT_OTHER;
        if (!selection(input, &begin, &end)) {
            int target;
            if (line) target = row_edge(input, forward);
            else if (word) target = forward ? word_after(input, input->cursor)
                                            : word_before(input, input->cursor);
            else {
                target = forward ? next_offset(input->text, input->cursor)
                                 : previous_offset(input->text, input->cursor);
                kind = EDIT_DELETE;
            }
            begin = forward ? input->cursor : target;
            end = forward ? target : input->cursor;
        }
        if (begin >= end) {
            input->sel_start = -1;
            return false;
        }
        history_record(input, kind);
        remove_range(input, begin, end);
        history_settle(input);
        return true;
    }
    default:
        return false;
    }
}

/* Scrolls a wrapped input so the caret's row is visible. */
static void reveal_row(Ca_TextInput *input)
{
    int row = 0, start = 0, end;
    while ((end = ca_input_line_end(input, start)) < input->cursor && input->text[end]) {
        start = end + (input->text[end] == '\n');
        ++row;
    }
    int visible = (int)((input->node->h - input->node->desc.padding_top -
                         input->node->desc.padding_bottom) / ca_input_line_height(input));
    if (visible < 1) visible = 1;
    if (row < input->first_line) input->first_line = row;
    if (row >= input->first_line + visible) input->first_line = row - visible + 1;
    int rows = 1;
    start = 0;
    while (input->text[(end = ca_input_line_end(input, start))]) {
        start = end + (input->text[end] == '\n');
        ++rows;
    }
    int maximum = rows > visible ? rows - visible : 0;
    if (input->first_line > maximum) input->first_line = maximum;
}

void ca_text_input_keys(Ca_Window *window, Ca_TextInput *input)
{
    if (!window->key_count && !window->char_count) return;
    bool changed = false, submit = false;
    for (uint32_t i = 0; i < window->key_count; ++i)
        changed |= handle_key(window, input, window->key_buf[i], window->key_mods_buf[i], &submit);

    for (uint32_t i = 0; i < window->char_count; ++i) {
        uint32_t codepoint = window->char_buf[i];
        if (codepoint < 32 || !numeric_input_accepts(input, codepoint)) continue;
        char encoded[5] = {0};
        utf8_encode(codepoint, encoded);
        changed |= insert(input, encoded, codepoint == ' ' ? EDIT_OTHER : EDIT_TYPE);
    }

    if (input->multiline) reveal_row(input);
    show_caret(window);
    settle(input, changed);
    if (submit && input->on_submit)
        input->on_submit(input, input->submit_data);
}

/* ---- Pointer ---- */

int ca_pointer_click_count(Ca_Window *window, float x, float y, bool repeatable)
{
    float scale = window->ui_scale > 0.0f ? window->ui_scale : 1.0f;
    double now = ca_platform_time();
    bool repeated = repeatable && now - window->click_time < MULTI_CLICK_SECONDS &&
                    fabsf(x - window->click_x) + fabsf(y - window->click_y) <
                        MULTI_CLICK_DISTANCE * scale;
    window->click_count = repeated ? window->click_count % 3 + 1 : 1;
    window->click_time = now;
    window->click_x = x;
    window->click_y = y;
    return window->click_count;
}

void ca_text_input_press(Ca_Window *window, Ca_TextInput *input, float x, float y,
                         bool was_focused)
{
    ca_pointer_click_count(window, x, y, was_focused);
    if (!was_focused) input->scroll = 0.0f;
    int hit = ca_input_hit(input, x, y);
    bool shift = (window->mouse_mods & CA_MOD_SHIFT) != 0 && was_focused;
    input->select_on_release = false;
    input->selecting = false;
    if (window->click_count == 3) {
        input->sel_start = 0;
        input->cursor = (int)strlen(input->text);
    } else if (window->click_count == 2) {
        int end = word_after(input, hit);
        int begin = word_before(input, end);
        if (begin > hit) begin = hit;
        input->sel_start = begin;
        input->cursor = end;
    } else {
        move_caret(input, hit, shift);
        if (!shift) input->sel_start = hit;
        input->selecting = true;
        input->select_on_release = input->select_on_focus && !was_focused;
    }
    show_caret(window);
    input->node->dirty |= CA_DIRTY_CONTENT;
}

void ca_text_input_drag(Ca_Window *window, Ca_TextInput *input, float x, float y, bool held)
{
    if (!input->selecting) return;
    if (input->node != window->focused_node) {
        input->selecting = false;
        return;
    }
    if (held) {
        int hit = ca_input_hit(input, x, y);
        if (hit != input->cursor) {
            input->cursor = hit;
            input->node->dirty |= CA_DIRTY_CONTENT;
        }
        return;
    }
    input->selecting = false;
    if (input->sel_start == input->cursor) {
        input->sel_start = -1;
        /* A click that first focuses the field selects everything; a drag selects its span. */
        if (input->select_on_release) {
            input->sel_start = 0;
            input->cursor = (int)strlen(input->text);
        }
        input->node->dirty |= CA_DIRTY_CONTENT;
    }
}

/* ---- Caret ---- */

void ca_text_input_blink(Ca_Window *window)
{
    Ca_Node *node = window->focused_node;
    if (!node || node->widget_type != CA_WIDGET_TEXT_INPUT) {
        window->caret_node = NULL;
        return;
    }
    if (window->caret_node != node) {
        window->caret_node = node;
        show_caret(window);
    }
    double elapsed = ca_platform_time() - window->caret_epoch;
    bool visible = fmod(elapsed, 2.0 * BLINK_HALF_PERIOD) < BLINK_HALF_PERIOD;
    if (visible != window->caret_visible) {
        window->caret_visible = visible;
        node->dirty |= CA_DIRTY_CONTENT;
    }
    ca_instance_request_frame_after(window->instance,
        BLINK_HALF_PERIOD - fmod(elapsed, BLINK_HALF_PERIOD) + 0.001);
}

// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* text_input.h — editing, selection, caret and history of single-line and wrapped inputs. */
#pragma once

#include "ca_internal.h"

/* Applies this frame's key and character input to the focused input. */
void ca_text_input_keys(Ca_Window *window, Ca_TextInput *input);

/* Places the caret or selects for a primary press at (x, y). was_focused tells whether
   the input held focus before the press. */
void ca_text_input_press(Ca_Window *window, Ca_TextInput *input, float x, float y,
                         bool was_focused);

/* Extends a pointer selection while the button is held, and completes it on release. */
void ca_text_input_drag(Ca_Window *window, Ca_TextInput *input, float x, float y, bool held);

/* Advances the caret blink of the focused input and schedules its next change. */
void ca_text_input_blink(Ca_Window *window);

/* Keeps a single-line input's caret in view when focused and shows its start otherwise. */
void ca_text_input_scroll(Ca_TextInput *input, bool focused);

/* Writes the characters the input shows, masking an unrevealed password. */
void ca_text_input_display(const Ca_TextInput *input, char *out, size_t capacity);

/* Returns the width of the display text preceding a byte offset into the real text. */
float ca_text_input_offset_x(const Ca_TextInput *input, int offset);

/* Finds the run of letters, spaces or punctuation around a byte offset of text. */
void ca_text_word_range(const char *text, int offset, int *begin, int *end);

/* Counts a press toward a double or triple click, from 1 to 3. repeatable tells whether the
   previous press went to the same target. */
int ca_pointer_click_count(Ca_Window *window, float x, float y, bool repeatable);

/* Resets editing state after the text was replaced from outside the editor. */
void ca_text_input_replaced(Ca_TextInput *input);

/* Frees an input's edit history. */
void ca_text_input_release(Ca_TextInput *input);

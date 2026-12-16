// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* text_selection.h — pointer selection and copying of label text inside containers styled
   `user-select: text`. */
#pragma once

#include "ca_internal.h"

/* Receives one highlighted span of a selected line, in window space. */
typedef void (*Ca_SelectionRectFn)(float x, float y, float w, float h, void *context);

/* Starts, extends or drops the selection for a primary press at (x, y). target is the topmost
   node there, or NULL when another interaction owns the press. */
void ca_text_selection_press(Ca_Window *window, Ca_Node *target, float x, float y);

/* Extends the selection while the button is held, scrolling when the pointer leaves the
   viewport, and completes it on release. */
void ca_text_selection_drag(Ca_Window *window, float x, float y, bool held);

/* Applies copy and select-all key presses. input is the focused text input, or NULL; its own
   selection takes precedence. */
void ca_text_selection_keys(Ca_Window *window, const Ca_TextInput *input);

/* Refreshes the selected range each label paints, after input or tree changes. */
void ca_text_selection_sync(Ca_Window *window);

/* Drops the selection when one of its nodes is destroyed. */
void ca_text_selection_forget(Ca_Window *window, const Ca_Node *node);

/* Reports whether a press on node would select text. */
bool ca_text_selectable(const Ca_Node *node);

/* Reports the highlighted spans of a label, or of an inline_flow container's labels. */
void ca_text_selection_rects(Ca_Node *node, Ca_SelectionRectFn report, void *context);

/* Builds the selected text with line breaks between blocks. Returns a heap string to release
   with CA_FREE, or NULL when nothing is selected. */
char *ca_text_selection_build(Ca_Window *window);

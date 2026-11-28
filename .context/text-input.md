# Text input editing

`src/ui/text_input.c` owns editing for `ca_input`: caret and word/line movement
(platform modifiers), selection, clipboard (never copies passwords), bounded
undo/redo with typing coalesced, pointer click/double/triple/drag selection,
`select_on_focus`, horizontal scroll of focused single-line inputs, and caret
blink (`ca_text_input_blink` requests frames only while an input is focused).
`paint.c` draws the selection, shifted text and caret. Public additions:
`ca_input_command`, `ca_input_set_selection`, `ca_input_selection`,
`ca_input_complete`. External text replacement clears history.

Context menus clamp to the logical window and flip above the pointer at the
bottom edge (`ca_context_menu_clamp`). The I-beam shows over enabled inputs.

Tests: `test_input_editing` in `ca_input_capture_tests.c`. IME composition is
not implemented.

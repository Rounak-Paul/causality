# Text selection

`src/ui/text_selection.c` lets the pointer select label text inside containers styled
`user-select: text`. The root is the outermost such container around the press; `none` excludes
a part, `all` selects a whole element per click, and buttons are excluded unless they opt in
(their press still clicks). Labels made only of private-use icon glyphs are skipped.

- State: `Ca_Window.selection` (root, anchor and focus label + byte offset). `ca_text_selection_sync`
  runs each input pass, orders the ends by tree walk and stores `select_begin/select_end` on each
  label node, dirtying only changed ones. Releasing an end's node drops the selection
  (`ca_text_selection_forget`); text that only grows keeps it.
- Geometry: `block_fragments` reports words per visual line. `wrapped_fragments` and
  `line_fragment` must match `paint_text_wrapped` and `paint_text`; inline flows reuse their runs.
- Copy separators come from layout: nothing inside a text flow, space or tab along a row, one line
  break between list or table rows and close blocks, two across paragraph gaps.
- Input: drag (auto-scrolls past the viewport), double and triple click, Shift+click, primary+C/A.
  Public API: `ca_text_selection_active/copy/select_all/clear`. Tests: `test_text_selection` in
  `ca_input_capture_tests.c`.
- Wrapped labels keep the spaces that indent a line: `ca_text_indent` (font.h) is shared by
  `measure_wrapped_text_height`, `paint_text_wrapped` and `wrapped_fragments`, which must agree. Only the
  text's start and a newline begin such a line; a soft wrap returns to the margin, and a word too wide for
  the room after the indentation breaks between glyphs. Test: `test_wrapped_indentation` in
  `ca_font_grid_tests.c`. Inline flows collapse whitespace as HTML does.

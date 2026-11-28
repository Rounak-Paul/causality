# Web view widget (ca_webview.h) — 2026-11-24

Platform-native web engine hosted as a child view over a layout node, like Tauri/wry. Not rendered through Vulkan.

## Layout
- Public API: `include/ca_webview.h` (included by `ca_internal.h`). Creation `ca_webview()` lives in `widget.c` (needs static `claim_child`); everything else in `src/ui/webview.c`.
- Backend contract: `src/platform/webview_backend.h`. One implementation linked per platform:
  - macOS: `src/platform/webview_cocoa.m` (WKWebView, ARC, PCH skipped — ARC mismatch; `#undef CA_MALLOC` after AppKit imports, QuartzCore clashes).
  - Everything else (Windows, Linux, iOS): `webview_unsupported.c`; `ca_webview_supported()` is false and `ca_webview()` returns NULL. Adding WebView2 / WebKitGTK = one new file implementing `ca_webview_native_*` plus a CMake switch.
- `Ca_WebView` pool + `webview_count` on `Ca_Window`; widget type `CA_WIDGET_WEBVIEW`. Node release (`node.c`) and window shutdown (`ca_webview_release_all`) destroy the native view.

## Behaviour
- Frame sync: `ca_webview_sync_window` runs at the end of each window's pass in `ca_ui_update`. Resolves node rect, clip (ancestors with overflow != visible), hidden ancestors, and "visible modal elsewhere" → hide. Only calls native when the frame changed (0.01 epsilon).
- macOS view tree: `CaWebViewClip` (flipped, masksToBounds, corner radius only when unclipped) → `CaWebViewPage` (WKWebView). Clip is a sibling above the GLFW content view (inside the window frame view): the content view is layer-hosting (MoltenVK CAMetalLayer) so its subviews never composite. Rects are converted with `convertRect:fromView:`.
- Reconciled rebuilds keep the page; only callbacks are refreshed. `url`/`html` in the desc apply on creation only.
- Events are delivered synchronously from the engine callbacks (UI thread, inside event pump). `dispatch_depth`/`release_pending` defer node removal triggered from inside a callback (signal writes flush builders synchronously). `CaWebViewHost publish:` also holds a precise-lifetime self guard.
- JS bridge: `window.causality.postMessage(v)` (main frame only, string or JSON) → `CA_WEBVIEW_EVENT_MESSAGE`; `ca_webview_post_message` → `causality` CustomEvent on window. Message literal escaper handles quotes, control chars, U+2028/9.
- Focus: pointer press elsewhere (`mouse_click_this_frame` outside the clip) returns first responder to the content view; while the web view is first responder Causality's `focused_node` is cleared. `CaWebViewPage` forwards Cmd+C/X/V/A/Z because GLFW's menu has no Edit menu.
- JS dialogs (alert/confirm/prompt) and `<input type=file>` use sheets on the host window. Dialogs queue while the page is hidden (`DIALOG_PENDING`), name the requesting host, and answer as cancelled on teardown.
- `window.open`/`target=_blank` → `NEW_WINDOW`. WKWebView on macOS creates the page and passes it as `event->popup`; adopt it with `Ca_WebViewDesc.popup` or `ca_webview_popup_discard`. Other backends pass NULL and stub `ca_webview_native_adopt`. `window.close()` → `CLOSE_REQUESTED`.
- Camera/microphone: `webview_cocoa.m` prompts once per (requesting origin, page host, device) and persists approvals in user defaults; `ca_webview_forget_permissions` clears them. The app must be a bundle with usage descriptions. `Ca_WebViewDesc.application_name` appends user agent tokens (popups inherit).
- Isolated script (`desc.isolated_script`, world "causality", main frame): `ISOLATED_MESSAGE` carries the sender origin; reply with `ca_webview_post_isolated_message`.
- Notifications: injected `Notification` in all secure frames, reply handler `causalityNotify`, grants in user defaults; `NOTIFICATION` event and `ca_webview_notification_clicked`. No service worker push.
- History: `ca_webview_save_state`/`restore_state` wrap `interactionState` (macOS 12+).
- `swapchain.c` bounds fence/acquire waits to 250 ms and retries the frame.
- `Ca_DivDesc.scroll_through` forwards the wheel over a floating panel to the page; `ca_webview_supports_floating` is true only on macOS. Pages always use their full rectangle (no content inset: it made pages end short).
- `Ca_DivDesc.floating` marks app panels as occlusions, like tooltips and menus.
- Links WebKit cannot load → cancelled, `EXTERNAL_URL` when user-activated. Attachments, unshowable types and `download` links save to ~/Downloads with quarantine (`CaWebViewDownload`, outlives its view) → `DOWNLOAD_*` events (WKWebView only).

- Host keys: a local NSEvent monitor forwards F9 (debug overlay) from a focused web view to the GLFW content view, otherwise WebKit swallows it. While `window->debug_overlay` is on, web views are hidden (the overlay is Vulkan-drawn beneath them) and focus returns to the content view. `ca_window_input_key` wakes the idle loop on F9.

## Limits
- `ca_webview` resolves CSS for its node; `border-radius` rounds the native clip while the page is not partially clipped.
- Native overlay: above Causality paint within its rect. Draw commands marked `floating` (tooltip, context menu, select and menubar popups) become `Ca_WebViewFrame.occlusions`; macOS masks and hit-test-excludes those holes, other backends ignore them. Modals hide non-contained web views.
- Pointer (macOS): GLFW only hears movement as first responder, so `routePointer` forwards moves/presses over non-page content and returns focus on press, including content layered over a page rect.
- Pointer input inside the rect reaches Causality only over occlusions and, on macOS, content layered over the page.

## Tests
`tests/ca_webview_tests.c` (`causality_webview_tests`, real window + WKWebView): load, title/URL/progress state, eval JSON/error, bridge round trip with hostile string, policy cancel, history, new-window, load failure (file URL; HTTP failure not verifiable in the agent sandbox — no network), geometry vs node rect, hide/show, zoom/focus guards, rebuild retention, removal and removal from inside the event callback. ASan+UBSan clean; all 15 Causality suites pass.

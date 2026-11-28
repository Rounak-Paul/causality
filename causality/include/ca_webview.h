// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/*
 * ca_webview.h — embedded platform-native web view widget.
 *
 * A web view is a layout node whose content is drawn by the operating
 * system's own web engine, hosted as a native child view of the window:
 * WKWebView on macOS and iOS, WebView2 on Windows, WebKitGTK on Linux (X11) and
 * android.webkit.WebView on Android. The backend is chosen when Causality is built and
 * applications use this one API on every platform. It is not rendered through Vulkan, so:
 *
 *   - it paints above Causality content inside its rectangle. On macOS
 *     tooltips, menus and dropdowns show through it; on other platforms
 *     they cannot overlap it. While a modal is visible, or the F9 debug
 *     overlay is on, web views are hidden so Causality's own UI can show.
 *   - it receives pointer, wheel and keyboard input directly from the OS
 *     while it has focus; Causality widgets beneath it see nothing.
 *   - its rectangle follows the node's layout, clipped by every ancestor
 *     with overflow other than visible, and is hidden with its ancestors.
 *
 * All functions must be called on the UI thread. Callbacks run on the UI
 * thread, and may be invoked from inside the platform event pump: they must
 * not destroy windows. A web view is destroyed with its node.
 *
 * Usage:
 *
 *     static void on_event(Ca_WebView *view, const Ca_WebViewEvent *event, void *data) {
 *         if (event->type == CA_WEBVIEW_EVENT_TITLE_CHANGED)
 *             printf("title: %s\n", event->title);
 *     }
 *
 *     ca_webview(&(Ca_WebViewDesc){
 *         .url      = "https://example.com",
 *         .on_event = on_event,
 *     });
 *
 * JavaScript reaches the host through window.causality.postMessage(value)
 * (strings pass through, other values are JSON encoded) and the host reaches
 * JavaScript through ca_webview_post_message, delivered as a "causality"
 * CustomEvent on window whose detail is the message string.
 */

#pragma once

#include "causality.h"

typedef struct Ca_WebView Ca_WebView;

/* A page the engine opened on a script's behalf, not yet bound to a widget. */
typedef struct Ca_WebViewPopup Ca_WebViewPopup;

/* Kinds of Ca_WebViewEvent. */
typedef enum Ca_WebViewEventType {
    CA_WEBVIEW_EVENT_LOAD_STARTED,       /* navigation began                               */
    CA_WEBVIEW_EVENT_LOAD_FINISHED,      /* main frame finished loading                    */
    CA_WEBVIEW_EVENT_LOAD_FAILED,        /* detail holds the error description             */
    CA_WEBVIEW_EVENT_URL_CHANGED,        /* url is the new address                         */
    CA_WEBVIEW_EVENT_TITLE_CHANGED,      /* title is the new document title                */
    CA_WEBVIEW_EVENT_PROGRESS_CHANGED,   /* progress is in [0, 1]                          */
    CA_WEBVIEW_EVENT_HISTORY_CHANGED,    /* can_go_back / can_go_forward changed           */
    CA_WEBVIEW_EVENT_MESSAGE,            /* detail holds a window.causality.postMessage    */
    CA_WEBVIEW_EVENT_NEW_WINDOW,         /* page asked for a new window; detail is its url */
    CA_WEBVIEW_EVENT_PROCESS_TERMINATED, /* web content process died; page is blank        */
    CA_WEBVIEW_EVENT_CLOSE_REQUESTED,    /* a script closed the window; remove the view    */
    CA_WEBVIEW_EVENT_DIALOG_PENDING,     /* a hidden view waits to show a dialog           */
    CA_WEBVIEW_EVENT_EXTERNAL_URL,       /* detail is a followed link the engine can't load */
    CA_WEBVIEW_EVENT_DOWNLOAD_STARTED,   /* detail is the destination path                 */
    CA_WEBVIEW_EVENT_DOWNLOAD_FINISHED,  /* detail is the saved file's path                */
    CA_WEBVIEW_EVENT_DOWNLOAD_FAILED,    /* detail holds the error description             */
    CA_WEBVIEW_EVENT_ISOLATED_MESSAGE,   /* detail is a message from the isolated script,
                                            origin names the page that sent it             */
    CA_WEBVIEW_EVENT_NOTIFICATION,       /* a permitted site showed a web notification     */
} Ca_WebViewEventType;

/* A web notification. Strings are borrowed for the duration of the callback. */
typedef struct Ca_WebViewNotification {
    uint64_t    id;              /* pass to ca_webview_notification_clicked       */
    const char *origin;          /* scheme, host and any port of the sender       */
    const char *title;
    const char *body;            /* "" when none                                  */
} Ca_WebViewNotification;

/* State snapshot delivered with every event. Strings are borrowed for the
 * duration of the callback; copy anything that must outlive it. */
typedef struct Ca_WebViewEvent {
    Ca_WebViewEventType type;
    const char *url;             /* current address, "" when none                  */
    const char *title;           /* current document title, "" when none           */
    const char *detail;          /* message, error or new-window url; else ""      */
    double      progress;        /* load progress in [0, 1]                        */
    bool        loading;
    bool        can_go_back;
    bool        can_go_forward;
    /* With CA_WEBVIEW_EVENT_NEW_WINDOW, the page the engine created, or NULL
     * when the engine cannot provide one and only detail is available. The
     * callback owns it and must hand it to ca_webview through
     * Ca_WebViewDesc.popup or release it with ca_webview_popup_discard. */
    Ca_WebViewPopup *popup;
    /* With CA_WEBVIEW_EVENT_ISOLATED_MESSAGE, the sender's origin; else "". */
    const char *origin;
    /* With CA_WEBVIEW_EVENT_NOTIFICATION, its content; else NULL. */
    const Ca_WebViewNotification *notification;
} Ca_WebViewEvent;

/* Observes view state changes, loads, and messages posted by the page. */
typedef void (*Ca_WebViewEventFn)(Ca_WebView *view, const Ca_WebViewEvent *event,
                                  void *user_data);

/* Navigation policy, asked before each main-frame navigation commits.
 * Return false to cancel. Runs synchronously inside the web engine. */
typedef bool (*Ca_WebViewNavigateFn)(Ca_WebView *view, const char *url, void *user_data);

/* Completes ca_webview_eval. json is the JSON encoding of the script's
 * completion value ("null" when undefined) when ok, else an error message.
 * Never invoked if the view is destroyed first. */
typedef void (*Ca_WebViewEvalFn)(Ca_WebView *view, bool ok, const char *json,
                                 void *user_data);

typedef struct Ca_WebViewDesc {
    float                width, height;  /* display size (0 = fill available space)          */
    Ca_WebViewPopup     *popup;          /* adopt a script-opened page; consumed by the call,
                                            and replaces url and html                         */
    const char          *url;            /* initial address; ignored when html is set        */
    const char          *html;           /* initial document, loaded relative to base_url    */
    const char          *base_url;       /* base for html and its relative links (optional)  */
    const char          *user_agent;     /* custom user agent (optional)                     */
    const char          *application_name; /* product tokens appended to the default user
                                              agent (optional, WKWebView only)               */
    const char          *init_script;    /* JavaScript run at document start in every frame  */
    /* JavaScript run at main-frame document start in a world the page cannot see or
     * call. It sends strings with window.webkit.messageHandlers.causality.postMessage
     * and receives ca_webview_post_isolated_message through a global
     * causalityReceive(message) function it defines. Optional, WKWebView only. */
    const char          *isolated_script;
    Ca_WebViewEventFn    on_event;       /* optional                                         */
    Ca_WebViewNavigateFn on_navigate;    /* optional; null allows every navigation           */
    void                *user_data;      /* passed to every callback                         */
    bool                 transparent;    /* let the page background show Causality through   */
    bool                 devtools;       /* enable the inspector (context menu)              */
    const char          *id, *style;
} Ca_WebViewDesc;

/* Reports whether this platform build embeds a native web view. When false,
 * ca_webview returns NULL and every other function is a no-op. */
CA_API bool ca_webview_supported(void);

/*
 * Create a web view in the current UI tree. A retained node keeps its page
 * across rebuilds; only the callbacks are refreshed, so rebuilding does not
 * navigate. Use the load functions to change the page.
 *
 * desc     Initial content, behaviour and callbacks.
 * Returns  The view, or NULL when unsupported, out of memory, or the native
 *          engine failed to start.
 */
CA_API Ca_WebView *ca_webview(const Ca_WebViewDesc *desc);

/* Forget the camera, microphone and notification access the user has granted to
 * sites, so each is asked again. Grants are remembered on WKWebView; elsewhere the
 * engine owns them and this does nothing. */
CA_API void ca_webview_forget_permissions(void);

/* Close a script-opened page that will not be shown. NULL is ignored. */
CA_API void ca_webview_popup_discard(Ca_WebViewPopup *popup);

/* Replace the event, navigation and user data callbacks on an existing view. */
CA_API void ca_webview_set_callbacks(Ca_WebView *view, Ca_WebViewEventFn on_event,
                                     Ca_WebViewNavigateFn on_navigate, void *user_data);

/* Navigate to an absolute URL. Returns false when url is NULL or malformed. */
CA_API bool ca_webview_load_url(Ca_WebView *view, const char *url);

/* Load an HTML document. base_url may be NULL. Returns false on a NULL html. */
CA_API bool ca_webview_load_html(Ca_WebView *view, const char *html, const char *base_url);

/* Reload the current page, stop a load in progress, or move through history. */
CA_API void ca_webview_reload(Ca_WebView *view);
CA_API void ca_webview_stop(Ca_WebView *view);
CA_API void ca_webview_go_back(Ca_WebView *view);
CA_API void ca_webview_go_forward(Ca_WebView *view);

/* Current state as of the last delivered event. NULL view reads as empty/false.
 * Returned strings stay valid until the next event or the view's destruction. */
CA_API const char *ca_webview_url(const Ca_WebView *view);
CA_API const char *ca_webview_title(const Ca_WebView *view);
CA_API double      ca_webview_progress(const Ca_WebView *view);
CA_API bool        ca_webview_is_loading(const Ca_WebView *view);
CA_API bool        ca_webview_can_go_back(const Ca_WebView *view);
CA_API bool        ca_webview_can_go_forward(const Ca_WebView *view);

/*
 * Run JavaScript in the page's main frame.
 *
 * script     Source text.
 * on_result  Optional completion; see Ca_WebViewEvalFn.
 * Returns    false when the script could not be submitted.
 */
CA_API bool ca_webview_eval(Ca_WebView *view, const char *script,
                            Ca_WebViewEvalFn on_result, void *user_data);

/* Deliver message to the page as a "causality" CustomEvent on window. */
CA_API bool ca_webview_post_message(Ca_WebView *view, const char *message);

/* Call causalityReceive(message) in the isolated script's world. Returns false
 * when it could not be submitted or the engine has no isolated script support. */
CA_API bool ca_webview_post_isolated_message(Ca_WebView *view, const char *message);

/*
 * Serialize the page's back and forward history for ca_webview_restore_state.
 *
 * buffer    Receives the state when capacity is large enough; may be NULL.
 * capacity  Size of buffer in bytes.
 * Returns   The state's size in bytes, or 0 when the engine cannot provide it.
 */
CA_API size_t ca_webview_save_state(const Ca_WebView *view, void *buffer, size_t capacity);

/* Restore saved history and load its current entry. Returns false, leaving the view
 * to be loaded normally, when the state is unusable or unsupported (WKWebView only). */
CA_API bool ca_webview_restore_state(Ca_WebView *view, const void *state, size_t size);

/* Tell the page that the user activated one of its notifications. */
CA_API void ca_webview_notification_clicked(Ca_WebView *view, uint64_t id);

/* Reports whether floating Causality surfaces show through web views and take their
 * pointer input (WKWebView on macOS). Elsewhere web views cover them. */
CA_API bool ca_webview_supports_floating(void);

/* Page zoom factor; clamped to [0.25, 5]. */
CA_API void ca_webview_set_zoom(Ca_WebView *view, double factor);

/* Give or take keyboard focus. Focus returns to Causality automatically when
 * the user presses the pointer on any other part of the window. */
CA_API void ca_webview_focus(Ca_WebView *view);
CA_API void ca_webview_blur(Ca_WebView *view);
CA_API bool ca_webview_has_focus(const Ca_WebView *view);

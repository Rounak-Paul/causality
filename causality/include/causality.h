// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "causality_config.h"
#include "ca_api.h"
#include "ca_array.h"
#include "ca_icons.h"
#include "ca_reactive.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAUSALITY_VERSION_MAJOR 0
#define CAUSALITY_VERSION_MINOR 1
#define CAUSALITY_VERSION_PATCH 0

/* Reserved windows are owned by Causality internals (e.g. popup manager).
   The current popup service uses one reserved logical index. */
#define CA_RESERVED_POPUP_WINDOWS 1

/* ---- Opaque handles ---- */

typedef struct Ca_Instance Ca_Instance;
typedef struct Ca_Window   Ca_Window;
typedef struct Ca_Thread   Ca_Thread;
typedef struct Ca_Mutex    Ca_Mutex;
typedef struct Ca_CondVar  Ca_CondVar;

/** Optional host profiler bridge invoked around Causality frame phases. */
typedef struct Ca_ProfileHooks {
    void (*begin)(void *user_data, const char *name);
    void (*end)(void *user_data, const char *name);
    void *user_data;
} Ca_ProfileHooks;

/** Raw CPU and presentation timings for one completed instance tick. */
typedef struct Ca_FrameTiming {
    uint64_t frame_index;
    double interval_ms;  /**< Complete ca_instance_tick duration. */
    double events_ms;
    double popups_ms;
    double reactive_ms;
    double frame_effects_ms;
    double ui_ms;
    double renderer_ms;
    double viewport_fence_ms;
    double viewport_record_ms;
    double viewport_submit_ms;
    double swapchain_fence_ms;
    double swapchain_acquire_ms;
    double swapchain_record_ms;
    double swapchain_submit_ms;
    double present_ms;
} Ca_FrameTiming;

/** Receives one immutable timing sample after each completed instance tick. */
typedef void (*Ca_FrameTimingFn)(void *user_data, const Ca_FrameTiming *timing);

/* ---- Widget handles ---- */

typedef struct Ca_Label     Ca_Label;
typedef struct Ca_Button    Ca_Button;
typedef struct Ca_TextInput Ca_TextInput;
typedef struct Ca_Splitter  Ca_Splitter;
typedef struct Ca_Image     Ca_Image;
typedef struct Ca_Node      Ca_Div;
typedef struct Ca_Stylesheet Ca_Stylesheet;

/* Component widget handles — defined in ca_components.h */
typedef struct Ca_Checkbox  Ca_Checkbox;
typedef struct Ca_Radio     Ca_Radio;
typedef struct Ca_Slider    Ca_Slider;
typedef struct Ca_Toggle    Ca_Toggle;
typedef struct Ca_Progress  Ca_Progress;
typedef struct Ca_Select    Ca_Select;
typedef struct Ca_TabBar    Ca_TabBar;
typedef struct Ca_TreeNode  Ca_TreeNode;
typedef struct Ca_Table     Ca_Table;
typedef struct Ca_Tooltip   Ca_Tooltip;
typedef struct Ca_CtxMenu   Ca_CtxMenu;
typedef struct Ca_Modal     Ca_Modal;
typedef struct Ca_MenuBar   Ca_MenuBar;
typedef struct Ca_ColorPicker Ca_ColorPicker;
/* Menu descriptor types — defined fully in ca_components.h (included below). */
typedef struct Ca_MenuItemDesc Ca_MenuItemDesc;
typedef struct Ca_MenuDesc     Ca_MenuDesc;

/* ============================================================
   INSTANCE
   ============================================================ */

typedef struct Ca_InstanceDesc {
    const char *app_name;
    bool        prefer_dedicated_gpu;
    /* Font — leave NULL to use the built-in Roboto Mono Nerd Font text layer
       plus Symbols Nerd Font icon layer.
       Set font_path to override text with a custom .ttf or .otf file.
       The bundled Symbols icon layer remains active for CA_ICON_* glyphs
       even when the regular/bold text faces are overridden. */
    const char *font_path;       /* path to regular .ttf or .otf, or NULL for embedded */
    const char *bold_font_path;  /* path to bold .ttf or .otf, or NULL for embedded bold */
    /* Default UI scale inherited by every window created on this instance.
       0.0 / 1.0 both mean no scaling.  Clamped to [0.25, 4.0] at init. */
    float       default_ui_scale;
    /* Disables vsync for every swapchain created on this instance. false
       (default, including a zero-initialized {0} desc — the idiom used
       throughout this codebase) = VK_PRESENT_MODE_FIFO_KHR, paced by the
       display compositor, no tearing, matches prior behaviour exactly.
       true = the fastest present mode the surface supports without vsync
       (VK_PRESENT_MODE_MAILBOX_KHR if available, else
       VK_PRESENT_MODE_IMMEDIATE_KHR, else falls back to FIFO if neither
       is supported). Named negatively so `{0}` never silently changes
       existing callers' presentation behaviour. */
    bool        disable_vsync;
    /* Directory for the on-disk compiled-shader cache (see
       ca_shader_compile in <ca_gpu.h>). NULL or "" (including a
       zero-initialized {0} desc) disables caching entirely — every
       ca_shader_compile call behaves exactly as before this field
       existed, compiling via shaderc on every call.
       When set, ca_instance_create creates the directory (mkdir -p) if
       it does not already exist. Read and write access are checked
       independently and neither failing ever fails instance creation:
         - Unreadable/uncreatable (no permission, read-only filesystem
           above it, sandboxed environment): caching is fully disabled,
           identical to passing NULL.
         - Readable but not writable (e.g. a cache directory pre-seeded
           read-only by an installer, or a read-only bind mount): cache
           lookups still serve hits from whatever is already there;
           ca_shader_compile simply never persists new entries. This is
           the supported path for an app that cannot write at its own
           install location — ship a warm cache alongside the binary and
           point shader_cache_dir at it.
       Callers that cannot guarantee write access to any path may pass
       one unconditionally and rely on this fallback instead of probing
       first.
       The directory is safe to share between multiple instances or
       processes using the same Causality build: cache files are keyed
       by shader source content and written via a temp-file-then-rename
       so concurrent writers never observe a torn file. It is NOT safe
       to share across incompatible Causality builds if their shaderc
       invocation changes in a way this library doesn't already version
       internally — that invalidation is handled automatically via the
       cache key, not the directory choice. */
    const char *shader_cache_dir;
} Ca_InstanceDesc;

/*
 * Create a new Causality instance, initialising Vulkan and the font system.
 *
 * desc      Description of the instance to create.
 * Returns   A heap-allocated Ca_Instance, or NULL on failure.
 */
CA_API Ca_Instance *ca_instance_create(const Ca_InstanceDesc *desc);

/* Destroy the instance and release all associated GPU and CPU resources. */
CA_API void         ca_instance_destroy(Ca_Instance *instance);

/* Sets a custom allocator for all Causality internal heap allocations.
   Must be called before ca_instance_create().  Pass NULL for any function
   to keep the current binding (defaults to the standard-library equivalents). */
CA_API void ca_set_allocator(Ca_MallocFn mal, Ca_CallocFn cal,
                              Ca_ReallocFn ral, Ca_FreeFn fre);

/* Pumps the event loop: processes window events, updates UI, renders one frame.
   Returns false when all windows have been closed or the graphics device has failed. */
CA_API bool         ca_instance_tick(Ca_Instance *instance);

/* Advance one frame without waiting for native input, for a host-driven loop.
   Call on the UI thread. Returns false on the same conditions as tick. */
CA_API bool         ca_instance_step(Ca_Instance *instance);

/** Whether an unrecoverable graphics failure terminated this instance's frame pump. */
CA_API bool         ca_instance_renderer_failed(const Ca_Instance *instance);

/**
 * Installs optional profiler callbacks for frame-phase instrumentation.
 *
 * instance Instance to instrument.
 * hooks    Callback pair to install, or NULL to remove the current hooks.
 */
CA_API void ca_instance_set_profile_hooks(Ca_Instance *instance,
                                          const Ca_ProfileHooks *hooks);

/**
 * Installs or clears the raw per-frame timing callback.
 *
 * @param instance Instance to instrument.
 * @param callback Callback invoked after each completed tick, or NULL to clear.
 * @param user_data Opaque pointer passed to callback.
 */
CA_API void ca_instance_set_frame_timing_callback(Ca_Instance *instance,
                                                   Ca_FrameTimingFn callback,
                                                   void *user_data);

/* Wake the event loop from another thread (e.g. after posting async data). */
CA_API void         ca_instance_wake(void);

/*
 * Number of monospace cells a codepoint occupies, following the wcwidth(3)
 * conventions of modern terminal emulators (Unicode East_Asian_Width and
 * General_Category tables compiled in from the UCD).
 *
 * cp       Unicode codepoint.
 * Returns  0 for combining marks, format and control characters (zero-width
 *          joiner, variation selectors, ...), 2 for East Asian wide/fullwidth
 *          characters and emoji with default emoji presentation, else 1.
 */
CA_API int          ca_codepoint_cell_width(uint32_t cp);

/**
 * Request an event-loop frame after a minimum delay.
 *
 * Repeated requests keep the earliest deadline. This function must be called
 * from the UI thread.
 *
 * @param instance Instance whose event loop should wake.
 * @param delay_seconds Non-negative delay in seconds.
 */
CA_API void ca_instance_request_frame_after(Ca_Instance *instance,
                                             double delay_seconds);

/* Enable or disable continuous rendering mode for ca_instance_tick.
   When true, tick polls events each frame. When false (default), tick may
   wait until an event, wake or frame deadline. Step always polls. */
CA_API void         ca_instance_set_continuous(Ca_Instance *instance, bool continuous);

/* ============================================================
   WINDOW
   ============================================================ */

typedef struct Ca_WindowDesc {
    const char *title;
    int         width;
    int         height;
    /* Optional callback invoked just before the window's resources are freed.
       Use to null out any widget pointers the caller holds into this window. */
    void      (*on_close)(Ca_Window *window, void *user_data);
    void       *on_close_data;
    /* Optional veto invoked when the window is asked to close (close button,
       ca_window_close). Return false to keep the window open. */
    bool      (*on_close_request)(Ca_Window *window, void *user_data);
    /* Use the operating system's window frame (title bar, border, resize
       handles) instead of the borderless window whose chrome the caller
       draws. Default false. */
    bool        native_frame;
    /* With native_frame: let the user resize the window. */
    bool        resizable;
    /* Cover the primary monitor at its current video mode. Implies
       native_frame; width and height are ignored. */
    bool        fullscreen;
    /* Show the window without taking input focus, e.g. a drag ghost that
       must not steal an in-progress mouse drag from its source window. */
    bool        no_focus;
    /* Align the custom title to the left edge of its drag area. Default centered. */
    bool        title_left_aligned;
    /* Optional notification that the user started (`active`) or stopped
       moving the window by its title bar. */
    void      (*on_title_drag)(Ca_Window *window, bool active, void *user_data);
    void       *on_title_drag_data;
} Ca_WindowDesc;

/*
 * Create a new platform window belonging to the given instance.
 *
 * instance  Owning Ca_Instance.
 * desc      Window title, width, and height.
 * Returns   Newly created Ca_Window, or NULL on failure.
 */
CA_API Ca_Window *ca_window_create(Ca_Instance *instance, const Ca_WindowDesc *desc);

/* Immediately destroy a window and release its swap-chain resources. */
CA_API void       ca_window_destroy(Ca_Window *window);

/* Returns the Ca_Instance that owns this window. */
CA_API Ca_Instance *ca_window_instance(Ca_Window *window);

/* Request the window to close at the end of the current tick.
   Safe to call from button callbacks or any other context.
   The window is fully destroyed by the event loop on the next frame. */
CA_API void       ca_window_close(Ca_Window *window);
/* Immediately destroy every open window of the instance except `keep`.
   Call from the main window's on_close so secondary windows cannot outlive it. */
CA_API void       ca_instance_destroy_other_windows(Ca_Instance *instance, Ca_Window *keep);
/* Restores an iconified window and requests OS input focus. */
CA_API void       ca_window_focus(Ca_Window *window);
/* Maximize the window to fill the screen. */
CA_API void       ca_window_maximize(Ca_Window *window);
/* Restore a maximized window to its previous geometry. */
CA_API void       ca_window_restore(Ca_Window *window);

/* Returns the window's client-area rectangle in screen coordinates (the same
   logical units as cursor positions). All pointers are optional; outputs are
   zero for an invalid window. */
CA_API void       ca_window_get_rect(const Ca_Window *window,
                                     int *x, int *y, int *width, int *height);
/* Cancels an in-progress custom title-bar move until the mouse is released. */
CA_API void       ca_window_cancel_move(Ca_Window *window);
/* Moves the window's client area so its top-left sits at screen (x, y). */
CA_API void       ca_window_set_position(Ca_Window *window, int x, int y);

/*
 * Callback fired when the OS drops files onto any window of an instance.
 *
 * window     Window that received the drop.
 * paths      UTF-8 paths, borrowed only for the duration of the call.
 * count      Number of paths, always > 0.
 * x, y       Drop position in screen coordinates (as ca_window_cursor_screen_position).
 * user_data  Pointer supplied to ca_instance_set_file_drop_handler.
 *
 * Runs on the main thread while events are polled; it must not destroy windows.
 */
typedef void (*Ca_FileDropFn)(Ca_Window *window, const char *const *paths, int count,
                              float x, float y, void *user_data);
/* Install the instance-wide file-drop handler; NULL fn removes it. */
CA_API void       ca_instance_set_file_drop_handler(Ca_Instance *instance, Ca_FileDropFn fn, void *user_data);

/* Reads the cursor from the OS right now, in screen coordinates. Unlike
   event-driven input it needs no window focus, stays consistent while windows
   move, and keeps tracking outside every client area. Returns false for an
   invalid window. */
CA_API bool       ca_window_cursor_screen_position(const Ca_Window *window, float *x, float *y);
/* Reports whether mouse `button` (0 = left, 1 = right, 2 = middle) is held.
   The left button is read from the OS, so it is not cleared when the window
   loses focus mid-drag. */
CA_API bool       ca_window_mouse_button_down(const Ca_Window *window, int button);
/* Reads button's release event this tick in screen coordinates; false without a release. */
CA_API bool       ca_window_mouse_release_position(const Ca_Window *window, int button, float *x, float *y);
/* Reports whether key (a CA_KEY_* value) is currently held in this window. */
CA_API bool       ca_window_key_down(const Ca_Window *window, int key);
/* Reports whether the OS gives this window input focus. */
CA_API bool       ca_window_focused(const Ca_Window *window);
/* Sets whole-window opacity in [0, 1]; platforms without support ignore it. */
CA_API void       ca_window_set_opacity(Ca_Window *window, float opacity);

/* Returns true if the window handle is valid and still open. */
CA_API bool       ca_window_is_open(const Ca_Window *window);

/* Receives a captured window frame as tightly packed RGBA8 rows with a top-left
   origin, or NULL with a zero size when the capture failed. Runs inside the
   render loop and must not destroy the window. */
typedef void (*Ca_WindowCaptureFn)(const uint8_t *rgba, uint32_t width, uint32_t height,
                                   void *user_data);
/* Queues a readback of the window's next composed frame (UI and viewports).
   Returns false for invalid arguments, while a capture is pending, or when the
   surface cannot be read back; otherwise on_done fires exactly once. */
CA_API bool ca_window_capture(Ca_Window *window, Ca_WindowCaptureFn on_done, void *user_data);

/* Background rendering hooks (Ca_BgRenderFn, ca_window_set_bg_render,
   ca_instance_set_bg_render) expose Vulkan types and therefore live in
   <ca_gpu.h> — the native graphics integration header. */

/* Clipboard helpers for text content. Clipboard ownership remains with the
   platform backend; returned text is valid until the next clipboard update. */
/*
 * Write a UTF-8 string to the system clipboard.
 *
 * window  Window whose platform context owns the clipboard.
 * text    Null-terminated UTF-8 string to set.
 */
CA_API void        ca_clipboard_set_text(Ca_Window *window, const char *text);

/*
 * Read the current UTF-8 text from the system clipboard.
 *
 * window  Window whose platform context owns the clipboard.
 * Returns Pointer to the clipboard text, valid until the next clipboard update.
 */
CA_API const char *ca_clipboard_get_text(Ca_Window *window);

/*
 * Text selection
 *
 * Labels inside an element styled `user-select: text` can be selected with the pointer: drag,
 * double click for a word, triple click for a paragraph, Shift+click to extend. The primary
 * modifier with C copies and with A selects the whole element. `user-select: none` excludes a
 * part, and the text of buttons is excluded unless it opts in.
 */

/* Reports whether text is selected, or a drag is selecting it now. */
CA_API bool ca_text_selection_active(const Ca_Window *window);

/* Copies the selected text to the clipboard. Returns false when nothing is selected. */
CA_API bool ca_text_selection_copy(Ca_Window *window);

/* Selects all text of a container that lies in, or is, a `user-select: text` element. */
CA_API void ca_text_selection_select_all(Ca_Div *container);

/* Drops the window's text selection, for use when its content is replaced by other content. */
CA_API void ca_text_selection_clear(Ca_Window *window);

/* Modifier keys held when a mouse button event arrived (ca_window_mouse_mods). */
enum {
    CA_MOD_SHIFT   = 0x0001,
    CA_MOD_CONTROL = 0x0002,
    CA_MOD_ALT     = 0x0004,
    CA_MOD_SUPER   = 0x0008,
};

/*
 * Returns the CA_MOD_* modifiers held at the window's latest mouse button
 * event, so press and drag callbacks can branch on shift/ctrl.
 */
CA_API int ca_window_mouse_mods(const Ca_Window *window);

/*
 * Reports whether the UI owns pointer input or exclusive keyboard input for
 * the current frame. Button focus alone is not exclusive; text editing and a
 * visible modal are. The result is valid after Causality's input pass,
 * including from the window on-frame callback.
 *
 * window        Window to query.
 * out_pointer   Receives true when an interactive UI node owns pointer input.
 * out_keyboard  Receives true when UI owns the keyboard exclusively.
 */
CA_API void ca_window_input_capture(const Ca_Window *window,
                                    bool *out_pointer,
                                    bool *out_keyboard);

/*
 * Returns whether UI consumed a press or repeat for one key this frame.
 * Use this for focused-widget navigation and activation keys that should not
 * leak into gameplay while unrelated keys remain available.
 *
 * window  Window to query after its UI input pass.
 * key     Platform-independent key identifier.
 */
CA_API bool ca_window_key_consumed(const Ca_Window *window, int key);

/*
 * Hands keyboard routing for a window to the application. While enabled,
 * buttons never take native keyboard focus (neither by click nor by Tab),
 * Tab focus navigation is disabled, and Enter/Space never activate a
 * button, so keys the application routes itself cannot also trigger a
 * stale widget. Text inputs stay focusable by click or ca_input_focus()
 * and receive keys while focused; ca_window_input_capture() reports that
 * ownership so the application can stand down. Enabling drops any focus a
 * button currently holds.
 *
 * window   Window to configure.
 * enabled  true to let the application own keyboard routing.
 */
CA_API void ca_window_set_app_keyboard(Ca_Window *window, bool enabled);

/*
 * Drops native keyboard focus from whichever widget holds it, so a focused
 * text input stops receiving keys. Use when the application moves keyboard
 * focus to a surface it routes itself.
 *
 * window  Window whose focus is cleared.
 */
CA_API void ca_window_clear_focus(Ca_Window *window);

/* Return framebuffer pixels per logical window unit for the current display. */
CA_API float      ca_window_get_pixel_ratio(Ca_Window *window);

/* Return the resolved logical height reserved for the system title bar. */
CA_API float      ca_window_get_title_bar_height(Ca_Window *window);

/** Shows or hides the custom title bar; native OS frames are unaffected. */
CA_API void       ca_window_set_title_bar_visible(Ca_Window *window, bool visible);

/**
 * Installs a builder for controls placed before Minimize in the custom title bar.
 * The builder runs with the controls container active. Pass NULL to remove it.
 */
CA_API void ca_window_set_title_bar_controls(Ca_Window *window,
                                             void (*build)(void *), void *user_data);

/** Sets the window canvas color behind both title bar and content (packed RGBA). */
CA_API void ca_window_set_canvas_color(Ca_Window *window, uint32_t color);

/* Instance-wide UI scale — like browser zoom.
   1.0 = 100% (default), 1.5 = 150%, 2.0 = 200%, etc.
   Affects all widget sizes, paddings, gaps, and text rendering.
   Every existing open window is rescaled, and every future window inherits
   the same value.  Clamped to [0.25, 4.0]. */
/*
 * Set the instance-wide UI scale factor.
 *
 * instance  Owning Ca_Instance.
 * scale     New scale factor; clamped to [0.25, 4.0].
 */
CA_API void  ca_instance_set_scale(Ca_Instance *instance, float scale);

/* Returns the current instance-wide UI scale factor. */
CA_API float ca_instance_get_scale(const Ca_Instance *instance);

/* Set the window title displayed in the custom title bar. */
CA_API void ca_window_set_title(Ca_Window *window, const char *title);

/* ============================================================
   POPUP CONTROL (instance-managed message/confirm windows)
   ============================================================ */

typedef enum Ca_PopupButtons {
   CA_POPUP_BUTTONS_OK = 0,
   CA_POPUP_BUTTONS_OK_CANCEL,
   CA_POPUP_BUTTONS_YES_NO,
} Ca_PopupButtons;

typedef enum Ca_PopupResult {
   CA_POPUP_RESULT_NONE = 0,
   CA_POPUP_RESULT_OK,
   CA_POPUP_RESULT_CANCEL,
   CA_POPUP_RESULT_YES,
   CA_POPUP_RESULT_NO,
   CA_POPUP_RESULT_CLOSED,
   CA_POPUP_RESULT_REPLACED,
} Ca_PopupResult;

/*
 * Callback invoked when a popup is dismissed.
 *
 * result     Which button the user pressed (or CLOSED/REPLACED).
 * user_data  Value passed via Ca_PopupDesc.result_data.
 */
typedef void (*Ca_PopupResultFn)(Ca_PopupResult result, void *user_data);

typedef struct Ca_PopupDesc {
   const char       *title;          /* NULL -> "Message" */
   const char       *message;        /* NULL -> "" */
   Ca_PopupButtons   buttons;        /* default: OK */
   bool              replace_active; /* true -> replace current popup */
   bool              queue_if_busy;  /* true -> enqueue when busy */
   Ca_PopupResultFn  on_result;      /* optional callback */
   void             *result_data;
} Ca_PopupDesc;

/*
 * Show a popup using Causality's reserved popup window control.
 *
 * instance  Owning Ca_Instance.
 * desc      Popup title, message, button set, and optional result callback.
 * Returns   false if the request is rejected (busy with no queue), true otherwise.
 */
CA_API bool ca_popup_show(Ca_Instance *instance, const Ca_PopupDesc *desc);

/* Returns true when a popup is currently visible or being displayed. */
CA_API bool ca_popup_is_active(const Ca_Instance *instance);

/* Drop all queued popup requests without closing the currently active popup. */
CA_API void ca_popup_clear_queue(Ca_Instance *instance);

/* ============================================================
   STATUS BAR (system-managed bottom strip)
   ============================================================

   Causality reserves a horizontal strip at the bottom of the window for
   a status bar. It is laid out automatically as a sibling of the user's
   content_root, so user code never has to subtract the bar's height
   from manual layout calculations — just fill content_root and the
   status bar lives below it.

   The builder runs every time the bar is invalidated. Inside the builder
   the widget context is already inside the system-managed status bar
   node, so the user just emits children (no outer ca_div_begin/_end
   needed).

   Pass fn = NULL to hide the bar. Setting height = 0 also hides it.
   Height is specified in logical UI units and is scaled by window UI scale. */
/*
 * Builder callback invoked each time the status bar needs to be rebuilt.
 *
 * window     Window that owns the status bar.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_StatusBarFn)(Ca_Window *window, void *user_data);

/*
 * Attach a status-bar builder to a window.
 *
 * window     Target window.
 * fn         Builder function; pass NULL to hide the bar.
 * user_data  Passed to fn on each rebuild.
 * height     Bar height in logical UI units (0 also hides the bar).
 */
CA_API void ca_window_set_status_bar(Ca_Window      *window,
                                     Ca_StatusBarFn  fn,
                                     void           *user_data,
                                     float           height);

/* Force a status-bar rebuild on the next frame (e.g. when the data the
   builder reads has changed). Equivalent to invalidating the bar's
   internal effect. */
CA_API void ca_window_invalidate_status_bar(Ca_Window *window);

/* ============================================================
   EVENTS
   ============================================================ */

#define CA_RELEASE 0
#define CA_PRESS   1
#define CA_REPEAT  2

/* Causality key identifiers reported in Ca_Event.key.key and accepted by
   ca_input_key_pressed(). Backends map native keys to these values. */
typedef enum Ca_Key {
    CA_KEY_UNKNOWN        = -1,

    /* Printable */
    CA_KEY_SPACE          = 32,
    CA_KEY_APOSTROPHE     = 39,
    CA_KEY_COMMA          = 44,
    CA_KEY_MINUS          = 45,
    CA_KEY_PERIOD         = 46,
    CA_KEY_SLASH          = 47,
    CA_KEY_0              = 48,
    CA_KEY_1              = 49,
    CA_KEY_2              = 50,
    CA_KEY_3              = 51,
    CA_KEY_4              = 52,
    CA_KEY_5              = 53,
    CA_KEY_6              = 54,
    CA_KEY_7              = 55,
    CA_KEY_8              = 56,
    CA_KEY_9              = 57,
    CA_KEY_SEMICOLON      = 59,
    CA_KEY_EQUAL          = 61,
    CA_KEY_A              = 65,
    CA_KEY_B              = 66,
    CA_KEY_C              = 67,
    CA_KEY_D              = 68,
    CA_KEY_E              = 69,
    CA_KEY_F              = 70,
    CA_KEY_G              = 71,
    CA_KEY_H              = 72,
    CA_KEY_I              = 73,
    CA_KEY_J              = 74,
    CA_KEY_K              = 75,
    CA_KEY_L              = 76,
    CA_KEY_M              = 77,
    CA_KEY_N              = 78,
    CA_KEY_O              = 79,
    CA_KEY_P              = 80,
    CA_KEY_Q              = 81,
    CA_KEY_R              = 82,
    CA_KEY_S              = 83,
    CA_KEY_T              = 84,
    CA_KEY_U              = 85,
    CA_KEY_V              = 86,
    CA_KEY_W              = 87,
    CA_KEY_X              = 88,
    CA_KEY_Y              = 89,
    CA_KEY_Z              = 90,
    CA_KEY_LEFT_BRACKET   = 91,
    CA_KEY_BACKSLASH      = 92,
    CA_KEY_RIGHT_BRACKET  = 93,
    CA_KEY_GRAVE_ACCENT   = 96,

    /* Function */
    CA_KEY_ESCAPE         = 256,
    CA_KEY_ENTER          = 257,
    CA_KEY_TAB            = 258,
    CA_KEY_BACKSPACE      = 259,
    CA_KEY_INSERT         = 260,
    CA_KEY_DELETE         = 261,
    CA_KEY_RIGHT          = 262,
    CA_KEY_LEFT           = 263,
    CA_KEY_DOWN           = 264,
    CA_KEY_UP             = 265,
    CA_KEY_PAGE_UP        = 266,
    CA_KEY_PAGE_DOWN      = 267,
    CA_KEY_HOME           = 268,
    CA_KEY_END            = 269,
    CA_KEY_CAPS_LOCK      = 280,
    CA_KEY_SCROLL_LOCK    = 281,
    CA_KEY_NUM_LOCK       = 282,
    CA_KEY_PRINT_SCREEN   = 283,
    CA_KEY_PAUSE          = 284,
    CA_KEY_F1             = 290,
    CA_KEY_F2             = 291,
    CA_KEY_F3             = 292,
    CA_KEY_F4             = 293,
    CA_KEY_F5             = 294,
    CA_KEY_F6             = 295,
    CA_KEY_F7             = 296,
    CA_KEY_F8             = 297,
    CA_KEY_F9             = 298,
    CA_KEY_F10            = 299,
    CA_KEY_F11            = 300,
    CA_KEY_F12            = 301,

    /* Keypad */
    CA_KEY_KP_0           = 320,
    CA_KEY_KP_1           = 321,
    CA_KEY_KP_2           = 322,
    CA_KEY_KP_3           = 323,
    CA_KEY_KP_4           = 324,
    CA_KEY_KP_5           = 325,
    CA_KEY_KP_6           = 326,
    CA_KEY_KP_7           = 327,
    CA_KEY_KP_8           = 328,
    CA_KEY_KP_9           = 329,
    CA_KEY_KP_DECIMAL     = 330,
    CA_KEY_KP_DIVIDE      = 331,
    CA_KEY_KP_MULTIPLY    = 332,
    CA_KEY_KP_SUBTRACT    = 333,
    CA_KEY_KP_ADD         = 334,
    CA_KEY_KP_ENTER       = 335,
    CA_KEY_KP_EQUAL       = 336,

    /* Modifiers */
    CA_KEY_LEFT_SHIFT     = 340,
    CA_KEY_LEFT_CONTROL   = 341,
    CA_KEY_LEFT_ALT       = 342,
    CA_KEY_LEFT_SUPER     = 343,
    CA_KEY_RIGHT_SHIFT    = 344,
    CA_KEY_RIGHT_CONTROL  = 345,
    CA_KEY_RIGHT_ALT      = 346,
    CA_KEY_RIGHT_SUPER    = 347,
    CA_KEY_MENU           = 348
} Ca_Key;

typedef enum Ca_EventType {
    CA_EVENT_NONE = 0,
    CA_EVENT_WINDOW_CLOSE,
    CA_EVENT_WINDOW_RESIZE,
    CA_EVENT_KEY,
    CA_EVENT_CHAR,
    CA_EVENT_MOUSE_BUTTON,
    CA_EVENT_MOUSE_MOVE,
    CA_EVENT_MOUSE_SCROLL,
    CA_EVENT_TYPE_COUNT
} Ca_EventType;

typedef struct Ca_Event {
    Ca_EventType  type;
    Ca_Window    *window;
    union {
        struct { int width, height; }               resize;
        struct { int key, scancode, action, mods; } key;
        struct { uint32_t codepoint; }              character;
        struct { int button, action, mods; }        mouse_button;
        struct { double x, y; }                     mouse_pos;
        struct { double dx, dy; }                   mouse_scroll;
    };
} Ca_Event;

/*
 * Callback invoked when an event of the registered type is dispatched.
 *
 * event      The incoming event (valid only for the duration of the call).
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_EventFn)(const Ca_Event *event, void *user_data);

/*
 * Register a handler for a specific event type on an instance.
 *
 * instance   Owning Ca_Instance.
 * type       The event type to listen for.
 * fn         Handler function (NULL to clear).
 * user_data  Passed to fn on each event.
 */
CA_API void ca_event_set_handler(Ca_Instance *instance, Ca_EventType type,
                                 Ca_EventFn fn, void *user_data);

/* ============================================================
   THREADS
   ============================================================ */

/*
 * Thread entry-point function.
 *
 * user_data  Caller-supplied context pointer passed to ca_thread_create.
 * Returns    Arbitrary pointer value (retrievable after ca_thread_join).
 */
typedef void *(*Ca_ThreadFn)(void *user_data);

/*
 * Spawn a new platform thread running fn.
 *
 * fn         Thread entry point.
 * user_data  Passed to fn.
 * Returns    Newly created Ca_Thread handle.
 */
CA_API Ca_Thread *ca_thread_create(Ca_ThreadFn fn, void *user_data);

/* Block until the thread exits, then free the handle. */
CA_API void       ca_thread_join(Ca_Thread *thread);

/* Detach the thread so it runs independently; the handle is freed immediately. */
CA_API void       ca_thread_detach(Ca_Thread *thread);

/* Allocate and return a new, unlocked mutex. */
CA_API Ca_Mutex  *ca_mutex_create(void);

/* Destroy a mutex and release its resources. */
CA_API void       ca_mutex_destroy(Ca_Mutex *mutex);

/* Acquire the mutex, blocking until it is available. */
CA_API void       ca_mutex_lock(Ca_Mutex *mutex);

/* Release a previously acquired mutex. */
CA_API void       ca_mutex_unlock(Ca_Mutex *mutex);

/* Attempt to acquire the mutex without blocking; returns true if acquired. */
CA_API bool       ca_mutex_trylock(Ca_Mutex *mutex);

/* Allocate and return a new condition variable. */
CA_API Ca_CondVar *ca_condvar_create(void);

/* Destroy a condition variable and release its resources. */
CA_API void        ca_condvar_destroy(Ca_CondVar *cv);

/*
 * Atomically release the mutex and wait on the condition variable.
 *
 * cv     Condition variable to wait on.
 * mutex  Mutex to release; re-acquired before returning.
 */
CA_API void        ca_condvar_wait(Ca_CondVar *cv, Ca_Mutex *mutex);

/* Wake one thread waiting on the condition variable. */
CA_API void        ca_condvar_signal(Ca_CondVar *cv);

/* Wake all threads waiting on the condition variable. */
CA_API void        ca_condvar_broadcast(Ca_CondVar *cv);

/* ============================================================
   UI — COLOUR HELPER
   ============================================================ */

/* Pack normalised RGBA [0,1] floats into a uint32 (R in high byte). */
#define ca_color(r, g, b, a)                              \
    (  ((uint32_t)((float)(r) * 255.0f) << 24)            \
     | ((uint32_t)((float)(g) * 255.0f) << 16)            \
     | ((uint32_t)((float)(b) * 255.0f) <<  8)            \
     |  (uint32_t)((float)(a) * 255.0f)          )

/* ============================================================
   UI — WIDGETS
   ============================================================ */

/*
 * Callback fired when a button is clicked.
 *
 * button     The button that was clicked.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_ClickFn)(Ca_Button *button, void *user_data);

/*
 * Callback fired whenever a text input's content changes.
 *
 * input      The text input that changed.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_ChangeFn)(Ca_TextInput *input, void *user_data);

/* Drag interaction callback.
   'dx' and 'dy' are the delta from the drag start point. */
typedef struct Ca_DragEvent {
    Ca_Window *window;
    int        button;        /* 0 = left, 1 = right */
    float      x, y;           /* current mouse position */
    float      start_x, start_y; /* where mouse was when drag began */
    float      dx, dy;         /* x - start_x, y - start_y */
    /* Mouse position in the receiving node's local coordinate space
       (origin = node's top-left, before content padding).  Useful for
       widgets like a text editor that need to convert a click to a
       (row, column) without looking up the node geometry. */
    float      local_x, local_y;
    float      node_w, node_h;
} Ca_DragEvent;

/*
 * Callback fired on drag-start, drag-move, or drag-end of a div.
 *
 * event      Drag state including position, delta, and node-local coordinates.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_DragFn)(const Ca_DragEvent *event, void *user_data);

/*
 * Callback fired when the scroll wheel or trackpad scrolls over a div.
 *
 * dx         Horizontal scroll delta in platform wheel units.
 * dy         Vertical scroll delta in platform wheel units.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_ScrollFn)(double dx, double dy, void *user_data);

/* Layout direction constants */
#define CA_HORIZONTAL 0
#define CA_VERTICAL   1

/* ============================================================
   UI — DECLARATIVE BUILDER (HTML-like)
   ============================================================

   Every element can nest children, just like HTML.
   An implicit parent stack tracks hierarchy automatically.

       ca_ui_begin(window, &(Ca_DivDesc){ .direction = CA_VERTICAL });

         ca_h1(&(Ca_TextDesc){ .text = "My App", .color = WHITE });

         ca_btn_begin(&(Ca_BtnDesc){ .on_click = handler, .background = BLUE });
           ca_text(&(Ca_TextDesc){ .text = "Click me" });
         ca_btn_end();

         ca_list_begin(NULL);
           ca_li_begin(NULL);
             ca_text(&(Ca_TextDesc){ .text = "Item 1" });
           ca_li_end();
         ca_list_end();

         ca_hr(NULL);
         ca_spacer(&(Ca_SpacerDesc){ .height = 16 });

       ca_ui_end();

   Components are plain functions:

       void sidebar(void) {
           ca_div_begin(&(Ca_DivDesc){ .width = 240 });
             ca_text(&(Ca_TextDesc){ .text = "Nav" });
           ca_div_end();
       }
   ============================================================ */

/* ---- Descriptors ---- */

/* Positioning mode constants */
#define CA_POSITION_RELATIVE 0
#define CA_POSITION_ABSOLUTE 1
#define CA_POSITION_FIXED    2

/* <div> — generic layout container. */
typedef struct Ca_DivDesc {
   float    width, height;        /* 0 = auto; use CSS flex-grow to fill   */
    float    padding[4];           /* top, right, bottom, left              */
    float    gap;                  /* space between children                */
    int      direction;            /* CA_HORIZONTAL (0) or CA_VERTICAL (1)  */
    uint32_t background;           /* ca_color(r,g,b,a)                     */
    float    corner_radius;
    const char *id;                /* CSS id  (without #)                   */
    const char *style;             /* space-separated CSS class names       */
    Ca_Stylesheet *stylesheet;     /* scoped stylesheet inherited by subtree */
    /* Positioning — default 0 (relative, participates in flex flow). */
    int      position;             /* CA_POSITION_RELATIVE / ABSOLUTE / FIXED */
    float    pos_x, pos_y;         /* coordinates when position != RELATIVE  */
    /* Drag interaction callbacks */
    Ca_DragFn on_drag_start;       /* called when drag begins               */
    Ca_DragFn on_drag;             /* called every frame during drag         */
    Ca_DragFn on_drag_end;         /* called when mouse released             */
    void     *drag_data;           /* user_data passed to drag callbacks     */
    bool      drag_preview;        /* snapshot follows pointer during transfer/reorder drags */
    unsigned  drag_buttons;        /* bit 0 = left, bit 1 = right; zero defaults to left. Right drag starts after 4px and suppresses the release context menu. */
    /* Border */
    float    border_width;         /* border thickness in px (0 = none)     */
    uint32_t border_color;         /* ca_color(r,g,b,a)                     */
    /* Optional outer glow; radius in logical pixels, color alpha controls strength. */
    float    glow_radius;
    uint32_t glow_color;
    /* Box shadow */
    float    shadow_offset_x;      /* shadow X offset in px                 */
    float    shadow_offset_y;      /* shadow Y offset in px                 */
    float    shadow_blur;          /* shadow blur radius in px              */
    uint32_t shadow_color;         /* ca_color(r,g,b,a)                     */
    /* Z-index */
    int      z_index;              /* draw order (higher = on top)          */
    /* Scroll interaction callback */
    Ca_ScrollFn on_scroll;         /* called when scroll wheel moves over div */
    void       *scroll_data;       /* user_data passed to on_scroll          */
    /* Visibility / interactivity */
    bool     hidden;               /* display: none — removed from layout   */
    bool     disabled;             /* non-interactive, visually dimmed       */
    bool     no_hover;             /* invisible to hover hit-testing; children
                                      still participate normally               */
    bool     clip_content;         /* clip descendants to the content box       */
    bool     floating;             /* a panel above other content: native web views
                                      are cut away beneath its background (macOS) */
    bool     scroll_through;       /* with floating: the wheel over the panel scrolls
                                      the web page beneath it */
    /* 2D transform — visual only, applied about the pivot at paint time.
       Layout is unaffected (the node keeps its axis-aligned box for sizing),
       transforms compose down the subtree, and hit-testing is inverted to
       match, so a rotated button is clickable where it is drawn.

       Stored relative to the identity so a zero-initialized Ca_DivDesc means
       "no transform": scale is an offset from 1 and pivot an offset from the
       node's center. Prefer ca_div_set_transform(), which takes absolute
       values and does the conversion. */
    float    rotation;             /* degrees clockwise (0 = none)          */
    float    scale_bias_x, scale_bias_y;  /* actual scale minus 1           */
    float    pivot_off_x, pivot_off_y;    /* normalized pivot minus 0.5     */
    /* Inline formatting: when true, this div's direct children are laid
       out as an inline flow instead of flexbox — text-bearing leaf
       children (ca_text labels) and other inline-flagged div children
       are packed word-by-word onto shared lines that wrap at the
       container's width, the way mixed <b>/<a>/plain-text content wraps
       inside a paragraph in HTML. Non-text, non-inline children (e.g. a
       fixed-size image) are treated as a single unbreakable inline box
       on the line. direction/gap/align_items/justify_content are
       ignored for a div with inline_flow set — line-breaking and
       per-line baseline alignment replace them. Default false (0 in a
       zero-initialized {0} desc) preserves every existing caller's
       flexbox behaviour unchanged. */
    bool     inline_flow;
    /* Raw CSS declaration text, i.e. an HTML style="..." attribute's
       value verbatim (e.g. "padding:6px;color:red") — no selector, no
       braces. Applied AFTER `style`'s class-based cascade, so it wins
       per real CSS precedence (inline beats any selector). NULL (the
       zero-initialized default) applies nothing extra, identical to
       every existing caller's behaviour. Parsed fresh on every
       ca_div_begin call (not cached the way class-based rules are —
       see ca_css_apply_inline's own doc comment for why), so prefer a
       stable string (e.g. one already owned by the caller's parsed
       document) over rebuilding it every frame if avoidable, though
       correctness does not depend on that. */
    const char *inline_style;
} Ca_DivDesc;

/* <p> / text — leaf text element. */
typedef struct Ca_TextDesc {
    const char *text;
    float       width, height;     /* 0 = auto                              */
    uint32_t    color;             /* text foreground colour                */
    bool        wrap;              /* true = multi-line text wrapping       */
    const char *id;                /* CSS id  (without #)                   */
    const char *style;             /* space-separated CSS class names       */
    bool        hidden;            /* display: none — removed from layout   */
    /* Raw CSS declaration text — see Ca_DivDesc.inline_style for the
       full contract (identical here). */
    const char *inline_style;
    /* Colour of text-decoration lines (RRGGBBAA). Like `color`, a non-zero
       value overrides CSS text-decoration-color; 0 keeps the CSS value, or
       the text colour when CSS sets none. */
    uint32_t    decoration_color;
} Ca_TextDesc;

/* <button> — clickable nestable element. Use ca_btn_begin / ca_btn_end and
   nest children (text, icons, etc.) inside. */
typedef struct Ca_BtnDesc {
    const char *text;              /* optional inline label                  */
    float       width, height;     /* 0 = auto (72x24)                     */
    float       padding[4];        /* inner padding (for nested content)    */
    float       gap;               /* gap between nested children           */
    int         direction;         /* layout direction for nested children  */
    uint32_t    background;
    uint32_t    text_color;
    float       corner_radius;
    Ca_ClickFn  on_click;          /* NULL = no callback                    */
    void       *click_data;
    const char *id;                /* CSS id  (without #)                   */
    const char *style;             /* space-separated CSS class names       */
    bool        hidden;            /* display: none — removed from layout   */
    bool        disabled;          /* non-interactive, visually dimmed       */
    bool        skip_keyboard_focus; /* exclude from Tab focus and key activation */
    bool        no_hover;          /* transparent to hover/input-capture detection */
    /* Raw CSS declaration text — see Ca_DivDesc.inline_style for the
       full contract (identical here). */
    const char *inline_style;
} Ca_BtnDesc;

/* <hr> — horizontal rule / separator. */
typedef struct Ca_HrDesc {
    float    thickness;            /* default 1                             */
    uint32_t color;                /* 0 = --ca-bg-surface (via CSS)         */
    const char *id;                /* CSS id  (without #)                   */
    const char *style;             /* space-separated CSS class names       */
} Ca_HrDesc;

/* spacer — invisible spacing element. */
typedef struct Ca_SpacerDesc {
    float width, height;
    const char *id;                /* CSS id  (without #)                   */
    const char *style;             /* space-separated CSS class names       */
} Ca_SpacerDesc;

typedef enum Ca_InputMode {
    CA_INPUT_TEXT = 0,
    CA_INPUT_FLOAT,
    CA_INPUT_INT,
    CA_INPUT_UINT,
    /* Edits exactly like CA_INPUT_TEXT (any character accepted, no
       numeric filtering/clamping) but each character renders as a mask
       glyph by default. ca_input_text() still returns the
       real, unmasked value — only the painted glyphs and the cursor's
       horizontal position are computed from the displayed string, so the
       caret tracks the rendered glyphs. */
    CA_INPUT_PASSWORD,
} Ca_InputMode;

/* <input> — single-line text or draggable numeric input field. */
typedef struct Ca_InputDesc {
    bool multiline;               /* wrapped text area; Enter inserts a newline unless on_submit is set */
    size_t max_length;            /* UTF-8 byte limit; zero uses buffer capacity */
    const char *text;              /* initial text (NULL = empty)            */
    const char *placeholder;       /* placeholder text (greyed out)          */
    float       width, height;     /* 0 = auto                              */
    uint32_t    text_color;        /* foreground colour                      */
    uint32_t    background;
    float       corner_radius;
    float       padding[4];
    Ca_ChangeFn on_change;         /* called on every edit                   */
    void       *change_data;
    /* Called once per Enter press after the frame's keys are processed, so it may
       replace the text. When set, Enter submits and Shift+Enter inserts a newline
       in a multiline input. NULL keeps Enter's default behavior. */
    Ca_ChangeFn on_submit;
    void       *submit_data;
    Ca_InputMode input_mode;       /* text or validated numeric editing      */
    float       drag_speed;        /* numeric units per horizontal pixel     */
    bool        select_on_focus;   /* a click that focuses the field selects all of it */
    const char *id;                /* CSS id  (without #)                    */
    const char *style;             /* space-separated CSS class names        */
    bool        hidden;            /* display: none — removed from layout    */
    bool        disabled;          /* non-interactive, visually dimmed        */
    bool        no_hover;          /* transparent to hover/input-capture detection */
    /* Raw CSS declaration text — see Ca_DivDesc.inline_style for the
       full contract (identical here). */
    const char *inline_style;
} Ca_InputDesc;

/* ---- Tree root ---- */

/*
 * Begin the per-frame UI tree for a window.
 *
 * window     Target window.
 * root_desc  Descriptor for the root div (layout direction, padding, etc.).
 */
CA_API void ca_ui_begin(Ca_Window *window, const Ca_DivDesc *root_desc);

/* Close the UI tree opened by ca_ui_begin. */
CA_API void ca_ui_end(void);

/*
 * Returns the window's content root, the div between the title bar and the
 * status bar. Attach a builder with ca_div_set_builder to drive a window's UI
 * reactively without ca_ui_begin, which makes it safe to populate from any
 * context, including a per-frame callback.
 *
 * window  Target window; NULL or closed windows return NULL.
 */
CA_API Ca_Div *ca_window_content_div(Ca_Window *window);

/*
 * Remove all children from a div and enter it as the current parent.
 *
 * div  Target div to clear and enter; must be paired with ca_div_end().
 */
CA_API void ca_div_clear(Ca_Div *div);

/** Remove div and its subtree; all handles into it become invalid. */
CA_API void ca_div_destroy(Ca_Div *div);

/*
 * Register a reactive builder callback on a div.
 *
 * div        Target div.
 * fn         Builder function; called with the div cleared and entered.
 * user_data  Passed to fn on each rebuild.
 * Returns    The underlying Ca_Effect (owned by the instance).
 */
CA_API Ca_Effect *ca_div_set_builder(Ca_Div *div,
                                     void (*fn)(Ca_Div *div, void *user_data),
                                     void *user_data);

/*
 * Manually trigger a rebuild of the builder registered on this div.
 *
 * div  Div whose builder should be re-run on the next tick.
 */
CA_API void ca_div_invalidate(Ca_Div *div);

/*
 * Enter a div in keyed reconciliation mode.
 *
 * div  Target div; children will be matched/reused by key until ca_div_end().
 */
CA_API void ca_reconcile_begin(Ca_Div *div);

/*
 * Set a one-shot reconciliation key for the next created element.
 *
 * key  Key string that overrides the descriptor id for matching.
 */
CA_API void ca_reconcile_key(const char *key);

/* ---- Container elements (push / pop the parent stack) ---- */

/*
 * Open a new div container and push it onto the parent stack.
 *
 * desc     Descriptor for layout, appearance, and interaction; NULL for defaults.
 * Returns  Handle to the created div.
 */
CA_API Ca_Div *ca_div_begin(const Ca_DivDesc *desc);

/* Pop the current div from the parent stack. */
CA_API void    ca_div_end(void);

/*
 * Open a new button container and push it onto the parent stack.
 *
 * desc     Descriptor for label, appearance, and click callback; NULL for defaults.
 * Returns  Handle to the created button.
 */
CA_API Ca_Button *ca_btn_begin(const Ca_BtnDesc *desc);

/* Pop the current button from the parent stack. */
CA_API void       ca_btn_end(void);

/* Read the most recent click position (in pixels) relative to the
   button's content top-left. Valid only inside an Ca_ClickFn body
   for the same button. Returns true on success, false if the button
   has not been clicked yet or is NULL. */
CA_API bool ca_button_get_click_pos(const Ca_Button *button,
                                    float *out_x, float *out_y);

/* Measure the rendered pixel width of `text` in the window's default
   UI font at `font_size`. Pass `font_size <= 0` to use the font's
   default size. Returns 0 if no font is loaded or the text is empty. */
CA_API float ca_measure_text_px(Ca_Window *window,
                                const char *text,
                                float font_size);

/* Retrieve vertical font metrics in logical pixels for the given size.
   out_ascent  — distance from baseline to the top of the tallest glyph (>0).
   out_descent — distance from baseline to the bottom of deepest descender (<0).
   Both are in the same logical-pixel coordinate space as node positions.
   Returns false if no font is loaded on this window. */
CA_API bool ca_font_line_metrics(Ca_Window *window, float font_size,
                                 float *out_ascent, float *out_descent);

/* Open a vertical list container (gap 4); must be paired with ca_list_end(). */
CA_API void ca_list_begin(const Ca_DivDesc *desc);
CA_API void ca_list_end(void);

/* Open a horizontal list-item container (gap 8); must be paired with ca_li_end(). */
CA_API void ca_li_begin(const Ca_DivDesc *desc);
CA_API void ca_li_end(void);

/* ---- Self-closing elements ---- */

/* Emit a text label; returns the created Ca_Label handle. */
CA_API Ca_Label     *ca_text(const Ca_TextDesc *desc);

/* Emit a single-line text or draggable numeric input field. */
CA_API Ca_TextInput *ca_input(const Ca_InputDesc *desc);

/* Emit a horizontal rule separator. */
CA_API void ca_hr(const Ca_HrDesc *desc);

/* Emit an invisible spacing element. */
CA_API void ca_spacer(const Ca_SpacerDesc *desc);

/* ---- Headings (convenience — text with default heights) ---- */

CA_API Ca_Label *ca_h1(const Ca_TextDesc *desc);  /* heading text at 24 px */
CA_API Ca_Label *ca_h2(const Ca_TextDesc *desc);  /* heading text at 20 px */
CA_API Ca_Label *ca_h3(const Ca_TextDesc *desc);  /* heading text at 18 px */
CA_API Ca_Label *ca_h4(const Ca_TextDesc *desc);  /* heading text at 16 px */
CA_API Ca_Label *ca_h5(const Ca_TextDesc *desc);  /* heading text at 14 px */
CA_API Ca_Label *ca_h6(const Ca_TextDesc *desc);  /* heading text at 12 px */

/* ---- Scroll container queries (by CSS id) ---- */

/*
 * Scroll a scroll container to the very top of its content.
 *
 * window  Window owning the container.
 * id      CSS id of the scroll container.
 */
CA_API void ca_scroll_to_top(Ca_Window *window, const char *id);

/*
 * Scroll a scroll container to the very bottom of its content.
 *
 * window  Window owning the container.
 * id      CSS id of the scroll container.
 */
CA_API void ca_scroll_to_bottom(Ca_Window *window, const char *id);

/*
 * Return the current vertical scroll offset of a scroll container in pixels.
 *
 * window  Window owning the container.
 * id      CSS id of the scroll container.
 * Returns Current scroll-Y offset, or 0 if no container with that id exists.
 */
CA_API float ca_get_scroll_y(Ca_Window *window, const char *id);

/*
 * Set the vertical scroll offset of a scroll container, clamped to its viewport.
 *
 * window  Window owning the container.
 * id      CSS id of the scroll container.
 * y       Desired scroll offset in pixels.
 */
CA_API void  ca_set_scroll_y(Ca_Window *window, const char *id, float y);

/*
 * Apply a mouse-wheel delta to a scroll container exactly as a native wheel
 * event over it would. Lets an overlay that visually belongs to a scroller
 * (e.g. sticky headers) forward the wheel it receives to that scroller.
 *
 * window  Window owning the container.
 * id      CSS id of the scroll container.
 * dy      Vertical wheel delta (positive scrolls toward the top).
 */
CA_API void  ca_scroll_wheel(Ca_Window *window, const char *id, double dy);

/*
 * Return a Ca_Signal mirroring a scroll container's vertical offset,
 * lazily creating it on first call. The signal is updated (via
 * ca_signal_set_float — a no-op when the value is unchanged) at every
 * scroll_y mutation: mouse wheel, scrollbar drag, ca_set_scroll_y,
 * ca_scroll_to_top/bottom. Read it with ca_signal_get_float inside a
 * ca_div_set_builder body to make a rebuild depend on scroll position —
 * e.g. root-row virtualization that only needs to recompute its visible
 * slice when the user actually scrolls, not on every tick.
 *
 * Signal writes flush on the NEXT ca_instance_tick (same as any other
 * signal), so a builder depending on this reacts one frame after the
 * scroll event that moved it — consistent with how every other
 * signal-driven rebuild in this codebase already behaves.
 *
 * window  Window owning the container.
 * id      CSS id of the scroll container.
 * Returns The container's scroll-Y signal, or NULL if no container with
 *         that id exists.
 */
CA_API Ca_Signal *ca_get_scroll_y_signal(Ca_Window *window, const char *id);

/** Observe container id's horizontal offset in window; NULL when missing or allocation fails. */
CA_API Ca_Signal *ca_get_scroll_x_signal(Ca_Window *window, const char *id);
/** Set container id's horizontal pixel offset in window, clamped to its range. Non-finite x is ignored. */
CA_API void ca_set_scroll_x(Ca_Window *window, const char *id, float x);
/** Apply horizontal wheel delta dx to container id in window, clamping to its range. */
CA_API void ca_scroll_wheel_x(Ca_Window *window, const char *id, double dx);

/* A div's laid-out size in logical px (the units of Ca_DivDesc sizes). */
typedef struct Ca_DivSize {
    float width, height;
} Ca_DivSize;

/*
 * Signal holding div's Ca_DivSize, synced after every layout pass, so a
 * builder that reads it rebuilds when the div is resized. Created on first
 * call and destroyed with the div. Zero until the div's first layout.
 *
 * div      Div to observe.
 * Returns  The div's size signal, or NULL on allocation failure.
 */
CA_API Ca_Signal *ca_div_size_signal(Ca_Div *div);

/* ---- Window callbacks ---- */

/*
 * Register a callback invoked after input processing on each scheduled frame.
 *
 * window     Target window.
 * fn         Function called once per tick; NULL to clear.
 * user_data  Passed to fn each frame.
 */
CA_API void ca_window_set_on_frame(Ca_Window *window, void (*fn)(void *), void *user_data);

/* Component widgets (checkbox, slider, tabs, tree, table, menu bar, etc.)
   are defined in ca_components.h — included automatically below. */

/* ============================================================
   UI — SPLITTER (resizable split container)
   ============================================================

   A splitter divides its area into two panes with a draggable divider.
   Nest two children inside ca_split_begin / ca_split_end. If one child
   is hidden, the visible child fills the splitter and the handle is hidden.
   The divider fades away from the pointer in the theme's --ca-accent
   color. During a drag it bows around the grip with its ends in the gutter.

       ca_split_begin(&(Ca_SplitDesc){ .direction = CA_HORIZONTAL, .ratio = 0.3f });
         ca_div_begin(NULL);  // left pane  (30%)
           ...
         ca_div_end();
         ca_div_begin(NULL);  // right pane (70%)
           ...
         ca_div_end();
       ca_split_end();

   ============================================================ */

/* Which pane keeps its pixel size when the splitter itself is resized. */
#define CA_SPLIT_FIXED_NONE   0   /* both panes scale with the ratio (default)  */
#define CA_SPLIT_FIXED_FIRST  1   /* first pane keeps its size; second absorbs  */
#define CA_SPLIT_FIXED_SECOND 2   /* second pane keeps its size; first absorbs  */

typedef struct Ca_SplitDesc {
    int      direction;        /* CA_HORIZONTAL or CA_VERTICAL          */
    float    ratio;            /* 0.0–1.0: fraction for first pane (default 0.5) */
    float    min_ratio;        /* minimum ratio (default 0.1)           */
    float    max_ratio;        /* maximum ratio (default 0.9)           */
    float    bar_size;         /* layout gutter in px (default 4); handle appearance is built in */
    /* Optional: invoked when the user drags the divider and the
       ratio changes. Use this to persist the new ratio in your own
       data model so subsequent rebuilds pass it back via .ratio. */
    void   (*on_resize)(float ratio, void *user_data);
    void    *user_data;
    /* Optional fixed pane (CA_SPLIT_FIXED_*): that pane keeps fixed_size
       logical pixels as the container grows or shrinks, within the
       min/max ratio bounds; dragging the divider updates the size.
       fixed_size <= 0 derives it from `ratio` at first layout. Like
       `ratio`, these seed a new splitter only; use ca_split_set_fixed
       to change a live one. */
    int      fixed_pane;
    float    fixed_size;
    const char *id, *style;
    /* Optional bounds in logical pixels for the fixed pane. A nonpositive
       bound is unset. These take precedence over ratio bounds and fit
       within the space available to the two panes. */
    float    min_fixed_size, max_fixed_size;
} Ca_SplitDesc;

/*
 * Open a resizable split container and push it onto the parent stack.
 *
 * desc     Split direction, initial ratio, limits, and resize callback.
 * Returns  Handle to the created Ca_Splitter.
 */
CA_API Ca_Splitter *ca_split_begin(const Ca_SplitDesc *desc);

/* Pop the current split container from the parent stack. */
CA_API void         ca_split_end(void);

/* Returns the current divider position as a fraction of the total size [0, 1]. */
CA_API float        ca_split_get_ratio(const Ca_Splitter *s);

/*
 * Programmatically move the divider to a new position.
 *
 * s      Target splitter.
 * ratio  New fraction [0, 1] clamped to [min_ratio, max_ratio].
 */
CA_API void         ca_split_set_ratio(Ca_Splitter *s, float ratio);

/*
 * Switch a live splitter's fixed pane.
 *
 * s           Target splitter.
 * fixed_pane  CA_SPLIT_FIXED_NONE, _FIRST or _SECOND.
 * size        Logical pixel size for the fixed pane; <= 0 derives it from
 *             the current ratio at the next layout. Pass
 *             ca_split_get_pane_size() to pin a pane at its current size.
 */
CA_API void         ca_split_set_fixed(Ca_Splitter *s, int fixed_pane, float size);

/*
 * Logical pixel size of a pane from the last layout pass.
 *
 * pane     0 for the first pane, 1 for the second.
 * Returns  The size, or 0 before the first layout or for an invalid pane.
 */
CA_API float        ca_split_get_pane_size(const Ca_Splitter *s, int pane);

/* Returns true while the user is dragging the divider. */
CA_API bool         ca_split_is_dragging(const Ca_Splitter *s);

/* ============================================================
   UI — ABSOLUTE / FIXED POSITIONING
   ============================================================

   Use the position, pos_x, and pos_y fields of Ca_DivDesc to
   place a container outside the normal flex flow:

     ca_div_begin(&(Ca_DivDesc){
         .position = CA_POSITION_ABSOLUTE,
         .pos_x = 100, .pos_y = 50,
         .width = 200, .height = 300,
         .background = ca_color(0.1, 0.1, 0.15, 1),
     });
       ...  // children inside the floating panel
     ca_div_end();

   - ABSOLUTE: positioned relative to nearest positioned ancestor
   - FIXED: positioned relative to the window
   ============================================================ */

/* ============================================================
   IMAGE / TEXTURE RENDERING
   ============================================================

   Load an image from RGBA pixel data or a file path and display
   it as a UI element with ca_image().

   Example:
     Ca_Image *img = ca_image_create(instance, pixels, 64, 64);
     ca_image(&(Ca_ImageDesc){ .image = img, .width = 64, .height = 64 });

   Images are displayed as textured quads using the image pipeline.
   ============================================================ */

typedef struct Ca_ImageDesc {
    Ca_Image   *image;
    float       width, height;     /* display size (0 = use image natural size) */
    float       corner_radius;
    const char *id, *style;
} Ca_ImageDesc;

/* Create an image from raw RGBA pixel data (4 bytes per pixel).
   The pixel data is uploaded to the GPU immediately; the pointer
   is not retained after this call returns. */
CA_API Ca_Image *ca_image_create(Ca_Instance *instance,
                                 const uint8_t *pixels, int width, int height);

/* Destroy an image and release its GPU resources. */
CA_API void ca_image_destroy(Ca_Instance *instance, Ca_Image *image);

/* Display an image as a UI element. */
CA_API void ca_image(const Ca_ImageDesc *desc);

/* ============================================================
   CSS STYLESHEET
   ============================================================

   Parse a CSS stylesheet and attach it to an instance. All windows belonging
   to that instance use it as the author style layer. Causality's system chrome
   retains lower-priority defaults, so applications may override only the
   declarations they need.

   Supported selectors:
     - Type:       div, button, text, image, h1-h6, hr, spacer, list, li
     - Class:      .classname
     - Compound:   div.foo, .a.b
     - Descendant: .parent .child
     - Child:      .parent > .child
     - Comma:      .a, .b
     - Universal:  *

   Supported properties:
     width, height, min-width, max-width, min-height, max-height,
     padding (shorthand + longhands), margin (shorthand + longhands),
     gap, display (flex/block/none), flex-direction, flex-wrap,
     align-items, justify-content, flex-grow, flex-shrink,
     position, left, right, top, bottom,
     background-color / background, color, border-radius, opacity,
     font-size, overflow (shorthand + overflow-x/y)

   Values: px, %, auto, #hex, rgb(), rgba(), named colours, keywords

   Motion (transitions and animations):
     transition: <property> <duration> <timing> <delay>, ...   (also the
       longhands transition-property / -duration / -timing-function / -delay;
       a shorter list repeats against the longest, as in CSS; lists can be
       any length)
     transition-stretch: <n>   how gel-like a tab bar's sliding pill moves
     Animatable: background-color, gradients (end colour, angle, centre),
       color, opacity, width, height, min/max sizes, left/right/top/bottom,
       padding, margin, gap, font-size, letter-spacing, border-radius,
       border-color, border-width, box-shadow, glow-radius, glow-color,
       backdrop-filter. `all`, `none`, and the padding / margin / border /
       background shorthands name groups. A text colour may transition from
       or to "no colour of its own" (the palette default). Pseudo-state rules
       (:hover, :focus, :active) transition too, layout properties included.
     Timing: linear, ease, ease-in, ease-out, ease-in-out, ease-in-back,
       ease-out-back, ease-in-out-back, cubic-bezier(x1, y1, x2, y2); a
       y outside 0..1 overshoots.
     translate: <x> [<y>]   a visual offset applied when painting; layout is untouched,
       painting and hit-testing both follow it, and it composes down the subtree. Animatable
       (transitions and keyframes), so it is the way to slide an element.
     opacity: <0..1>   fades the element and everything inside it (text, images, borders and
       descendants); nested opacities multiply.
     An animation runs only while its element is displayed: it stops while the element (or an
       ancestor) is `display: none` and starts over each time it is shown again.
     @keyframes <name> { from { ... } 40% { ... } to { ... } }
       any number of stops; var() resolves against the :root variables.
     animation: <name> <duration> <timing> <delay> <count|infinite>
       <direction> <fill-mode> <play-state>, ...   (also the animation-*
       longhands; any number of animations per element, any number of
       properties per animation). A paused animation holds its progress
       and resumes from it. A node rebuilt in the same place keeps its
       animation running instead of restarting it.

   Masks:
     mask-image: linear-gradient([<angle> | to <side>], <colour> [<pos> [<pos>]], ...)
       (also -webkit-mask-image; `none` clears it). Any number of stops; only
       each colour's alpha matters; a position is a length, a percentage or a
       calc() sum of both, e.g. `calc(100% - 32px)`. The mask shapes the
       element's backdrop-filter: blur, so a glass overlay placed after
       scrolling content can frost it only toward the edges. It does not yet
       mask the element's own background, border or children.
     backdrop-cutout: <top> [<right> [<bottom> [<left>]]] [round <radius>]
       A rounded window, inset from the element's box (insets may exceed the
       box), where its backdrop-filter does not apply. A large glass overlay
       can thus frost everything beneath it except a clear opening. Content
       that must stay unblurred is raised above the overlay with z-index.
     Lengths may be negative (`top: -12px`, `margin-left: -4px`).

   Ambient light:
     ambient-light: <blur> <falloff> [<strength>]
       The element's painted box (its content, as of the end of its subtree)
       is blurred by `blur` px and the blurred copy spills outward as light
       over the whole window, screen-blended outside the box's rounded edge.
       Intensity decays exponentially with distance (`falloff` px per 1/e),
       so there is no hard reach. Edge colours extend outward; not clipped
       by ancestors, so it crosses panel edges. `strength` scales the
       intensity (default 1). Content painted into a higher z-index band
       later is not part of the copy.

   Example:
     ca_instance_load_css(inst,
         ".container { padding: 16px; gap: 8px; flex-direction: column; }\n"
         ".btn-primary { background: #3366ee; color: white; border-radius: 4px; }\n"
     );

   Elements reference classes via the 'style' field of their descriptor:
     ca_div_begin(&(Ca_DivDesc){ .style = "container" });
     ca_btn_begin(&(Ca_BtnDesc){ .text = "OK", .style = "btn-primary" });
   ============================================================ */

/*
 * Parse a CSS string into a Ca_Stylesheet.
 *
 * css_text  Null-terminated CSS source string.
 * Returns   Newly allocated Ca_Stylesheet, or NULL on parse error.
 */
CA_API Ca_Stylesheet *ca_css_parse(const char *css_text);

/** Retains a parsed stylesheet for shared or subtree-scoped ownership. */
CA_API Ca_Stylesheet *ca_css_retain(Ca_Stylesheet *ss);

/* Destroy a Ca_Stylesheet and release its memory. */
CA_API void           ca_css_destroy(Ca_Stylesheet *ss);

/*
 * Attach a parsed author stylesheet and restyle existing windows.
 *
 * instance  Owning Ca_Instance.
 * ss        Stylesheet to attach; ownership is NOT transferred — the caller
 *           must keep it alive and destroy it after the instance. NULL clears
 *           author styles while retaining Causality system defaults.
 */
CA_API void ca_instance_set_stylesheet(Ca_Instance *instance, Ca_Stylesheet *ss);

/* Author stylesheet currently attached to the instance, or NULL. */
CA_API Ca_Stylesheet *ca_instance_stylesheet(const Ca_Instance *instance);

/* Re-resolve CSS for every live node after replacing a stylesheet. */
CA_API void ca_instance_refresh_styles(Ca_Instance *instance);

/*
 * Define or overwrite a root custom property holding a color, so
 * `var(--name)` in the stylesheet resolves to it. `name` includes the
 * leading dashes. Call ca_instance_refresh_styles() afterwards to restyle
 * live nodes.
 */
CA_API bool ca_css_set_color_var(Ca_Stylesheet *ss, const char *name, uint32_t color);

/* The GPU resource accessors (ca_gpu_*) and ca_shader_compile expose Vulkan
   types and therefore live in <ca_gpu.h> — the native graphics integration
   header. */

/* ============================================================
   VIEWPORT — offscreen render target widget
   ============================================================

   A viewport is a widget that displays an offscreen-rendered image.
   The engine renders into the viewport's image each frame via a
   callback, and causality composites the result into the UI layout.

   Usage:

     void my_render(Ca_Viewport *vp, void *user_data) {
         uint32_t w = ca_viewport_width(vp);
         uint32_t h = ca_viewport_height(vp);
         // record rendering commands (see <ca_gpu.h> for the
         // native accessors used by external renderers)...
     }

     ca_viewport(&(Ca_ViewportDesc){
         .width  = 800,
         .height = 600,
         .on_render = my_render,
         .render_data = &my_engine,
     });

   The on_render callback is invoked once per frame before causality
   composites the UI.  Inside the callback the viewport's image is
   already transitioned to COLOR_ATTACHMENT_OPTIMAL.  After the
   callback returns, causality transitions it to SHADER_READ_ONLY
   for compositing.  Accessors returning native GPU handles live in
   <ca_gpu.h>.
   ============================================================ */

typedef struct Ca_Viewport Ca_Viewport;

/*
 * Callback invoked each frame to record rendering commands into the viewport.
 *
 * viewport   The viewport to render into.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_ViewportRenderFn)(Ca_Viewport *viewport, void *user_data);

/*
 * Callback invoked when the viewport widget is resized by the layout system.
 *
 * viewport   The resized viewport.
 * width      New pixel width.
 * height     New pixel height.
 * user_data  Caller-supplied context pointer.
 */
typedef void (*Ca_ViewportResizeFn)(Ca_Viewport *viewport,
                                    uint32_t width, uint32_t height,
                                    void *user_data);

typedef struct Ca_ViewportDesc {
    float                width, height;     /* display size (0 = fill parent)    */
    Ca_ViewportRenderFn  on_render;         /* required — called each frame      */
    void                *render_data;
    Ca_ViewportResizeFn  on_resize;         /* optional — called on size change  */
    void                *resize_data;
    uint32_t             format;            /* backend colour format id (VkFormat
                                               value); 0 = 8-bit sRGB BGRA        */
    float                clear_color[4];    /* background clear colour (RGBA)    */
    const char          *id, *style;
} Ca_ViewportDesc;

/*
 * Create a viewport widget in the current UI tree.
 *
 * desc     Viewport size, render/resize callbacks, format, and clear color.
 * Returns  Handle to the created Ca_Viewport.
 */
CA_API Ca_Viewport *ca_viewport(const Ca_ViewportDesc *desc);

/* Returns the current pixel width of the viewport image. */
CA_API uint32_t ca_viewport_width(const Ca_Viewport *viewport);

/* Returns the current pixel height of the viewport image. */
CA_API uint32_t ca_viewport_height(const Ca_Viewport *viewport);

/* Returns the Ca_Instance that owns this viewport. */
CA_API Ca_Instance *ca_viewport_instance(Ca_Viewport *viewport);

/* Dirty the viewport image and retained UI composite, and schedule the next frame. NULL is safe. */
CA_API void ca_viewport_request_redraw(Ca_Viewport *viewport);

/* Cap the image's longest edge in pixels without changing layout or pointer coordinates.
   max_dimension  Zero restores native pixel density. NULL viewport is safe. */
CA_API void ca_viewport_set_max_dimension(Ca_Viewport *viewport, uint32_t max_dimension);

/*
 * Retrieve the viewport's layout-computed screen-space rectangle.
 *
 * viewport  Target viewport.
 * x         Written with the left edge in window coordinates.
 * y         Written with the top edge in window coordinates.
 * w         Written with the layout width in pixels.
 * h         Written with the layout height in pixels.
 */
CA_API void ca_viewport_screen_rect(const Ca_Viewport *viewport,
                                     float *x, float *y, float *w, float *h);

/*
 * Replace the render and resize callbacks on an existing viewport.
 *
 * viewport     Target viewport.
 * on_render    New render callback (NULL keeps the existing one).
 * render_data  User data for on_render.
 * on_resize    New resize callback (NULL keeps the existing one).
 * resize_data  User data for on_resize.
 */
CA_API void ca_viewport_set_callbacks(Ca_Viewport *viewport,
                                      Ca_ViewportRenderFn on_render, void *render_data,
                                      Ca_ViewportResizeFn on_resize, void *resize_data);

/* Component widgets and the reactivity primitives are part of the canonical
   public surface; pull them in here so consumers only need <causality.h>. */
#include "ca_components.h"
#include "ca_file_browser.h"
#include "ca_reactive.h"

/* ============================================================
   UNIFIED RUNTIME SETTERS — ca_set_style / ca_set_hidden / ca_set_disabled

   These use C11 _Generic to accept ANY widget handle (Ca_Div*, Ca_Button*,
   Ca_Label*, Ca_Checkbox*, etc.) as the first argument.

       Ca_Button *btn = ca_btn_begin(&(Ca_BtnDesc){...});
       ca_set_style(btn, "primary active");
       ca_set_hidden(btn, false);
       ca_set_disabled(btn, true);

       Ca_Div *panel = ca_div_begin(&(Ca_DivDesc){...});
       ca_set_style(panel, "sidebar collapsed");

   ============================================================ */

/* Backing functions (do not call directly — use the macros below) */
CA_API void        ca__set_style_node(Ca_Div *div, const char *style);
CA_API void        ca__set_style_widget(void *widget, const char *style);
CA_API void        ca__set_hidden_node(Ca_Div *div, bool hidden);
CA_API void        ca__set_hidden_widget(void *widget, bool hidden);
CA_API void        ca__set_disabled_node(Ca_Div *div, bool disabled);
CA_API void        ca__set_disabled_widget(void *widget, bool disabled);
CA_API void        ca__set_text(void *widget, const char *text);
CA_API const char *ca__get_text(const void *widget);
CA_API void        ca__set_color(void *widget, uint32_t color);
CA_API void        ca__set_background_node(Ca_Div *div, uint32_t color);
CA_API void        ca__set_background_widget(void *widget, uint32_t color);

/*
 * Return the current text content of a text input.
 *
 * input   Target text input, or NULL.
 * Returns Pointer to the null-terminated UTF-8 text; "" when input is NULL.
 */
CA_API const char *ca_input_text(const Ca_TextInput *input);

/**
 * Controls whether a password input paints its characters in plain text.
 * input   Password input. Other input modes are ignored.
 * visible True to reveal the text, false to mask it.
 */
CA_API void ca_input_set_password_visible(Ca_TextInput *input, bool visible);

/* Returns true when the text input currently holds keyboard focus. */
CA_API bool ca_input_is_focused(const Ca_TextInput *input);

/* Programmatically focus the text input and select all of its content. */
CA_API void ca_input_focus(Ca_TextInput *input);

/* Editing commands a text input performs on its selection. */
typedef enum Ca_InputCommand {
    CA_INPUT_COMMAND_CUT,
    CA_INPUT_COMMAND_COPY,
    CA_INPUT_COMMAND_PASTE,
    CA_INPUT_COMMAND_SELECT_ALL,
    CA_INPUT_COMMAND_UNDO,
    CA_INPUT_COMMAND_REDO,
} Ca_InputCommand;

/* Perform an editing command, reporting any text change through on_change. */
CA_API void ca_input_command(Ca_TextInput *input, Ca_InputCommand command);

/* Select from anchor to cursor, as byte offsets clamped to character boundaries.
 * Equal offsets place the cursor. */
CA_API void ca_input_set_selection(Ca_TextInput *input, int anchor, int cursor);

/* Report whether text is selected. begin and end receive the ordered byte offsets,
 * both equal to the cursor when nothing is selected; either may be NULL. */
CA_API bool ca_input_selection(const Ca_TextInput *input, int *begin, int *end);

/*
 * Offer a completion for typed text. When text starts with the input's content,
 * ignoring ASCII case, and the cursor is at the end with nothing selected, the rest
 * is appended and selected so further typing replaces it. on_change is not called.
 *
 * Returns true when the completion was applied.
 */
CA_API bool ca_input_complete(Ca_TextInput *input, const char *text);

/*
 * Report whether a key was pressed this frame while the input was active.
 *
 * input    Target text input.
 * key      Key identifier (e.g. CA_KEY_ENTER).
 * Returns  true if the key was pressed this frame.
 */
CA_API bool ca_input_key_pressed(const Ca_TextInput *input, Ca_Key key);

/*
 * Directly set a div's layout width in pixels, triggering a layout pass.
 *
 * div    Target div.
 * width  New width in logical pixels.
 */
CA_API void  ca_div_set_width(Ca_Div *div, float width);

/* Returns the div's computed pixel width from the last layout pass. */
CA_API float ca_div_get_layout_width(const Ca_Div *div);

/* Returns the div's computed pixel height from the last layout pass. */
CA_API float ca_div_get_layout_height(const Ca_Div *div);

/* Returns the div's resolved screen-space border box. All pointers are optional. */
CA_API void ca_div_screen_rect(const Ca_Div *div,
                               float *x, float *y, float *w, float *h);

/* Returns the div's resolved screen-space content box after padding and scrollbars. */
CA_API void ca_div_content_screen_rect(const Ca_Div *div,
                                       float *x, float *y, float *w, float *h);

/* Applies an absolute border-box rectangle in the parent's resolved content space. */
CA_API void ca_div_set_absolute_rect(Ca_Div *div,
                                     float x, float y, float width, float height);

/*
 * Sets a div's visual 2D transform, applied about its pivot at paint time.
 *
 * Layout is unaffected — the node keeps its axis-aligned box for sizing and
 * flow — but painting and hit-testing both follow the transform, and it
 * composes down the subtree, so descendants (including their text) rotate
 * and scale with their ancestor.
 *
 * div        Target div (NULL is ignored).
 * rotation   Degrees clockwise; 0 for none.
 * scale_x    Horizontal multiplier about the pivot; 1 for none.
 * scale_y    Vertical multiplier about the pivot; 1 for none.
 * pivot_x    Horizontal transform origin, normalized (0.5 = center).
 * pivot_y    Vertical transform origin, normalized (0.5 = center).
 */
CA_API void ca_div_set_transform(Ca_Div *div, float rotation,
                                 float scale_x, float scale_y,
                                 float pivot_x, float pivot_y);

/*
 * Returns the button's inner content dimensions from the last layout pass —
 * i.e., the button's laid-out w/h minus its CSS-applied padding on each axis.
 * Results are clamped to 0.  Both pointers may be NULL.
 *
 * btn      Target button (must be non-NULL).
 * out_w    Receives inner width  (layout_w - pad_left - pad_right).
 * out_h    Receives inner height (layout_h - pad_top  - pad_bottom).
 */
CA_API void ca_btn_get_layout_inner_size(const Ca_Button *btn,
                                         float *out_w, float *out_h);

/*
 * Apply CSS class names to any widget handle.  Accepts Ca_Div* or any other
 * widget pointer and dispatches to the correct backing function automatically.
 *
 * widget  Widget or div handle.
 * style   Space-separated CSS class names.
 */
#define ca_set_style(widget, style) \
    _Generic((widget),              \
        Ca_Div *: ca__set_style_node,  \
        default:  ca__set_style_widget \
    )((widget), (style))

/*
 * Show or hide any widget handle (display:none when hidden is true).
 *
 * widget  Widget or div handle.
 * hidden  true to hide, false to show.
 */
#define ca_set_hidden(widget, hidden) \
    _Generic((widget),                \
        Ca_Div *: ca__set_hidden_node,  \
        default:  ca__set_hidden_widget \
    )((widget), (hidden))

/*
 * Enable or disable any widget handle (non-interactive and dimmed when true).
 *
 * widget    Widget or div handle.
 * disabled  true to disable, false to enable.
 */
#define ca_set_disabled(widget, disabled) \
    _Generic((widget),                    \
        Ca_Div *: ca__set_disabled_node,  \
        default:  ca__set_disabled_widget \
    )((widget), (disabled))

/* Set the text content of a label, button, or input widget. */
#define ca_set_text(widget, text)   ca__set_text((widget), (text))

/* Return the current text content of a label, button, or input widget. */
#define ca_get_text(widget)         ca__get_text((widget))

/* Set the foreground text color of a label or text widget. */
#define ca_set_color(widget, color) ca__set_color((widget), (color))

/* Set the background color of a div or widget. */
#define ca_set_background(widget, color) \
    _Generic((widget),                   \
        Ca_Div *: ca__set_background_node,  \
        default:  ca__set_background_widget \
    )((widget), (color))

/* Title bar menu API — declared here because it requires Ca_MenuDesc
   which is defined in ca_components.h above. */

/*
 * Install a menu strip in the window's custom title bar.
 *
 * window  Target window.
 * menus   Array of Ca_MenuDesc items to deep-copy into the title bar.
 * count   Number of menus; pass 0 (and NULL for menus) to remove all.
 */
CA_API void ca_window_set_title_bar_menus(Ca_Window        *window,
                                          const Ca_MenuDesc *menus, int count);

/* Reactivity is provided by ca_reactive.h (signals / effects / computed). */

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* webview_cocoa.m — macOS web view backend. Hosts a WKWebView inside a clipping container that is
   a sibling of the GLFW window's content view. Shared WebKit logic lives in webview_wk.m. */

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#define GLFW_INCLUDE_NONE
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

/* QuartzCore defines an unrelated CA_MALLOC attribute macro. */
#undef CA_MALLOC

#include "webview_backend.h"
#include "webview_wk.h"

static const CGFloat kFrameEpsilon = 0.01;

/* Keys the host window handles itself (debug overlay). WebKit would otherwise swallow them. */
static const unsigned short kHostKeyCodeF9 = 101;

/**
 * Container that clips the page to the visible part of its layout rectangle and cuts
 * holes in it where Causality surfaces float above the page.
 */
@interface CaWebViewClip : NSView
@property (nonatomic, copy) NSArray<NSValue *> *holes;
@property (nonatomic, copy) NSArray<NSValue *> *scrollHoles;
- (void)cutHoles:(const Ca_WebViewFrame *)frame;
@end

@implementation CaWebViewClip
- (BOOL)isFlipped { return YES; }

/** Pointer input over a hole belongs to the Causality surface showing through it. */
- (NSView *)hitTest:(NSPoint)point
{
    NSPoint local = [self convertPoint:point fromView:self.superview];
    for (NSValue *hole in self.holes)
        if (NSPointInRect(local, hole.rectValue)) return nil;
    return [super hitTest:point];
}

/*
 * Each hole is an even-odd mask of everything but that hole. Masking each mask with the
 * next intersects them, so overlapping holes stay open.
 */
- (void)cutHoles:(const Ca_WebViewFrame *)frame
{
    NSMutableArray<NSValue *> *holes = [NSMutableArray array];
    NSMutableArray<NSValue *> *scrollHoles = [NSMutableArray array];
    CALayer *mask = nil;
    BOOL flipped = self.layer.contentsAreFlipped;
    CGRect bounds = CGRectMake(0, 0, frame->clip_w, frame->clip_h);
    for (uint32_t i = 0; i < frame->occlusion_count; ++i) {
        const Ca_WebViewRect *occlusion = &frame->occlusions[i];
        NSRect hole = NSMakeRect(occlusion->x - frame->clip_x, occlusion->y - frame->clip_y,
                                 occlusion->w, occlusion->h);
        [holes addObject:[NSValue valueWithRect:hole]];
        if (occlusion->scroll_through) [scrollHoles addObject:[NSValue valueWithRect:hole]];
        CGRect cut = NSRectToCGRect(hole);
        if (!flipped) cut.origin.y = bounds.size.height - CGRectGetMaxY(cut);
        CGFloat radius = fmin(occlusion->corner_radius,
                              fmin(cut.size.width, cut.size.height) * 0.5);

        CGMutablePathRef path = CGPathCreateMutable();
        CGPathAddRect(path, NULL, bounds);
        CGPathAddRoundedRect(path, NULL, cut, radius, radius);
        CAShapeLayer *layer = [CAShapeLayer layer];
        layer.frame = bounds;
        layer.fillRule = kCAFillRuleEvenOdd;
        layer.path = path;
        CGPathRelease(path);
        layer.mask = mask;
        mask = layer;
    }
    self.holes = holes;
    self.scrollHoles = scrollHoles;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.layer.mask = mask;
    [CATransaction commit];
}
@end

/** WKWebView that routes standard editing shortcuts when the host app has no Edit menu. */
@interface CaWebViewPage : WKWebView
@end

@implementation CaWebViewPage
- (BOOL)performKeyEquivalent:(NSEvent *)event
{
    NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    NSEventModifierFlags relevant = mods & (NSEventModifierFlagCommand | NSEventModifierFlagControl |
                                            NSEventModifierFlagOption);
    NSResponder *responder = self.window.firstResponder;
    BOOL focused = [responder isKindOfClass:[NSView class]] &&
                   [(NSView *)responder isDescendantOf:self];
    if (event.type == NSEventTypeKeyDown && focused && relevant == NSEventModifierFlagCommand) {
        NSString *key = event.charactersIgnoringModifiers.lowercaseString;
        BOOL shift = (mods & NSEventModifierFlagShift) != 0;
        SEL action = NULL;
        if ([key isEqualToString:@"c"] && !shift)      action = @selector(copy:);
        else if ([key isEqualToString:@"x"] && !shift) action = @selector(cut:);
        else if ([key isEqualToString:@"v"] && !shift) action = @selector(paste:);
        else if ([key isEqualToString:@"a"] && !shift) action = @selector(selectAll:);
        else if ([key isEqualToString:@"z"])           action = shift ? @selector(redo:) : @selector(undo:);
        if (action && [NSApp sendAction:action to:nil from:self]) return YES;
    }
    return [super performKeyEquivalent:event];
}
@end

/** macOS host: view tree, key routing, focus and native dialogs. */
@interface CaWebViewHost : CaWebKitHost
@property (nonatomic, weak) NSWindow *window;
@property (nonatomic, strong) CaWebViewClip *clip;
@property (nonatomic, strong) id eventMonitor;
@property (nonatomic) BOOL pointerOutsidePages;
@property (nonatomic, strong) NSMutableArray<void (^)(BOOL)> *pendingDialogs;
@property (nonatomic, weak) NSWindow *sheet;
- (BOOL)attachToWindow:(NSWindow *)window configuration:(WKWebViewConfiguration *)config
           description:(const Ca_WebViewDesc *)desc;
- (void)applyFrame:(const Ca_WebViewFrame *)frame;
@end

@implementation CaWebViewHost

- (BOOL)hasFocus
{
    NSResponder *responder = self.window.firstResponder;
    return self.clip && [responder isKindOfClass:[NSView class]] &&
           [(NSView *)responder isDescendantOf:self.clip];
}

- (void)applyFrame:(const Ca_WebViewFrame *)frame
{
    NSView *content = self.window.contentView;
    if (!content || !frame->visible) {
        if ([self hasFocus]) [self.window makeFirstResponder:content];
        self.clip.hidden = YES;
        return;
    }
    CGFloat top = content.isFlipped ? frame->clip_y
                                    : content.bounds.size.height - (frame->clip_y + frame->clip_h);
    NSRect clipInContent = NSMakeRect(frame->clip_x, top, frame->clip_w, frame->clip_h);
    self.clip.frame = [self.clip.superview convertRect:clipInContent fromView:content];
    self.page.frame = NSMakeRect(frame->x - frame->clip_x, frame->y - frame->clip_y,
                                 frame->w, frame->h);
    BOOL unclipped = fabs(frame->clip_x - frame->x) < kFrameEpsilon &&
                     fabs(frame->clip_y - frame->y) < kFrameEpsilon &&
                     fabs(frame->clip_w - frame->w) < kFrameEpsilon &&
                     fabs(frame->clip_h - frame->h) < kFrameEpsilon;
    self.clip.layer.cornerRadius = unclipped ? frame->corner_radius : 0.0;
    [self.clip cutHoles:frame];
    self.clip.hidden = NO;
    [self presentPendingDialog];
}

- (BOOL)attachToWindow:(NSWindow *)window configuration:(WKWebViewConfiguration *)config
           description:(const Ca_WebViewDesc *)desc
{
    NSView *content = window.contentView;
    if (!content) return NO;
    self.window = window;

    CaWebViewClip *clip = [[CaWebViewClip alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
    clip.wantsLayer = YES;
    clip.layer.masksToBounds = YES;
    clip.hidden = YES;

    CaWebViewPage *page = [[CaWebViewPage alloc] initWithFrame:clip.bounds configuration:config];
    if (desc && desc->transparent) {
        @try { [page setValue:@NO forKey:@"drawsBackground"]; }
        @catch (NSException *exception) {}
    }
    [clip addSubview:page];
    /* The content view hosts a CAMetalLayer as its layer, and AppKit does not
       composite subviews of a layer-hosting view. Sit beside it instead. */
    NSView *parent = content.superview ?: content;
    [parent addSubview:clip positioned:NSWindowAbove relativeTo:content];

    self.clip = clip;
    [self adoptPage:page description:desc];
    [self installEventMonitor];
    return YES;
}

/** Scrolling over a floating surface that lets the wheel through scrolls the page beneath. */
- (BOOL)forwardScroll:(NSEvent *)event
{
    if (self.clip.hidden) return NO;
    NSPoint point = [self.clip convertPoint:event.locationInWindow fromView:nil];
    for (NSValue *hole in self.clip.scrollHoles) {
        if (NSPointInRect(point, hole.rectValue)) {
            [self.page scrollWheel:event];
            return YES;
        }
    }
    return NO;
}

- (CaWebKitHost *)makePopupHost:(WKWebViewConfiguration *)configuration
{
    CaWebViewHost *popup = [CaWebViewHost new];
    popup.documentScript = self.documentScript;
    popup.isolatedScript = self.isolatedScript;
    popup.devtools = self.devtools;
    [popup installScriptsOn:configuration];
    if (![popup attachToWindow:self.window configuration:configuration description:NULL])
        return nil;
    popup.page.customUserAgent = self.page.customUserAgent;
    return popup;
}

- (BOOL)moveToWindow:(Ca_Window *)window
{
    return window->platform_handle && glfwGetCocoaWindow(window->platform_handle) == self.window;
}

/** Whether the pointer event falls on any web page rather than on Causality content. */
static BOOL event_hits_page(NSEvent *event, NSView *content)
{
    NSView *root = content.superview;
    for (NSView *view = [root hitTest:event.locationInWindow]; view; view = view.superview)
        if ([view isKindOfClass:[CaWebViewClip class]]) return YES;
    return NO;
}

/*
 * AppKit sends pointer movement only to the first responder, and Causality learns the
 * pointer position from it. While a page has focus, pass on movement over Causality
 * content. On a press there, report where it happened and take focus back from the page,
 * including where Causality content is layered over a page's rectangle.
 */
- (void)routePointer:(NSEvent *)event content:(NSView *)content
{
    BOOL focused = [self hasFocus];
    if (event.type == NSEventTypeMouseMoved) {
        if (!focused) return;
        if (!event_hits_page(event, content)) {
            self.pointerOutsidePages = YES;
            [content mouseMoved:event];
        } else if (self.pointerOutsidePages) {
            self.pointerOutsidePages = NO;
            [content mouseExited:event];
        }
    } else if (!event_hits_page(event, content)) {
        [content mouseMoved:event];
        if (focused) [self.window makeFirstResponder:content];
    }
}

/** Observe window input a focused page would otherwise keep from Causality. */
- (void)installEventMonitor
{
    __weak CaWebViewHost *weakSelf = self;
    NSEventMask mask = NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskMouseMoved |
                       NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown |
                       NSEventMaskScrollWheel;
    self.window.acceptsMouseMovedEvents = YES;
    self.eventMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                              handler:^NSEvent *(NSEvent *event) {
        CaWebViewHost *host = weakSelf;
        NSView *content = host.window.contentView;
        if (!content || event.window != host.window) return event;
        if (event.type == NSEventTypeScrollWheel)
            return [host forwardScroll:event] ? nil : event;
        if (event.type != NSEventTypeKeyDown && event.type != NSEventTypeKeyUp) {
            [host routePointer:event content:content];
            return event;
        }
        /* Keys the host window handles itself would otherwise be swallowed by WebKit. */
        if (event.keyCode != kHostKeyCodeF9 || ![host hasFocus]) return event;
        if (event.type == NSEventTypeKeyDown) [content keyDown:event];
        else [content keyUp:event];
        return nil;
    }];
}

- (void)teardown
{
    if (self.eventMonitor) [NSEvent removeMonitor:self.eventMonitor];
    self.eventMonitor = nil;
    if ([self hasFocus]) [self.window makeFirstResponder:self.window.contentView];
    [super teardown];
    NSArray<void (^)(BOOL)> *dialogs = [self.pendingDialogs copy];
    self.pendingDialogs = nil;
    for (void (^dialog)(BOOL) in dialogs) dialog(NO);
    if (self.sheet) [self.window endSheet:self.sheet returnCode:NSModalResponseCancel];
    [self.clip removeFromSuperview];
}

#pragma mark WKUIDelegate dialogs

/**
 * Show a dialog as a sheet once this page is on screen and the window has no other sheet.
 * dialog receives YES to present itself, or NO to answer as cancelled.
 */
- (void)enqueueDialog:(void (^)(BOOL present))dialog
{
    if (self.tornDown || !self.window) {
        dialog(NO);
        return;
    }
    if (!self.pendingDialogs) self.pendingDialogs = [NSMutableArray array];
    [self.pendingDialogs addObject:[dialog copy]];
    if (self.clip.hidden) [self publish:CA_WEBVIEW_EVENT_DIALOG_PENDING detail:nil];
    else [self presentPendingDialog];
}

/** Present the oldest queued dialog when the page is visible and no sheet is up. */
- (void)presentPendingDialog
{
    if (self.clip.hidden || self.window.attachedSheet || !self.pendingDialogs.count) return;
    void (^dialog)(BOOL) = self.pendingDialogs.firstObject;
    [self.pendingDialogs removeObjectAtIndex:0];
    dialog(YES);
}

/** Track a presented sheet and continue with the next queued dialog when it ends. */
- (void)sheetEnded
{
    self.sheet = nil;
    __weak CaWebViewHost *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf presentPendingDialog]; });
}

/** Queue an alert naming the requesting site; completion receives the pressed button. */
- (void)presentAlert:(NSAlert *)alert frame:(WKFrameInfo *)frame
          completion:(void (^)(NSModalResponse))completion
{
    NSString *host = frame.securityOrigin.host;
    if (host.length) alert.informativeText = [NSString stringWithFormat:@"From %@", host];
    [self enqueueDialog:^(BOOL present) {
        if (!present) {
            completion(NSModalResponseCancel);
            return;
        }
        self.sheet = alert.window;
        [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
            completion(response);
            [self sheetEnded];
        }];
    }];
}

- (void)webView:(WKWebView *)webView runJavaScriptAlertPanelWithMessage:(NSString *)message
initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(void))handler
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = message;
    [self presentAlert:alert frame:frame completion:^(NSModalResponse response) { handler(); }];
}

- (void)webView:(WKWebView *)webView runJavaScriptConfirmPanelWithMessage:(NSString *)message
initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(BOOL))handler
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = message;
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    [self presentAlert:alert frame:frame completion:^(NSModalResponse response) {
        handler(response == NSAlertFirstButtonReturn);
    }];
}

- (void)webView:(WKWebView *)webView runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt
    defaultText:(NSString *)defaultText initiatedByFrame:(WKFrameInfo *)frame
completionHandler:(void (^)(NSString *))handler
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = prompt;
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    field.stringValue = defaultText ?: @"";
    alert.accessoryView = field;
    [self presentAlert:alert frame:frame completion:^(NSModalResponse response) {
        handler(response == NSAlertFirstButtonReturn ? field.stringValue : nil);
    }];
}

- (void)askUser:(NSString *)question frame:(WKFrameInfo *)frame completion:(void (^)(BOOL))completion
{
    NSAlert *alert = [NSAlert new];
    alert.messageText = question;
    [alert addButtonWithTitle:@"Allow"];
    [alert addButtonWithTitle:@"Don\u2019t Allow"];
    [self presentAlert:alert frame:frame completion:^(NSModalResponse response) {
        completion(response == NSAlertFirstButtonReturn);
    }];
}

/*
 * Ask once per requesting site, embedding page and device. Approvals are remembered;
 * refusals are not, so a mistaken one can be retried. macOS separately asks whether
 * the application itself may use the device.
 */
- (void)webView:(WKWebView *)webView
requestMediaCapturePermissionForOrigin:(WKSecurityOrigin *)origin
initiatedByFrame:(WKFrameInfo *)frame type:(WKMediaCaptureType)type
decisionHandler:(void (^)(WKPermissionDecision))handler API_AVAILABLE(macos(12.0))
{
    NSString *device = type == WKMediaCaptureTypeCamera ? @"camera"
        : type == WKMediaCaptureTypeMicrophone ? @"microphone" : @"camera and microphone";
    NSString *grant = [NSString stringWithFormat:@"%@ %@ %@", ca_wk_origin_text(origin),
                       webView.URL.host ?: @"", device];
    if (ca_wk_has_grant(kCaptureGrantsKey, grant)) {
        handler(WKPermissionDecisionGrant);
        return;
    }
    NSString *question = [NSString stringWithFormat:@"Allow \u201c%@\u201d to use your %@?",
                          origin.host, device];
    [self askUser:question frame:frame completion:^(BOOL allowed) {
        if (allowed) ca_wk_add_grant(kCaptureGrantsKey, grant);
        handler(allowed ? WKPermissionDecisionGrant : WKPermissionDecisionDeny);
    }];
}

- (void)webView:(WKWebView *)webView
runOpenPanelWithParameters:(WKOpenPanelParameters *)parameters
initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(NSArray<NSURL *> *))handler
{
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowsMultipleSelection = parameters.allowsMultipleSelection;
    panel.canChooseDirectories = parameters.allowsDirectories;
    [self enqueueDialog:^(BOOL present) {
        if (!present) {
            handler(nil);
            return;
        }
        self.sheet = panel;
        [panel beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse response) {
            handler(response == NSModalResponseOK ? panel.URLs : nil);
            [self sheetEnded];
        }];
    }];
}

@end

bool ca_webview_native_supports_floating(void)
{
    return true;
}

bool ca_webview_native_supported(void)
{
    return true;
}

void ca_webview_native_pump(Ca_Window *window)
{
    (void)window;
}

Ca_WebViewNative *ca_webview_native_create(Ca_Window *window, Ca_WebView *owner,
                                           const Ca_WebViewDesc *desc)
{
    if (![NSThread isMainThread] || !window->platform_handle) return NULL;
    @autoreleasepool {
        NSWindow *nswindow = glfwGetCocoaWindow(window->platform_handle);
        CaWebViewHost *host = [CaWebViewHost new];
        host.owner = owner;
        WKWebViewConfiguration *config = [host makeConfigurationFor:desc];
        if (![host attachToWindow:nswindow configuration:config description:desc]) return NULL;
        return (__bridge_retained Ca_WebViewNative *)host;
    }
}

void ca_webview_native_set_frame(Ca_WebViewNative *native, const Ca_WebViewFrame *frame)
{
    [(CaWebViewHost *)ca_wk_host(native) applyFrame:frame];
}

void ca_webview_native_focus(Ca_WebViewNative *native)
{
    CaWebViewHost *host = (CaWebViewHost *)ca_wk_host(native);
    if (host.window.isKeyWindow && !host.clip.hidden)
        [host.window makeFirstResponder:host.page];
}

void ca_webview_native_blur(Ca_WebViewNative *native)
{
    CaWebViewHost *host = (CaWebViewHost *)ca_wk_host(native);
    if ([host hasFocus]) [host.window makeFirstResponder:host.window.contentView];
}

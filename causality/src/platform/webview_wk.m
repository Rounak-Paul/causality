// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Sol/Causality contributors.

/* webview_wk.m — WKWebView logic shared by the macOS and iOS backends: configuration, JavaScript
   bridge, state observation, navigation policy, loading, evaluation and the common native entry
   points. Platform files provide create/destroy, frame placement, focus, pump and dialogs. */

#import <Foundation/Foundation.h>
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#import <CoreServices/CoreServices.h>
#endif

#include "webview_wk.h"

static NSString *const kBridgeName = @"causality";
static NSString *const kBridgeScript =
    @"Object.defineProperty(window,'causality',{value:Object.freeze({"
     "postMessage:function(m){window.webkit.messageHandlers.causality.postMessage("
     "typeof m==='string'?m:JSON.stringify(m));}}),configurable:false});";

static NSString *const kNotifyName = @"causalityNotify";
static NSString *const kWorldName = @"causality";
static NSString *const kNotificationGrantsKey = @"CaWebViewNotificationGrants";
static const NSUInteger kNotificationHistory = 100;
static const NSUInteger kNotificationTextMax = 512;

/* The web Notification interface. %@ is a JSON array of origins already permitted; it is
   consulted before any page script runs and never exposed to the page. */
static NSString *const kNotifyScript =
    @"(function(granted){"
     "var port=window.webkit&&window.webkit.messageHandlers.causalityNotify;"
     "if(!window.isSecureContext||!port)return;"
     "var state=granted.indexOf(location.origin)<0?'default':'granted';"
     "var live=new Map(),count=0,session=Math.random().toString(36).slice(2);"
     "function fire(n,type){var e=new Event(type);n.dispatchEvent(e);"
     "if(typeof n['on'+type]==='function')n['on'+type].call(n,e);}"
     "class Notification extends EventTarget{"
     "constructor(title,options){if(!arguments.length)throw new TypeError('A title is required.');"
     "super();options=options||{};this.title=String(title);this.body=String(options.body||'');"
     "this.tag=String(options.tag||'');this.icon=String(options.icon||'');"
     "this.data=options.data===undefined?null:options.data;"
     "this.onclick=this.onshow=this.onerror=this.onclose=null;"
     "var self=this,id=session+':'+(++count);this._id=id;live.set(id,this);"
     "if(live.size>50)live.delete(live.keys().next().value);"
     "port.postMessage({type:'show',id:id,title:this.title,body:this.body})"
     ".then(function(shown){fire(self,shown?'show':'error');});}"
     "close(){if(live.delete(this._id))fire(this,'close');}"
     "static get permission(){return state;}"
     "static get maxActions(){return 0;}"
     "static requestPermission(callback){return port.postMessage({type:'request'})"
     ".then(function(value){state=value;if(callback)callback(value);return value;});}}"
     "Object.defineProperty(window,'Notification',{value:Notification,writable:true,configurable:true});"
     "Object.defineProperty(window,'__causalityNotificationClick',{value:function(id){"
     "var n=live.get(id);if(n){window.focus();fire(n,'click');}}});"
     "if(window.ServiceWorkerRegistration)ServiceWorkerRegistration.prototype.showNotification="
     "function(title,options){if(state!=='granted')"
     "return Promise.reject(new TypeError('Notifications are not permitted.'));"
     "new Notification(title,options);return Promise.resolve();};"
     "})(%@);";

/* Advances whenever grants change, so pages rebuild their notification script. */
static NSUInteger grant_generation = 1;

NSString *ca_wk_origin_text(WKSecurityOrigin *origin)
{
    NSString *text = [NSString stringWithFormat:@"%@://%@", origin.protocol, origin.host];
    return origin.port ? [text stringByAppendingFormat:@":%ld", (long)origin.port] : text;
}

BOOL ca_wk_has_grant(NSString *key, NSString *entry)
{
    return [[[NSUserDefaults standardUserDefaults] stringArrayForKey:key] containsObject:entry];
}

void ca_wk_add_grant(NSString *key, NSString *entry)
{
    if (ca_wk_has_grant(key, entry)) return;
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    NSArray<NSString *> *granted = [defaults stringArrayForKey:key] ?: @[];
    [defaults setObject:[granted arrayByAddingObject:entry] forKey:key];
    ++grant_generation;
}

static void *const kObserverContext = (void *)&kObserverContext;

/* WebKit's legacy code for a navigation replaced by a policy decision, such as a download. */
static const NSInteger kFrameLoadInterrupted = 102;

@implementation CaWebViewMessageProxy
- (void)userContentController:(WKUserContentController *)controller
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    CaWebKitHost *host = self.host;
    if (!host || !message.frameInfo.isMainFrame || ![message.body isKindOfClass:[NSString class]])
        return;
    [host publish:CA_WEBVIEW_EVENT_MESSAGE detail:message.body];
}
@end

/** Receives isolated script messages and notification requests without retaining the host. */
API_AVAILABLE(macos(11.0), ios(14.0))
@interface CaWebViewServiceProxy : NSObject <WKScriptMessageHandler, WKScriptMessageHandlerWithReply>
@property (nonatomic, weak) CaWebKitHost *host;
@end

@interface CaWebKitHost ()
- (void)publishIsolated:(NSString *)message origin:(NSString *)origin;
- (void)handleNotification:(WKScriptMessage *)message reply:(void (^)(id, NSString *))reply;
@end

@implementation CaWebViewServiceProxy
- (void)userContentController:(WKUserContentController *)controller
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    if (!message.frameInfo.isMainFrame || ![message.body isKindOfClass:[NSString class]]) return;
    [self.host publishIsolated:message.body
                        origin:ca_wk_origin_text(message.frameInfo.securityOrigin)];
}

- (void)userContentController:(WKUserContentController *)controller
      didReceiveScriptMessage:(WKScriptMessage *)message
                 replyHandler:(void (^)(id, NSString *))reply
{
    CaWebKitHost *host = self.host;
    if (host) [host handleNotification:message reply:reply];
    else reply(nil, @"The page is closing.");
}
@end

/** Saves one download to the user's Downloads folder, outliving the view that started it. */
API_AVAILABLE(macos(11.3), ios(14.5))
@interface CaWebViewDownload : NSObject <WKDownloadDelegate>
@property (nonatomic, weak) CaWebKitHost *host;
@property (nonatomic, strong) WKWebView *source;
@property (nonatomic, strong) WKDownload *download;
@property (nonatomic, strong) NSURL *destination;
+ (void)track:(WKDownload *)download host:(CaWebKitHost *)host;
@end

/** Returns a path in directory for name that does not replace an existing file. */
static NSURL *unused_destination(NSURL *directory, NSString *name)
{
    NSString *safe = name.lastPathComponent;
    if (!safe.length || [safe hasPrefix:@"."] || [safe isEqualToString:@"/"])
        safe = [@"download" stringByAppendingString:safe.length && [safe hasPrefix:@"."] ? safe : @""];
    NSString *stem = safe.stringByDeletingPathExtension;
    NSString *extension = safe.pathExtension;
    NSURL *candidate = [directory URLByAppendingPathComponent:safe];
    for (NSUInteger copy = 1; [[NSFileManager defaultManager] fileExistsAtPath:candidate.path]; ++copy) {
        NSString *next = [NSString stringWithFormat:@"%@ (%lu)", stem, (unsigned long)copy];
        if (extension.length) next = [next stringByAppendingPathExtension:extension];
        candidate = [directory URLByAppendingPathComponent:next];
    }
    return candidate;
}

@implementation CaWebViewDownload

/** Downloads in progress, retained until each reports its outcome. */
+ (NSMutableSet<CaWebViewDownload *> *)active
{
    static NSMutableSet<CaWebViewDownload *> *active;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ active = [NSMutableSet set]; });
    return active;
}

/** Take over a download started by host's page. */
+ (void)track:(WKDownload *)download host:(CaWebKitHost *)host
{
    CaWebViewDownload *tracker = [CaWebViewDownload new];
    tracker.host = host;
    tracker.source = host.page;
    tracker.download = download;
    download.delegate = tracker;
    [[self active] addObject:tracker];
}

- (void)download:(WKDownload *)download
decideDestinationUsingResponse:(NSURLResponse *)response
 suggestedFilename:(NSString *)suggestedFilename
 completionHandler:(void (^)(NSURL *))handler
{
    NSURL *directory = [[NSFileManager defaultManager] URLsForDirectory:NSDownloadsDirectory
                                                              inDomains:NSUserDomainMask].firstObject;
    if (!directory) {
        handler(nil);
        [self finishWith:CA_WEBVIEW_EVENT_DOWNLOAD_FAILED detail:@"No Downloads folder is available."];
        return;
    }
    self.destination = unused_destination(directory, suggestedFilename);
    handler(self.destination);
    [self.host publish:CA_WEBVIEW_EVENT_DOWNLOAD_STARTED detail:self.destination.path];
}

- (void)downloadDidFinish:(WKDownload *)download
{
#if TARGET_OS_OSX
    [self.destination setResourceValue:@{(__bridge NSString *)kLSQuarantineTypeKey:
                                             (__bridge NSString *)kLSQuarantineTypeWebDownload}
                                forKey:NSURLQuarantinePropertiesKey
                                 error:nil];
#endif
    [self finishWith:CA_WEBVIEW_EVENT_DOWNLOAD_FINISHED detail:self.destination.path];
}

- (void)download:(WKDownload *)download didFailWithError:(NSError *)error resumeData:(NSData *)resumeData
{
    [self finishWith:CA_WEBVIEW_EVENT_DOWNLOAD_FAILED detail:error.localizedDescription];
}

/** Report the outcome and release this download. */
- (void)finishWith:(Ca_WebViewEventType)type detail:(NSString *)detail
{
    CaWebViewDownload *guard __attribute__((objc_precise_lifetime)) = self;
    [[CaWebViewDownload active] removeObject:guard];
    [self.host publish:type detail:detail];
}

@end

@implementation CaWebKitHost

+ (NSArray<NSString *> *)observedKeys
{
    return @[@"title", @"URL", @"estimatedProgress", @"canGoBack", @"canGoForward"];
}

- (WKWebViewConfiguration *)makeConfigurationFor:(const Ca_WebViewDesc *)desc
{
    WKWebViewConfiguration *config = [WKWebViewConfiguration new];
    self.documentScript = desc->init_script ? [NSString stringWithUTF8String:desc->init_script] : nil;
    self.isolatedScript = desc->isolated_script
        ? [NSString stringWithUTF8String:desc->isolated_script] : nil;
    self.devtools = desc->devtools;
    NSString *application = desc->application_name
        ? [NSString stringWithUTF8String:desc->application_name] : nil;
    if (application)
        config.applicationNameForUserAgent = application;
    if (desc->devtools)
        [config.preferences setValue:@YES forKey:@"developerExtrasEnabled"];
    [self installScriptsOn:config];
    return config;
}

- (void)installScriptsOn:(WKWebViewConfiguration *)config
{
    WKUserContentController *controller = [WKUserContentController new];
    CaWebViewMessageProxy *proxy = [CaWebViewMessageProxy new];
    proxy.host = self;
    [controller addScriptMessageHandler:proxy name:kBridgeName];
    if (@available(macOS 11.0, iOS 14.0, *)) {
        CaWebViewServiceProxy *service = [CaWebViewServiceProxy new];
        service.host = self;
        [controller addScriptMessageHandlerWithReply:service
                                        contentWorld:WKContentWorld.pageWorld name:kNotifyName];
        if (self.isolatedScript)
            [controller addScriptMessageHandler:service
                                   contentWorld:[WKContentWorld worldWithName:kWorldName]
                                           name:kBridgeName];
    }
    config.userContentController = controller;
    self.controller = controller;
    self.proxy = proxy;
    self.notifications = [NSMutableDictionary dictionary];
    [self addUserScripts];
}

/** Install every document-start script, reflecting the current notification grants. */
- (void)addUserScripts
{
    WKUserContentController *controller = self.controller;
    self.scriptGeneration = grant_generation;
    [controller addUserScript:[[WKUserScript alloc]
        initWithSource:kBridgeScript
         injectionTime:WKUserScriptInjectionTimeAtDocumentStart
      forMainFrameOnly:YES]];
    if (@available(macOS 11.0, iOS 14.0, *)) {
        NSArray *granted = [[NSUserDefaults standardUserDefaults]
            stringArrayForKey:kNotificationGrantsKey] ?: @[];
        NSData *data = [NSJSONSerialization dataWithJSONObject:granted options:0 error:nil];
        NSString *list = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding]
                              : @"[]";
        [controller addUserScript:[[WKUserScript alloc]
            initWithSource:[NSString stringWithFormat:kNotifyScript, list]
             injectionTime:WKUserScriptInjectionTimeAtDocumentStart
          forMainFrameOnly:NO]];
        if (self.isolatedScript)
            [controller addUserScript:[[WKUserScript alloc]
                initWithSource:self.isolatedScript
                 injectionTime:WKUserScriptInjectionTimeAtDocumentStart
              forMainFrameOnly:YES
                inContentWorld:[WKContentWorld worldWithName:kWorldName]]];
    }
    if (self.documentScript)
        [controller addUserScript:[[WKUserScript alloc]
            initWithSource:self.documentScript
             injectionTime:WKUserScriptInjectionTimeAtDocumentStart
          forMainFrameOnly:NO]];
}

/** Rebuild the user scripts when grants have changed since they were installed. */
- (void)refreshUserScripts
{
    if (self.scriptGeneration == grant_generation) return;
    [self.controller removeAllUserScripts];
    [self addUserScripts];
}

- (void)askUser:(NSString *)question frame:(WKFrameInfo *)frame completion:(void (^)(BOOL))completion
{
    completion(NO);
}

/** Forward an isolated script message with the sender's origin. */
- (void)publishIsolated:(NSString *)message origin:(NSString *)origin
{
    CaWebKitHost *guard __attribute__((objc_precise_lifetime)) = self;
    (void)guard;
    if (!self.owner) return;
    Ca_WebViewState state = [self state];
    ca_webview_host_isolated_message(self.owner, &state, origin.UTF8String, message.UTF8String);
}

/** Origins the user has refused since launch; they are not asked again until the next one. */
+ (NSMutableSet<NSString *> *)refusedNotifications
{
    static NSMutableSet<NSString *> *refused;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ refused = [NSMutableSet set]; });
    return refused;
}

/** Answer a page's permission request or forward its notification. reply runs exactly once. */
- (void)handleNotification:(WKScriptMessage *)message
                     reply:(void (^)(id, NSString *))reply API_AVAILABLE(macos(11.0), ios(14.0))
{
    NSDictionary *body = [message.body isKindOfClass:NSDictionary.class] ? message.body : nil;
    NSString *type = body[@"type"];
    WKSecurityOrigin *origin = message.frameInfo.securityOrigin;
    NSString *site = ca_wk_origin_text(origin);
    BOOL secure = [origin.protocol isEqualToString:@"https"] ||
        [@[@"localhost", @"127.0.0.1", @"::1"] containsObject:origin.host];
    BOOL granted = secure && ca_wk_has_grant(kNotificationGrantsKey, site);

    if ([type isEqual:@"request"]) {
        if (granted) {
            reply(@"granted", nil);
        } else if (!secure || [[CaWebKitHost refusedNotifications] containsObject:site]) {
            reply(@"denied", nil);
        } else {
            NSString *question = [NSString stringWithFormat:
                @"Allow \u201c%@\u201d to send you notifications?", origin.host];
            [self askUser:question frame:message.frameInfo completion:^(BOOL allowed) {
                if (allowed) {
                    ca_wk_add_grant(kNotificationGrantsKey, site);
                    [self refreshUserScripts];
                } else if (!self.tornDown) {
                    [[CaWebKitHost refusedNotifications] addObject:site];
                }
                reply(allowed ? @"granted" : @"denied", nil);
            }];
        }
        return;
    }

    NSString *identifier = body[@"id"];
    NSString *title = body[@"title"];
    NSString *text = body[@"body"];
    if (![type isEqual:@"show"] || !granted || !self.owner ||
        ![identifier isKindOfClass:NSString.class] || ![title isKindOfClass:NSString.class] ||
        ![text isKindOfClass:NSString.class]) {
        reply(@NO, nil);
        return;
    }
    static uint64_t next;
    uint64_t number = ++next;
    self.notifications[@(number)] = @[message.frameInfo, identifier];
    if (self.notifications.count > kNotificationHistory) {
        NSArray<NSNumber *> *oldest = [self.notifications.allKeys
            sortedArrayUsingSelector:@selector(compare:)];
        [self.notifications removeObjectForKey:oldest.firstObject];
    }
    if (title.length > kNotificationTextMax)
        title = [title substringWithRange:
            [title rangeOfComposedCharacterSequencesForRange:NSMakeRange(0, kNotificationTextMax)]];
    if (text.length > kNotificationTextMax)
        text = [text substringWithRange:
            [text rangeOfComposedCharacterSequencesForRange:NSMakeRange(0, kNotificationTextMax)]];
    reply(@YES, nil);
    CaWebKitHost *guard __attribute__((objc_precise_lifetime)) = self;
    (void)guard;
    Ca_WebViewNotification notification = {
        .id = number, .origin = site.UTF8String, .title = title.UTF8String, .body = text.UTF8String,
    };
    Ca_WebViewState state = [self state];
    ca_webview_host_notification(self.owner, &state, &notification);
}

- (void)adoptPage:(WKWebView *)page description:(const Ca_WebViewDesc *)desc
{
    page.navigationDelegate = self;
    page.UIDelegate = self;
    if (desc && desc->user_agent) {
        NSString *agent = [NSString stringWithUTF8String:desc->user_agent];
        if (agent) page.customUserAgent = agent;
    }
    if (self.devtools) {
        if (@available(macOS 13.3, iOS 16.4, *)) page.inspectable = YES;
    }
    self.page = page;
    for (NSString *key in [CaWebKitHost observedKeys])
        [page addObserver:self forKeyPath:key options:0 context:kObserverContext];
}

- (CaWebKitHost *)makePopupHost:(WKWebViewConfiguration *)configuration
{
    return nil;
}

- (BOOL)moveToWindow:(Ca_Window *)window
{
    return NO;
}

/** Snapshot the page for the host. Strings stay valid for the current autorelease scope. */
- (Ca_WebViewState)state
{
    return (Ca_WebViewState){
        .url            = self.page.URL.absoluteString.UTF8String,
        .title          = self.page.title.UTF8String,
        .progress       = self.page.estimatedProgress,
        .loading        = self.page.loading,
        .can_go_back    = self.page.canGoBack,
        .can_go_forward = self.page.canGoForward,
    };
}

- (BOOL)hasFocus
{
    return NO;
}

- (void)applyZoom:(double)factor
{
    if (@available(macOS 11.0, iOS 14.0, *)) self.page.pageZoom = factor;
}

- (void)publish:(Ca_WebViewEventType)type detail:(NSString *)detail
{
    /* A callback may remove the web view, which releases this host mid-call. */
    CaWebKitHost *guard __attribute__((objc_precise_lifetime)) = self;
    (void)guard;
    if (!self.owner) return;
    Ca_WebViewState state = [self state];
    ca_webview_host_event(self.owner, type, &state, detail.UTF8String);
}

- (void)observeValueForKeyPath:(NSString *)keyPath ofObject:(id)object
                        change:(NSDictionary *)change context:(void *)context
{
    if (context != kObserverContext) {
        [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
        return;
    }
    Ca_WebViewEventType type = CA_WEBVIEW_EVENT_HISTORY_CHANGED;
    if ([keyPath isEqualToString:@"title"])                   type = CA_WEBVIEW_EVENT_TITLE_CHANGED;
    else if ([keyPath isEqualToString:@"URL"])                type = CA_WEBVIEW_EVENT_URL_CHANGED;
    else if ([keyPath isEqualToString:@"estimatedProgress"])  type = CA_WEBVIEW_EVENT_PROGRESS_CHANGED;
    [self publish:type detail:nil];
}

- (void)teardown
{
    _tornDown = YES;
    self.owner = NULL;
    for (NSString *key in [CaWebKitHost observedKeys])
        [self.page removeObserver:self forKeyPath:key context:kObserverContext];
    self.page.navigationDelegate = nil;
    self.page.UIDelegate = nil;
    [self.page stopLoading];
    [self.controller removeScriptMessageHandlerForName:kBridgeName];
    if (@available(macOS 11.0, iOS 14.0, *)) [self.controller removeAllScriptMessageHandlers];
    [self.controller removeAllUserScripts];
    self.proxy.host = nil;
}

#pragma mark WKNavigationDelegate

/** Whether the engine itself can load a URL, as opposed to handing it to another application. */
static BOOL engine_loads(NSURL *url)
{
    NSString *scheme = url.scheme.lowercaseString;
    return !scheme.length || [WKWebView handlesURLScheme:scheme] ||
           [@[@"about", @"blob", @"data", @"file"] containsObject:scheme];
}

- (void)webView:(WKWebView *)webView
decidePolicyForNavigationAction:(WKNavigationAction *)action
decisionHandler:(void (^)(WKNavigationActionPolicy))handler
{
    CaWebKitHost *guard __attribute__((objc_precise_lifetime)) = self;
    (void)guard;
    NSURL *target = action.request.URL;
    if (!engine_loads(target)) {
        handler(WKNavigationActionPolicyCancel);
        if (action.navigationType == WKNavigationTypeLinkActivated)
            [self publish:CA_WEBVIEW_EVENT_EXTERNAL_URL detail:target.absoluteString];
        return;
    }
    if (@available(macOS 11.3, iOS 14.5, *)) {
        if (action.shouldPerformDownload) {
            handler(WKNavigationActionPolicyDownload);
            return;
        }
    }
    if (action.targetFrame.isMainFrame) [self refreshUserScripts];
    if (!self.owner || !action.targetFrame.isMainFrame) {
        handler(WKNavigationActionPolicyAllow);
        return;
    }
    BOOL allowed = ca_webview_host_allow_navigation(self.owner, target.absoluteString.UTF8String);
    handler(allowed ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}

- (void)webView:(WKWebView *)webView
decidePolicyForNavigationResponse:(WKNavigationResponse *)response
decisionHandler:(void (^)(WKNavigationResponsePolicy))handler
{
    if (@available(macOS 11.3, iOS 14.5, *)) {
        NSString *disposition = nil;
        if ([response.response isKindOfClass:[NSHTTPURLResponse class]])
            disposition = ((NSHTTPURLResponse *)response.response).allHeaderFields[@"Content-Disposition"];
        BOOL attachment = [disposition.lowercaseString hasPrefix:@"attachment"];
        if (attachment || !response.canShowMIMEType) {
            handler(WKNavigationResponsePolicyDownload);
            return;
        }
    }
    handler(WKNavigationResponsePolicyAllow);
}

- (void)webView:(WKWebView *)webView
navigationAction:(WKNavigationAction *)action
didBecomeDownload:(WKDownload *)download API_AVAILABLE(macos(11.3), ios(14.5))
{
    [CaWebViewDownload track:download host:self];
}

- (void)webView:(WKWebView *)webView
navigationResponse:(WKNavigationResponse *)response
didBecomeDownload:(WKDownload *)download API_AVAILABLE(macos(11.3), ios(14.5))
{
    [CaWebViewDownload track:download host:self];
}

- (void)webView:(WKWebView *)webView didStartProvisionalNavigation:(WKNavigation *)navigation
{
    [self publish:CA_WEBVIEW_EVENT_LOAD_STARTED detail:nil];
}

- (void)webView:(WKWebView *)webView didFinishNavigation:(WKNavigation *)navigation
{
    [self publish:CA_WEBVIEW_EVENT_LOAD_FINISHED detail:nil];
}

- (void)reportFailure:(NSError *)error
{
    if ([error.domain isEqualToString:NSURLErrorDomain] && error.code == NSURLErrorCancelled) return;
    if ([error.domain isEqualToString:@"WebKitErrorDomain"] &&
        error.code == kFrameLoadInterrupted) return;
    [self publish:CA_WEBVIEW_EVENT_LOAD_FAILED detail:error.localizedDescription];
}

- (void)webView:(WKWebView *)webView didFailNavigation:(WKNavigation *)navigation
      withError:(NSError *)error
{
    [self reportFailure:error];
}

- (void)webView:(WKWebView *)webView didFailProvisionalNavigation:(WKNavigation *)navigation
      withError:(NSError *)error
{
    [self reportFailure:error];
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView *)webView
{
    [self publish:CA_WEBVIEW_EVENT_PROCESS_TERMINATED detail:nil];
}

#pragma mark WKUIDelegate

- (WKWebView *)webView:(WKWebView *)webView
createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
   forNavigationAction:(WKNavigationAction *)action
        windowFeatures:(WKWindowFeatures *)features
{
    NSURL *target = action.request.URL;
    if (!self.owner || !engine_loads(target)) return nil;
    CaWebKitHost *guard __attribute__((objc_precise_lifetime)) = self;
    (void)guard;
    CaWebKitHost *popup = [self makePopupHost:configuration];
    WKWebView *page = popup.page;
    Ca_WebViewState state = [self state];
    ca_webview_host_new_window(self.owner, &state, target.absoluteString.UTF8String,
                               popup ? (__bridge_retained Ca_WebViewNative *)popup : NULL);
    return popup.tornDown ? nil : page;
}

- (void)webViewDidClose:(WKWebView *)webView
{
    [self publish:CA_WEBVIEW_EVENT_CLOSE_REQUESTED detail:nil];
}

@end

/** Convert a JavaScript completion value to JSON text, "null" when it has no JSON form. */
static NSString *json_text(id value)
{
    if (!value || value == [NSNull null]) return @"null";
    @try {
        BOOL fragment = [value isKindOfClass:[NSString class]] || [value isKindOfClass:[NSNumber class]];
        if (!fragment && ![NSJSONSerialization isValidJSONObject:value]) return @"null";
        NSData *data = [NSJSONSerialization dataWithJSONObject:value
                                                       options:NSJSONWritingFragmentsAllowed
                                                         error:nil];
        NSString *text = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
        return text ?: @"null";
    } @catch (NSException *exception) {
        return @"null";
    }
}

/** Describe a failed script, preferring the page's own exception message. */
static NSString *script_error_text(NSError *error)
{
    NSString *message = error.userInfo[@"WKJavaScriptExceptionMessage"];
    return message ?: error.localizedDescription;
}

void ca_webview_native_destroy(Ca_WebViewNative *native)
{
    if (!native) return;
    CaWebKitHost *host = (__bridge_transfer CaWebKitHost *)native;
    [host teardown];
}

void ca_webview_native_forget_permissions(void)
{
    NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
    [defaults removeObjectForKey:kCaptureGrantsKey];
    [defaults removeObjectForKey:kNotificationGrantsKey];
    [[CaWebKitHost refusedNotifications] removeAllObjects];
    ++grant_generation;
}

bool ca_webview_native_eval_isolated(Ca_WebViewNative *native, const char *script)
{
    CaWebKitHost *host = ca_wk_host(native);
    NSString *source = [NSString stringWithUTF8String:script];
    if (!source || !host.isolatedScript) return false;
    if (@available(macOS 11.0, iOS 14.0, *)) {
        [host.page evaluateJavaScript:source inFrame:nil
                       inContentWorld:[WKContentWorld worldWithName:kWorldName]
                    completionHandler:nil];
        return true;
    }
    return false;
}

size_t ca_webview_native_save_state(const Ca_WebViewNative *native, void *buffer, size_t capacity)
{
    if (@available(macOS 12.0, iOS 15.0, *)) {
        id state = ca_wk_host(native).page.interactionState;
        if (![state isKindOfClass:NSData.class]) return 0;
        NSData *data = state;
        if (buffer && capacity >= data.length) memcpy(buffer, data.bytes, data.length);
        return data.length;
    }
    return 0;
}

bool ca_webview_native_restore_state(Ca_WebViewNative *native, const void *state, size_t size)
{
    if (@available(macOS 12.0, iOS 15.0, *)) {
        WKWebView *page = ca_wk_host(native).page;
        page.interactionState = [NSData dataWithBytes:state length:size];
        return page.backForwardList.currentItem != nil;
    }
    return false;
}

void ca_webview_native_notification_clicked(Ca_WebViewNative *native, uint64_t id)
{
    CaWebKitHost *host = ca_wk_host(native);
    NSArray *record = host.notifications[@(id)];
    if (!record) return;
    if (@available(macOS 11.0, iOS 14.0, *)) {
        [host.page callAsyncJavaScript:@"window.__causalityNotificationClick?.(id);"
                             arguments:@{@"id": record[1]}
                               inFrame:record[0]
                        inContentWorld:WKContentWorld.pageWorld
                     completionHandler:nil];
    }
}

bool ca_webview_native_adopt(Ca_WebViewNative *native, Ca_Window *window, Ca_WebView *owner)
{
    CaWebKitHost *host = ca_wk_host(native);
    if (!host || host.owner || ![host moveToWindow:window]) return false;
    host.owner = owner;
    Ca_WebViewState state = [host state];
    ca_webview_host_state(owner, &state);
    return true;
}

bool ca_webview_native_load_url(Ca_WebViewNative *native, const char *url)
{
    NSString *text = [NSString stringWithUTF8String:url];
    NSURL *target = text ? [NSURL URLWithString:text] : nil;
    if (!target || target.scheme.length == 0) return false;
    WKWebView *page = ca_wk_host(native).page;
    if (target.isFileURL) {
        BOOL directory = NO;
        [[NSFileManager defaultManager] fileExistsAtPath:target.path isDirectory:&directory];
        NSURL *readable = directory ? target : [target URLByDeletingLastPathComponent];
        return [page loadFileURL:target allowingReadAccessToURL:readable] != nil;
    }
    return [page loadRequest:[NSURLRequest requestWithURL:target]] != nil;
}

bool ca_webview_native_load_html(Ca_WebViewNative *native, const char *html, const char *base_url)
{
    NSString *source = [NSString stringWithUTF8String:html];
    if (!source) return false;
    NSString *base = base_url ? [NSString stringWithUTF8String:base_url] : nil;
    NSURL *baseURL = base ? [NSURL URLWithString:base] : nil;
    return [ca_wk_host(native).page loadHTMLString:source baseURL:baseURL] != nil;
}

void ca_webview_native_reload(Ca_WebViewNative *native)
{
    [ca_wk_host(native).page reload];
}

void ca_webview_native_stop(Ca_WebViewNative *native)
{
    [ca_wk_host(native).page stopLoading];
}

void ca_webview_native_go_back(Ca_WebViewNative *native)
{
    [ca_wk_host(native).page goBack];
}

void ca_webview_native_go_forward(Ca_WebViewNative *native)
{
    [ca_wk_host(native).page goForward];
}

void ca_webview_native_set_zoom(Ca_WebViewNative *native, double factor)
{
    [ca_wk_host(native) applyZoom:factor];
}

bool ca_webview_native_eval(Ca_WebViewNative *native, const char *script,
                            Ca_WebViewEvalFn on_result, void *user_data)
{
    NSString *source = [NSString stringWithUTF8String:script];
    if (!source) return false;
    CaWebKitHost *host = ca_wk_host(native);
    if (!on_result) {
        [host.page evaluateJavaScript:source completionHandler:nil];
        return true;
    }
    [host.page evaluateJavaScript:source completionHandler:^(id result, NSError *error) {
        Ca_WebView *owner = host.owner;
        if (!owner) return;
        NSString *text = error ? script_error_text(error) : json_text(result);
        ca_webview_host_eval_done(owner, on_result, user_data, error == nil, text.UTF8String);
    }];
    return true;
}

bool ca_webview_native_has_focus(const Ca_WebViewNative *native)
{
    return [ca_wk_host(native) hasFocus];
}

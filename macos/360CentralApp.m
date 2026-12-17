// 360Central macOS Native Wrapper (Cocoa + WKWebView)
// Spawns the bundled PyInstaller Flask backend on a free loopback port, waits for
// /api/health, hosts the web UI inside WKWebView, and tears down the child process on quit.

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <arpa/inet.h>
#import <netinet/in.h>
#import <sys/socket.h>
#import <unistd.h>
#import <signal.h>

@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate>
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) WKWebView *webView;
@property (nonatomic, strong) NSTask *backendTask;
@property (nonatomic, strong) NSTimer *healthTimer;
@property (nonatomic, strong) NSURLSession *urlSession;
@property (nonatomic, assign) uint16_t port;
@property (nonatomic, assign) NSInteger healthAttempts;
@property (nonatomic, assign) BOOL backendReady;
@property (nonatomic, copy) NSString *logPath;
@property (nonatomic, copy) NSString *dataDir;
@property (nonatomic, copy) NSString *downloadsDir;
@end

@implementation AppDelegate

- (uint16_t)pickFreePort {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    // Prefer deterministic loopback port so browser permissions & local state stay stable
    for (uint16_t cand = 51360; cand < 51400; cand++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) continue;
        int reuse = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        addr.sin_port = htons(cand);
        int ok = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
        close(fd);
        if (ok == 0) return cand;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 51360;
    addr.sin_port = htons(0);
    uint16_t port = 51360;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (getsockname(fd, (struct sockaddr *)&addr, &len) == 0) {
            port = ntohs(addr.sin_port);
        }
    }
    close(fd);
    return port;
}

- (void)setupMenuBar {
    NSMenu *mainMenu = [[NSMenu alloc] init];

    // App Menu
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    NSMenu *appMenu = [[NSMenu alloc] initWithTitle:@"360Central"];
    [appMenu addItemWithTitle:@"About 360Central" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Open in Default Browser" action:@selector(openInBrowser:) keyEquivalent:@"b"];

    NSMenuItem *dlItem = [[NSMenuItem alloc] initWithTitle:@"Open Downloads Folder" action:@selector(openDownloadsFolder:) keyEquivalent:@"D"];
    [dlItem setKeyEquivalentModifierMask:(NSEventModifierFlagCommand | NSEventModifierFlagShift)];
    [appMenu addItem:dlItem];

    [appMenu addItemWithTitle:@"Open Data Folder" action:@selector(openDataFolder:) keyEquivalent:@""];
    [appMenu addItemWithTitle:@"View Backend Log" action:@selector(openBackendLog:) keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Hide 360Central" action:@selector(hide:) keyEquivalent:@"h"];
    [appMenu addItemWithTitle:@"Quit 360Central" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:appMenu];
    [mainMenu addItem:appItem];

    // Edit Menu (needed for Cut/Copy/Paste/Select All shortcuts in WKWebView)
    NSMenuItem *editItem = [[NSMenuItem alloc] init];
    NSMenu *editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [editMenu addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    NSMenuItem *redoItem = [[NSMenuItem alloc] initWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
    [redoItem setKeyEquivalentModifierMask:(NSEventModifierFlagCommand | NSEventModifierFlagShift)];
    [editMenu addItem:redoItem];
    [editMenu addItem:[NSMenuItem separatorItem]];
    [editMenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [editMenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [editMenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [editMenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    [editItem setSubmenu:editMenu];
    [mainMenu addItem:editItem];

    // View Menu
    NSMenuItem *viewItem = [[NSMenuItem alloc] init];
    NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
    [viewMenu addItemWithTitle:@"Reload" action:@selector(reloadWebView:) keyEquivalent:@"r"];
    [viewMenu addItem:[NSMenuItem separatorItem]];
    [viewMenu addItemWithTitle:@"Actual Size" action:@selector(resetZoom:) keyEquivalent:@"0"];
    [viewMenu addItemWithTitle:@"Zoom In" action:@selector(zoomIn:) keyEquivalent:@"+"];
    [viewMenu addItemWithTitle:@"Zoom Out" action:@selector(zoomOut:) keyEquivalent:@"-"];
    [viewMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem *fsItem = [[NSMenuItem alloc] initWithTitle:@"Toggle Full Screen" action:@selector(toggleFullScreen:) keyEquivalent:@"f"];
    [fsItem setKeyEquivalentModifierMask:(NSEventModifierFlagCommand | NSEventModifierFlagControl)];
    [viewMenu addItem:fsItem];
    [viewItem setSubmenu:viewMenu];
    [mainMenu addItem:viewItem];

    // Window Menu
    NSMenuItem *winItem = [[NSMenuItem alloc] init];
    NSMenu *winMenu = [[NSMenu alloc] initWithTitle:@"Window"];
    [winMenu addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [winMenu addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [winMenu addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [winItem setSubmenu:winMenu];
    [mainMenu addItem:winItem];

    [NSApp setMainMenu:mainMenu];
    [NSApp setWindowsMenu:winMenu];
}

- (void)showSplashPage {
    NSString *logoTag = @"";
    NSString *resPath = [[NSBundle mainBundle] resourcePath];
    NSString *logoPath = [resPath stringByAppendingPathComponent:@"backend/_internal/static/app_logo.png"];
    NSData *logoData = [NSData dataWithContentsOfFile:logoPath];
    if (logoData.length > 0) {
        NSString *b64 = [logoData base64EncodedStringWithOptions:0];
        logoTag = [NSString stringWithFormat:@"<img class='logo' src='data:image/png;base64,%@' alt='360Central'>", b64];
    }
    NSString *html = [NSString stringWithFormat:
        @"<!doctype html><html><head><meta charset='utf-8'>"
        "<style>body{margin:0;height:100vh;display:flex;flex-direction:column;align-items:center;justify-content:center;"
        "background:#0d1117;color:#e6edf3;font-family:-apple-system,BlinkMacSystemFont,sans-serif;}"
        ".logo{max-width:230px;width:62%%;height:auto;margin-bottom:20px;display:block;}"
        ".spin{width:30px;height:30px;border:3px solid #30363d;border-top-color:#3fb950;border-radius:50%%;animation:s .7s linear infinite;margin-bottom:14px;}"
        "@keyframes s{to{transform:rotate(360deg)}}p{color:#8b949e;font-size:13px;margin:6px 0 0;}</style></head>"
        "<body>%@<div class='spin'></div><strong>Starting 360Central...</strong><p>Initializing local library &amp; tools</p></body></html>",
        logoTag];
    [self.webView loadHTMLString:html baseURL:nil];
}

- (NSString *)escapeHTML:(NSString *)src {
    NSString *s = src ?: @"";
    s = [s stringByReplacingOccurrencesOfString:@"&" withString:@"&amp;"];
    s = [s stringByReplacingOccurrencesOfString:@"<" withString:@"&lt;"];
    s = [s stringByReplacingOccurrencesOfString:@">" withString:@"&gt;"];
    return s;
}

- (void)showErrorPage:(NSString *)title detail:(NSString *)detail {
    NSString *logText = [NSString stringWithContentsOfFile:self.logPath encoding:NSUTF8StringEncoding error:nil] ?: @"(no backend log output)";
    if (logText.length > 4000) {
        logText = [logText substringFromIndex:logText.length - 4000];
    }
    NSString *html = [NSString stringWithFormat:
        @"<!doctype html><html><head><meta charset='utf-8'>"
        "<style>body{margin:0;padding:36px;background:#0d1117;color:#e6edf3;font-family:-apple-system,sans-serif;}"
        ".card{max-width:760px;margin:40px auto;background:#161b22;border:1px solid #30363d;border-radius:12px;padding:24px;}"
        "h2{margin:0 0 8px;color:#f85149;}p{color:#8b949e;font-size:14px;}pre{background:#0d1117;border:1px solid #30363d;"
        "border-radius:8px;padding:12px;overflow:auto;max-height:300px;font-size:12px;color:#c9d1d9;}"
        "a.btn{display:inline-block;margin-top:12px;padding:8px 16px;background:#58a6ff;color:#fff;text-decoration:none;border-radius:8px;font-weight:600;}</style></head>"
        "<body><div class='card'><h2>%@</h2><p>%@</p><pre>%@</pre>"
        "<a class='btn' href='c360://retry'>Retry Launch</a></div></body></html>",
        [self escapeHTML:title], [self escapeHTML:detail], [self escapeHTML:logText]];
    [self.webView loadHTMLString:html baseURL:nil];
}

- (void)launchBackend {
    [self stopBackend];
    self.backendReady = NO;
    self.healthAttempts = 0;
    self.port = [self pickFreePort];

    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *logsDir = [self.logPath stringByDeletingLastPathComponent];
    [fm createDirectoryAtPath:logsDir withIntermediateDirectories:YES attributes:nil error:nil];
    [fm createDirectoryAtPath:self.dataDir withIntermediateDirectories:YES attributes:nil error:nil];
    [fm createDirectoryAtPath:self.downloadsDir withIntermediateDirectories:YES attributes:nil error:nil];

    [fm createFileAtPath:self.logPath contents:[NSData data] attributes:nil];
    NSFileHandle *logHandle = [NSFileHandle fileHandleForWritingAtPath:self.logPath];

    NSString *envBin = [[[NSProcessInfo processInfo] environment] objectForKey:@"C360_BACKEND_BIN"];
    NSString *resPath = [[NSBundle mainBundle] resourcePath];
    NSString *backendPath = envBin.length > 0 ? envBin : [resPath stringByAppendingPathComponent:@"backend/c360_backend"];

    if (![fm isExecutableFileAtPath:backendPath]) {
        [self showErrorPage:@"Backend Missing" detail:[NSString stringWithFormat:@"Executable not found at %@", backendPath]];
        return;
    }

    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:backendPath];
    task.currentDirectoryURL = [NSURL fileURLWithPath:[backendPath stringByDeletingLastPathComponent]];

    NSMutableDictionary *env = [NSMutableDictionary dictionaryWithDictionary:[[NSProcessInfo processInfo] environment]];
    env[@"C360_MACOS_APP"] = @"1";
    env[@"C360_PORT"] = [NSString stringWithFormat:@"%u", self.port];
    env[@"PORT"] = [NSString stringWithFormat:@"%u", self.port];
    env[@"C360_PARENT_PID"] = [NSString stringWithFormat:@"%d", getpid()];
    env[@"C360_DATA_DIR"] = self.dataDir;
    env[@"C360_DOWNLOAD_DIR"] = self.downloadsDir;
    env[@"PYTHONUNBUFFERED"] = @"1";
    env[@"PATH"] = @"/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin";
    task.environment = env;

    if (logHandle) {
        task.standardOutput = logHandle;
        task.standardError = logHandle;
    }

    NSError *err = nil;
    if (![task launchAndReturnError:&err]) {
        [self showErrorPage:@"Failed to Start Backend" detail:(err.localizedDescription ?: @"Unknown launch error")];
        return;
    }
    self.backendTask = task;

    [self showSplashPage];
    [self.healthTimer invalidate];
    self.healthTimer = [NSTimer scheduledTimerWithTimeInterval:0.15 target:self selector:@selector(pollHealth:) userInfo:nil repeats:YES];
}

- (void)pollHealth:(NSTimer *)timer {
    if (self.backendReady) {
        [timer invalidate];
        return;
    }
    if (self.backendTask && !self.backendTask.isRunning) {
        [timer invalidate];
        [self showErrorPage:@"360Central Backend Exited Unexpectedly"
                     detail:[NSString stringWithFormat:@"Process exited with status %d.", self.backendTask.terminationStatus]];
        return;
    }

    self.healthAttempts += 1;
    if (self.healthAttempts > 200) {
        [timer invalidate];
        [self showErrorPage:@"Startup Timeout" detail:@"Local Flask server did not respond within 30 seconds."];
        return;
    }

    NSURL *healthURL = [NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%u/api/health", self.port]];
    NSURLSessionDataTask *probe = [self.urlSession dataTaskWithURL:healthURL completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        NSHTTPURLResponse *http = (NSHTTPURLResponse *)response;
        if (!error && http.statusCode == 200) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!self.backendReady) {
                    self.backendReady = YES;
                    [self.healthTimer invalidate];
                    self.healthTimer = nil;
                    NSURL *appURL = [NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%u/", self.port]];
                    [self.webView loadRequest:[NSURLRequest requestWithURL:appURL]];
                }
            });
        }
    }];
    [probe resume];
}

- (void)stopBackend {
    [self.healthTimer invalidate];
    self.healthTimer = nil;
    if (self.backendTask && self.backendTask.isRunning) {
        pid_t pid = self.backendTask.processIdentifier;
        [self.backendTask terminate];
        for (int i = 0; i < 20 && self.backendTask.isRunning; i++) {
            usleep(50000);
        }
        if (self.backendTask.isRunning && pid > 0) {
            kill(pid, SIGKILL);
        }
    }
    self.backendTask = nil;
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]];

    NSString *home = NSHomeDirectory();
    self.dataDir = [home stringByAppendingPathComponent:@"Library/Application Support/360Central"];
    self.downloadsDir = [home stringByAppendingPathComponent:@"Downloads/360Central"];
    self.logPath = [home stringByAppendingPathComponent:@"Library/Logs/360Central/backend.log"];

    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.timeoutIntervalForRequest = 1.0;
    cfg.timeoutIntervalForResource = 1.5;
    self.urlSession = [NSURLSession sessionWithConfiguration:cfg];

    [self setupMenuBar];

    NSRect frame = NSMakeRect(0, 0, 1320, 860);
    NSUInteger style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    self.window = [[NSWindow alloc] initWithContentRect:frame styleMask:style backing:NSBackingStoreBuffered defer:NO];
    self.window.title = @"360Central";
    self.window.minSize = NSMakeSize(920, 620);
    self.window.backgroundColor = [NSColor colorWithSRGBRed:0.051 green:0.067 blue:0.090 alpha:1.0];
    [self.window setReleasedWhenClosed:NO];
    self.window.delegate = self;
    [self.window center];

    WKWebViewConfiguration *wkCfg = [[WKWebViewConfiguration alloc] init];
    wkCfg.preferences.javaScriptCanOpenWindowsAutomatically = YES;
    wkCfg.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
    self.webView = [[WKWebView alloc] initWithFrame:self.window.contentView.bounds configuration:wkCfg];
    self.webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.webView.navigationDelegate = self;
    self.webView.UIDelegate = self;
    if (@available(macOS 13.3, *)) {
        self.webView.inspectable = YES;
    }

    [self.window.contentView addSubview:self.webView];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    [self launchBackend];
}

- (BOOL)windowShouldClose:(NSWindow *)sender {
    [sender orderOut:nil];
    return NO;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender hasVisibleWindows:(BOOL)flag {
    if (!flag && self.window) {
        [self.window makeKeyAndOrderFront:nil];
    }
    return YES;
}

- (void)applicationWillTerminate:(NSNotification *)notification {
    [self stopBackend];
}

#pragma mark - Menu Actions

- (void)openInBrowser:(id)sender {
    if (!self.backendReady) return;
    NSURL *url = [NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%u/", self.port]];
    [[NSWorkspace sharedWorkspace] openURL:url];
}

- (void)openDownloadsFolder:(id)sender {
    [[NSFileManager defaultManager] createDirectoryAtPath:self.downloadsDir withIntermediateDirectories:YES attributes:nil error:nil];
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:self.downloadsDir]];
}

- (void)openDataFolder:(id)sender {
    [[NSFileManager defaultManager] createDirectoryAtPath:self.dataDir withIntermediateDirectories:YES attributes:nil error:nil];
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:self.dataDir]];
}

- (void)openBackendLog:(id)sender {
    if ([[NSFileManager defaultManager] fileExistsAtPath:self.logPath]) {
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:self.logPath]];
    }
}

- (void)reloadWebView:(id)sender {
    [self.webView reload];
}

- (void)resetZoom:(id)sender {
    self.webView.pageZoom = 1.0;
}

- (void)zoomIn:(id)sender {
    self.webView.pageZoom = MIN(2.0, self.webView.pageZoom + 0.1);
}

- (void)zoomOut:(id)sender {
    self.webView.pageZoom = MAX(0.6, self.webView.pageZoom - 0.1);
}

#pragma mark - WKNavigationDelegate & WKUIDelegate

- (void)webView:(WKWebView *)webView decidePolicyForNavigationAction:(WKNavigationAction *)navigationAction decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
    NSURL *url = navigationAction.request.URL;
    if ([url.scheme isEqualToString:@"c360"] && [url.host isEqualToString:@"retry"]) {
        decisionHandler(WKNavigationActionPolicyCancel);
        [self launchBackend];
        return;
    }
    if (([url.scheme isEqualToString:@"http"] || [url.scheme isEqualToString:@"https"]) &&
        !([url.host isEqualToString:@"127.0.0.1"] || [url.host isEqualToString:@"localhost"])) {
        [[NSWorkspace sharedWorkspace] openURL:url];
        decisionHandler(WKNavigationActionPolicyCancel);
        return;
    }
    decisionHandler(WKNavigationActionPolicyAllow);
}

- (WKWebView *)webView:(WKWebView *)webView createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration forNavigationAction:(WKNavigationAction *)navigationAction windowFeatures:(WKWindowFeatures *)windowFeatures {
    if (navigationAction.request.URL) {
        [[NSWorkspace sharedWorkspace] openURL:navigationAction.request.URL];
    }
    return nil;
}

- (void)webView:(WKWebView *)webView runJavaScriptAlertPanelWithMessage:(NSString *)message initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(void))completionHandler {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = @"360Central";
    alert.informativeText = message ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse returnCode) {
        completionHandler();
    }];
}

- (void)webView:(WKWebView *)webView runJavaScriptConfirmPanelWithMessage:(NSString *)message initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(BOOL))completionHandler {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = @"360Central";
    alert.informativeText = message ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse returnCode) {
        completionHandler(returnCode == NSAlertFirstButtonReturn);
    }];
}

- (void)webView:(WKWebView *)webView runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt defaultText:(NSString *)defaultText initiatedByFrame:(WKFrameInfo *)frame completionHandler:(void (^)(NSString *))completionHandler {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = @"360Central";
    alert.informativeText = prompt ?: @"";
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    NSTextField *input = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 280, 24)];
    input.stringValue = defaultText ?: @"";
    alert.accessoryView = input;
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse returnCode) {
        completionHandler(returnCode == NSAlertFirstButtonReturn ? input.stringValue : nil);
    }];
}

@end

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        AppDelegate *delegate = [[AppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}

/* appwin_mac —— macOS 的应用窗口：NSWindow + WKWebView（与 Windows 版 appwin.c 对等）。
 * 界面还是同一套本机 HTTP 页面；变的只是"显示在哪"。窗口关闭 → web_shutdown_begin
 * （扫描收手、删除线程继续跑完）→ 主循环退出 → web_shutdown_join 等服务彻底结束。 */
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#include "appwin.h"
#include "webserver.h"
#include "pickdir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_url[512];
static NSWindow *g_win;

@interface SonarWinDelegate : NSObject <NSWindowDelegate>
@property (nonatomic, assign) WKWebView *web;
@end

@implementation SonarWinDelegate
- (void)windowWillClose:(NSNotification *)n
{
    (void)n;
    web_shutdown_begin();      /* 停机第一步（不阻塞）：扫描/去重收手、服务循环退出 */
    ds_ui_loop_set(0);
    [NSApp stop:nil];          /* 让 [NSApp run] 返回；清理与 join 都在 run 之后 */
}
- (void)observeValueForKeyPath:(NSString *)keyPath
                       ofObject:(id)object
                         change:(NSDictionary *)change
                        context:(void *)context
{
    (void)object; (void)change; (void)context;
    if ([keyPath isEqualToString:@"title"] && g_win) {
        NSString *t = self.web.title;
        [g_win setTitle:(t && t.length ? t : @"cmchen Sonar")];   /* 窗口标题跟着页面走 */
    }
}
@end

static void build_menu(void)
{
    /* 最小主菜单：没有它连 Cmd-Q 都没有。Quit 走 performClose:（触发 windowWillClose
     * 的优雅停机），不用 terminate:（那会直接 exit，把"等删除收尾"整个跳过）。 */
    NSMenu *bar = [[NSMenu alloc] init];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    [bar addItem:appItem];
    NSMenu *appMenu = [[NSMenu alloc] init];
    NSMenuItem *quit = [[NSMenuItem alloc] initWithTitle:@"退出 cmchen Sonar"
                                                  action:@selector(performClose:)
                                           keyEquivalent:@"q"];
    [appMenu addItem:quit];
    [appItem setSubmenu:appMenu];
    [NSApp setMainMenu:bar];
    [quit release];
    [appMenu release];
    [appItem release];
    [bar release];
}

int app_run(void)
{
    /* 服务端照旧只绑回环；界面进我们自己的窗口——关掉"自动开浏览器" */
    setenv("DS_NO_OPEN", "1", 1);

    const char *approot = getenv("DS_APP_ROOT");
    if (web_serve_background(0, (approot && approot[0]) ? approot : NULL,
                             g_url, sizeof g_url, 8000) != 0) {
        printf("APP_FALLBACK server not ready\n");
        return 1;
    }
    {   /* 只打"到 ? 为止"：令牌不进 stdout/管道/回滚缓冲（与 Windows 侧同口径，P1-3） */
        char masked[512];
        snprintf(masked, sizeof masked, "%s", g_url);
        char *q = strchr(masked, '?');
        if (q) *q = 0;
        printf("APP_SERVE %s\n", masked);
        fflush(stdout);
    }

    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        build_menu();

        NSRect rc = NSMakeRect(0, 0, 1240, 860);
        g_win = [[NSWindow alloc] initWithContentRect:rc
                                             styleMask:(NSWindowStyleMaskTitled |
                                                        NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable |
                                                        NSWindowStyleMaskResizable)
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
        if (!g_win) {
            printf("APP_FALLBACK window failed\n");
            web_shutdown_begin();
            web_shutdown_join(5000);
            return 1;
        }
        [g_win setTitle:@"cmchen Sonar"];
        [g_win center];
        [g_win setContentMinSize:NSMakeSize(900, 620)];

        WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
        /* 无痕到底（2026-10-05 审查）：不持久化数据仓——cookie/History 只在内存，退出即散 */
        cfg.websiteDataStore = [WKWebsiteDataStore nonPersistentDataStore];
        WKWebView *web = [[WKWebView alloc] initWithFrame:[[g_win contentView] bounds] configuration:cfg];
        [cfg release];
        SonarWinDelegate *del = [[SonarWinDelegate alloc] init];
        del.web = web;
        [g_win setDelegate:del];
        [web addObserver:del forKeyPath:@"title" options:NSKeyValueObservingOptionNew context:NULL];
        web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [[g_win contentView] addSubview:web];

        NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:g_url]];
        if (!u) {
            printf("APP_FALLBACK bad url\n");
            [g_win close];
            [web release]; [del release]; [g_win release]; g_win = nil;
            web_shutdown_join(5000);
            return 1;
        }
        [web loadRequest:[NSURLRequest requestWithURL:u]];
        /* 导航已带上完整地址（含引导码），明文不必再留在进程里：cookie 通道从这里开始（P1-3） */
        memset(g_url, 0, sizeof g_url);

        ds_ui_loop_set(1);
        [g_win makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        printf("APP_UI wkwebview\n");
        fflush(stdout);
        [NSApp run];

        /* 主循环结束：拆观察者，再等服务线程（连同后台删除）彻底收尾 */
        ds_ui_loop_set(0);
        [web removeObserver:del forKeyPath:@"title"];
        [del release];
        [web release];
        [g_win release];
        g_win = nil;
    }
    web_shutdown_join(90000);
    printf("APP_EXIT\n");
    fflush(stdout);
    return 0;
}

void *app_main_hwnd(void) { return (void *)g_win; }

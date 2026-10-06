/* appwin_gtk —— Linux 的应用窗口：GtkWindow + WebKitGTK（与 Windows 版 appwin.c 对等）。
 * 界面还是同一套本机 HTTP 页面；变的只是"显示在哪"。窗口销毁 → web_shutdown_begin
 * （扫描收手、删除线程继续跑完）→ gtk_main 返回 → web_shutdown_join 等服务彻底结束。
 * 构建依赖：libwebkit2gtk-4.1-dev（或 4.0）+ libgtk-3-dev（pkg-config 探测，见 Makefile）。 */
#include "appwin.h"
#include "webserver.h"
#include "pickdir.h"
#include <gtk/gtk.h>
/* 三个时代的布局都认（以实际文件为准，逐个探测）：
 *   webkit2gtk-4.1（Ubuntu 24.04+）：pkg-config 的 -I 是 .../webkitgtk-4.1，头在其下 webkit2/webwebkit2.h
 *   webkit2gtk-4.0（老发行版）：经典写法 <webkit2gtk/webwebkit2gtk.h> */
#if defined(__has_include) && __has_include(<webkit2/webkit2.h>)
#include <webkit2/webkit2.h>
#elif defined(__has_include) && __has_include(<webkit2gtk/webkit2gtk.h>)
#include <webkit2gtk/webkit2gtk.h>
#else
#error "需要 webkit2gtk 开发头：Debian/Ubuntu 装 libwebkit2gtk-4.1-dev（或 4.0-dev）"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_url[512];
static GtkWidget *g_win;

static void on_destroy(GtkWidget *w, gpointer d)
{
    (void)w; (void)d;
    web_shutdown_begin();    /* 停机第一步（不阻塞）：扫描/去重收手、服务循环退出 */
    ds_ui_loop_set(0);
    gtk_main_quit();         /* 返回后先 join 服务线程再退出 */
}

static void on_title(GObject *obj, GParamSpec *ps, gpointer d)
{
    (void)ps; (void)d;
    const gchar *t = webkit_web_view_get_title(WEBKIT_WEB_VIEW(obj));
    if (g_win)
        gtk_window_set_title(GTK_WINDOW(g_win), (t && t[0]) ? t : "cmchen Sonar");
}

static void on_decide(WebKitWebView *view, WebKitPolicyDecision *dec,
                      WebKitPolicyDecisionType type, gpointer d)
{
    (void)view; (void)d;
    /* 新窗口请求（target=_blank 之类）一律掐掉：这程序没有"浏览网页"这回事（同 Windows 版） */
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION)
        webkit_policy_decision_ignore(dec);
}

int app_run(void)
{
    /* 服务端照旧只绑回环；界面进我们自己的窗口——关掉"自动开浏览器"（与 mac/win 对等） */
    setenv("DS_NO_OPEN", "1", 1);
    if (!gtk_init_check(NULL, NULL)) {
        printf("APP_FALLBACK gtk init failed (no display?)\n");
        return 1;
    }
    const char *approot = getenv("DS_APP_ROOT");
    if (web_serve_background(0, (approot && approot[0]) ? approot : NULL,
                             g_url, sizeof g_url, 8000) != 0) {
        printf("APP_FALLBACK server not ready\n");
        return 1;
    }
    {   /* 只打"到 ? 为止"：令牌不进 stdout/管道/回滚缓冲（与 Windows 侧同口径，P1-3） */
        char masked[sizeof g_url];
        snprintf(masked, sizeof masked, "%s", g_url);
        char *q = strchr(masked, '?');
        if (q) *q = 0;
        printf("APP_SERVE %s\n", masked);
        fflush(stdout);
    }

    g_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(g_win), 1240, 860);
    gtk_window_maximize(GTK_WINDOW(g_win));   /* 三平台口径一致：打开即满屏，还原后落回默认尺寸 */
    gtk_window_set_title(GTK_WINDOW(g_win), "cmchen Sonar");
    g_signal_connect(g_win, "destroy", G_CALLBACK(on_destroy), NULL);

    /* 无痕到底（2026-10-05 审查）：用临时（ephemeral）WebKit 上下文——cookie/缓存/
     * History 只在内存里，进程退出即散。Windows 侧是"退出全清 + 启动前清扫"，
     * 这里从源头就不落盘，三平台"不留浏览痕迹"的口径对齐。 */
    WebKitWebContext *ctx = webkit_web_context_new_ephemeral();
    GtkWidget *view = webkit_web_view_new_with_context(ctx);
    g_signal_connect(view, "notify::title", G_CALLBACK(on_title), NULL);
    g_signal_connect(view, "decide-policy", G_CALLBACK(on_decide), NULL);
    gtk_container_add(GTK_CONTAINER(g_win), view);
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(view), g_url);
    /* 导航已带上完整地址（含引导码），明文不必再留在进程里：cookie 通道从这里开始（P1-3） */
    memset(g_url, 0, sizeof g_url);

    ds_ui_loop_set(1);
    gtk_widget_show_all(g_win);
    printf("APP_UI webkitgtk\n");
    fflush(stdout);
    gtk_main();

    ds_ui_loop_set(0);
    web_shutdown_join(90000);
    printf("APP_EXIT\n");
    fflush(stdout);
    return 0;
}

void *app_main_hwnd(void) { return (void *)g_win; }

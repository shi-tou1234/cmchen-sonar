/* POSIX 的"应用窗口宿主"。
 *
 * 这里是一个**有意的产品决定**，不是没做完：macOS/Linux 上不开本程序自己的窗口，
 * 而是起本机服务 + 用系统默认浏览器打开界面。理由三条：
 *
 *   ① 原生窗口要么依赖 WebKitGTK（多数发行版不预装，会毁掉"一个文件拷过去就能跑"），
 *      要么要写 Objective-C 的 WKWebView 宿主（那就多出一个 .m 文件和一套 Xcode 构建路径）。
 *   ② 这个项目的界面本来就是网页，用浏览器打开时功能一个不少：令牌、Host 白名单、
 *      后台删除作业、原生文件夹选择窗口、心跳退出，全部照旧。
 *   ③ Windows 侧之所以坚持内嵌窗口，是因为 Windows 上"双击 = 弹浏览器标签页"体验很糟；
 *      而 macOS/Linux 上"打开默认浏览器"是这些平台的常规做法，用户不会觉得别扭。
 *
 * app_run() 返回非 0 = "本平台没有内嵌窗口这条路"，调用方 dsight.c 会照既有逻辑
 * 回退到 web_serve + 开浏览器。也就是说这里不需要重复实现回退逻辑。
 */
#include "appwin.h"
#include "plat.h"
#include <stdio.h>

#if !DS_OS_WINDOWS

int app_run(void)
{
#if DS_OS_MACOS
    printf("APP_BROWSER_MODE macOS：界面用系统默认浏览器打开（不内嵌窗口）\n");
#else
    printf("APP_BROWSER_MODE Linux：界面用系统默认浏览器打开（不内嵌窗口）\n");
#endif
    fflush(stdout);
    return 1;   /* 交给 dsight.c 的浏览器回退路径 */
}

void *app_main_hwnd(void) { return NULL; }   /* POSIX 没有原生窗口句柄 */

#endif /* !DS_OS_WINDOWS */

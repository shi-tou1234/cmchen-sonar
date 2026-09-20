/* 应用窗口宿主：把界面装进本程序自己的窗口（WebView2），不再开浏览器标签页。
 * 返回 0=正常退出（用户关了窗口）；非 0=WebView2 这条路走不通，调用方应回退到
 * "起本机服务 + 开浏览器"的老路。 */
#ifndef APPWIN_H
#define APPWIN_H

int app_run(void);

/* 应用主窗口句柄（不在应用模式时为 NULL）。
 * 选文件夹的对话框要拿它当父窗口：应用模式下控制台是隐藏的，
 * 把对话框挂在一个隐藏窗口上，它会跑到别的窗口后面去。 */
void *app_main_hwnd(void);

#endif

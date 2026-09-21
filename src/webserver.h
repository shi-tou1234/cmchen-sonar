/* 本地 HTTP 服务（127.0.0.1 专用）：静态页 + JSON API。
 * 端点：GET / 及 web/ 静态文件、GET /api/disks、GET /api/plan?mode&root、
 *       POST /api/scan {mode,root}、GET /api/status、GET /api/report、
 *       POST /api/trash {path}（唯一删除动作=回收站）、GET /api/open?path。
 * 返回：进程常驻；启动失败返回非 0。 */
#ifndef WEBSERVER_H
#define WEBSERVER_H

#include <stddef.h>   /* size_t */

int web_serve(int port, const char *autostart_root_utf8);

/* 起一个后台线程跑 web_serve，等 listen 就绪后把完整地址（含令牌）交给调用方。
 * 应用窗口宿主（appwin_win.c）用它：UI 线程要留着跑消息循环。
 * 返回 0=就绪；非 0=超时或起不来。 */
int web_serve_background(int port, const char *autostart_root, char *out_url, size_t outsz, int wait_ms);

#endif

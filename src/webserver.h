/* 本地 HTTP 服务（127.0.0.1 专用）：静态页 + JSON API。
 * 端点：GET / 及 web/ 静态文件、GET /api/disks、GET /api/plan?mode&root、
 *       POST /api/scan {mode,root}、GET /api/status、GET /api/report、
 *       POST /api/trash {path}（唯一删除动作=回收站）、GET /api/open?path。
 * 返回：进程常驻；启动失败返回非 0。 */
#ifndef WEBSERVER_H
#define WEBSERVER_H

int web_serve(int port, const char *autostart_root_utf8);

#endif

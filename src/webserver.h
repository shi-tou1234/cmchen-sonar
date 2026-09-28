/* 本地 HTTP 服务（127.0.0.1 专用）：静态页 + JSON API。
 * 端点：GET / 及 web/ 静态文件、GET /api/disks、GET /api/plan?mode&root、
 *       POST /api/scan {mode,root}、POST /api/scan/stop、GET /api/status、
 *       GET /api/report、POST /api/trash {path}（唯一删除动作=回收站）、GET /api/open?path。
 * 返回：进程常驻；启动失败返回非 0。 */
#ifndef WEBSERVER_H
#define WEBSERVER_H

#include <stddef.h>

int web_serve(int port, const char *autostart_root_utf8);

/* 起一个后台线程跑 web_serve，等 listen 就绪后把完整地址（含令牌）交给调用方。
 * 应用窗口宿主（appwin.c）用它：UI 线程要留着跑消息循环。
 * 返回 0=就绪；非 0=超时或起不来。 */
int web_serve_background(int port, const char *autostart_root, char *out_url, size_t outsz, int wait_ms);

/* ---------- 停机三件套（appwin.c 关窗时用；--serve 模式不经过） ----------
 * web_shutdown_begin：置停止要求并让服务循环尽快退出（不阻塞，等待发生在服务线程的
 *                     cleanup 里——那里先等扫描/删除线程收尾再释放结果，不搞竞态硬杀）。
 * web_shutdown_join ：消息循环结束后调，等服务线程连同后台作业彻底结束。
 * web_job_busy      ：删除/选目录作业还在跑（含卡死挂着的）；关窗前用它决定要不要
 *                     问用户一句"现在退出会打断删除"。 */
void web_shutdown_begin(void);
int web_shutdown_join(unsigned wait_ms);
int web_job_busy(void);

/* 导航（应用窗口/浏览器）完成后擦掉启动期明文令牌与含令地址；对 API 校验无影响
 * （校验只认令牌的 SHA-256）。appwin 在 Navigate 之后调用。 */
void web_clear_launch_secrets(void);

#endif

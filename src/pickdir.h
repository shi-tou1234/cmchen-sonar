/* 弹出系统原生"选择文件夹"对话框，把用户选的路径交回来。
 * Windows=IFileDialog（pickdir.c）；macOS=NSOpenPanel（pickdir_mac.m）；
 * Linux=GTK 文件夹选择框（pickdir_gtk.c）。因为浏览器拿不到本机绝对路径，
 * 这件事只能由本机进程（服务端）来做。 */
#ifndef PICKDIR_H
#define PICKDIR_H

#include <stddef.h>

/* 显示模态对话框（会阻塞当前线程直到用户选完或取消）。
 * start_utf8: 打开时预选的位置，可为 NULL。
 * out_utf8  : 选中时回填 malloc 的 UTF-8 路径（调用方 free）。
 * 返回 1=选中 0=用户取消 -1=失败（msg 里给原因）。 */
int ds_pick_dir(const char *start_utf8, char **out_utf8, char *msg, size_t msgsz);

/* UI 主循环旗标：macOS 的 AppKit 与 Linux 的 GTK 都只能在主线程上弹窗，
 * appwin_mac/gtk 进入消息循环时置 1、退出时清 0；pick 线程据此判断"窗口在不在"
 * （不在 → 立刻失败并提示手填路径，绝不把线程挂在等一个永远不会来的 idle 上）。
 * Windows 版对话框本来就在工作线程上跑，默认置 1（浏览器回退模式也照常能弹）。 */
void ds_ui_loop_set(int on);
int ds_ui_loop_on(void);

#endif

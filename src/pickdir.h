/* 弹出 Windows 原生"选择文件夹"对话框，把用户选的路径交回来。
 * 因为浏览器拿不到本机绝对路径，这件事只能由本机进程（服务端）来做。 */
#ifndef PICKDIR_H
#define PICKDIR_H

#include <stddef.h>

/* 显示模态对话框（会阻塞当前线程直到用户选完或取消）。
 * start_utf8: 打开时预选的位置，可为 NULL。
 * out_utf8  : 选中时回填 malloc 的 UTF-8 路径（调用方 free）。
 * 返回 1=选中 0=用户取消 -1=失败（msg 里给原因）。 */
int ds_pick_dir(const char *start_utf8, char **out_utf8, char *msg, size_t msgsz);

#endif

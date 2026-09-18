#ifndef RENDER_H
#define RENDER_H
#include "scan.h"
/* 项目规矩：windows.h 与 raylib.h 永不同时包含（wingdi 的 Rectangle 函数与 raylib 类型冲突）。
 * 需要 GL 上下文（默认字体）的 CPU 出图，用 begin/end 包住——实现只在 raylib TU 里。 */
int  ds_glctx_begin(void);   /* 隐藏窗口，成功 0 */
void ds_glctx_end(void);
/* 用 treemap 布局渲染扫描结果整树并导出 PNG。返回 0=成功 */
int ds_render_treemap_png(const Scanner *s, const char *png_path);
typedef struct { float x, y, w, h } TMRect2D;
/* 屏幕版嵌套树视图（BeginDrawing 内调用）：从 node 出发逐层 squarify，每格唯一色。
 * hl/hn：高亮节点（白色描边），可空。供 GUI 树图与重复定位预览复用。 */
void ds_tree_view(const Scanner *s, int node, TMRect2D area, const int *hl, int hn);
#endif

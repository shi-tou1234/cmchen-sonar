#ifndef RENDER_H
#define RENDER_H
#include "scan.h"
/* 用 treemap 布局渲染扫描结果整树并导出 PNG（CPU 绘制，无窗口）。返回 0=成功 */
int ds_render_treemap_png(const Scanner *s, const char *png_path);
#endif

/* 内嵌网页资源表（由 tools/embed_assets.py 生成 src/webassets.c）。
 * serve_static 在磁盘 web/ 缺失时回退到此表——单 exe 分发用。 */
#ifndef WEBASSETS_H
#define WEBASSETS_H

#include <stddef.h>

typedef struct { const char *path; const unsigned char *data; size_t len; } WebAsset;
extern const WebAsset ds_web_assets[];

#endif

/* 内嵌网页资源表（由 tools/embed_assets.py 生成 src/webassets.c）。
 * serve_static 在磁盘 web/ 缺失时回退到此表——单 exe 分发用。
 * 表里的 data 是密文（前 16 字节 IV + AES-256-CBC），明文由 src/webcrypt.c 运行时解。 */
#ifndef WEBASSETS_H
#define WEBASSETS_H

#include <stddef.h>

typedef struct {
    const char *path;
    const unsigned char *data;  /* IV(16) + AES-256-CBC(gzip(源文件))，长度对齐到 16 */
    size_t len;                 /* 密文总长 */
    size_t plain_len;           /* 解密后 gzip 流的真实长度（尾部补零不计） */
} WebAsset;

extern const WebAsset ds_web_assets[];
/* AES-256 密钥的掩码形式（运行时异或还原，见 webcrypt.c） */
extern const unsigned char ds_web_key_masked[32];

#endif

/* 内嵌网页资源表（由 tools/embed_assets.py 生成 src/webassets.c）。
 * serve_static 在磁盘 web/ 缺失时回退到此表——单 exe 分发用。
 * 表里的 data 是密文（前 16 字节 IV + AES-256-CBC），明文由 src/webcrypt.c 运行时解。 */
#ifndef WEBASSETS_H
#define WEBASSETS_H

#include <stddef.h>

typedef struct {
    const char *path;
    const unsigned char *data;  /* IV(16) + AES-256-CBC(掩码流(gzip(源文件)))，长度对齐到 16 */
    size_t len;                 /* 密文总长 */
    size_t plain_len;           /* 解密后 gzip 流的真实长度（尾部补零不计） */
    unsigned seed;              /* 该资源的掩码流种子（按文件名派生），解密第二层要用 */
    unsigned fnv;               /* gzip 本体的 FNV-1a32：顺带发现密文被改过 */
} WebAsset;

extern const WebAsset ds_web_assets[];

/* AES-256 密钥池：32 个真字节按 slot(i)=(i*29+17)%256 打散在 256 字节里，
 * 其余是干扰字节；位置公式与掩码见 webcrypt.c（故意不连续存放，让"滑窗扫密钥"失效） */
extern const unsigned char ds_key_pool[256];

#endif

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

/* AES-256 密钥拆成 4 段分散存放（都已按 splitmix64 掩码），还原见 webcrypt.c */
extern const unsigned char ds_key_seg[4][8];
/* 干扰字节：与密钥无关，纯粹给静态分析添点活 */
extern const unsigned char ds_key_noise[11];

#endif

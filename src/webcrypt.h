/* 内嵌网页资源的"运行时解密"与"调试器闸门"——exe 防逆向的两道门。
 * 资源在 exe 里只以 AES-256-CBC 密文存在；明文只在被请求的那一瞬间解密到内存。 */
#ifndef WEBCRYPT_H
#define WEBCRYPT_H

#include <stddef.h>
#include "webassets.h"

/* 有人在调试本进程吗（本地调试器 / 远程调试 / 调试端口 / 调试对象句柄任一命中）
 * 返回 1=被调试。只在启动与解密前调用，命中即拒绝提供服务。 */
int ds_debugger_present(void);

/* 取某份内嵌资源的明文（gzip 字节）：每次现解，不缓存。
 * 返回 malloc 的缓冲区与长度；**用完必须调 ds_web_asset_wipe()**（会先擦再释放）。失败返回 NULL。 */
unsigned char *ds_web_asset_plain(const WebAsset *a, size_t *out_len);

/* 擦除并释放 ds_web_asset_plain 返回的缓冲区：明文在内存里只活"一个请求"那么久 */
void ds_web_asset_wipe(unsigned char *buf, size_t len);

/* 把当前线程对调试器藏起来；每个我们自己的线程开头调一次 */
void ds_hide_thread_from_debugger(void);

#endif

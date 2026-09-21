/* 内嵌网页资源的运行时解密（两层：AES-256-CBC + 按资源名派生的掩码流）+ 调试器闸门。
 *
 * 设计取舍（如实说明）：密钥终究要放在 exe 里，所以这不是"绝对加密"，而是把
 * "用十六进制工具翻出前端源码" 变成 "得先逆出密钥、再逆出掩码种子、再写解密工具"。
 * 真正硬的一道门是调试器闸门：被调试时干脆拒绝解密——静态扒不动、动态下断点也拿不到明文。
 *
 * 另外这一版不再缓存解密结果：每次请求现解、发完立刻擦掉。想让内存 dump 抓到明文，
 * 得正好卡在某个请求的那几百微秒里。
 *
 * v2.0.0 起 AES 与 SHA 走 src/crypto.c 里那份**三平台共用**的 C 实现，不再依赖 Windows BCrypt：
 * 好处是"资源加解密"这条链在 Windows 上被断言验过（--assets-info 往返对账 + exe 里查不到明文），
 * 就等于在 macOS/Linux 上也验过了。调试器闸门的深浅各平台不同，见 plat_debugger_present。
 */
#include "webcrypt.h"
#include "plat.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---------- 与 tools/embed_assets.py 逐字节一致的两把原语 ---------- */
static uint64_t sm64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

static unsigned fnv1a32(const unsigned char *d, size_t n)
{
    unsigned h = 0x811C9DC5u;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 0x01000193u; }
    return h;
}

/* 密钥还原：32 个真字节按 slot(i)=(i*29+17)%256 打散在一张 256 字节的池子里，
 * 位置公式和掩码都写在这儿——**故意不连续存放**，为的是让"滑窗扫密钥"这条路走不通
 * （连续存放时，30 行脚本 0.3 秒就能扫出来，实测过）。 */
#define KEY_SLOT_A 29u
#define KEY_SLOT_B 17u
static void key_bytes(unsigned char out[32])
{
    unsigned char pool[256];
    memcpy(pool, ds_key_pool, sizeof pool);
    for (int i = 0; i < 32; i++) {
        unsigned sl = ((unsigned)i * KEY_SLOT_A + KEY_SLOT_B) % 256u;
        out[i] = (unsigned char)(pool[sl] ^ (unsigned char)(sm64(0x1000u + (uint64_t)i) & 0xFF));
    }
    plat_secure_zero(pool, sizeof pool);   /* 拼完就擦，别在栈上再留一份 */
}

int ds_debugger_present(void) { return plat_debugger_present(); }
void ds_hide_thread_from_debugger(void) { plat_hide_thread_from_debugger(); }

/* ---------- 解密（两层） ---------- */
unsigned char *ds_web_asset_plain(const WebAsset *a, size_t *out_len)
{
    if (!a || !a->data) return NULL;
    if (ds_debugger_present()) return NULL;   /* 被调试就不解密：内存里也不给明文 */
    if (a->len < 32 || (a->len - 16) % 16) return NULL;

    const unsigned char *iv = a->data;
    const unsigned char *ct = a->data + 16;
    size_t ctlen = a->len - 16;

    unsigned char key[32];
    key_bytes(key);
    unsigned char *out = (unsigned char *)malloc(ctlen + 1);
    if (!out) { plat_secure_zero(key, sizeof key); return NULL; }
    if (!plat_aes256_cbc_decrypt(key, iv, ct, ctlen, out)) {
        plat_secure_zero(key, sizeof key);
        free(out);
        return NULL;
    }
    plat_secure_zero(key, sizeof key);

    /* 第二层：按资源名的种子异或回来 */
    for (size_t i = 0; i < ctlen; i++) {
        out[i] = (unsigned char)(out[i] ^ (unsigned char)(sm64((uint64_t)a->seed + i) & 0xFF));
    }
    /* 两道自检：gzip 魔数 + 长度/指纹对得上（密钥或种子不对、或有人改了密文，都在这儿拦下） */
    size_t plain = a->plain_len && a->plain_len <= ctlen ? a->plain_len : 0;
    if (ctlen < 2 || out[0] != 0x1F || out[1] != 0x8B || plain == 0) {
        plat_secure_zero(out, ctlen);
        free(out);
        return NULL;
    }
    /* 指纹只覆盖 gzip 本体，用来发现"密文被人改过" */
    if (a->fnv && fnv1a32(out, plain) != a->fnv) {
        plat_secure_zero(out, ctlen);
        free(out);
        return NULL;
    }
    if (out_len) *out_len = plain;
    return out;
}

/* 用完就擦：明文在内存里只活"一个请求"那么久 */
void ds_web_asset_wipe(unsigned char *buf, size_t len)
{
    if (buf) {
        plat_secure_zero(buf, len);
        free(buf);
    }
}

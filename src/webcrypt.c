/* 内嵌网页资源的运行时解密（AES-256-CBC，密钥由掩码还原）+ 调试器闸门。
 *
 * 设计取舍（如实说明）：密钥终究要放在 exe 里，所以这不是"绝对加密"，而是把
 * "用十六进制工具翻出前端源码" 变成 "必须先逆出密钥、再写解密工具"。
 * 更关键的一道门是 ds_debugger_present：被调试时干脆拒绝解密——静态扒不动、
 * 动态下断点也拿不到明文，这是本程序能给出的最强保护。 */
#define WIN32_LEAN_AND_MEAN 1
#include "webcrypt.h"
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---------- 密钥还原：与 tools/embed_assets.py 的 splitmix_byte 逐字节一致 ---------- */
static unsigned sm_byte(unsigned i)
{
    uint64_t x = (uint64_t)i + 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return (unsigned)((x ^ (x >> 31)) & 0xFF);
}

static void key_bytes(unsigned char out[32])
{
    for (int i = 0; i < 32; i++) out[i] = (unsigned char)(ds_web_key_masked[i] ^ sm_byte((unsigned)i));
}

/* ---------- 调试器闸门 ---------- */
int ds_debugger_present(void)
{
    if (IsDebuggerPresent()) return 1;
    BOOL remote = FALSE;
    if (CheckRemoteDebuggerPresent(GetCurrentProcess(), &remote) && remote) return 1;
    /* NtQueryInformationProcess 动态取用（不写进导入表，静态看不出我们在查调试器） */
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (nt) {
        typedef LONG (WINAPI *PfnQip)(HANDLE, ULONG, PVOID, ULONG, PULONG);
        PfnQip qip = (PfnQip)(void *)GetProcAddress(nt, "NtQueryInformationProcess");
        if (qip) {
            ULONG_PTR v = 0;
            ULONG ret = 0;
            if (qip(GetCurrentProcess(), 7, &v, sizeof v, &ret) >= 0 && v) return 1;  /* ProcessDebugPort */
            v = 0;
            if (qip(GetCurrentProcess(), 30, &v, sizeof v, &ret) >= 0 && v) return 1; /* ProcessDebugObjectHandle */
        }
    }
    return 0;
}

/* ---------- 解密（首次成功后缓存，之后零成本） ---------- */
#define CACHE_MAX 8
static struct { const WebAsset *a; unsigned char *plain; size_t len; } g_cache[CACHE_MAX];
static int g_cache_n;

unsigned char *ds_web_asset_plain(const WebAsset *a, size_t *out_len)
{
    if (!a || !a->data) return NULL;
    if (ds_debugger_present()) return NULL;   /* 被调试就不解密：内存里也不给明文 */
    for (int i = 0; i < g_cache_n; i++)
        if (g_cache[i].a == a) { if (out_len) *out_len = g_cache[i].len; return g_cache[i].plain; }
    if (a->len < 16 + 16 || (a->len - 16) % 16) return NULL;

    const unsigned char *iv = a->data;
    const unsigned char *ct = a->data + 16;
    ULONG ctlen = (ULONG)(a->len - 16);

    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    unsigned char key[32];
    key_bytes(key);

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, NULL, 0) < 0) return NULL;
    if (BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE,
                          (PUCHAR)BCRYPT_CHAIN_MODE_CBC, sizeof(BCRYPT_CHAIN_MODE_CBC), 0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return NULL;
    }
    if (BCryptGenerateSymmetricKey(hAlg, &hKey, NULL, 0, key, sizeof key, 0) < 0) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return NULL;
    }
    unsigned char ivbuf[16];
    memcpy(ivbuf, iv, 16);
    ULONG got = 0;
    if (BCryptDecrypt(hKey, (PUCHAR)ct, ctlen, NULL, ivbuf, sizeof ivbuf, NULL, 0, &got, 0) < 0 || got == 0)
        goto fail;
    unsigned char *out = (unsigned char *)malloc((size_t)got + 1);
    if (!out) goto fail;
    memcpy(ivbuf, iv, 16);   /* BCrypt 不保证不动 IV 缓冲，重拷一份 */
    if (BCryptDecrypt(hKey, (PUCHAR)ct, ctlen, NULL, ivbuf, sizeof ivbuf, out, got, &got, 0) < 0) {
        free(out);
        goto fail;
    }
    /* 解出来必须是 gzip 头：密钥不对时这里直接拦下，绝不把乱码当页面发出去 */
    if (got < 2 || out[0] != 0x1F || out[1] != 0x8B) { free(out); goto fail; }
    size_t plain = a->plain_len && a->plain_len <= got ? a->plain_len : (size_t)got;
    if (g_cache_n < CACHE_MAX) {
        g_cache[g_cache_n].a = a;
        g_cache[g_cache_n].plain = out;
        g_cache[g_cache_n].len = plain;
        g_cache_n++;
    }
    if (out_len) *out_len = plain;
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return out;

fail:
    if (hKey) BCryptDestroyKey(hKey);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    return NULL;
}

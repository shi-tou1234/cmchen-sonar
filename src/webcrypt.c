/* 内嵌网页资源的运行时解密（两层：AES-256-CBC + 按资源名派生的掩码流）+ 调试器闸门。
 *
 * 设计取舍（如实说明）：密钥终究要放在 exe 里，所以这不是"绝对加密"，而是把
 * "用十六进制工具翻出前端源码" 变成 "得先逆出密钥、再逆出掩码种子、再写解密工具"。
 * 真正硬的一道门是 ds_debugger_present：被调试时干脆拒绝解密——静态扒不动、
 * 动态下断点也拿不到明文。
 *
 * 另外这一版不再缓存解密结果：每次请求现解、发完立刻擦掉。想让内存 dump 抓到明文，
 * 得正好卡在某个请求的那几百微秒里。 */
#define WIN32_LEAN_AND_MEAN 1
#include "webcrypt.h"
#include <windows.h>
#include <tlhelp32.h>
#include <bcrypt.h>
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
    SecureZeroMemory(pool, sizeof pool);   /* 拼完就擦，别在栈上再留一份 */
}

/* ---------- 调试器闸门 ---------- */
/* 常见逆向工具进程名（小写子串）。命中就拒绝解密——正常用户不会开着这些。
 * 万一误判（自己也开着一个），设 DS_NO_TOOL_SCAN=1 可以跳过这项。 */
static const char *const RE_TOOLS[] = {
    /* 只列"专门用来逆向/调试/转储"的：进程浏览器（Process Hacker 之类）不列在内，
     * 免得好心用户开着任务管理器式的工具就起不来。 */
    "x64dbg", "x32dbg", "windbg", "ollydbg",
    "ida64", "idaq64", "idaw64", "idapro",
    "ghidra", "cheatengine", "scylla", "megadumper", "extreme dumper",
    "binary ninja", "radare2", "x96dbg", NULL
};

static int re_tool_running(void)
{
    if (getenv("DS_NO_TOOL_SCAN")) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (!Process32FirstW(snap, &pe)) { CloseHandle(snap); return 0; }
    int hit = 0;
    do {
        char name[260];
        WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, sizeof name, NULL, NULL);
        for (int i = 0; name[i]; i++) if (name[i] >= 'A' && name[i] <= 'Z') name[i] = (char)(name[i] + 32);
        for (int t = 0; RE_TOOLS[t] && !hit; t++)
            if (strstr(name, RE_TOOLS[t])) hit = 1;
    } while (!hit && Process32NextW(snap, &pe));
    CloseHandle(snap);
    return hit;
}

/* 有没有人给我们下硬件断点（DR0-DR3）——断在解密处是 dump 明文的常见手法 */
static int hw_breakpoints(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    DWORD self = GetCurrentProcessId(), self_tid = GetCurrentThreadId();
    THREADENTRY32 te;
    memset(&te, 0, sizeof te);
    te.dwSize = sizeof te;
    int hit = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != self || te.th32ThreadID == self_tid) continue;
            HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!th) continue;
            CONTEXT ctx;
            memset(&ctx, 0, sizeof ctx);
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(th, &ctx)) {
                if (ctx.Dr0 || ctx.Dr1 || ctx.Dr2 || ctx.Dr3) hit = 1;
            }
            CloseHandle(th);
        } while (!hit && Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return hit;
}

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
            if (qip(GetCurrentProcess(), 7, &v, sizeof v, &ret) >= 0 && v) return 1;   /* ProcessDebugPort */
            v = 0;
            if (qip(GetCurrentProcess(), 30, &v, sizeof v, &ret) >= 0 && v) return 1;  /* ProcessDebugObjectHandle */
            ULONG flags = 1;                                                          /* ProcessDebugFlags */
            if (qip(GetCurrentProcess(), 31, &flags, sizeof flags, &ret) >= 0 && flags == 0) return 1;
        }
    }
    if (hw_breakpoints()) return 1;
    if (re_tool_running()) return 1;
    return 0;
}

/* 把当前线程对调试器藏起来（NtSetInformationThread + ThreadHideFromDebugger）。
 * 建议在每个我们自己的线程开头调一次：挂上调试器后再启动的线程，调试器看不到。 */
void ds_hide_thread_from_debugger(void)
{
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (!nt) return;
    typedef LONG (WINAPI *PfnSit)(HANDLE, ULONG, PVOID, ULONG);
    PfnSit sit = (PfnSit)(void *)GetProcAddress(nt, "NtSetInformationThread");
    if (sit) sit(GetCurrentThread(), 0x11 /*ThreadHideFromDebugger*/, NULL, 0);
}

/* ---------- 解密（两层） ---------- */
unsigned char *ds_web_asset_plain(const WebAsset *a, size_t *out_len)
{
    if (!a || !a->data) return NULL;
    if (ds_debugger_present()) return NULL;   /* 被调试就不解密：内存里也不给明文 */
    if (a->len < 32 || (a->len - 16) % 16) return NULL;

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
    /* 第二层：按资源名的种子异或回来 */
    for (ULONG i = 0; i < got; i++) {
        out[i] = (unsigned char)(out[i] ^ (unsigned char)(sm64((uint64_t)a->seed + i) & 0xFF));
    }
    /* 两道自检：gzip 魔数 + 长度/指纹对得上（密钥或种子不对、或有人改了密文，都在这儿拦下） */
    size_t plain = a->plain_len && a->plain_len <= got ? a->plain_len : 0;
    if (got < 2 || out[0] != 0x1F || out[1] != 0x8B || plain == 0) {
        memset(out, 0, got);
        free(out);
        goto fail;
    }
    /* 指纹只覆盖 gzip 本体，用来发现"密文被人改过" */
    if (a->fnv && fnv1a32(out, plain) != a->fnv) {
        memset(out, 0, got);
        free(out);
        goto fail;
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

/* 用完就擦：明文在内存里只活"一个请求"那么久 */
void ds_web_asset_wipe(unsigned char *buf, size_t len)
{
    if (buf) {
        SecureZeroMemory(buf, len);
        free(buf);
    }
}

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
#include "xplat.h"
#include "strblob.h"
#include "strmask.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif
#ifdef __APPLE__
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/proc.h>      /* P_TRACED；kinfo_proc 的字段在 BSD 侧叫 kp_proc */
#include <unistd.h>
#endif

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
    xsecure_zero(pool, sizeof pool);   /* 拼完就擦，别在栈上再留一份 */
}

/* 反调试的编译期开关：**默认关**（P1-19，2026-10-05 审查）。
 * 收益（抬逆向成本）远小于风险：用户开着 WinDbg 调别的东西、或某个正常软件进程名
 * 恰好含工具名子串，界面就会拒绝解密 → 503 白屏，而普通用户没有自助逃生口
 * （DS_NO_TOOL_SCAN 是内部人才知道的口子）。要发"加固版"就在 CFLAGS 里加
 * -DDS_ANTIDEBUG=1 —— 与报告第八章"安全边界"的口径一致：这是抬成本，不是安全边界。 */
#ifndef DS_ANTIDEBUG
#define DS_ANTIDEBUG 0
#endif

#ifdef _WIN32
/* ---------- 调试器闸门（Windows：四道检测） ---------- */
/* 常见逆向工具进程名（小写子串）——掩码存放（见 tools/gen_strblob.py），启动时解一次：
 * 静态扫可打印字符不再直接拿到这份名单（抬成本用）。命中就拒绝解密——正常用户不会开着这些。
 * 万一误判（自己也开着一个），设 DS_NO_TOOL_SCAN=1 可以跳过这项。 */
#if DS_ANTIDEBUG
static char g_re_tools[SB_TOOL_COUNT][32];
static int g_re_tools_ready;

static void re_tools_ensure(void)
{
    if (g_re_tools_ready) return;
    for (int i = 0; i < SB_TOOL_COUNT; i++)
        ds_unmask(sb_tools[i], sb_tool_len[i], g_re_tools[i], sizeof g_re_tools[i]);
    g_re_tools_ready = 1;
}

static int re_tool_running(void)
{
    if (getenv("DS_NO_TOOL_SCAN")) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (!Process32FirstW(snap, &pe)) { CloseHandle(snap); return 0; }
    re_tools_ensure();
    int hit = 0;
    do {
        char name[260];
        /* 转换失败（超长名等）时返回 0 且缓冲未定义：跳过该进程，别遍历未初始化内存 */
        int cn = WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, sizeof name, NULL, NULL);
        if (cn <= 0) continue;
        for (int i = 0; name[i]; i++) if (name[i] >= 'A' && name[i] <= 'Z') name[i] = (char)(name[i] + 32);
        for (int t = 0; t < SB_TOOL_COUNT && !hit; t++) {
            /* 精确匹配（去 .exe 扩展后全等），不再子串扫描：子串会让 scylla-server.exe
             * 这类正常软件误伤、整个界面拒绝解密变白屏（P1-19）。 */
            size_t tl = strlen(g_re_tools[t]);
            if (strncmp(name, g_re_tools[t], tl) == 0 && (name[tl] == 0 || name[tl] == '.'))
                hit = 1;
        }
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

static int debugger_probe(void)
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
#endif /* DS_ANTIDEBUG */

int ds_debugger_present(void)
{
#if DS_ANTIDEBUG
    /* 判定缓存 10 秒：页面加载连发 ~7 个资源请求，每个都做两轮全系统快照
     * （进程表 + 线程表）是白交的税；10 秒粒度对"是否被调试"足够新鲜（P2）。 */
    static uint32_t cache_at; static int cache_val;
    uint32_t now = (uint32_t)xtick_ms();
    if (cache_at != 0 && (uint32_t)(now - cache_at) < 10000u) return cache_val;
    int v = debugger_probe();
    cache_at = now ? now : 1u;   /* now==0（开机后第一毫秒）用 1 占位，保持缓存有效 */
    cache_val = v;
    return v;
#else
    return 0;   /* 默认不查：见文件上部 DS_ANTIDEBUG 说明 */
#endif
}

/* 把当前线程对调试器藏起来（NtSetInformationThread + ThreadHideFromDebugger）。
 * 建议在每个我们自己的线程开头调一次：挂上调试器后再启动的线程，调试器看不到。 */
void ds_hide_thread_from_debugger(void)
{
#if DS_ANTIDEBUG
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (!nt) return;
    typedef LONG (WINAPI *PfnSit)(HANDLE, ULONG, PVOID, ULONG);
    PfnSit sit = (PfnSit)(void *)GetProcAddress(nt, "NtSetInformationThread");
    if (sit) sit(GetCurrentThread(), 0x11 /*ThreadHideFromDebugger*/, NULL, 0);
#endif
    /* DS_ANTIDEBUG=0（默认）：不隐藏——调用点原样保留，行为退化成空 */
}

#else /* POSIX：轻量两道，够用就好（macOS/Linux 没有"隐藏线程"这回事） */

int ds_debugger_present(void)
{
#if DS_ANTIDEBUG && defined(__linux__)
    /* /proc/self/status 的 TracerPid：正被 ptrace 着就是有调试器 */
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    int traced = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "TracerPid:", 10) == 0) { traced = atoi(line + 10) != 0; break; }
    }
    fclose(f);
    return traced;
#elif DS_ANTIDEBUG && defined(__APPLE__)
    struct kinfo_proc info;
    size_t sz = sizeof info;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
    memset(&info, 0, sizeof info);
    if (sysctl(mib, 4, &info, &sz, NULL, 0) != 0) return 0;
    return (info.kp_proc.p_flag & P_TRACED) ? 1 : 0;
#else
    return 0;   /* 默认不查：见文件上部 DS_ANTIDEBUG 说明 */
#endif
}

void ds_hide_thread_from_debugger(void) { /* 无对应物：留空桩，调用点不用分平台 */ }

#endif /* _WIN32 */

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
    size_t got = 0;
    if (!out || !xaes256cbc_decrypt(key, iv, ct, ctlen, out, &got)) {
        xsecure_zero(key, sizeof key);
        free(out);
        return NULL;
    }
    xsecure_zero(key, sizeof key);
    /* 第二层：按资源名的种子异或回来 */
    for (size_t i = 0; i < got; i++) {
        out[i] = (unsigned char)(out[i] ^ (unsigned char)(sm64((uint64_t)a->seed + i) & 0xFF));
    }
    /* 两道自检：gzip 魔数 + 长度/指纹对得上（密钥或种子不对、或有人改了密文，都在这儿拦下） */
    size_t plain = a->plain_len && a->plain_len <= got ? a->plain_len : 0;
    if (got < 2 || out[0] != 0x1F || out[1] != 0x8B || plain == 0) {
        xsecure_zero(out, got);
        free(out);
        return NULL;
    }
    /* 指纹只覆盖 gzip 本体，用来发现"密文被人改过" */
    if (a->fnv && fnv1a32(out, plain) != a->fnv) {
        xsecure_zero(out, got);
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
        xsecure_zero(buf, len);
        free(buf);
    }
}

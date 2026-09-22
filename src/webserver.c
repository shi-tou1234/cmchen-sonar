/* 最小 HTTP/1.1 服务（winsock2 手写，无第三方依赖）：
 * 主线程 accept+应答（Connection: close），扫描在独立线程分帧推进。
 * 共享状态一把 CRITICAL_SECTION：扫描线程只在批间隙写 status；
 * 结果（Scanner/DupGroup）的读取门槛=phase=="ready"（在锁内置位），
 * 重扫时在锁内先释放旧结果——报告构建全程持锁，天然互斥。 */
#define WIN32_LEAN_AND_MEAN 1
#include <winsock2.h>
#include <ws2tcpip.h>
#include "webserver.h"
#include "fsutil.h"
#include "scan.h"
#include "plan.h"
#include "rules.h"
#include "topk.h"
#include "dedup.h"
#include "snap.h"
#include "trash.h"
#include "purge.h"
#include "pickdir.h"
#include "treemap.h"
#include "webassets.h"
#include "webcrypt.h"
#include <windows.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <stdint.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_HEADER (16 * 1024)
#define MAX_BODY (1024 * 1024)
#define TOPK 20
#define TIER_MAX_ITEMS 50
#define DUP_MAX_ITEMS 50
/* 空间地图的画布：固定逻辑坐标，前端等比缩放——布局与客户端尺寸无关，判卷可手算 */
#define TM_CANVAS_W 1000
#define TM_CANVAS_H 600
#define TM_DEFAULT_N 30
#define TM_MAX_N 64
#define TM_MERGE_TRIES 8     /* 布局后复查的最大重排次数（见 handle_treemap） */

/* ---------- 内存字符串 ---------- */
typedef struct { char *buf; size_t len, cap; } SB;
static void sb_grow(SB *s, size_t l)
{
    while (s->len + l + 1 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 4096;
        char *p = (char *)realloc(s->buf, nc);
        if (!p) return;
        s->buf = p; s->cap = nc;
    }
}
static void sb_addn(SB *s, const char *str, size_t l)
{
    sb_grow(s, l);
    if (!s->buf) return;
    memcpy(s->buf + s->len, str, l);
    s->buf[s->len + l] = 0;
    s->len += l;
}
static void sb_add(SB *s, const char *str) { sb_addn(s, str, strlen(str)); }
/* JSON 字符串字面量（转义；UTF-8 原样透传） */
static void sb_json_str(SB *s, const char *str)
{
    sb_addn(s, "\"", 1);
    for (const char *p = str; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') { sb_addn(s, "\\", 1); sb_addn(s, p, 1); }
        else if (c < 0x20) {
            char t[8];
            snprintf(t, sizeof t, "\\u%04x", c);
            sb_add(s, t);
        } else sb_addn(s, p, 1);
    }
    sb_addn(s, "\"", 1);
}

/* ---------- 请求体 JSON 取串（覆盖 JSON.stringify 标准转义） ---------- */
static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static void utf8_from_codepoint(SB *out, unsigned u)
{
    char t[4]; int n;
    if (u < 0x80) { t[0] = (char)u; n = 1; }
    else if (u < 0x800) { t[0] = (char)(0xC0 | (u >> 6)); t[1] = (char)(0x80 | (u & 0x3F)); n = 2; }
    else if (u < 0x10000) { t[0] = (char)(0xE0 | (u >> 12)); t[1] = (char)(0x80 | ((u >> 6) & 0x3F)); t[2] = (char)(0x80 | (u & 0x3F)); n = 3; }
    else { t[0] = (char)(0xF0 | (u >> 18)); t[1] = (char)(0x80 | ((u >> 12) & 0x3F)); t[2] = (char)(0x80 | ((u >> 6) & 0x3F)); t[3] = (char)(0x80 | (u & 0x3F)); n = 4; }
    sb_addn(out, t, (size_t)n);
}
/* 从 JSON 对象体取 key 的字符串值；缺失返回 NULL（malloc，调用方 free） */
static char *json_get_string(const char *body, const char *key)
{
    if (!body) return NULL;
    size_t klen = strlen(key);
    for (const char *p = body; (p = strstr(p, key)) != NULL; p += klen) {
        if (!(p > body && p[-1] == '"' && p[klen] == '"')) continue;
        const char *v = p + klen + 1;
        while (*v == ' ' || *v == '\t') v++;
        if (*v != ':') continue;
        v++;
        while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') v++;
        if (*v != '"') continue;
        v++;
        SB out; out.buf = NULL; out.len = out.cap = 0;
        while (*v && *v != '"') {
            if (*v == '\\' && v[1]) {
                v++;
                switch (*v) {
                    case '"': sb_addn(&out, "\"", 1); break;
                    case '\\': sb_addn(&out, "\\", 1); break;
                    case '/': sb_addn(&out, "/", 1); break;
                    case 'n': sb_addn(&out, "\n", 1); break;
                    case 't': sb_addn(&out, "\t", 1); break;
                    case 'r': sb_addn(&out, "\r", 1); break;
                    case 'b': sb_addn(&out, "\b", 1); break;
                    case 'f': sb_addn(&out, "\f", 1); break;
                    case 'u': {
                        if (hexv(v[1]) >= 0 && hexv(v[2]) >= 0 && hexv(v[3]) >= 0 && hexv(v[4]) >= 0) {
                            unsigned u = (unsigned)hexv(v[1]) << 12 | (unsigned)hexv(v[2]) << 8 |
                                         (unsigned)hexv(v[3]) << 4 | (unsigned)hexv(v[4]);
                            v += 4;
                            if (u >= 0xD800 && u <= 0xDBFF && v[1] == '\\' && v[2] == 'u' &&
                                hexv(v[3]) >= 0 && hexv(v[4]) >= 0 && hexv(v[5]) >= 0 && hexv(v[6]) >= 0) {
                                unsigned lo = (unsigned)hexv(v[3]) << 12 | (unsigned)hexv(v[4]) << 8 |
                                              (unsigned)hexv(v[5]) << 4 | (unsigned)hexv(v[6]);
                                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                                    v += 6;
                                }
                            }
                            utf8_from_codepoint(&out, u);
                        }
                        break;
                    }
                    default: sb_addn(&out, v, 1); break;
                }
                v++;
            } else {
                sb_addn(&out, v, 1);
                v++;
            }
        }
        if (!out.buf) sb_addn(&out, "", 0);
        return out.buf;
    }
    return NULL;
}

/* 请求体 JSON 取布尔值（true/false 字面量）；缺失返回 dflt */
static int json_get_bool(const char *body, const char *key, int dflt)
{
    if (!body) return dflt;
    size_t klen = strlen(key);
    for (const char *p = body; (p = strstr(p, key)) != NULL; p += klen) {
        if (!(p > body && p[-1] == '"' && p[klen] == '"')) continue;
        const char *v = p + klen + 1;
        while (*v == ' ' || *v == '\t') v++;
        if (*v != ':') continue;
        v++;
        while (*v == ' ' || *v == '\t') v++;
        if (!strncmp(v, "true", 4)) return 1;
        if (!strncmp(v, "false", 5)) return 0;
        return dflt;
    }
    return dflt;
}

static char *url_decode(const char *s)
{
    SB out; out.buf = NULL; out.len = out.cap = 0;
    for (; *s; s++) {
        if (*s == '%' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) {
            char t = (char)((hexv(s[1]) << 4) | hexv(s[2]));
            sb_addn(&out, &t, 1);
            s += 2;
        } else if (*s == '+') sb_addn(&out, " ", 1);
        else sb_addn(&out, s, 1);
    }
    if (!out.buf) sb_addn(&out, "", 0);
    return out.buf;
}

/* query 参数取值：按 '&' 分段定位 name=，只解码该段（防 "path=X&t=T" 把后续参数拼进路径） */
static char *query_param(const char *query, const char *name)
{
    size_t nl = strlen(name);
    for (const char *p = query; p; ) {
        if (strncmp(p, name, nl) == 0 && p[nl] == '=') {
            const char *v = p + nl + 1;
            const char *pe = strchr(v, '&');
            size_t n = pe ? (size_t)(pe - v) : strlen(v);
            char *seg = (char *)malloc(n + 1);
            if (!seg) return NULL;
            memcpy(seg, v, n); seg[n] = 0;
            char *dec = url_decode(seg);
            free(seg);
            return dec;
        }
        const char *amp = strchr(p, '&');
        p = amp ? amp + 1 : NULL;
    }
    return NULL;
}

/* ---------- 路径工具 ---------- */
static char *lower_slash(const char *path)
{
    size_t n = strlen(path);
    char *d = (char *)malloc(n + 1);
    if (!d) return NULL;
    for (size_t i = 0; i < n; i++) {
        char c = path[i] == '\\' ? '/' : path[i];
        d[i] = (char)tolower((unsigned char)c);
    }
    d[n] = 0;
    return d;
}
static char *abs_path(const char *utf8)
{
    if (!utf8) return NULL;          /* 兜底：调用方漏判空别再让 strlen(NULL) 把程序带走 */
    wchar_t *w = fs_utf8_to_utf16(utf8, -1);
    if (!w) return NULL;
    size_t need = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *wa = (wchar_t *)malloc((need + 2) * sizeof(wchar_t));
    char *out = NULL;
    if (wa && GetFullPathNameW(w, (DWORD)need + 2, wa, NULL)) out = fs_utf16_to_utf8(wa);
    free(wa); free(w);
    return out;
}

/* ---------- 磁盘 ---------- */
static void emit_disks(SB *out)
{
    wchar_t buf[1024];
    DWORD n = GetLogicalDriveStringsW(1024, buf);
    sb_add(out, "{\"disks\":[");
    int first = 1;
    if (n > 0 && n <= 1024) {
        for (DWORD i = 0; buf[i]; i += wcslen(buf + i) + 1) {
            UINT t = GetDriveTypeW(buf + i);
            const char *type = t == DRIVE_FIXED ? "fixed" : t == DRIVE_REMOVABLE ? "removable"
                             : t == DRIVE_CDROM ? "cdrom" : t == DRIVE_REMOTE ? "remote" : "other";
            ULONGLONG total = 0, free64 = 0;
            wchar_t vol[MAX_PATH + 1] = L"";
            if (t == DRIVE_FIXED || t == DRIVE_REMOVABLE) {
                ULARGE_INTEGER a, b, c;
                if (GetDiskFreeSpaceExW(buf + i, &a, &b, &c)) { total = b.QuadPart; free64 = c.QuadPart; }
                DWORD sn, mcl, flags;
                GetVolumeInformationW(buf + i, vol, MAX_PATH, &sn, &mcl, &flags, NULL, 0);
            }
            char *lu = fs_utf16_to_utf8(buf + i);
            char *lab = fs_utf16_to_utf8(vol);
            if (!first) sb_add(out, ",");
            first = 0;
            sb_add(out, "{\"letter\":"); sb_json_str(out, lu ? lu : "");
            sb_add(out, ",\"label\":"); sb_json_str(out, lab ? lab : "");
            sb_add(out, ",\"type\":"); sb_json_str(out, type);
            char num[128];
            snprintf(num, sizeof num, ",\"total\":%llu,\"used\":%llu,\"free\":%llu}",
                     (unsigned long long)total,
                     (unsigned long long)(total > free64 ? total - free64 : 0),
                     (unsigned long long)free64);
            sb_add(out, num);
            free(lu); free(lab);
        }
    }
    sb_add(out, "]}");
}

/* ---------- 服务器状态 ---------- */
typedef struct {
    CRITICAL_SECTION lock;
    volatile LONG scanning;        /* 0=空闲 1=忙 */
    volatile LONG stop_req;        /* 停止要求：用户点「停止扫描」或停机清理时置 1，
                                    * 扫描/去重循环与报告发布都看它，尽快干净收手（下次扫描开始时清零） */
    char phase[16];                /* idle|scanning|dedup|ready|error */
    char mode[8];
    int skip_dup;                  /* 本次扫描跳过去重阶段 */
    uint64_t files, bytes, bytes_total; /* bytes_total=进度分母（盘根=卷已用；自定义根=上次快照的根大小，估不到为 0） */
    char cur[500];
    char recent[1600];             /* 最近条目名（'\n' 分隔），扫描文件流动画用 */
    char *report_cache;            /* 扫描完成后预构建的报告 JSON（/api/report 直接吐它） */
    volatile LONG bye_requested;   /* 页面关闭告别信 → 主循环收到后清理退出 */
    volatile LONG last_seen;       /* 最近一次页面心跳（epoch 秒；0=尚无页面连过） */
    int roots_total, roots_done;
    char error[256];
    ScanPlan *plan;
    Scanner **scanners; int nscanners, scan_cap;
    DupGroup **dups; int *ndups;
    char webroot[1024];
    int web_dev;                   /* DS_WEB_DEV=1：网页从磁盘 web/ 读（开发态热改），否则内嵌优先 */
} Srv;

static Srv g_srv;

/* ---------- 后台线程句柄（停机时要等它们收尾，不能 ExitProcess 硬杀） ----------
 * 只在服务线程里换入换出（start_scan / 提交作业都在 HTTP 循环里跑），
 * 停机 join 也发生在服务线程自己的 cleanup 里——所以除了 Interlocked 标志，
 * 没有别的跨线程写。 */
static HANDLE g_scan_h, g_trash_h, g_pick_h;
static HANDLE g_serve_h;                  /* 服务线程自己（web_serve_background 存，窗口宿主 join 用） */
static volatile LONG g_trash_alive;       /* 删除线程还活着（含卡死的）：新扫描不许在这时释放它读的结果 */

/* 应用窗口宿主用：服务 listen 成功后放行，并把完整地址交出来 */
static HANDLE g_ready_ev;
static char g_endpoint[256];

/* ---------- 删除作业（跑在后台线程上） ----------
 * 为什么必须挪到线程里：回收站操作是"按文件"的——删一个装了几万个文件的 Temp 目录
 * 要几十秒。HTTP 服务是单线程顺序处理的，这几十秒里页面连进度都问不到、心跳也发不进，
 * 用户看到的就是"点了删除之后整个页面死掉了、像没反应"。现在改成：
 *   提交 → 立刻回 202 → 页面每 0.4 秒问一次 /api/trash-status（显示"已等 N 秒"）→ 出结果。 */
typedef struct {
    volatile LONG busy;      /* 0=空闲 1=有作业在跑 */
    volatile LONG gen;       /* 作业代际：看门狗强拆或新作业提交会 ++；线程收尾时对不上就整批不写
                              * （防卡死后复活的旧线程把结果写进新作业的状态里） */
    int kind;                /* 0=整体删 1=只清没被占用的文件 */
    char path[1200];
    int code;
    char msg[300];
    char holders[400];       /* 删除失败时问出来的"是谁占着"（'\n' 分隔，最多 3 个） */
    uint64_t moved, bytes, skipped;
    volatile LONG started_ms;/* GetTickCount 的 32 位时间戳（回绕安全的差值见 job_elapsed） */
} TrashJob;
static TrashJob g_tj;
static void fill_holders(const char *path_abs, char *out, size_t outsz);   /* 定义在下面（要用到树查找） */

/* 作业从开始到现在的毫秒数（32 位无符号差值，GetTickCount 回绕也正确） */
static unsigned job_elapsed_ms(LONG started)
{
    return (unsigned)(GetTickCount() - (DWORD)started);
}

/* 卡死看门狗：删除/选目录线程若 10 分钟都没收尾（shell 卡死、弹窗线程挂了），
 * 强行把 busy 放掉并 ++gen——否则所有删除接口从此永远 409，只能重启程序。
 * 旧线程之后真的跑完了也写不进状态（gen 对不上），不会串进新作业。
 * 10 分钟的量级：README 实测十万文件约十几秒，正常作业远够；只兜"真的挂了"。 */
#define JOB_STUCK_MS (10u * 60u * 1000u)

static DWORD WINAPI trash_thread(LPVOID arg)
{
    (void)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    InterlockedIncrement(&g_trash_alive);
    char msg[300];
    memset(msg, 0, sizeof msg);
    char hold[400];
    hold[0] = 0;
    uint64_t mv = 0, by = 0, sk = 0;
    int r = DS_TRASH_FAIL;
    LONG my_gen;
    EnterCriticalSection(&g_srv.lock);
    my_gen = g_tj.gen;
    int kind = g_tj.kind;
    char *path = _strdup(g_tj.path);
    LeaveCriticalSection(&g_srv.lock);
    if (path) {
        if (kind == 0) r = ds_trash_ex(path, msg, sizeof msg);
        else if (kind == 1) r = ds_trash_idle(path, &mv, &by, &sk, msg, sizeof msg);
        else r = ds_purge_ex(path, &mv, &by, msg, sizeof msg);
        /* 删不掉时补一句"是谁占着"（只查不杀）——用户才知道该关哪个程序 */
        if (r == DS_TRASH_BUSY || r == DS_TRASH_PARTIAL || r == DS_TRASH_FAIL) {
            fill_holders(path, hold, sizeof hold);
        }
        free(path);
    } else {
        snprintf(msg, sizeof msg, "内存不够，作业没跑起来。");
    }
    /* 结果 + busy 在同一段锁里落定：看门狗（也要锁）不可能插在"写完结果"和"放下 busy"
     * 之间把状态拆开；gen 对不上说明这轮作业已被看门狗强拆过，整批不写、也不碰新作业的 busy。 */
    EnterCriticalSection(&g_srv.lock);
    if (g_tj.gen == my_gen) {
        g_tj.code = r;
        snprintf(g_tj.msg, sizeof g_tj.msg, "%s", msg);
        snprintf(g_tj.holders, sizeof g_tj.holders, "%s", hold);
        g_tj.moved = mv; g_tj.bytes = by; g_tj.skipped = sk;
        InterlockedExchange(&g_tj.busy, 0);   /* 最后再放行，保证读到的结果已经写完 */
    }
    LeaveCriticalSection(&g_srv.lock);
    InterlockedDecrement(&g_trash_alive);
    return 0;
}

/* 换入新线程句柄：上一轮的先等它退出（CAS 保证上一轮活儿已收尾，这里只是跨过
 * "busy 已放下、线程还没 return"的毫秒级尾巴），再关句柄，不泄漏。 */
static void slot_put(HANDLE *slot, HANDLE h)
{
    HANDLE old;
    EnterCriticalSection(&g_srv.lock);
    old = *slot;
    *slot = h;
    LeaveCriticalSection(&g_srv.lock);
    if (old) { WaitForSingleObject(old, 1000); CloseHandle(old); }
}

/* 提交一个删除作业；有作业在跑就返回 0（调用方回 409） */
static int trash_submit(int kind, const char *path)
{
    if (InterlockedCompareExchange(&g_tj.busy, 1, 0) != 0) return 0;
    EnterCriticalSection(&g_srv.lock);
    g_tj.gen++;
    g_tj.kind = kind;
    snprintf(g_tj.path, sizeof g_tj.path, "%s", path ? path : "");
    g_tj.code = -1;
    g_tj.msg[0] = 0;
    g_tj.holders[0] = 0;
    g_tj.moved = g_tj.bytes = g_tj.skipped = 0;
    LeaveCriticalSection(&g_srv.lock);
    InterlockedExchange(&g_tj.started_ms, (LONG)GetTickCount());
    HANDLE h = CreateThread(NULL, 0, trash_thread, NULL, 0, NULL);
    if (!h) {
        InterlockedExchange(&g_tj.busy, 0);
        return 0;
    }
    slot_put(&g_trash_h, h);
    return 1;
}

/* ---------- 选文件夹作业 ----------
 * 浏览器拿不到本机绝对路径，所以由本机进程弹 Windows 原生"选择文件夹"对话框。
 * 对话框是模态的 → 同样放后台线程，页面轮询结果，期间页面照常可用。 */
typedef struct {
    volatile LONG busy;
    volatile LONG gen;          /* 代际：与删除作业同一套防串写语义 */
    volatile LONG started_ms;
    char start[1200];
    int result;          /* 1=选中 0=取消 -1=失败 */
    char *path;          /* malloc；下一次作业时释放 */
    char msg[300];
} PickJob;
static PickJob g_pj;

static DWORD WINAPI pick_thread(LPVOID arg)
{
    (void)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    char *out = NULL;
    char msg[300];
    msg[0] = 0;
    LONG my_gen;
    EnterCriticalSection(&g_srv.lock);
    my_gen = g_pj.gen;
    LeaveCriticalSection(&g_srv.lock);
    int r = ds_pick_dir(g_pj.start, &out, msg, sizeof msg);
    EnterCriticalSection(&g_srv.lock);
    if (g_pj.gen == my_gen) {
        free(g_pj.path);
        g_pj.path = out;
        g_pj.result = r;
        snprintf(g_pj.msg, sizeof g_pj.msg, "%s", msg);
        InterlockedExchange(&g_pj.busy, 0);
    } else {
        free(out);   /* 已被看门狗强拆或新一轮已提交：这份过期结果直接丢掉 */
    }
    LeaveCriticalSection(&g_srv.lock);
    return 0;
}

/* 选目录的卡死看门狗（与删除同一把尺子）：弹窗线程挂死会让 pick 按钮永远 409，
 * 页面刷新后更没人知道弹窗还开着——10 分钟后强制放行，让用户能重新发起。 */
static void pick_watchdog(void)
{
    if (!InterlockedCompareExchange(&g_pj.busy, 0, 0)) return;
    LONG started = InterlockedCompareExchange(&g_pj.started_ms, 0, 0);
    if (job_elapsed_ms(started) < JOB_STUCK_MS) return;
    EnterCriticalSection(&g_srv.lock);
    if (InterlockedCompareExchange(&g_pj.busy, 0, 0) &&
        job_elapsed_ms(InterlockedCompareExchange(&g_pj.started_ms, 0, 0)) >= JOB_STUCK_MS) {
        g_pj.result = 0;
        snprintf(g_pj.msg, sizeof g_pj.msg,
                 "选择窗口超过 10 分钟没有操作，已放弃等待（窗口若还开着，在里面选完或直接关掉它即可）");
        g_pj.gen++;
        InterlockedExchange(&g_pj.busy, 0);
    }
    LeaveCriticalSection(&g_srv.lock);
}

static void emit_pick_status(SB *out)
{
    pick_watchdog();
    LONG busy = InterlockedCompareExchange(&g_pj.busy, 0, 0);
    EnterCriticalSection(&g_srv.lock);
    int res = g_pj.result;
    char pathbuf[1400];
    snprintf(pathbuf, sizeof pathbuf, "%s", g_pj.path ? g_pj.path : "");
    char msgbuf[300];
    snprintf(msgbuf, sizeof msgbuf, "%s", g_pj.msg);
    LeaveCriticalSection(&g_srv.lock);
    sb_add(out, "{\"busy\":");
    sb_add(out, busy ? "1" : "0");
    sb_add(out, ",\"result\":");
    if (busy) sb_add(out, "\"waiting\"");
    else sb_json_str(out, res == 1 ? "picked" : res == 0 ? "cancelled" : "failed");
    sb_add(out, ",\"path\":");
    sb_json_str(out, pathbuf);
    sb_add(out, ",\"error\":");
    sb_json_str(out, msgbuf);
    sb_add(out, "}");
}

/* 删除作业的卡死看门狗（见 JOB_STUCK_MS 处的说明）；trash-status 每次被轮询都会走到 */
static void trash_watchdog(void)
{
    if (!InterlockedCompareExchange(&g_tj.busy, 0, 0)) return;
    LONG started = InterlockedCompareExchange(&g_tj.started_ms, 0, 0);
    if (job_elapsed_ms(started) < JOB_STUCK_MS) return;
    EnterCriticalSection(&g_srv.lock);
    if (InterlockedCompareExchange(&g_tj.busy, 0, 0) &&
        job_elapsed_ms(InterlockedCompareExchange(&g_tj.started_ms, 0, 0)) >= JOB_STUCK_MS) {
        g_tj.code = -2;                       /* 专属代号：前端收到 "stuck" 说人话 */
        snprintf(g_tj.msg, sizeof g_tj.msg,
                 "这条作业超过 10 分钟没有完成（多半被系统接口卡住），已放弃等待，可以重新提交。");
        g_tj.holders[0] = 0;
        g_tj.moved = g_tj.bytes = g_tj.skipped = 0;
        g_tj.gen++;                           /* 卡死线程若之后醒来，写不进这里 */
        InterlockedExchange(&g_tj.busy, 0);
    }
    LeaveCriticalSection(&g_srv.lock);
}

static void emit_trash_status(SB *out)
{
    char num[256];
    trash_watchdog();
    LONG busy = InterlockedCompareExchange(&g_tj.busy, 0, 0);
    EnterCriticalSection(&g_srv.lock);
    int code = g_tj.code;
    char msg[300];
    snprintf(msg, sizeof msg, "%s", g_tj.msg);
    char hold[400];
    snprintf(hold, sizeof hold, "%s", g_tj.holders);
    uint64_t mv = g_tj.moved, by = g_tj.bytes, sk = g_tj.skipped;
    LeaveCriticalSection(&g_srv.lock);
    LONG started = InterlockedCompareExchange(&g_tj.started_ms, 0, 0);
    unsigned long elapsed = busy ? job_elapsed_ms(started) : 0;
    sb_add(out, "{\"busy\":");
    sb_add(out, busy ? "1" : "0");
    snprintf(num, sizeof num, ",\"elapsed_ms\":%lu,\"moved\":%llu,\"bytes\":%llu,\"skipped\":%llu",
             elapsed, (unsigned long long)mv, (unsigned long long)by, (unsigned long long)sk);
    sb_add(out, num);
    sb_add(out, ",\"code\":");
    /* code=-1=从没跑过作业（零初始化是 0，恰好是 "ok"——不拦下来会把"没发生过"报成成功）；
     * code=-2=看门狗强拆的卡死作业。其余走统一的枚举名字表。 */
    if (busy) sb_add(out, "\"running\"");
    else if (code == -1) sb_add(out, "\"idle\"");
    else if (code == -2) sb_add(out, "\"stuck\"");
    else sb_json_str(out, ds_trash_code_name(code));
    sb_add(out, ",\"error\":");
    sb_json_str(out, msg);
    /* 是谁占着它：删不掉时才有，最多 3 个进程名（Restart Manager，只查不杀） */
    if (hold[0]) {
        sb_add(out, ",\"holders\":[");
        char *ctx = NULL;
        char *line = strtok_s(hold, "\n", &ctx);
        int firsth = 1;
        while (line) {
            if (!firsth) sb_add(out, ",");
            sb_json_str(out, line);
            firsth = 0;
            line = strtok_s(NULL, "\n", &ctx);
        }
        sb_add(out, "]");
    }
    sb_add(out, "}");
}

/* ---------- 访问令牌（防浏览器里恶意网页驱动删除接口，即 CSRF） ----------
 * 启动生成随机 token：页面经 /?t=<token> 进入时种下 HttpOnly Cookie；
 * 根路径与 /api 下全部端点，三通道任一即可：Cookie、X-Ds-Token 头、query t=。
 * 跨源网页既读不到 Cookie 也带不了自定义头（会被 CORS 预检拦下），无 token 一律 403。 */
static char g_token[33];

static void token_generate(void)
{
    unsigned char raw[16] = { 0 };
    if (BCryptGenRandom(NULL, raw, sizeof raw, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        ULONGLONG t = GetTickCount64(); /* 随机源不可用时的本地兜底 */
        for (int i = 0; i < 16; i++) { raw[i] = (unsigned char)(t ^ (t >> (i % 8))); t *= 0x9E3779B97F4A7C15ULL; }
    }
    static const char *HEXD = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        g_token[i * 2] = HEXD[raw[i] >> 4];
        g_token[i * 2 + 1] = HEXD[raw[i] & 0xF];
    }
    g_token[32] = 0;
}

/* 逐行取某个头部的值（大小写不敏感的名字，值两端空白已剥）；找不到返回 NULL。
 * 老版本用 strstr 在整个头部块里找令牌子串——那样 Referer 等别的头里带上也能蒙混过关。 */
static const char *header_line(const char *hdr, const char *name, size_t *vlen)
{
    size_t nl = strlen(name);
    for (const char *p = hdr; p && *p; ) {
        const char *eol = strstr(p, "\r\n");
        size_t ll = eol ? (size_t)(eol - p) : strlen(p);
        if (ll > nl && p[nl] == ':') {
            size_t i = 0;
            for (; i < nl; i++) {
                char a = p[i], b = name[i];
                if (a >= 'A' && a <= 'Z') a += 32;
                if (b >= 'A' && b <= 'Z') b += 32;  /* 两侧都折叠大小写：只折一侧等于永远不匹配 */
                if (a != b) break;
            }
            if (i == nl) {
                const char *v = p + nl + 1;
                const char *end = p + ll;
                while (v < end && (*v == ' ' || *v == '\t')) v++;
                while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
                if (vlen) *vlen = (size_t)(end - v);
                return v;
            }
        }
        p = eol ? eol + 2 : NULL;
    }
    return NULL;
}

/* 定长比较：长度必须正好对上（不靠 NUL，令牌是 32 位十六进制） */
static int eq_exact(const char *v, size_t vlen, const char *want)
{
    return v && vlen == strlen(want) && !memcmp(v, want, vlen);
}

static int token_ok(const char *hdr, const char *query)
{
    /* Cookie: ds_token=…；从 Cookie 里精确挑出键名（不是全块子串搜索） */
    size_t clen = 0;
    const char *cookie = header_line(hdr, "Cookie", &clen);
    if (cookie) {
        char pat[16] = "ds_token=";
        const char *p = cookie, *end = cookie + clen;
        while (p < end) {
            if ((p == cookie || (p > cookie && (p[-1] == ';' || p[-1] == ' '))) && end - p > 9 &&
                !memcmp(p, pat, 9)) {
                const char *v = p + 9;
                size_t vl = 0;
                while (v + vl < end && v[vl] != ';') vl++;
                if (eq_exact(v, vl, g_token)) return 1;
            }
            const char *semi = memchr(p, ';', (size_t)(end - p));
            if (!semi) break;
            p = semi + 1;
            while (p < end && *p == ' ') p++;
        }
    }
    size_t hlen = 0;
    const char *xt = header_line(hdr, "X-Ds-Token", &hlen);
    if (eq_exact(xt, hlen, g_token)) return 1;
    if (query) {
        const char *t = NULL;
        if (strncmp(query, "t=", 2) == 0) t = query + 2;
        else { const char *amp = strstr(query, "&t="); if (amp) t = amp + 3; }
        if (t && strlen(t) >= 32 && !strncmp(t, g_token, 32)) return 1;
    }
    return 0;
}

/* Host 白名单：只认本机回环名。防 DNS 重绑定——外部域名解析到 127.0.0.1 时浏览器
 * 会把该域名写进 Host，这里直接挡掉（配合令牌形成两道闸） */
static int host_ok(const char *hdr)
{
    size_t hl = 0;
    const char *h = header_line(hdr, "Host", &hl);
    if (!h) return 0;
    if (hl >= 9 && !memcmp(h, "127.0.0.1", 9) && (hl == 9 || h[9] == ':')) return 1;
    if (hl >= 9 && !memcmp(h, "localhost", 9) && (hl == 9 || h[9] == ':')) return 1;
    if (hl >= 5 && !memcmp(h, "[::1]", 5) && (hl == 5 || h[5] == ':')) return 1;
    return 0;
}

static void status_set(const char *phase, const char *err)
{
    EnterCriticalSection(&g_srv.lock);
    snprintf(g_srv.phase, sizeof g_srv.phase, "%s", phase);
    if (err) snprintf(g_srv.error, sizeof g_srv.error, "%s", err);
    else g_srv.error[0] = 0;
    LeaveCriticalSection(&g_srv.lock);
}

static void free_results_locked(void)
{
    for (int i = 0; i < g_srv.nscanners; i++) {
        dup_free(g_srv.dups[i], g_srv.ndups[i]);
        scan_free(g_srv.scanners[i]);
    }
    free(g_srv.scanners); free(g_srv.dups); free(g_srv.ndups);
    g_srv.scanners = NULL; g_srv.dups = NULL; g_srv.ndups = NULL;
    g_srv.nscanners = 0; g_srv.scan_cap = 0;
    plan_free(g_srv.plan);
    g_srv.plan = NULL;
    free(g_srv.report_cache);
    g_srv.report_cache = NULL;
}

/* ---------- 快照：每次扫完自动存一份，"跟上一次比"就靠它 ----------
 * 存两个文件（每个扫描根一组）：<i>.dsnk 是这次、<i>.prev.dsnk 是上一次；
 * 目录默认在 %LOCALAPPDATA%\cmchen-sonar\snap（验收时用 DS_SNAP_DIR 指到 build/，别碰用户目录）。
 * 为什么有节点上限：DSNK 大小跟节点数成正比，百万文件的盘能写出上百 MB —— 太大就不存，
 * 并在接口里明说这次没存，绝不偷偷写一个巨大的文件到用户机器上。 */
#define SNAP_MAX_NODES 300000

static void snap_dir(char *out, size_t outsz)
{
    char raw[1000];
    const char *env = getenv("DS_SNAP_DIR");
    if (env && env[0]) snprintf(raw, sizeof raw, "%s", env);
    else {
        const char *la = getenv("LOCALAPPDATA");
        if (la && la[0]) snprintf(raw, sizeof raw, "%s/cmchen-sonar/snap", la);
        else snprintf(raw, sizeof raw, "cmchen-sonar-snap");
    }
    /* 统一成绝对路径：无论给的是相对还是绝对写法，建目录与存文件都走同一条路 */
    char *a = abs_path(raw);
    snprintf(out, outsz, "%s", a ? a : raw);
    free(a);
}

/* 逐段建目录（CreateDirectoryW 一层层来）。
 * 为什么不用 SHCreateDirectoryExW：实测在这个进程里它对不存在的路径不生效
 * （返回也看不出问题），结果就是"快照一直没写成功、而调用方以为写过了"——
 * 这种"看起来干了其实没干"的 API 一律换成自己能验证的实现。 */
static int make_dir_tree(const wchar_t *w)
{
    if (!w || !w[0]) return 0;
    wchar_t tmp[1200];
    size_t n = wcslen(w);
    if (n >= 1200) return 0;
    wcscpy(tmp, w);
    for (size_t i = 3; i <= n; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/' || tmp[i] == 0) {
            wchar_t save = tmp[i];
            tmp[i] = 0;
            CreateDirectoryW(tmp, NULL);   /* 已存在也无所谓 */
            tmp[i] = save;
            if (save == 0) break;
        }
    }
    return GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}

/* 扫描线程调（scanning 仍为 1、结果集没人动，所以不用持锁） */
static void snap_save_all(void)
{
    char dir[1100];
    snap_dir(dir, sizeof dir);
    wchar_t *wdir = fs_utf8_to_utf16(dir, -1);
    int made = wdir ? make_dir_tree(wdir) : 0;
    free(wdir);
    if (!made) return;   /* 目录建不出来就不写：宁可这次没有快照，也不把文件散到别处 */
    for (int i = 0; i < g_srv.nscanners && i < 16; i++) {
        const Scanner *s = g_srv.scanners[i];
        if (!s || scan_node_count(s) > SNAP_MAX_NODES) continue;
        char cur[1400], prev[1400], curroot[1400], prevroot[1400];
        snprintf(cur, sizeof cur, "%s/%d.dsnk", dir, i);
        snprintf(prev, sizeof prev, "%s/%d.prev.dsnk", dir, i);
        snprintf(curroot, sizeof curroot, "%s/%d.root", dir, i);
        snprintf(prevroot, sizeof prevroot, "%s/%d.prev.root", dir, i);
        wchar_t *wc = fs_utf8_to_utf16(cur, -1);
        wchar_t *wp = fs_utf8_to_utf16(prev, -1);
        wchar_t *wr1 = fs_utf8_to_utf16(curroot, -1);
        wchar_t *wr2 = fs_utf8_to_utf16(prevroot, -1);
        if (wc && wp && GetFileAttributesW(wc) != INVALID_FILE_ATTRIBUTES)
            MoveFileExW(wc, wp, MOVEFILE_REPLACE_EXISTING);   /* 上次那份留成 prev */
        if (wr1 && wr2 && GetFileAttributesW(wr1) != INVALID_FILE_ATTRIBUTES)
            MoveFileExW(wr1, wr2, MOVEFILE_REPLACE_EXISTING); /* 连同"上一份属于哪个根"一起留 */
        free(wc); free(wp); free(wr1); free(wr2);
        if (snap_save(s, cur) == SNAP_OK) {
            /* 快照重建出来的树不带根路径（scan_build 没这个字段），所以把"这份快照是哪个根"
             * 单独写一个旁挂文件——对比时要靠它确认"上次扫的是不是同一个地方"。 */
            char rootf[1400];
            snprintf(rootf, sizeof rootf, "%s/%d.root", dir, i);
            wchar_t *wr = fs_utf8_to_utf16(rootf, -1);
            FILE *rf = wr ? _wfopen(wr, L"wb") : NULL;
            if (rf) {
                const char *ra = scan_abspath(s);
                if (ra) fputs(ra, rf);
                fclose(rf);
            }
            free(wr);
        }
    }
    /* 陈旧高索引自清：先扫过三个盘（0/1/2）再只扫一个自定义目录时，1.*、2.* 既没人轮转
     * 也没人读——"每根最多两份"的承诺只覆盖了当前根数以内，这里把多出来的索引删干净，
     * 不给用户机器留一份永远滞留的旧快照。 */
    for (int i = g_srv.nscanners; i < 16; i++) {
        static const char *SUF[4] = { ".dsnk", ".prev.dsnk", ".root", ".prev.root" };
        for (int k = 0; k < 4; k++) {
            char p[1400];
            snprintf(p, sizeof p, "%s/%d%s", dir, i, SUF[k]);
            purge_housekeeping_delete(p);
        }
    }
}

static void report_build_locked(SB *out);   /* 定义在下方：扫描线程发布 ready 前预构建 */

/* 后文才定义、扫描线程就要用的两个路径工具：先声明 */
static char *abs_disp(const char *p);
static int same_path_ci(const char *a, const char *b);

/* 自定义根的进度分母：拿"上一次完成的这份快照"（<idx>.dsnk + <idx>.root）的根大小当估计。
 * 没有可比快照（第一次扫 / 换了地方 / 节点超限没存）就返回 0——前端退化成
 * "已看 X 字节 + 速度"的不定进度。为什么不再跑 scan_measure_root：那是把整棵目录树
 * 完整枚举第二遍（只为给百分比配个分母），比建树遍本身还重，冷盘上等于耗时翻倍；
 * 一个"上次扫过的估计值"足够撑起百分比，且首次扫描如实说"估不了"而不编数字。 */
static uint64_t snap_prev_denom(const char *root_utf8, int idx)
{
    char dir[1100], rootf[1400], dsnkf[1400];
    snap_dir(dir, sizeof dir);
    snprintf(rootf, sizeof rootf, "%s/%d.root", dir, idx);
    snprintf(dsnkf, sizeof dsnkf, "%s/%d.dsnk", dir, idx);
    char ro[1400];
    ro[0] = 0;
    wchar_t *wr = fs_utf8_to_utf16(rootf, -1);
    FILE *rf = wr ? _wfopen(wr, L"rb") : NULL;
    if (rf) { size_t got = fread(ro, 1, sizeof ro - 1, rf); ro[got] = 0; fclose(rf); }
    free(wr);
    if (!ro[0]) return 0;
    char *rn = abs_disp(root_utf8);
    int same = rn && same_path_ci(ro, rn);
    free(rn);
    if (!same) return 0;                       /* 上次扫的不是这个地方：没有可比的分母 */
    int err = 0;
    Scanner *s = snap_load(dsnkf, &err);
    if (!s) return 0;
    const Node *rn2 = scan_node(s, scan_root(s));
    uint64_t v = rn2 ? rn2->size : 0;
    scan_free(s);
    return v;
}

/* 页面关闭后的自动清理：释放全部运行态 + 移除约定的临时目录（本程序平时零临时文件，
 * 此处是保险丝）。返回后主循环 break，进程正常退出。 */
static void cleanup_run_state(void)
{
    /* ① 先立停止要求，再等线程收尾——扫描在帧间看到就收手，删除最多再给一分钟把作业跑完
     *    （宁可退出慢一点也不留下"删一半"的目录），选目录弹窗只等 2 秒（它没有磁盘状态）。
     *    等待全程不持锁：被等的线程自己要拿锁，持锁等就是死锁。 */
    InterlockedExchange(&g_srv.stop_req, 1);
    int all = 1;
    HANDLE h;
    EnterCriticalSection(&g_srv.lock);
    h = g_scan_h; g_scan_h = NULL;
    LeaveCriticalSection(&g_srv.lock);
    if (h) { all &= (WaitForSingleObject(h, 10000) == WAIT_OBJECT_0); CloseHandle(h); }
    EnterCriticalSection(&g_srv.lock);
    h = g_trash_h; g_trash_h = NULL;
    LeaveCriticalSection(&g_srv.lock);
    if (h) { all &= (WaitForSingleObject(h, 60000) == WAIT_OBJECT_0); CloseHandle(h); }
    EnterCriticalSection(&g_srv.lock);
    h = g_pick_h; g_pick_h = NULL;
    LeaveCriticalSection(&g_srv.lock);
    if (h) { all &= (WaitForSingleObject(h, 2000) == WAIT_OBJECT_0); CloseHandle(h); }

    /* ② 线程都停了才释放结果——这正是原来竞态的病根：告别信路径直接 free_results，
     *    扫描线程手里还攥着 plan 和树在跑（use-after-free）。等不到就整块跳过：
     *    进程马上退出，内存交给 OS 回收，远比在活动线程脚下释放安全。 */
    EnterCriticalSection(&g_srv.lock);
    if (all) free_results_locked();
    LeaveCriticalSection(&g_srv.lock);
    char tmp[MAX_PATH + 32];
    if (GetTempPathA(MAX_PATH, tmp)) {
        char dir[MAX_PATH + 64];
        snprintf(dir, sizeof dir, "%scmchen-sonar", tmp);
        wchar_t *w = fs_utf8_to_utf16(dir, -1);
        if (w) { RemoveDirectoryW(w); free(w); } /* 空目录才移除；不存在也无妨 */
    }
}

/* 停止/停机：把半成品结果就地清掉、状态回 idle。全程锁内完成——并发读者要么看到
 * 旧的完整状态、要么看到干净的 idle，看不到半截（pending_cache 是还没移交的报告，
 * 还没进 g_srv，得由这里顺手放掉）。 */
static void scan_abort(SB *pending_cache)
{
    EnterCriticalSection(&g_srv.lock);
    if (pending_cache) { free(pending_cache->buf); pending_cache->buf = NULL; }
    free_results_locked();
    snprintf(g_srv.phase, sizeof g_srv.phase, "idle");
    g_srv.error[0] = 0;
    g_srv.cur[0] = 0;
    g_srv.recent[0] = 0;
    g_srv.scanning = 0;
    LeaveCriticalSection(&g_srv.lock);
}

/* 发布 ready（或在停止要求下放弃）。报告构建 + 存快照要花几秒，用户可能在这中间点了
 * 停止——发布前在锁内再看一眼，绝不把人家已经放弃的结果又端出来。 */
static void publish_finish(SB *cache)
{
    EnterCriticalSection(&g_srv.lock);
    if (g_srv.stop_req) {
        free(cache->buf);
        free_results_locked();
        snprintf(g_srv.phase, sizeof g_srv.phase, "idle");
        g_srv.error[0] = 0;
        g_srv.scanning = 0;
    } else {
        g_srv.report_cache = cache->buf;   /* 所有权移交；失败(NULL)时 /api/report 回 409 */
        snprintf(g_srv.phase, sizeof g_srv.phase, "ready");
        g_srv.scanning = 0;
        g_srv.cur[0] = 0;
        g_srv.recent[0] = 0;
    }
    LeaveCriticalSection(&g_srv.lock);
}

static DWORD WINAPI scan_thread(LPVOID arg)
{
    (void)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    EnterCriticalSection(&g_srv.lock);
    ScanPlan *plan = g_srv.plan;
    int n = plan ? plan->nroots : 0;
    g_srv.roots_total = n;
    g_srv.roots_done = 0;
    g_srv.files = g_srv.bytes = 0;
    g_srv.bytes_total = 0;
    LeaveCriticalSection(&g_srv.lock);
    dup_set_cancel(&g_srv.stop_req);  /* 去重阶段也认停止要求（它才是最慢的一步） */

    uint64_t prev_files = 0, prev_bytes = 0;
    for (int i = 0; i < n; i++) {
        if (InterlockedCompareExchange(&g_srv.stop_req, 0, 0)) { scan_abort(NULL); return 0; }
        /* 分母两种来法：盘根（X: 或 X:\）直接用卷"已用字节"（瞬时）；自定义根拿上次快照的
         * 根大小当估计、估不到就 0（前端退化为不定进度）——不再为了百分比把整棵树扫两遍。 */
        uint64_t denom = 0;
        {
            const char *rp = plan->roots[i];
            size_t rl = strlen(rp);
            int is_drive_root = 0;
            if (rl == 2 || (rl == 3 && (rp[2] == '/' || rp[2] == 92)))
                if ((rp[0] >= 'A' && rp[0] <= 'Z') || (rp[0] >= 'a' && rp[0] <= 'z'))
                    if (rp[1] == ':') is_drive_root = 1;
            if (is_drive_root) {
                wchar_t *w = fs_utf8_to_utf16(plan->roots[i], -1);
                ULARGE_INTEGER a, b, c2;
                if (w && GetDiskFreeSpaceExW(w, &a, &b, &c2)) denom = b.QuadPart - c2.QuadPart;
                free(w);
            } else {
                denom = snap_prev_denom(plan->roots[i], i);
            }
        }
        EnterCriticalSection(&g_srv.lock);
        g_srv.bytes_total += denom;
        LeaveCriticalSection(&g_srv.lock);
        Scanner *s = scan_begin(plan->roots[i]);
        if (!s) {
            char msg[160];
            snprintf(msg, sizeof msg, "scan_begin OOM (%s)", plan->roots[i]);
            status_set("error", msg);
            EnterCriticalSection(&g_srv.lock); g_srv.scanning = 0; LeaveCriticalSection(&g_srv.lock);
            return 0;
        }
        scan_set_excludes(s, (const char *const *)plan->excluded, plan->nexcluded);
        int aborted = 0;
        while (!scan_done(s)) {
            if (InterlockedCompareExchange(&g_srv.stop_req, 0, 0)) { scan_free(s); aborted = 1; break; }
            scan_step_ms(s, 40);
            uint64_t f, d, b;
            char cur[400], rec[1500];
            scan_progress(s, &f, &d, &b, cur, sizeof cur);
            scan_recent(s, rec, sizeof rec);
            EnterCriticalSection(&g_srv.lock);
            g_srv.files = prev_files + f;
            g_srv.bytes = prev_bytes + b;
            snprintf(g_srv.cur, sizeof g_srv.cur, "%s", cur);
            snprintf(g_srv.recent, sizeof g_srv.recent, "%s", rec);
            LeaveCriticalSection(&g_srv.lock);
        }
        if (aborted) { scan_abort(NULL); return 0; }
        if (scan_node_count(s) <= 1 && scan_err(s)) {
            char msg[220];
            snprintf(msg, sizeof msg, "root not scannable: %s (%s)", plan->roots[i], scan_err(s));
            status_set("error", msg);
            scan_free(s);
            EnterCriticalSection(&g_srv.lock); g_srv.scanning = 0; LeaveCriticalSection(&g_srv.lock);
            return 0;
        }
        EnterCriticalSection(&g_srv.lock);
        if (g_srv.nscanners >= g_srv.scan_cap) {
            int nc = g_srv.scan_cap ? g_srv.scan_cap * 2 : 8;
            Scanner **ps = (Scanner **)realloc(g_srv.scanners, (size_t)nc * sizeof(Scanner *));
            DupGroup **pd = (DupGroup **)realloc(g_srv.dups, (size_t)nc * sizeof(DupGroup *));
            int *pn = (int *)realloc(g_srv.ndups, (size_t)nc * sizeof(int));
            if (ps) g_srv.scanners = ps;
            if (pd) g_srv.dups = pd;
            if (pn) g_srv.ndups = pn;
            g_srv.scan_cap = nc;
        }
        g_srv.scanners[g_srv.nscanners] = s;
        g_srv.dups[g_srv.nscanners] = NULL;
        g_srv.ndups[g_srv.nscanners] = 0;
        g_srv.nscanners++;
        g_srv.roots_done = i + 1;
        LeaveCriticalSection(&g_srv.lock);
        {
            uint64_t f, d, b;
            scan_progress(s, &f, &d, &b, NULL, 0);
            prev_files += f;
            prev_bytes += b;
        }
    }
    status_set("dedup", NULL);
    /* 可选跳过去重（整盘时最慢的一步，勾选后直接出报告） */
    {
        EnterCriticalSection(&g_srv.lock);
        int skip = g_srv.skip_dup;
        LeaveCriticalSection(&g_srv.lock);
        if (InterlockedCompareExchange(&g_srv.stop_req, 0, 0)) { scan_abort(NULL); return 0; }
        if (skip) {
            SB cache; cache.buf = NULL; cache.len = cache.cap = 0;
            report_build_locked(&cache);
            snap_save_all();                     /* 顺手存快照：下次扫描就能"跟上一次比" */
            publish_finish(&cache);
            return 0;
        }
    }
    /* 去重是重活（要读文件内容），必须在锁外跑；每完成一块盘持锁发布一次，
     * 否则整段去重期间 /api/status 全部被堵死——页面表现为"扫一半卡住"（已实测复现过）。 */
    for (int i = 0; i < g_srv.nscanners; i++) {
        if (InterlockedCompareExchange(&g_srv.stop_req, 0, 0)) { scan_abort(NULL); return 0; }
        DupGroup *gs = NULL;
        int ng = dup_run(g_srv.scanners[i], &gs);
        EnterCriticalSection(&g_srv.lock);
        g_srv.dups[i] = gs;
        g_srv.ndups[i] = ng;
        g_srv.roots_done = i + 1;
        LeaveCriticalSection(&g_srv.lock);
    }
    /* 预构建报告缓存：此刻 scanning 仍为 1，结果集无人会动；构建完由 publish_finish 发布 */
    if (InterlockedCompareExchange(&g_srv.stop_req, 0, 0)) { scan_abort(NULL); return 0; }
    {
        SB cache; cache.buf = NULL; cache.len = cache.cap = 0;
        report_build_locked(&cache);
        snap_save_all();                     /* 顺手存快照：下次扫描就能"跟上一次比" */
        publish_finish(&cache);
    }
    return 0;
}

static int start_scan(const char *mode, const char *root, int skip_dup)
{
    if (InterlockedCompareExchange(&g_srv.scanning, 1, 0) != 0) return 409;
    /* 删除线程可能正在读扫描结果做"是谁占着它"（无锁读）——它活着就不许释放旧结果重扫。
     * busy 挡正常作业，alive 挡"被看门狗强拆但线程还挂着"的僵尸。 */
    if (InterlockedCompareExchange(&g_tj.busy, 0, 0) ||
        InterlockedCompareExchange(&g_trash_alive, 0, 0)) {
        InterlockedExchange(&g_srv.scanning, 0);
        return 423;
    }
    ScanPlan *p = plan_build(mode, root);
    if (!p) {
        InterlockedExchange(&g_srv.scanning, 0);
        return 400;
    }
    InterlockedExchange(&g_srv.stop_req, 0);   /* 新扫描：清掉上一轮的停止要求 */
    EnterCriticalSection(&g_srv.lock);
    free_results_locked();
    g_srv.plan = p;
    g_srv.skip_dup = skip_dup;
    snprintf(g_srv.mode, sizeof g_srv.mode, "%.7s", mode ? mode : "");
    /* 立刻把 phase 立成 scanning：线程从创建到第一次状态更新之间有一个毫秒级空窗，
     * 不立住的话这期间 /api/status 还在报 idle（前端停止/恢复逻辑会误判）。 */
    snprintf(g_srv.phase, sizeof g_srv.phase, "scanning");
    g_srv.error[0] = 0;
    g_srv.files = g_srv.bytes = g_srv.bytes_total = 0;
    g_srv.roots_total = g_srv.roots_done = 0;
    g_srv.cur[0] = 0;
    g_srv.recent[0] = 0;
    LeaveCriticalSection(&g_srv.lock);
    HANDLE h = CreateThread(NULL, 0, scan_thread, NULL, 0, NULL);
    if (!h) {
        status_set("error", "CreateThread failed");
        EnterCriticalSection(&g_srv.lock); g_srv.scanning = 0; LeaveCriticalSection(&g_srv.lock);
        return 500;
    }
    slot_put(&g_scan_h, h);
    return 202;
}

/* ---------- 报告 ---------- */
typedef struct { const Scanner *s; const DupGroup *g; int root_idx; } GRef;
static int cmp_gref(const void *a, const void *b)
{
    const GRef *x = (const GRef *)a, *y = (const GRef *)b;
    if (x->g->size != y->g->size) return x->g->size > y->g->size ? -1 : 1;
    if (x->g->hash != y->g->hash) return x->g->hash < y->g->hash ? -1 : 1;
    return x->root_idx - y->root_idx;
}
typedef struct { uint64_t size; const char *path; } TopEnt;
static int cmp_topent(const void *a, const void *b)
{
    const TopEnt *x = (const TopEnt *)a, *y = (const TopEnt *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return strcmp(x->path, y->path);
}

typedef struct TG {
    char *key;              /* 组绝对路径 = 根 + rel 前缀（到命中模式结束处） */
    uint64_t size, files;
    struct TG *next;
} TG;

/* 节点绝对路径：scan_full_path 首段是根名，换成交易用 abspath 前缀（malloc，调用方 free） */
static char *abs_of_node(const Scanner *s, int node)
{
    char *fp = scan_full_path(s, node);
    if (!fp) return NULL;
    const char *slash = strchr(fp, '/');
    const char *rest = slash ? slash + 1 : "";
    const char *ab = scan_abspath(s);
    size_t al = strlen(ab);
    while (al > 1 && ab[al - 1] == '/') al--;
    size_t rl = strlen(rest);
    char *out = (char *)malloc(al + 1 + rl + 1);
    if (out) {
        memcpy(out, ab, al);
        out[al] = '/';
        memcpy(out + al + 1, rest, rl + 1);
    }
    free(fp);
    return out;
}

/* ASCII 大小写不敏感子串查找（"$recycle.bin" 识别用，免分配） */
static int ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return 0;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i]) {
            char a = p[i], b = needle[i];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
            i++;
        }
        if (i == nl) return 1;
    }
    return 0;
}

/* 类别卡：同一规则命中的所有目录聚合成一张卡（学 storage-analyzer 的"大户清单"，不是全盘点）。
 * 卡内 top 子项 = 该类别下最大的若干具体目录。 */
typedef struct TC {
    int rule;
    uint64_t size, files;
    int places;
    TG *groups;
    int ngroups;
    struct TC *next;
} TC;

/* 人类可读大小（"1.2 GB"），给动态文案用 */
static void human_size(uint64_t n, char *buf, size_t bufsz)
{
    double v = (double)n;
    const char *u = "B";
    if (v >= 1024.0) { v /= 1024.0; u = "KB"; }
    if (v >= 1024.0) { v /= 1024.0; u = "MB"; }
    if (v >= 1024.0) { v /= 1024.0; u = "GB"; }
    if (v >= 1024.0) { v /= 1024.0; u = "TB"; }
    if (v >= 100 || !strcmp(u, "B")) snprintf(buf, bufsz, "%d %s", (int)(v + 0.5), u);
    else snprintf(buf, bufsz, "%.1f %s", v, u);
}
/* 路径末 3 段（前加 … ），动态文案里避免甩全路径长串 */
static void short_path(const char *p, char *buf, size_t bufsz)
{
    size_t len = strlen(p);
    int slashes = 0;
    size_t cut = 0;
    for (size_t i = len; i > 0; i--) {
        if (p[i - 1] == '/') {
            slashes++;
            if (slashes == 3) { cut = i; break; }
        }
    }
    if (cut == 0) snprintf(buf, bufsz, "%s", p);
    else snprintf(buf, bufsz, "…/%s", p + cut);
}

#define TIER_TOP_SUBS 10

static void emit_tiers_locked(SB *out, uint64_t *recycle_bytes, uint64_t *recycle_files)
{
    TierTotals tot = { 0, 0, 0, 0 };
    TC *cats[3] = { NULL, NULL, NULL };
    for (int r = 0; r < g_srv.nscanners; r++) {
        const Scanner *s = g_srv.scanners[r];
        int N = scan_node_count(s), root = scan_root(s);
        for (int i = 0; i < N; i++) {
            const Node *nd = scan_node(s, i);
            if (!nd || i == root || nd->is_dir || nd->is_trunc) continue;
            char *rel = scan_rel_path(s, i);
            if (!rel) continue;
            if (recycle_bytes && ci_contains(rel, "$recycle.bin")) {
                *recycle_bytes += nd->self;
                if (recycle_files) (*recycle_files)++;
            }
            int mend = 0, rule = -1;
            Tier t = rules_match(rel, &mend, &rule);
            if (t == TIER_NONE) { tot.other += nd->self; free(rel); continue; }
            if (t == TIER_GREEN) tot.green += nd->self;
            else if (t == TIER_YELLOW) tot.yellow += nd->self;
            else tot.red += nd->self;
            int bucket = t == TIER_GREEN ? 0 : t == TIER_YELLOW ? 1 : 2;
            TC *cat = NULL;
            for (TC *c = cats[bucket]; c; c = c->next)
                if (c->rule == rule) { cat = c; break; }
            if (!cat) {
                cat = (TC *)calloc(1, sizeof(TC));
                if (!cat) { free(rel); continue; }
                cat->rule = rule;
                cat->next = cats[bucket];
                cats[bucket] = cat;
            }
            size_t alen = strlen(scan_abspath(s));
            char *key = (char *)malloc(alen + 1 + (size_t)mend + 1);
            TG *hit = NULL;
            if (key) {
                memcpy(key, scan_abspath(s), alen);
                key[alen] = '/';
                memcpy(key + alen + 1, rel, (size_t)mend);
                key[alen + 1 + mend] = 0;
                for (TG *g = cat->groups; g; g = g->next)
                    if (strcmp(g->key, key) == 0) { hit = g; break; }
                if (!hit) {
                    hit = (TG *)calloc(1, sizeof(TG));
                    if (hit) {
                        hit->key = key;
                        hit->next = cat->groups;
                        cat->groups = hit;
                        cat->ngroups++;
                        cat->places++;
                        key = NULL;
                    }
                } else free(key);
            }
            if (hit) { hit->size += nd->self; hit->files++; cat->size += nd->self; cat->files++; }
            free(rel);
        }
    }
    char num[80], hbuf[48], pbuf[512], what[1400];
    sb_add(out, "\"tiers\":{\"green\":{\"total\":");
    snprintf(num, sizeof num, "%llu", (unsigned long long)tot.green);
    sb_add(out, num);
    sb_add(out, ",\"items\":[");
    for (int bucket = 0; bucket < 3; bucket++) {
        if (bucket > 0) {
            /* 直接格式化拼接（原来用 [TOT] 占位再就地替换，既容易被截断又难读） */
            char tmp[192];
            snprintf(tmp, sizeof tmp, "]},\"%s\":{\"total\":%llu,\"items\":[",
                     bucket == 1 ? "yellow" : "red",
                     (unsigned long long)(bucket == 1 ? tot.yellow : tot.red));
            sb_add(out, tmp);
        }
        /* 类别按合计大小降序逐张输出（选择法），输出完释放 */
        int emitted = 0;
        for (;;) {
            TC *best = NULL, *bestprev = NULL;
            for (TC *c = cats[bucket], *pr = NULL; c; pr = c, c = c->next) {
                if (!best || c->size > best->size) { best = c; bestprev = pr; }
            }
            if (!best) break;
            RuleCopy rc;
            rules_copy(best->rule, &rc);
            if (emitted) sb_add(out, ",");
            emitted++;
            sb_add(out, "{\"label\":"); sb_json_str(out, rc.label ? rc.label : "");
            snprintf(num, sizeof num, ",\"size\":%llu,\"files\":%llu,\"places\":%d",
                     (unsigned long long)best->size, (unsigned long long)best->files, best->places);
            sb_add(out, num);
            /* 动态 what 第一句：落在实处的分布；后接该类别的底稿说明 */
            {
                TG *top1 = best->groups;
                for (TG *g = best->groups; g; g = g->next)
                    if (g->size > top1->size) top1 = g;
                short_path(top1 ? top1->key : "", pbuf, sizeof pbuf);
                human_size(best->size, hbuf, sizeof hbuf);
                if (best->places == 1)
                    snprintf(what, sizeof what, "整个扫描范围里就这一处：%s（约 %s）。%s",
                             pbuf, hbuf, rc.what ? rc.what : "");
                else
                    snprintf(what, sizeof what, "散落在 %d 处，合计约 %s；最大一处在 %s。%s",
                             best->places, hbuf, pbuf, rc.what ? rc.what : "");
                sb_add(out, ",\"what\":"); sb_json_str(out, what);
            }
            sb_add(out, ",\"can_delete\":"); sb_json_str(out, rc.can_delete ? rc.can_delete : "");
            sb_add(out, ",\"consequence\":"); sb_json_str(out, rc.consequence ? rc.consequence : "");
            sb_add(out, ",\"how\":"); sb_json_str(out, rc.how ? rc.how : "");
            /* top 子项：该类别下最大的具体目录（Top 10），其余折叠为 more */
            sb_add(out, ",\"top\":[");
            int sub = 0;
            uint64_t more_size = 0;
            int more_places = 0;
            for (;;) {
                TG *bg = NULL, *bprev = NULL;
                for (TG *g = best->groups, *pr = NULL; g; pr = g, g = g->next) {
                    if (!bg || g->size > bg->size) { bg = g; bprev = pr; }
                }
                if (!bg) break;
                if (sub < TIER_TOP_SUBS) {
                    if (sub) sb_add(out, ",");
                    sub++;
                    sb_add(out, "{\"path\":"); sb_json_str(out, bg->key);
                    /* 锚点对齐到段尾之后，可能落在"一个文件"上（比如 npm-cache.html），
                     * 带上类型，前端才知道该画 📄 还是 📂 */
                    int isdir = 0;
                    {
                        wchar_t *w = fs_utf8_to_utf16(bg->key, -1);
                        if (w) {
                            DWORD a = GetFileAttributesW(w);
                            isdir = (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
                            free(w);
                        }
                    }
                    snprintf(num, sizeof num, ",\"size\":%llu,\"files\":%llu,\"dir\":%d}",
                             (unsigned long long)bg->size, (unsigned long long)bg->files, isdir);
                    sb_add(out, num);
                } else { more_places++; more_size += bg->size; }
                if (bprev) bprev->next = bg->next;
                else best->groups = bg->next;
                free(bg->key);
                free(bg);
            }
            sb_add(out, "]");
            snprintf(num, sizeof num, ",\"more_places\":%d,\"more_size\":%llu}",
                     more_places, (unsigned long long)more_size);
            sb_add(out, num);
            if (bestprev) bestprev->next = best->next;
            else cats[bucket] = best->next;
            free(best);
        }
    }
    snprintf(num, sizeof num, "]},\"other\":%llu}", (unsigned long long)tot.other);
    sb_add(out, num);
}

static void send_json_sb(SOCKET c, int code, SB *sb);   /* 定义在下方 */
static int under_scanned_root(const char *path_utf8, int allow_root);   /* 定义在下方 */
static int find_node_by_abs(const Scanner *s, const char *abs_utf8, int *out_node);   /* 定义在下方 */

/* 这个路径在扫描树里属于哪一档灯（找不到节点就返回 TIER_NONE）。
 * 永久删除的白名单判定用它——"可不可删"必须由扫描结果说了算，不能信前端传来的东西。 */
static int tier_of_path(const char *path_utf8)
{
    /* 必须先绝对化：树里的路径是绝对路径，拿 "build/x" 这种相对路径来比一定比不中
     * （表现就是"明明是绿灯却说不属于绿灯"）。 */
    char *abs = abs_path(path_utf8);
    if (!abs) return TIER_NONE;
    int tier = TIER_NONE;
    for (int r = 0; r < g_srv.nscanners; r++) {
        int node = -1;
        if (!find_node_by_abs(g_srv.scanners[r], abs, &node)) continue;
        char *rel = scan_rel_path(g_srv.scanners[r], node);
        if (rel) {
            tier = (int)rules_tier_for_path(rel);
            free(rel);
        }
        break;
    }
    free(abs);
    return tier;
}

/* 在已扫描树中按绝对路径定位节点（逐段大小写不敏感下行） */
static int find_node_by_abs(const Scanner *s, const char *abs_utf8, int *out_node)
{
    char *low = lower_slash(abs_utf8);
    if (!low) return 0;
    char *rootlow = lower_slash(scan_abspath(s)); /* 根同步归一化（盘符大小写） */
    if (!rootlow) { free(low); return 0; }
    const char *root = rootlow;
    size_t rl = strlen(root);
    while (rl > 1 && root[rl - 1] == '/') rl--;
    int ok = 0;
    if (strlen(low) >= rl && strncmp(low, root, rl) == 0 && (low[rl] == '/' || low[rl] == 0)) {
        int cur = scan_root(s);
        ok = 1;
        const char *seg = low + rl;
        while (*seg == '/') seg++;
        while (ok && *seg) {
            const char *slash = strchr(seg, '/');
            size_t sl = slash ? (size_t)(slash - seg) : strlen(seg);
            const Node *nd = scan_node(s, cur);
            int child = -1;
            for (int c = nd->first_child; c >= 0; c = scan_node(s, c)->next_sib) {
                const char *nm = scan_name(s, c);
                if (strlen(nm) == sl) {
                    int eq = 1;
                    for (size_t i = 0; i < sl; i++) {
                        char a = seg[i], b = nm[i];
                        if (a >= 'A' && a <= 'Z') a += 32;
                        if (b >= 'A' && b <= 'Z') b += 32;
                        if (a != b) { eq = 0; break; }
                    }
                    if (eq) { child = c; break; }
                }
            }
            if (child < 0) { ok = 0; break; }
            cur = child;
            seg = slash ? slash + 1 : seg + sl;
        }
        if (ok && out_node) *out_node = cur;
    }
    free(rootlow);
    free(low);
    return ok;
}

/* ---------- 删除失败后的"是谁占着它" ----------
 * Restart Manager 只认文件，不认目录；所以目录失败时先从扫描树里挑最大的几个文件去问——
 * 大文件（日志、缓存）最可能是被占用的那个。整个诊断有预算（2 万节点），不能让它慢慢转。 */
typedef struct { uint64_t size; int node; } Probe;

static void probe_walk(const Scanner *s, int node, int depth, Probe *top, int *ntop, int cap, int *budget)
{
    if (depth > 64 || *budget <= 0) return;
    const Node *nd = scan_node(s, node);
    for (int ch = nd->first_child; ch >= 0 && *budget > 0; ch = scan_node(s, ch)->next_sib) {
        --(*budget);
        const Node *cn = scan_node(s, ch);
        if (cn->is_dir) { probe_walk(s, ch, depth + 1, top, ntop, cap, budget); continue; }
        if (cn->size == 0) continue;
        if (*ntop < cap) { top[*ntop].size = cn->size; top[*ntop].node = ch; (*ntop)++; }
        else {
            int min = 0;
            for (int i = 1; i < *ntop; i++) if (top[i].size < top[min].size) min = i;
            if (cn->size > top[min].size) { top[min].size = cn->size; top[min].node = ch; }
        }
    }
}

static void fill_holders(const char *path_abs, char *out, size_t outsz)
{
    out[0] = 0;
    if (!path_abs || !path_abs[0]) return;
    if (ds_trash_holders(path_abs, out, outsz) > 0) return;   /* 文件：直接问 */
    const Scanner *hit = NULL;
    int node = -1;
    for (int r = 0; r < g_srv.nscanners && !hit; r++) {
        if (find_node_by_abs(g_srv.scanners[r], path_abs, &node)) hit = g_srv.scanners[r];
    }
    if (!hit) return;
    const Node *nd = scan_node(hit, node);
    if (!nd->is_dir) return;
    Probe top[5];
    int ntop = 0, budget = 20000;
    probe_walk(hit, node, 0, top, &ntop, 5, &budget);
    for (int i = 0; i < ntop; i++) {
        char *fp = abs_of_node(hit, top[i].node);
        if (fp) {
            if (ds_trash_holders(fp, out, outsz) > 0) { free(fp); return; }
            free(fp);
        }
    }
}

/* GET /api/snap-diff：跟"上一次扫描"比。
 * 每个扫描根一组快照文件；这里逐个和上一次的快照对比，合并成一张"变化最大的 N 项"清单。
 * 榜单规则：按 |变化量| 从大到小，并且**祖先已经在榜上的项不再单列**
 * （否则 C:\ 和 C:\Users 会把整张榜占满，用户什么也看不出来）。 */
static int same_path_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = (*a == '\\') ? '/' : *a;
        char cb = (*b == '\\') ? '/' : *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

/* 展示用绝对路径：快照里存的是"启动时给的那个写法"，可能是相对路径；
 * 统一成绝对路径再比较/展示，顺带把 E:、e:/、E:\ 这类写法差异也容掉。 */
static char *abs_disp(const char *p)
{
    char *a = abs_path(p);
    if (!a) return NULL;
    for (char *q = a; *q; q++) { if (*q == '\\') *q = '/'; }
    return a;
}

typedef struct { char *path; uint64_t now, prev; } DiffIt;

static int cmp_diffit(const void *x, const void *y)
{
    const DiffIt *a = (const DiffIt *)x, *b = (const DiffIt *)y;
    uint64_t da = a->now > a->prev ? a->now - a->prev : a->prev - a->now;
    uint64_t db = b->now > b->prev ? b->now - b->prev : b->prev - b->now;
    if (da != db) return da > db ? -1 : 1;
    size_t la = strlen(a->path), lb = strlen(b->path);
    if (la != lb) return la > lb ? -1 : 1;      /* 同票：更深（更具体）的排前面 */
    return strcmp(a->path, b->path);
}

static void diffit_push(DiffIt **v, int *n, int *cap, char *path, uint64_t now, uint64_t prev)
{
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 256;
        DiffIt *p = (DiffIt *)realloc(*v, (size_t)nc * sizeof(DiffIt));
        if (!p) { free(path); return; }
        *v = p; *cap = nc;
    }
    (*v)[*n].path = path;
    (*v)[*n].now = now;
    (*v)[*n].prev = prev;
    (*n)++;
}

static void emit_snap_diff(SB *out)
{
    char dir[1100];
    snap_dir(dir, sizeof dir);
    DiffIt *its = NULL;
    int nit = 0, icap = 0, nroots = 0, nskip = 0, nloadfail = 0, nmismatch = 0;
    int cnt_add = 0, cnt_chg = 0, cnt_rm = 0;
    uint64_t tot_now = 0, tot_prev = 0;
    char prev_time[64] = "";
    for (int i = 0; i < g_srv.nscanners && i < 16; i++) {
        const Scanner *now = g_srv.scanners[i];
        if (!now) continue;
        if (scan_node_count(now) > SNAP_MAX_NODES) { nskip++; continue; }
        char prevf[1400];
        snprintf(prevf, sizeof prevf, "%s/%d.prev.dsnk", dir, i);
        /* 上一次的根跟这次不一样（比如上次扫的是别的盘）就不比，免得报一堆假"新增"；
         * 为什么没得比会如实写进结果里——用户看到空榜时至少知道原因。 */
        int err = 0;
        Scanner *old = snap_load(prevf, &err);
        if (!old) {
            if (err == SNAP_CRC || err == SNAP_FORMAT) {
                /* 半截/损坏的快照（写到一半被强杀）：就地自愈删掉——留着它每轮都报
                 * loadfail，下一轮存快照时还会被轮转成"上一份"继续传染。
                 * 物理删除统一走 purge.c 的内部清理入口（全工程的物理删除 API 只许在那一个文件里）。 */
                char rootf[1400];
                snprintf(rootf, sizeof rootf, "%s/%d.prev.root", dir, i);
                purge_housekeeping_delete(prevf);
                purge_housekeeping_delete(rootf);
            }
            nloadfail++;
            continue;
        }
        /* 根不一样（比如上次扫的是别的盘）就别比，免得报一堆假"新增" */
        {
            char rootf[1400], ro[1400];
            snprintf(rootf, sizeof rootf, "%s/%d.prev.root", dir, i);
            ro[0] = 0;
            wchar_t *wr = fs_utf8_to_utf16(rootf, -1);
            FILE *rf = wr ? _wfopen(wr, L"rb") : NULL;
            if (rf) { size_t got = fread(ro, 1, sizeof ro - 1, rf); ro[got] = 0; fclose(rf); }
            free(wr);
            char *rn2 = abs_disp(scan_abspath(now));
            int same = ro[0] && same_path_ci(ro, rn2);
            free(rn2);
            if (!same) { nmismatch++; scan_free(old); continue; }
        }
        if (!prev_time[0]) {
            wchar_t *wp = fs_utf8_to_utf16(prevf, -1);
            WIN32_FILE_ATTRIBUTE_DATA fa;
            if (wp && GetFileAttributesExW(wp, GetFileExInfoStandard, &fa)) {
                FILETIME ft; SYSTEMTIME st;
                FileTimeToLocalFileTime(&fa.ftLastWriteTime, &ft);
                FileTimeToSystemTime(&ft, &st);
                snprintf(prev_time, sizeof prev_time, "%04d-%02d-%02d %02d:%02d",
                         st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
            }
            free(wp);
        }
        SnapChange *ad = NULL, *ch = NULL, *rm = NULL;
        int na = 0, nc = 0, nr = 0;
        if (snap_compare(old, now, &ad, &na, &ch, &nc, &rm, &nr) == SNAP_OK) {
            nroots++;
            cnt_add += na; cnt_chg += nc; cnt_rm += nr;
            char *root = abs_disp(scan_abspath(now));   /* 展示统一绝对路径 */
            const char *fmt[3] = { "ch", "ad", "rm" };
            (void)fmt;
            /* 根本身不进榜：它的变化量就是总量变化，已经在 totals 里说过了 */
            for (int k = 0; k < nc; k++) {
                if (!ch[k].path[0]) continue;
                diffit_push(&its, &nit, &icap, fs_path_join(root, ch[k].path), ch[k].size, ch[k].prev);
            }
            for (int k = 0; k < na; k++) {
                if (!ad[k].path[0]) continue;
                diffit_push(&its, &nit, &icap, fs_path_join(root, ad[k].path), ad[k].size, 0);
            }
            for (int k = 0; k < nr; k++) {
                if (!rm[k].path[0]) continue;
                diffit_push(&its, &nit, &icap, fs_path_join(root, rm[k].path), 0, rm[k].prev);
            }
            free(root);
            int rn = scan_root(now), ro = scan_root(old);
            tot_now += scan_node(now, rn) ? scan_node(now, rn)->size : 0;
            tot_prev += scan_node(old, ro) ? scan_node(old, ro)->size : 0;
        }
        for (int k = 0; k < na; k++) free(ad[k].path);
        for (int k = 0; k < nc; k++) free(ch[k].path);
        for (int k = 0; k < nr; k++) free(rm[k].path);
        free(ad); free(ch); free(rm);
        scan_free(old);
    }
    char num[320];
    if (!nroots) {
        sb_add(out, "{\"ready\":0,\"reason\":");
        sb_json_str(out, nskip ? "too_big" : "first");
        snprintf(num, sizeof num, ",\"skipped\":%d,\"noscanners\":%d,\"mismatch\":%d,\"loadfail\":%d}",
                 nskip, g_srv.nscanners, nmismatch, nloadfail);
        sb_add(out, num);
        free(its);
        return;
    }
    qsort(its, (size_t)nit, sizeof(DiffIt), cmp_diffit);
    /* 榜单：祖先已经在榜上就跳过（C:\ 与 C:\Users 不该同时出现） */
    int shown = 0, maxshow = 12;
    char *kept[64];
    int nkept = 0;
    sb_add(out, "{\"ready\":1,\"prev_time\":");
    sb_json_str(out, prev_time);
    snprintf(num, sizeof num,
             ",\"totals\":{\"now\":%llu,\"prev\":%llu,\"delta\":%lld},\"counts\":{\"added\":%d,\"changed\":%d,\"removed\":%d},\"roots\":%d,\"items\":[",
             (unsigned long long)tot_now, (unsigned long long)tot_prev,
             (long long)((int64_t)tot_now - (int64_t)tot_prev), cnt_add, cnt_chg, cnt_rm, nroots);
    sb_add(out, num);
    for (int i = 0; i < nit && shown < maxshow; i++) {
        size_t li = strlen(its[i].path);
        if (its[i].path[0] == 0) continue;                 /* 根本身不列（总量在 totals 里） */
        int covered = 0;
        for (int k = 0; k < nkept && !covered; k++) {
            size_t lk = strlen(kept[k]);
            if (lk == li && _stricmp(its[i].path, kept[k]) == 0) covered = 1;                  /* 同一个 */
            else if (lk < li && its[i].path[lk] == '/' && _strnicmp(its[i].path, kept[k], lk) == 0) covered = 1; /* 祖先在榜 */
            else if (li < lk && kept[k][li] == '/' && _strnicmp(kept[k], its[i].path, li) == 0) covered = 1;     /* 后代在榜 */
        }
        if (covered || nkept >= 64) continue;
        kept[nkept++] = its[i].path;
        if (shown) sb_add(out, ",");
        sb_add(out, "{\"path\":");
        sb_json_str(out, its[i].path);
        int64_t d = (int64_t)its[i].now - (int64_t)its[i].prev;
        snprintf(num, sizeof num, ",\"now\":%llu,\"prev\":%llu,\"delta\":%lld,\"kind\":\"%s\"}",
                 (unsigned long long)its[i].now, (unsigned long long)its[i].prev, (long long)d,
                 its[i].prev == 0 ? "added" : (its[i].now == 0 ? "removed" : (d > 0 ? "grown" : "shrunk")));
        sb_add(out, num);
        shown++;
    }
    snprintf(num, sizeof num, "],\"shown\":%d,\"total_items\":%d}", shown, nit);
    sb_add(out, num);
    for (int i = 0; i < nit; i++) free(its[i].path);
    free(its);
}

/* 文件夹的灯：走一遍它内部的文件，按大小累计三档的占比，取最大的那一档（预算内）。
 * 为什么这么做：一次扫描的根下面几乎全是文件夹——如果文件夹一律中性色，地图上就完全
 * 看不到"能不能删"这件事（用户看到的只是一片灰）。给文件夹标出"里面主要是什么"，地图
 * 才和三盏灯说同一套语言。预算用完就按看过的部分算，并在字段里标 approx。 */
static void dir_tier_walk(const Scanner *s, int node, int depth, uint64_t cum[4], int *budget)
{
    if (depth > 64 || *budget <= 0) return;
    const Node *nd = scan_node(s, node);
    for (int ch = nd->first_child; ch >= 0 && *budget > 0; ch = scan_node(s, ch)->next_sib) {
        --(*budget);
        const Node *cn = scan_node(s, ch);
        if (cn->is_dir) { dir_tier_walk(s, ch, depth + 1, cum, budget); continue; }
        if (cn->size == 0) continue;
        char *rel = scan_rel_path(s, ch);
        Tier t = rel ? rules_tier_for_path(rel) : TIER_NONE;
        free(rel);
        if (t != TIER_NONE) cum[t] += cn->size;
    }
}

static Tier dir_dominant_tier(const Scanner *s, int node, int *budget)
{
    uint64_t cum[4] = { 0, 0, 0, 0 };
    dir_tier_walk(s, node, 0, cum, budget);
    Tier best = TIER_NONE;
    uint64_t bv = 0;
    for (int t = TIER_GREEN; t <= TIER_RED; t++) {
        if (cum[t] > bv) { bv = cum[t]; best = (Tier)t; }
    }
    return best;
}

/* GET /api/list?path=…：目录下钻——返回某已扫目录的子项（按大小降序，最多 100） */
static void handle_list(SOCKET c, const char *query)
{
    SB out; out.buf = NULL; out.len = out.cap = 0;
    char *pdec = query_param(query, "path");
    if (!pdec || !pdec[0]) {
        sb_add(&out, "{\"error\":\"missing path\"}");
        send_json_sb(c, 400, &out);
        free(pdec);
        return;
    }
    {
        char *abs = abs_path(pdec); /* 树里存的是绝对路径：先绝对化再匹配/回显 */
        if (!abs) { sb_add(&out, "{\"error\":\"bad path\"}"); send_json_sb(c, 400, &out); free(pdec); return; }
        free(pdec);
        pdec = abs;
    }
    if (!under_scanned_root(pdec, 1)) {
        sb_add(&out, "{\"error\":\"path not under scanned roots\"}");
        send_json_sb(c, 400, &out);
        free(pdec);
        return;
    }
    const Scanner *hit = NULL;
    int node = -1;
    for (int r = 0; r < g_srv.nscanners && !hit; r++) {
        if (find_node_by_abs(g_srv.scanners[r], pdec, &node)) hit = g_srv.scanners[r];
    }
    if (!hit) {
        sb_add(&out, "{\"error\":\"path not in scanned tree\"}");
        send_json_sb(c, 404, &out);
        free(pdec);
        return;
    }
    const Node *nd = scan_node(hit, node);
    typedef struct { int idx; uint64_t size; } Kid;
    Kid *kids = (Kid *)malloc((size_t)(nd->nchild > 0 ? nd->nchild : 1) * sizeof(Kid));
    int nk = 0;
    if (kids)
        for (int ch = nd->first_child; ch >= 0; ch = scan_node(hit, ch)->next_sib) {
            kids[nk].idx = ch;
            kids[nk].size = scan_node(hit, ch)->size;
            nk++;
        }
    for (int a = 1; a < nk; a++) { /* 插入排序按 size 降序 */
        Kid key = kids[a];
        int b = a - 1;
        while (b >= 0 && kids[b].size < key.size) { kids[b + 1] = kids[b]; b--; }
        kids[b + 1] = key;
    }
    char num[96];
    sb_add(&out, "{\"path\":"); sb_json_str(&out, pdec);
    {
        char *up = NULL;
        if (node != scan_root(hit)) up = abs_of_node(hit, scan_node(hit, node)->parent);
        sb_add(&out, ",\"parent\":"); sb_json_str(&out, up ? up : "");
        free(up);
    }
    snprintf(num, sizeof num, ",\"total_children\":%d,\"items\":[", nk);
    sb_add(&out, num);
    int emit = nk < 100 ? nk : 100;
    for (int i = 0; i < emit; i++) {
        int ch = kids[i].idx;
        const Node *cn = scan_node(hit, ch);
        if (i) sb_add(&out, ",");
        sb_add(&out, "{\"name\":"); sb_json_str(&out, scan_name(hit, ch));
        char *fp = abs_of_node(hit, ch);
        sb_add(&out, ",\"path\":"); sb_json_str(&out, fp ? fp : "");
        free(fp);
        snprintf(num, sizeof num, ",\"size\":%llu,\"dir\":%d,\"trunc\":%d,\"denied\":%d",
                 (unsigned long long)cn->size, cn->is_dir ? 1 : 0, cn->is_trunc ? 1 : 0, cn->is_denied ? 1 : 0);
        sb_add(&out, num);
        if (!cn->is_dir) {
            char *rel = scan_rel_path(hit, ch);
            Tier t = rel ? rules_tier_for_path(rel) : TIER_NONE;
            sb_add(&out, ",\"tier\":"); sb_json_str(&out, rules_tier_name(t));
            free(rel);
        } else sb_add(&out, ",\"tier\":\"none\"");
        sb_add(&out, "}");
    }
    sb_add(&out, "]}");
    free(kids);
    send_json_sb(c, 200, &out);
    free(pdec);
}

/* GET /api/treemap?path=…&n=30：空间地图——把某已扫目录的子项铺成 1000×600 的矩形。
 * 面积严格正比于大小（squarified treemap，整数精确铺满）；子项多于 n 时其余合成一个
 * 聚合块，它同样参与布局——所以"面积＝大小"对没画出来的那些项也成立，不会偷偷缩水。
 * 守卫链与 handle_list 完全一致：绝对化 → 在扫描根内 → 在树里找得到。 */
static void handle_treemap(SOCKET c, const char *query)
{
    SB out; out.buf = NULL; out.len = out.cap = 0;
    char *pdec = query_param(query, "path");
    if (!pdec || !pdec[0]) {
        sb_add(&out, "{\"error\":\"missing path\"}");
        send_json_sb(c, 400, &out);
        free(pdec);
        return;
    }
    {
        char *abs = abs_path(pdec);
        if (!abs) { sb_add(&out, "{\"error\":\"bad path\"}"); send_json_sb(c, 400, &out); free(pdec); return; }
        free(pdec);
        pdec = abs;
    }
    if (!under_scanned_root(pdec, 1)) {
        sb_add(&out, "{\"error\":\"path not under scanned roots\"}");
        send_json_sb(c, 400, &out);
        free(pdec);
        return;
    }
    const Scanner *hit = NULL;
    int node = -1;
    for (int r = 0; r < g_srv.nscanners && !hit; r++) {
        if (find_node_by_abs(g_srv.scanners[r], pdec, &node)) hit = g_srv.scanners[r];
    }
    if (!hit) {
        sb_add(&out, "{\"error\":\"path not in scanned tree\"}");
        send_json_sb(c, 404, &out);
        free(pdec);
        return;
    }
    int n = TM_DEFAULT_N;
    {
        char *nq = query_param(query, "n");
        if (nq && nq[0]) {
            long v = strtol(nq, NULL, 10);
            if (v >= 2) n = (int)(v > TM_MAX_N ? TM_MAX_N : v);
        }
        free(nq);
    }
    const Node *nd = scan_node(hit, node);
    typedef struct { int idx; uint64_t size; } Kid;
    Kid *kids = (Kid *)malloc((size_t)(nd->nchild > 0 ? nd->nchild : 1) * sizeof(Kid));
    if (!kids) {
        sb_add(&out, "{\"error\":\"out of memory\"}");
        send_json_sb(c, 500, &out);
        free(pdec);
        return;
    }
    int nk = 0;
    for (int ch = nd->first_child; ch >= 0; ch = scan_node(hit, ch)->next_sib) {
        kids[nk].idx = ch;
        kids[nk].size = scan_node(hit, ch)->size;
        nk++;
    }
    for (int a = 1; a < nk; a++) { /* 插入排序按 size 降序（与清单面板同一口径） */
        Kid key = kids[a];
        int b = a - 1;
        while (b >= 0 && kids[b].size < key.size) { kids[b + 1] = kids[b]; b--; }
        kids[b + 1] = key;
    }
    typedef struct { int kid; uint64_t size; int agg; } Out;
    int cap = (nk > n ? n : nk) + 1;     /* 容量：最多画的项 + 一个聚合块 */
    TMItem *items = (TMItem *)calloc((size_t)(cap > 0 ? cap : 1), sizeof(TMItem));
    Out *outs = (Out *)calloc((size_t)(cap > 0 ? cap : 1), sizeof(Out));
    if (!items || !outs) {
        free(items); free(outs); free(kids);
        sb_add(&out, "{\"error\":\"out of memory\"}");
        send_json_sb(c, 500, &out);
        free(pdec);
        return;
    }
    TMRect canvas = { 0, 0, TM_CANVAS_W, TM_CANVAS_H };
    int keep = nk > n ? n - 1 : nk;      /* 先按数量封顶（留一格给聚合块） */
    int cnt = 0, naggn = 0;
    uint64_t agg_size = 0;
    /* 整数取整会把极小的块挤成 0 像素（经典 squarified 的已知性质，tests/test_treemap.c 的
     * --bad 里也标了"几何长尾不收敛于 <2"）。接口层的规矩：宁可少画几个，也不让任何真有字节的
     * 块画不出来——查出来谁被挤成 0 面积，就把最小的那些并进"其余"重排。 */
    for (int attempt = 0; attempt < TM_MERGE_TRIES; attempt++) {
        naggn = nk - keep;
        agg_size = 0;
        for (int i = keep; i < nk; i++) agg_size += kids[i].size;
        cnt = keep + (naggn > 0 ? 1 : 0);
        for (int i = 0; i < cnt; i++) {
            if (i < keep) {
                outs[i].kid = kids[i].idx; outs[i].size = kids[i].size; outs[i].agg = 0;
            } else {
                outs[i].kid = -1; outs[i].size = agg_size; outs[i].agg = 1;
            }
            items[i].size = outs[i].size;    /* size=0 由 tm_squarify 内部按 1 兜底 */
        }
        tm_squarify(items, cnt, canvas);     /* 只在参数非法时返回非 0；上面已夹好参数 */
        int shrink_to = -1;
        for (int i = 0; i < cnt; i++) {
            if (items[i].rect.w > 0 && items[i].rect.h > 0) continue;   /* 看得见 */
            if (outs[i].agg) {
                /* "其余"桶被挤没：只有它自己够大（≥1%）才值得再并一个真实块进来腾地方。
                 * 几个字节的碎屑桶挤没了就算了——真实块一个都不许给它让位
                 * （曾经反着来：6 字节的桶把 17.6% 的文件夹挤进了"其余"，那是错的）。 */
                if (nd->size > 0 && agg_size * 100 >= nd->size) shrink_to = keep - 1;
            } else if (outs[i].size > 0) shrink_to = i;                 /* 真有字节却画不出来 → 从它开始并 */
        }
        if (shrink_to < 0) break;            /* 都看得见 → 定稿 */
        if (shrink_to < 1) shrink_to = 1;    /* 至少留最大的那一块（一块独占画布，必然可见） */
        if (shrink_to >= keep) break;        /* 不能再并了（正常到不了这里） */
        keep = shrink_to;
    }
    char num[128];
    sb_add(&out, "{\"path\":"); sb_json_str(&out, pdec);
    {
        char *up = NULL;
        if (node != scan_root(hit)) up = abs_of_node(hit, scan_node(hit, node)->parent);
        sb_add(&out, ",\"parent\":"); sb_json_str(&out, up ? up : "");
        free(up);
    }
    snprintf(num, sizeof num, ",\"total\":%llu,\"w\":%d,\"h\":%d,\"items\":[",
             (unsigned long long)nd->size, TM_CANVAS_W, TM_CANVAS_H);
    sb_add(&out, num);
    for (int i = 0; i < cnt; i++) {
        if (i) sb_add(&out, ",");
        if (outs[i].agg) {
            char nm[64];
            snprintf(nm, sizeof nm, "其余 %d 项", naggn);
            sb_add(&out, "{\"name\":"); sb_json_str(&out, nm);
            sb_add(&out, ",\"path\":\"\",\"dir\":0,\"tier\":\"none\",\"agg\":1");
        } else {
            int ch = outs[i].kid;
            const Node *cn = scan_node(hit, ch);
            char *fp = abs_of_node(hit, ch);
            sb_add(&out, "{\"name\":"); sb_json_str(&out, scan_name(hit, ch));
            sb_add(&out, ",\"path\":"); sb_json_str(&out, fp ? fp : "");
            free(fp);
            snprintf(num, sizeof num, ",\"dir\":%d,\"agg\":0", cn->is_dir ? 1 : 0);
            sb_add(&out, num);
            if (!cn->is_dir) {
                char *rel = scan_rel_path(hit, ch);   /* 与清单面板同一套灯：颜色不和三盏灯打架 */
                Tier t = rel ? rules_tier_for_path(rel) : TIER_NONE;
                sb_add(&out, ",\"tier\":"); sb_json_str(&out, rules_tier_name(t));
                free(rel);
            } else {
                /* 文件夹的灯＝里面文件里占比最大的那一档：这样地图上"哪里能腾空间"和
                 * 三盏灯是同一套语言（蓝灰只留给"里面没什么可清"的文件夹）。 */
                int budget = 20000;
                Tier dt = dir_dominant_tier(hit, ch, &budget);
                sb_add(&out, ",\"tier\":"); sb_json_str(&out, rules_tier_name(dt));
                if (budget <= 0) sb_add(&out, ",\"approx\":1");   /* 没走完，如实标"大致" */
            }
        }
        snprintf(num, sizeof num, ",\"size\":%llu,\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}",
                 (unsigned long long)outs[i].size, items[i].rect.x, items[i].rect.y,
                 items[i].rect.w, items[i].rect.h);
        sb_add(&out, num);
    }
    snprintf(num, sizeof num, "],\"omitted\":{\"count\":%d,\"size\":%llu}}",
             naggn, (unsigned long long)agg_size);
    sb_add(&out, num);
    send_json_sb(c, 200, &out);
    free(items); free(outs); free(kids); free(pdec);
}

/* 回收站占用（Shell 查询，各固定盘） */
static void emit_recycle(SB *out)
{
    wchar_t buf[1024];
    DWORD n = GetLogicalDriveStringsW(1024, buf);
    long long total = 0, totaln = 0;
    sb_add(out, "{\"items\":[");
    int first = 1;
    if (n > 0 && n <= 1024) {
        for (DWORD i = 0; buf[i]; i += wcslen(buf + i) + 1) {
            if (GetDriveTypeW(buf + i) != DRIVE_FIXED) continue;
            SHQUERYRBINFO rb;
            memset(&rb, 0, sizeof rb);
            rb.cbSize = sizeof rb;
            long long sz = 0, cnt = 0;
            if (SUCCEEDED(SHQueryRecycleBinW(buf + i, &rb))) { sz = rb.i64Size; cnt = rb.i64NumItems; }
            char *lu = fs_utf16_to_utf8(buf + i);
            if (!first) sb_add(out, ",");
            first = 0;
            sb_add(out, "{\"letter\":"); sb_json_str(out, lu ? lu : "");
            char num[96];
            snprintf(num, sizeof num, ",\"bytes\":%lld,\"count\":%lld}", sz, cnt);
            sb_add(out, num);
            total += sz; totaln += cnt;
            free(lu);
        }
    }
    char num[96];
    snprintf(num, sizeof num, "],\"total\":%lld,\"total_count\":%lld}", total, totaln);
    sb_add(out, num);
}

/* 报告构建体：只在"结果集不会被动"的前提下调用——扫描线程发布 ready 前预构建进缓存 */
static void report_build_locked(SB *out)
{
    sb_add(out, "{\"v\":3,\"mode\":");
    sb_json_str(out, g_srv.mode);
    sb_add(out, ",\"roots\":[");
    if (g_srv.plan)
        for (int i = 0; i < g_srv.plan->nroots; i++) {
            if (i) sb_add(out, ",");
            sb_json_str(out, g_srv.plan->roots[i]);
        }
    sb_add(out, "],\"excluded\":[");
    if (g_srv.plan)
        for (int i = 0; i < g_srv.plan->nexcluded; i++) {
            if (i) sb_add(out, ",");
            sb_json_str(out, g_srv.plan->excluded[i]);
        }
    sb_add(out, "]");
    uint64_t files = 0, dirs = 0, denied = 0, truncated = 0, excluded = 0, total = 0, nodes = 0;
    for (int r = 0; r < g_srv.nscanners; r++) {
        const Scanner *s = g_srv.scanners[r];
        int N = scan_node_count(s), root = scan_root(s);
        nodes += (uint64_t)N;
        for (int i = 0; i < N; i++) {
            const Node *nd = scan_node(s, i);
            if (!nd) continue;
            if (i == root) { total += nd->size; continue; }
            if (nd->is_dir) dirs++;
            else files++;
            if (nd->is_denied) denied++;
            if (nd->is_trunc) truncated++;
        }
        excluded += (uint64_t)scan_excluded_count(s);
    }
    char num[512];
    snprintf(num, sizeof num,
             ",\"stats\":{\"nodes\":%llu,\"files\":%llu,\"dirs\":%llu,\"denied\":%llu,\"truncated\":%llu,\"excluded\":%llu,\"total_size\":%llu}",
             (unsigned long long)nodes, (unsigned long long)files, (unsigned long long)dirs,
             (unsigned long long)denied, (unsigned long long)truncated, (unsigned long long)excluded,
             (unsigned long long)total);
    sb_add(out, num);

    /* Top-K：每根取 20，合并排序取 20 */
    TopEnt *tf = (TopEnt *)malloc((size_t)g_srv.nscanners * TOPK * sizeof(TopEnt));
    TopEnt *td = (TopEnt *)malloc((size_t)g_srv.nscanners * TOPK * sizeof(TopEnt));
    int ntf = 0, ntd = 0;
    if (tf && td) {
        for (int r = 0; r < g_srv.nscanners; r++) {
            const Scanner *s = g_srv.scanners[r];
            int N = scan_node_count(s), root = scan_root(s);
            TKItem *heap = (TKItem *)malloc((size_t)TOPK * sizeof(TKItem));
            if (!heap) continue;
            for (int want_dir = 0; want_dir <= 1; want_dir++) {
                TopK t; tk_init(&t, heap, TOPK);
                for (int i = 0; i < N; i++) {
                    const Node *nd = scan_node(s, i);
                    if (!nd || i == root || nd->is_trunc) continue;
                    if (nd->is_dir != (unsigned)want_dir) continue;
                    /* 先比后建：确定能入堆（堆未满或大于堆顶）才构建完整路径，
                       免得百万文件每个都 malloc+拼路径再 free */
                    if (t.n < t.cap || nd->size > t.buf[0].size) {
                        char *path = abs_of_node(s, i);
                        if (!path) continue;
                        TKItem ev;
                        int acc = tk_push_ex(&t, nd->size, path, &ev);
                        if (acc == 0) free(path);
                        else if (acc == 2) free((void *)ev.path);
                    }
                }
                TKItem sorted[TOPK];
                int cnt = tk_sorted(&t, sorted, TOPK);
                for (int k = 0; k < cnt; k++) {
                    TopEnt e = { sorted[k].size, sorted[k].path };
                    if (want_dir == 0) tf[ntf++] = e; else td[ntd++] = e;
                }
            }
        }
        qsort(tf, (size_t)ntf, sizeof(TopEnt), cmp_topent);
        qsort(td, (size_t)ntd, sizeof(TopEnt), cmp_topent);
        while (ntf > TOPK) { free((void *)tf[--ntf].path); }
        while (ntd > TOPK) { free((void *)td[--ntd].path); }
    }
    sb_add(out, ",\"top_files\":[");
    for (int i = 0; i < ntf; i++) {
        if (i) sb_add(out, ",");
        sb_add(out, "{\"path\":"); sb_json_str(out, tf[i].path);
        snprintf(num, sizeof num, ",\"size\":%llu}", (unsigned long long)tf[i].size);
        sb_add(out, num);
        free((void *)tf[i].path);
    }
    sb_add(out, "],\"top_dirs\":[");
    for (int i = 0; i < ntd; i++) {
        if (i) sb_add(out, ",");
        sb_add(out, "{\"path\":"); sb_json_str(out, td[i].path);
        snprintf(num, sizeof num, ",\"size\":%llu}", (unsigned long long)td[i].size);
        sb_add(out, num);
        free((void *)td[i].path);
    }
    sb_add(out, "]");
    free(tf); free(td);

    /* 去重：跨根按 (size,hash) 精确合并 */
    int cap = 0;
    for (int r = 0; r < g_srv.nscanners; r++) cap += g_srv.ndups[r];
    GRef *refs = (GRef *)malloc((size_t)(cap ? cap : 1) * sizeof(GRef));
    int nref = 0;
    uint64_t dup_waste = 0;
    if (refs) {
        for (int r = 0; r < g_srv.nscanners; r++)
            for (int i = 0; i < g_srv.ndups[r]; i++) {
                refs[nref].s = g_srv.scanners[r];
                refs[nref].g = &g_srv.dups[r][i];
                refs[nref].root_idx = r;
                nref++;
            }
        qsort(refs, (size_t)nref, sizeof(GRef), cmp_gref);
        sb_add(out, ",\"dup\":{\"groups\":");
        snprintf(num, sizeof num, "%llu,\"items\":[", (unsigned long long)nref);
        sb_add(out, num);
        int emitted = 0;
        for (int i = 0; i < nref; ) {
            int j = i;
            while (j < nref && refs[j].g->size == refs[i].g->size && refs[j].g->hash == refs[i].g->hash) j++;
            uint64_t members = 0;
            for (int k = i; k < j; k++) members += (uint64_t)refs[k].g->n;
            uint64_t waste = refs[i].g->size * (members - 1);
            dup_waste += waste;
            if (emitted < DUP_MAX_ITEMS) {
                if (emitted) sb_add(out, ",");
                emitted++;
                sb_add(out, "{\"size\":");
                snprintf(num, sizeof num, "%llu,\"waste\":%llu,\"members\":[",
                         (unsigned long long)refs[i].g->size, (unsigned long long)waste);
                sb_add(out, num);
                int first = 1;
                for (int k = i; k < j; k++) {
                    char **ps = (char **)malloc((size_t)refs[k].g->n * sizeof(char *));
                    if (!ps) continue;
                    for (int m = 0; m < refs[k].g->n; m++) ps[m] = abs_of_node(refs[k].s, refs[k].g->members[m]);
                    for (int a = 1; a < refs[k].g->n; a++) {
                        char *v = ps[a]; int b2 = a - 1;
                        while (b2 >= 0 && (!ps[b2] || (v && strcmp(ps[b2], v) > 0))) { ps[b2 + 1] = ps[b2]; b2--; }
                        ps[b2 + 1] = v;
                    }
                    for (int m = 0; m < refs[k].g->n; m++) {
                        if (!first) sb_add(out, ",");
                        first = 0;
                        sb_add(out, "{\"path\":"); sb_json_str(out, ps[m] ? ps[m] : "");
                        sb_add(out, "}");
                        free(ps[m]);
                    }
                    free(ps);
                }
                sb_add(out, "]}");
            }
            i = j;
        }
        sb_add(out, "]}");
        free(refs);
    } else sb_add(out, ",\"dup\":{\"groups\":0,\"items\":[]}");
    snprintf(num, sizeof num, ",\"dup_waste\":%llu", (unsigned long long)dup_waste);
    sb_add(out, num);

    uint64_t rec_bytes = 0, rec_files = 0;
    sb_add(out, ",");
    emit_tiers_locked(out, &rec_bytes, &rec_files);
    snprintf(num, sizeof num, ",\"recycle_seen\":{\"bytes\":%llu,\"files\":%llu}",
             (unsigned long long)rec_bytes, (unsigned long long)rec_files);
    sb_add(out, num);
    snprintf(num, sizeof num, ",\"skip_dup\":%d", g_srv.skip_dup ? 1 : 0);
    sb_add(out, num);
    sb_add(out, "}");
}



/* ---------- HTTP 基础 ---------- */
/* 统一的响应头：除业务字段外还带一整套安全头（防嗅探/防嵌套/防越权引用）。
 * CSP 里 default-src 'none' —— 页面只允许加载自己这一份资源，外链脚本、外链图片、
 * 内联脚本一律不许，等于把"把界面抠下来搬去别处"这条路的成本再抬高一截。 */
static const char *SEC_HEADERS =
    "X-Content-Type-Options: nosniff\r\n"
    "X-Frame-Options: DENY\r\n"
    "Referrer-Policy: no-referrer\r\n"
    "Cross-Origin-Resource-Policy: same-origin\r\n"
    "Cross-Origin-Opener-Policy: same-origin\r\n"
    "Cross-Origin-Embedder-Policy: require-corp\r\n"
    "Permissions-Policy: geolocation=(), camera=(), microphone=(), usb=()\r\n"
    "Content-Security-Policy: default-src 'none'; img-src 'self' data:; "
    "style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'; "
    "base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n";

static void send_resp_ex(SOCKET c, int code, const char *ctype, const char *body, size_t blen, const char *extra_hdr)
{
    char hdr[1600];
    const char *reason = code == 200 ? "OK" : code == 202 ? "Accepted" : code == 400 ? "Bad Request"
                       : code == 403 ? "Forbidden" : code == 410 ? "Gone"
                       : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed"
                       : code == 409 ? "Conflict" : code == 423 ? "Locked"
                       : code == 503 ? "Service Unavailable"
                       : code == 500 ? "Server Error" : "Error";
    int hl = snprintf(hdr, sizeof hdr,
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\n"
                      "Cache-Control: no-store\r\nConnection: close\r\n%s%s\r\n",
                      code, reason, ctype, (unsigned long long)blen, SEC_HEADERS,
                      extra_hdr ? extra_hdr : "");
    send(c, hdr, hl, 0);
    size_t off = 0;
    while (off < blen) {
        int n = send(c, body + off, (int)(blen - off > 0x10000 ? 0x10000 : blen - off), 0);
        if (n <= 0) break;
        off += (size_t)n;
    }
}
static void send_resp(SOCKET c, int code, const char *ctype, const char *body, size_t blen)
{
    send_resp_ex(c, code, ctype, body, blen, NULL);
}
static void send_json(SOCKET c, int code, const char *json)
{
    send_resp(c, code, "application/json; charset=utf-8", json, strlen(json));
}
static void send_json_sb(SOCKET c, int code, SB *sb)
{
    if (!sb->buf) sb_add(sb, "{}");
    send_json(c, code, sb->buf ? sb->buf : "{}");
    free(sb->buf);
    sb->buf = NULL;
}

static void serve_static(SOCKET c, const char *urlpath, const char *set_cookie)
{
    if (strstr(urlpath, "..")) { send_json(c, 404, "{\"error\":\"not found\"}"); return; }
    if (!strcmp(urlpath, "/") || !strcmp(urlpath, "")) urlpath = "/index.html"; /* 先落位，再判 MIME */
    const char *mime = "application/octet-stream";
    const char *ext = strrchr(urlpath, '.');
    if (ext) {
        if (!strcmp(ext, ".html") || !strcmp(ext, ".htm")) mime = "text/html; charset=utf-8";
        else if (!strcmp(ext, ".css")) mime = "text/css; charset=utf-8";
        else if (!strcmp(ext, ".js")) mime = "text/javascript; charset=utf-8";
        else if (!strcmp(ext, ".json")) mime = "application/json; charset=utf-8";
        else if (!strcmp(ext, ".png")) mime = "image/png";
        else if (!strcmp(ext, ".svg")) mime = "image/svg+xml";
        else if (!strcmp(ext, ".ico")) mime = "image/x-icon";
        else if (!strcmp(ext, ".woff2")) mime = "font/woff2";
    }
    /* 默认"内嵌资源优先"：exe 里的界面和 exe 里的接口天生是同一版本。
     * 老版本是"磁盘 web/ 优先"，于是"旧 exe + 新 web/ 目录"会让页面调一个根本不存在的接口——
     * 表现就是按钮点了没反应、或者弹一句莫名其妙的"路径不存在"。要热改网页时用 DS_WEB_DEV=1。 */
    if (!g_srv.web_dev) {
        for (const WebAsset *a = ds_web_assets; a->path; a++) {
            if (!strcmp(a->path, urlpath)) {
                size_t plen = 0;
                unsigned char *plain = ds_web_asset_plain(a, &plen);
                if (!plain) { send_json(c, 503, "{\"error\":\"assets protected\"}"); return; }
                (void)0;
                /* set_cookie 必须一起带上：内嵌分支早返回时漏掉它，首页就拿不到令牌 cookie，
                 * 于是页面之后的每个 /api 请求全 403 —— 表现恰好是"报告出不来 / 按钮点了没反应"。
                 * （单 exe 分发没有磁盘 web/，走的全是这条路，所以这个漏点把整包都废掉了。） */
                char hdrs[256];
                snprintf(hdrs, sizeof hdrs, "Content-Encoding: gzip\r\n%s", set_cookie ? set_cookie : "");
                send_resp_ex(c, 200, mime, (const char *)plain, plen, hdrs);
                ds_web_asset_wipe(plain, plen);   /* 发完就擦：明文在内存里只活这一个请求 */
                return;
            }
        }
    }
    char full[2048];
    snprintf(full, sizeof full, "%s%s", g_srv.webroot, urlpath);
    /* 开发态（web_dev=1）走磁盘，改完刷新即可；否则这只是"内嵌表里没有"的兜底 */
    wchar_t *w = fs_utf8_to_utf16(full, -1);
    if (!w) { send_json(c, 404, "{\"error\":\"not found\"}"); return; }
    FILE *f = _wfopen(w, L"rb");
    free(w);
    if (f) {
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz < 0) { fclose(f); send_json(c, 404, "{\"error\":\"not found\"}"); return; }
        char *buf = (char *)malloc((size_t)sz + 1);
        if (!buf) { fclose(f); send_json(c, 500, "{\"error\":\"oom\"}"); return; }
        size_t rd = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        send_resp_ex(c, 200, mime, buf, rd, set_cookie);
        free(buf);
        return;
    }
    /* 内嵌资源：这里发出去的永远是"刚解密出来的明文"，exe 文件里躺着的始终是密文。
     * webcrypt 会在被调试时直接拒绝解密（返回 NULL），那就连页面都别想拿到。 */
    for (const WebAsset *a = ds_web_assets; a->path; a++) {
        if (!strcmp(a->path, urlpath)) {
            size_t plen = 0;
            unsigned char *plain = ds_web_asset_plain(a, &plen);
            if (!plain) { send_json(c, 503, "{\"error\":\"assets protected\"}"); return; }
            send_resp_ex(c, 200, mime, (const char *)plain, plen, "Content-Encoding: gzip\r\n");
            ds_web_asset_wipe(plain, plen);   /* 兜底分支也要擦：漏一处明文就一直在内存里 */
            return;
        }
    }
    send_json(c, 404, "{\"error\":\"not found\"}");
}

static int under_scanned_root(const char *path_utf8, int allow_root)
{
    char *abs = abs_path(path_utf8);
    if (!abs) return 0;
    char *low = lower_slash(abs);
    free(abs);
    if (!low) return 0;
    size_t pl = strlen(low);
    while (pl > 1 && low[pl - 1] == '/') low[--pl] = 0; /* 剥尾斜杠："C:/" 不再冒充子路径 */
    int ok = 0;
    for (int r = 0; r < g_srv.nscanners && !ok; r++) {
        char *rootlow = lower_slash(scan_abspath(g_srv.scanners[r])); /* 根也归一化，防盘符大小写差 */
        if (!rootlow) continue;
        size_t l = strlen(rootlow);
        while (l > 1 && rootlow[l - 1] == '/') l--;
        /* 删除类（allow_root=0）不允许等于根整棵；浏览类（=1）允许停在根上。
           low 已剥尾斜杠：low[l]==0 即等于根本身，仅子路径（low[l]=='/'）才对删除类放行 */
        if (strncmp(low, rootlow, l) == 0 && (low[l] == '/' || low[l] == 0)
            && (allow_root || low[l] == '/')) ok = 1;
        free(rootlow);
    }
    free(low);
    return ok;
}

typedef struct { int port; const char *root; } ServeArgs;
static DWORD WINAPI serve_thread(LPVOID arg)
{
    ServeArgs *a = (ServeArgs *)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    web_serve(a->port, a->root);
    return 0;
}

/* 起一个线程跑 web_serve，等它 listen 就绪后把完整地址（含令牌）拷给调用方。
 * 应用窗口宿主用它：UI 线程要留着跑消息循环，服务只能在别的线程上。 */
int web_serve_background(int port, const char *autostart_root, char *out_url, size_t outsz, int wait_ms)
{
    static ServeArgs args;
    args.port = port;
    args.root = autostart_root;
    g_endpoint[0] = 0;
    g_ready_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_ready_ev) return 1;
    HANDLE h = CreateThread(NULL, 0, serve_thread, &args, 0, NULL);
    if (!h) return 1;
    g_serve_h = h;   /* 不关：窗口关闭时要 join 它（它会在 cleanup 里等删除线程跑完） */
    if (WaitForSingleObject(g_ready_ev, (DWORD)wait_ms) != WAIT_OBJECT_0 || !g_endpoint[0]) return 1;
    if (out_url && outsz) snprintf(out_url, outsz, "%s", g_endpoint);
    return 0;
}

/* ---------- 停机接口（应用窗口宿主 appwin.c 用） ---------- */
/* 置停止要求并让服务循环尽快退出：扫描/去重看到 stop_req 立刻收手，服务循环看到
 * bye_requested 就走 cleanup——cleanup 里先等线程（删除最多给 60 秒跑完）再释放结果。
 * 不阻塞：等待发生在服务线程自己的 cleanup 里，UI 线程只设标志。 */
void web_shutdown_begin(void)
{
    InterlockedExchange(&g_srv.stop_req, 1);
    InterlockedExchange(&g_srv.bye_requested, 1);
}

/* 等服务线程（连同它收尾的后台作业）结束。窗口已销毁后再调，最长等 wait_ms。
 * 返回 1=已结束（或本来就没起后台服务）；0=超时还没停。 */
int web_shutdown_join(unsigned wait_ms)
{
    HANDLE h = g_serve_h;
    if (!h) return 1;
    DWORD r = WaitForSingleObject(h, wait_ms);
    if (r == WAIT_OBJECT_0) { CloseHandle(h); g_serve_h = NULL; return 1; }
    return 0;
}

/* 还有删除/选目录作业在跑吗（含被看门狗强拆但线程还挂着的）。关窗前用它决定
 * 要不要问用户一句"现在退出会打断删除"。 */
int web_job_busy(void)
{
    return InterlockedCompareExchange(&g_tj.busy, 0, 0) ||
           InterlockedCompareExchange(&g_trash_alive, 0, 0) ||
           InterlockedCompareExchange(&g_pj.busy, 0, 0);
}

/* ---------- 主入口 ---------- */
int web_serve(int port, const char *autostart_root_utf8)
{
    WSADATA wsa;
    SetConsoleOutputCP(65001); /* 控制台按 UTF-8 显示（SERVE 行的中文路径不再乱码） */
    ds_hide_thread_from_debugger();   /* 主线程对调试器隐身 */
    SetConsoleTitleW(L"cmchen Sonar");
    /* 反调试闸门：界面代码在内存里以明文存在，被调试就等于把明文递到别人手上。
     * 宁可不开，也不在调试器下解密（webcrypt 每次解密前还会再查一次）。 */
    if (ds_debugger_present()) {
        printf("SERVE_FAIL 检测到调试器或逆向工具在运行：为保护界面代码，程序拒绝启动。\n");
        printf("           （若确属误判，设环境变量 DS_NO_TOOL_SCAN=1 再启动）\n");
        fflush(stdout);
        return 2;
    }
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { printf("SERVE_FAIL wsastartup\n"); return 1; }
    InitializeCriticalSection(&g_srv.lock);
    snprintf(g_srv.phase, sizeof g_srv.phase, "idle");
    /* 也可能是"应用窗口那条路失败后回退过来的第二次启动"：把停机/上一轮作业的痕迹清干净 */
    InterlockedExchange(&g_srv.stop_req, 0);
    InterlockedExchange(&g_srv.bye_requested, 0);
    g_tj.code = -1;   /* 还没跑过任何删除作业（0 恰好是 "ok"，不拦会把"没发生过"报成成功） */
    token_generate();
    { const char *d = getenv("DS_WEB_DEV"); g_srv.web_dev = (d && d[0] == '1') ? 1 : 0; }

    /* webroot：exe 目录/web、exe 目录/../web、CWD/web 依次找 */
    {
        char cands[3][1024];
        int ncand = 0;
        wchar_t exe[MAX_PATH + 2];
        DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            char *exeu = fs_utf16_to_utf8(exe);
            if (exeu) {
                char *slash = strrchr(exeu, '/');
                char *bslash = strrchr(exeu, '\\');
                char *p = slash > bslash ? slash : bslash;
                if (p) *p = 0;
                snprintf(cands[ncand++], 1024, "%s/web", exeu);
                snprintf(cands[ncand++], 1024, "%s/../web", exeu);
                free(exeu);
            }
        }
        snprintf(cands[ncand++], 1024, "web");
        for (int i = 0; i < ncand; i++) {
            char *canon = abs_path(cands[i]);
            if (!canon) continue;
            wchar_t *w = fs_utf8_to_utf16(canon, -1);
            DWORD at = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
            free(w);
            if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) {
                snprintf(g_srv.webroot, sizeof g_srv.webroot, "%s", canon);
                free(canon);
                break;
            }
            free(canon);
        }
        if (!g_srv.webroot[0]) snprintf(g_srv.webroot, sizeof g_srv.webroot, "web");
    }

    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) { printf("SERVE_FAIL socket\n"); return 1; }
    BOOL reuse = TRUE;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof reuse);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* 只绑本机回环 */
    addr.sin_port = htons((unsigned short)port);
    if (bind(ls, (struct sockaddr *)&addr, sizeof addr) != 0) { printf("SERVE_FAIL bind port=%d\n", port); return 1; }
    struct sockaddr_in got;
    int glen = sizeof got;
    getsockname(ls, (struct sockaddr *)&got, &glen);
    int real_port = ntohs(got.sin_port);
    if (listen(ls, 8) != 0) { printf("SERVE_FAIL listen\n"); return 1; }
    printf("SERVE http://127.0.0.1:%d/?t=%s webroot=%s\n", real_port, g_token, g_srv.webroot);
    fflush(stdout);
    /* 应用窗口那条路要拿真实端口：把完整地址交出去并放行等待者 */
    snprintf(g_endpoint, sizeof g_endpoint, "http://127.0.0.1:%d/?t=%s", real_port, g_token);
    if (g_ready_ev) SetEvent(g_ready_ev);
    if (!getenv("DS_NO_OPEN")) {
        char url[192];
        snprintf(url, sizeof url, "http://127.0.0.1:%d/?t=%s", real_port, g_token);
        ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
    }
    if (autostart_root_utf8 && autostart_root_utf8[0]) start_scan("custom", autostart_root_utf8, 0);

    time_t last_seen_snapshot = 0;
    for (;;) {
        /* 告别信 / 心跳超时 → 页面已关闭：自动清理本次运行并退出 */
        if (InterlockedCompareExchange(&g_srv.bye_requested, 0, 0) == 1) {
            status_set("idle", NULL);
            cleanup_run_state();
            puts("CLEANUP page closed, cleaned and exited"); fflush(stdout);
            return 0;
        }
        {
            time_t ls = (time_t)InterlockedCompareExchange(&g_srv.last_seen, 0, 0);
            if (ls != 0 && time(NULL) - ls > 60) { /* 心跳消失 60 秒=页面已关闭 */
                status_set("idle", NULL);
                cleanup_run_state();
            puts("CLEANUP heartbeat lost, cleaned and exited"); fflush(stdout);
                return 0;
            }
            last_seen_snapshot = ls;
        }
        (void)last_seen_snapshot;

        /* accept 带超时（select），让上面的检查有机会运行。300ms 而不是 1s：
         * 停机（关窗/告别信）要靠下一轮循环才走得到，超时越短关窗到退出的尾巴越短。 */
        {
            fd_set rf;
            FD_ZERO(&rf);
            FD_SET(ls, &rf);
            struct timeval tv2 = { 0, 300000 };
            int sr = select(0, &rf, NULL, NULL, &tv2);
            if (sr <= 0) continue; /* 超时/中断：回到检查 */
        }
        SOCKET cs = accept(ls, NULL, NULL);
        if (cs == INVALID_SOCKET) continue;
        DWORD tv = 30000;
        setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv);
        setsockopt(cs, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv);

        char hdr[MAX_HEADER + 1];
        size_t hgot = 0, hlen = 0, clen = 0;
        int okreq = -1;
        char *body = NULL;
        for (;;) {
            if (hgot >= MAX_HEADER) break;
            int r = recv(cs, hdr + hgot, (int)(MAX_HEADER - hgot), 0);
            if (r <= 0) break;
            hgot += (size_t)r;
            hdr[hgot] = 0;
            char *end = strstr(hdr, "\r\n\r\n");
            if (end) {
                hlen = (size_t)(end - hdr) + 4;
                const char *cl = strstr(hdr, "Content-Length:");
                if (!cl) cl = strstr(hdr, "content-length:");
                if (cl) clen = (size_t)strtoull(cl + 15, NULL, 10);
                if (clen > MAX_BODY) break;
                body = (char *)malloc(clen + 1);
                if (!body) break;
                size_t have = hgot - hlen;
                if (have > clen) have = clen;
                memcpy(body, hdr + hlen, have);
                while (have < clen) {
                    int r2 = recv(cs, body + have, (int)(clen - have), 0);
                    if (r2 <= 0) break;
                    have += (size_t)r2;
                }
                body[clen] = 0;
                okreq = 0;
                break;
            }
        }
        if (okreq == 0) {
            char method[8] = "", target[2048] = "";
            if (sscanf(hdr, "%7s %2047s", method, target) == 2) {
                char path[2048] = "", query[2048] = "";
                char *q = strchr(target, '?');
                if (q) { snprintf(query, sizeof query, "%s", q + 1); *q = 0; }
                snprintf(path, sizeof path, "%s", target);
                int is_get = strcmp(method, "GET") == 0;
                int is_post = strcmp(method, "POST") == 0;

                /* 闸门一：Host 必须是本机回环名（防 DNS 重绑定——外部域名指到 127.0.0.1 也没用） */
                if (!host_ok(hdr)) {
                    send_json(cs, 403, "{\"error\":\"host not allowed\"}");
                    free(body);
                    closesocket(cs);
                    continue;
                }
                /* 闸门二：全部请求（含静态资源）必须带 token —— 没有令牌连 app.js/style.css 都拿不到，
                 * 别人无法通过网页链接白拿界面代码 */
                if (!token_ok(hdr, query)) {
                    if (!strcmp(path, "/")) {
                        static const char *DENY =
                            "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
                            "<title>cmchen Sonar</title></head>"
                            "<body style=\"font-family:sans-serif;background:#f8f0dd;color:#2c2416;padding:48px;line-height:1.8\">"
                            "<h2>校验失败，请从 cmchen Sonar 自己的窗口进入</h2>"
                            "<p>启动窗口里打印了完整地址（含 <code>?t=…</code>），把那一整行复制到浏览器地址栏即可。</p>"
                            "</body></html>";
                        send_resp_ex(cs, 403, "text/html; charset=utf-8", DENY, strlen(DENY), NULL);
                    } else {
                        send_json(cs, 403, "{\"error\":\"bad or missing token\"}");
                    }
                    free(body);
                    closesocket(cs);
                    continue;
                }

                if (!strcmp(path, "/api/disks") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    emit_disks(&out);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/ping") && is_get) {
                    InterlockedExchange(&g_srv.last_seen, (LONG)time(NULL));
                    send_json(cs, 200, "{\"ok\":1}");
                } else if (!strcmp(path, "/api/bye") && is_post) {
                    InterlockedExchange(&g_srv.bye_requested, 1); /* 告别信：本次循环结束就清理退出 */
                    send_json(cs, 200, "{\"ok\":1}");
                } else if (!strcmp(path, "/api/plan") && is_get) {
                    const char *m = strstr(query, "mode=");
                    char modek[64] = "";
                    if (m) {
                        snprintf(modek, sizeof modek, "%s", m + 5);
                        char *a2 = strchr(modek, '&');
                        if (a2) *a2 = 0;
                    }
                    const char *rt = strstr(query, "root=");
                    char rootv[1200] = "";
                    if (rt) {
                        snprintf(rootv, sizeof rootv, "%s", rt + 5);
                        char *a2 = strchr(rootv, '&');
                        if (a2) *a2 = 0;
                    }
                    char *rdec = url_decode(rootv);
                    ScanPlan *p = plan_build(modek, rdec);
                    free(rdec);
                    if (!p) send_json(cs, 400, "{\"error\":\"bad mode or missing root\"}");
                    else {
                        int need = plan_json_buf(p, NULL, 0);
                        char *buf = (char *)malloc((size_t)need + 2);
                        if (buf && plan_json_buf(p, buf, (size_t)need + 2) >= 0) send_json(cs, 200, buf);
                        else send_json(cs, 500, "{\"error\":\"oom\"}");
                        free(buf);
                        plan_free(p);
                    }
                } else if (!strcmp(path, "/api/scan") && is_post) {
                    char *mode = json_get_string(body, "mode");
                    char *root = json_get_string(body, "root");
                    int skip_dup = json_get_bool(body, "skipDup", 0);
                    int rc = start_scan(mode ? mode : "", root, skip_dup);
                    if (rc == 202) send_json(cs, 202, "{\"started\":1}");
                    else if (rc == 409) send_json(cs, 409, "{\"error\":\"scan already running\"}");
                    else if (rc == 423) send_json(cs, 423, "{\"error\":\"删除作业还在进行中，等它完成再扫描\"}");
                    else send_json(cs, rc, "{\"error\":\"bad request\"}");
                    free(mode); free(root);
                } else if (!strcmp(path, "/api/scan/stop") && is_post) {
                    /* 停止扫描：置停止要求，线程在帧间/桶间看到就干净收手并把状态回 idle。
                     * 页面继续轮 /api/status，phase 变 idle 即确认停止完成。 */
                    if (InterlockedCompareExchange(&g_srv.scanning, 0, 0) == 0) {
                        send_json(cs, 409, "{\"error\":\"no scan running\"}");
                    } else {
                        InterlockedExchange(&g_srv.stop_req, 1);
                        send_json(cs, 200, "{\"stopping\":1}");
                    }
                } else if (!strcmp(path, "/api/status") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    char num[256];
                    EnterCriticalSection(&g_srv.lock);
                    sb_add(&out, "{\"phase\":"); sb_json_str(&out, g_srv.phase);
                    sb_add(&out, ",\"mode\":"); sb_json_str(&out, g_srv.mode);
                    snprintf(num, sizeof num, ",\"files\":%llu,\"bytes\":%llu,\"roots_done\":%d,\"roots_total\":%d,",
                             (unsigned long long)g_srv.files, (unsigned long long)g_srv.bytes,
                             g_srv.roots_done, g_srv.roots_total);
                    sb_add(&out, num);
                    sb_add(&out, "\"cur\":"); sb_json_str(&out, g_srv.cur);
                    snprintf(num, sizeof num, ",\"bytes_total\":%llu", (unsigned long long)g_srv.bytes_total);
                    sb_add(&out, num);
                    sb_add(&out, ",\"recent\":[");
                    if (g_srv.scanning && g_srv.recent[0]) {
                        char *ctx = NULL;
                        char *line = strtok_s(g_srv.recent, "\n", &ctx);
                        int firstn = 1;
                        while (line) {
                            if (!firstn) sb_add(&out, ",");
                            firstn = 0;
                            sb_json_str(&out, line);
                            line = strtok_s(NULL, "\n", &ctx);
                        }
                    }
                    sb_add(&out, "]");
                    sb_add(&out, ",\"error\":"); sb_json_str(&out, g_srv.error);
                    sb_add(&out, "}");
                    LeaveCriticalSection(&g_srv.lock);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/report") && is_get) {
                    /* 吐预构建缓存快照：不再请求时现算（大扫描上曾持锁数百毫秒） */
                    char *snap = NULL;
                    EnterCriticalSection(&g_srv.lock);
                    if (!g_srv.scanning && !strcmp(g_srv.phase, "ready") && g_srv.report_cache)
                        snap = strdup(g_srv.report_cache);
                    LeaveCriticalSection(&g_srv.lock);
                    if (snap) { send_json(cs, 200, snap); free(snap); }
                    else send_json(cs, 409, "{\"error\":\"not ready\"}");
                } else if (!strcmp(path, "/api/list") && is_get) {
                    handle_list(cs, query);
                } else if (!strcmp(path, "/api/treemap") && is_get) {
                    handle_treemap(cs, query);
                } else if (!strcmp(path, "/api/snap-diff") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"ready\":0,\"reason\":\"noready\"}");
                        send_json_sb(cs, 200, &out);
                    } else {
                        emit_snap_diff(&out);
                        send_json_sb(cs, 200, &out);
                    }
                } else if (!strcmp(path, "/api/recycle") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    emit_recycle(&out);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/recycle/open") && is_post) {
                    int okopen = (INT_PTR)ShellExecuteW(NULL, L"open", L"shell:RecycleBinFolder", NULL, NULL, SW_SHOWNORMAL) > 32;
                    if (okopen) send_json(cs, 200, "{\"ok\":1}");
                    else send_json(cs, 500, "{\"error\":\"open failed\"}");
                } else if (!strcmp(path, "/api/trash") && is_post) {
                    /* 删除结果带 code：前端据此分流——gone 走"这条已经不用删了"的温和提示，
                     * busy/norecycle/toolong 各有自己的处置建议，不再一律弹"失败了" */
                    char *pathj = json_get_string(body, "path");
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pathj || !pathj[0]) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"没指定要删的路径\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"code\":\"noready\",\"error\":\"还没有完成的扫描结果，先扫一次再删\"}");
                        send_json_sb(cs, 409, &out);
                    } else if (!under_scanned_root(pathj, 0)) {
                        sb_add(&out, "{\"code\":\"outside\",\"error\":\"这个路径不在本次扫描范围内，出于安全考虑不处理\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (!trash_submit(0, pathj)) {
                        sb_add(&out, "{\"code\":\"busy_job\",\"error\":\"上一条删除还在进行中，等它跑完再试\"}");
                        send_json_sb(cs, 409, &out);
                    } else {
                        /* 立刻回 202：真正的删除在后台线程里跑，页面靠 /api/trash-status 拿结果。
                         * 这样即使删一个大目录要几十秒，页面本身依然是活的。 */
                        sb_add(&out, "{\"started\":1}");
                        send_json_sb(cs, 202, &out);
                    }
                    free(pathj);
                } else if (!strcmp(path, "/api/trash-idle") && is_post) {
                    /* 整体删不掉（被占用）时的第二选择：把里面"没被占用的文件"逐个挪走。
                     * 系统 Temp 这种目录整体永远删不掉，但里面绝大多数文件早就没人用了。 */
                    char *pathj = json_get_string(body, "path");
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pathj || !pathj[0]) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"没指定路径\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"code\":\"noready\",\"error\":\"先扫一次再清理\"}");
                        send_json_sb(cs, 409, &out);
                    } else if (!under_scanned_root(pathj, 0)) {
                        sb_add(&out, "{\"code\":\"outside\",\"error\":\"这个路径不在本次扫描范围内\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (!trash_submit(1, pathj)) {
                        sb_add(&out, "{\"code\":\"busy_job\",\"error\":\"上一条删除还在进行中，等它跑完再试\"}");
                        send_json_sb(cs, 409, &out);
                    } else {
                        sb_add(&out, "{\"started\":1}");
                        send_json_sb(cs, 202, &out);
                    }
                    free(pathj);
                } else if (!strcmp(path, "/api/purge") && is_post) {
                    /* 永久删除：唯一一条不进回收站的路，用户要求只在"绿灯项"上开放。
                     * 白名单在服务端算（tier_of_path）——前端藏按钮只是礼貌，
                     * 真正的闸门必须在这儿，否则任何拿到令牌的人都能提一个任意路径来永久删。 */
                    char *pathj = json_get_string(body, "path");
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pathj || !pathj[0]) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"没指定路径\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"code\":\"noready\",\"error\":\"先扫一次再删\"}");
                        send_json_sb(cs, 409, &out);
                    } else if (!under_scanned_root(pathj, 0)) {
                        sb_add(&out, "{\"code\":\"outside\",\"error\":\"这个路径不在本次扫描范围内\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (ci_contains(pathj, "$recycle.bin")) {
                        sb_add(&out, "{\"code\":\"inrecycle\",\"error\":\"这是回收站里的内容，不能在页面里再删一次\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (tier_of_path(pathj) != TIER_GREEN) {
                        sb_add(&out, "{\"code\":\"notgreen\",\"error\":\"只有绿灯（可再生的缓存/临时文件）才开放永久删除；这一项不属于绿灯，请走「移到回收站」。\"}");
                        send_json_sb(cs, 403, &out);
                    } else if (!trash_submit(2, pathj)) {
                        sb_add(&out, "{\"code\":\"busy_job\",\"error\":\"上一条删除还在进行中，等它跑完再试\"}");
                        send_json_sb(cs, 409, &out);
                    } else {
                        sb_add(&out, "{\"started\":1}");
                        send_json_sb(cs, 202, &out);
                    }
                    free(pathj);
                } else if (!strcmp(path, "/api/pick-folder") && is_post) {
                    /* 弹 Windows 原生"选择文件夹"窗口（本机进程才能做：浏览器拿不到绝对路径） */
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (InterlockedCompareExchange(&g_pj.busy, 1, 0) != 0) {
                        sb_add(&out, "{\"busy\":1,\"error\":\"已经有一个选择窗口开着了，先在那个窗口里选完或取消\"}");
                        send_json_sb(cs, 409, &out);
                    } else {
                        char *startj = json_get_string(body, "start");
                        EnterCriticalSection(&g_srv.lock);
                        g_pj.gen++;
                        snprintf(g_pj.start, sizeof g_pj.start, "%s", startj ? startj : "");
                        free(g_pj.path);
                        g_pj.path = NULL;
                        g_pj.result = 0;
                        g_pj.msg[0] = 0;
                        LeaveCriticalSection(&g_srv.lock);
                        InterlockedExchange(&g_pj.started_ms, (LONG)GetTickCount());
                        free(startj);
                        HANDLE h = CreateThread(NULL, 0, pick_thread, NULL, 0, NULL);
                        if (!h) {
                            InterlockedExchange(&g_pj.busy, 0);
                            sb_add(&out, "{\"error\":\"开不了选择窗口\"}");
                            send_json_sb(cs, 500, &out);
                        } else {
                            slot_put(&g_pick_h, h);
                            sb_add(&out, "{\"started\":1}");
                            send_json_sb(cs, 202, &out);
                        }
                    }
                } else if (!strcmp(path, "/api/pick-folder-status") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    emit_pick_status(&out);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/trash-status") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    emit_trash_status(&out);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/open") && is_get) {
                    char *pdec = query_param(query, "path");
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pdec || !pdec[0]) {
                        sb_add(&out, "{\"error\":\"missing path\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0 || !under_scanned_root(pdec, 0)) {
                        sb_add(&out, "{\"error\":\"path not allowed\"}");
                        send_json_sb(cs, 400, &out);
                    } else {
                        wchar_t *w = fs_utf8_to_utf16(pdec, -1);
                        wchar_t *wext = fs_to_extended(pdec); /* 属性查询走长路径形式：深层目录也认得出 */
                        DWORD at = wext ? GetFileAttributesW(wext) : INVALID_FILE_ATTRIBUTES;
                        free(wext);
                        int okopen = 0;
                        if (w && at != INVALID_FILE_ATTRIBUTES) {
                            if (at & FILE_ATTRIBUTE_DIRECTORY) {
                                okopen = (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
                            } else {
                                /* 用 wcscpy/wcscat 拼，别用 swprintf：MinGW 的 %s 在宽格式化里
                                 * 当窄字符串，路径会被截到第一个字节（/select,"D 这种残串）。 */
                                wchar_t *args = (wchar_t *)malloc((wcslen(w) + 12) * sizeof(wchar_t));
                                if (args) {
                                    wcscpy(args, L"/select,\"");
                                    wcscat(args, w);
                                    wcscat(args, L"\"");
                                    okopen = (INT_PTR)ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL) > 32;
                                    free(args);
                                }
                            }
                        }
                        free(w);
                        if (okopen) { sb_add(&out, "{\"ok\":1}"); send_json_sb(cs, 200, &out); }
                        else { sb_add(&out, "{\"error\":\"open failed\"}"); send_json_sb(cs, 500, &out); }
                    }
                    free(pdec);
                } else if (is_get) {
                    char cookie_hdr[160];
                    cookie_hdr[0] = 0;
                    if (!strcmp(path, "/") && g_token[0])
                        snprintf(cookie_hdr, sizeof cookie_hdr,
                                 "Set-Cookie: ds_token=%s; Path=/; HttpOnly; SameSite=Strict\r\n", g_token);
                    serve_static(cs, path, cookie_hdr);
                } else {
                    send_json(cs, 405, "{\"error\":\"method not allowed\"}");
                }
            } else send_json(cs, 400, "{\"error\":\"bad request line\"}");
        } else {
            send_json(cs, 400, "{\"error\":\"bad request\"}");
        }
        free(body);
        closesocket(cs);
    }
}

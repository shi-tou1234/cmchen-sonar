/* 最小 HTTP/1.1 服务（手写，无第三方依赖；Windows=winsock / POSIX=BSD socket，差异收在 xplat 网络段）：
 * 主线程 accept+应答（Connection: close），扫描在独立线程分帧推进。
 * 共享状态一把互斥量（XMutex）：扫描线程只在批间隙写 status；
 * 结果（Scanner/DupGroup）的读取门槛=phase=="ready"（在锁内置位），
 * 重扫时在锁内先释放旧结果——报告构建全程持锁，天然互斥。 */
#define WIN32_LEAN_AND_MEAN 1
#include "webserver.h"
#include "fsutil.h"
#include "xplat.h"
#include "scan.h"
#include "plan.h"
#include "rules.h"
#include "topk.h"
#include "dedup.h"
#include "trash.h"
#include "purge.h"
#include "pickdir.h"
#include "treemap.h"
#include "webassets.h"
#include "webcrypt.h"
#include <stdint.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef _WIN32
#include <strings.h>
#include <signal.h>
#define strtok_s strtok_r     /* POSIX 叫 strtok_r，参数表完全一致 */
#define _stricmp strcasecmp   /* MSVC/MinGW 名字 → POSIX 标准名 */
#define _strnicmp strncasecmp
#define _strdup strdup        /* MSVC 名字 → POSIX 标准名 */
#endif

#define MAX_HEADER (16 * 1024)
#define MAX_BODY (1024 * 1024)
/* 连接建立后，头部和正文共用一个绝对读取期限。 */
#define REQUEST_DEADLINE_MS (10u * 1000u)
#define REQUEST_SLOTS 16

#define TOPK 20
#define TIER_MAX_ITEMS 50
#define DUP_MAX_ITEMS 50
/* 空间地图的画布：固定逻辑坐标，前端等比缩放——布局与客户端尺寸无关，判卷可手算 */
#define TM_CANVAS_W 1000
#define TM_CANVAS_H 600
#define TM_DEFAULT_N 30
#define TM_MAX_N 64
#define TM_MERGE_TRIES 8     /* 布局后复查的最大重排次数（见 handle_treemap）。
                              * 为什么是 8：每轮重排至少把一个真块并进"其余"
                              * （shrink_to < keep 是硬保证），最坏情形就是一路并到
                              * 只剩一块，所以它不是收敛证明、只是留足余量的上限。
                              * 次数用尽也不会坏局——循环因此多跑一轮，把最后一次
                              * 合并真正落到矩形上：退化布局同样完整可画。 */

/* ---------- 内存字符串 ---------- */
typedef struct { char *buf; size_t len, cap; } SB;
static void sb_grow(SB *s, size_t l)
{
    while (s->len + l + 1 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 4096;
        char *p = (char *)realloc(s->buf, nc);
        if (!p) {
            /* 失败：丢掉半截输出并把状态归零（旧实现直接 return，调用方会继续往旧小缓冲写 → 越界）。
             * 归零后 sb_addn 的空缓冲保护接手；send_json_sb 对空缓冲兜底回 "{}"。 */
            free(s->buf);
            s->buf = NULL;
            s->len = s->cap = 0;
            return;
        }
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
#ifdef _WIN32
        char c = path[i] == '\\' ? '/' : path[i];
        d[i] = (char)tolower((unsigned char)c);
#else
        d[i] = path[i];
#endif
    }
    d[n] = 0;
    return d;
}
static char *abs_path(const char *utf8)
{
    if (!utf8) return NULL;          /* 兜底：调用方漏判空别再让 strlen(NULL) 把程序带走 */
    return xpath_abs(utf8);
}

/* ---------- 磁盘 ---------- */
static void emit_disks(SB *out)
{
    XVolume vs[XMAX_VOLUMES];
    int n = xvolumes(vs, XMAX_VOLUMES);
    sb_add(out, "{\"disks\":[");
    for (int i = 0; i < n; i++) {
        const char *type = vs[i].type == XVOL_FIXED ? "fixed" : vs[i].type == 2 ? "removable"
                         : vs[i].type == 3 ? "cdrom" : vs[i].type == 4 ? "remote" : "other";
        if (i) sb_add(out, ",");
        sb_add(out, "{\"letter\":"); sb_json_str(out, vs[i].path);
        sb_add(out, ",\"label\":"); sb_json_str(out, vs[i].label);
        sb_add(out, ",\"type\":"); sb_json_str(out, type);
        char num[128];
        snprintf(num, sizeof num, ",\"total\":%llu,\"used\":%llu,\"free\":%llu}",
                 (unsigned long long)vs[i].total,
                 (unsigned long long)vs[i].used,
                 (unsigned long long)vs[i].free_b);
        sb_add(out, num);
    }
    sb_add(out, "]}");
}

/* ---------- 服务器状态 ---------- */
typedef struct {
    XMutex lock;
    volatile int32_t scanning;        /* 0=空闲 1=忙 */
    volatile int32_t stop_req;        /* 停止要求：用户点「停止扫描」或停机清理时置 1，
                                    * 扫描/去重循环与报告发布都看它，尽快干净收手（下次扫描开始时清零） */
    char phase[16];                /* idle|scanning|dedup|ready|error */
    char mode[8];
    int skip_dup;                  /* 本次扫描跳过去重阶段 */
    int dup_cache;                 /* 本次扫描是否启用跨运行指纹缓存（用户勾选；见 dedup.c dup_cache_set） */
    uint64_t files, bytes, bytes_total; /* bytes_total=进度分母（盘根=卷已用；自定义根=上次快照的根大小，估不到为 0） */
    char cur[500];
    char recent[1600];             /* 最近条目名（'\n' 分隔），扫描文件流动画用 */
    char *report_cache;            /* 扫描完成后预构建的报告 JSON（/api/report 直接吐它） */
    volatile int32_t scan_t0_ms;   /* 本次扫描起点（xtick32；导出的"体检数据"用） */
    volatile uint32_t scan_ms;     /* 目录树扫描段耗时（不含去重） */
    volatile int32_t bye_requested;   /* 页面关闭告别信 → 主循环收到后清理退出 */
    volatile int32_t last_seen;       /* 最近一次页面心跳（epoch 秒；0=尚无页面连过） */
    int roots_total, roots_done;
    char error[256];
    /* 扫描代号：每启动一轮 +1（锁内写、锁内读）。界面把它当"这批状态属于哪一轮"的
     * 凭证——上一轮迟到的轮询响应拿旧代号来，前端直接丢弃，不会把新扫描的进度条
     * 拉回旧相位，也不会用旧 ready 去加载已经作废的报告。 */
    uint32_t scan_gen;
    ScanPlan *plan;
    Scanner **scanners; int nscanners, scan_cap;
    DupGroup **dups; int *ndups;
    char webroot[1024];
    int web_dev;                   /* DS_WEB_DEV=1：网页从磁盘 web/ 读（开发态热改），否则内嵌优先 */
} Srv;

static Srv g_srv;

/* ---------- 后台线程槽位（停机时要等它们收尾，不能 ExitProcess 硬杀） ----------
 * 只在服务线程里换入换出（start_scan / 提交作业都在 HTTP 循环里跑），
 * 停机 join 也发生在服务线程自己的 cleanup 里——所以除了原子标志，
 * 没有别的跨线程写。 */
static XThread *g_scan_th, *g_trash_th, *g_pick_th;
static XThread *g_serve_th;              /* 服务线程自己（web_serve_background 存，窗口宿主 join 用） */
static volatile int32_t g_trash_alive;   /* 删除线程还活着（含卡死的）：新扫描不许在这时释放它读的结果 */

/* 应用窗口宿主用：服务 listen 成功后放行，并把完整地址交出来 */
static XEvent *g_ready_ev;
static char g_endpoint[256];

/* ---------- 删除作业（跑在后台线程上） ----------
 * 为什么必须挪到线程里：回收站操作是"按文件"的——删一个装了几万个文件的 Temp 目录
 * 要几十秒。HTTP 服务是单线程顺序处理的，这几十秒里页面连进度都问不到、心跳也发不进，
 * 用户看到的就是"点了删除之后整个页面死掉了、像没反应"。现在改成：
 *   提交 → 立刻回 202 → 页面每 0.4 秒问一次 /api/trash-status（显示"已等 N 秒"）→ 出结果。 */
typedef struct {
    volatile int32_t busy;      /* 0=空闲 1=有作业在跑 */
    volatile int32_t gen;       /* 作业代际：看门狗强拆或新作业提交会 ++；线程收尾时对不上就整批不写
                              * （防卡死后复活的旧线程把结果写进新作业的状态里） */
    int kind;                /* 0=整体删 1=只清没被占用的文件 */
    char path[1200];
    int code;
    char msg[300];
    char holders[400];       /* 删除失败时问出来的"是谁占着"（'\n' 分隔，最多 3 个） */
    uint64_t moved, bytes, skipped;
    volatile int32_t started_ms;/* GetTickCount 的 32 位时间戳（回绕安全的差值见 job_elapsed） */
} TrashJob;
static TrashJob g_tj;
static int delete_gate_ok(const char *path_utf8, char **out_real);
static int purge_green_check(const char *path_utf8);
static void fill_holders(const char *path_abs, char *out, size_t outsz);   /* 定义在下面（要用到树查找） */

/* 作业从开始到现在的毫秒数（32 位无符号差值，GetTickCount 回绕也正确） */
static unsigned job_elapsed_ms(int32_t started)
{
    return (unsigned)(xtick32_ms() - (uint32_t)started);
}

/* 卡死看门狗：删除/选目录线程若 10 分钟都没收尾（shell 卡死、弹窗线程挂了），
 * 结束界面等待并 ++gen；若删除线程仍在运行，提交新作业时仍会拒绝。
 * 旧线程之后真的跑完了也写不进状态（gen 对不上），不会串进新作业。
 * 10 分钟的量级：README 实测十万文件约十几秒，正常作业远够；只兜"真的挂了"。 */
#define JOB_STUCK_MS (10u * 60u * 1000u)

static void *trash_thread(void *arg)
{
    (void)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    char msg[300];
    memset(msg, 0, sizeof msg);
    char hold[400];
    hold[0] = 0;
    uint64_t mv = 0, by = 0, sk = 0;
    int r = DS_TRASH_FAIL;
    int32_t my_gen;
    xmutex_lock(&g_srv.lock);
    my_gen = g_tj.gen;
    int kind = g_tj.kind;
    char *path = _strdup(g_tj.path);
    xmutex_unlock(&g_srv.lock);
    if (path) {
        char *real = NULL;
        if (!delete_gate_ok(path, &real) || (kind == 2 && real && !purge_green_check(real))) {
            r = DS_TRASH_BADPATH;
            snprintf(msg, sizeof msg, "目标已改变或无法确认仍在可清理范围内，请重新扫描。");
        } else if (!real) {
            r = DS_TRASH_GONE;
            snprintf(msg, sizeof msg, "目标已经不存在。");
        } else {
            if (kind == 0) r = ds_trash_ex(real, msg, sizeof msg);
            else if (kind == 1) r = ds_trash_idle(real, &mv, &by, &sk, msg, sizeof msg);
            else r = ds_purge_ex(real, &mv, &by, msg, sizeof msg);
            if (r == DS_TRASH_BUSY || r == DS_TRASH_PARTIAL || r == DS_TRASH_FAIL)
                fill_holders(real, hold, sizeof hold);
        }
        free(real);
        free(path);
    } else {
        snprintf(msg, sizeof msg, "内存不够，作业没跑起来。");
    }
    /* 结果 + busy 在同一段锁里落定：看门狗（也要锁）不可能插在"写完结果"和"放下 busy"
     * 之间把状态拆开；gen 对不上说明这轮作业已被看门狗强拆过，整批不写、也不碰新作业的 busy。 */
    xmutex_lock(&g_srv.lock);
    if (g_tj.gen == my_gen) {
        g_tj.code = r;
        snprintf(g_tj.msg, sizeof g_tj.msg, "%s", msg);
        snprintf(g_tj.holders, sizeof g_tj.holders, "%s", hold);
        g_tj.moved = mv; g_tj.bytes = by; g_tj.skipped = sk;
        xatomic_store32(&g_tj.busy, 0);   /* 最后再放行，保证读到的结果已经写完 */
    }
    xmutex_unlock(&g_srv.lock);
    xatomic_dec32(&g_trash_alive);
    return NULL;
}

/* 换入新线程槽位：上一轮的先等它退出（CAS 保证上一轮活儿已收尾，这里只是跨过
 * "busy 已放下、线程还没 return"的毫秒级尾巴），再回收句柄，不泄漏。 */
static void slot_put(XThread **slot, XThread *t)
{
    XThread *old;
    xmutex_lock(&g_srv.lock);
    old = *slot;
    *slot = t;
    xmutex_unlock(&g_srv.lock);
    if (old) {
        if (!xthread_wait(&old, 1000)) xthread_abandon(&old);
    }
}

/* 等一个后台线程收尾：等到→已回收返 1；超时→按放弃语义关掉再返 0（调用方通常正在退出） */
static int slot_wait(XThread **slot, unsigned ms)
{
    if (xthread_wait(slot, ms)) return 1;
    xthread_abandon(slot);
    return 0;
}

/* 提交一个删除作业；有作业在跑就返回 0（调用方回 409） */
static int trash_submit(int kind, const char *path)
{
    if (xatomic_load32(&g_trash_alive) || xatomic_cas32(&g_tj.busy, 0, 1) != 0) return 0;
    xmutex_lock(&g_srv.lock);
    g_tj.gen++;
    g_tj.kind = kind;
    snprintf(g_tj.path, sizeof g_tj.path, "%s", path ? path : "");
    g_tj.code = -1;
    g_tj.msg[0] = 0;
    g_tj.holders[0] = 0;
    g_tj.moved = g_tj.bytes = g_tj.skipped = 0;
    xmutex_unlock(&g_srv.lock);
    xatomic_store32(&g_tj.started_ms, (int32_t)xtick32_ms());
    xatomic_inc32(&g_trash_alive);
    XThread *t = xthread_create(trash_thread, NULL);
    if (!t) {
        xatomic_dec32(&g_trash_alive);
        xatomic_store32(&g_tj.busy, 0);
        return 0;
    }
    slot_put(&g_trash_th, t);
    return 1;
}

/* ---------- 选文件夹作业 ----------
 * 浏览器拿不到本机绝对路径，所以由本机进程弹 Windows 原生"选择文件夹"对话框。
 * 对话框是模态的 → 同样放后台线程，页面轮询结果，期间页面照常可用。 */
typedef struct {
    volatile int32_t busy;
    volatile int32_t gen;          /* 代际：与删除作业同一套防串写语义 */
    volatile int32_t started_ms;
    char start[1200];
    int result;          /* 1=选中 0=取消 -1=失败 */
    char *path;          /* malloc；下一次作业时释放 */
    char msg[300];
} PickJob;
static PickJob g_pj;

static void *pick_thread(void *arg)
{
    (void)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    char *out = NULL;
    char msg[300];
    msg[0] = 0;
    int32_t my_gen;
    xmutex_lock(&g_srv.lock);
    my_gen = g_pj.gen;
    xmutex_unlock(&g_srv.lock);
    int r = ds_pick_dir(g_pj.start, &out, msg, sizeof msg);
    xmutex_lock(&g_srv.lock);
    if (g_pj.gen == my_gen) {
        free(g_pj.path);
        g_pj.path = out;
        g_pj.result = r;
        snprintf(g_pj.msg, sizeof g_pj.msg, "%s", msg);
        xatomic_store32(&g_pj.busy, 0);
    } else {
        free(out);   /* 已被看门狗强拆或新一轮已提交：这份过期结果直接丢掉 */
    }
    xmutex_unlock(&g_srv.lock);
    return NULL;
}

/* 选目录的卡死看门狗（与删除同一把尺子）：弹窗线程挂死会让 pick 按钮永远 409，
 * 页面刷新后更没人知道弹窗还开着——10 分钟后强制放行，让用户能重新发起。 */
static void pick_watchdog(void)
{
    if (!xatomic_load32(&g_pj.busy)) return;
    int32_t started = xatomic_load32(&g_pj.started_ms);
    if (job_elapsed_ms(started) < JOB_STUCK_MS) return;
    xmutex_lock(&g_srv.lock);
    if (xatomic_load32(&g_pj.busy) &&
        job_elapsed_ms(xatomic_load32(&g_pj.started_ms)) >= JOB_STUCK_MS) {
        g_pj.result = 0;
        snprintf(g_pj.msg, sizeof g_pj.msg,
                 "选择窗口超过 10 分钟没有操作，已放弃等待（窗口若还开着，在里面选完或直接关掉它即可）");
        g_pj.gen++;
        xatomic_store32(&g_pj.busy, 0);
    }
    xmutex_unlock(&g_srv.lock);
}

static void emit_pick_status(SB *out)
{
    pick_watchdog();
    int32_t busy = xatomic_load32(&g_pj.busy);
    xmutex_lock(&g_srv.lock);
    int res = g_pj.result;
    char pathbuf[1400];
    snprintf(pathbuf, sizeof pathbuf, "%s", g_pj.path ? g_pj.path : "");
    char msgbuf[300];
    snprintf(msgbuf, sizeof msgbuf, "%s", g_pj.msg);
    xmutex_unlock(&g_srv.lock);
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
    if (!xatomic_load32(&g_tj.busy)) return;
    int32_t started = xatomic_load32(&g_tj.started_ms);
    if (job_elapsed_ms(started) < JOB_STUCK_MS) return;
    xmutex_lock(&g_srv.lock);
    if (xatomic_load32(&g_tj.busy) &&
        job_elapsed_ms(xatomic_load32(&g_tj.started_ms)) >= JOB_STUCK_MS) {
        g_tj.code = -2;                       /* 专属代号：前端收到 "stuck" 说人话 */
        snprintf(g_tj.msg, sizeof g_tj.msg,
                 "这条作业超过 10 分钟没有完成（多半被系统接口卡住），已放弃等待，可以重新提交。");
        g_tj.holders[0] = 0;
        g_tj.moved = g_tj.bytes = g_tj.skipped = 0;
        g_tj.gen++;                           /* 卡死线程若之后醒来，写不进这里 */
        xatomic_store32(&g_tj.busy, 0);
    }
    xmutex_unlock(&g_srv.lock);
}

static void emit_trash_status(SB *out)
{
    char num[256];
    trash_watchdog();
    int32_t busy = xatomic_load32(&g_tj.busy);
    xmutex_lock(&g_srv.lock);
    int code = g_tj.code;
    char msg[300];
    snprintf(msg, sizeof msg, "%s", g_tj.msg);
    char hold[400];
    snprintf(hold, sizeof hold, "%s", g_tj.holders);
    uint64_t mv = g_tj.moved, by = g_tj.bytes, sk = g_tj.skipped;
    xmutex_unlock(&g_srv.lock);
    int32_t started = xatomic_load32(&g_tj.started_ms);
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
 * 跨源网页既读不到 Cookie 也带不了自定义头（会被 CORS 预检拦下），无 token 一律 403。
 *
 * 加固（2026-09-28，对抗第三方逆向报告）：进程内**不再常驻明文令牌**——
 *   · 只存 SHA-256：query/头里的候选原文先哈希，再做定长比较；
 *   · Cookie 里种的是令牌哈希（64 位十六进制），别处读走 Cookie 也换不回原文；
 *   · 明文只在启动阶段存在于 g_token_raw（拼一次导航 URL 用），窗口导航完成后由宿主
 *     调用 web_clear_launch_secrets() 擦掉——校验只认哈希，不依赖明文。
 * 诚实说明：这是抬逆向成本，不是"防住"（同机进程仍可借调试口/注入获得能力）。 */
static unsigned char g_token_hash[32];
static char g_token_hash_hex[65];
static int g_token_set;
static char g_token_raw[33];   /* 仅启动阶段使用；导航完成后清零 */
static int g_bootstrap_spent;  /* 引导码一次性（P1-4）：/?t= 的首次成功导航即作废。
                                * cookie 已在那次响应里种下，后续全走 cookie/头——
                                * 启动 URL 从此不再是长期活凭据（History/书签里的 ?t= 失效）。 */

static int token_generate(void)
{
    g_bootstrap_spent = 0;
    unsigned char raw[16] = { 0 };
    if (!xrandom(raw, sizeof raw)) return 0;   /* 随机源失败：宁可不启动，也不发可预测令牌 */
    static const char *HEXD = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        g_token_raw[i * 2] = HEXD[raw[i] >> 4];
        g_token_raw[i * 2 + 1] = HEXD[raw[i] & 0xF];
    }
    g_token_raw[32] = 0;
    xsecure_zero(raw, sizeof raw);
    if (!xsha256(g_token_raw, 32, g_token_hash)) return 0;
    for (int i = 0; i < 32; i++) {
        g_token_hash_hex[i * 2] = HEXD[g_token_hash[i] >> 4];
        g_token_hash_hex[i * 2 + 1] = HEXD[g_token_hash[i] & 0xF];
    }
    g_token_hash_hex[64] = 0;
    g_token_set = 1;
    return 1;
}

/* 定长比较：先比长度（异或进结果），再逐字节异或聚合——不随前缀匹配长度提前返回 */
static int ct_eq(const char *a, size_t al, const char *b, size_t bl)
{
    unsigned char d = (unsigned char)((al ^ bl) != 0);
    size_t n = al < bl ? al : bl;
    for (size_t i = 0; i < n; i++) d = (unsigned char)(d | (unsigned char)(a[i] ^ b[i]));
    return d == 0;
}

/* 候选（32 位十六进制原文）→ 哈希 → 与存储哈希定长比较 */
static int token_ok_raw(const char *v, size_t n)
{
    if (!g_token_set || n != 32) return 0;
    unsigned char h[32];
    if (!xsha256(v, 32, h)) return 0;
    int ok = ct_eq((const char *)h, 32, (const char *)g_token_hash, 32);
    xsecure_zero(h, sizeof h);
    return ok;
}

/* 导航完成后擦掉启动期明文与完整地址（对 API 校验无影响：校验只看哈希） */
void web_clear_launch_secrets(void)
{
    xsecure_zero(g_token_raw, sizeof g_token_raw);
    xsecure_zero(g_endpoint, sizeof g_endpoint);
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

static int token_header_ok(const char *hdr)
{
    size_t len = 0;
    const char *token = header_line(hdr, "X-Ds-Token", &len);
    return token && token_ok_raw(token, len);
}

static int token_ok(const char *hdr, const char *query, const char *path)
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
                if (ct_eq(v, vl, g_token_hash_hex, 64)) return 1;
            }
            const char *semi = memchr(p, ';', (size_t)(end - p));
            if (!semi) break;
            p = semi + 1;
            while (p < end && *p == ' ') p++;
        }
    }
    if (token_header_ok(hdr)) return 1;
    if (query) {
        const char *t = NULL;
        if (strncmp(query, "t=", 2) == 0) t = query + 2;
        else { const char *amp = strstr(query, "&t="); if (amp) t = amp + 3; }
        if (t) {
            size_t tl = strlen(t);
            if (tl >= 32) {   /* 只看前 32 位（与旧口径一致），哈希后定长比较 */
                char b[33];
                memcpy(b, t, 32);
                b[32] = 0;
                if (token_ok_raw(b, 32)) {
                    /* 引导码一次性（P1-4）："/ 这次导航"成功后即作废——那一次响应种下了
                     * HttpOnly cookie，页面后续请求全走 cookie。API 直挂 ?t= 的用法
                     * （验收脚本）不受影响：cookie/头通道照常。 */
                    if (g_bootstrap_spent) return 0;
                    if (path && !strcmp(path, "/")) g_bootstrap_spent = 1;
                    return 1;
                }
            }
        }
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

static int local_action_ok(const char *hdr, unsigned port)
{
    size_t len = 0;
    const char *origin = header_line(hdr, "Origin", &len);
    if (origin) {
        size_t host_len = 0;
        const char *host = header_line(hdr, "Host", &host_len);
        const char *name = host && host_len >= 9 && !memcmp(host, "localhost", 9)
                         ? "localhost" : "127.0.0.1";
        char authority[48], expected[64];
        int n = port == 80 ? snprintf(authority, sizeof authority, "%s", name)
                           : snprintf(authority, sizeof authority, "%s:%u", name, port);
        if (n <= 0 || (size_t)n != host_len || memcmp(authority, host, host_len)) return 0;
        n = snprintf(expected, sizeof expected, "http://%s", authority);
        return n > 0 && len == (size_t)n && !memcmp(origin, expected, len);
    }
    /* No-Origin browser requests must prove access to the same-origin client
     * script. The server does not allow CORS preflights for custom headers. */
    const char *client = header_line(hdr, "X-Ds-Client", &len);
    return (client && len == 1 && client[0] == '1') || token_header_ok(hdr);
}

typedef struct {
    xsock sock;
    uint64_t started;
    size_t header_used, length, used;
    char header[MAX_HEADER + 1];
    char *body;
    int status;                        /* 0 reading, 1 complete, -1 malformed */
} HttpRead;

static void request_close(HttpRead *r)
{
    if (r->sock != XSOCK_INVALID) xsock_close(r->sock);
    r->sock = XSOCK_INVALID;
    free(r->body);
    r->body = NULL;
}

/* Perform at most one read on a socket that the multiplexed wait marked ready. */
static int request_read(HttpRead *r)
{
    if (r->body) {
        int n = xnet_recv(r->sock, r->body + r->used, r->length - r->used);
        if (n <= 0) return -1;
        r->used += (size_t)n;
    } else {
        char *hdr = r->header;
        int n = xnet_recv(r->sock, hdr + r->header_used, MAX_HEADER - r->header_used);
        if (n <= 0) return -1;
        r->header_used += (size_t)n;
        hdr[r->header_used] = 0;
        char *end = strstr(hdr, "\r\n\r\n");
        if (!end) return r->header_used == MAX_HEADER ? -1 : 0;
        end += 4;
        char saved = *end;
        *end = 0;
        size_t len = 0;
        const char *length = header_line(hdr, "Content-Length", &len);
        if (header_line(hdr, "Transfer-Encoding", NULL) || (length && !len)) return -1;
        for (size_t i = 0; i < len; i++) {
            if (length[i] < '0' || length[i] > '9') return -1;
            r->length = r->length * 10 + (size_t)(length[i] - '0');
            if (r->length > MAX_BODY) return -1;
        }
        *end = saved;
        r->body = (char *)malloc(r->length + 1);
        if (!r->body) return -1;
        size_t available = r->header_used - (size_t)(end - hdr);
        r->used = available < r->length ? available : r->length;
        memcpy(r->body, end, r->used);
        *end = 0;                      /* Never search the body for a header. */
    }
    if (r->used != r->length) return 0;
    r->body[r->length] = 0;
    return 1;
}

static void status_set(const char *phase, const char *err)
{
    xmutex_lock(&g_srv.lock);
    snprintf(g_srv.phase, sizeof g_srv.phase, "%s", phase);
    if (err) snprintf(g_srv.error, sizeof g_srv.error, "%s", err);
    else g_srv.error[0] = 0;
    xmutex_unlock(&g_srv.lock);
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

static void report_build_locked(SB *out);   /* 定义在下方：扫描线程发布 ready 前预构建 */

/* 后文才定义、扫描线程就要用的两个路径工具：先声明 */

/* 页面关闭后的自动清理：释放全部运行态 + 移除约定的临时目录（程序本体不写临时文件；
 * 界面渲染的 WebView2 缓存/历史位于 %LOCALAPPDATA%，由 appwin 在下次启动前清理；
 * 此处移除的临时目录平时根本不存在，是保险丝）。返回后主循环 break，进程正常退出。 */
static void cleanup_run_state(void)
{
    /* ① 先立停止要求，再等线程收尾——扫描在帧间看到就收手，删除最多再给一分钟把作业跑完
     *    （宁可退出慢一点也不留下"删一半"的目录），选目录弹窗只等 2 秒（它没有磁盘状态）。
     *    等待全程不持锁：被等的线程自己要拿锁，持锁等就是死锁。 */
    xatomic_store32(&g_srv.stop_req, 1);
    int all = 1;
    all &= slot_wait(&g_scan_th, 10000);
    all &= slot_wait(&g_trash_th, 60000);
    all &= slot_wait(&g_pick_th, 2000);

    /* ② 线程都停了才释放结果——这正是原来竞态的病根：告别信路径直接 free_results，
     *    扫描线程手里还攥着 plan 和树在跑（use-after-free）。等不到就整块跳过：
     *    进程马上退出，内存交给 OS 回收，远比在活动线程脚下释放安全。 */
    xmutex_lock(&g_srv.lock);
    if (all) free_results_locked();
    xmutex_unlock(&g_srv.lock);
    {
        const char *td = xtemp_dir();   /* 带尾分隔符；平时这个目录根本不存在，移除是保险丝 */
        char dir[1300];
        snprintf(dir, sizeof dir, "%scmchen-sonar", td);
        purge_housekeeping_rmdir(dir);  /* 删自家空目录也走 purge.c：业务代码不直接碰删除原语 */
    }
}

/* 释放扫描结果的安全闸：删除线程可能正无锁读扫描树（fill_holders 的"是谁占着它"，
 * 读点在 trash_thread 里、不持 g_srv.lock），它活着就绝不 free。
 * 先在锁外等它收尾（与停机清理同款 60s 上限），等不到就整轮跳过释放——
 * 结果漏到进程退出由 OS 回收，好过在活动线程脚下 free（N3，2026-10-05 审查）。
 * 新扫描进不来（start_scan 对 g_trash_alive 回 423），所以这份"漏"不会失控增长。 */
static void results_release_if_safe(void)
{
    for (int i = 0; i < 600 && xatomic_load32(&g_trash_alive); i++) xsleep_ms(100);
    if (xatomic_load32(&g_trash_alive) != 0) return;
    xmutex_lock(&g_srv.lock);
    free_results_locked();
    xmutex_unlock(&g_srv.lock);
}

/* 停止/停机：把半成品结果就地清掉、状态回 idle。全程锁内完成——并发读者要么看到
 * 旧的完整状态、要么看到干净的 idle，看不到半截（pending_cache 是还没移交的报告，
 * 还没进 g_srv，得由这里顺手放掉）。 */
static void scan_abort(SB *pending_cache)
{
    if (pending_cache) { free(pending_cache->buf); pending_cache->buf = NULL; }
    results_release_if_safe();
    xmutex_lock(&g_srv.lock);
    snprintf(g_srv.phase, sizeof g_srv.phase, "idle");
    g_srv.error[0] = 0;
    g_srv.cur[0] = 0;
    g_srv.recent[0] = 0;
    g_srv.scanning = 0;
    xmutex_unlock(&g_srv.lock);
}

static void scan_fail(const char *msg)
{
    results_release_if_safe();
    xmutex_lock(&g_srv.lock);
    snprintf(g_srv.phase, sizeof g_srv.phase, "error");
    snprintf(g_srv.error, sizeof g_srv.error, "%s", msg);
    g_srv.cur[0] = g_srv.recent[0] = 0;
    g_srv.scanning = 0;
    xmutex_unlock(&g_srv.lock);
}

/* 发布 ready（或在停止要求下放弃）。报告构建 + 存快照要花几秒，用户可能在这中间点了
 * 停止——发布前在锁内再看一眼，绝不把人家已经放弃的结果又端出来。
 * 释放顺序有讲究：必须趁 scanning 仍为 1 时释放（CAS 挡住新扫描），释放完才把
 * scanning 归零——反过来先归零再释放，新旧扫描线程会在结果数组上赛跑。 */
static void publish_finish(SB *cache)
{
    xmutex_lock(&g_srv.lock);
    int stopped = (g_srv.stop_req != 0);
    xmutex_unlock(&g_srv.lock);
    if (stopped) {
        free(cache->buf);
        results_release_if_safe();   /* 过删除线程安全闸（N3）；新扫描此刻进不来 */
    }
    xmutex_lock(&g_srv.lock);
    if (stopped) {
        snprintf(g_srv.phase, sizeof g_srv.phase, "idle");
        g_srv.error[0] = 0;
    } else {
        g_srv.report_cache = cache->buf;   /* 所有权移交；失败(NULL)时 /api/report 回 409 */
        snprintf(g_srv.phase, sizeof g_srv.phase, "ready");
        g_srv.cur[0] = 0;
        g_srv.recent[0] = 0;
    }
    g_srv.scanning = 0;
    xmutex_unlock(&g_srv.lock);
}

/* ---------- 去重阶段的"文件流"：让界面在找重复时也有东西在动 ----------
 * 去重本来就是逐文件打开比对，正好喂给同一套文件流动画。不喂的话 /api/status 里的
 * recent 会永远停在扫描段最后那个条目上——用户盯着一个不动的文件名，只会以为程序卡死。 */
static char g_dup_ring[12][96];
static int g_dup_ring_n, g_dup_ring_i;   /* 只在 g_srv.lock 里读写 */
static volatile int32_t g_dup_last_ms;   /* 上次记录时刻（低 32 位）；0=尚未记录 */

static void dup_progress_cb(const char *base, void *ctx)
{
    (void)ctx;
    if (!base[0]) return;
    /* 4 个工作线程每开一个文件都会打到这（每秒几千次），而消费者 /api/status 一秒
     * 才轮询一次——按 50ms 节流：全套"锁内环形更新+拼串"一秒至多 20 回，轮询侧
     * 抢锁的排队随之消失。时间戳先无锁读一挡，把白热路径上的锁也省掉。 */
    uint32_t now32 = (uint32_t)xtick_ms();
    uint32_t last = (uint32_t)xatomic_load32(&g_dup_last_ms);
    if (last != 0 && (uint32_t)(now32 - last) < 50) return;
    if ((uint32_t)xatomic_cas32(&g_dup_last_ms, (int32_t)last, (int32_t)now32) != last) return;
    xmutex_lock(&g_srv.lock);
    snprintf(g_dup_ring[g_dup_ring_i], sizeof g_dup_ring[0], "%s", base);
    g_dup_ring_i = (g_dup_ring_i + 1) % 12;
    if (g_dup_ring_n < 12) g_dup_ring_n++;
    size_t off = 0;                       /* 旧 -> 新 拼成 recent，格式与扫描段一致 */
    g_srv.recent[0] = 0;
    for (int k = 0; k < g_dup_ring_n; k++) {
        int idx = (g_dup_ring_i - g_dup_ring_n + k + 24) % 12;
        size_t l = strlen(g_dup_ring[idx]);
        if (off + l + 2 >= sizeof g_srv.recent) break;
        if (off) g_srv.recent[off++] = '\n';
        memcpy(g_srv.recent + off, g_dup_ring[idx], l);
        off += l;
    }
    g_srv.recent[off] = 0;
    xmutex_unlock(&g_srv.lock);
}

static void *scan_thread(void *arg)
{
    (void)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    xmutex_lock(&g_srv.lock);
    ScanPlan *plan = g_srv.plan;
    int n = plan ? plan->nroots : 0;
    g_srv.roots_total = n;
    g_srv.roots_done = 0;
    g_srv.files = g_srv.bytes = 0;
    g_srv.bytes_total = 0;
    g_srv.scan_t0_ms = (int32_t)xtick32_ms();
    g_srv.scan_ms = 0;
    xmutex_unlock(&g_srv.lock);
    dup_set_cancel(&g_srv.stop_req);  /* 去重阶段也认停止要求（它才是最慢的一步） */
    dup_reset_offline();              /* 云文件跳过计数：每轮扫描从零开始累计 */

    /* 进度分母一次性把"所有盘"先算齐，再开扫。
     * 以前是每进一块盘才把它的量加到分母上：扫第一块时分母只含第一块（百分比很快冲到上限），
     * 第二块一开始分母才变成两块之和（百分比当场倒退），剩余时间也成了"只按当前这块盘估"的
     * 假值。全盘多盘机看到的就是进度来回跳、时间越算越离谱。 */
    uint64_t total_denom = 0;
    for (int i = 0; i < n; i++) {
        const char *rp = plan->roots[i];
        size_t rl = strlen(rp);
        int is_drive_root = 0;
        if (rl == 2 || (rl == 3 && (rp[2] == '/' || rp[2] == 92)))
            if ((rp[0] >= 'A' && rp[0] <= 'Z') || (rp[0] >= 'a' && rp[0] <= 'z'))
                if (rp[1] == ':') is_drive_root = 1;
        /* 盘根才拿得到"卷已用字节"；自定义根没有这个数，分母留 0，前端退化成
         * "已看 X 字节 + 速度"的不定进度——不为配百分比把整棵树先扫两遍。 */
        if (is_drive_root) {
            uint64_t d = 0;
            xvolume_used(rp, &d);   /* 拿不到就留 0，前端退化，同旧行为 */
            total_denom += d;
        }
    }
    xmutex_lock(&g_srv.lock);
    g_srv.bytes_total = total_denom;   /* 全程不变：进度与剩余时间都以"整机"为分母 */
    xmutex_unlock(&g_srv.lock);

    uint64_t prev_files = 0, prev_bytes = 0;
    for (int i = 0; i < n; i++) {
        if (xatomic_load32(&g_srv.stop_req)) { scan_abort(NULL); return NULL; }
        Scanner *s = scan_begin(plan->roots[i], !g_srv.skip_dup);
        if (!s) {
            char msg[160];
            snprintf(msg, sizeof msg, "scan_begin OOM (%s)", plan->roots[i]);
            scan_fail(msg);
            return NULL;
        }
        if (plan->nexcluded > 0 &&
            scan_set_excludes(s, (const char *const *)plan->excluded, plan->nexcluded) != plan->nexcluded) {
            scan_free(s);
            scan_fail("无法应用本次扫描的排除目录。");
            return NULL;
        }
        int aborted = 0;
        while (!scan_done(s)) {
            if (xatomic_load32(&g_srv.stop_req)) { scan_free(s); aborted = 1; break; }
            scan_step_ms(s, 40);
            uint64_t f, d, b;
            char cur[400], rec[1500];
            scan_progress(s, &f, &d, &b, cur, sizeof cur);
            scan_recent(s, rec, sizeof rec);
            xmutex_lock(&g_srv.lock);
            g_srv.files = prev_files + f;
            g_srv.bytes = prev_bytes + b;
            snprintf(g_srv.cur, sizeof g_srv.cur, "%s", cur);
            snprintf(g_srv.recent, sizeof g_srv.recent, "%s", rec);
            xmutex_unlock(&g_srv.lock);
        }
        if (aborted) { scan_abort(NULL); return NULL; }
        if (scan_err(s)) {
            char msg[220];
            snprintf(msg, sizeof msg, "root not scannable: %s (%s)", plan->roots[i], scan_err(s));
            scan_free(s);
            scan_fail(msg);
            return NULL;
        }
        xmutex_lock(&g_srv.lock);
        int slots_ok = 1;
        if (g_srv.nscanners >= g_srv.scan_cap) {
            /* 三张平行数组必须同进退：部分成功就提交会让 cap 与真实容量错位，
             * 下一行写入就是堆越界（P0-5，2026-10-05 审查）。全成功才落地。 */
            int nc = g_srv.scan_cap ? g_srv.scan_cap * 2 : 8;
            Scanner **ps = (Scanner **)realloc(g_srv.scanners, (size_t)nc * sizeof(Scanner *));
            DupGroup **pd = (DupGroup **)realloc(g_srv.dups, (size_t)nc * sizeof(DupGroup *));
            int *pn = (int *)realloc(g_srv.ndups, (size_t)nc * sizeof(int));
            if (ps && pd && pn) {
                g_srv.scanners = ps;
                g_srv.dups = pd;
                g_srv.ndups = pn;
                g_srv.scan_cap = nc;
            } else {
                free(ps); free(pd); free(pn);   /* 失败侧旧指针原样保留（未提交） */
                slots_ok = 0;
            }
        }
        if (!slots_ok) {   /* 同 scan_begin OOM 的收尾口径：报错、清扫描、状态回正 */
            xmutex_unlock(&g_srv.lock);
            scan_free(s);
            scan_fail("result slot array OOM");
            return NULL;
        }
        g_srv.scanners[g_srv.nscanners] = s;
        g_srv.dups[g_srv.nscanners] = NULL;
        g_srv.ndups[g_srv.nscanners] = 0;
        g_srv.nscanners++;
        g_srv.roots_done = i + 1;
        xmutex_unlock(&g_srv.lock);
        {
            uint64_t f, d, b;
            scan_progress(s, &f, &d, &b, NULL, 0);
            prev_files += f;
            prev_bytes += b;
        }
    }
    g_srv.scan_ms = (uint32_t)(xtick32_ms() - (uint32_t)g_srv.scan_t0_ms);
    /* 进"收尾"前把 roots_done 归零：扫描段它的语义是"扫完几块盘"（结束时=总数），
     * 去重段的语义是"去完几块盘"。不归零的话，第一块盘去重期间前端会显示
     * 「第 N+1/N 块盘」（2 盘机显示"第 3/2"）——phase 与归零必须同一把锁里原子切换。
     * 按 skip 选相：真去重=dedup，跳过去重=report。跳过路径紧接着跑的是报告构建
     * （全树 digest + 三盏灯 + 空间地图），既不读文件内容、字节计数也冻结；
     * 若仍谎报 dedup 相，用户明明没勾"找重复文件"却看到"正在找重复文件…（这一步最慢，别关）"，
     * 在整盘上就是又一次"假死相"——所以这里必须分相，前端对 report 有不读文件的专属文案。 */
    xmutex_lock(&g_srv.lock);
    int skip_dup_now = g_srv.skip_dup;
    dup_cache_set(g_srv.dup_cache);   /* 用户对指纹缓存的勾选，去重入口前生效 */
    snprintf(g_srv.phase, sizeof g_srv.phase, skip_dup_now ? "report" : "dedup");
    g_srv.error[0] = 0;
    g_srv.roots_done = 0;
    g_dup_ring_n = 0; g_dup_ring_i = 0;
    g_srv.recent[0] = 0;   /* 扫描段最后那个条目不许继续留在文件流上 */
    xatomic_store32(&g_dup_last_ms, 0);   /* 节流挡板归零：去重首文件立刻可见 */
    xmutex_unlock(&g_srv.lock);
    if (xatomic_load32(&g_srv.stop_req)) { scan_abort(NULL); return NULL; }
    /* 跳过去重（整盘时最慢的一步，不勾选就直接出报告） */
    if (skip_dup_now) {
        SB cache; cache.buf = NULL; cache.len = cache.cap = 0;
        report_build_locked(&cache);
        publish_finish(&cache);
        return NULL;
    }
    dup_set_progress(dup_progress_cb, NULL);   /* 去重阶段的文件流（见上） */
    /* 去重是重活（要读文件内容），必须在锁外跑——整段期间不碰 g_srv.lock（回调里
     * 只更新文件流那一下），/api/status 照常应答。进度由 dedup.c 的原子计数对外报
     * （整机"初筛 X/Y → 校验 A/B"，不是"第几块盘"）；两幕并行读盘，见 dedup.c 顶部。 */
    {
        DupGroup **gs = NULL;
        int *cn = NULL;
        if (!dup_run_all((const Scanner *const *)g_srv.scanners, g_srv.nscanners, &gs, &cn)) {
            free(gs); free(cn);
            scan_abort(NULL); return NULL;   /* 被停止（或异常）：半截结果整体作废 */
        }
        xmutex_lock(&g_srv.lock);
        for (int i = 0; i < g_srv.nscanners; i++) {
            scan_release_fingerprints(g_srv.scanners[i]);
            g_srv.dups[i] = gs[i];
            g_srv.ndups[i] = cn[i];
        }
        xmutex_unlock(&g_srv.lock);
        free(gs); free(cn);
    }
    /* 预构建报告缓存：此刻 scanning 仍为 1，结果集无人会动；构建完由 publish_finish 发布 */
    if (xatomic_load32(&g_srv.stop_req)) { scan_abort(NULL); return NULL; }
    {
        SB cache; cache.buf = NULL; cache.len = cache.cap = 0;
        report_build_locked(&cache);
        publish_finish(&cache);
    }
    return NULL;
}

static int start_scan(const char *mode, const char *root, int skip_dup, int dup_cache)
{
    if (xatomic_cas32(&g_srv.scanning, 0, 1) != 0) return 409;
    /* 删除线程可能正在读扫描结果做"是谁占着它"（无锁读）——它活着就不许释放旧结果重扫。
     * busy 挡正常作业，alive 挡"被看门狗强拆但线程还挂着"的僵尸。 */
    if (xatomic_load32(&g_tj.busy) ||
        xatomic_load32(&g_trash_alive)) {
        xatomic_store32(&g_srv.scanning, 0);
        return 423;
    }
    ScanPlan *p = plan_build(mode, root);
    if (!p) {
        xatomic_store32(&g_srv.scanning, 0);
        return 400;
    }
    xatomic_store32(&g_srv.stop_req, 0);   /* 新扫描：清掉上一轮的停止要求 */
    xmutex_lock(&g_srv.lock);
    free_results_locked();
    g_srv.scan_gen++;   /* 新一轮：旧代号作废（界面据此丢弃迟到的旧响应） */
    g_srv.plan = p;
    g_srv.skip_dup = skip_dup;
    g_srv.dup_cache = dup_cache;
    snprintf(g_srv.mode, sizeof g_srv.mode, "%.7s", mode ? mode : "");
    /* 立刻把 phase 立成 scanning：线程从创建到第一次状态更新之间有一个毫秒级空窗，
     * 不立住的话这期间 /api/status 还在报 idle（前端停止/恢复逻辑会误判）。 */
    snprintf(g_srv.phase, sizeof g_srv.phase, "scanning");
    g_srv.error[0] = 0;
    g_srv.files = g_srv.bytes = g_srv.bytes_total = 0;
    g_srv.roots_total = g_srv.roots_done = 0;
    g_srv.cur[0] = 0;
    g_srv.recent[0] = 0;
    xmutex_unlock(&g_srv.lock);
    XThread *t = xthread_create(scan_thread, NULL);
    if (!t) {
        status_set("error", "CreateThread failed");
        xmutex_lock(&g_srv.lock); g_srv.scanning = 0; xmutex_unlock(&g_srv.lock);
        return 500;
    }
    slot_put(&g_scan_th, t);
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
/* 重复组成员路径排序：NULL（abs_of_node 分配失败）视作最大、沉到末尾——与
 * 2026-10 前那段插入排序语义一致（NULL 输出为空串，位置无可见差别）。非 NULL
 * 路径来自互不相同的文件节点，不会相等 → 全序无并列，qsort 结果确定。 */
static int cmp_ps(const void *a, const void *b)
{
    const char *x = *(const char *const *)a, *y = *(const char *const *)b;
    if (!x && !y) return 0;
    if (!x) return 1;
    if (!y) return -1;
    return strcmp(x, y);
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
    struct TG *next;        /* 插入序链：检出"同尺寸并列"时的稳定次序，必须保留 */
    struct TG *hnext;       /* 哈希桶链（查找用；见 tg_find/tg_insert） */
} TG;

static char *abs_of_node(const Scanner *s, int node)
{
    return scan_abs_path(s, node, NULL);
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
    TG *groups;             /* 插入序链（发射次序的来源） */
    int ngroups;
    TG **buckets;           /* 锚点查找哈希索引：链地址法，敞口重哈希；
                             * 旧版每文件沿 groups 链 strcmp，同规则锚点多时是 O(文件×锚点) */
    unsigned nbuckets, nused;
    struct TC *next;
} TC;

/* FNV-1a 32：锚点 key 的哈希（查找不是安全面，够用就好） */
static unsigned tg_hash(const char *s2)
{
    unsigned h = 2166136261u;
    for (; *s2; s2++) { h ^= (unsigned char)*s2; h *= 16777619u; }
    return h;
}

static TG *tg_find(TC *cat, const char *key)
{
    if (!cat->buckets) return NULL;
    unsigned i = tg_hash(key) & (cat->nbuckets - 1);
    for (TG *g = cat->buckets[i]; g; g = g->hnext)
        if (strcmp(g->key, key) == 0) return g;
    return NULL;
}

/* 取走 key 所有权建组；NULL=内存不足（调用方按旧口径 free(key) 并放弃这处锚点） */
static TG *tg_insert(TC *cat, char *key)
{
    if (cat->nused >= cat->nbuckets) {
        unsigned nb = cat->nbuckets ? cat->nbuckets * 2 : 16;
        TG **nbuf = (TG **)calloc(nb, sizeof(TG *));
        if (!nbuf) return NULL;
        for (TG *g = cat->groups; g; g = g->next) {
            unsigned i = tg_hash(g->key) & (nb - 1);
            g->hnext = nbuf[i];
            nbuf[i] = g;
        }
        free(cat->buckets);
        cat->buckets = nbuf;
        cat->nbuckets = nb;
    }
    TG *g = (TG *)calloc(1, sizeof(TG));
    if (!g) return NULL;
    g->key = key;
    g->next = cat->groups;                 /* 头插：与旧实现同序（同尺寸并列的稳定次序靠它） */
    cat->groups = g;
    unsigned i = tg_hash(key) & (cat->nbuckets - 1);
    g->hnext = cat->buckets[i];
    cat->buckets[i] = g;
    cat->nused++;
    cat->ngroups++;
    cat->places++;
    return g;
}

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

typedef struct {
    TierTotals totals;
    TC *cats[3];
    uint64_t *recycle_bytes, *recycle_files;
    char *key;
    size_t root_len;
} TierReport;

/* 临时路径复用，只有遇到首次出现的锚点才为哈希表复制路径。 */
static void add_tier_file(const char *rel, uint64_t size, void *ctx)
{
    TierReport *report = (TierReport *)ctx;
    if (report->recycle_bytes && strchr(rel, '$') && ci_contains(rel, "$recycle.bin")) {
        *report->recycle_bytes += size;
        if (report->recycle_files) (*report->recycle_files)++;
#ifdef _WIN32
        report->totals.other += size;
        return;
#endif
    }

    int end, rule;
    Tier t = rules_match(rel, &end, &rule);
    int bucket;
    switch (t) {
        case TIER_GREEN: report->totals.green += size; bucket = 0; break;
        case TIER_YELLOW: report->totals.yellow += size; bucket = 1; break;
        case TIER_RED: report->totals.red += size; bucket = 2; break;
        default: report->totals.other += size; return;
    }
    if (!report->key) return;
    TC *cat = report->cats[bucket];
    while (cat && cat->rule != rule) cat = cat->next;
    if (!cat) {
        cat = (TC *)calloc(1, sizeof(*cat));
        if (!cat) return;
        cat->rule = rule;
        cat->next = report->cats[bucket];
        report->cats[bucket] = cat;
    }
    char *key = report->key;
    char *anchor = key + report->root_len + 1;
    memcpy(anchor, rel, (size_t)end);
    anchor[end] = 0;
    TG *hit = tg_find(cat, key);
    if (!hit) {
        char *owned = _strdup(key);
        if (!owned) return;
        hit = tg_insert(cat, owned);
        if (!hit) { free(owned); return; }
    }
    hit->size += size;
    hit->files++;
    cat->size += size;
    cat->files++;
}

static void emit_tiers_locked(SB *out, uint64_t *recycle_bytes, uint64_t *recycle_files)
{
    TierReport report = {0};
    report.recycle_bytes = recycle_bytes;
    report.recycle_files = recycle_files;
    for (int r = 0; r < g_srv.nscanners; r++) {
        const Scanner *s = g_srv.scanners[r];
        const char *root = scan_abspath(s);
        report.root_len = strlen(root);
        report.key = (char *)malloc(report.root_len + 1 + RULE_PATH_LIMIT);
        if (report.key) {
            memcpy(report.key, root, report.root_len);
            report.key[report.root_len] = '/';
        }
        scan_visit_files(s, add_tier_file, &report);
        free(report.key);
    }
    TierTotals tot = report.totals;
    TC **cats = report.cats;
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
            /* 动态 what 第一句：落在实处的分布；后接该类别的底稿说明。
             * 单处时**不再重复路径和大小**——它就是下面「具体位置」唯一那一行，
             * 原样再说一遍是纯冗余（同一屏内自己跟自己重复），只留底稿那句解释。 */
            {
                TG *top1 = best->groups;
                for (TG *g = best->groups; g; g = g->next)
                    if (g->size > top1->size) top1 = g;
                short_path(top1 ? top1->key : "", pbuf, sizeof pbuf);
                human_size(best->size, hbuf, sizeof hbuf);
                if (best->places == 1)
                    snprintf(what, sizeof what, "%s", rc.what ? rc.what : "");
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
                    xstat(bg->key, NULL, &isdir, NULL);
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
            free(best->buckets);
            free(best);
        }
    }
    snprintf(num, sizeof num, "]},\"other\":%llu}", (unsigned long long)tot.other);
    sb_add(out, num);
}

static void send_json_sb(xsock c, int code, SB *sb);   /* 定义在下方 */
static int under_scanned_root(const char *path_utf8, int allow_root);   /* 定义在下方 */
static int find_node_by_abs(const Scanner *s, const char *abs_utf8, int *out_node);
static int find_node_by_path(const Scanner *s, const char *path, const char *root,
                             int fold_names, int *out_node);

static const char *path_below_root(const char *path, const char *root)
{
    if (!root) return NULL;
    size_t len = strlen(root);
    while (len > 1 && root[len - 1] == '/') --len;
    if (!len || strncmp(path, root, len) != 0) return NULL;
    if (len == 1 && root[0] == '/') return path + 1;
    if (path[len] == '/') return path + len + 1;
    return path[len] == '\0' ? path + len : NULL;
}

/* 永久删除的绿灯判定（P1-5 收敛版）：必须在扫描树里、判成绿灯，且通过规则层的
 * "出身特征"闸——裸段名绿灯（用户自己的 temp/npm-cache 目录）不再开放永久删除，
 * 只许走回收站。abs 应传真实路径解析后的结果（见 delete_gate_ok）。 */
static int purge_green_check(const char *path_utf8)
{
    int ok = 0;
    for (int r = 0; r < g_srv.nscanners && !ok; r++) {
        int node = -1;
        if (!find_node_by_path(g_srv.scanners[r], path_utf8,
                               scan_real_root(g_srv.scanners[r]), 0, &node)) continue;
        if (scan_node(g_srv.scanners[r], node)->is_trunc) continue;
        char *rel = scan_rel_path(g_srv.scanners[r], node);
        if (rel) {
            int rule = -1;
            Tier t = rules_match(rel, NULL, &rule);
            ok = (t == TIER_GREEN) && rules_purge_green_ok(rule, rel);
            free(rel);
        }
        break;
    }
    return ok;
}

/* 删除前解析实际落点。只有系统明确确认路径不存在时才允许词法回退，
 * 这样重复点击会收到 gone，访问被拒或解析失败则停止。 */
static int delete_gate_ok(const char *path_utf8, char **out_real)
{
    if (out_real) *out_real = NULL;
    char *abs = abs_path(path_utf8);
    if (!abs) return 0;
    int link = 0;
    int status = xstat_status(abs, NULL, NULL, &link);
    char *real = status > 0 && !link ? xrealpath_utf8(abs) : NULL;
#ifdef _WIN32
    for (char *p = real ? real : abs; *p; p++) if (*p == '\\') *p = '/';
#endif
    int ok = 0;
    if ((real || status == 0) && !ci_contains(real ? real : abs, "$recycle.bin")) {
        for (int r = 0; r < g_srv.nscanners && !ok; r++) {
            const Scanner *s = g_srv.scanners[r];
            const char *rel = path_below_root(real ? real : abs,
                                             real ? scan_real_root(s) : scan_abspath(s));
            ok = rel && *rel;
        }
    }
    if (ok && out_real) *out_real = real;
    else free(real);
    free(abs);
    return ok;
}

/* 在已扫描树中按绝对路径定位节点（逐段大小写不敏感下行） */
static int find_node_by_path(const Scanner *s, const char *path, const char *root,
                             int fold_names, int *out_node)
{
    const char *seg = path_below_root(path, root);
    int ok = 0;
    if (seg) {
        int cur = scan_root(s);
        ok = 1;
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
                        if (fold_names && a >= 'A' && a <= 'Z') a += 32;
                        if (fold_names && b >= 'A' && b <= 'Z') b += 32;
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
    return ok;
}

static int find_node_by_abs(const Scanner *s, const char *abs_utf8, int *out_node)
{
#ifdef _WIN32
    char *path = lower_slash(abs_utf8);
    char *root = lower_slash(scan_abspath(s));
    int ok = path && root && find_node_by_path(s, path, root, 1, out_node);
    free(path);
    free(root);
    return ok;
#else
    return find_node_by_path(s, abs_utf8, scan_abspath(s), 0, out_node);
#endif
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

/* /api/list 子项排序：size 降序，并列按收集序（兄弟链表遍历序）升序——与旧插入排序的
 * 稳定序逐字节一致（插入排序只在"严格更小"时右移，等值保持原序）。ord 收集时钉死，
 * qsort 本身不稳定也没关系。为什么是 qsort：单目录 5 万文件（下载夹一类）插入排序是
 * ~12.5 亿次比较的 O(n²)，下钻卡秒级；qsort 同规模 ~85 万次比较。 */
typedef struct { int idx; uint64_t size; int ord; } Kid;
static int cmp_kid(const void *a, const void *b)
{
    const Kid *x = (const Kid *)a, *y = (const Kid *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return x->ord - y->ord;   /* ord 取自数组下标，唯一且数值小，减法无溢出 */
}

/* GET /api/list?path=…：目录下钻——返回某已扫目录的子项（按大小降序，最多 100） */
static void handle_list(xsock c, const char *query)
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
    /* 扫描未就绪时不许进树：分帧推进的扫描线程会无锁扩容/搬移节点数组，读正在长大的树必炸。
     * 锁内查一眼 ready 即把门钉死（ready 之后树稳定；新扫描只可能从本线程发起，不会脚下释放）。 */
    xmutex_lock(&g_srv.lock);
    int tree_ready = !g_srv.scanning && g_srv.nscanners > 0 && !strcmp(g_srv.phase, "ready");
    xmutex_unlock(&g_srv.lock);
    if (!tree_ready) {
        sb_add(&out, "{\"error\":\"scan not ready\"}");
        send_json_sb(c, 409, &out);
        free(pdec);
        return;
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
    Kid *kids = (Kid *)malloc((size_t)(nd->nchild > 0 ? nd->nchild : 1) * sizeof(Kid));
    int nk = 0;
    if (kids)
        for (int ch = nd->first_child; ch >= 0; ch = scan_node(hit, ch)->next_sib) {
            kids[nk].idx = ch;
            kids[nk].size = scan_node(hit, ch)->size;
            kids[nk].ord = nk;
            nk++;
        }
    if (nk > 1) qsort(kids, (size_t)nk, sizeof(Kid), cmp_kid);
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
static void handle_treemap(xsock c, const char *query)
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
    /* 扫描未就绪时不许进树：分帧推进的扫描线程会无锁扩容/搬移节点数组，读正在长大的树必炸。
     * 锁内查一眼 ready 即把门钉死（ready 之后树稳定；新扫描只可能从本线程发起，不会脚下释放）。 */
    xmutex_lock(&g_srv.lock);
    int tree_ready = !g_srv.scanning && g_srv.nscanners > 0 && !strcmp(g_srv.phase, "ready");
    xmutex_unlock(&g_srv.lock);
    if (!tree_ready) {
        sb_add(&out, "{\"error\":\"scan not ready\"}");
        send_json_sb(c, 409, &out);
        free(pdec);
        return;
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
        kids[nk].ord = nk;
        nk++;
    }
    /* size 降序、并列按收集序——与 /api/list 同一 cmp_kid（为什么是 qsort 见其上方注释） */
    if (nk > 1) qsort(kids, (size_t)nk, sizeof(Kid), cmp_kid);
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
/* 循环多跑一轮（attempt == TM_MERGE_TRIES）：次数用尽时，上面刚按最后一次
       * 合并好的 keep 落了一版布局——之前在这里直接 break，最后一次收缩只改了
       * 账面（keep）没落到矩形上，真有字节的块可能画成 0 面积。现在"8 次内收敛"
       * 是余量不是承诺，"用尽也完整可画"才是承诺。 */
      for (int attempt = 0; attempt <= TM_MERGE_TRIES; attempt++) {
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
          if (attempt == TM_MERGE_TRIES) break;   /* 用尽：上面这份布局定稿，够画 */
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

/* 回收站占用：总数（前端卡片）+ 按卷明细（items，验收断言"至少一块盘、字段齐全"）。
 * Windows=每块固定卷一项、POSIX=一项聚合，平台差异都在 xtrash_items 里。 */
static void emit_recycle(SB *out)
{
    XTrashItem it[XMAX_VOLUMES];
    int n = xtrash_items(it, XMAX_VOLUMES);
    uint64_t total = 0, totaln = 0;
    sb_add(out, "{\"items\":[");
    for (int i = 0; i < n; i++) {
        if (i) sb_add(out, ",");
        sb_add(out, "{\"letter\":"); sb_json_str(out, it[i].letter);
        char num[96];
        snprintf(num, sizeof num, ",\"bytes\":%llu,\"count\":%llu}",
                 (unsigned long long)it[i].bytes, (unsigned long long)it[i].count);
        sb_add(out, num);
        total += it[i].bytes;
        totaln += it[i].count;
    }
    char num[96];
    snprintf(num, sizeof num, "],\"total\":%llu,\"total_count\":%llu}",
             (unsigned long long)total, (unsigned long long)totaln);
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
                    /* 先比后建：确定能入堆（堆未满或不小于堆顶）才构建完整路径，
                       免得百万文件每个都 malloc+拼路径再 free；同 size 交给 path 判 */
                    if (t.n < t.cap || nd->size >= t.buf[0].size) {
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
            free(heap);   /* 堆数组本体逐 scanner 归还（path 指针已随 sorted 移交 tf/td，见下方 free） */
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
                      /* 组内路径升序、NULL 沉底。2026-10 前这段是手写插入排序：
                       * 重复组恰恰最容易是大组（一份全盘备份几千份同一文件），
                       * O(组²) 就是 2500 万次 strcmp；qsort 后同一输出。 */
                      qsort(ps, (size_t)refs[k].g->n, sizeof(char *), cmp_ps);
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
    /* 本轮跳过的云/离线文件数：结果可能因此少了它们——报告必须如实留痕 */
    snprintf(num, sizeof num, ",\"dup_offline\":%d", dup_offline_count());
    sb_add(out, num);

    uint64_t rec_bytes = 0, rec_files = 0;
    sb_add(out, ",");
    emit_tiers_locked(out, &rec_bytes, &rec_files);
    snprintf(num, sizeof num, ",\"recycle_seen\":{\"bytes\":%llu,\"files\":%llu}",
             (unsigned long long)rec_bytes, (unsigned long long)rec_files);
    sb_add(out, num);
    /* 总用时含排行、去重和分类报告，与页面等待到 ready 的口径一致。 */
    uint32_t total_ms = (uint32_t)(xtick32_ms() - (uint32_t)g_srv.scan_t0_ms);
    snprintf(num, sizeof num, ",\"scan\":{\"ms\":%u,\"total_ms\":%u}",
             (unsigned)g_srv.scan_ms, (unsigned)total_ms);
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

static void send_resp_ex(xsock c, int code, const char *ctype, const char *body, size_t blen, const char *extra_hdr)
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
    xnet_send(c, hdr, hl);
    size_t off = 0;
    while (off < blen) {
        size_t chunk = blen - off > 0x10000 ? 0x10000 : blen - off;
        int n = xnet_send(c, body + off, chunk);
        if (n <= 0) break;
        off += (size_t)n;
    }
}
static void send_resp(xsock c, int code, const char *ctype, const char *body, size_t blen)
{
    send_resp_ex(c, code, ctype, body, blen, NULL);
}
static void send_json(xsock c, int code, const char *json)
{
    send_resp(c, code, "application/json; charset=utf-8", json, strlen(json));
}
static void send_json_sb(xsock c, int code, SB *sb)
{
    if (!sb->buf) sb_add(sb, "{}");
    send_json(c, code, sb->buf ? sb->buf : "{}");
    free(sb->buf);
    sb->buf = NULL;
}

static void serve_static(xsock c, const char *urlpath, const char *set_cookie)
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
    FILE *f = xfile_fopen(full, "rb");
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
        const char *rel = path_below_root(low, rootlow);
        if (rel && (allow_root || *rel)) ok = 1;
        free(rootlow);
    }
    free(low);
    return ok;
}

typedef struct { int port; const char *root; } ServeArgs;
static void *serve_thread(void *arg)
{
    ServeArgs *a = (ServeArgs *)arg;
    ds_hide_thread_from_debugger();   /* 新线程也对调试器隐身 */
    web_serve(a->port, a->root);
    return NULL;
}

/* 起一个线程跑 web_serve，等它 listen 就绪后把完整地址（含令牌）拷给调用方。
 * 应用窗口宿主用它：UI 线程要留着跑消息循环，服务只能在别的线程上。 */
int web_serve_background(int port, const char *autostart_root, char *out_url, size_t outsz, int wait_ms)
{
    static ServeArgs args;
    args.port = port;
    args.root = autostart_root;
    g_endpoint[0] = 0;
    g_ready_ev = xevent_create();
    if (!g_ready_ev) return 1;
    XThread *t = xthread_create(serve_thread, &args);
    if (!t) return 1;
    g_serve_th = t;   /* 不关：窗口关闭时要 join 它（它会在 cleanup 里等删除线程跑完） */
    if (!xevent_wait(g_ready_ev, wait_ms) || !g_endpoint[0]) return 1;
    if (out_url && outsz) snprintf(out_url, outsz, "%s", g_endpoint);
    return 0;
}

/* ---------- 停机接口（应用窗口宿主 appwin.c 用） ---------- */
/* 置停止要求并让服务循环尽快退出：扫描/去重看到 stop_req 立刻收手，服务循环看到
 * bye_requested 就走 cleanup——cleanup 里先等线程（删除最多给 60 秒跑完）再释放结果。
 * 不阻塞：等待发生在服务线程自己的 cleanup 里，UI 线程只设标志。 */
void web_shutdown_begin(void)
{
    xatomic_store32(&g_srv.stop_req, 1);
    xatomic_store32(&g_srv.bye_requested, 1);
}

/* 等服务线程（连同它收尾的后台作业）结束。窗口已销毁后再调，最长等 wait_ms。
 * 返回 1=已结束（或本来就没起后台服务）；0=超时还没停。 */
int web_shutdown_join(unsigned wait_ms)
{
    if (!g_serve_th) return 1;
    return xthread_wait(&g_serve_th, wait_ms);   /* 超时保留槽位：进程通常随即退出 */
}

/* 还有删除/选目录作业在跑吗（含被看门狗强拆但线程还挂着的）。关窗前用它决定
 * 要不要问用户一句"现在退出会打断删除"。 */
int web_job_busy(void)
{
    return xatomic_load32(&g_tj.busy) ||
           xatomic_load32(&g_trash_alive) ||
           xatomic_load32(&g_pj.busy);
}

/* ---------- 主入口 ---------- */
int web_serve(int port, const char *autostart_root_utf8)
{
    xconsole_utf8();   /* 控制台按 UTF-8 显示（SERVE 行的中文路径不再乱码）；POSIX no-op */
    ds_hide_thread_from_debugger();   /* 主线程对调试器隐身 */
    xconsole_title("cmchen Sonar");
    /* 反调试闸门：界面代码在内存里以明文存在，被调试就等于把明文递到别人手上。
     * 宁可不开，也不在调试器下解密（webcrypt 每次解密前还会再查一次）。 */
    if (ds_debugger_present()) {
        printf("SERVE_FAIL 检测到调试器或逆向工具在运行：为保护界面代码，程序拒绝启动。\n");
        printf("           （若确属误判，设环境变量 DS_NO_TOOL_SCAN=1 再启动）\n");
        fflush(stdout);
        return 2;
    }
    if (xnet_init() != 0) { printf("SERVE_FAIL netinit\n"); return 1; }   /* winsock / SIGPIPE 忽略 */
    xmutex_init(&g_srv.lock);
    snprintf(g_srv.phase, sizeof g_srv.phase, "idle");
    /* 也可能是"应用窗口那条路失败后回退过来的第二次启动"：把停机/上一轮作业的痕迹清干净 */
    xatomic_store32(&g_srv.stop_req, 0);
    xatomic_store32(&g_srv.bye_requested, 0);
    g_tj.code = -1;   /* 还没跑过任何删除作业（0 恰好是 "ok"，不拦会把"没发生过"报成成功） */
    if (!token_generate()) {
        printf("SERVE_FAIL 安全随机源不可用：拒绝以可预测令牌启动\n");
        return 2;
    }
    { const char *d = getenv("DS_WEB_DEV"); g_srv.web_dev = (d && d[0] == '1') ? 1 : 0; }

    /* webroot：exe 目录/web、exe 目录/../web、CWD/web 依次找 */
    {
        char cands[3][1024];
        int ncand = 0;
        char *exedir = xpath_self_dir();   /* 可执行文件所在目录（平台原生写法） */
        if (exedir) {
            snprintf(cands[ncand++], 1024, "%s/web", exedir);
            snprintf(cands[ncand++], 1024, "%s/../web", exedir);
            free(exedir);
        }
        snprintf(cands[ncand++], 1024, "web");
        for (int i = 0; i < ncand; i++) {
            char *canon = abs_path(cands[i]);
            if (!canon) continue;
            int isdir = 0;
            xstat(canon, NULL, &isdir, NULL);
            if (isdir) {
                snprintf(g_srv.webroot, sizeof g_srv.webroot, "%s", canon);
                free(canon);
                break;
            }
            free(canon);
        }
        if (!g_srv.webroot[0]) snprintf(g_srv.webroot, sizeof g_srv.webroot, "web");
    }

    xsock ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == XSOCK_INVALID) { printf("SERVE_FAIL socket\n"); return 1; }
    int reuse = 1;   /* POSIX 的 SO_REUSEADDR 吃 int；Windows 的 BOOL 本来也是 int */
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof reuse);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* 只绑本机回环 */
    addr.sin_port = htons((unsigned short)port);
    if (bind(ls, (struct sockaddr *)&addr, sizeof addr) != 0) { printf("SERVE_FAIL bind port=%d\n", port); return 1; }
    struct sockaddr_in got;
#ifdef _WIN32
    int glen = sizeof got;          /* winsock 的第三参是 int* */
#else
    socklen_t glen = sizeof got;    /* POSIX 是 socklen_t*（无符号），写 int 会 -Wpointer-sign */
#endif
    getsockname(ls, (struct sockaddr *)&got, &glen);
    int real_port = ntohs(got.sin_port);
    if (listen(ls, 8) != 0) { printf("SERVE_FAIL listen\n"); return 1; }
    /* 令牌打印默认隐藏：只有测试/排障显式设 DS_SERVE_PRINT_TOKEN=1 才输出可拼 URL 的原文。
     * 普通用户的黑窗/日志里不再留下有效凭据（抬同机读者的成本）。 */
    const char *showtok = getenv("DS_SERVE_PRINT_TOKEN");
    if (showtok && showtok[0] == '1')
        printf("SERVE http://127.0.0.1:%d/?t=%s webroot=%s\n", real_port, g_token_raw, g_srv.webroot);
    else
        printf("SERVE http://127.0.0.1:%d/ webroot=%s (token hidden; DS_SERVE_PRINT_TOKEN=1 to show)\n",
               real_port, g_srv.webroot);
    fflush(stdout);
    /* 应用窗口那条路要拿真实端口：把完整地址交出去并放行等待者 */
    snprintf(g_endpoint, sizeof g_endpoint, "http://127.0.0.1:%d/?t=%s", real_port, g_token_raw);
    if (g_ready_ev) {
        xevent_set(g_ready_ev);
        /* 后台（应用窗口）模式：把地址交给宿主；导航完成后由 appwin 调
         * web_clear_launch_secrets() 擦掉启动期明文。 */
    } else {
        /* 前台 CLI 模式：打印/拉起浏览器后没人再来拿地址——明文即刻擦掉 */
        if (!getenv("DS_NO_OPEN")) {
            char url[192];
            snprintf(url, sizeof url, "http://127.0.0.1:%d/?t=%s", real_port, g_token_raw);
            xlaunch_url(url);
            xsecure_zero(url, sizeof url);
        }
        web_clear_launch_secrets();
    }
    if (autostart_root_utf8 && autostart_root_utf8[0]) start_scan("custom", autostart_root_utf8, 0, 0);   /* 启动即扫：不带缓存勾选 */

    HttpRead requests[REQUEST_SLOTS];
    for (size_t i = 0; i < REQUEST_SLOTS; i++) {
        requests[i].sock = XSOCK_INVALID;
        requests[i].body = NULL;
    }
    for (;;) {
        /* 告别信 / 心跳超时 → 页面已关闭：自动清理本次运行并退出 */
        if (xatomic_load32(&g_srv.bye_requested) == 1) {
            status_set("idle", NULL);
            cleanup_run_state();
            puts("CLEANUP page closed, cleaned and exited"); fflush(stdout);
            break;
        }
        {
            time_t ls = (time_t)xatomic_load32(&g_srv.last_seen);
            if (ls != 0 && time(NULL) - ls > 60) { /* 心跳消失 60 秒=页面已关闭 */
                /* 忙时不自杀（P0-6）：扫描/去重/删除作业没收尾就退出，会把进行中的
                 * 活儿连同页面一起带走；最小化窗口的定时器节流（隐藏页 5 分钟后降到
                 * 1 次/分）恰好能踩到 60 秒线——"程序自己退出了"就是这么来的。
                 * 忙时跳过，等活儿干完回到空闲，下一轮循环再送走真正的孤儿服务。 */
                if (!xatomic_load32(&g_srv.scanning) && !web_job_busy()) {
                    status_set("idle", NULL);
                    cleanup_run_state();
                    puts("CLEANUP heartbeat lost, cleaned and exited"); fflush(stdout);
                    break;
                }
            }
        }

        unsigned char ready[REQUEST_SLOTS + 1];
        xsock sockets[REQUEST_SLOTS + 1];
        uint64_t now = xtick_ms();
        HttpRead *done = NULL, *slot = NULL;
        sockets[0] = ls;
        for (size_t i = 0; i < REQUEST_SLOTS; i++) {
            HttpRead *r = &requests[i];
            if (r->sock != XSOCK_INVALID && now - r->started >= REQUEST_DEADLINE_MS)
                request_close(r);
            if (r->sock != XSOCK_INVALID && r->status && !done) done = r;
            sockets[i + 1] = r->sock;
        }
        if (!done && xnet_read_ready(sockets, ready, REQUEST_SLOTS + 1, 300)) {
            HttpRead *oldest = NULL;
            for (size_t i = 0; i < REQUEST_SLOTS; i++) {
                HttpRead *r = &requests[i];
                if (r->sock == XSOCK_INVALID) {
                    if (!slot) slot = r;
                    continue;
                }
                if (ready[i + 1]) r->status = request_read(r);
                if (r->status) {
                    if (!done) done = r;
                } else if (!oldest || r->started < oldest->started) {
                    oldest = r;
                }
            }
            if (ready[0] && (slot || oldest)) {
                xsock client = accept(ls, NULL, NULL);
                if (client != XSOCK_INVALID) {
                    if (!slot) { slot = oldest; request_close(slot); }
                    slot->sock = client;
                    slot->started = xtick_ms();
                    slot->header_used = slot->length = slot->used = 0;
                    slot->status = 0;
                    xnet_set_io_timeout(client, 30);
                }
            }
        }
        if (!done) continue;

        xsock cs = done->sock;
        char *hdr = done->header;
        char *body = done->body;
        int okreq = done->status == 1 ? 0 : -1;
        done->sock = XSOCK_INVALID;
        done->body = NULL;
        if (okreq == 0) {
            /* 读阶段把超时压到"剩余期限"了；接下来是发响应（SO_SNDTIMEO 同一个值），
             * 恢复常值，别让一份大报告在期限尾巴上被几毫秒的超时连坐。 */
            xnet_set_io_timeout(cs, 30000);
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
                    xsock_close(cs);
                    continue;
                }
                /* 闸门二：全部请求（含静态资源）必须带 token —— 没有令牌连 app.js/style.css 都拿不到，
                 * 别人无法通过网页链接白拿界面代码 */
                if (!token_ok(hdr, query, is_get ? path : NULL)) {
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
                    xsock_close(cs);
                    continue;
                }

                if ((is_post || (is_get && !strcmp(path, "/api/open"))) &&
                    !local_action_ok(hdr, (unsigned)real_port)) {
                    send_json(cs, 403, "{\"error\":\"request origin not allowed\"}");
                    free(body);
                    xsock_close(cs);
                    continue;
                }

                if (!strcmp(path, "/api/disks") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    emit_disks(&out);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/ping") && is_get) {
                    xatomic_store32(&g_srv.last_seen, (int32_t)time(NULL));
                    send_json(cs, 200, "{\"ok\":1}");
                } else if (!strcmp(path, "/api/bye") && is_post) {
                    xatomic_store32(&g_srv.bye_requested, 1); /* 告别信：本次循环结束就清理退出 */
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
                    int dup_cache = json_get_bool(body, "dupCache", 0);
                    int rc = start_scan(mode ? mode : "", root, skip_dup, dup_cache);
                    if (rc == 202) {
                        /* 把代号交回页面：从第一拍轮询起就能对上账（旧轮次的迟到响应
                         * 带旧代号，前端据此丢弃）。服务是本线程串行的，读到的就是这个
                         * 刚启动的轮次。 */
                        char rj[64];
                        xmutex_lock(&g_srv.lock);
                        unsigned gen = (unsigned)g_srv.scan_gen;
                        xmutex_unlock(&g_srv.lock);
                        snprintf(rj, sizeof rj, "{\"started\":1,\"scan\":%u}", gen);
                        send_json(cs, 202, rj);
                    } else if (rc == 409) send_json(cs, 409, "{\"error\":\"scan already running\"}");
                    else if (rc == 423) send_json(cs, 423, "{\"error\":\"删除作业还在进行中，等它完成再扫描\"}");
                    else send_json(cs, rc, "{\"error\":\"bad request\"}");
                    free(mode); free(root);
                } else if (!strcmp(path, "/api/scan/stop") && is_post) {
                    /* 停止扫描：置停止要求，线程在帧间/桶间看到就干净收手并把状态回 idle。
                     * 页面继续轮 /api/status，phase 变 idle 即确认停止完成。 */
                    if (xatomic_load32(&g_srv.scanning) == 0) {
                        send_json(cs, 409, "{\"error\":\"no scan running\"}");
                    } else {
                        xatomic_store32(&g_srv.stop_req, 1);
                        send_json(cs, 200, "{\"stopping\":1}");
                    }
                } else if (!strcmp(path, "/api/status") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    char num[256];
                    xmutex_lock(&g_srv.lock);
                    sb_add(&out, "{\"phase\":"); sb_json_str(&out, g_srv.phase);
                    sb_add(&out, ",\"mode\":"); sb_json_str(&out, g_srv.mode);
                    snprintf(num, sizeof num, ",\"scan\":%u", (unsigned)g_srv.scan_gen);
                    sb_add(&out, num);
                    snprintf(num, sizeof num, ",\"files\":%llu,\"bytes\":%llu,\"roots_done\":%d,\"roots_total\":%d,",
                             (unsigned long long)g_srv.files, (unsigned long long)g_srv.bytes,
                             g_srv.roots_done, g_srv.roots_total);
                    sb_add(&out, num);
                    sb_add(&out, "\"cur\":"); sb_json_str(&out, g_srv.cur);
                    snprintf(num, sizeof num, ",\"bytes_total\":%llu", (unsigned long long)g_srv.bytes_total);
                    sb_add(&out, num);
                    /* 云/离线文件跳过数：去重阶段冻结字节、这头却在动——界面拿它证明"没卡死" */
                    snprintf(num, sizeof num, ",\"dup_offline\":%d", dup_offline_count());
                    sb_add(&out, num);
                    /* 去重整体进度（整机文件计数）：初筛 X/Y → 校验 A/B。界面据此画进度，
                     * 不再是"第几块盘"的跳格进度（用户反馈：进度条要按整体算）。 */
                    {
                        uint32_t c1d = 0, c1t = 0, c2d = 0, c2t = 0;
                        int pstage = 0;
                        dup_progress_get(&c1d, &c1t, &c2d, &c2t, &pstage);
                        snprintf(num, sizeof num,
                                 ",\"dup_stage\":%d,\"dup_c1\":%u,\"dup_c1_done\":%u,\"dup_c2\":%u,\"dup_c2_done\":%u",
                                 pstage, c1t, c1d, c2t, c2d);
                        sb_add(&out, num);
                    }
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
                    xmutex_unlock(&g_srv.lock);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/report") && is_get) {
                    /* 吐预构建缓存快照：不再请求时现算（大扫描上曾持锁数百毫秒） */
                    char *snap = NULL;
                    xmutex_lock(&g_srv.lock);
                    if (!g_srv.scanning && !strcmp(g_srv.phase, "ready") && g_srv.report_cache)
                        snap = strdup(g_srv.report_cache);
                    xmutex_unlock(&g_srv.lock);
                    if (snap) { send_json(cs, 200, snap); free(snap); }
                    else send_json(cs, 409, "{\"error\":\"not ready\"}");
                } else if (!strcmp(path, "/api/list") && is_get) {
                    handle_list(cs, query);
                } else if (!strcmp(path, "/api/treemap") && is_get) {
                    handle_treemap(cs, query);
                } else if (!strcmp(path, "/api/recycle") && is_get) {
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    emit_recycle(&out);
                    send_json_sb(cs, 200, &out);
                } else if (!strcmp(path, "/api/recycle/open") && is_post) {
                    if (xtrash_open_bin()) send_json(cs, 200, "{\"ok\":1}");
                    else send_json(cs, 500, "{\"error\":\"open failed\"}");
                } else if (!strcmp(path, "/api/trash") && is_post) {
                    /* 删除结果带 code：前端据此分流——gone 走"这条已经不用删了"的温和提示，
                     * busy/norecycle/toolong 各有自己的处置建议，不再一律弹"失败了" */
                    char *pathj = json_get_string(body, "path");
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pathj || !pathj[0]) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"没指定要删的路径\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strlen(pathj) >= sizeof g_tj.path - 1) {
                        /* 校验与执行必须看同一条路径：超过作业缓冲长度的路径直接拒绝，
                         * 不给"校验用完整串、执行用截断串"留错位空间 */
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"路径过长，超出处理上限\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"code\":\"noready\",\"error\":\"还没有完成的扫描结果，先扫一次再删\"}");
                        send_json_sb(cs, 409, &out);
                    } else if (!delete_gate_ok(pathj, NULL)) {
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
                    } else if (strlen(pathj) >= sizeof g_tj.path - 1) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"路径过长，超出处理上限\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"code\":\"noready\",\"error\":\"先扫一次再清理\"}");
                        send_json_sb(cs, 409, &out);
                    } else if (!delete_gate_ok(pathj, NULL)) {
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
                     * 授权走 delete_gate_ok（真实路径解析 + 扫描根内），绿灯判定走
                     * purge_green_check（扫描树 + 规则层出身闸）——前端藏按钮只是礼貌，
                     * 真正的闸门必须在这儿，否则任何拿到令牌的人都能提一个任意路径来永久删。 */
                    char *pathj = json_get_string(body, "path");
                    char *realp = NULL;
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pathj || !pathj[0]) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"没指定路径\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strlen(pathj) >= sizeof g_tj.path - 1) {
                        sb_add(&out, "{\"code\":\"badpath\",\"error\":\"路径过长，超出处理上限\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
                        sb_add(&out, "{\"code\":\"noready\",\"error\":\"先扫一次再删\"}");
                        send_json_sb(cs, 409, &out);
                    } else if (!delete_gate_ok(pathj, &realp)) {
                        sb_add(&out, "{\"code\":\"outside\",\"error\":\"这个路径不在本次扫描范围内\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (ci_contains(pathj, "$recycle.bin")) {
                        sb_add(&out, "{\"code\":\"inrecycle\",\"error\":\"这是回收站里的内容，不能在页面里再删一次\"}");
                        send_json_sb(cs, 400, &out);
                        free(realp);
                    } else if (realp && !purge_green_check(realp)) {
                        /* 白名单在服务端算（扫描树 + 规则层出身闸，P1-5）——前端藏按钮只是礼貌，
                         * 真正的闸门必须在这儿，否则任何拿到令牌的人都能提一个任意路径来永久删。 */
                        sb_add(&out, "{\"code\":\"notgreen\",\"error\":\"只有绿灯（可再生的缓存/临时文件）才开放永久删除；这一项不属于绿灯，请走「移到回收站」。\"}");
                        send_json_sb(cs, 403, &out);
                        free(realp);
                    } else if (!trash_submit(2, pathj)) {
                        sb_add(&out, "{\"code\":\"busy_job\",\"error\":\"上一条删除还在进行中，等它跑完再试\"}");
                        send_json_sb(cs, 409, &out);
                        free(realp);
                    } else {
                        sb_add(&out, "{\"started\":1}");
                        send_json_sb(cs, 202, &out);
                        free(realp);
                    }
                    free(pathj);
                } else if (!strcmp(path, "/api/pick-folder") && is_post) {
                    /* 弹 Windows 原生"选择文件夹"窗口（本机进程才能做：浏览器拿不到绝对路径） */
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (xatomic_cas32(&g_pj.busy, 0, 1) != 0) {
                        sb_add(&out, "{\"busy\":1,\"error\":\"已经有一个选择窗口开着了，先在那个窗口里选完或取消\"}");
                        send_json_sb(cs, 409, &out);
                    } else {
                        char *startj = json_get_string(body, "start");
                        xmutex_lock(&g_srv.lock);
                        g_pj.gen++;
                        snprintf(g_pj.start, sizeof g_pj.start, "%s", startj ? startj : "");
                        free(g_pj.path);
                        g_pj.path = NULL;
                        g_pj.result = 0;
                        g_pj.msg[0] = 0;
                        xmutex_unlock(&g_srv.lock);
                        xatomic_store32(&g_pj.started_ms, (int32_t)xtick32_ms());
                        free(startj);
                        XThread *t = xthread_create(pick_thread, NULL);
                        if (!t) {
                            xatomic_store32(&g_pj.busy, 0);
                            sb_add(&out, "{\"error\":\"开不了选择窗口\"}");
                            send_json_sb(cs, 500, &out);
                        } else {
                            slot_put(&g_pick_th, t);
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
                    char *real = NULL;
                    SB out; out.buf = NULL; out.len = out.cap = 0;
                    if (!pdec || !pdec[0]) {
                        sb_add(&out, "{\"error\":\"missing path\"}");
                        send_json_sb(cs, 400, &out);
                    } else if (strcmp(g_srv.phase, "ready") != 0 || !delete_gate_ok(pdec, &real) || !real) {
                        sb_add(&out, "{\"error\":\"path not allowed\"}");
                        send_json_sb(cs, 400, &out);
                    } else {
                        /* 目录直接打开；文件在管理器里定位选中（平台语义在 xlaunch_path 里） */
                        if (xlaunch_path(real)) { sb_add(&out, "{\"ok\":1}"); send_json_sb(cs, 200, &out); }
                        else { sb_add(&out, "{\"error\":\"open failed\"}"); send_json_sb(cs, 500, &out); }
                    }
                    free(pdec);
                    free(real);
                } else if (is_get) {
                    char cookie_hdr[160];
                    cookie_hdr[0] = 0;
                    if (!strcmp(path, "/") && g_token_set)
                        snprintf(cookie_hdr, sizeof cookie_hdr,
                                 "Set-Cookie: ds_token=%s; Path=/; HttpOnly; SameSite=Strict\r\n", g_token_hash_hex);
                    serve_static(cs, path, cookie_hdr);
                } else {
                    send_json(cs, 405, "{\"error\":\"method not allowed\"}");
                }
            } else send_json(cs, 400, "{\"error\":\"bad request line\"}");
        } else {
            send_json(cs, 400, "{\"error\":\"bad request\"}");
        }
        free(body);
        xsock_close(cs);
    }
    for (size_t i = 0; i < REQUEST_SLOTS; i++) request_close(&requests[i]);
    xsock_close(ls);
    return 0;
}

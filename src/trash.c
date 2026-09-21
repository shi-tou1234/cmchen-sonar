/* 回收站删除的唯一入口：全工程只有这里碰删除语义，且**永远只进回收站**。
 *
 * 这个文件是三平台共用的"流水线"，具体怎么"移进回收站"由 plat_recycle 负责：
 *   1 规整路径（去尾部分隔符 / 分隔符统一 / 绝对化）
 *   2 查存在性 —— 260 字符以上的长路径也不会假报"找不到"（Windows 走 \\?\ 前缀）
 *   3 预检该卷回收站是否可用（不可用就拒绝，绝不退化成永久删除）
 *   4 首次尝试（Windows: shell 的 FO_DELETE + FOF_ALLOWUNDO；POSIX: freedesktop Trash 规范）
 *   5 失败 → 递归清只读属性 + 等 250ms（杀软扫描、刚关闭的句柄都是瞬时占用）→ 再试
 *   6 仍失败 → 把系统错误码翻译成人话返回（含"被谁占用"这类可操作提示）
 *   7 成功也要复核：系统可能"报成功却留了尾巴"（里面有文件被占用时只删掉一部分）
 *
 * 把流水线抽到共用文件而不是各写一份，是因为"删不掉时的六类诊断"是这个项目最受好评的一块，
 * 分成两份实现就必然会慢慢走样。平台差异被压缩成两个窄接口：plat_recycle 与
 * plat_recycle_classify。
 */
#include "trash.h"
#include "plat.h"
#include "pathutil.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void set_msg(char *msg, size_t n, const char *text)
{
    if (msg && n) snprintf(msg, n, "%s", text);
}

/* 递归清只读属性（只读文件是删不掉的头号原因）。
 * 预算卡两道：条数 + 墙钟。这段是"抢救"不是"扫描"，绝不能为了它让用户等在那儿——
 * HTTP 是单线程的，这里多花几秒，页面上的进度、心跳、其它按钮就全部堵住，
 * 表现就是"点了删除之后整个页面像死了一样"。 */
#define RO_ITEM_BUDGET  4000
#define RO_WALL_BUDGET  1200   /* 毫秒 */

static void clear_readonly_walk(const char *full, int depth, long *budget, uint64_t deadline)
{
    if (depth > 64 || *budget <= 0 || plat_now_ms() > deadline) return;
    uint64_t sz = 0;
    int is_dir = 0;
    if (!plat_stat(full, &sz, &is_dir, NULL)) return;
    plat_clear_readonly(full);
    if (!is_dir) return;
    PlatDir *d = plat_dir_open(full);
    if (!d) return;
    PlatEntry e;
    while (plat_dir_next(d, &e)) {
        if (--(*budget) <= 0) { free(e.name); break; }
        if (!e.is_reparse) {
            char *child = path_join(full, e.name);
            if (child) {
                clear_readonly_walk(child, depth + 1, budget, deadline);
                free(child);
            }
        }
        free(e.name);
    }
    plat_dir_close(d);
}

int ds_trash_ex(const char *path_utf8, char *msg, size_t msgsz)
{
    set_msg(msg, msgsz, "");
    if (!path_utf8 || !path_utf8[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }

    char *full = plat_abs_path(path_utf8);
    if (!full) { set_msg(msg, msgsz, "路径写法不合法（含非法字符或无法解析）。"); return DS_TRASH_BADPATH; }

    if (plat_path_is_root(full)) {   /* "删掉整个 D 盘 / 整个 /" 不该由清理工具做 */
        free(full);
        set_msg(msg, msgsz, "不能把整个盘（或根目录）移进回收站，请挑里面的具体文件夹或文件。");
        return DS_TRASH_BADPATH;
    }

    if (!plat_exists(full)) {
        free(full);
        set_msg(msg, msgsz, "它已经不在了（可能刚被删过，或已被移走）。");
        return DS_TRASH_GONE;        /* 对用户是"这条不用再删了"，不是错误 */
    }

    char why[400];
    why[0] = 0;
    if (!plat_path_recyclable(full, why, sizeof why)) {
        free(full);
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }

    size_t fl = strlen(full);
    int limit = plat_recycle_path_limit();
    if (limit > 0 && fl >= (size_t)limit) {
        free(full);
        set_msg(msg, msgsz,
                "路径太长（超过系统回收站接口的上限），处理不了。可以在「打开位置」里手动把最深的几层分批移进回收站。");
        return DS_TRASH_TOOLONG;
    }

    unsigned long rc = 0, le = 0;
    int aborted = 0;
    int reported_ok = plat_recycle(full, &rc, &le, &aborted);
    if (reported_ok && !plat_exists(full)) { free(full); return DS_TRASH_OK; }

    /* 只读是删不掉的头号原因，清掉再来一次；预算给得很紧，超过就带着现状往下走 */
    long budget = RO_ITEM_BUDGET;
    clear_readonly_walk(full, 0, &budget, plat_now_ms() + RO_WALL_BUDGET);
    plat_sleep_ms(250);              /* 瞬时占用（刚关掉的句柄、杀软扫描）等一拍往往就放开 */
    unsigned long rc2 = 0, le2 = 0;
    int aborted2 = 0;
    reported_ok = plat_recycle(full, &rc2, &le2, &aborted2);
    /* 关键复核：系统可能"报成功却留了尾巴"。不复核就会变成"页面说删好了、重扫它还在"——
     * 最伤信任的一种表现，所以宁可多说一句。 */
    if (!plat_exists(full)) { free(full); return DS_TRASH_OK; }
    if (reported_ok) {
        free(full);
        set_msg(msg, msgsz, "只删掉了一部分：这个文件夹里有文件正被别的程序占用。关掉相关程序（浏览器 / 编辑器）后再点一次即可。");
        return DS_TRASH_PARTIAL;
    }

    char detail[400] = "";
    int code = plat_recycle_classify(rc2 ? rc2 : rc, le2 ? le2 : le, detail, sizeof detail);
    set_msg(msg, msgsz, detail);
    free(full);
    return code;
}

int ds_trash_path(const char *path_utf8)
{
    return ds_trash_ex(path_utf8, NULL, 0);
}

/* ---------- 只清"没被占用"的文件 ----------
 * 场景：系统临时目录这种地方，整体删永远失败（总有几个文件被占着）。
 * 做法：递归扫一遍，挑出最大的 IDLE_MAX_FILES 个文件，从大到小逐个试着移进回收站；
 *       谁的删除失败（被占用）就跳过谁，不影响其余文件。全程仍然只进回收站。 */
#define IDLE_MAX_FILES 400      /* 单次最多处理多少个文件 */
#define IDLE_MAX_SCAN 40000     /* 扫描上限，防超大目录把时间耗光 */
#define IDLE_BUDGET_MS 9000     /* 墙钟预算：到点就收手，把结果如实报回去 */

typedef struct { char *path; uint64_t size; } IdleEnt;
typedef struct { IdleEnt *v; int n, cap; long scanned; } IdleList;

static void idle_push(IdleList *l, const char *full, uint64_t size)
{
    if (l->n >= IDLE_MAX_FILES && size <= l->v[l->n - 1].size) return; /* 满了且比最小的小 → 丢 */
    char *u = (char *)malloc(strlen(full) + 1);
    if (!u) return;
    strcpy(u, full);
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        IdleEnt *nv = (IdleEnt *)realloc(l->v, (size_t)nc * sizeof(IdleEnt));
        if (!nv) { free(u); return; }
        l->v = nv; l->cap = nc;
    }
    l->v[l->n].path = u;
    l->v[l->n].size = size;
    l->n++;
}

static int idle_cmp(const void *a, const void *b)
{
    const IdleEnt *x = (const IdleEnt *)a, *y = (const IdleEnt *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return strcmp(x->path, y->path);
}

/* 递归收集文件（不收集目录；目录先留着，免得把还在用的东西一起端了） */
static void idle_walk(const char *dir, IdleList *l, int depth, uint64_t deadline)
{
    if (depth > 32 || l->scanned >= IDLE_MAX_SCAN || plat_now_ms() > deadline) return;
    PlatDir *d = plat_dir_open(dir);
    if (!d) return;
    PlatEntry e;
    while (plat_dir_next(d, &e)) {
        if (plat_now_ms() > deadline) { free(e.name); break; }
        if (!e.is_reparse) {
            char *child = path_join(dir, e.name);
            if (child) {
                if (e.is_dir) {
                    idle_walk(child, l, depth + 1, deadline);
                } else {
                    l->scanned++;
                    idle_push(l, child, e.size);
                }
                free(child);
            }
        }
        free(e.name);
    }
    plat_dir_close(d);
}

int ds_trash_idle(const char *dir_utf8, uint64_t *moved, uint64_t *bytes,
                  uint64_t *skipped, char *msg, size_t msgsz)
{
    if (moved) *moved = 0;
    if (bytes) *bytes = 0;
    if (skipped) *skipped = 0;
    set_msg(msg, msgsz, "");
    IdleList l;
    memset(&l, 0, sizeof l);
    char *full = plat_abs_path(dir_utf8);
    if (!full) { set_msg(msg, msgsz, "路径不合法。"); return DS_TRASH_BADPATH; }
    if (!plat_exists(full)) {
        free(full);
        set_msg(msg, msgsz, "它已经不在了。");
        return DS_TRASH_GONE;
    }
    char why[400]; why[0] = 0;
    if (!plat_path_recyclable(full, why, sizeof why)) {
        free(full);
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }
    uint64_t deadline = plat_now_ms() + IDLE_BUDGET_MS;
    idle_walk(full, &l, 0, deadline);
    free(full);

    if (l.n > 1) qsort(l.v, (size_t)l.n, sizeof(IdleEnt), idle_cmp);
    int take = l.n < IDLE_MAX_FILES ? l.n : IDLE_MAX_FILES;
    uint64_t mv = 0, by = 0, sk = 0;
    for (int i = 0; i < take; i++) {
        if (plat_now_ms() > deadline) { sk += (uint64_t)(take - i); break; }
        plat_clear_readonly(l.v[i].path);
        unsigned long rc = 0, le = 0;
        int aborted = 0;
        int ok = plat_recycle(l.v[i].path, &rc, &le, &aborted) && !plat_exists(l.v[i].path);
        if (ok) { mv++; by += l.v[i].size; }
        else sk++;
    }
    for (int i = 0; i < l.n; i++) free(l.v[i].path);
    free(l.v);
    if (moved) *moved = mv;
    if (bytes) *bytes = by;
    if (skipped) *skipped = sk;
    if (mv == 0) {
        set_msg(msg, msgsz, "里面每个文件都正被程序占用着，一个都没能挪走。等那些程序关掉后再试。");
        return DS_TRASH_BUSY;
    }
    return DS_TRASH_OK;
}

/* ---------- 到底是谁占着它？（只查不杀） ----------
 * 目标：把"文件被别的程序占用"升级成"是 Chrome 占着它"——用户才知道该关哪个。
 * 平台实现见 plat_file_holders：Windows 走 Restart Manager，POSIX 走 lsof。
 * 两边都**只查**，绝不结束任何进程。 */
int ds_trash_holders(const char *path_utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    if (!path_utf8 || !path_utf8[0] || !out || outsz < 4) return 0;
    char *full = plat_abs_path(path_utf8);
    const char *use = full ? full : path_utf8;
    int n = plat_file_holders(use, out, outsz);
    free(full);
    return n;
}

const char *ds_trash_code_name(int code)
{
    switch (code) {
        case DS_TRASH_OK: return "ok";
        case DS_TRASH_GONE: return "gone";
        case DS_TRASH_BADPATH: return "badpath";
        case DS_TRASH_TOOLONG: return "toolong";
        case DS_TRASH_BUSY: return "busy";
        case DS_TRASH_NORECYCLE: return "norecycle";
        case DS_TRASH_PARTIAL: return "partial";
        default: return "fail";
    }
}

/* trash_posix —— macOS / Linux 的"移进回收站"实现。
 *
 * 语义与 Windows 版逐条对齐（trash.h 的返回码体系不变，前端话术不用分平台）：
 *   · macOS：$HOME/.Trash（Finder 的回收站；重名自动加 " (n)"）。
 *   · Linux：XDG Trash 规范 —— $HOME/.local/share/Trash/{files,info}，
 *     每挪一个文件在 info/ 写一份 .trashinfo（Path + DeletionDate，尽力而为）。
 *   · 跨设备（EXDEV，比如 / 与 /data 不同分区）：rename 会失败 → 拷贝 + 移除原件，
 *     这是"移动"的 POSIX 常规做法；原件移不干净就如实报 FAIL，绝不谎报成功。
 *   · 红线不变：任何失败都不退化成"直接删掉"。物理删除原语（xunlink/xrmdir）在本文件
 *     的调用点被 run_tests 红线断言显式放行——它们只用于"原件离开原位"这一步。 */
#include "trash.h"
#include "fsutil.h"
#include "xplat.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>

#define IDLE_MAX_FILES 400      /* 单次最多处理多少个文件（与 Windows 版同参） */
#define IDLE_MAX_SCAN 40000     /* 扫描上限，防超大目录把时间耗光 */
#define IDLE_BUDGET_MS 9000     /* 墙钟预算：到点就收手，把结果如实报回去 */

static void set_msg(char *msg, size_t n, const char *text)
{
    if (msg && n) snprintf(msg, n, "%s", text);
}

/* ---------- 回收站目录 ---------- */

static int home_dir(char *out, size_t n)
{
    const char *h = getenv("HOME");
    if (!h || !h[0]) return 0;
    snprintf(out, n, "%s", h);
    return 1;
}

/* files 根：mac=~/​.Trash；linux=~/.local/share/Trash/files。
 * 建不出来 → 无回收站（NORECYCLE），绝不退化成直接删。 */
static int trash_files_dir(char *out, size_t n, char *why, size_t whyn)
{
    char home[600];
    if (!home_dir(home, sizeof home)) {
        set_msg(why, whyn, "找不到家目录（HOME 没设置），没有可用的回收站——本程序不提供直接删除。");
        return 0;
    }
#ifdef __APPLE__
    snprintf(out, n, "%s/.Trash", home);
#else
    snprintf(out, n, "%s/.local/share/Trash/files", home);
#endif
    if (!xmkdir_p(out)) {
        set_msg(why, whyn, "回收站目录建不出来（家目录只读或权限不够）——本程序不提供直接删除。");
        return 0;
    }
    return 1;
}

/* ---------- 移动 ---------- */

static int copy_tree(const char *src, const char *dst, int depth);

/* 给目标起不撞名的名字：name、name (2)、name (3)… */
static int unique_dest(const char *dir, const char *base, char *out, size_t outsz)
{
    snprintf(out, outsz, "%s/%s", dir, base);
    if (!xstat(out, NULL, NULL, NULL)) return 1;
    for (int i = 2; i < 1000; i++) {
        snprintf(out, outsz, "%s/%s (%d)", dir, base, i);
        if (!xstat(out, NULL, NULL, NULL)) return 1;
    }
    return 0;
}

/* Linux：给进 files/ 的条目补一份 info/*.trashinfo（XDG 规范要求；失败不挡移动） */
static void write_trashinfo(const char *dst_path, const char *src_abs)
{
#ifdef __APPLE__
    (void)dst_path; (void)src_abs;   /* macOS 回收站不带元数据文件 */
#else
    char home[600];
    if (!home_dir(home, sizeof home)) return;
    char info_dir[800];
    snprintf(info_dir, sizeof info_dir, "%s/.local/share/Trash/info", home);
    xmkdir_p(info_dir);
    const char *base = strrchr(dst_path, '/');
    base = base ? base + 1 : dst_path;
    char infof[1000];
    snprintf(infof, sizeof infof, "%s/%s.trashinfo", info_dir, base);
    FILE *f = xfile_fopen(infof, "w");
    if (!f) return;
    char stamp[32];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &tmv);
    fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", src_abs, stamp);
    fclose(f);
#endif
}

/* 移动一个条目到回收站。返回 DsTrashCode。 */
static int remove_tree_ok(const char *src);   /* 前向声明：move_one 的 EXDEV 分支要用 */
static int move_one(const char *src, char *msg, size_t msgsz)
{
    char why[300];
    why[0] = 0;
    char tdir[800];
    if (!trash_files_dir(tdir, sizeof tdir, why, sizeof why)) {
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }
    const char *base = strrchr(src, '/');
    base = base ? base + 1 : src;
    if (!base[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }
    char dst[1400];
    if (!unique_dest(tdir, base, dst, sizeof dst)) {
        set_msg(msg, msgsz, "回收站里的重名太多，没能起出新名字。");
        return DS_TRASH_FAIL;
    }
    if (rename(src, dst) == 0) {
        write_trashinfo(dst, src);
        return DS_TRASH_OK;
    }
    int e = errno;
    if (e == EXDEV) {
        /* 跨设备：拷贝过去再拆原件（这是"移动"，不是物理删除；拆不干净如实报错） */
        if (copy_tree(src, dst, 0) != 0) {
            remove_tree_ok(dst);   /* 拷了一半的残副本收掉，别在回收站里留垃圾 */
            set_msg(msg, msgsz, "跨分区移动失败（拷贝没有完成，原件没被动过）。");
            return DS_TRASH_FAIL;
        }
        write_trashinfo(dst, src);
        if (remove_tree_ok(src)) return DS_TRASH_OK;
        set_msg(msg, msgsz, "东西已经拷进回收站，但原件没能全部移走（可能有文件被占用）。原件仍在原处，可重试。");
        return DS_TRASH_PARTIAL;
    }
    if (e == EACCES || e == EPERM) {
        /* 只读/权限是头号原因：清一把写权限再试一次（与 Windows 版"清只读重试"对齐） */
        xset_writable(src);
        if (rename(src, dst) == 0) { write_trashinfo(dst, src); return DS_TRASH_OK; }
        e = errno;
        set_msg(msg, msgsz, e == EACCES || e == EPERM
            ? "访问被拒绝：可能需要权限，或它正被别的程序占用。"
            : "系统没能完成移动。");
        return (e == EACCES || e == EPERM) ? DS_TRASH_BUSY : DS_TRASH_FAIL;
    }
    if (e == ENOENT) { set_msg(msg, msgsz, "它已经不在了（可能刚被删过，或已被移走）。"); return DS_TRASH_GONE; }
    if (e == ENAMETOOLONG) { set_msg(msg, msgsz, "路径太长，系统接口处理不了。"); return DS_TRASH_TOOLONG; }
    if (e == EBUSY) { set_msg(msg, msgsz, "它正被别的程序占用，等那个程序关掉再移最稳。"); return DS_TRASH_BUSY; }
    {
        char t[200];
        snprintf(t, sizeof t, "系统没能完成移动（错误码 %d）。", e);
        set_msg(msg, msgsz, t);
    }
    return DS_TRASH_FAIL;
}

/* 递归拷贝（EXDEV 的后半段）。返回 0=成功。 */
static int copy_tree(const char *src, const char *dst, int depth)
{
    if (depth > 64) return -1;
    struct stat st;
    if (lstat(src, &st) != 0) return -1;
    if (S_ISLNK(st.st_mode)) {
        char target[1400];
        ssize_t n = readlink(src, target, sizeof target - 1);
        if (n < 0) return -1;
        target[n] = 0;
        xunlink(dst);                       /* 目标位若残留先让路（unique_dest 已保证不存在，兜底） */
        if (symlink(target, dst) != 0) return -1;
        return 0;
    }
    if (S_ISDIR(st.st_mode)) {
        if (mkdir(dst, st.st_mode & 07777) != 0 && errno != EEXIST) return -1;
        XDir *d = xdir_open(src);
        if (!d) return -1;
        XDirEnt e;
        int rc = 0;
        while (rc == 0 && xdir_next(d, &e) > 0) {
            if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0) continue;
            char *cs = fs_path_join(src, e.name);
            char *cd = fs_path_join(dst, e.name);
            if (!cs || !cd) { free(cs); free(cd); rc = -1; break; }
            rc = copy_tree(cs, cd, depth + 1);
            free(cs); free(cd);
        }
        xdir_close(d);
        return rc;
    }
    /* 普通文件 */
    FILE *in = xfile_fopen(src, "rb");
    if (!in) return -1;
    FILE *out = xfile_fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[65536];
    int rc = 0;
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, got, out) != got) { rc = -1; break; }
    }
    if (ferror(in)) rc = -1;
    fclose(in);
    if (fclose(out) != 0) rc = -1;
    if (rc == 0) chmod(dst, st.st_mode & 07777);
    return rc;
}

/* 整棵拆掉原件（拷贝完成后调用）。返回 1=干净拆完。 */
static int remove_tree_ok(const char *src)
{
    struct stat st;
    if (lstat(src, &st) != 0) return 1;
    if (S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode)) {
        XDir *d = xdir_open(src);
        if (d) {
            XDirEnt e;
            while (xdir_next(d, &e) > 0) {
                if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0) continue;
                char *c = fs_path_join(src, e.name);
                if (!c) { xdir_close(d); return 0; }
                remove_tree_ok(c);
                free(c);
            }
            xdir_close(d);
        }
        return xrmdir(src);
    }
    return xunlink(src);
}

/* ---------- 对外接口 ---------- */

int ds_trash_ex(const char *path_utf8, char *msg, size_t msgsz)
{
    set_msg(msg, msgsz, "");
    if (!path_utf8 || !path_utf8[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }
    char *full = xpath_abs(path_utf8);
    if (!full) { set_msg(msg, msgsz, "路径写法不合法（无法解析）。"); return DS_TRASH_BADPATH; }
    size_t fl = strlen(full);
    while (fl > 1 && full[fl - 1] == '/') full[--fl] = 0;
    if (strcmp(full, "/") == 0) {                    /* 根：等价于 Windows 拒绝盘根 */
        free(full);
        set_msg(msg, msgsz, "不能把整个根目录移进回收站，请挑里面的具体文件夹或文件。");
        return DS_TRASH_BADPATH;
    }
    char home[600];
    if (home_dir(home, sizeof home) && strcmp(full, home) == 0) {
        free(full);
        set_msg(msg, msgsz, "不能把整个家目录移进回收站（回收站就住在它里面）。");
        return DS_TRASH_BADPATH;
    }
    if (!xstat(full, NULL, NULL, NULL)) {
        free(full);
        set_msg(msg, msgsz, "它已经不在了（可能刚被删过，或已被移走）。");
        return DS_TRASH_GONE;
    }
    char why[300];
    why[0] = 0;
    char probe[900];
    if (!trash_files_dir(probe, sizeof probe, why, sizeof why)) {
        free(full);
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }
    int rc = move_one(full, msg, msgsz);
    free(full);
    return rc;
}

int ds_trash_path(const char *path_utf8)
{
    return ds_trash_ex(path_utf8, NULL, 0);
}

typedef struct { char *path; uint64_t size; } IdleEnt;
typedef struct { IdleEnt *v; int n, cap; long scanned; } IdleList;

static void idle_push(IdleList *l, const char *path, uint64_t size)
{
    if (l->n >= IDLE_MAX_FILES && size <= l->v[l->n - 1].size) return; /* 满了且比最小的小 → 丢 */
    char *u = strdup(path);
    if (!u) return;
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

/* 递归收集文件（不收目录、不追符号链接——联接不追，防绕圈；目录先留着） */
static void idle_walk(const char *dir, IdleList *l, int depth, uint64_t deadline)
{
    if (depth > 32 || l->scanned >= IDLE_MAX_SCAN || xtick_ms() > deadline) return;
    XDir *d = xdir_open(dir);
    if (!d) return;
    XDirEnt e;
    while (xdir_next(d, &e) > 0) {
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0) continue;
        char *child = fs_path_join(dir, e.name);
        if (!child) break;
        if (e.is_link) { free(child); continue; }
        if (e.is_dir) {
            idle_walk(child, l, depth + 1, deadline);
        } else {
            l->scanned++;
            uint64_t sz = 0;
            int id = 0, il = 0;
            xstat(child, &sz, &id, &il);
            idle_push(l, child, sz);
        }
        free(child);
        if (xtick_ms() > deadline) break;
    }
    xdir_close(d);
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
    char *full = xpath_abs(dir_utf8);
    if (!full) { set_msg(msg, msgsz, "路径不合法。"); return DS_TRASH_BADPATH; }
    if (!xstat(full, NULL, NULL, NULL)) {
        free(full);
        set_msg(msg, msgsz, "它已经不在了。");
        return DS_TRASH_GONE;
    }
    char why[300], probe[900];
    why[0] = 0;
    if (!trash_files_dir(probe, sizeof probe, why, sizeof why)) {
        free(full);
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }
    uint64_t deadline = xtick_ms() + IDLE_BUDGET_MS;
    idle_walk(full, &l, 0, deadline);
    free(full);

    if (l.n > 1) qsort(l.v, (size_t)l.n, sizeof(IdleEnt), idle_cmp);
    int take = l.n < IDLE_MAX_FILES ? l.n : IDLE_MAX_FILES;
    uint64_t mv = 0, by = 0, sk = 0;
    for (int i = 0; i < take; i++) {
        if (xtick_ms() > deadline) { sk += (uint64_t)(take - i); break; }
        xset_writable(l.v[i].path);   /* 只读先清（与 Windows 版一致；失败则 move_one 再报） */
        char m[300];
        int rc = move_one(l.v[i].path, m, sizeof m);
        if (rc == DS_TRASH_OK) { mv++; by += l.v[i].size; }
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

int ds_trash_holders(const char *path_utf8, char *out, size_t outsz)
{
    (void)path_utf8;
    if (out && outsz) out[0] = 0;
    return 0;   /* POSIX 无"占用者"概念可查（unlink 不怕打开），前端沿用通用话术 */
}

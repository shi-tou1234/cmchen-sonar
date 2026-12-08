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
#include <fcntl.h>
#include <dirent.h>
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

/* Linux：给进 files/ 的条目补一份 trashinfo 登记文件（XDG 规范要求；失败不挡移动） */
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

typedef struct CopyEntry {
    struct CopyEntry *next, *children;
    struct stat snapshot;
    char name[];
} CopyEntry;

static int same_snapshot(const struct stat *a, const struct stat *b, int removing)
{
#ifdef __APPLE__
    const struct timespec am = a->st_mtimespec, bm = b->st_mtimespec;
    const struct timespec ac = a->st_ctimespec, bc = b->st_ctimespec;
#else
    const struct timespec am = a->st_mtim, bm = b->st_mtim;
    const struct timespec ac = a->st_ctim, bc = b->st_ctim;
#endif
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_mode == b->st_mode &&
           a->st_size == b->st_size && am.tv_sec == bm.tv_sec && am.tv_nsec == bm.tv_nsec &&
           ((ac.tv_sec == bc.tv_sec && ac.tv_nsec == bc.tv_nsec) ||
            (removing && S_ISREG(a->st_mode) && b->st_nlink < a->st_nlink));
}

static CopyEntry *new_copy_entry(const char *name)
{
    size_t len = strlen(name) + 1;
    CopyEntry *entry = calloc(1, sizeof *entry + len);
    if (entry) memcpy(entry->name, name, len);
    return entry;
}

static void free_copy_entries(CopyEntry *entry)
{
    while (entry) {
        CopyEntry *next = entry->next;
        free_copy_entries(entry->children);
        free(entry);
        entry = next;
    }
}

static int copy_file(int src_parent, const char *src, int dst_parent, const char *dst,
                     const struct stat *expected)
{
    int input = openat(src_parent, src, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (input < 0) return 0;
    struct stat st;
    if (fstat(input, &st) < 0 || !same_snapshot(expected, &st, 0)) {
        close(input);
        return 0;
    }
    int output = openat(dst_parent, dst, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (output < 0) { close(input); return 0; }
    char buf[65536];
    off_t left = expected->st_size;
    int ok = 1;
    while (left > 0) {
        size_t want = left < (off_t)sizeof buf ? (size_t)left : sizeof buf;
        ssize_t n = read(input, buf, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = 0; break; }
        left -= n;
        for (ssize_t offset = 0; offset < n;) {
            ssize_t written = write(output, buf + offset, (size_t)(n - offset));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) { ok = 0; break; }
            offset += written;
        }
        if (!ok) break;
    }
    if (ok) ok = fstat(input, &st) == 0 && same_snapshot(expected, &st, 0) &&
                 fchmod(output, expected->st_mode & 0777) == 0 && fsync(output) == 0;
    close(input);
    if (close(output) != 0) ok = 0;
    return ok;
}

/* Record the identity of each successfully staged object. An enumeration
 * error invalidates the entire staged copy. */
static int copy_entry(int sp, CopyEntry *entry, int dp, const char *dst,
                      dev_t device, unsigned depth)
{
    const char *src = entry->name;
    struct stat *st = &entry->snapshot, now;
    if (depth > 64 || fstatat(sp, src, st, AT_SYMLINK_NOFOLLOW) < 0 || st->st_dev != device) return 0;
    if (S_ISREG(st->st_mode)) return copy_file(sp, src, dp, dst, st);
    if (S_ISLNK(st->st_mode)) {
        char target[4096];
        ssize_t n = readlinkat(sp, src, target, sizeof target);
        if (n < 0 || (size_t)n >= sizeof target ||
            fstatat(sp, src, &now, AT_SYMLINK_NOFOLLOW) < 0 || !same_snapshot(st, &now, 0)) return 0;
        target[n] = 0;
        return symlinkat(target, dp, dst) == 0;
    }
    if (!S_ISDIR(st->st_mode) || mkdirat(dp, dst, 0700) < 0) return 0;
    int sd = openat(sp, src, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (sd < 0) return 0;
    DIR *dir = fdopendir(sd);
    if (!dir) { close(sd); return 0; }
    int dd = openat(dp, dst, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int ok = dd >= 0 && fstat(sd, &now) == 0 && same_snapshot(st, &now, 0);
    while (ok) {
        errno = 0;
        struct dirent *child = readdir(dir);
        if (!child) { ok = errno == 0; break; }
        if (!strcmp(child->d_name, ".") || !strcmp(child->d_name, "..")) continue;
        CopyEntry *record = new_copy_entry(child->d_name);
        if (!record) { ok = 0; break; }
        record->next = entry->children;
        entry->children = record;
        ok = copy_entry(sd, record, dd, record->name, device, depth + 1);
    }
    if (ok) ok = fstat(sd, &now) == 0 && same_snapshot(st, &now, 0) &&
                 fchmod(dd, st->st_mode & 0777) == 0;
    if (dd >= 0) close(dd);
    closedir(dir);
    return ok;
}

static int remove_copied(int parent, const CopyEntry *entry)
{
    const char *name = entry->name;
    const struct stat *st = &entry->snapshot;
    struct stat now;
    if (fstatat(parent, name, &now, AT_SYMLINK_NOFOLLOW) < 0 || !same_snapshot(st, &now, 1)) return 0;
    if (!S_ISDIR(st->st_mode)) return xposix_remove_entry(parent, name, 0);
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;
    int ok = fstat(fd, &now) == 0 && same_snapshot(st, &now, 0);
    for (const CopyEntry *child = entry->children; child && ok; child = child->next) {
        ok = xposix_same_entry(parent, name, st) && remove_copied(fd, child);
    }
    /* Only the manifest is removed. An unrecorded child makes rmdir fail. */
    if (ok) ok = xposix_same_entry(parent, name, st) && xposix_remove_entry(parent, name, 1);
    close(fd);
    return ok;
}

static int copy_across_volumes(int sp, const char *src, int dp, const char *dst,
                               const struct stat *original)
{
    unsigned char random[8];
    char stage[32] = ".sonar-";
    static const char hex[] = "0123456789abcdef";
    if (!xrandom(random, sizeof random)) return DS_TRASH_FAIL;
    for (size_t i = 0; i < sizeof random; ++i) {
        stage[7 + i * 2] = hex[random[i] >> 4];
        stage[8 + i * 2] = hex[random[i] & 15];
    }
    if (mkdirat(dp, stage, 0700) < 0) return DS_TRASH_FAIL;
    int staging = openat(dp, stage, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    CopyEntry *entry = new_copy_entry(src);
    int committed = staging >= 0 && entry &&
                    copy_entry(sp, entry, staging, "item", original->st_dev, 0) &&
                    same_snapshot(original, &entry->snapshot, 0) &&
                    renameat(staging, "item", dp, dst) == 0;
    int result = DS_TRASH_FAIL;
    if (committed) result = remove_copied(sp, entry) ? DS_TRASH_OK : DS_TRASH_PARTIAL;
    if (staging >= 0) {
        if (!committed) (void)xposix_remove_tree(staging, "item", NULL, NULL);
        (void)xposix_remove_entry(dp, stage, 1);
        close(staging);
    }
    free_copy_entries(entry);
    return result;
}

static int move_one(char *src, const struct stat *expected, char *msg, size_t msgsz)
{
    char tdir[800], dst[1400], why[300] = {0};
    if (!trash_files_dir(tdir, sizeof tdir, why, sizeof why)) {
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }
    const char *base;
    int sp = xposix_open_parent(src, &base);
    if (sp < 0) {
        if (errno == ENOENT) return DS_TRASH_GONE;
        set_msg(msg, msgsz, "无法确认原路径。");
        return DS_TRASH_BADPATH;
    }
    struct stat st;
    if (fstatat(sp, base, &st, AT_SYMLINK_NOFOLLOW) < 0) {
        int err = errno;
        close(sp);
        if (err == ENOENT) return DS_TRASH_GONE;
        set_msg(msg, msgsz, "无法读取原件属性。");
        return DS_TRASH_BUSY;
    }
    if ((expected && !same_snapshot(expected, &st, 0)) ||
        !unique_dest(tdir, base, dst, sizeof dst)) {
        close(sp);
        set_msg(msg, msgsz, "原件已变化，或回收站没有可用的目标名称。");
        return DS_TRASH_FAIL;
    }
    const char *target;
    int dp = xposix_open_parent(dst, &target);
    int result = DS_TRASH_NORECYCLE;
    if (dp >= 0) {
        if (!xposix_same_entry(sp, base, &st)) result = DS_TRASH_FAIL;
        else if (renameat(sp, base, dp, target) == 0) result = DS_TRASH_OK;
        else {
            switch (errno) {
                case EXDEV: result = copy_across_volumes(sp, base, dp, target, &st); break;
                case ENOENT: result = DS_TRASH_GONE; break;
                case ENAMETOOLONG: result = DS_TRASH_TOOLONG; break;
                case EACCES: case EPERM: case EBUSY: result = DS_TRASH_BUSY; break;
                default: result = DS_TRASH_FAIL; break;
            }
        }
        close(dp);
    }
    close(sp);
    if (result == DS_TRASH_OK || result == DS_TRASH_PARTIAL) write_trashinfo(dst, src);
    if (result == DS_TRASH_PARTIAL)
        set_msg(msg, msgsz, "已保存回收副本；部分原件已变化或移除失败，请检查原路径。");
    else if (result != DS_TRASH_OK)
        set_msg(msg, msgsz, "系统未能完整移入回收站。");
    return result;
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
    int rc = move_one(full, NULL, msg, msgsz);
    free(full);
    return rc;
}

int ds_trash_path(const char *path_utf8)
{
    return ds_trash_ex(path_utf8, NULL, 0);
}

typedef struct { char *path; struct stat snapshot; } IdleEnt;
typedef struct { IdleEnt *v; int n, cap; long scanned; } IdleList;

static void idle_push(IdleList *l, const char *path, const struct stat *st)
{
    if (l->n >= IDLE_MAX_FILES && st->st_size <= l->v[l->n - 1].snapshot.st_size) return;
    char *u = strdup(path);
    if (!u) return;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        IdleEnt *nv = (IdleEnt *)realloc(l->v, (size_t)nc * sizeof(IdleEnt));
        if (!nv) { free(u); return; }
        l->v = nv; l->cap = nc;
    }
    l->v[l->n].path = u;
    l->v[l->n].snapshot = *st;
    l->n++;
}

static int idle_cmp(const void *a, const void *b)
{
    const IdleEnt *x = (const IdleEnt *)a, *y = (const IdleEnt *)b;
    if (x->snapshot.st_size != y->snapshot.st_size)
        return x->snapshot.st_size > y->snapshot.st_size ? -1 : 1;
    return strcmp(x->path, y->path);
}

/* 递归收集文件（不收目录、不追符号链接——联接不追，防绕圈；目录先留着） */
static void idle_walk(int parent, const char *name, const char *path,
                      IdleList *l, int depth, uint64_t deadline)
{
    if (depth > 32 || l->scanned >= IDLE_MAX_SCAN || xtick_ms() > deadline) return;
    int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return; }
    struct dirent *e;
    while ((e = readdir(dir)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        struct stat st;
        if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0 || S_ISLNK(st.st_mode)) continue;
        char *child = fs_path_join(path, e->d_name);
        if (!child) break;
        if (S_ISDIR(st.st_mode)) {
            idle_walk(fd, e->d_name, child, l, depth + 1, deadline);
        } else {
            l->scanned++;
            if (S_ISREG(st.st_mode)) idle_push(l, child, &st);
        }
        free(child);
        if (l->scanned >= IDLE_MAX_SCAN || xtick_ms() > deadline) break;
    }
    closedir(dir);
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
    const char *root_name;
    int parent = xposix_open_parent(full, &root_name);
    if (parent >= 0) {
        idle_walk(parent, root_name, full, &l, 0, deadline);
        close(parent);
    }
    free(full);

    if (l.n > 1) qsort(l.v, (size_t)l.n, sizeof(IdleEnt), idle_cmp);
    int take = l.n < IDLE_MAX_FILES ? l.n : IDLE_MAX_FILES;
    uint64_t mv = 0, by = 0, sk = 0;
    for (int i = 0; i < take; i++) {
        if (xtick_ms() > deadline) { sk += (uint64_t)(take - i); break; }
        char m[300];
        int rc = move_one(l.v[i].path, &l.v[i].snapshot, m, sizeof m);
        if (rc == DS_TRASH_OK) { mv++; by += (uint64_t)l.v[i].snapshot.st_size; }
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

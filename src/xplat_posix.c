/* xplat_posix —— xplat 的 POSIX 实现（macOS + Linux 共用，差异用 __APPLE__ 分）。
 *
 * 取舍记录（与 Windows 语义的对齐点，改这里前先看 xplat.h 的注释）：
 *   · xstat = lstat（不跟随链接）——purge 删的是链接本身而不是目标；Windows 的
 *     GetFileAttributesW 对链接返回的也是链接自身的属性，语义对齐。
 *   · 目录链接要同时报 is_dir：Windows 的目录 junction 带 DIRECTORY|REPARSE，
 *     扫描据此记 trunc；POSIX 对 symlink-to-dir 用 stat 跟一次目标补上 dir 位。
 *   · XThread 的结构体故意不回收（见 xthread_abandon）：每线程几十字节，换掉
 *     "释放时线程可能还要写 done 标志"的竞态，划算。
 *   · 不定义 _POSIX_C_SOURCE 之类特性宏：macOS 上那会把 Darwin 扩展（arc4random）
 *     藏起来；构建侧用 gnu99/默认标准编译（见 Makefile）。
 */
#include "xplat.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/time.h>
#include <time.h>
#ifdef __APPLE__
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <mach-o/dyld.h>
#else
#include <mntent.h>
#include <sys/random.h>
#include <sys/statvfs.h>
#endif
#include <sys/statvfs.h>
#include <spawn.h>
#include <poll.h>
extern char **environ;

/* 定长互斥量的容量断言：pthread_mutex_t 撑爆 128 字节时编译红 */
typedef char xmutex_size_check[(sizeof(XMutex) >= sizeof(pthread_mutex_t)) ? 1 : -1];

/* ---------- 路径与文件 ---------- */

/* 词法绝对化：不碰文件系统（与 GetFullPathNameW 同语义——目标可以不存在）。
 * 相对路径拼 cwd；"." / ".." / 重复分隔符就地归一。 */
char *xpath_abs(const char *u8)
{
    if (!u8 || !u8[0]) return NULL;
    char *joined = NULL;
    if (u8[0] == '/') {
        joined = strdup(u8);
    } else {
        char *cwd = getcwd(NULL, 0);
        if (!cwd) return NULL;
        size_t n = strlen(cwd) + 1 + strlen(u8) + 1;
        joined = (char *)malloc(n);
        if (joined) snprintf(joined, n, "%s/%s", cwd, u8);
        free(cwd);
    }
    if (!joined) return NULL;
    /* 归一：按 '/' 切段，压掉 ""、"."，遇 ".." 弹一段（根上保留） */
    int is_abs = joined[0] == '/';
    char **seg = (char **)malloc((strlen(joined) / 2 + 2) * sizeof(char *));
    int nseg = 0;
    char *save = NULL;
    for (char *tok = strtok_r(joined, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (strcmp(tok, ".") == 0) continue;
        if (strcmp(tok, "..") == 0) {
            if (nseg > 0 && strcmp(seg[nseg - 1], "..") != 0) nseg--;
            else if (!is_abs) seg[nseg++] = tok;   /* 相对路径的 ".." 保底（这里其实已绝对化，到不了） */
            continue;
        }
        seg[nseg++] = tok;
    }
    size_t need = (is_abs ? 1 : 0) + 1;
    for (int i = 0; i < nseg; i++) need += strlen(seg[i]) + 1;
    char *out = (char *)malloc(need + 1);
    if (out) {
        size_t p = 0;
        if (is_abs) out[p++] = '/';
        for (int i = 0; i < nseg; i++) {
            if (i || is_abs) { if (p > 0 && !(is_abs && p == 1)) out[p++] = '/'; }
            memcpy(out + p, seg[i], strlen(seg[i]));
            p += strlen(seg[i]);
        }
        if (p == 0) out[p++] = '/';   /* 根本身 */
        out[p] = 0;
    }
    free(seg);
    free(joined);
    return out;
}

FILE *xfile_fopen(const char *u8, const char *mode)
{
    return fopen(u8, mode);   /* POSIX 本就是 UTF-8 字节流 */
}

char *xpath_self_dir(void)
{
    char real[4096];
#ifdef __APPLE__
    char raw[4096];
    uint32_t sz = (uint32_t)sizeof raw - 1;
    if (_NSGetExecutablePath(raw, &sz) != 0) return NULL;
    if (!realpath(raw, real)) snprintf(real, sizeof real, "%s", raw);
#else
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return NULL;
    buf[n] = 0;
    if (!realpath(buf, real)) snprintf(real, sizeof real, "%s", buf);
#endif
    char *slash = strrchr(real, '/');
    if (slash) *slash = 0;
    return strdup(real);
}

/* ---------- 目录枚举 ---------- */

struct XDir {
    DIR *d;
    uint64_t dev;        /* 目录所在设备号：fid 折叠用（一次 fstat，随目录打开付） */
    char path[1200];     /* 目录全路径（无尾 '/'，根除外），拼子路径用 */
    char namebuf[1024];  /* 当前条目名（out->name 指向它） */
};

XDir *xdir_open(const char *u8path)
{
    DIR *d = opendir(u8path);
    if (!d) return NULL;
    XDir *x = (XDir *)calloc(1, sizeof(XDir));
    if (!x) { closedir(d); return NULL; }
    x->d = d;
    struct stat dst;
    if (fstat(dirfd(d), &dst) == 0) x->dev = (uint64_t)dst.st_dev;
    snprintf(x->path, sizeof x->path, "%s", u8path);
    size_t l = strlen(x->path);
    while (l > 1 && x->path[l - 1] == '/') x->path[--l] = 0;
    return x;
}

int xdir_next(XDir *x, XDirEnt *out)
{
    if (!x || !out) return 0;
    errno = 0;
    struct dirent *e = readdir(x->d);
    if (!e) return errno ? -1 : 0;
    snprintf(x->namebuf, sizeof x->namebuf, "%s", e->d_name);
    out->name = x->namebuf;
    out->size = 0;
    out->fid = e->d_ino ? xfile_id_make(x->dev, (uint64_t)e->d_ino) : 0;
    out->mtime = 0;
    out->ctime = 0;
    out->is_dir = 0;
    out->is_link = 0;
#ifdef DT_DIR
    if (e->d_type == DT_DIR) {
        out->is_dir = 1;
        return 1;                     /* 目录不需要大小：省一次 stat */
    }
    if (e->d_type == DT_LNK) out->is_link = 1;
    if (e->d_type == DT_UNKNOWN) { /* 落 stat 兜底（下面统一走） */ }
    else if (e->d_type != DT_LNK) {
        /* 普通文件等：拿大小（与 Win 的 find data 对齐） */
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", x->path, x->namebuf);
        struct stat st;
        if (lstat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            out->size = (uint64_t)st.st_size;
            out->mtime = (uint64_t)st.st_mtime;
            out->ctime = (uint64_t)st.st_ctime;   /* inode 变更时间：utimensat 改得动 mtime，改不动它 */
        }
        return 1;
    }
#endif
    /* DT_LNK / DT_UNKNOWN / 无 d_type：完整 stat 路径 */
    {
        char full[1400];
        snprintf(full, sizeof full, "%s/%s", x->path, x->namebuf);
        struct stat lst;
        if (lstat(full, &lst) != 0) return 1;   /* 竞态消失的条目：当 0 字节普通项略过 */
        if (S_ISLNK(lst.st_mode)) {
            out->is_link = 1;
            struct stat tst;
            if (stat(full, &tst) == 0 && S_ISDIR(tst.st_mode)) out->is_dir = 1;  /* 目录链接：补 dir 位（对齐 junction 口径） */
            return 1;
        }
        if (S_ISDIR(lst.st_mode)) { out->is_dir = 1; return 1; }
        out->size = (uint64_t)lst.st_size;
        out->mtime = (uint64_t)lst.st_mtime;
        out->ctime = (uint64_t)lst.st_ctime;
        return 1;
    }
}

void xdir_close(XDir *x)
{
    if (!x) return;
    if (x->d) closedir(x->d);
    free(x);
}

/* ---------- 单路径属性 ---------- */

int xstat_status(const char *u8, uint64_t *size, int *is_dir, int *is_link)
{
    struct stat st;
    if (lstat(u8, &st) != 0) return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
    if (is_dir) *is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
    if (is_link) *is_link = S_ISLNK(st.st_mode) ? 1 : 0;
    if (size) *size = (uint64_t)st.st_size;
    return 1;
}

int xstat(const char *u8, uint64_t *size, int *is_dir, int *is_link)
{
    return xstat_status(u8, size, is_dir, is_link) > 0;
}

/* 真实路径解析（见 xplat.h）：POSIX=realpath()，把符号链接全链解析成最终落点。
 * gnu99 下 _DEFAULT_SOURCE 可见；NULL 自动分配（glibc/Darwin 都支持）。删除授权用（P0-7）。 */
char *xrealpath_utf8(const char *utf8)
{
    return realpath(utf8, NULL);
}

int xposix_open_parent(char *path, const char **leaf)
{
    if (path[0] != '/' || !path[1]) { errno = EINVAL; return -1; }
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    char *name = path + 1, *sep;
    while ((sep = strchr(name, '/')) != NULL) {
        *sep = 0;
        int child = openat(fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int err = errno;
        *sep = '/';
        close(fd);
        if (child < 0) { errno = err; return -1; }
        fd = child;
        name = sep + 1;
    }
    *leaf = name;
    return fd;
}

static int same_inode(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

int xposix_same_entry(int parent, const char *name, const struct stat *expected)
{
    struct stat now;
    return fstatat(parent, name, &now, AT_SYMLINK_NOFOLLOW) == 0 && same_inode(expected, &now);
}

int xposix_remove_entry(int parent, const char *name, int directory)
{
    return unlinkat(parent, name, directory ? AT_REMOVEDIR : 0) == 0;
}

static int remove_tree_at(int parent, const char *name, dev_t device,
                          uint64_t *files, uint64_t *bytes, unsigned depth)
{
    struct stat before, opened;
    if (depth > 96) return 0;
    if (fstatat(parent, name, &before, AT_SYMLINK_NOFOLLOW) < 0) return errno == ENOENT;
    if (before.st_dev != device) return 0;
    if (!S_ISDIR(before.st_mode)) {
        if (!xposix_same_entry(parent, name, &before) || !xposix_remove_entry(parent, name, 0)) return 0;
        if (files) ++*files;
        if (bytes) *bytes += (uint64_t)before.st_size;
        return 1;
    }
    int child = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (child < 0) return 0;
    if (fstat(child, &opened) < 0 || !same_inode(&before, &opened)) {
        close(child);
        return 0;
    }
    DIR *dir = fdopendir(child);
    if (!dir) { close(child); return 0; }
    if (!(opened.st_mode & S_IWUSR)) (void)fchmod(child, opened.st_mode | S_IWUSR);
    int ok = 1;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) {
            if (errno) ok = 0;
            break;
        }
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        if (!xposix_same_entry(parent, name, &before)) { ok = 0; break; }
        if (!remove_tree_at(child, ent->d_name, device, files, bytes, depth + 1)) ok = 0;
    }
    if (ok) ok = xposix_same_entry(parent, name, &before) &&
                 xposix_remove_entry(parent, name, 1);
    closedir(dir);
    return ok;
}

int xposix_remove_tree(int parent, const char *name, uint64_t *files, uint64_t *bytes)
{
    struct stat st;
    if (fstat(parent, &st) < 0) return 0;
    return remove_tree_at(parent, name, st.st_dev, files, bytes, 0);
}

int xset_writable(const char *u8)
{
    struct stat st;
    if (lstat(u8, &st) != 0) return 0;
    if (S_ISLNK(st.st_mode)) return 1;   /* 符号链接：不跟随改目标；删链接本身不需要写权限 */
    if (!(st.st_mode & S_IWUSR)) {
        if (chmod(u8, st.st_mode | S_IWUSR) != 0) return 0;
    }
    return 1;
}

/* 见 xplat.h：自管目录痕迹清理用；失败=0。 */
int xremove_quiet(const char *u8)
{
    if (unlink(u8) == 0) return 1;
    return rmdir(u8) == 0;
}

int xunlink(const char *u8) { return unlink(u8) == 0; }
int xrmdir(const char *u8) { return rmdir(u8) == 0; }

/* xwipe_tree 的递归体：不跟随符号链接（lstat 判定，链接本身当文件摘掉，
 * 递归进去等于顺着链接删到别处）。 */
static int wipe_tree_p(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return 0;                    /* 打不开（无权限/被占用）：算残留，由上层报数 */
    int all = 1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' &&
            (e->d_name[1] == 0 || (e->d_name[1] == '.' && e->d_name[2] == 0)))
            continue;                    /* 跳过 . 与 .. */
        char child[4096];
        int n = snprintf(child, sizeof child, "%s/%s", path, e->d_name);
        if (n < 0 || n >= (int)sizeof child) { all = 0; continue; }
        struct stat st;
        if (lstat(child, &st) != 0) { all = 0; continue; }
        if (S_ISDIR(st.st_mode)) {
            if (!wipe_tree_p(child)) all = 0;
        } else {
            if (unlink(child) != 0) {
                chmod(child, 0600);      /* 只读文件先放开再删 */
                if (unlink(child) != 0) all = 0;
            }
        }
    }
    closedir(d);
    if (rmdir(path) != 0) all = 0;
    return all;
}

/* 见 xplat.h：自管目录整体清理用。 */
int xwipe_tree(const char *u8)
{
    struct stat st;
    if (lstat(u8, &st) != 0) return 1;   /* 路径本来就不存在 = 已经干净，算成功 */
    if (!S_ISDIR(st.st_mode)) return unlink(u8) == 0;
    return wipe_tree_p(u8);
}

int xmkdir_p(const char *u8)
{
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s", u8);
    size_t n = strlen(tmp);
    for (size_t i = 1; i <= n; i++) {
        if (tmp[i] == '/' || tmp[i] == 0) {
            char save = tmp[i];
            tmp[i] = 0;
            if (tmp[0]) mkdir(tmp, 0755);   /* 已存在也无所谓 */
            tmp[i] = save;
            if (save == 0) break;
        }
    }
    struct stat st;
    return stat(u8, &st) == 0 && S_ISDIR(st.st_mode);
}

int xrename_replace(const char *from_u8, const char *to_u8)
{
    return rename(from_u8, to_u8) == 0;
}

/* ---------- 只读文件句柄（去重） ---------- */

int xfile_open_ro(XFile *f, const char *u8)
{
    f->fd = open(u8, O_RDONLY);
    return f->fd >= 0;
}

int xfile_pread(XFile *f, uint64_t off, void *buf, size_t n, size_t *got)
{
    if (!f) return 0;
    ssize_t r = pread(f->fd, buf, n, (off_t)off);
    if (r < 0) return 0;
    if (got) *got = (size_t)r;
    return 1;
}

int xvol_serial(const char *root_u8, uint64_t *serial)
{
    struct stat st;
    if (!root_u8 || stat(root_u8, &st) != 0) return 0;
    if (serial) *serial = (uint64_t)st.st_dev;
    return 1;
}

int xvol_seek_penalty(const char *root_u8)
{
    (void)root_u8;   /* POSIX 侧不做盘型探测：恒"未知"，线程数走保守默认 */
    return -1;
}

int xcache_dir(char *out, size_t cap)
{
    char parent[480];
    const char *x = getenv("XDG_CACHE_HOME");
    if (x && x[0]) {
        if (snprintf(out, cap, "%s/cmchen-sonar", x) <= 0) return 0;
        if (snprintf(parent, sizeof parent, "%s", x) <= 0) return 0;
    } else {
        const char *h = getenv("HOME");
        if (!h || !h[0]) return 0;
        if (snprintf(out, cap, "%s/.cache/cmchen-sonar", h) <= 0) return 0;
        if (snprintf(parent, sizeof parent, "%s/.cache", h) <= 0) return 0;
    }
    /* 先立父级再立末级：裸 runner（ubuntu CI）家目录下没有 ~/.cache，只 mkdir 末级
     * 会整体失败、缓存文件根本写不出来（dedup_cache_roundtrip 首跑 POSIX 就栽在这；
     * Windows 的 %LOCALAPPDATA% 永远存在所以从没暴露）。两级都已存在时静默返回。 */
    mkdir(parent, 0755);
    mkdir(out, 0755);
    return 1;
}

uint64_t xfile_id_make(uint64_t vol, uint64_t idx)
{
    /* dev+ino 混叠成 64 位：只在同一次运行里比相等性，够用（与 xfile_ident 同式） */
    return (vol * 0x9E3779B97F4A7C15ULL) ^ idx ^ (idx << 17);
}

int xfile_ident(XFile *f, uint64_t *id)
{
    struct stat st;
    if (!f || !id) return 0;
    if (fstat(f->fd, &st) != 0) return 0;
    *id = xfile_id_make((uint64_t)st.st_dev, (uint64_t)st.st_ino);
    return 1;
}

int xfile_lower_io(XFile *f)
{
    /* POSIX 没有"单句柄 I/O 优先级"这个机制：ionice 是进程级、要外部命令，而且
     * Linux 上真正的低优先级读要靠 io_uring/ioprio_set 那套。如实返回 0：上限法
     * （DS_DUP_IO_MBPS 限速档）在 POSIX 侧照常可用，这里就不做半吊子实现。 */
    (void)f;
    return 0;
}

int xfile_is_offline(XFile *f)
{
    /* 见 xplat.h。POSIX 没有云占位符这套语义：open() 已跟随符号链接，
     * 句柄指向的就是目标本体；FUSE 类"读了才拉取"的挂载极罕见，如实返回 0 不特殊处理。 */
    (void)f;
    return 0;
}

void xfile_close(XFile *f)
{
    if (!f) return;
    close(f->fd);
}

/* ---------- 卷 ---------- */

/* Linux：/proc/mounts + statvfs，类型白名单（本地盘语义）。 */
#ifndef __APPLE__
static int fs_type_wanted(const char *t)
{
    static const char *const OK[] = {
        "ext2", "ext3", "ext4", "xfs", "btrfs", "f2fs", "jfs", "reiserfs", "nilfs2",
        "zfs", "exfat", "vfat", "msdos", "ntfs", "ntfs3", "fuseblk", "udf", "iso9660",
        "erofs", "bcachefs", NULL
    };
    for (int i = 0; OK[i]; i++) if (strcmp(t, OK[i]) == 0) return 1;
    return 0;
}
#endif

int xvolumes(XVolume *out, int cap)
{
    if (!out || cap <= 0) return 0;
    int cnt = 0;
    uint64_t seen_dev[XMAX_VOLUMES];
    int nseen = 0;
#ifdef __APPLE__
    int n = getfsstat(NULL, 0, MNT_NOWAIT);
    if (n <= 0) return 0;
    struct statfs *fs = (struct statfs *)calloc((size_t)n, sizeof(*fs));
    if (!fs) return 0;
    if (getfsstat(fs, n * (int)sizeof(*fs), MNT_NOWAIT) < 0) { free(fs); return 0; }
    for (int i = 0; i < n && cnt < cap; i++) {
        if (!(fs[i].f_flags & MNT_LOCAL)) continue;          /* 只要本地卷 */
        struct stat st;
        if (stat(fs[i].f_mntonname, &st) == 0) {
            int dup = 0;
            for (int k = 0; k < nseen; k++) if (seen_dev[k] == (uint64_t)st.st_dev) dup = 1;
            if (dup) continue;                               /* 同一卷多挂载点只报一次 */
            if (nseen < XMAX_VOLUMES) seen_dev[nseen++] = (uint64_t)st.st_dev;
        }
        XVolume *v = &out[cnt++];
        memset(v, 0, sizeof(*v));
        snprintf(v->path, sizeof v->path, "%s", fs[i].f_mntonname);
        snprintf(v->label, sizeof v->label, "%s", fs[i].f_fstypename);
        v->type = XVOL_FIXED;
        v->total = (uint64_t)fs[i].f_blocks * fs[i].f_bsize;
        v->free_b = (uint64_t)fs[i].f_bavail * fs[i].f_bsize;
        v->used = v->total > v->free_b ? v->total - v->free_b : 0;
    }
    free(fs);
    return cnt;
#else
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    char dev[256], mnt[512], type[64], rest[512];
    while (cnt < cap && fscanf(f, "%255s %511s %63s %511[^\n]", dev, mnt, type, rest) == 4) {
        if (!fs_type_wanted(type)) continue;
        /* /proc/mounts 里路径是八进制转义（\040 空格等）：只解最常见的 \040 \011 \012 \134 */
        char mp[512];
        int j = 0;
        for (int i = 0; mnt[i] && j < (int)sizeof mp - 1; i++) {
            if (mnt[i] == '\\' && mnt[i + 1] >= '0' && mnt[i + 1] <= '7' &&
                mnt[i + 2] >= '0' && mnt[i + 2] <= '7' && mnt[i + 3] >= '0' && mnt[i + 3] <= '7') {
                mp[j++] = (char)(((mnt[i + 1] - '0') << 6) | ((mnt[i + 2] - '0') << 3) | (mnt[i + 3] - '0'));
                i += 3;
            } else mp[j++] = mnt[i];
        }
        mp[j] = 0;
        struct stat st;
        if (stat(mp, &st) == 0) {
            int dup = 0;
            for (int k = 0; k < nseen; k++) if (seen_dev[k] == (uint64_t)st.st_dev) dup = 1;
            if (dup) continue;
            if (nseen < XMAX_VOLUMES) seen_dev[nseen++] = (uint64_t)st.st_dev;
        }
        struct statvfs sv;
        if (statvfs(mp, &sv) != 0) continue;
        XVolume *v = &out[cnt++];
        memset(v, 0, sizeof(*v));
        snprintf(v->path, sizeof v->path, "%s", mp);
        snprintf(v->label, sizeof v->label, "%s", type);
        v->type = XVOL_FIXED;
        v->total = (uint64_t)sv.f_blocks * sv.f_frsize;
        v->free_b = (uint64_t)sv.f_bavail * sv.f_frsize;
        v->used = v->total > v->free_b ? v->total - v->free_b : 0;
    }
    fclose(f);
    return cnt;
#endif
}

int xvolume_used(const char *u8, uint64_t *used)
{
    if (!u8 || !used) return 0;
    struct statvfs sv;
    if (statvfs(u8, &sv) != 0) return 0;
    uint64_t total = (uint64_t)sv.f_blocks * sv.f_frsize;
    uint64_t avail = (uint64_t)sv.f_bavail * sv.f_frsize;
    *used = total > avail ? total - avail : 0;
    return 1;
}

/* ---------- 时间 ---------- */

uint64_t xtick_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return (uint64_t)time(NULL) * 1000;
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}
uint32_t xtick32_ms(void) { return (uint32_t)xtick_ms(); }
void xsleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

int xfile_mtime(const char *u8, struct tm *out)
{
    struct stat st;
    if (stat(u8, &st) != 0) return 0;
    struct tm tmv;
    if (!localtime_r(&st.st_mtime, &tmv)) return 0;
    *out = tmv;
    return 1;
}

/* ---------- 随机 / 清零 ---------- */

int xrandom(void *buf, size_t n)
{
    if (!buf || !n) return 0;
#ifdef __APPLE__
    arc4random_buf(buf, n);          /* 失败即abort，无返回值 */
    return 1;
#else
    size_t off = 0;
    while (off < n) {
        ssize_t r = getrandom((char *)buf + off, n - off, 0);
        if (r > 0) { off += (size_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        break;                       /* 内核太老等：落 /dev/urandom */
    }
    if (off == n) return 1;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return 0;
    while (off < n) {
        ssize_t r = read(fd, (char *)buf + off, n - off);
        if (r <= 0) { close(fd); return 0; }
        off += (size_t)r;
    }
    close(fd);
    return 1;
#endif
}

void xsecure_zero(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n && p) { *v++ = 0; n--; }
}

/* ---------- 线程与同步 ---------- */

void xmutex_init(XMutex *m) { pthread_mutex_init((pthread_mutex_t *)(void *)m, NULL); }
void xmutex_lock(XMutex *m) { pthread_mutex_lock((pthread_mutex_t *)(void *)m); }
void xmutex_unlock(XMutex *m) { pthread_mutex_unlock((pthread_mutex_t *)(void *)m); }
void xmutex_destroy(XMutex *m) { pthread_mutex_destroy((pthread_mutex_t *)(void *)m); }

struct XEvent {
    pthread_mutex_t m;
    pthread_cond_t c;
    int signalled;   /* 手动复位 */
};

XEvent *xevent_create(void)
{
    XEvent *e = (XEvent *)calloc(1, sizeof(XEvent));
    if (!e) return NULL;
    pthread_mutex_init(&e->m, NULL);
    pthread_cond_init(&e->c, NULL);
    return e;
}

int xevent_set(XEvent *e)
{
    if (!e) return 0;
    pthread_mutex_lock(&e->m);
    e->signalled = 1;
    pthread_cond_broadcast(&e->c);
    pthread_mutex_unlock(&e->m);
    return 1;
}

int xevent_wait(XEvent *e, unsigned timeout_ms)
{
    if (!e) return 0;
    struct timeval now;
    gettimeofday(&now, NULL);
    struct timespec abs;
    abs.tv_sec = now.tv_sec + timeout_ms / 1000;
    abs.tv_nsec = (long)(now.tv_usec + (long)(timeout_ms % 1000) * 1000) * 1000;
    if (abs.tv_nsec >= 1000000000L) { abs.tv_sec++; abs.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&e->m);
    int rc = 0;
    while (!e->signalled) {
        if (pthread_cond_timedwait(&e->c, &e->m, &abs) == ETIMEDOUT) break;
    }
    rc = e->signalled;
    pthread_mutex_unlock(&e->m);
    return rc;
}

void xevent_free(XEvent *e)
{
    if (!e) return;
    pthread_cond_destroy(&e->c);
    pthread_mutex_destroy(&e->m);
    free(e);
}

struct XThread {
    pthread_t tid;
    pthread_mutex_t m;
    int done;
};
typedef struct { XThreadFn fn; void *arg; XThread *owner; } TCtx;

static void *xthread_tramp(void *p)
{
    TCtx c = *(TCtx *)p;
    free(p);
    c.fn(c.arg);
    pthread_mutex_lock(&c.owner->m);
    c.owner->done = 1;               /* abandon 后 owner 仍存活（结构故意不回收） */
    pthread_mutex_unlock(&c.owner->m);
    return NULL;
}

XThread *xthread_create(XThreadFn fn, void *arg)
{
    XThread *t = (XThread *)calloc(1, sizeof(XThread));
    if (!t) return NULL;
    pthread_mutex_init(&t->m, NULL);
    TCtx *c = (TCtx *)malloc(sizeof(TCtx));
    if (!c) { pthread_mutex_destroy(&t->m); free(t); return NULL; }
    c->fn = fn; c->arg = arg; c->owner = t;
    if (pthread_create(&t->tid, NULL, xthread_tramp, c) != 0) {
        free(c);
        pthread_mutex_destroy(&t->m);
        free(t);
        return NULL;
    }
    return t;
}

int xthread_wait(XThread **slot, unsigned timeout_ms)
{
    if (!slot || !*slot) return 1;
    XThread *t = *slot;
    uint64_t deadline = xtick_ms() + timeout_ms;
    for (;;) {
        pthread_mutex_lock(&t->m);
        int done = t->done;
        pthread_mutex_unlock(&t->m);
        if (done) {
            pthread_join(t->tid, NULL);
            pthread_mutex_destroy(&t->m);
            free(t);
            *slot = NULL;
            return 1;
        }
        if (xtick_ms() >= deadline) return 0;   /* 超时：槽位保留，可再等或放弃 */
        xsleep_ms(15);
    }
}

void xthread_abandon(XThread **slot)
{
    /* POSIX：结构故意不回收——线程可能还活着，收尾时还要写 done（写进已释放内存就是 UAF）。
     * 每线程几十字节、放弃只发生在"进程正在退出"的路径上，泄漏量可忽略。 */
    if (slot) *slot = NULL;
}

int32_t xatomic_load32(const volatile int32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}
void xatomic_store32(volatile int32_t *p, int32_t v)
{
    __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}
int32_t xatomic_cas32(volatile int32_t *p, int32_t cmp, int32_t ex)
{
    int32_t expected = cmp;
    __atomic_compare_exchange_n((int32_t *)p, &expected, ex, 0,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;   /* 进入时的旧值（InterlockedCompareExchange 同语义） */
}
int32_t xatomic_xchg32(volatile int32_t *p, int32_t v)
{
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}
int32_t xatomic_inc32(volatile int32_t *p)
{
    return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST);
}
int32_t xatomic_dec32(volatile int32_t *p)
{
    return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST);
}

/* ---------- 网络 ---------- */

int xnet_init(void)
{
    static volatile int32_t once;
    if (xatomic_cas32(&once, 0, 1) != 0) return 0;
    signal(SIGPIPE, SIG_IGN);   /* 对端断开时 send 不能把进程带走 */
    return 0;
}

int xnet_pending(xsock ls, int ms)
{
    uint64_t deadline = xtick_ms() + (uint64_t)(ms < 0 ? 0 : ms);
    for (;;) {
        uint64_t now = xtick_ms();
        int remain = (int)(deadline > now ? deadline - now : 0);
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        struct timeval tv;
        tv.tv_sec = remain / 1000;
        tv.tv_usec = (remain % 1000) * 1000;
        int sr = select(ls + 1, &rf, NULL, NULL, &tv);   /* POSIX：nfds=最大fd+1 */
        if (sr > 0) return 1;
        if (sr == 0) return 0;
        if (errno == EINTR) {
            if (xtick_ms() >= deadline) return 0;
            continue;
        }
        return 0;
    }
}

int xnet_read_ready(const xsock *socks, unsigned char *ready, size_t count, int ms)
{
    struct pollfd entries[32];
    if (!count || count > sizeof entries / sizeof entries[0]) return 0;
    for (size_t i = 0; i < count; ++i) {
        entries[i].fd = socks[i];
        entries[i].events = POLLIN;
    }
    if (poll(entries, (nfds_t)count, ms) <= 0) return 0;
    for (size_t i = 0; i < count; ++i) ready[i] = entries[i].revents != 0;
    return 1;
}

int xnet_set_io_timeout(xsock s, int ms)
{
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv) != 0) return -1;
    if (setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv) != 0) return -1;
#ifdef SO_NOSIGPIPE
    {   /* macOS 没有 MSG_NOSIGNAL：按连接开 SO_NOSIGPIPE */
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&on, sizeof on);
    }
#endif
    return 0;
}

int xnet_send(xsock s, const void *buf, size_t len)
{
#ifdef MSG_NOSIGNAL
    return (int)send(s, buf, len, MSG_NOSIGNAL);
#else
    return (int)send(s, buf, len, 0);
#endif
}

int xnet_recv(xsock s, void *buf, size_t len)
{
    for (;;) {
        ssize_t r = recv(s, buf, len, 0);
        if (r < 0 && errno == EINTR) continue;
        return (int)r;
    }
}

/* ---------- Shell 动作 ---------- */

/* fork+exec 系的打开器：posix_spawnp 起进程并等它退出（xdg-open/open 都是
 * 派发完就退，阻塞毫秒级；僵尸也因此被回收）。 */
static int spawn_wait(char *const argv[])
{
    pid_t pid = -1;
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ) != 0) return 0;
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int xlaunch_url(const char *url)
{
    if (!url) return 0;
#ifdef __APPLE__
    char *argv[] = { "open", (char *)url, NULL };
#else
    char *argv[] = { "xdg-open", (char *)url, NULL };
#endif
    return spawn_wait(argv);
}

int xlaunch_path(const char *u8)
{
    if (!u8 || !u8[0]) return 0;
    uint64_t sz = 0;
    int is_dir = 0, is_link = 0;
    char target[1400];
    if (xstat(u8, &sz, &is_dir, &is_link) && !is_dir) {
        /* 文件：POSIX 没有"在管理器里选中"的通用做法——打开所在目录最接近 */
        snprintf(target, sizeof target, "%s", u8);
        char *slash = strrchr(target, '/');
        if (slash && slash != target) *slash = 0;
        else snprintf(target, sizeof target, "/");
        u8 = target;
    }
#ifdef __APPLE__
    char *argv[] = { "open", (char *)u8, NULL };
#else
    char *argv[] = { "xdg-open", (char *)u8, NULL };
#endif
    return spawn_wait(argv);
}

/* Trash 目录递归求和（/api/recycle 的口径：大小与条数都递归）。 */
static void trash_sum(const char *dir, int depth, uint64_t *bytes, uint64_t *count, int *first)
{
    if (depth > 32) return;
    XDir *d = xdir_open(dir);
    if (!d) return;
    XDirEnt e;
    while (xdir_next(d, &e) > 0) {
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0) continue;
        char *full = (char *)malloc(strlen(dir) + strlen(e.name) + 2);
        if (!full) continue;
        sprintf(full, "%s/%s", dir, e.name);
        if (e.is_dir && !e.is_link) {
            trash_sum(full, depth + 1, bytes, count, first);
        } else {
            uint64_t sz = 0;
            int id = 0, il = 0;
            xstat(full, &sz, &id, &il);
            *bytes += sz;
            (*count)++;
        }
        free(full);
    }
    xdir_close(d);
    (void)first;
}

static void home_dir(char *out, size_t n)
{
    const char *h = getenv("HOME");
    snprintf(out, n, "%s", (h && h[0]) ? h : "");
}

int xtrash_items(XTrashItem *out, int cap)
{
    if (!out || cap <= 0) return 0;
    char home[600], dir[800];
    home_dir(home, sizeof home);
    if (!home[0]) return 0;
#ifdef __APPLE__
    snprintf(dir, sizeof dir, "%s/.Trash", home);
#else
    snprintf(dir, sizeof dir, "%s/.local/share/Trash/files", home);
#endif
    uint64_t bytes = 0, count = 0;
    int first = 1;
    trash_sum(dir, 0, &bytes, &count, &first);
    memset(&out[0], 0, sizeof(out[0]));
    out[0].letter[0] = 0;          /* POSIX 不按卷分家：一项聚合，letter 空 */
    out[0].bytes = bytes;
    out[0].count = count;
    return 1;
}

int xtrash_query(uint64_t *bytes, uint64_t *count)
{
    XTrashItem it[4];
    int n = xtrash_items(it, 4);
    uint64_t b = 0, c = 0;
    for (int i = 0; i < n; i++) { b += it[i].bytes; c += it[i].count; }
    if (bytes) *bytes = b;
    if (count) *count = c;
    return 0;
}

int xtrash_open_bin(void)
{
    char home[600], dir[800];
    home_dir(home, sizeof home);
    if (!home[0]) return 0;
#ifdef __APPLE__
    snprintf(dir, sizeof dir, "%s/.Trash", home);
#else
    snprintf(dir, sizeof dir, "%s/.local/share/Trash", home);
#endif
    return xlaunch_path(dir);
}

/* ---------- 控制台与杂项 ---------- */

void xconsole_utf8(void) { /* POSIX 终端本就是字节流 */ }
void xconsole_title(const char *u8) { (void)u8; /* 无对应物 */ }

const char *xtemp_dir(void)
{
    static char buf[600] = "";
    if (!buf[0]) {
        const char *t = getenv("TMPDIR");
        if (!t || !t[0]) t = "/tmp";
        snprintf(buf, sizeof buf, "%s", t);
        size_t l = strlen(buf);
        if (l && buf[l - 1] != '/') { if (l + 1 < sizeof buf) { buf[l] = '/'; buf[l + 1] = 0; } }
    }
    return buf;
}

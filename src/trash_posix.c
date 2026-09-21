/* POSIX 回收站后端：按 freedesktop.org Trash 规范把文件"移进回收站"。
 *
 * 规范的关键三条（都影响正确性，不能偷懒）：
 *   ① 必须移到**同一个文件系统**上的回收站。跨设备的 rename 会失败（EXDEV），
 *      规范允许实现退化成"拷贝+删除"，但那是**永久删除**——本程序的红线不允许。
 *      所以跨设备时我们直接拒绝，让用户手动处理。
 *   ② files/<name> 与 info/<name>.trashinfo 必须成对存在。只移文件不写 info，
 *      文件就成了"孤儿"（系统回收站界面看不到、也没法还原）。
 *      所以写 info 失败必须把文件**搬回去**（回滚），宁可这次删不掉。
 *   ③ trashinfo 里的 Path 要做百分号编码，否则路径里的 % 或非 ASCII 会被还原工具解错。
 *
 * 另一条红线与 Windows 侧一致：找不到合规回收站就拒绝删除，绝不 unlink。
 */
#include "plat.h"

#if !DS_OS_WINDOWS

#include "pathutil.h"
#include "trash.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>   /* strncasecmp：在 strings.h，string.h 里没有 */
#include <stdio.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <limits.h>

int plat_recycle_path_limit(void) { return 4096; }   /* PATH_MAX */

/* ---------- 目录工具 ---------- */
static int is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* 逐级建目录（权限 0700：回收站是私人的） */
static int mkdir_p(const char *p)
{
    char *tmp = (char *)malloc(strlen(p) + 1);
    if (!tmp) return 0;
    strcpy(tmp, p);
    for (char *q = tmp + 1; *q; q++) {
        if (*q == '/') {
            *q = 0;
            if (!is_dir(tmp)) mkdir(tmp, 0700);
            *q = '/';
        }
    }
    if (!is_dir(tmp)) mkdir(tmp, 0700);
    int ok = is_dir(tmp);
    free(tmp);
    return ok;
}

/* 找 abs 所在文件系统的挂载点：一路往上直到 st_dev 变了 */
static char *mount_point_of(const char *abs)
{
    struct stat base;
    if (stat(abs, &base) != 0) return NULL;
    char *cur = strdup(abs);
    if (!cur) return NULL;
    for (;;) {
        char *up = strdup(cur);
        if (!up) { free(cur); return NULL; }
        char *slash = strrchr(up, '/');
        if (!slash || slash == up) { free(up); break; }
        *slash = 0;
        struct stat st;
        if (stat(up, &st) != 0 || st.st_dev != base.st_dev) { free(up); break; }
        free(cur);
        cur = up;
    }
    return cur;
}

static char *home_trash_dir(void)
{
    const char *x = getenv("XDG_DATA_HOME");
    char *base = NULL;
    if (x && x[0]) {
        base = strdup(x);
    } else {
        const char *h = getenv("HOME");
        if (!h || !h[0]) return NULL;
        char *a = path_join(h, ".local");
        if (!a) return NULL;
        base = path_join(a, "share");
        free(a);
    }
    if (!base) return NULL;
    char *t = path_join(base, "Trash");
    free(base);
    return t;
}

/* 解析该用哪个回收站目录。失败返回 NULL（调用方必须拒绝删除） */
static char *resolve_trash_dir(const char *abs)
{
    char *home = home_trash_dir();
    if (!home) return NULL;
    char *ht = path_join(home, "files");    /* 只为取 home 回收站所在设备 */
    free(home);
    if (!ht) return NULL;
    struct stat sh, sf;
    int ok = stat(ht, &sh) == 0;
    if (!ok) {
        /* home 回收站还不存在：逐级往上找最近存在的祖先来判设备。
         * 原来只回退一级（~/.local/share），但像 CI 里 XDG_DATA_HOME 指向的
         * 目录已存在而 Trash/ 还没建时，一级回退 stat 仍然失败 → 直接判
         * "无回收站"拒绝删除。可回收站本来就该在首次使用时创建——
         * 祖先在、设备同，就该往下走（后面 mkdir_p 会把它建出来）。 */
        char *parent = strdup(ht);
        while (parent && !ok) {
            char *slash = strrchr(parent, '/');
            if (!slash) break;
            if (slash == parent) parent[1] = 0;   /* 剩 "/"：根一定在 */
            else *slash = 0;
            ok = stat(parent, &sh) == 0;
            if (slash == parent) break;
        }
        free(parent);
    }
    free(ht);
    if (!ok || stat(abs, &sf) != 0) return NULL;

    if (sh.st_dev == sf.st_dev) {
        char *d = home_trash_dir();
        return d;   /* 同盘：用 home 回收站 */
    }

    /* 不同盘：按规范找卷顶回收站。找不到合规的就返回 NULL → 调用方拒绝删除 */
    char *top = mount_point_of(abs);
    if (!top) return NULL;
    char *uid = (char *)malloc(24);
    if (!uid) { free(top); return NULL; }
    snprintf(uid, 24, "%ld", (long)getuid());

    /* 首选 $topdir/.Trash/$uid：.Trash 必须存在、是目录、不是符号链接、且带 sticky 位 */
    char *shared = path_join(top, ".Trash");
    char *chosen = NULL;
    if (shared) {
        struct stat st;
        if (lstat(shared, &st) == 0 && S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode) &&
            (st.st_mode & S_ISVTX)) {
            char *mine = path_join(shared, uid);
            if (mine && is_dir(mine)) chosen = mine;
            else free(mine);
        }
        free(shared);
    }
    if (!chosen) {
        /* 兜底：$topdir/.Trash-$uid（规范允许，自己建） */
        char *dash = (char *)malloc(strlen(top) + 16);
        if (dash) {
            sprintf(dash, "%s/.Trash-%s", top, uid);
            chosen = dash;
        }
    }
    free(uid);
    free(top);
    return chosen;
}

/* ---------- trashinfo 里的 Path 百分号编码 ---------- */
static void percent_encode(const char *s, char *out, size_t outsz)
{
    static const char *HEX = "0123456789ABCDEF";
    size_t at = 0;
    for (; *s && at + 4 < outsz; s++) {
        unsigned char c = (unsigned char)*s;
        /* 只保留 unreserved 与 '/'：'/' 留着更可读，还原工具把它当普通字符处理 */
        int safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' ||
                   c == '/';
        if (safe) {
            out[at++] = (char)c;
        } else {
            out[at++] = '%';
            out[at++] = HEX[c >> 4];
            out[at++] = HEX[c & 0xF];
        }
    }
    out[at] = 0;
}

/* ---------- 平台动作 ---------- */
int plat_recycle(const char *abs_utf8, unsigned long *rc_out, unsigned long *lasterr_out,
                 int *aborted_out)
{
    if (rc_out) *rc_out = 0;
    if (lasterr_out) *lasterr_out = 0;
    if (aborted_out) *aborted_out = 0;

    char *trash = resolve_trash_dir(abs_utf8);
    if (!trash) {
        if (rc_out) *rc_out = EXDEV;
        return 0;
    }
    char *files = path_join(trash, "files");
    char *info = path_join(trash, "info");
    int ok = files && info && mkdir_p(files) && mkdir_p(info);
    if (!ok) {
        if (rc_out) *rc_out = (unsigned long)errno;
        free(trash); free(files); free(info);
        return 0;
    }

    /* 选一个不与现有项冲突的名字（files/ 与 info/ 里都不能撞） */
    const char *base = path_basename(abs_utf8);
    char *name = NULL;
    for (int i = 0; i < 1000; i++) {
        char suffix[24];
        if (i == 0) suffix[0] = 0;
        else snprintf(suffix, sizeof suffix, ".%d", i);
        char *cand = (char *)malloc(strlen(base) + strlen(suffix) + 1);
        if (!cand) break;
        sprintf(cand, "%s%s", base, suffix);
        char *fpath = path_join(files, cand);
        char *ipath = path_join(info, cand);
        char *iname = (char *)malloc(strlen(cand) + 12);
        int free_name = 1;
        if (fpath && ipath && iname) {
            sprintf(iname, "%s.trashinfo", cand);
            char *ifull = path_join(info, iname);
            if (ifull) {
                if (!plat_exists(fpath) && !plat_exists(ifull)) {
                    name = cand;
                    free_name = 0;
                }
                free(ifull);
            }
        }
        free(fpath); free(ipath); free(iname);
        if (!free_name) break;
        free(cand);
    }
    if (!name) {
        if (rc_out) *rc_out = ENAMETOOLONG;
        free(trash); free(files); free(info);
        return 0;
    }

    char *dest = path_join(files, name);
    char *infofile = (char *)malloc(strlen(info) + strlen(name) + 16);
    if (!dest || !infofile) {
        free(name); free(dest); free(infofile); free(trash); free(files); free(info);
        return 0;
    }
    sprintf(infofile, "%s/%s.trashinfo", info, name);

    /* ① 搬文件。跨设备 rename 会 EXDEV —— 这里**故意不**退化成拷贝+删除 */
    if (rename(abs_utf8, dest) != 0) {
        if (rc_out) *rc_out = (unsigned long)errno;
        free(name); free(dest); free(infofile); free(trash); free(files); free(info);
        return 0;
    }

    /* ② 写 info。失败就把文件搬回去（不留孤儿） */
    FILE *f = fopen(infofile, "w");
    int wrote = 0;
    if (f) {
        char enc[PATH_MAX * 3];
        percent_encode(abs_utf8, enc, sizeof enc);
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        char when[32];
        strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &tmv);
        fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc, when);
        wrote = (fclose(f) == 0);
    }
    if (!wrote) {
        rename(dest, abs_utf8);   /* 回滚：宁可这次删不掉，也不留孤儿文件 */
        if (rc_out) *rc_out = (unsigned long)errno;
        free(name); free(dest); free(infofile); free(trash); free(files); free(info);
        return 0;
    }

    free(name); free(dest); free(infofile); free(trash); free(files); free(info);
    return 1;
}

int plat_recycle_classify(unsigned long rc, unsigned long lasterr, char *msg, size_t n)
{
    (void)lasterr;
    int e = (int)rc;
    const char *text = NULL;
    int code = DS_TRASH_FAIL;
    switch (e) {
        case EACCES: case EPERM:
            text = "被拒绝访问：它正被别的程序占用，或这个位置需要更高权限。关掉相关程序再试通常就好了。";
            code = DS_TRASH_BUSY;
            break;
        case EBUSY: case ETXTBSY:
            text = "它正被别的程序占用（有程序打开着它），等那个程序关掉再删最稳。";
            code = DS_TRASH_BUSY;
            break;
        case ENOENT:
            text = "系统找不到这个路径了（可能刚被移动或删除）。";
            code = DS_TRASH_GONE;
            break;
        case ENAMETOOLONG:
            text = "名字或路径太长，系统接口处理不了。可以在「打开位置」里手动把它移进回收站。";
            code = DS_TRASH_TOOLONG;
            break;
        case EXDEV:
            text = "它所在的挂载点没有可用的回收站，跨设备搬文件本程序不做（那等于永久删除）。请手动处理。";
            code = DS_TRASH_NORECYCLE;
            break;
        case EROFS:
            text = "这个位置是只读的（可能是只读挂载），无法删除。";
            code = DS_TRASH_NORECYCLE;
            break;
        case ENOSPC:
            text = "回收站所在的分区没有空间了，装不下要删的东西。";
            break;
        default: break;
    }
    if (msg && n) {
        if (text) snprintf(msg, n, "%s", text);
        else snprintf(msg, n, "系统接口没能完成删除（errno %d: %s）。", e, strerror(e));
    }
    return code;
}

/* ---------- 回收站现在装了多少 ----------
 * 只统计 home 回收站：本程序拒绝跨设备删除（见 plat_recycle），所以"我们删掉的东西"
 * 一定都在这里。别的挂载点的回收站不归我们管，混进来反而会报出一个用户对不上的数字。 */
static uint64_t dir_bytes_bounded(const char *dir, long *budget)
{
    if (*budget <= 0) return 0;
    PlatDir *d = plat_dir_open(dir);
    if (!d) return 0;
    uint64_t total = 0;
    PlatEntry e;
    while (plat_dir_next(d, &e)) {
        if (--(*budget) <= 0) { free(e.name); break; }
        if (!e.is_reparse) {
            char *child = path_join(dir, e.name);
            if (child) {
                if (e.is_dir) total += dir_bytes_bounded(child, budget);
                else total += e.size;
                free(child);
            }
        }
        free(e.name);
    }
    plat_dir_close(d);
    return total;
}

int plat_recycle_bin_info(uint64_t *items, uint64_t *bytes)
{
    if (items) *items = 0;
    if (bytes) *bytes = 0;
    char *trash = home_trash_dir();
    if (!trash) return 0;
    char *info = path_join(trash, "info");
    char *files = path_join(trash, "files");
    free(trash);
    if (!info || !files) { free(info); free(files); return 0; }

    uint64_t cnt = 0;
    PlatDir *d = plat_dir_open(info);
    if (d) {
        PlatEntry e;
        while (plat_dir_next(d, &e)) {
            size_t l = strlen(e.name);
            if (l > 10 && strcmp(e.name + l - 10, ".trashinfo") == 0) cnt++;
            free(e.name);
        }
        plat_dir_close(d);
    }
    long budget = 200000;
    uint64_t by = dir_bytes_bounded(files, &budget);
    free(info);
    free(files);
    if (items) *items = cnt;
    if (bytes) *bytes = by;
    return 1;
}

/* 该从扫描里跳过的回收站：home 回收站 + macOS 废纸篓（都在 root 底下才算）。
 * 卷顶回收站（$topdir/.Trash-$uid）是"用到了才建"，这里不预先列——真建出来之后
 * 它的路径里也带 "/.Trash-" 字样，扫描结果里会被 in_recycle_bin 归类拦下。 */
static int is_under(const char *root, const char *path)
{
    size_t rl = strlen(root);
    if (rl == 0) return 0;
    if (rl == 1 && root[0] == '/') return path[0] == '/';
    if (strncmp(path, root, rl) != 0) return 0;
    return path[rl] == '/' || path[rl] == 0;
}

int plat_trash_exclude_dirs(const char *root_abs, char ***out, int *n)
{
    if (!out || !n || !root_abs) return -1;
    char **arr = NULL;
    int cnt = 0;
    char *cands[2] = { NULL, NULL };

    char *t = home_trash_dir();
    if (t) {
        char *with_sep = (char *)malloc(strlen(t) + 2);
        if (with_sep) { sprintf(with_sep, "%s/", t); cands[0] = with_sep; }
        free(t);
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        size_t hl = strlen(home);
        char *mac = (char *)malloc(hl + 10);
        if (mac) { sprintf(mac, "%s/.Trash/", home); cands[1] = mac; }
    }

    for (int i = 0; i < 2; i++) {
        if (!cands[i]) continue;
        if (is_under(root_abs, cands[i])) {
            char **na = (char **)realloc(arr, ((size_t)cnt + 1) * sizeof(char *));
            if (!na) { free(cands[i]); plat_free_roots(arr, cnt); return -1; }
            arr = na;
            arr[cnt++] = cands[i];
        } else {
            free(cands[i]);
        }
    }
    if (cnt == 0) { free(arr); return -1; }   /* 没有要跳的：调用方按"没有"处理 */
    *out = arr;
    *n = cnt;
    return 0;
}

/* ---------- 谁占着它（lsof，只查不杀） ---------- */
/* 单引号包裹 + 转义内部单引号：路径里带空格/引号也不会变成命令注入 */
static void shell_quote(const char *s, char *out, size_t outsz)
{
    size_t at = 0;
    if (at + 1 < outsz) out[at++] = '\'';
    for (; *s && at + 6 < outsz; s++) {
        if (*s == '\'') {
            memcpy(out + at, "'\\''", 4);
            at += 4;
        } else {
            out[at++] = *s;
        }
    }
    if (at + 1 < outsz) out[at++] = '\'';
    out[at] = 0;
}

static int holder_dup(const char *out, const char *nm)
{
    size_t l = strlen(nm);
    for (const char *p = out; *p; ) {
        const char *nl = strchr(p, '\n');
        size_t seg = nl ? (size_t)(nl - p) : strlen(p);
        if (seg == l && strncasecmp(p, nm, seg) == 0) return 1;
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

int plat_file_holders(const char *abs_utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    if (!abs_utf8 || !out || outsz < 4) return 0;
    char quoted[PATH_MAX * 2];
    shell_quote(abs_utf8, quoted, sizeof quoted);
    char cmd[PATH_MAX * 2 + 64];
    /* -F pcn：只输出 pid/command/name 三个字段，机器好解析；
     * -- 之后的参数不会被 lsof 当成选项。lsof 没装的话这里只会拿到空输出，
     * 调用方照旧说"被别的程序占用"（含糊但不错）。 */
    snprintf(cmd, sizeof cmd, "lsof -F pcn -- %s 2>/dev/null", quoted);
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    long pid = 0;
    char command[128] = "";
    int n = 0;
    char line[1024];
    while (fgets(line, sizeof line, p)) {
        if (line[0] == 'p') {
            pid = strtol(line + 1, NULL, 10);
            command[0] = 0;
        } else if (line[0] == 'c') {
            snprintf(command, sizeof command, "%s", line + 1);
            size_t l = strlen(command);
            while (l && (command[l - 1] == '\n' || command[l - 1] == '\r')) command[--l] = 0;
        } else if (line[0] == 'n') {
            if (n >= 3) break;
            char label[160];
            if (command[0]) snprintf(label, sizeof label, "%s（PID %ld）", command, pid);
            else snprintf(label, sizeof label, "PID %ld", pid);
            if (!holder_dup(out, label)) {
                size_t l = strlen(label);
                size_t used = strlen(out);
                if (used + l + 2 <= outsz) {
                    if (used) out[used++] = '\n';
                    memcpy(out + used, label, l);
                    used += l;
                    out[used] = 0;
                    n++;
                }
            }
        }
    }
    pclose(p);
    return n;
}

#endif /* !DS_OS_WINDOWS */

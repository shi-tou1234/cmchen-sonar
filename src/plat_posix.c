/* POSIX（Linux / macOS）实现平台层。
 *
 * 本机（Windows）编译不了这个文件，所以这里的取舍原则是"宁可保守"：
 *   · 只用 POSIX.1-2008 里最稳的那批接口（opendir/readdir/lstat/statvfs/pthread/popen），
 *     不用任何 Linux 或 macOS 独有的扩展（除 exe 路径与调试器检测这两处，各自带了 ifdef 与兜底）。
 *   · 能力缺失时返回"明确的失败"，绝不静默降级成更危险的行为。最典型的是回收站：
 *     按 freedesktop 规范找不到/建不出合规的回收站时，宁可删不掉，也不 unlink。
 *     这条红线和 Windows 侧完全一致（Windows 侧找不到 $Recycle.Bin 也是拒绝删除）。
 *   · 路径约定与 Windows 侧同一套：内存里 UTF-8 + '/'，POSIX 的字节串路径本来就符合，
 *     所以这里几乎没有"转换"代码——这正是当初把"路径一律 UTF-8"定成地基的回报。
 */
#include "plat.h"
#include "pathutil.h"
#include "netcompat.h"

#if !DS_OS_WINDOWS

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <pthread.h>
#include <signal.h>
#include <limits.h>
#include <ctype.h>

#if DS_OS_MACOS
#  include <mach-o/dyld.h>
#  include <sys/sysctl.h>
#  include <sys/proc.h>   /* struct kinfo_proc 与 P_TRACED：sysctl.h 不保证带进来 */
#endif

/* ==================== 线程 ====================
 * POSIX 没有"带超时的 join"（pthread_timedjoin_np 是 glibc 扩展，macOS 没有）。
 * 原实现"睡满 timeout 再 detach"有个致命缺陷：线程明明已经结束也返回 0（超时），
 * 而 webserver 的退出清理要见到 1 才肯清理——于是告别信/心跳超时后主循环
 * 无限重试 cleanup，服务永远退不出去（CI 的 bye_exits 红就是这么来的）。
 * 现在用 trampoline + 完成标志把契约（1=已结束 0=超时 -1=出错）做真。 */
typedef struct {
    pthread_t   th;
    PlatThreadFn fn;
    void       *arg;
    volatile int done;    /* trampoline 跑完业务函数后置 1 */
    volatile int owner;   /* 1=句柄方负责回收；0=已放弃，trampoline 自行 free */
} PosixThread;

static void *thread_trampoline(void *p)
{
    PosixThread *pt = (PosixThread *)p;
    pt->fn(pt->arg);
    __atomic_store_n(&pt->done, 1, __ATOMIC_RELEASE);
    if (__atomic_load_n(&pt->owner, __ATOMIC_ACQUIRE) == 0) free(pt);
    return NULL;
}

int plat_thread_start(PlatThread *t, PlatThreadFn fn, void *arg)
{
    if (!t) return 0;
    PosixThread *pt = (PosixThread *)malloc(sizeof *pt);
    if (!pt) return 0;
    pt->fn = fn;
    pt->arg = arg;
    pt->done = 0;
    pt->owner = 1;
    if (pthread_create(&pt->th, NULL, thread_trampoline, pt) != 0) {
        free(pt);
        return 0;
    }
    t->h = (intptr_t)pt;
    return 1;
}

/* 共同的"放弃"路径：置 owner=0 后线程结束时 trampoline 自己 free。
 * 之后绝不再碰 pt（竞态窗口里 trampoline 可能已经 free 了它）。 */
static void thread_abandon(PlatThread *t)
{
    PosixThread *pt = (PosixThread *)t->h;
    __atomic_store_n(&pt->owner, 0, __ATOMIC_RELEASE);
    pthread_detach(pt->th);
    t->h = 0;
}

void plat_thread_dispose(PlatThread *t)
{
    if (!t || !t->h) return;
    thread_abandon(t);
}

int plat_thread_join(PlatThread *t, int timeout_ms)
{
    if (!t || !t->h) return -1;
    PosixThread *pt = (PosixThread *)t->h;
    if (timeout_ms < 0) {
        int r = pthread_join(pt->th, NULL);
        t->h = 0;
        free(pt);
        return r == 0 ? 1 : -1;
    }
    int waited = 0;
    while (waited < timeout_ms) {
        if (__atomic_load_n(&pt->done, __ATOMIC_ACQUIRE)) {
            pthread_join(pt->th, NULL);   /* 已结束：立即返回 */
            t->h = 0;
            free(pt);
            return 1;
        }
        plat_sleep_ms(10);
        waited += 10;
    }
    thread_abandon(t);   /* 真超时：detach，资源由 trampoline 收尾 */
    return 0;
}

void plat_thread_detach(PlatThread *t)
{
    if (!t || !t->h) return;
    thread_abandon(t);
}

/* ==================== 互斥量 ==================== */
void plat_mutex_init(PlatMutex *m)    { if (m) pthread_mutex_init((pthread_mutex_t *)m->o, NULL); }
void plat_mutex_destroy(PlatMutex *m) { if (m) pthread_mutex_destroy((pthread_mutex_t *)m->o); }
void plat_mutex_lock(PlatMutex *m)    { if (m) pthread_mutex_lock((pthread_mutex_t *)m->o); }
void plat_mutex_unlock(PlatMutex *m)  { if (m) pthread_mutex_unlock((pthread_mutex_t *)m->o); }

/* ==================== 原子操作 ==================== */
long plat_atomic_cas(volatile long *p, long newv, long oldv)
{
    __atomic_compare_exchange_n(p, &oldv, newv, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return oldv;   /* 与 InterlockedCompareExchange 同语义：返回旧值 */
}
void plat_atomic_set(volatile long *p, long v) { __atomic_store_n(p, v, __ATOMIC_SEQ_CST); }
long plat_atomic_get(volatile long *p)         { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
long plat_atomic_add(volatile long *p, long v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }

int plat_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

/* ==================== 时间 ==================== */
uint64_t plat_now_ms(void)
{
    struct timespec ts;
#if DS_OS_MACOS
    /* macOS 老版本没有 CLOCK_MONOTONIC_RAW，CLOCK_MONOTONIC 足够 */
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

void plat_sleep_ms(int ms)
{
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* ==================== 路径 ==================== */
int plat_path_is_abs(const char *p) { return p && p[0] == '/'; }

/* 词法归一化：拆成段、消掉 "." 与 ".."，不碰符号链接（与 Windows 的 GetFullPathNameW 同语义）。
 * 特意不用 realpath()：它会解析符号链接，会让"扫描一个软链目录"的绝对路径变样。 */
static char *lexical_normalize(const char *abs)
{
    size_t n = strlen(abs);
    char **segs = (char **)calloc(n / 2 + 2, sizeof(char *));
    if (!segs) return NULL;
    int ns = 0;
    char *work = (char *)malloc(n + 1);
    if (!work) { free(segs); return NULL; }
    memcpy(work, abs, n + 1);
    for (char *tok = strtok(work, "/"); tok; tok = strtok(NULL, "/")) {
        if (!strcmp(tok, ".")) continue;
        if (!strcmp(tok, "..")) { if (ns > 0) ns--; continue; }
        segs[ns++] = tok;
    }
    size_t need = 2;
    for (int i = 0; i < ns; i++) need += strlen(segs[i]) + 1;
    char *out = (char *)malloc(need);
    if (out) {
        size_t at = 0;
        for (int i = 0; i < ns; i++) {
            out[at++] = '/';
            size_t l = strlen(segs[i]);
            memcpy(out + at, segs[i], l);
            at += l;
        }
        if (ns == 0) out[at++] = '/';
        out[at] = 0;
    }
    free(work);
    free(segs);
    return out;
}

char *plat_abs_path(const char *p)
{
    if (!p || !p[0]) return NULL;
    char *joined = NULL;
    if (p[0] == '/') {
        joined = (char *)malloc(strlen(p) + 1);
        if (joined) strcpy(joined, p);
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) return NULL;
        joined = path_join(cwd, p);
    }
    if (!joined) return NULL;
    char *out = lexical_normalize(joined);
    free(joined);
    if (!out) return NULL;
    path_strip_trailing_sep(out);
    return out;
}

int plat_path_is_root(const char *abs_utf8)
{
    return abs_utf8 && abs_utf8[0] == '/' && abs_utf8[1] == 0;
}

void plat_path_native(char *p) { (void)p; }   /* POSIX 本来就是 '/' */

/* ==================== 目录枚举 ==================== */
struct PlatDir {
    DIR *d;
    char *path;   /* 目录自身的绝对路径，用来拼子项去做 lstat */
    size_t plen;
    int errored;  /* 结束是因为读错（权限/IO），而不是读完了 */
};

PlatDir *plat_dir_open(const char *dir_utf8)
{
    if (!dir_utf8 || !dir_utf8[0]) return NULL;
    DIR *d = opendir(dir_utf8);
    if (!d) return NULL;
    PlatDir *pd = (PlatDir *)calloc(1, sizeof(PlatDir));
    if (!pd) { closedir(d); return NULL; }
    pd->d = d;
    size_t l = strlen(dir_utf8);
    pd->path = (char *)malloc(l + 2);
    if (!pd->path) { closedir(d); free(pd); return NULL; }
    memcpy(pd->path, dir_utf8, l);
    pd->plen = l;
    if (l > 0 && dir_utf8[l - 1] != '/') pd->path[pd->plen++] = '/';
    pd->path[pd->plen] = 0;
    return pd;
}

int plat_dir_next(PlatDir *d, PlatEntry *out)
{
    if (!d || !out) return 0;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d->d);
        if (!e) {
            /* errno 非 0 = 读错了（权限/IO），不是读完 */
            if (errno != 0) d->errored = 1;
            return 0;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;

        size_t nl = strlen(e->d_name);
        char *full = (char *)malloc(d->plen + nl + 1);
        if (!full) return 0;
        memcpy(full, d->path, d->plen);
        memcpy(full + d->plen, e->d_name, nl + 1);

        /* 先看 d_type：目录不需要 stat（扫描器不用目录的 size），符号链接更不需要。
         * 只有"普通文件"才为了拿大小付一次 lstat —— 这是 POSIX 侧省下最多系统调用的地方。 */
        int is_dir = 0, is_rep = 0, need_stat = 1, is_other = 0;
        uint64_t size = 0;
#ifdef DT_DIR
        if (e->d_type == DT_DIR)      { is_dir = 1; need_stat = 0; }
        else if (e->d_type == DT_LNK) { is_rep = 1;  need_stat = 0; }
        else if (e->d_type == DT_REG) { need_stat = 1; }
        else if (e->d_type != DT_UNKNOWN) { is_other = 1; need_stat = 0; }  /* 管道/设备/socket */
#endif
        if (is_other) { free(full); continue; }   /* 不是目录、不是链接、也不是普通文件：跳过 */

        if (need_stat) {
            struct stat st;
            if (lstat(full, &st) != 0) { free(full); continue; }
            if (S_ISDIR(st.st_mode)) is_dir = 1;
            else if (S_ISLNK(st.st_mode)) is_rep = 1;
            else if (!S_ISREG(st.st_mode)) { free(full); continue; }
            size = (uint64_t)st.st_size;
        }
        free(full);

        char *nm = (char *)malloc(nl + 1);
        if (!nm) return 0;
        memcpy(nm, e->d_name, nl + 1);
        out->name = nm;
        out->size = size;
        out->is_dir = is_dir;
        out->is_reparse = is_rep;
        return 1;
    }
}

int plat_dir_error(const PlatDir *d) { return d ? d->errored : 0; }

void plat_dir_close(PlatDir *d)
{
    if (!d) return;
    if (d->d) closedir(d->d);
    free(d->path);
    free(d);
}

/* ==================== 文件系统 ==================== */
int plat_stat(const char *utf8, uint64_t *size, int *is_dir, int *is_reparse)
{
    struct stat st;
    if (lstat(utf8, &st) != 0) return 0;
    if (size) *size = S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
    if (is_dir) *is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
    if (is_reparse) *is_reparse = S_ISLNK(st.st_mode) ? 1 : 0;
    return 1;
}

int plat_exists(const char *utf8) { struct stat st; return lstat(utf8, &st) == 0; }

FILE *plat_fopen(const char *utf8, const char *mode) { return fopen(utf8, mode); }

int plat_fseek(FILE *f, uint64_t off) { return fseeko(f, (off_t)off, SEEK_SET) == 0; }
uint64_t plat_ftell(FILE *f)          { off_t p = ftello(f); return p < 0 ? 0 : (uint64_t)p; }

int plat_mkdir(const char *utf8) { return mkdir(utf8, 0755) == 0 || errno == EEXIST; }
int plat_rmdir(const char *utf8) { return rmdir(utf8) == 0; }
int plat_unlink(const char *utf8) { return unlink(utf8) == 0; }

int plat_rename_replace(const char *from_utf8, const char *to_utf8)
{
    return rename(from_utf8, to_utf8) == 0;
}

int plat_clear_readonly(const char *utf8)
{
    /* POSIX 的"只读"是权限位而不是属性位：给属主补上写位。
     * 与 Windows 侧同一条思路（只读是删不掉的头号原因），但改的是 mode 不是 attributes。 */
    struct stat st;
    if (lstat(utf8, &st) != 0) return 0;
    if (st.st_mode & S_IWUSR) return 0;
    return chmod(utf8, st.st_mode | S_IWUSR) == 0;
}

int plat_file_id(const char *utf8, uint64_t out[2])
{
    struct stat st;
    if (lstat(utf8, &st) != 0) return 0;
    out[0] = (uint64_t)st.st_dev;
    out[1] = (uint64_t)st.st_ino;
    return 1;
}

/* ==================== 卷 / 盘 ==================== */
int plat_fixed_roots(char ***out, int *n)
{
    /* POSIX 没有"盘符"这个概念。这里只给一个 "/"，语义是"从根扫整个文件系统"。
     * 挂载点枚举（getmntent / getfsstat）会引入"要不要跨挂载点"的策略问题，
     * 而且各发行版行为不一；留给用户用「自定义扫描」指定目录更诚实。 */
    if (!out || !n) return -1;
    char **arr = (char **)malloc(sizeof(char *));
    if (!arr) return -1;
    arr[0] = (char *)malloc(2);
    if (!arr[0]) { free(arr); return -1; }
    strcpy(arr[0], "/");
    *out = arr;
    *n = 1;
    return 0;
}

void plat_free_roots(char **roots, int n)
{
    if (!roots) return;
    for (int i = 0; i < n; i++) free(roots[i]);
    free(roots);
}

int plat_quick_plan(char **root_out, char ***excluded_out, int *nexcluded_out)
{
    /* 快速扫描 = 从 / 开始，但跳过系统目录。
     * 为什么这么定：Windows 侧"快速"的语义是"扫用户真正能清的地方，跳过系统"；
     * POSIX 上对应的就是这几个目录——它们要么是内核的虚拟文件系统（/proc /sys /dev /run，
     * 扫了会读到一堆大小恒为 0 的假文件、还可能卡在设备上），要么是系统本体
     * （/usr /var/lib /boot /snap），清理它们只有包管理器一条正路。
     * 注意这是"快速"模式的策略；「全盘扫描」在这些平台上也是从 / 开始、但**不跳过**这些目录，
     * 让用户能看到完整的占用分布（全盘扫描的语义是"全"，不该替他做主）。 */
    static const char *const QUICK_EXCLUDED[] = {
        "/proc/", "/sys/", "/dev/", "/run/",
        "/usr/", "/boot/", "/snap/", "/var/lib/"
    };
    if (!root_out) return -1;
    char *root = (char *)malloc(2);
    if (!root) return -1;
    strcpy(root, "/");
    *root_out = root;
    if (excluded_out && nexcluded_out) {
        int n = (int)(sizeof(QUICK_EXCLUDED) / sizeof(QUICK_EXCLUDED[0]));
        char **ex = (char **)calloc((size_t)n, sizeof(char *));
        if (!ex) { free(root); *root_out = NULL; return -1; }
        for (int i = 0; i < n; i++) {
            ex[i] = (char *)malloc(strlen(QUICK_EXCLUDED[i]) + 1);
            if (!ex[i]) { plat_free_roots(ex, i); free(root); *root_out = NULL; return -1; }
            strcpy(ex[i], QUICK_EXCLUDED[i]);
        }
        *excluded_out = ex;
        *nexcluded_out = n;
    }
    return 0;
}

int plat_volume_space(const char *root_utf8, uint64_t *total, uint64_t *free_bytes)
{
    struct statvfs vfs;
    if (statvfs(root_utf8, &vfs) != 0) return 0;
    uint64_t bs = vfs.f_frsize ? (uint64_t)vfs.f_frsize : (uint64_t)vfs.f_bsize;
    if (total) *total = bs * (uint64_t)vfs.f_blocks;
    if (free_bytes) *free_bytes = bs * (uint64_t)vfs.f_bavail;
    return 1;
}

/* ---------- 回收站（freedesktop.org Trash 规范） ----------
 * 规范要点：文件必须移到"同一个文件系统上"的回收站里（跨文件系统的 move 会退化成拷贝，
 * 大文件会卡很久甚至失败）。所以优先用 home 回收站，仅当目标与 home 不同盘时才去找
 * 卷顶回收站 $topdir/.Trash/$uid 或 $topdir/.Trash-$uid。
 * 找不到合规回收站就返回 0 —— 调用方必须拒绝删除。 */
static const char *home_dir(void)
{
    const char *h = getenv("HOME");
    if (h && h[0]) return h;
    return NULL;
}

/* $XDG_DATA_HOME（默认 ~/.local/share）——回收站就建在它下面的 Trash/ */
static char *xdg_data_home(void)
{
    const char *x = getenv("XDG_DATA_HOME");
    if (x && x[0]) return strdup(x);
    const char *h = home_dir();
    if (!h) return NULL;
    char *p = path_join(h, ".local");
    if (!p) return NULL;
    char *q = path_join(p, "share");
    free(p);
    return q;
}

int plat_path_recyclable(const char *abs_utf8, char *why, size_t whyn)
{
    if (why && whyn) why[0] = 0;
    char *dh = xdg_data_home();
    if (!dh) {
        if (why) snprintf(why, whyn, "找不到你的主目录（HOME 没设置），没法确定回收站在哪儿。本程序不提供直接删除。");
        return 0;
    }
    struct stat sd, sf;
    int have = stat(dh, &sd) == 0 && stat(abs_utf8, &sf) == 0;
    free(dh);
    if (!have) {
        if (why) snprintf(why, whyn, "这个路径读不到（可能刚被移动或删掉）。");
        return 0;
    }
    if (sd.st_dev != sf.st_dev) {
        if (why) snprintf(why, whyn,
            "这个位置在另一个挂载点上（移动盘/网络盘/单独挂载的分区），它的回收站要么不存在、"
            "要么要跨设备搬文件。本程序不提供直接删除——宁可删不掉，也不会真的毁掉东西。"
            "想清空它请手动删除。");
        return 0;
    }
    return 1;
}

/* ==================== 其它系统能力 ==================== */
int plat_open_path(const char *abs_utf8)
{
    pid_t pid = fork();
    if (pid == 0) {
        /* 子进程：把 stdout/stderr 丢掉，别污染我们的控制台输出（验收脚本靠它判读） */
        freopen("/dev/null", "w", stdout);
        freopen("/dev/null", "w", stderr);
#if DS_OS_MACOS
        execlp("open", "open", abs_utf8, (char *)NULL);
#else
        execlp("xdg-open", "xdg-open", abs_utf8, (char *)NULL);
#endif
        _exit(127);
    }
    if (pid < 0) return 0;
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

int plat_open_url(const char *url_utf8)
{
    pid_t pid = fork();
    if (pid == 0) {
        freopen("/dev/null", "w", stdout);
        freopen("/dev/null", "w", stderr);
#if DS_OS_MACOS
        execlp("open", "open", url_utf8, (char *)NULL);
#else
        execlp("xdg-open", "xdg-open", url_utf8, (char *)NULL);
#endif
        _exit(127);
    }
    if (pid < 0) return 0;
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

char *plat_exe_path(void)
{
#if DS_OS_MACOS
    char buf[PATH_MAX];
    uint32_t sz = sizeof buf;
    if (_NSGetExecutablePath(buf, &sz) != 0) return NULL;
    return plat_abs_path(buf);
#else
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return NULL;
    buf[n] = 0;
    return strdup(buf);
#endif
}

void plat_hide_console(void) { /* POSIX 没有控制台窗口概念 */ }

void plat_console_init(const char *title)
{
    (void)title;   /* 终端本来就是 UTF-8，标题也不是我们能定的 */
}

char *plat_temp_dir(void)
{
    const char *t = getenv("TMPDIR");
    if (!t || !t[0]) t = "/tmp";
    size_t l = strlen(t);
    char *out = (char *)malloc(l + 2);
    if (!out) return NULL;
    memcpy(out, t, l);
    if (l == 0 || out[l - 1] != '/') out[l++] = '/';
    out[l] = 0;
    return out;
}

int plat_mtime_str(const char *utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    struct stat st;
    if (stat(utf8, &st) != 0) return 0;
    struct tm tmv;
    localtime_r(&st.st_mtime, &tmv);
    if (out) strftime(out, outsz, "%Y-%m-%d %H:%M", &tmv);
    return 1;
}

int plat_random_bytes(void *buf, size_t n)
{
    if (!buf || n == 0) return 0;
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return 0;
    size_t got = fread(buf, 1, n, f);
    fclose(f);
    return got == n;
}

int plat_open_recycle_bin(void)
{
    /* POSIX 没有"回收站"这个系统虚拟文件夹，能打开的就是回收站目录本身。
     * 注意这里用 plat_stat 而不是某个叫 is_dir 的本地助手——那个助手是 trash_posix.c
     * 里的 static，在这个文件里根本看不见（这就是 v2.0.1 让 ubuntu/macOS 构建全红的原因：
     * 隐式声明，本地编不到所以没人发现）。 */
    const char *h = getenv("HOME");
    if (!h || !h[0]) return 0;
    char *cands[2];
    size_t n = 0;
    char *a = path_join(h, ".local/share/Trash");
    char *b = path_join(h, ".Trash");
    if (a) cands[n++] = a;
    if (b) cands[n++] = b;
    int ok = 0;
    for (size_t i = 0; i < n; i++) {
        int isdir = 0;
        if (plat_stat(cands[i], NULL, &isdir, NULL) && isdir) {
            ok = plat_open_path(cands[i]);
            break;
        }
    }
    for (size_t i = 0; i < n; i++) free(cands[i]);
    return ok;
}

/* ==================== 反调试 ==================== */
/* 说明（如实）：POSIX 侧的这道门比 Windows 侧浅得多——只查"有没有被 ptrace 附着"，
 * 不查硬件断点、也不扫逆向工具进程名（那需要遍历 /proc 或调 sysctl，误判面更大）。
 * 换句话说：这个程序的"防扒界面源码"在 macOS/Linux 上是明显弱于 Windows 的。
 * 内嵌资源仍然是 AES-256 加密 + 按资源名派生的掩码，静态扒不出明文；弱的是"动态防调试"。 */
int plat_debugger_present(void)
{
    if (getenv("DS_NO_TOOL_SCAN")) return 0;
#if DS_OS_MACOS
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
    struct kinfo_proc info;
    size_t sz = sizeof info;
    memset(&info, 0, sizeof info);
    if (sysctl(mib, 4, &info, &sz, NULL, 0) != 0) return 0;
    return (info.kp_proc.p_flag & P_TRACED) != 0;
#else
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    int traced = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "TracerPid:", 10) == 0) {
            long pid = strtol(line + 10, NULL, 10);
            traced = (pid != 0);
            break;
        }
    }
    fclose(f);
    return traced;
#endif
}

void plat_hide_thread_from_debugger(void) { /* POSIX 无对应能力 */ }

/* ==================== 网络（见 netcompat.h） ==================== */
int plat_net_startup(void)
{
    /* 关键：忽略 SIGPIPE。POSIX 的 send 撞上"对端已关闭"会给进程发 SIGPIPE，
     * 默认动作是直接杀死进程——Windows 的 send 只返回一个错误码，所以那边没这个问题。
     * 不忽略的话，用户关掉页面那一瞬间程序可能就没了。 */
    signal(SIGPIPE, SIG_IGN);
    return 1;
}

void plat_net_cleanup(void) { }

int plat_net_set_reuseaddr(plat_socket s)
{
    int one = 1;
    return setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == 0;
}

int plat_net_set_timeout(plat_socket s, int ms)
{
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv) == 0 &&
           setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv) == 0;
}

int plat_net_select_nfds(plat_socket s) { return (int)s + 1; }   /* POSIX 必须给 max+1 */

int plat_net_err_wouldblock(int e) { return e == EINTR || e == EAGAIN || e == EWOULDBLOCK; }

#endif /* !DS_OS_WINDOWS */

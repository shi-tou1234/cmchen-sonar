/* 平台抽象层：全工程**唯一**允许出现 #ifdef _WIN32 的地方（其余文件只调 plat_*）。
 *
 * 设计约定：
 *   1) 内存里的路径一律 UTF-8、一律 '/' 分隔符。只有真正调系统 API 的那一刻才转成本地形式
 *      （Windows 转 UTF-16 与 '\'；POSIX 原样就是字节串）。这条约定从 v1.0 就是这个项目
 *      的地基，移植时一个字都不用改，所以移植成本主要落在"系统能力"而不是"路径"上。
 *   2) 每个能力都是"一问一答"的窄接口，不暴露任何平台类型（没有 HANDLE/WCHAR/FILE* 之外的
 *      东西泄漏到调用方）。唯一例外是 plat_fopen 返回 FILE*，因为标准库本来就是可移植的。
 *   3) 能力缺失时返回"明确的失败"，绝不静默降级成更危险的行为——最典型的是回收站：
 *      POSIX 侧没有可用回收站时宁可删不掉，也不退化成 unlink（和 Windows 侧同一条红线）。
 */
#ifndef PLAT_H
#define PLAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#if defined(_WIN32)
#  define DS_OS_WINDOWS 1
#elif defined(__APPLE__)
#  define DS_OS_MACOS 1
#else
#  define DS_OS_LINUX 1
#endif

/* ==================== 线程 ==================== */
#if DS_OS_WINDOWS
#  define DS_THREAD_RET    unsigned long   /* 与 LPTHREAD_START_ROUTINE 的返回类型逐字一致 */
#  define DS_THREAD_CALL   __stdcall
#  define DS_THREAD_RETURN 0
#else
#  define DS_THREAD_RET    void *
#  define DS_THREAD_CALL
#  define DS_THREAD_RETURN NULL
#endif

typedef DS_THREAD_RET (DS_THREAD_CALL *PlatThreadFn)(void *);

/* 线程句柄：Windows 存 HANDLE，POSIX 存 pthread_t。用 intptr_t 保证两边的宽度都够 */
typedef struct { intptr_t h; } PlatThread;

int  plat_thread_start(PlatThread *t, PlatThreadFn fn, void *arg);
/* 释放句柄本身，不等线程结束（Windows 的 CloseHandle 语义） */
void plat_thread_dispose(PlatThread *t);
/* 等线程结束：1=已结束 0=超时 -1=出错 */
int  plat_thread_join(PlatThread *t, int timeout_ms);
/* 放手不管（POSIX detach；Windows 本来就不需要 join） */
void plat_thread_detach(PlatThread *t);

/* ==================== 互斥量 ==================== */
/* 不透明存储：容得下 CRITICAL_SECTION(40B) 与 pthread_mutex_t(Linux 40B / macOS 64B)。
 * 8 个 unsigned long long = 64 字节 + 8 字节对齐，两边都够。 */
typedef struct { unsigned long long o[8]; } PlatMutex;

void plat_mutex_init(PlatMutex *m);
void plat_mutex_destroy(PlatMutex *m);
void plat_mutex_lock(PlatMutex *m);
void plat_mutex_unlock(PlatMutex *m);

/* ==================== 原子操作 ==================== */
/* 语义与 Win32 Interlocked 对齐：CAS 返回**旧值**，调用方拿旧值判断是否抢到 */
long plat_atomic_cas(volatile long *p, long newv, long oldv);
void plat_atomic_set(volatile long *p, long v);
long plat_atomic_get(volatile long *p);
/* 原子自增并返回**自增前**的值（工作池抢任务用） */
long plat_atomic_add(volatile long *p, long v);
/* 可用 CPU 核数（至少 1）；工作池按它决定开几个线程 */
int  plat_cpu_count(void);

/* ==================== 时间 ==================== */
uint64_t plat_now_ms(void);   /* 单调时钟，只用于算差值 */
void     plat_sleep_ms(int ms);

/* ==================== 路径 ==================== */
int   plat_path_is_abs(const char *p);
/* 绝对化 + 规范化：返回 malloc 的 UTF-8、'/' 风格、去掉尾部分隔符（根除外）。失败 NULL */
char *plat_abs_path(const char *p);
/* 是不是"根"（Windows "C:" / "C:/"；POSIX "/"）——这种路径永远不许删 */
int   plat_path_is_root(const char *abs_utf8);
/* 就地转成本地分隔符（Windows 转 '\\'；POSIX 无操作） */
void  plat_path_native(char *p);

/* ==================== 目录枚举 ==================== */
typedef struct {
    char    *name;        /* malloc 的 UTF-8 文件名（不含路径）；调用方负责 free */
    uint64_t size;        /* 文件字节数；目录为 0 */
    int      is_dir;
    int      is_reparse;  /* 符号链接 / junction / mount point：扫描必须跳过，防无限递归 */
} PlatEntry;

typedef struct PlatDir PlatDir;

PlatDir *plat_dir_open(const char *dir_utf8);            /* 失败 NULL（无权限、不存在…） */
int      plat_dir_next(PlatDir *d, PlatEntry *out);      /* 1=取到 0=结束或读错 */
/* 上一次 plat_dir_next 返回 0 是因为"读错了"（权限/IO）而不是"读完了"。
 * 扫描器靠它区分"空目录"和"打不开的目录"——后者要计入 denied，两者口径不能混。 */
int      plat_dir_error(const PlatDir *d);
void     plat_dir_close(PlatDir *d);                     /* 释放迭代器与内部缓冲 */

/* ==================== 文件系统 ==================== */
int   plat_stat(const char *utf8, uint64_t *size, int *is_dir, int *is_reparse);
int   plat_exists(const char *utf8);
FILE *plat_fopen(const char *utf8, const char *mode);    /* 按 UTF-8 路径开文件 */
int   plat_fseek(FILE *f, uint64_t off);                 /* 支持 >2GB 的定位 */
uint64_t plat_ftell(FILE *f);
int   plat_mkdir(const char *utf8);
int   plat_rmdir(const char *utf8);
int   plat_unlink(const char *utf8);
int   plat_rename_replace(const char *from_utf8, const char *to_utf8);
int   plat_clear_readonly(const char *utf8);
/* 同一份数据的唯一标识（Windows 卷序列号+文件索引；POSIX st_dev+st_ino）。
 * 用于去重的硬链接识别：同 id = 同一份数据，不能算成"可以省下的空间"。成功 1 */
int   plat_file_id(const char *utf8, uint64_t out[2]);

/* ==================== 卷 / 盘 ==================== */
/* 枚举本地固定盘根：Windows = 全部 DRIVE_FIXED 盘符；POSIX = 一个 "/"。
 * 成功返回 malloc 的数组与个数（调用方 plat_free_roots），失败 -1 */
int  plat_fixed_roots(char ***out, int *n);
void plat_free_roots(char **roots, int n);
/* quick 模式的"扫哪里 / 跳哪里"：Windows = C:\ 但整棵跳过 C:\Windows\；
 * POSIX = / 但跳过系统目录（/proc /sys /dev /usr /var/lib…）。
 * 这是平台策略而不是算法，所以放在平台层；成功返回 malloc 的 root 与 excluded 数组，
 * 调用方用 plat_free_roots 释放两个数组（excluded 也可为 NULL）。 */
int  plat_quick_plan(char **root_out, char ***excluded_out, int *nexcluded_out);
/* 卷容量：总字节与可用字节。成功 1 */
int  plat_volume_space(const char *root_utf8, uint64_t *total, uint64_t *free_bytes);
/* 这个路径所在卷有没有可用回收站。没有就返回 0 并给理由——调用方必须拒绝删除，
 * 绝不允许退化成"永久删除" */
int  plat_path_recyclable(const char *abs_utf8, char *why, size_t whyn);

/* ==================== 回收站 / 占用者 ==================== */
/* 移进回收站。返回 1=成功，0=失败（原始错误码写进 rc_out/lasterr_out，可为 NULL；
 * aborted_out 收"用户/系统中途放弃"）。这是**唯一**允许的删除方式：绝不允许退化成
 * 直接 unlink —— 调用方（trash.c）拿到 0 只会如实报错，不会去删。 */
int plat_recycle(const char *abs_utf8, unsigned long *rc_out, unsigned long *lasterr_out,
                 int *aborted_out);
/* 回收站接口能接受的最长路径：Windows 260（shell 的老限制），POSIX 4096（PATH_MAX）。
 * 超过就提前说清楚，而不是让系统接口回一个含糊的失败。 */
int plat_recycle_path_limit(void);
/* 把平台原始错误码翻译成人话，并归到 trash.h 的 DsTrashCode（返回值即该枚举值）。
 * 放在平台层是因为"什么算被占用"两边完全不同：Windows 看 DE_xxx / ERROR_SHARING_VIOLATION，
 * POSIX 看 errno 的 EACCES/EBUSY/ETXTBSY。 */
int plat_recycle_classify(unsigned long rc, unsigned long lasterr, char *msg, size_t msgsz);
/* 回收站里现在有多少项、多少字节。拿不到返回 0（调用方照旧说"读不到"） */
int plat_recycle_bin_info(uint64_t *items, uint64_t *bytes);
/* 该从扫描里跳过的回收站路径前缀（绝对形式，可多个）。
 * 为什么必须跳过而不是事后过滤：用户把东西移进回收站，就是认为它"已经删了"；
 * 扫描再把它算进总大小和占用排行，用户看到的就是"我明明删了它还在"——最伤信任的一种表现。
 * Windows = "<root>/$Recycle.Bin/"；POSIX = home 回收站与卷顶回收站。 */
int plat_trash_exclude_dirs(const char *root_abs, char ***out, int *n);
/* 谁占着这个路径：进程名（可带 PID）写进 out，'\n' 分隔，最多 3 条、同名去重。
 * 只查不杀。查不到返回 0 */
int plat_file_holders(const char *abs_utf8, char *out, size_t outsz);

/* ==================== 其它系统能力 ==================== */
int   plat_pick_dir(const char *start_utf8, char **out_utf8, char *msg, size_t msgsz);
int   plat_open_path(const char *abs_utf8);   /* 资源管理器 / Finder / xdg-open */
int   plat_open_url(const char *url_utf8);    /* 系统默认浏览器 */
char *plat_exe_path(void);                    /* malloc 的可执行文件完整路径 */

/* ==================== 密码学 ==================== */
/* 全平台共用同一份 C 实现（src/crypto.c），不再依赖 Windows BCrypt：
 * 这样"资源加解密"这条链在 Windows 上被整套断言验过，就等于在 macOS/Linux 上也验过了。 */
void plat_sha256(const void *data, size_t len, unsigned char out[32]);
/* AES-256-CBC 解密。**不做去填充**：内嵌资源用的是零填充，长度由资源表里的 plain_len 决定。
 * out 至少 ctlen 字节。成功 1 */
int  plat_aes256_cbc_decrypt(const unsigned char key[32], const unsigned char iv[16],
                             const unsigned char *ct, size_t ctlen, unsigned char *out);
/* 不会被编译器优化掉的擦除 */
void plat_secure_zero(void *p, size_t n);
/* 密码学安全的随机字节（令牌用）。用各平台自带的系统随机源：
 * Windows = BCryptGenRandom；POSIX = /dev/urandom。成功 1 */
int  plat_random_bytes(void *buf, size_t n);

/* ==================== 杂项 ==================== */
/* 隐藏控制台窗口（Windows 双击场景）；POSIX 无操作 */
void plat_hide_console(void);
/* 控制台初始化：Windows 设输出代码页为 UTF-8 并改标题（否则 SERVE 行里的中文路径乱码）；
 * POSIX 无操作（终端本来就是 UTF-8）。title 可为 NULL */
void plat_console_init(const char *title);
/* 临时目录（带尾部分隔符，malloc）。Windows = %TEMP%\；POSIX = $TMPDIR 或 /tmp/ */
char *plat_temp_dir(void);
/* 文件最后修改时间，本地时区 "YYYY-MM-DD HH:MM"。成功 1 */
int  plat_mtime_str(const char *utf8, char *out, size_t outsz);
/* 打开系统回收站 / 废纸篓 */
int  plat_open_recycle_bin(void);
/* 当前进程是否被调试器附着（Windows 深查；POSIX 查 TracerPid）。
 * 反扒闸门用：被调试时拒绝解密内嵌界面 */
int  plat_debugger_present(void);
/* 把当前线程对调试器藏起来；POSIX 无操作 */
void plat_hide_thread_from_debugger(void);

#endif /* PLAT_H */

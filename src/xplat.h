/* xplat —— 跨平台最小面：本文件是"可移植代码"与"操作系统"之间唯一的接口。
 *
 * 三平台（Windows / macOS / Linux）各有一个实现 TU（xplat_win.c / xplat_posix.c），
 * 其余源文件只许通过这里的声明碰系统。两条纪律：
 *   ① 本头不许 include <windows.h>（POSIX 编译会炸）——套接字段按平台给各自的头；
 *   ② 物理删除原语（xunlink/xrmdir）的调用点只许在 purge.c 与 trash_posix.c
 *      （run_tests 的红线断言盯着：原始 DeleteFileW/unlink/rmdir 只出现在 xplat_*.c）。
 */
#ifndef XPLAT_H
#define XPLAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* ---------- 路径与文件 ---------- */

/* UTF-8 绝对化（不触碰文件系统是否存在）：Windows=GetFullPathNameW 语义，
 * POSIX=词法拼接 cwd + 归一化 "."/".."。返回 malloc，失败 NULL。 */
char *xpath_abs(const char *u8);
/* fopen 家族的 UTF-8 入口（Windows=_wfopen，POSIX=fopen：本就是 UTF-8） */
FILE *xfile_fopen(const char *u8, const char *mode);
/* 可执行文件所在目录（不含文件名、不含尾分隔符，平台原生分隔符）。malloc。 */
char *xpath_self_dir(void);

/* ---------- 目录枚举（FindFirstFileExW / opendir 的可移植替身） ---------- */

typedef struct {
    const char *name;    /* UTF-8；指向 XDir 内部缓冲，下次 next/close 前有效 */
    uint64_t size;
    uint64_t fid;        /* 卷内文件索引（NTFS=MFT 记录号 / POSIX=ino）；0=拿不到（兜底路线/异种 FS）。
                          * 用途：去重第一幕的硬链接预剔——扫描期顺手拿到，第一幕连开都不用开。 */
    uint64_t mtime;      /* 最后写入时间（原始 64 位刻度：Win=FILETIME / POSIX=epoch 秒）。
                          * 与 (fid, size) 一起构成去重缓存的"文件没变"指纹。目录不填。 */
    uint64_t ctime;      /* 元数据最后变更时间（Win=NTFS ChangeTime / POSIX=st_ctime；0=拿不到）。
                          * 与 mtime 的区别很关键：SetFileTime 能改回 mtime，改不动 ChangeTime——
                          * 所以它是"内容真变过没有"更硬的那一半指纹。目录不填。 */
    unsigned is_dir : 1;
    unsigned is_link : 1;  /* Windows=重解析点；POSIX=symlink（语义同：不递归） */
} XDirEnt;

typedef struct XDir XDir;
XDir *xdir_open(const char *u8path);      /* NULL=打不开（调用方计 denied） */
int   xdir_next(XDir *d, XDirEnt *out);   /* 1=取到 0=正常结束 -1=中途出错(结束并计 denied) */
void  xdir_close(XDir *d);
#ifdef _WIN32
/* 永久删除枚举：拒绝重解析点，并在枚举句柄关闭前禁止重命名或替换该目录。 */
XDir *xdir_open_guarded(const char *u8path);
#else
struct stat;
/* Opens every parent component without following symlinks. path is a mutable
 * absolute path; *leaf points into it. The caller owns the returned fd. */
int xposix_open_parent(char *path, const char **leaf);
int xposix_same_entry(int parent, const char *name, const struct stat *expected);
int xposix_remove_tree(int parent, const char *name, uint64_t *files, uint64_t *bytes);
int xposix_remove_entry(int parent, const char *name, int directory);
#endif

/* 卷序列号（Windows=卷序列号；POSIX=根目录 st_dev）。拿不到返回 0。 */
int xvol_serial(const char *root_u8, uint64_t *serial);
/* 这块卷是不是机械盘（有寻道惩罚）：1=是 0=否（SSD） -1=探测不了。
 * Windows 走 IOCTL_STORAGE_QUERY_PROPERTY 的 SeekPenalty 位；POSIX 恒 -1。 */
int xvol_seek_penalty(const char *root_u8);
/* 本程序的缓存目录（不存在则创建）：Win=%LOCALAPPDATA%\cmchen-sonar，
 * POSIX=$XDG_CACHE_HOME/cmchen-sonar 或 ~/.cache/cmchen-sonar。失败 0。 */
int xcache_dir(char *out, size_t cap);
/* 卷序列号 + 卷内文件索引 → 硬链接识别键：与 xfile_ident 的输出同一折叠公式。
 * 扫描期用它在枚举里顺手算好 id，去重第一幕就能免开文件剔硬链接。 */
uint64_t xfile_id_make(uint64_t vol, uint64_t idx);

/* 单路径属性查询（GetFileAttributesW 的替身）。返回 1=存在；0=不存在/查不到。
 * size 可 NULL；is_dir/is_link 可 NULL。 */
int xstat(const char *u8, uint64_t *size, int *is_dir, int *is_link);
/* 删除前使用：1=存在，0=确定不存在，-1=系统查询失败。 */
int xstat_status(const char *u8, uint64_t *size, int *is_dir, int *is_link);
/* 真实路径解析：把路径里的 junction / 符号链接全部解析到最终落点，返回规范绝对
 * 路径（UTF-8，malloc，调用方 free）；打不开/不存在返回 NULL。
 * 删除授权用它——词法前缀判定看不见链接背后的真实位置（P0-7）。
 * Windows=CreateFileW(FILE_FLAG_BACKUP_SEMANTICS)+GetFinalPathNameByHandleW；
 * POSIX=realpath()。 */
char *xrealpath_utf8(const char *utf8);
/* 清只读/加写权限（Windows=FILE_ATTRIBUTE_READONLY；POSIX=u+w）。失败 0。 */
int xset_writable(const char *u8);
/* 静默删除一个文件或空目录（失败=0，不报错）。
 * 用途仅限本程序自管目录的痕迹清理（如 WebView2 profile 的敏感子项）；
 * 不是业务删除入口——业务删除一律走回收站（purge 白名单例外，见 purge.c）。 */
int xremove_quiet(const char *u8);
/* 递归删掉一整棵目录树（含子目录与文件），末段目录本身也摘掉。
 * 用途同 xremove_quiet，同样只限本程序自管目录的整体清理（如退出时清空
 * %LOCALAPPDATA%\cmchen-sonar），不是业务删除入口。
 * 不跟随重解析点/符号链接：链接本身当文件摘掉，不递归进去（免得顺着 junction 删到别处）。
 * 返回 1=整棵树已不存在（删干净，或本来就没有）；0=仍有残留（被占用/无权限）。
 * 路径不存在不算失败。 */
int xwipe_tree(const char *u8);
/* 物理删除原语 —— 红线：调用点只许在 purge.c / trash_posix.c */
int xunlink(const char *u8);
int xrmdir(const char *u8);
/* 逐段建目录（含末段）；返回 1=目录已存在 */
int xmkdir_p(const char *u8);
/* 覆盖式改名（快照轮转用；Windows=MoveFileEx REPLACE_EXISTING，POSIX=rename） */
int xrename_replace(const char *from_u8, const char *to_u8);

/* ---------- 只读文件句柄（去重流水线用） ---------- */

typedef union { void *handle; int fd; } XFile;
int    xfile_open_ro(XFile *f, const char *u8); /* 调用者持有存储；成功后须关闭 */
int    xfile_pread(XFile *f, uint64_t off, void *buf, size_t n, size_t *got); /* 1=成功，got 可为 0=EOF */
int    xfile_ident(XFile *f, uint64_t *id); /* 卷+文件索引 / dev+ino —— 硬链接识别 */
/* 把这个句柄上的读请求标成"最低优先级"（Windows=FILE_IO_PRIORITY_HINT_INFO 的
 * IoPriorityHintVeryLow；POSIX 无对应物，空实现）。1=已标上，0=没标上（老系统/
 * 异种 FS/无权限）——纯尽力而为，标不上功能照旧。
 * 用途：去重幕的读不跟用户前台的读写抢盘。任务管理器照样显示盘在忙，但正在用的
 * 程序优先拿到盘（磁盘队列里我们的请求排后面），"扫盘时电脑还能用"就靠这个。 */
int    xfile_lower_io(XFile *f);
/* 1 = 这文件"读它要联网、或读到的不是它自己"（云占位符/离线/虚拟/重解析点）：
 * 去重对这类文件直接跳过——否则全盘去重会把整个 OneDrive 逐个"读活"，小时级。
 * 只查属性、不读内容（读才会触发云取回）。 */
int    xfile_is_offline(XFile *f);
void   xfile_close(XFile *f);

/* ---------- 卷（盘符 / 挂载点） ---------- */

#define XMAX_VOLUMES 64
/* type 与 /api/disks 的 type 字符串一一对应：1=fixed 2=removable 3=cdrom 4=remote 5=other */
#define XVOL_FIXED 1
typedef struct {
    char path[160];    /* Windows="C:\"（含尾反斜杠，plan 的 full 模式直接用）；POSIX="/data" */
    char label[128];   /* 卷标 / 文件系统名（拿不到给空串） */
    int type;
    uint64_t total, used, free_b;
} XVolume;
int xvolumes(XVolume *out, int cap);      /* 返回个数（含非 fixed，供 /api/disks 全量展示） */
/* 指定路径所在卷的已用字节（扫描进度分母）。Windows=GetDiskFreeSpaceExW 原语义；
 * POSIX=statvfs。拿不到返回 0（调用方退化为不定进度）。 */
int xvolume_used(const char *u8, uint64_t *used);

/* ---------- 时间 ---------- */

uint64_t xtick_ms(void);        /* 单调时钟（GetTickCount64 / CLOCK_MONOTONIC） */
uint32_t xtick32_ms(void);      /* 32 位回绕版（GetTickCount / 低 32 位），差值按无符号算 */
void xsleep_ms(unsigned ms);
/* 文件修改时间 → 本地 tm。1=成功 */
int xfile_mtime(const char *u8, struct tm *out);

/* ---------- 随机 / 哈希 / 清零 ---------- */

int xrandom(void *buf, size_t n);         /* 系统级随机；失败 0 */
int xsha256(const void *in, size_t n, unsigned char out[32]);
/* 流式 SHA-256（树摘要这类大输入用：增量喂，不在内存里攒整棵树的文本）。
 * 与一次性版本同一条实现；init → update* → final，final 后方可读 out。 */
typedef struct {
    uint32_t h[8];
    uint64_t total;            /* 已喂入字节数 */
    unsigned char buf[64];
    size_t buflen;
} XSha256Ctx;
void xsha256_init(XSha256Ctx *c);
void xsha256_update(XSha256Ctx *c, const void *data, size_t n);
int xsha256_final(XSha256Ctx *c, unsigned char out[32]);   /* 1=成功 */
/* AES-256-CBC 解密（与 tools/embed_assets.py 逐字节对照；密文须是 16 的倍数）。
 * outlen=明文字节数（无 padding，按密文长度直出）。1=成功。 */
int xaes256cbc_decrypt(const unsigned char key[32], const unsigned char iv[16],
                       const unsigned char *ct, size_t ctlen,
                       unsigned char *out, size_t *outlen);
void xsecure_zero(void *p, size_t n);

/* ---------- 线程与同步 ---------- */

/* 互斥量：定长存储（CRITICAL_SECTION≤40B、pthread_mutex_t≤64B），128B 余量充足。
 * 实现 TU 里有 sizeof 断言盯着，哪天不够编译就红。 */
typedef union { void *_align; unsigned char _b[128]; } XMutex;
void xmutex_init(XMutex *m);
void xmutex_lock(XMutex *m);
void xmutex_unlock(XMutex *m);
void xmutex_destroy(XMutex *m);

/* 事件（手动复位）：web_serve_background 的"服务已 listen"握手用 */
typedef struct XEvent XEvent;
XEvent *xevent_create(void);
int  xevent_set(XEvent *e);
int  xevent_wait(XEvent *e, unsigned timeout_ms);   /* 1=已触发 0=超时 */
void xevent_free(XEvent *e);

/* 线程。slot 式接口：调用方把 XThread* 存进自己的槽位。
 *   xthread_wait  : 等到结束→回收并置 *slot=NULL 返 1；超时返 0（槽位保留）。
 *   xthread_abandon: 不等了：Windows 关句柄+释放结构；POSIX 故意不回收结构
 *                    （线程还活着，trampoline 可能还要写 done 标志——每线程几十字节，可忽略）。 */
typedef struct XThread XThread;
typedef void *(*XThreadFn)(void *);
XThread *xthread_create(XThreadFn fn, void *arg);   /* 失败 NULL */
int  xthread_wait(XThread **slot, unsigned timeout_ms);
void xthread_abandon(XThread **slot);

/* 32 位原子（Interlocked* 的可移植替身；语义逐一对应原调用点） */
int32_t xatomic_load32(const volatile int32_t *p);
void    xatomic_store32(volatile int32_t *p, int32_t v);
/* 比较交换：*p==cmp 时置 ex；返回进入时的旧值（InterlockedCompareExchange 同语义） */
int32_t xatomic_cas32(volatile int32_t *p, int32_t cmp, int32_t ex);
int32_t xatomic_xchg32(volatile int32_t *p, int32_t v);
int32_t xatomic_inc32(volatile int32_t *p);          /* 返回新值 */
int32_t xatomic_dec32(volatile int32_t *p);          /* 返回新值 */

/* ---------- 网络（winsock ↔ POSIX socket 的差异全部收口在这几个函数里） ---------- */

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET xsock;
#define XSOCK_INVALID INVALID_SOCKET
#define xsock_close closesocket
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <unistd.h>
typedef int xsock;
#define XSOCK_INVALID (-1)
#define xsock_close close
#endif

int xnet_init(void);            /* WSAStartup / SIGPIPE 忽略；进程内一次，幂等 */
/* 等 ls 可 accept：1=就绪 0=超时。nfds、timeval、EINTR 重试都在实现里消化。 */
int xnet_pending(xsock ls, int ms);
/* Wait for readable sockets, including hangups. ready has one byte per socket. */
int xnet_read_ready(const xsock *socks, unsigned char *ready, size_t count, int ms);
int xnet_set_io_timeout(xsock s, int ms);            /* 收/发超时（DWORD vs timeval 分支） */
int xnet_send(xsock s, const void *buf, size_t len); /* POSIX 带 MSG_NOSIGNAL；>0=字节数 <=0=断 */
int xnet_recv(xsock s, void *buf, size_t len);       /* EINTR 重试；<=0=断/超时 */

/* ---------- Shell 动作 ---------- */

int xlaunch_url(const char *url);                    /* ShellExecuteA / open / xdg-open */
/* 打开路径：目录直接打开；文件在资源管理器里定位选中（POSIX=打开所在目录） */
int xlaunch_path(const char *u8);
/* 回收站占用：聚合总数（前端卡片用）。查不到（POSIX 未实现/无 Trash）返回 -1，前端降级。 */
int xtrash_query(uint64_t *bytes, uint64_t *count);
/* 按卷明细（/api/recycle 的 items）：Windows=每块固定卷一项（letter="C:\" 风格）；
 * POSIX=一项聚合（letter 空串，XDG Trash 本来就不按卷分家）。返回写入个数。 */
typedef struct { char letter[16]; uint64_t bytes, count; } XTrashItem;
int xtrash_items(XTrashItem *out, int cap);
int xtrash_open_bin(void);                           /* 打开回收站视图 */

/* ---------- 控制台与杂项 ---------- */

void xconsole_utf8(void);          /* SetConsoleOutputCP(65001)；POSIX no-op */
void xconsole_title(const char *u8);
/* 临时目录（**带尾分隔符**）：GetTempPathA / $TMPDIR 或 /tmp。静态缓冲，勿 free。 */
const char *xtemp_dir(void);

#endif /* XPLAT_H */

/* 目录扫描器：显式栈迭代（防深栈溢出）+ 分批推进（每帧 ≤5ms 预算），
 * 树结构 = Node 数组 arena + 子节点索引（不是裸指针森林，快照/序列化友好）。
 * reparse(junction/符号链接)：计 truncated，不进入——防无限递归的硬闸。
 * 打不开的目录：denied=1，计入 denied。size 全程 uint64。 */
#ifndef SCAN_H
#define SCAN_H

/* size_t：本头文件下面的原型要用它。不能指望 <stdint.h> 把它带出来——
 * MinGW 的 stdint.h 会、glibc 与 macOS 的不会，于是"本地编得过、CI 直接
 * unknown type name 'size_t'"（v2.0.1 的 macOS/ubuntu 构建就是这么挂的）。
 * 头文件自己用到的类型，自己 include，这条规矩别破。 */
#include <stddef.h>
#include <stdint.h>

typedef struct Node Node;
struct Node {
    uint64_t size;      /* 子树总大小（文件节点=self） */
    uint64_t self;      /* 文件自身大小；目录为 0 */
    int parent;         /* 父节点索引，根= -1 */
    int first_child;    /* 首个子节点索引，无= -1 */
    int next_sib;       /* 兄弟链表，无= -1 */
    int nchild;         /* 子节点个数 */
    int name_off;       /* 名字在 namepool 的偏移 */
    unsigned is_dir : 1, is_denied : 1, is_trunc : 1;
};

typedef struct Scanner Scanner; /* 不透明；实现见 scan.c */

Scanner *scan_begin(const char *root_path_utf8);
/* 设置排除前缀（UTF-8 绝对路径，'/'或'\'风格均可）：目录全路径等于前缀或前缀+"\"
 * （大小写不敏感）时，该目录整棵不入栈，节点标记 trunc。须在 scan_begin 后、扫描推进前调用。 */
int scan_set_excludes(Scanner *s, const char *const *prefixes_utf8, int n);
int scan_excluded_count(const Scanner *s);
/* scan_begin 内部失败原因（可返回 NULL）；仅在返回的 Scanner 已 done 且无节点时有意义 */
const char *scan_err(const Scanner *s);
/* 进度只读：只能由正在推进扫描的线程调用（Scanner 非线程安全）。
 * cur_dir 可为 NULL；否则填当前栈顶目录全路径（'/' 风格，可能为空串）。 */
void scan_progress(const Scanner *s, uint64_t *files, uint64_t *dirs, uint64_t *bytes,
                   char *cur_dir, size_t cur_sz);
/* 最近条目名（环形缓冲，'\n' 分隔，旧→新）——网页"扫描文件流"动画的数据源。
 * 只能由正在推进扫描的线程调用。 */
void scan_recent(const Scanner *s, char *out, size_t outsz);
/* 预测量：只枚举指定范围的大小（不建树、不占内存），返回总字节数——网页百分比的分母。
 * 阻塞调用（与扫描同量级的目录枚举），excludes 口径与 scan_set_excludes 相同；传 NULL/nex=0 表示不排除。
 * cb 非空时，每枚举完一个目录回调一次（ctx 原样带回，total=迄今累计字节）——用于把"预估中"的进展推给界面。 */
typedef void (*scan_measure_cb)(void *ctx, uint64_t total_so_far);
uint64_t scan_measure_root(const char *root_path_utf8, const char *const *excludes_utf8, int n,
                           scan_measure_cb cb, void *cb_ctx);
/* 推进扫描直到预算毫秒耗尽或完成；返回本次完成枚举的目录数 */
int scan_step_ms(Scanner *s, int budget_ms);
int scan_done(const Scanner *s);
const char *scan_name(const Scanner *s, int node);
/* 完整路径（含根名段，malloc，调用方 free） */
char *scan_full_path(const Scanner *s, int node);
/* 相对根的路径（不含根名，根自身返回 ""；malloc） */
char *scan_rel_path(const Scanner *s, int node);
/* 节点数组只读访问（Top-K/快照/diff 用） */
int scan_node_count(const Scanner *s);
const Node *scan_node(const Scanner *s, int i);
int scan_root(const Scanner *s);
const char *scan_abspath(const Scanner *s); /* 根绝对路径 UTF-8（'/' 风格） */
void scan_free(Scanner *s);
/* JSON 落盘（--dump-json 验收格式 v1）：top_* 为降序表（tie 路径升序），tree_digest 为摘要 hex */
typedef struct { char *path; uint64_t size; } DSPair;
int scan_dump_json(const Scanner *s, const char *path_utf8,
                   const DSPair *top_files, int ntf,
                   const DSPair *top_dirs, int ntd,
                   const char *tree_digest);
/* 快照桥接口（供 snap.c 用，不依赖内部布局） */
/* 树摘要：DFS 子节点按名升序，每行 "relpath\tsize\n" 的 sha256 hex（malloc） */
char *scan_tree_digest_hex(const Scanner *s);
typedef struct {
    uint64_t size, self;
    int parent, first_child, next_sib, nchild;
    unsigned flags; /* 1=dir 2=denied 4=trunc */
} SnapNode;
Scanner *scan_build(int n, const SnapNode *nodes, const char *const *names, int root,
                    uint64_t files, uint64_t dirs, uint64_t denied, uint64_t truncated);
int scan_export(const Scanner *s, SnapNode **out_nodes, char ***out_names, int *out_root,
                uint64_t out_stats[4]); /* 返回节点数；两个数组 malloc，free 责任在调用方 */

#endif

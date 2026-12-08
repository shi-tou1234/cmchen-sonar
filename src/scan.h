/* 目录扫描器：显式栈迭代（防深栈溢出）+ 分批推进（预算由调用点给：服务端每帧 40ms、CLI 5000ms），
 * 树结构 = 分页 Node arena + 子节点索引（不是裸指针森林，快照/序列化友好）。
 * reparse(junction/符号链接)：计 truncated，不进入——防无限递归的硬闸。
 * 打不开的目录：denied=1，计入 denied。size 全程 uint64。 */
#ifndef SCAN_H
#define SCAN_H

#include <stddef.h>   /* size_t：本头的进度/流接口直接用，不能指望包含方先带进来 */
#include <stdint.h>

typedef struct Node Node;
struct Node {
    uint64_t size;      /* 文件大小或目录子树总大小 */
    int parent;         /* 父节点索引，根= -1 */
    int first_child;    /* 首个子节点索引，无= -1 */
    int next_sib;       /* 兄弟链表，无= -1 */
    int nchild;         /* 子节点个数 */
    int name_off;       /* 名字在 namepool 的偏移 */
    unsigned is_dir : 1, is_denied : 1, is_trunc : 1;
};

typedef struct Scanner Scanner; /* 不透明；实现见 scan.c */

typedef struct {
    uint64_t fid, mtime, ctime;  /* 去重专用的枚举指纹，未知字段为 0 */
} ScanFingerprint;

Scanner *scan_begin(const char *root_path_utf8, int collect_fingerprints);
ScanFingerprint scan_fingerprint(const Scanner *s, int node);
void scan_release_fingerprints(Scanner *s);
/* 设置排除前缀（UTF-8 绝对路径，'/'或'\'风格均可）：目录全路径等于前缀或前缀+"\"
 * （大小写不敏感）时，该目录整棵不入栈，节点标记 trunc。须在 scan_begin 后、扫描推进前调用。 */
int scan_set_excludes(Scanner *s, const char *const *prefixes_utf8, int n);
int scan_excluded_count(const Scanner *s);
/* 已结束扫描的失败原因。NULL 表示完成；调用方应丢弃失败的扫描树。 */
const char *scan_err(const Scanner *s);
/* 进度只读：只能由正在推进扫描的线程调用（Scanner 非线程安全）。
 * cur_dir 可为 NULL；否则填当前栈顶目录全路径（'/' 风格，可能为空串）。 */
void scan_progress(const Scanner *s, uint64_t *files, uint64_t *dirs, uint64_t *bytes,
                   char *cur_dir, size_t cur_sz);
/* 最近条目名（环形缓冲，'\n' 分隔，旧→新）——网页"扫描文件流"动画的数据源。
 * 只能由正在推进扫描的线程调用。 */
void scan_recent(const Scanner *s, char *out, size_t outsz);
/* 推进扫描直到预算毫秒耗尽或完成；返回本次完成枚举的目录数 */
int scan_step_ms(Scanner *s, int budget_ms);
int scan_done(const Scanner *s);
const char *scan_name(const Scanner *s, int node);
/* 完整路径（含根名段，malloc，调用方 free） */
char *scan_full_path(const Scanner *s, int node);
/* 相对根的路径（不含根名，根自身返回 ""；malloc） */
char *scan_rel_path(const Scanner *s, int node);
/* 根绝对路径 + 相对路径，一次分配。rel 为输出时指向返回缓冲区内。 */
char *scan_abs_path(const Scanner *s, int node, const char **rel);
/* 依照孩子-兄弟链的 DFS 次序访问已完成扫描中的普通文件。
 * rel 仅在回调期间有效，截断节点会跳过。分配失败返回 0。 */
typedef void (*ScanFileVisitor)(const char *rel, uint64_t size, void *ctx);
int scan_visit_files(const Scanner *s, ScanFileVisitor visit, void *ctx);
/* 节点数组只读访问（Top-K/快照/diff 用） */
int scan_node_count(const Scanner *s);
const Node *scan_node(const Scanner *s, int i);
int scan_root(const Scanner *s);
const char *scan_abspath(const Scanner *s); /* 根绝对路径 UTF-8（'/' 风格） */
const char *scan_real_root(const Scanner *s); /* 扫描开始时的实际根路径，可为 NULL。 */
void scan_free(Scanner *s);
/* JSON 落盘（--dump-json 验收格式 v1）：top_* 为降序表（tie 路径升序），tree_digest 为摘要 hex */
typedef struct { char *path; uint64_t size; } DSPair;
int scan_dump_json(const Scanner *s, const char *path_utf8,
                   const DSPair *top_files, int ntf,
                   const DSPair *top_dirs, int ntd,
                   const char *tree_digest);
/* 树摘要：DFS 子节点按名升序，每行 "relpath\tsize\n" 的 sha256 hex（malloc） */
char *scan_tree_digest_hex(const Scanner *s);

#endif

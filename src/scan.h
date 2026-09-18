/* 目录扫描器：显式栈迭代（防深栈溢出）+ 分批推进（每帧 ≤5ms 预算），
 * 树结构 = Node 数组 arena + 子节点索引（不是裸指针森林，快照/序列化友好）。
 * reparse(junction/符号链接)：计 truncated，不进入——防无限递归的硬闸。
 * 打不开的目录：denied=1，计入 denied。size 全程 uint64。 */
#ifndef SCAN_H
#define SCAN_H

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

typedef struct {
    Node *nodes; int nnodes, cap_nodes;
    char *pool; int pool_used, pool_cap;   /* 文件名池（UTF-8, NUL 结尾） */
    /* 迭代栈：每层一个目录句柄 */
    struct { void *handle; int node; wchar_t *pattern; } *stack;
    int sp, stack_cap;
    int done;
    uint64_t files, dirs, denied, truncated;
    int root;
    const char *err;    /* 根不可读等终态错误 */
} Scanner;

Scanner *scan_begin(const char *root_path_utf8);
/* 推进扫描直到预算毫秒耗尽或完成；返回本次新处理的目录数 */
int scan_step_ms(Scanner *s, int budget_ms);
int scan_done(const Scanner *s);
const char *scan_name(const Scanner *s, int node);
/* 完整路径（拼 parent 链，malloc 返回，调用方 free） */
char *scan_full_path(const Scanner *s, int node);
void scan_free(Scanner *s);
/* JSON 落盘（--dump-json 验收格式 v1） */
int scan_dump_json(const Scanner *s, const char *path_utf8);

#endif

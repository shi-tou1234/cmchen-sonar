/* 目录扫描器（无递归版）：显式句柄栈；push_dir 只做一次 xdir_open，
 * 首个结果缓冲在帧里，由主循环统一处理；每个循环圈检查 xtick_ms 预算。
 * 跨平台：目录枚举/时钟/摘要/落盘全走 xplat（Windows=FindFirstFileExW 系，POSIX=opendir 系）。 */
#include "scan.h"
#include "fsutil.h"
#include "xplat.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

typedef struct {
    XDir *dir;           /* 平台目录枚举句柄（首个条目由它自己缓冲，帧只管句柄） */
    int node;            /* 对应目录节点 */
} Frame;

/* 与 scan.h 内联 stack 字段对齐：重定义内部栈 */
typedef struct {
    Node *nodes; int nnodes, cap_nodes;
    char *pool; int pool_used, pool_cap;
    Frame *stack; int sp, stack_cap;
    int done, root;
    char *abspath;   /* 根绝对路径（UTF-8，反斜杠风格，去尾部分隔符） */
    uint64_t files, dirs, denied, truncated;
    const char *err;
    char **ex;       /* 排除前缀（小写、'/' 风格、无尾分隔符） */
    int nex;
    int excluded;    /* 命中排除而整棵跳过的目录数 */
    char ring[12][96]; int ring_n, ring_i; /* 最近条目名（文件流动画用），线程内自用 */
} ScanImpl;

/* Scanner 是 scan.h 中的不透明前向声明；本文件内以 ScanImpl 为真实布局 */

static void grow_nodes(ScanImpl *s)
{
    if (s->nnodes < s->cap_nodes) return;
    int nc = s->cap_nodes ? s->cap_nodes * 2 : 512;
    Node *p = (Node *)realloc(s->nodes, (size_t)nc * sizeof(Node));
    if (p) { s->nodes = p; s->cap_nodes = nc; }
}

static int pool_add(ScanImpl *s, const char *name)
{
    int need = (int)strlen(name) + 1;
    if (s->pool_used + need > s->pool_cap) {
        int nc = s->pool_cap ? s->pool_cap * 2 : 8192;
        while (s->pool_used + need > nc) nc *= 2;
        char *p = (char *)realloc(s->pool, (size_t)nc);
        if (!p) return -1;
        s->pool = p; s->pool_cap = nc;
    }
    memcpy(s->pool + s->pool_used, name, (size_t)need);
    int off = s->pool_used;
    s->pool_used += need;
    return off;
}

static int new_node(ScanImpl *s, int parent, const char *name, int is_dir)
{
    grow_nodes(s);
    if (s->nnodes >= s->cap_nodes) return -1;
    Node *nd = &s->nodes[s->nnodes];
    memset(nd, 0, sizeof(*nd));
    nd->parent = parent;
    nd->first_child = -1;
    nd->next_sib = -1;
    nd->is_dir = (unsigned)is_dir;
    nd->name_off = pool_add(s, name);
    if (nd->name_off < 0) return -1;
    int idx = s->nnodes++;
    if (parent >= 0) {
        Node *p = &s->nodes[parent];
        nd->next_sib = p->first_child;
        p->first_child = idx;
        p->nchild++;
    }
    return idx;
}

static void add_size_up(ScanImpl *s, int node, uint64_t sz)
{
    while (node >= 0) { s->nodes[node].size += sz; node = s->nodes[node].parent; }
}

static char *name_of(const ScanImpl *s, int node)
{
    if (node < 0 || node >= s->nnodes) return (char *)"";
    return s->pool + s->nodes[node].name_off;
}

char *scan_full_path_impl(ScanImpl *s, int node)
{
    int depth = 0, t = node;
    while (t >= 0) { depth++; t = s->nodes[t].parent; }
    int *chain = (int *)malloc((size_t)depth * sizeof(int));
    if (!chain) return NULL;
    t = node;
    for (int i = depth - 1; i >= 0; i--) { chain[i] = t; t = s->nodes[t].parent; }
    size_t need = 1;
    for (int i = 0; i < depth; i++) need += strlen(name_of(s, chain[i])) + 2;
    char *out = (char *)malloc(need);
    if (out) {
        out[0] = 0;
        for (int i = 0; i < depth; i++) {
            if (i) strcat(out, "/");
            strcat(out, name_of(s, chain[i]));
        }
    }
    free(chain);
    return out;
}

/* 打开目录 node（全路径 full_utf8）开始枚举：成功=压栈；失败=denied */
static int push_dir(ScanImpl *s, int node, const char *full_utf8)
{
    XDir *d = xdir_open(full_utf8);
    if (!d) {
        s->nodes[node].is_denied = 1;
        s->denied++;
        return 0;
    }
    if (s->sp >= s->stack_cap) {
        int nc = s->stack_cap ? s->stack_cap * 2 : 64;
        Frame *p = (Frame *)realloc(s->stack, (size_t)nc * sizeof(Frame));
        if (!p) { xdir_close(d); return 0; }
        s->stack = p; s->stack_cap = nc;
    }
    Frame *fr = &s->stack[s->sp++];
    fr->dir = d; fr->node = node;
    return 1;
}

/* 排除前缀匹配：full 形如 "c:/windows"（小写、'/' 风格、无尾分隔符）。
 * 命中=目录全路径等于前缀，或前缀后紧跟 '/'（防 "C:/WindowsFoo" 误伤）。 */
static int path_excluded(const ScanImpl *s, const char *full_utf8)
{
    if (s->nex <= 0) return 0;
    size_t n = strlen(full_utf8);
    char *low = (char *)malloc(n + 1);
    if (!low) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = full_utf8[i] == '\\' ? '/' : full_utf8[i];
        low[i] = (char)tolower((unsigned char)c);
    }
    low[n] = 0;
    int hit = 0;
    for (int i = 0; i < s->nex && !hit; i++) {
        size_t l = strlen(s->ex[i]);
        if (strncmp(low, s->ex[i], l) == 0 && (low[l] == 0 || low[l] == '/')) hit = 1;
    }
    free(low);
    return hit;
}

static void handle_entry(ScanImpl *s, int dir_node, const XDirEnt *e)
{
    const char *nm = e->name;
    if (!nm || !nm[0]) return;
    if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) return;
    int is_dir = e->is_dir;
    int is_rep = e->is_link;
    if (is_dir && is_rep) {
        int ch = new_node(s, dir_node, nm, 1);
        if (ch >= 0) { s->nodes[ch].is_trunc = 1; s->truncated++; } /* 不计入 dirs（口径同 manifest） */
    } else if (is_dir) {
        int ch = new_node(s, dir_node, nm, 1);
        if (ch >= 0) {
            s->dirs++; /* 目录节点计数与能否打开无关；denied ⊆ dirs */
            char *rel = scan_rel_path((Scanner *)s, ch);
            if (rel) {
                char *par = fs_path_join(s->abspath, rel);
                free(rel);
                if (par) {
                    if (path_excluded(s, par)) {
                        s->nodes[ch].is_trunc = 1; /* 整棵跳过：标记同 reparse 口径，不入栈 */
                        s->excluded++;
                    } else {
                        push_dir(s, ch, par);
                    }
                    free(par);
                }
            }
        }
    } else {
        if (is_rep) { /* 符号链接文件：计入 truncated，不计大小 */
            int ch = new_node(s, dir_node, nm, 0);
            if (ch >= 0) { s->nodes[ch].is_trunc = 1; s->truncated++; }
        } else {
            int ch = new_node(s, dir_node, nm, 0);
            if (ch >= 0) {
                s->nodes[ch].self = e->size;
                add_size_up(s, ch, s->nodes[ch].self);
                s->files++;
            }
        }
    }
    /* 最近条目名：环形覆盖（网页文件流动画用） */
    if (nm[0] && !is_rep) {
        int cap = (int)sizeof(s->ring[0]) - 1;
        const char *src = nm;
        size_t sl = strlen(src);
        if ((int)sl > cap) src += sl - (size_t)cap; /* 长名取尾部 */
        strcpy(s->ring[s->ring_i], src);
        s->ring_i = (s->ring_i + 1) % 12;
        if (s->ring_n < 12) s->ring_n++;
    }
}

Scanner *scan_begin(const char *root_path_utf8)
{
    ScanImpl *s = (ScanImpl *)calloc(1, sizeof(ScanImpl));
    if (!s) return NULL;
    char *rp = xpath_abs(root_path_utf8);
    if (!rp) { s->err = "abspath fail"; s->done = 1; return (Scanner *)s; }
    /* 根节点名 = 末段 */
    size_t l = strlen(rp);
    while (l > 1 && (rp[l - 1] == '/' || rp[l - 1] == '\\')) rp[--l] = 0;
    char *base = rp + l;
    while (base > rp && base[-1] != '/' && base[-1] != '\\') base--;
    int root = new_node(s, -1, base, 1);
    s->root = root;
    if (root < 0) { s->err = "OOM"; s->done = 1; free(rp); return (Scanner *)s; }
    /* 根在 new_node 时 is_dir；dirs 计数：push_dir 成功或 denied 都算 1 个目录节点 */
    s->dirs = 1;
    for (size_t k = 0; rp[k]; k++) if (rp[k] == '\\') rp[k] = '/'; /* 统一内部风格 */
    s->abspath = rp; /* 所有权入 s */
    push_dir(s, root, rp);
    if (s->sp == 0) { s->done = 1; s->err = "root not enumerable"; }
    return (Scanner *)s;
}

int scan_step_ms(Scanner *hs, int budget_ms)
{
    ScanImpl *s = (ScanImpl *)hs;
    uint64_t t0 = xtick_ms();
    int dirs_finished = 0;
    while (s->sp > 0) {
        Frame *fr = &s->stack[s->sp - 1];
        XDirEnt e;
        int rc = xdir_next(fr->dir, &e);   /* 首次调用取到 open 时缓冲的首个条目 */
        if (rc > 0) {
            handle_entry(s, fr->node, &e); /* 可能 push_dir 令栈 realloc——fr 之后不再使用 */
        } else {
            xdir_close(fr->dir);
            fr->dir = NULL;
            s->sp--;
            dirs_finished++;
            if (rc < 0) {   /* 中途出错（对应旧 ERROR_NO_MORE_FILES 之外的失败） */
                s->nodes[fr->node].is_denied = 1;
                s->denied++;
            }
        }
        if ((long long)(xtick_ms() - t0) >= budget_ms) return dirs_finished;
    }
    s->done = 1;
    return dirs_finished;
}

int scan_done(const Scanner *hs) { return ((const ScanImpl *)hs)->done; }

int scan_set_excludes(Scanner *hs, const char *const *prefixes_utf8, int n)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (!s || n <= 0 || !prefixes_utf8) return -1;
    s->ex = (char **)calloc((size_t)n, sizeof(char *));
    if (!s->ex) return -1;
    int ok = 0;
    for (int i = 0; i < n; i++) {
        const char *src = prefixes_utf8[i];
        if (!src || !src[0]) continue;
        size_t l = strlen(src);
        while (l > 0 && (src[l - 1] == '/' || src[l - 1] == '\\')) l--; /* 去尾分隔符 */
        if (l == 0) continue; /* 不允许排除整个盘根 */
        char *d = (char *)malloc(l + 1);
        if (!d) continue;
        for (size_t k = 0; k < l; k++) {
            char c = src[k] == '\\' ? '/' : src[k];
            d[k] = (char)tolower((unsigned char)c);
        }
        d[l] = 0;
        s->ex[ok++] = d;
    }
    s->nex = ok;
    return ok;
}

int scan_excluded_count(const Scanner *hs) { return ((const ScanImpl *)hs)->excluded; }

const char *scan_err(const Scanner *hs) { return ((const ScanImpl *)hs)->err; }

void scan_progress(const Scanner *hs, uint64_t *files, uint64_t *dirs, uint64_t *bytes,
                   char *cur_dir, size_t cur_sz)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (files) *files = s->files;
    if (dirs) *dirs = s->dirs;
    if (bytes) *bytes = (s->root >= 0) ? s->nodes[s->root].size : 0;
    if (cur_dir && cur_sz) {
        cur_dir[0] = 0;
        if (s->sp > 0) {
            char *p = scan_full_path_impl(s, s->stack[s->sp - 1].node);
            if (p) {
                size_t l = strlen(p);
                if (l >= cur_sz) l = cur_sz - 1;
                memcpy(cur_dir, p, l);
                cur_dir[l] = 0;
                free(p);
            }
        }
    }
}

void scan_recent(const Scanner *hs, char *out, size_t outsz)
{
    ScanImpl *s = (ScanImpl *)hs;
    size_t off = 0;
    if (outsz) out[0] = 0;
    for (int k = 0; k < s->ring_n && off + 2 < outsz; k++) {
        int idx = (s->ring_i - s->ring_n + k + 24) % 12; /* 旧 → 新 */
        const char *nm = s->ring[idx];
        size_t l = strlen(nm);
        if (off + l + 2 >= outsz) break;
        if (off) out[off++] = '\n';
        memcpy(out + off, nm, l);
        off += l;
    }
    out[off] = 0;
}

/* ---- 预测量（进度分母）：显式栈 DFS，只累加文件大小，不建树 ---- */
typedef struct { unsigned char v; } unused_t;

static void measure_normalize_ex(const char *src, char **out, size_t cap)
{
    size_t l = strlen(src);
    while (l > 0 && (src[l - 1] == '/' || src[l - 1] == 92)) l--;
    if (l > cap - 1) l = cap - 1;
    for (size_t k = 0; k < l; k++) {
        char c = src[k] == 92 ? '/' : src[k];
        out[0][k] = (char)tolower((unsigned char)c);
    }
    out[0][l] = 0;
}

static int measure_excluded(const char *full_low, char **ex, int nex)
{
    for (int i = 0; i < nex; i++) {
        size_t l = strlen(ex[i]);
        if (strncmp(full_low, ex[i], l) == 0 && (full_low[l] == 0 || full_low[l] == '/')) return 1;
    }
    return 0;
}

uint64_t scan_measure_root(const char *root_path_utf8, const char *const *excludes_utf8, int n,
                           scan_measure_cb cb, void *cb_ctx)
{
    /* 排除前缀归一化 */
    char **ex = NULL; int nex = 0;
    if (n > 0 && excludes_utf8) {
        ex = (char **)calloc((size_t)n, sizeof(char *));
        if (ex) {
            for (int i = 0; i < n; i++) {
                if (!excludes_utf8[i] || !excludes_utf8[i][0]) continue;
                char *d = (char *)malloc(strlen(excludes_utf8[i]) + 1);
                if (!d) continue;
                measure_normalize_ex(excludes_utf8[i], &d, strlen(excludes_utf8[i]) + 1);
                ex[nex++] = d;
            }
        }
    }
    uint64_t total = 0;
    /* 待枚举目录栈（堆字符串，'/' 风格，无尾分隔符） */
    char **stack = NULL; size_t sn = 0, scap = 0;
    char *rp0 = xpath_abs(root_path_utf8);
    if (rp0) {
        for (char *q = rp0; *q; q++) if (*q == '\\') *q = '/';
        size_t l = strlen(rp0);
        while (l > 1 && rp0[l - 1] == '/') rp0[--l] = 0;
        scap = 16;
        stack = (char **)malloc(scap * sizeof(char *));
        if (stack) stack[sn++] = rp0; else free(rp0);
    }
    while (sn > 0) {
        char *dir = stack[--sn];
        XDir *d = xdir_open(dir);
        if (!d) { free(dir); continue; }
        XDirEnt e;
        while (xdir_next(d, &e) > 0) {
            const char *nm = e.name;
            if (!nm || !nm[0]) continue;
            if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
            size_t dl = strlen(dir), nl = strlen(nm);
            char *child = (char *)malloc(dl + 1 + nl + 1);
            if (child) {
                memcpy(child, dir, dl); child[dl] = '/'; memcpy(child + dl + 1, nm, nl + 1);
                char *clow = (char *)malloc(dl + nl + 2);
                if (clow) {
                    for (size_t k = 0; k <= dl + nl; k++) {
                        char c = child[k] == '\\' ? '/' : child[k];
                        clow[k] = (char)tolower((unsigned char)c);
                    }
                    int exc = measure_excluded(clow, ex, nex);
                    free(clow);
                    if (exc) { free(child); continue; }
                }
                if (e.is_dir && !e.is_link) {
                    if (sn == scap) {
                        scap *= 2;
                        char **ns = (char **)realloc(stack, scap * sizeof(char *));
                        if (!ns) { free(child); continue; }
                        stack = ns;
                    }
                    stack[sn++] = child;
                } else if (!e.is_link) {
                    total += e.size;
                    free(child);
                } else free(child);
            }
        }
        xdir_close(d);
        free(dir);
        if (cb) cb(cb_ctx, total); /* 每完成一个目录，把迄今累计报出去（进度可见） */
    }
    for (int i = 0; i < nex; i++) free(ex[i]);
    free(ex);
    for (size_t i = 0; i < sn; i++) free(stack[i]);
    free(stack);
    return total;
}

const char *scan_name(const Scanner *hs, int node) { return name_of((const ScanImpl *)hs, node); }
char *scan_full_path(const Scanner *hs, int node) { return scan_full_path_impl((ScanImpl *)hs, node); }

char *scan_rel_path(const Scanner *hs, int node)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (node == s->root) return calloc(1, 1);
    int depth = 0, t = node;
    while (t >= 0 && t != s->root) { depth++; t = s->nodes[t].parent; }
    int *chain = (int *)malloc((size_t)(depth > 0 ? depth : 1) * sizeof(int));
    if (!chain) return NULL;
    t = node;
    for (int i = depth - 1; i >= 0; i--) { chain[i] = t; t = s->nodes[t].parent; }
    size_t need = 1;
    for (int i = 0; i < depth; i++) need += strlen(name_of(s, chain[i])) + 2;
    char *out = (char *)malloc(need);
    if (out) {
        out[0] = 0;
        for (int i = 0; i < depth; i++) {
            if (i) strcat(out, "/");
            strcat(out, name_of(s, chain[i]));
        }
    }
    free(chain);
    return out;
}

int scan_node_count(const Scanner *hs) { return ((const ScanImpl *)hs)->nnodes; }
const Node *scan_node(const Scanner *hs, int i)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    return (i >= 0 && i < s->nnodes) ? &s->nodes[i] : NULL;
}
int scan_root(const Scanner *hs) { return ((const ScanImpl *)hs)->root; }
const char *scan_abspath(const Scanner *hs) { return ((const ScanImpl *)hs)->abspath; }

/* 打一个节点的头部（直到 "children": [ 为止） */
static void dump_head(FILE *f, const ScanImpl *s, int node)
{
    const Node *nd = &s->nodes[node];
    fputc('{', f);
    fputs("\"name\":\"", f);
    const char *nm = name_of(s, node);
    for (; *nm; nm++) {
        if (*nm == '"' || *nm == '\\') fputc('\\', f);
        if ((unsigned char)*nm >= 0x20) fputc(*nm, f);
    }
    fprintf(f, "\",\"size\":%llu", (unsigned long long)nd->size);
    if (nd->is_dir) { fprintf(f, ",\"dir\":1,\"self\":%llu", (unsigned long long)nd->self); }
    if (nd->is_denied) fputs(",\"denied\":1", f);
    if (nd->is_trunc) fputs(",\"trunc\":1", f);
    fputs(",\"children\":[", f);
}

/* 输出遍历不用递归：深目录下节点树可以很深，递归版会把调用栈撑爆
 *（扫描器本身就是显式栈，见文件顶部注释，这里用同一套思路）。
 * 帧里只记"这个节点还剩哪个孩子没走"，一行输出都不多不少，与递归版逐字节一致。 */
typedef struct { int node; int next; int any_done; } DumpFrame;

static void dump_node(FILE *f, const ScanImpl *s, int root)
{
    int cap = 64, sp = 0;
    DumpFrame *st = (DumpFrame *)malloc((size_t)cap * sizeof(DumpFrame));
    if (!st) return;   /* 内存不够：这棵树只能不输出（JSON 交给上层当错误） */
    dump_head(f, s, root);
    st[sp].node = root; st[sp].next = s->nodes[root].first_child; st[sp].any_done = 0; sp++;
    while (sp > 0) {
        DumpFrame *fr = &st[sp - 1];
        int c = fr->next;
        if (c < 0) {                    /* 孩子出完了：收尾并弹帧 */
            fputs("]}", f);
            sp--;
            continue;
        }
        fr->next = s->nodes[c].next_sib;
        if (fr->any_done) fputc(',', f);   /* 逗号在"非第一个孩子"前面加，等价于原来的"非最后一个后面加" */
        fr->any_done = 1;
        dump_head(f, s, c);
        if (sp >= cap) {
            int nc = cap * 2;
            DumpFrame *p = (DumpFrame *)realloc(st, (size_t)nc * sizeof(DumpFrame));
            if (!p) break;   /* 内存不够：输出到此为止（JSON 不完整=错误，不产出半截看似正常的树） */
            st = p; cap = nc;
        }
        st[sp].node = c; st[sp].next = s->nodes[c].first_child; st[sp].any_done = 0; sp++;
    }
    free(st);
}

int scan_dump_json(const Scanner *hs, const char *path_utf8,
                   const DSPair *top_files, int ntf,
                   const DSPair *top_dirs, int ntd,
                   const char *tree_digest)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    FILE *f = xfile_fopen(path_utf8, "wb");
    if (!f) return -1;
    fputs("{\"v\":1,\"stats\":{\"nodes\":", f);
    fprintf(f, "%d,\"files\":%llu,\"dirs\":%llu,\"denied\":%llu,\"truncated\":%llu,\"total_size\":",
            s->nnodes, (unsigned long long)s->files, (unsigned long long)s->dirs,
            (unsigned long long)s->denied, (unsigned long long)s->truncated);
    fprintf(f, "%llu},\"root\":", (unsigned long long)(s->root >= 0 ? s->nodes[s->root].size : 0));
    if (s->root >= 0) dump_node(f, s, s->root);
    else fputs("null", f);
    fputs(",\"top_files\":[", f);
    for (int i = 0; i < ntf; i++) {
        fprintf(f, "%s{\"path\":\"", i ? "," : "");
        const char *p = top_files[i].path;
        for (; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
        fprintf(f, "\",\"size\":%llu}", (unsigned long long)top_files[i].size);
    }
    fputs("],\"top_dirs\":[", f);
    for (int i = 0; i < ntd; i++) {
        fprintf(f, "%s{\"path\":\"", i ? "," : "");
        const char *p = top_dirs[i].path;
        for (; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
        fprintf(f, "\",\"size\":%llu}", (unsigned long long)top_dirs[i].size);
    }
    fputs("],\"tree_digest\":\"", f);
    fputs(tree_digest ? tree_digest : "", f);
    fputs("\"}\n", f);
    fclose(f);
    return 0;
}

/* ---- 树摘要：DFS（子节点按名升序）行 "relpath\tsize\n"，bcrypt SHA-256 hex ---- */

typedef struct { const char *k; int v; } KV;
static int cmp_kv(const void *a, const void *b)
{
    const KV *x = (const KV *)a, *y = (const KV *)b;
    return strcmp(x->k, y->k);
}

typedef struct { char *buf; size_t len, cap; } SB;
static void sb_add(SB *s, const char *str)
{
    size_t l = strlen(str);
    while (s->len + l + 1 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 65536;
        char *p = (char *)realloc(s->buf, nc);
        if (!p) return;
        s->buf = p; s->cap = nc;
    }
    memcpy(s->buf + s->len, str, l + 1);
    s->len += l;
}

/* 摘要遍历同样是显式栈（同 dump_node 的理由）：每帧自带"排好序的孩子清单"和本节点前缀串。
 * 输出与递归版逐字节一致：先本行（prefix\tsize\n），再按孩子名升序逐个下钻。 */
typedef struct { int node; char *prefix; KV *kvs; int n, idx; } DigFrame;

static void dig_frame_open(DigFrame *fr, const ScanImpl *s, int node, char *prefix)
{
    fr->node = node; fr->prefix = prefix; fr->kvs = NULL; fr->n = 0; fr->idx = 0;
    int n = s->nodes[node].nchild;
    if (n <= 0) return;
    KV *kvs = (KV *)malloc((size_t)n * sizeof(KV));
    if (!kvs) return;   /* 内存不够：这个节点的孩子全跳过（同递归版的 return） */
    int t = 0;
    for (int c = s->nodes[node].first_child; c >= 0; c = s->nodes[c].next_sib)
        kvs[t++].k = name_of(s, c);
    t = 0;
    for (int c = s->nodes[node].first_child; c >= 0; c = s->nodes[c].next_sib)
        kvs[t++].v = c;
    qsort(kvs, (size_t)n, sizeof(KV), cmp_kv);
    fr->kvs = kvs; fr->n = n;
}

static void dig_node(SB *sb, const ScanImpl *s, int root, const char *prefix)
{
    int cap = 64, sp = 0;
    DigFrame *st = (DigFrame *)malloc((size_t)cap * sizeof(DigFrame));
    if (!st) return;
    char *rp = strdup(prefix);
    if (!rp) { free(st); return; }
    char szbuf[32];
    snprintf(szbuf, sizeof szbuf, "\t%llu\n", (unsigned long long)s->nodes[root].size);
    sb_add(sb, rp); sb_add(sb, szbuf);
    dig_frame_open(&st[sp], s, root, rp); sp++;
    while (sp > 0) {
        DigFrame *fr = &st[sp - 1];
        if (fr->idx >= fr->n) {                 /* 这一层走完：收帧（帧持有前缀串和孩子清单） */
            free(fr->kvs); free(fr->prefix);
            sp--;
            continue;
        }
        const char *cn = fr->kvs[fr->idx].k;
        int child = fr->kvs[fr->idx].v;
        fr->idx++;
        char *cp = (char *)malloc(strlen(fr->prefix) + strlen(cn) + 2);
        if (!cp) continue;                      /* 内存不够：跳这一个孩子（同递归版） */
        if (fr->prefix[0]) sprintf(cp, "%s/%s", fr->prefix, cn);
        else strcpy(cp, cn);
        snprintf(szbuf, sizeof szbuf, "\t%llu\n", (unsigned long long)s->nodes[child].size);
        sb_add(sb, cp); sb_add(sb, szbuf);
        if (sp >= cap) {
            int nc = cap * 2;
            DigFrame *p = (DigFrame *)realloc(st, (size_t)nc * sizeof(DigFrame));
            if (!p) { free(cp); break; }        /* 内存不够：到此为止，已入栈的帧下面统一收掉 */
            st = p; cap = nc;
        }
        dig_frame_open(&st[sp], s, child, cp); sp++;
    }
    while (sp > 0) { free(st[sp - 1].kvs); free(st[sp - 1].prefix); sp--; }   /* 正常走到这儿时栈已空 */
    free(st);
}

char *scan_tree_digest_hex(const Scanner *hs)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    SB sb; sb.buf = NULL; sb.len = sb.cap = 0;
    if (s->root >= 0) dig_node(&sb, s, s->root, "");
    if (!sb.buf) sb.buf = (char *)calloc(1, 1);
    unsigned char hash[32];
    int ok = sb.buf && xsha256(sb.buf, sb.len, hash);
    free(sb.buf);
    if (!ok) return NULL;
    char *hex = (char *)malloc(65);
    if (!hex) return NULL;
    for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", hash[i]);
    hex[64] = 0;
    return hex;
}

void scan_free(Scanner *hs)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (!s) return;
    for (int i = 0; i < s->sp; i++) if (s->stack[i].dir) xdir_close(s->stack[i].dir);
    for (int i = 0; i < s->nex; i++) free(s->ex[i]);
    free(s->ex);
    free(s->stack); free(s->nodes); free(s->pool); free(s->abspath); free(s);
}

/* ---- 快照桥 ---- */
Scanner *scan_build(int n, const SnapNode *nodes, const char *const *names, int root,
                    uint64_t files, uint64_t dirs, uint64_t denied, uint64_t truncated)
{
    if (n <= 0 || !nodes || !names || root < 0 || root >= n) return NULL;
    ScanImpl *s = (ScanImpl *)calloc(1, sizeof(ScanImpl));
    if (!s) return NULL;
    s->cap_nodes = n;
    s->nodes = (Node *)malloc((size_t)n * sizeof(Node));
    if (!s->nodes) { free(s); return NULL; }
    size_t pool_total = 0;
    for (int i = 0; i < n; i++) pool_total += strlen(names[i]) + 1;
    s->pool = (char *)malloc(pool_total + 1);
    if (!s->pool) { free(s->nodes); free(s); return NULL; }
    s->pool_cap = (int)(pool_total + 1);
    for (int i = 0; i < n; i++) {
        Node *nd = &s->nodes[i];
        const SnapNode *sn = &nodes[i];
        memset(nd, 0, sizeof(*nd));
        nd->size = sn->size; nd->self = sn->self;
        nd->parent = sn->parent; nd->first_child = sn->first_child; nd->next_sib = sn->next_sib;
        nd->nchild = sn->nchild;
        nd->is_dir = (sn->flags & 1) ? 1u : 0u;
        nd->is_denied = (sn->flags & 2) ? 1u : 0u;
        nd->is_trunc = (sn->flags & 4) ? 1u : 0u;
        nd->name_off = s->pool_used;
        s->pool_used += (int)strlen(names[i]) + 1;
        memcpy(s->pool + nd->name_off, names[i], strlen(names[i]) + 1);
    }
    s->nnodes = n;
    s->root = root;
    s->files = files; s->dirs = dirs; s->denied = denied; s->truncated = truncated;
    s->done = 1;
    return (Scanner *)s;
}

int scan_export(const Scanner *hs, SnapNode **out_nodes, char ***out_names, int *out_root,
                uint64_t out_stats[4])
{
    const ScanImpl *s = (const ScanImpl *)hs;
    int n = s->nnodes;
    SnapNode *ns = (SnapNode *)malloc((size_t)n * sizeof(SnapNode));
    char **nm = (char **)malloc((size_t)n * sizeof(char *));
    if (!ns || !nm) { free(ns); free(nm); return -1; }
    for (int i = 0; i < n; i++) {
        const Node *nd = &s->nodes[i];
        ns[i].size = nd->size; ns[i].self = nd->self;
        ns[i].parent = nd->parent; ns[i].first_child = nd->first_child;
        ns[i].next_sib = nd->next_sib; ns[i].nchild = nd->nchild;
        ns[i].flags = (nd->is_dir ? 1u : 0u) | (nd->is_denied ? 2u : 0u) | (nd->is_trunc ? 4u : 0u);
        nm[i] = strdup(name_of(s, i));
    }
    *out_nodes = ns; *out_names = nm; *out_root = s->root;
    out_stats[0] = s->files; out_stats[1] = s->dirs; out_stats[2] = s->denied; out_stats[3] = s->truncated;
    return n;
}

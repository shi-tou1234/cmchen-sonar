/* 目录扫描器（无递归版）：显式句柄栈；push_dir 只做一次 FindFirst，
 * 首个结果缓冲在帧里，由主循环统一处理；每个循环圈检查 GetTickCount64 预算。 */
#include "scan.h"
#include "fsutil.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef struct {
    void *handle;        /* FindNextFileW 句柄 */
    int node;            /* 对应目录节点 */
    int has_pending;
    WIN32_FIND_DATAW pending;
} Frame;

/* 与 scan.h 内联 stack 字段对齐：重定义内部栈 */
typedef struct {
    Node *nodes; int nnodes, cap_nodes;
    char *pool; int pool_used, pool_cap;
    Frame *stack; int sp, stack_cap;
    int done, root;
    uint64_t files, dirs, denied, truncated;
    const char *err;
} ScanImpl;

/* Scanner 与 ScanImpl 同布局（不透明句柄） */
_Static_assert(sizeof(Scanner) >= 0, "");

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
    wchar_t *pat = fs_to_extended(full_utf8);
    if (!pat) { s->nodes[node].is_denied = 1; s->denied++; return 0; }
    size_t l = wcslen(pat);
    wchar_t *with = (wchar_t *)realloc(pat, (l + 3) * sizeof(wchar_t));
    if (!with) { free(pat); s->nodes[node].is_denied = 1; s->denied++; return 0; }
    wcscpy(with + l, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(with, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(with);
    if (h == INVALID_HANDLE_VALUE) {
        s->nodes[node].is_denied = 1;
        s->denied++;
        return 0;
    }
    if (s->sp >= s->stack_cap) {
        int nc = s->stack_cap ? s->stack_cap * 2 : 64;
        Frame *p = (Frame *)realloc(s->stack, (size_t)nc * sizeof(Frame));
        if (!p) { FindClose(h); return 0; }
        s->stack = p; s->stack_cap = nc;
    }
    Frame *fr = &s->stack[s->sp++];
    fr->handle = h; fr->node = node;
    fr->has_pending = 1; fr->pending = fd;
    return 1;
}

static void handle_entry(ScanImpl *s, int dir_node, WIN32_FIND_DATAW *fd)
{
    if (fd->cFileName[0] == L'.' && (fd->cFileName[1] == 0 || (fd->cFileName[1] == L'.' && fd->cFileName[2] == 0))) return;
    char *nm = fs_utf16_to_utf8(fd->cFileName);
    if (!nm) return;
    int is_dir = fs_fd_is_dir(fd);
    int is_rep = fs_fd_is_reparse(fd);
    if (is_dir && is_rep) {
        int ch = new_node(s, dir_node, nm, 1);
        if (ch >= 0) { s->nodes[ch].is_trunc = 1; s->truncated++; }
    } else if (is_dir) {
        int ch = new_node(s, dir_node, nm, 1);
        if (ch >= 0) {
            s->dirs++;
            char *par = scan_full_path_impl(s, ch);
            if (par) { push_dir(s, ch, par); free(par); }
        }
    } else {
        if (is_rep) { /* 符号链接文件：计入 truncated，不计大小 */
            int ch = new_node(s, dir_node, nm, 0);
            if (ch >= 0) { s->nodes[ch].is_trunc = 1; s->truncated++; }
        } else {
            int ch = new_node(s, dir_node, nm, 0);
            if (ch >= 0) {
                s->nodes[ch].self = fs_find_data_size64(fd);
                add_size_up(s, ch, s->nodes[ch].self);
                s->files++;
            }
        }
    }
    free(nm);
}

Scanner *scan_begin(const char *root_path_utf8)
{
    ScanImpl *s = (ScanImpl *)calloc(1, sizeof(ScanImpl));
    if (!s) return NULL;
    /* 根节点名 = 末段 */
    char *rp = strdup(root_path_utf8);
    size_t l = strlen(rp);
    while (l > 1 && (rp[l - 1] == '/' || rp[l - 1] == '\\')) rp[--l] = 0;
    char *base = rp + l;
    while (base > rp && base[-1] != '/' && base[-1] != '\\') base--;
    int root = new_node(s, -1, base, 1);
    s->root = root;
    if (root < 0) { s->err = "OOM"; s->done = 1; free(rp); return (Scanner *)s; }
    s->dirs = 1; /* 根也算一个目录 */
    push_dir(s, root, rp);
    free(rp);
    if (s->sp == 0) { s->done = 1; s->err = "root not enumerable"; }
    return (Scanner *)s;
}

int scan_step_ms(Scanner *hs, int budget_ms)
{
    ScanImpl *s = (ScanImpl *)hs;
    ULONGLONG t0 = GetTickCount64();
    int dirs_finished = 0;
    while (s->sp > 0) {
        Frame *fr = &s->stack[s->sp - 1];
        if (fr->has_pending) {
            fr->has_pending = 0;
            handle_entry(s, fr->node, &fr->pending);
        } else {
            WIN32_FIND_DATAW fd;
            if (FindNextFileW((HANDLE)fr->handle, &fd)) {
                handle_entry(s, fr->node, &fd);
            } else {
                DWORD e = GetLastError();
                FindClose((HANDLE)fr->handle);
                s->sp--;
                dirs_finished++;
                if (e != ERROR_NO_MORE_FILES) {
                    s->nodes[fr->node].is_denied = 1;
                    s->denied++;
                }
            }
        }
        if ((long long)(GetTickCount64() - t0) >= budget_ms) return dirs_finished;
    }
    s->done = 1;
    return dirs_finished;
}

int scan_done(const Scanner *hs) { return ((const ScanImpl *)hs)->done; }
const char *scan_name(const Scanner *hs, int node) { return name_of((const ScanImpl *)hs, node); }
char *scan_full_path(const Scanner *hs, int node) { return scan_full_path_impl((ScanImpl *)hs, node); }

static void dump_node(FILE *f, const ScanImpl *s, int node)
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
    if (nd->is_dir) fprintf(f, ",\"self\":%llu", (unsigned long long)nd->self);
    if (nd->is_denied) fputs(",\"denied\":1", f);
    if (nd->is_trunc) fputs(",\"trunc\":1", f);
    fputs(",\"children\":[", f);
    for (int c = nd->first_child; c >= 0; c = s->nodes[c].next_sib) {
        dump_node(f, s, c);
        if (s->nodes[c].next_sib >= 0) fputc(',', f);
    }
    fputs("]}", f);
}

int scan_dump_json(const Scanner *hs, const char *path_utf8)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    wchar_t *wp = fs_utf8_to_utf16(path_utf8, -1);
    if (!wp) return -1;
    FILE *f = _wfopen(wp, L"wb");
    free(wp);
    if (!f) return -1;
    fputs("{\"v\":1,\"stats\":{\"nodes\":", f);
    fprintf(f, "%d,\"files\":%llu,\"dirs\":%llu,\"denied\":%llu,\"truncated\":%llu,\"total_size\":",
            s->nnodes, (unsigned long long)s->files, (unsigned long long)s->dirs,
            (unsigned long long)s->denied, (unsigned long long)s->truncated);
    fprintf(f, "%llu},\"root\":", (unsigned long long)(s->root >= 0 ? s->nodes[s->root].size : 0));
    if (s->root >= 0) dump_node(f, s, s->root);
    else fputs("null", f);
    fputs("}\n", f);
    fclose(f);
    return 0;
}

void scan_free(Scanner *hs)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (!s) return;
    for (int i = 0; i < s->sp; i++) if (s->stack[i].handle) FindClose((HANDLE)s->stack[i].handle);
    free(s->stack); free(s->nodes); free(s->pool); free(s);
}

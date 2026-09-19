/* 目录扫描器（无递归版）：显式句柄栈；push_dir 只做一次 FindFirst，
 * 首个结果缓冲在帧里，由主循环统一处理；每个循环圈检查 GetTickCount64 预算。 */
#include "scan.h"
#include "fsutil.h"
#include <windows.h>
#include <bcrypt.h>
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

static void handle_entry(ScanImpl *s, int dir_node, WIN32_FIND_DATAW *fd)
{
    if (fd->cFileName[0] == L'.' && (fd->cFileName[1] == 0 || (fd->cFileName[1] == L'.' && fd->cFileName[2] == 0))) return;
    char *nm = fs_utf16_to_utf8(fd->cFileName);
    if (!nm) return;
    int is_dir = fs_fd_is_dir(fd);
    int is_rep = fs_fd_is_reparse(fd);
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
                s->nodes[ch].self = fs_find_data_size64(fd);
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
    free(nm);
}

Scanner *scan_begin(const char *root_path_utf8)
{
    ScanImpl *s = (ScanImpl *)calloc(1, sizeof(ScanImpl));
    if (!s) return NULL;
    /* 先绝对化：\\?\ 前缀要求绝对路径，相对路径/中文 cwd 都走 W API 处理 */
    char *rp = NULL;
    {
        wchar_t *w0 = fs_utf8_to_utf16(root_path_utf8, -1);
        if (!w0) { s->err = "path conv"; s->done = 1; return (Scanner *)s; }
        size_t need = GetFullPathNameW(w0, 0, NULL, NULL);
        wchar_t *wa = (wchar_t *)malloc((need + 2) * sizeof(wchar_t));
        if (wa && GetFullPathNameW(w0, (DWORD)need + 2, wa, NULL)) {
            rp = fs_utf16_to_utf8(wa);
        }
        free(wa); free(w0);
    }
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
    wchar_t *w0 = fs_utf8_to_utf16(root_path_utf8, -1);
    if (w0) {
        size_t need = GetFullPathNameW(w0, 0, NULL, NULL);
        wchar_t *wa = (wchar_t *)malloc((need + 2) * sizeof(wchar_t));
        if (wa && GetFullPathNameW(w0, (DWORD)need + 2, wa, NULL)) {
            char *rp = fs_utf16_to_utf8(wa);
            if (rp) {
                for (char *q = rp; *q; q++) if (*q == 92) *q = '/';
                size_t l = strlen(rp);
                while (l > 1 && rp[l - 1] == '/') rp[--l] = 0;
                if (scap == 0) { scap = 16; stack = (char **)malloc(scap * sizeof(char *)); }
                if (stack) stack[sn++] = rp; else free(rp);
            }
        }
        free(wa); free(w0);
    }
    while (sn > 0) {
        char *dir = stack[--sn];
        wchar_t *pat = fs_to_extended(dir);
        if (!pat) { free(dir); continue; }
        size_t pl = wcslen(pat);
        wchar_t *with = (wchar_t *)realloc(pat, (pl + 3) * sizeof(wchar_t));
        if (!with) { free(pat); free(dir); continue; }
        wcscpy(with + pl, L"\\*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(with, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
        free(with);
        if (h == INVALID_HANDLE_VALUE) { free(dir); continue; }
        do {
            if (fd.cFileName[0] == L'.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) continue;
            char *nm = fs_utf16_to_utf8(fd.cFileName);
            if (!nm) continue;
            size_t dl = strlen(dir), nl = strlen(nm);
            char *child = (char *)malloc(dl + 1 + nl + 1);
            if (child) {
                memcpy(child, dir, dl); child[dl] = '/'; memcpy(child + dl + 1, nm, nl + 1);
                char *clow = (char *)malloc(dl + nl + 2);
                if (clow) {
                    for (size_t k = 0; k <= dl + nl; k++) {
                        char c = child[k] == 92 ? '/' : child[k];
                        clow[k] = (char)tolower((unsigned char)c);
                    }
                    int exc = measure_excluded(clow, ex, nex);
                    free(clow);
                    if (exc) { free(child); free(nm); continue; }
                }
                if (fs_fd_is_dir(&fd) && !fs_fd_is_reparse(&fd)) {
                    if (sn == scap) {
                        scap *= 2;
                        char **ns = (char **)realloc(stack, scap * sizeof(char *));
                        if (!ns) { free(child); free(nm); continue; }
                        stack = ns;
                    }
                    stack[sn++] = child;
                } else if (!fs_fd_is_reparse(&fd)) {
                    total += fs_find_data_size64(&fd);
                    free(child);
                } else free(child);
            } else free(child);
            free(nm);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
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
    if (nd->is_dir) { fprintf(f, ",\"dir\":1,\"self\":%llu", (unsigned long long)nd->self); }
    if (nd->is_denied) fputs(",\"denied\":1", f);
    if (nd->is_trunc) fputs(",\"trunc\":1", f);
    fputs(",\"children\":[", f);
    for (int c = nd->first_child; c >= 0; c = s->nodes[c].next_sib) {
        dump_node(f, s, c);
        if (s->nodes[c].next_sib >= 0) fputc(',', f);
    }
    fputs("]}", f);
}

int scan_dump_json(const Scanner *hs, const char *path_utf8,
                   const DSPair *top_files, int ntf,
                   const DSPair *top_dirs, int ntd,
                   const char *tree_digest)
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

static void dig_node(SB *sb, const ScanImpl *s, int node, const char *prefix)
{
    char line[8192];
    sprintf(line, "%s\t%llu\n", prefix, (unsigned long long)s->nodes[node].size);
    sb_add(sb, line);
    const Node *nd = &s->nodes[node];
    int n = nd->nchild;
    if (n <= 0) return;
    KV *kvs = (KV *)malloc((size_t)n * sizeof(KV));
    if (!kvs) return;
    int t = 0;
    for (int c = nd->first_child; c >= 0; c = s->nodes[c].next_sib)
        kvs[t++].k = name_of(s, c);
    t = 0;
    for (int c = nd->first_child; c >= 0; c = s->nodes[c].next_sib)
        kvs[t++].v = c;
    qsort(kvs, (size_t)n, sizeof(KV), cmp_kv);
    size_t pl = strlen(prefix);
    for (int i = 0; i < n; i++) {
        const char *cn = kvs[i].k;
        size_t need = pl + strlen(cn) + 2;
        char *cp = (char *)malloc(need);
        if (!cp) continue;
        if (pl) sprintf(cp, "%s/%s", prefix, cn);
        else strcpy(cp, cn);
        dig_node(sb, s, kvs[i].v, cp);
        free(cp);
    }
    free(kvs);
}

char *scan_tree_digest_hex(const Scanner *hs)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    SB sb; sb.buf = NULL; sb.len = sb.cap = 0;
    if (s->root >= 0) dig_node(&sb, s, s->root, "");
    if (!sb.buf) sb.buf = (char *)calloc(1, 1);
    unsigned char hash[32];
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hh = NULL;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0);
    if (st >= 0) st = BCryptCreateHash(alg, &hh, NULL, 0, NULL, 0, 0);
    if (st >= 0) st = BCryptHashData(hh, (PUCHAR)sb.buf, (ULONG)sb.len, 0);
    if (st >= 0) st = BCryptFinishHash(hh, hash, sizeof(hash), 0);
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    free(sb.buf);
    if (st < 0) return NULL;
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
    for (int i = 0; i < s->sp; i++) if (s->stack[i].handle) FindClose((HANDLE)s->stack[i].handle);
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

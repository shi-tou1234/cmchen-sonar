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
#include <limits.h>   /* INT_MAX：名字池偏移上限检查 */

typedef struct {
    XDir *dir;           /* 平台目录枚举句柄（首个条目由它自己缓冲，帧只管句柄） */
    int node;            /* 对应目录节点 */
    size_t path_len;     /* 当前目录在共享路径缓冲中的前缀长度 */
} Frame;

/* 数据按页增长，只有小型页表需要 realloc。索引和名字偏移可直接定位到页。 */
enum { NODE_PAGE = 2048, NAME_PAGE = 65536 };
typedef struct {
    Node *nodes;
    ScanFingerprint *fingerprints;
} NodePage;
typedef struct {
    NodePage *pages;
    int nnodes, page_count, page_cap, collect_fingerprints;
    char **names;
    int name_count, name_cap;
    size_t pool_used;
    Frame *stack; int sp, stack_cap;
    char *path, *low;     /* 深度优先枚举共享的绝对路径及排除比较缓冲 */
    size_t path_cap, low_cap, root_name_off;
    int done, root;
    char *abspath;   /* 根绝对路径（UTF-8，反斜杠风格，去尾部分隔符） */
    char *real_root; /* 扫描开始时解析的实际根，供清理授权使用。 */
    uint64_t files, dirs, denied, truncated;
    uint64_t bytes_seen;   /* 已见文件大小之和，扫描进度用 */
    const char *err;
    char **ex;       /* 排除前缀（小写、'/' 风格、无尾分隔符） */
    int nex;
    int excluded;    /* 命中排除而整棵跳过的目录数 */
    uint64_t vol_serial;  /* 根所在卷的序列号（xvol_serial）；0=拿不到 ⇒ Node.fid 全 0 */
    char ring[12][96]; int ring_n, ring_i; /* 最近条目名（文件流动画用），线程内自用 */
} ScanImpl;

/* Scanner 是 scan.h 中的不透明前向声明；本文件内以 ScanImpl 为真实布局 */

static Node *node_at(const ScanImpl *s, int i)
{
    return &s->pages[i / NODE_PAGE].nodes[i % NODE_PAGE];
}

static int add_node_page(ScanImpl *s)
{
    if (s->page_count == s->page_cap) {
        int cap = s->page_cap ? s->page_cap * 2 : 8;
        NodePage *pages = (NodePage *)realloc(s->pages, (size_t)cap * sizeof(*pages));
        if (!pages) return 0;
        s->pages = pages;
        s->page_cap = cap;
    }
    Node *nodes = (Node *)malloc(NODE_PAGE * sizeof(*nodes));
    if (!nodes) return 0;
    ScanFingerprint *fingerprints = NULL;
    if (s->collect_fingerprints) {
        fingerprints = (ScanFingerprint *)calloc(NODE_PAGE, sizeof(*fingerprints));
        if (!fingerprints) { free(nodes); return 0; }
    }
    s->pages[s->page_count++] = (NodePage){ nodes, fingerprints };
    return 1;
}

static int pool_add(ScanImpl *s, const char *name, size_t need)
{
    if (need > NAME_PAGE) return -1;
    size_t off = s->pool_used;
    if (off % NAME_PAGE + need > NAME_PAGE) off += NAME_PAGE - off % NAME_PAGE;
    if (off > (size_t)INT_MAX - need) return -1;
    if (off / NAME_PAGE >= (size_t)s->name_count) {
        if (s->name_count == s->name_cap) {
            int cap = s->name_cap ? s->name_cap * 2 : 8;
            char **pages = (char **)realloc(s->names, (size_t)cap * sizeof(*pages));
            if (!pages) return -1;
            s->names = pages;
            s->name_cap = cap;
        }
        char *page = (char *)malloc(NAME_PAGE);
        if (!page) return -1;
        s->names[s->name_count++] = page;
    }
    memcpy(s->names[off / NAME_PAGE] + off % NAME_PAGE, name, need);
    s->pool_used = off + need;
    return (int)off;
}

static int new_node(ScanImpl *s, int parent, const char *name, size_t name_len, int is_dir)
{
    if (s->nnodes == INT_MAX) return -1;
    if (s->nnodes / NODE_PAGE == s->page_count && !add_node_page(s)) return -1;
    Node *nd = node_at(s, s->nnodes);
    memset(nd, 0, sizeof(*nd));
    nd->parent = parent;
    nd->first_child = -1;
    nd->next_sib = -1;
    nd->is_dir = (unsigned)is_dir;
    nd->name_off = pool_add(s, name, name_len + 1);
    if (nd->name_off < 0) return -1;
    int idx = s->nnodes++;
    if (parent >= 0) {
        Node *p = node_at(s, parent);
        nd->next_sib = p->first_child;
        p->first_child = idx;
        p->nchild++;
    }
    return idx;
}

static const char *name_of(const ScanImpl *s, int node)
{
    if (node < 0 || node >= s->nnodes) return "";
    int off = node_at(s, node)->name_off;
    return s->names[off / NAME_PAGE] + off % NAME_PAGE;
}

/* 先计算长度，再从叶往根倒填，避免为祖先索引另分配数组。 */
static char *build_path(const ScanImpl *s, int node, int stop, const char *base, const char **rel)
{
    if (node < 0 || node >= s->nnodes) return NULL;
    size_t len = 0;
    int segments = 0;
    for (int i = node; i != stop; i = node_at(s, i)->parent) {
        len += strlen(name_of(s, i)) + 1;
        segments++;
    }
    if (segments) len--;   /* 相对路径没有尾部的分隔符 */
    size_t prefix = base ? strlen(base) : 0;
    int separator = prefix && segments && base[prefix - 1] != '/';
    size_t off = prefix + (size_t)separator + len;
    char *path = (char *)malloc(off + 1);
    if (!path) return NULL;
    path[off] = 0;
    for (int i = node; i != stop;) {
        const char *name = name_of(s, i);
        size_t n = strlen(name);
        off -= n;
        memcpy(path + off, name, n);
        i = node_at(s, i)->parent;
        if (i != stop) path[--off] = '/';
    }
    if (prefix) memcpy(path, base, prefix);
    if (separator) path[prefix] = '/';
    if (rel) *rel = path + prefix + separator;
    return path;
}

static int reserve_path(char **path, size_t *cap, size_t need)
{
    if (need <= *cap) return 1;
    size_t nc = *cap ? *cap * 2 : 512;
    if (nc < need) nc = need;
    char *p = (char *)realloc(*path, nc);
    if (!p) return 0;
    *path = p;
    *cap = nc;
    return 1;
}

static void push_dir(ScanImpl *s, int node, size_t len)
{
    XDir *d = xdir_open(s->path);
    if (!d) {
        node_at(s, node)->is_denied = 1;
        s->denied++;
        return;
    }
    if (s->sp >= s->stack_cap) {
        int nc = s->stack_cap ? s->stack_cap * 2 : 64;
        Frame *p = (Frame *)realloc(s->stack, (size_t)nc * sizeof(Frame));
        if (!p) { s->err = "OOM"; xdir_close(d); return; }
        s->stack = p;
        s->stack_cap = nc;
    }
    s->stack[s->sp++] = (Frame){ d, node, len };
}

/* 命中要求目录全路径等于前缀，或前缀后紧跟 '/'。 */
static int path_excluded(const ScanImpl *s, const char *low)
{
    if (s->nex <= 0) return 0;
    for (int i = 0; i < s->nex; i++) {
        size_t l = strlen(s->ex[i]);
        if (strncmp(low, s->ex[i], l) == 0 && (low[l] == 0 || low[l] == '/')) return 1;
    }
    return 0;
}

static void handle_entry(ScanImpl *s, int dir_node, const XDirEnt *e)
{
    const char *nm = e->name;
    if (!nm || !nm[0]) return;
    if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) return;
    size_t nl = strlen(nm);
    int ch = new_node(s, dir_node, nm, nl, e->is_dir);
    if (ch < 0) { s->err = "OOM or tree index limit"; return; }
    Node *nd = node_at(s, ch);
    if (e->is_link) {
        nd->is_trunc = 1;
        s->truncated++;
        return;
    }
    if (e->is_dir) {
        s->dirs++;  /* denied 目录也计数 */
        size_t pl = s->stack[s->sp - 1].path_len;
        size_t len = pl + 1 + nl;
        if (!reserve_path(&s->path, &s->path_cap, len + 1) ||
            (s->nex && !reserve_path(&s->low, &s->low_cap, len + 1))) {
            s->err = "OOM";
            return;
        }
        s->path[pl] = '/';
        memcpy(s->path + pl + 1, nm, nl + 1);
        if (s->nex) {
            s->low[pl] = '/';
            for (size_t k = 0; k <= nl; k++) {
                char c = nm[k] == '\\' ? '/' : nm[k];
                s->low[pl + 1 + k] = (char)tolower((unsigned char)c);
            }
        }
        if (s->nex && path_excluded(s, s->low)) {
            nd->is_trunc = 1;
            s->excluded++;
        } else {
            push_dir(s, ch, len);
        }
    } else {
        nd->size = e->size;
        node_at(s, dir_node)->size += e->size;
        ScanFingerprint *fp = s->pages[ch / NODE_PAGE].fingerprints;
        if (fp) {
            fp += ch % NODE_PAGE;
            if (e->fid && s->vol_serial) fp->fid = xfile_id_make(s->vol_serial, e->fid);
            fp->mtime = e->mtime;
            fp->ctime = e->ctime;
        }
        s->bytes_seen += e->size;
        s->files++;
    }
    /* 最近条目名：环形覆盖（网页文件流动画用） */
    {
        size_t cap = sizeof(s->ring[0]) - 1;
        size_t take = nl < cap ? nl : cap;
        memcpy(s->ring[s->ring_i], nm + nl - take, take + 1); /* 长名取尾部 */
        s->ring_i = (s->ring_i + 1) % 12;
        if (s->ring_n < 12) s->ring_n++;
    }
}

Scanner *scan_begin(const char *root_path_utf8, int collect_fingerprints)
{
    ScanImpl *s = (ScanImpl *)calloc(1, sizeof(ScanImpl));
    if (!s) return NULL;
    s->collect_fingerprints = collect_fingerprints;
    s->root = -1;
    char *rp = xpath_abs(root_path_utf8);
    if (!rp) { s->err = "abspath fail"; s->done = 1; return (Scanner *)s; }
    /* 根节点名 = 末段 */
    size_t l = strlen(rp);
    while (l > 1 && rp[l - 1] == '/') rp[--l] = 0;
#ifdef _WIN32
    while (l > 3 && (rp[l - 1] == '/' || rp[l - 1] == '\\')) rp[--l] = 0;
#endif
    char *base = rp + l;
    while (base > rp && base[-1] != '/'
#ifdef _WIN32
           && base[-1] != '\\'
#endif
    ) base--;
    s->root_name_off = (size_t)(base - rp);
    int root = new_node(s, -1, base, strlen(base), 1);
    s->root = root;
    if (root < 0) { s->err = "OOM"; s->done = 1; free(rp); return (Scanner *)s; }
    /* 根在 new_node 时 is_dir；dirs 计数：push_dir 成功或 denied 都算 1 个目录节点 */
    s->dirs = 1;
    s->real_root = xrealpath_utf8(rp);
#ifdef _WIN32
    for (size_t k = 0; rp[k]; k++) if (rp[k] == '\\') rp[k] = '/';
    for (char *p = s->real_root; p && *p; p++) if (*p == '\\') *p = '/';
#endif
    s->abspath = rp; /* 所有权入 s */
    if (collect_fingerprints) xvol_serial(rp, &s->vol_serial);
    if (!reserve_path(&s->path, &s->path_cap, l + 1)) {
        s->done = 1; s->err = "OOM";
        return (Scanner *)s;
    }
    memcpy(s->path, rp, l + 1);
    push_dir(s, root, l);
    if (!s->sp) {
        s->done = 1;
        if (!s->err) s->err = "root not enumerable";
    }
    return (Scanner *)s;
}

int scan_step_ms(Scanner *hs, int budget_ms)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (s->done) return 0;
    uint64_t t0 = xtick_ms();
    int dirs_finished = 0;
    unsigned tick = 0;
    while (s->sp > 0) {
        Frame *fr = &s->stack[s->sp - 1];
        XDirEnt e;
        int rc = xdir_next(fr->dir, &e);   /* 首次调用取到 open 时缓冲的首个条目 */
        if (rc > 0) {
            handle_entry(s, fr->node, &e); /* 可能 push_dir 令栈 realloc */
            if (s->err) break;
        } else {
            xdir_close(fr->dir);
            fr->dir = NULL;
            s->sp--;
            dirs_finished++;
            Node *dir = node_at(s, fr->node);
            if (dir->parent >= 0) node_at(s, dir->parent)->size += dir->size;
            if (rc < 0) {   /* 中途出错（对应旧 ERROR_NO_MORE_FILES 之外的失败） */
                dir->is_denied = 1;
                s->denied++;
            }
        }
        /* 每 256 个条目才查一次时钟：百万文件省下百万次时钟调用，超预算最多多跑
         * 256 个条目的时间（亚毫秒）；budget<=0 时退回逐条检查（语义=不超预算）。 */
        if ((++tick & 255u) == 0 || budget_ms <= 0) {
            if ((long long)(xtick_ms() - t0) >= budget_ms) return dirs_finished;
        }
    }
    s->done = 1;
    return dirs_finished;
}

int scan_done(const Scanner *hs) { return ((const ScanImpl *)hs)->done; }

int scan_set_excludes(Scanner *hs, const char *const *prefixes_utf8, int n)
{
    ScanImpl *s = (ScanImpl *)hs;
    if (!s || !s->abspath || n <= 0 || !prefixes_utf8) return -1;
    size_t root_len = strlen(s->abspath);
    if (!reserve_path(&s->low, &s->low_cap, root_len + 1)) return -1;
    for (size_t k = 0; k <= root_len; k++)
        s->low[k] = (char)tolower((unsigned char)s->abspath[k]);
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
    if (bytes) *bytes = s->bytes_seen;   /* O(1) 累计的已见字节（扫描中也实时可见） */
    if (cur_dir && cur_sz) {
        cur_dir[0] = 0;
        if (s->sp > 0) {
            size_t len = s->stack[s->sp - 1].path_len - s->root_name_off;
            if (len >= cur_sz) len = cur_sz - 1;
            memcpy(cur_dir, s->path + s->root_name_off, len);
            cur_dir[len] = 0;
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

const char *scan_name(const Scanner *hs, int node) { return name_of((const ScanImpl *)hs, node); }
char *scan_full_path(const Scanner *hs, int node)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    return build_path(s, node, -1, NULL, NULL);
}

char *scan_rel_path(const Scanner *hs, int node)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    return build_path(s, node, s->root, NULL, NULL);
}

char *scan_abs_path(const Scanner *hs, int node, const char **rel)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    return build_path(s, node, s->root, s->abspath, rel);
}

int scan_visit_files(const Scanner *hs, ScanFileVisitor visit, void *ctx)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    if (s->root < 0) return 1;
    char local[1024];
    char *path = local;
    size_t cap = sizeof local, prefix = 0;
    int i = node_at(s, s->root)->first_child;
    while (i >= 0) {
        const Node *nd = node_at(s, i);
        if (!nd->is_trunc && (!nd->is_dir || nd->first_child >= 0)) {
            const char *name = name_of(s, i);
            size_t len = strlen(name);
            size_t end = prefix + len;
            if (end + 1 > cap) {
                size_t nc = cap * 2;
                if (nc < end + 1) nc = end + 1;
                char *grown = (char *)malloc(nc);
                if (!grown) {
                    if (path != local) free(path);
                    return 0;
                }
                memcpy(grown, path, prefix);
                if (path != local) free(path);
                path = grown;
                cap = nc;
            }
            memcpy(path + prefix, name, len);
            if (nd->is_dir) {
                path[end] = '/';
                prefix = end + 1;
                i = nd->first_child;
                continue;
            }
            path[end] = 0;
            visit(path, nd->size, ctx);
        }
        /* 当前目录走到底后，沿父链回退并同步收短前缀，再访问下一个兄弟。 */
        while (nd->next_sib < 0 && nd->parent != s->root) {
            nd = node_at(s, nd->parent);
            prefix--;
            while (prefix && path[prefix - 1] != '/') prefix--;
        }
        i = nd->next_sib;
    }
    if (path != local) free(path);
    return 1;
}

ScanFingerprint scan_fingerprint(const Scanner *hs, int node)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    if (node < 0 || node >= s->nnodes) return (ScanFingerprint){ 0 };
    const ScanFingerprint *page = s->pages[node / NODE_PAGE].fingerprints;
    return page ? page[node % NODE_PAGE] : (ScanFingerprint){ 0 };
}

void scan_release_fingerprints(Scanner *hs)
{
    ScanImpl *s = (ScanImpl *)hs;
    for (int i = 0; i < s->page_count; i++) {
        free(s->pages[i].fingerprints);
        s->pages[i].fingerprints = NULL;
    }
    s->collect_fingerprints = 0;
}

int scan_node_count(const Scanner *hs) { return ((const ScanImpl *)hs)->nnodes; }
const Node *scan_node(const Scanner *hs, int i)
{
    const ScanImpl *s = (const ScanImpl *)hs;
    return (i >= 0 && i < s->nnodes) ? node_at(s, i) : NULL;
}
int scan_root(const Scanner *hs) { return ((const ScanImpl *)hs)->root; }
const char *scan_abspath(const Scanner *hs) { return ((const ScanImpl *)hs)->abspath; }
const char *scan_real_root(const Scanner *hs) { return ((const ScanImpl *)hs)->real_root; }

/* 打一个节点的头部（直到 "children": [ 为止） */
static void dump_head(FILE *f, const ScanImpl *s, int node)
{
    const Node *nd = node_at(s, node);
    fputc('{', f);
    fputs("\"name\":\"", f);
    const char *nm = name_of(s, node);
    for (; *nm; nm++) {
        if (*nm == '"' || *nm == '\\') fputc('\\', f);
        if ((unsigned char)*nm >= 0x20) fputc(*nm, f);
    }
    fprintf(f, "\",\"size\":%llu", (unsigned long long)nd->size);
    if (nd->is_dir) { fputs(",\"dir\":1,\"self\":0", f); }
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
    st[sp].node = root; st[sp].next = node_at(s, root)->first_child; st[sp].any_done = 0; sp++;
    while (sp > 0) {
        DumpFrame *fr = &st[sp - 1];
        int c = fr->next;
        if (c < 0) {                    /* 孩子出完了：收尾并弹帧 */
            fputs("]}", f);
            sp--;
            continue;
        }
        fr->next = node_at(s, c)->next_sib;
        if (fr->any_done) fputc(',', f);   /* 逗号在"非第一个孩子"前面加，等价于原来的"非最后一个后面加" */
        fr->any_done = 1;
        dump_head(f, s, c);
        if (sp >= cap) {
            int nc = cap * 2;
            DumpFrame *p = (DumpFrame *)realloc(st, (size_t)nc * sizeof(DumpFrame));
            if (!p) break;   /* 内存不够：输出到此为止（JSON 不完整=错误，不产出半截看似正常的树） */
            st = p; cap = nc;
        }
        st[sp].node = c; st[sp].next = node_at(s, c)->first_child; st[sp].any_done = 0; sp++;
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
    /* 大树 JSON 是百万级 fputc/fprintf 微调用：默认缓冲区下 flush 太频。
     * 交给 stdio 一块 1MB 缓冲区（buf=NULL 由它自管），写盘次数降两个数量级。 */
    setvbuf(f, NULL, _IOFBF, 1u << 20);
    fputs("{\"v\":1,\"stats\":{\"nodes\":", f);
    fprintf(f, "%d,\"files\":%llu,\"dirs\":%llu,\"denied\":%llu,\"truncated\":%llu,\"total_size\":",
            s->nnodes, (unsigned long long)s->files, (unsigned long long)s->dirs,
            (unsigned long long)s->denied, (unsigned long long)s->truncated);
    fprintf(f, "%llu},\"root\":", (unsigned long long)(s->root >= 0 ? node_at(s, s->root)->size : 0));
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

/* ---- 树摘要：DFS（子节点按名升序）行 "relpath\tsize\n"，SHA-256 hex ----
 * 2026-10-05 审查修订：改流式哈希——旧版先把整棵树的文本攒进内存再一次性 SHA-256，
 * 百万节点可达数百 MB，且 sb_add 的 OOM 会静默产出部分文本的摘要；现在逐行喂给
 * XSha256Ctx，内存里只有一行的余量，失败语义也变得干净。 */

typedef struct { const char *k; int v; } KV;
static int cmp_kv(const void *a, const void *b)
{
    const KV *x = (const KV *)a, *y = (const KV *)b;
    return strcmp(x->k, y->k);
}

/* 摘要遍历同样是显式栈（同 dump_node 的理由）：每帧自带"排好序的孩子清单"和本节点前缀串。
 * 输出与递归版逐字节一致：先本行（prefix\tsize\n），再按孩子名升序逐个下钻。 */
typedef struct { int node; char *prefix; KV *kvs; int n, idx; } DigFrame;

static void dig_frame_open(DigFrame *fr, const ScanImpl *s, int node, char *prefix)
{
    fr->node = node; fr->prefix = prefix; fr->kvs = NULL; fr->n = 0; fr->idx = 0;
    int n = node_at(s, node)->nchild;
    if (n <= 0) return;
    KV *kvs = (KV *)malloc((size_t)n * sizeof(KV));
    if (!kvs) return;   /* 内存不够：这个节点的孩子全跳过（同递归版的 return） */
    int t = 0;
    for (int c = node_at(s, node)->first_child; c >= 0; c = node_at(s, c)->next_sib)
        kvs[t++].k = name_of(s, c);
    t = 0;
    for (int c = node_at(s, node)->first_child; c >= 0; c = node_at(s, c)->next_sib)
        kvs[t++].v = c;
    qsort(kvs, (size_t)n, sizeof(KV), cmp_kv);
    fr->kvs = kvs; fr->n = n;
}

static void dig_emit(XSha256Ctx *h, const char *prefix, uint64_t size)
{
    char szbuf[32];
    int n = snprintf(szbuf, sizeof szbuf, "\t%llu\n", (unsigned long long)size);
    if (prefix[0]) xsha256_update(h, prefix, strlen(prefix));
    if (n > 0) xsha256_update(h, szbuf, (size_t)n);
}

static void dig_node(XSha256Ctx *h, const ScanImpl *s, int root, const char *prefix)
{
    int cap = 64, sp = 0;
    DigFrame *st = (DigFrame *)malloc((size_t)cap * sizeof(DigFrame));
    if (!st) return;
    char *rp = strdup(prefix);
    if (!rp) { free(st); return; }
    dig_emit(h, rp, node_at(s, root)->size);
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
        dig_emit(h, cp, node_at(s, child)->size);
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
    XSha256Ctx ctx;
    xsha256_init(&ctx);
    if (s->root >= 0) dig_node(&ctx, s, s->root, "");
    unsigned char hash[32];
    if (!xsha256_final(&ctx, hash)) return NULL;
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
    for (int i = 0; i < s->sp; i++) {
        if (s->stack[i].dir) xdir_close(s->stack[i].dir);
    }
    for (int i = 0; i < s->nex; i++) free(s->ex[i]);
    free(s->ex);
    scan_release_fingerprints(hs);
    for (int i = 0; i < s->page_count; i++) free(s->pages[i].nodes);
    for (int i = 0; i < s->name_count; i++) free(s->names[i]);
    free(s->stack); free(s->pages); free(s->names); free(s->abspath); free(s->real_root);
    free(s->path); free(s->low); free(s);
}


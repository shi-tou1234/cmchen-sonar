/* 去重流水线：大小分桶 → 头尾 4KB 抽样 xxh64 → 全量 xxh64；
 * 哈希桶按"精确键"分组（槽内哈希冲突不算同组）。
 *
 * v2.0.0 的两处提速（这一段是 README 自己承认"比扫描还慢"的一步）：
 *   ① 抽样与全量哈希都改成**并行**：工作池里的每个线程自己抢下标、写自己的结果槽，
 *      所以不需要任何锁来保护结果（只有抢任务的计数器是原子的）。
 *      每个线程自带 64KB 缓冲与 xxh64 状态，不再"每个文件 malloc 一次"。
 *   ② 结果确定性与串行版完全一致：每个文件独立算哈希，最后再顺序分组——
 *      并行只改变"谁算的"，不改变"算出来是什么"。
 * 另外去掉了 Windows 专属的 FILE_FLAG_SEQUENTIAL_SCAN：改用标准库的顺序读，
 * 三平台共用一条代码路径（那是给缓存管理器的提示，不是正确性的一部分）。 */
#include "dedup.h"
#include "plat.h"
#include "pathutil.h"
#include "xxhash.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SAMPLE_BYTES 4096

typedef struct HK { uint64_t key; int node; struct HK *next; } HK;
typedef struct { HK **slots; unsigned cap; } HMap;

static void hm_init(HMap *m, unsigned cap)
{
    m->cap = 16;
    while (m->cap < cap) m->cap <<= 1;
    m->slots = (HK **)calloc(m->cap, sizeof(HK *));
}
static void hm_free(HMap *m)
{
    if (!m->slots) return;
    for (unsigned i = 0; i < m->cap; i++) {
        HK *k = m->slots[i];
        while (k) { HK *nx = k->next; free(k); k = nx; }
    }
    free(m->slots); m->slots = NULL;
}
static uint64_t mix64(uint64_t x)
{
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33; return x;
}
static void hm_add(HMap *m, uint64_t key, int node)
{
    unsigned i = (unsigned)(mix64(key) & (m->cap - 1));
    HK *k = (HK *)malloc(sizeof(HK));
    if (!k) return;
    k->key = key; k->node = node; k->next = m->slots[i];
    m->slots[i] = k;
}
static int hm_seen(HMap *m, uint64_t key)
{
    unsigned i = (unsigned)(mix64(key) & (m->cap - 1));
    for (HK *k = m->slots[i]; k; k = k->next) if (k->key == key) return 1;
    return 0;
}

typedef struct { int *v; int n, cap; } IArr;
static void ia_push(IArr *a, int x)
{
    if (a->n >= a->cap) { a->cap = a->cap ? a->cap * 2 : 64; a->v = (int *)realloc(a->v, (size_t)a->cap * sizeof(int)); }
    if (a->v) a->v[a->n++] = x;
}

/* 槽链中所有精确等于 key 的成员 */
static void slot_members(HK *chain, uint64_t key, IArr *out)
{
    for (HK *q = chain; q; q = q->next) if (q->key == key) ia_push(out, q->node);
}

static char *full_path_of(const Scanner *s, int node)
{
    char *rel = scan_rel_path(s, node);
    if (!rel) return NULL;
    char *full = path_join(scan_abspath(s), rel);
    free(rel);
    return full;
}

/* ==================== 并行哈希 ==================== */
/* 每个线程自带缓冲与哈希状态；结果写进调用方给的数组的**各自下标**，所以无需加锁。
 * 唯一共享的可变状态是任务计数器，用原子自增抢。 */
typedef struct {
    const Scanner *s;
    const int *nodes;
    int cnt;
    volatile long next;
    uint64_t *hashes;
    uint64_t *ids;      /* 可为 NULL：只有全量阶段要它（硬链接识别） */
    unsigned char *oks;
    int want_id;
} HashPool;

static int hash_one(const Scanner *s, int node, unsigned char *buf, XXH64_state_t *st,
                    uint64_t *out_hash, uint64_t *out_id, int want_id)
{
    uint64_t size = scan_node(s, node)->self;
    if (size == 0) return 0;
    char *full = full_path_of(s, node);
    if (!full) return 0;
    FILE *f = plat_fopen(full, "rb");
    if (!f) { free(full); return 0; }
    if (want_id && out_id) {
        uint64_t id[2];
        if (plat_file_id(full, id)) *out_id = id[0] * 0x9E3779B97F4A7C15ULL ^ id[1];
        else *out_id = 0;
    }
    free(full);

    int ok = 0;
    if (want_id) {
        /* 全量：流式读到 EOF */
        XXH64_reset(st, 0);
        for (;;) {
            size_t rd = fread(buf, 1, 65536, f);
            if (rd == 0) break;
            XXH64_update(st, buf, rd);
        }
        *out_hash = XXH64_digest(st);
        ok = 1;
    } else {
        /* 抽样：头 4KB + 尾 4KB（文件 ≤4KB 时头尾是同一段，只读一次）。
         * 注意成功判据是"两次读都读满"，不是"读到的字节数等于头段长度"——
         * 后者在文件 >4KB 时恒为假（got 会变成 8192），是个真实踩过的坑。 */
        int ok2 = 1;
        size_t got = 0;
        size_t head = size < SAMPLE_BYTES ? (size_t)size : SAMPLE_BYTES;
        if (fread(buf, 1, head, f) != head) ok2 = 0;
        else got = head;
        if (ok2 && size > SAMPLE_BYTES) {
            if (!plat_fseek(f, size - SAMPLE_BYTES)) ok2 = 0;
            else {
                size_t rd = fread(buf + got, 1, SAMPLE_BYTES, f);
                if (rd != SAMPLE_BYTES) ok2 = 0;
                else got += rd;
            }
        }
        if (ok2) {
            *out_hash = XXH64(buf, got, 0x5ED6ULL);
            ok = 1;
        }
    }
    fclose(f);
    return ok;
}

static DS_THREAD_RET DS_THREAD_CALL hash_worker(void *arg)
{
    HashPool *p = (HashPool *)arg;
    unsigned char *buf = (unsigned char *)malloc(65536);
    XXH64_state_t *st = XXH64_createState();
    if (!buf || !st) { free(buf); if (st) XXH64_freeState(st); return DS_THREAD_RETURN; }
    for (;;) {
        long i = plat_atomic_add(&p->next, 1);
        if (i >= p->cnt) break;
        p->oks[i] = (unsigned char)hash_one(p->s, p->nodes[i], buf, st,
                                            &p->hashes[i],
                                            p->want_id && p->ids ? &p->ids[i] : NULL,
                                            p->want_id);
    }
    free(buf);
    XXH64_freeState(st);
    return DS_THREAD_RETURN;
}

/* 并行算完 nodes[0..cnt) 的哈希。cnt 小的时候不开线程（省下建线程的开销）。 */
static void parallel_hash(const Scanner *s, const int *nodes, int cnt,
                          uint64_t *hashes, uint64_t *ids, unsigned char *oks, int want_id)
{
    if (cnt <= 0) return;
    int workers = plat_cpu_count();
    if (workers > 8) workers = 8;          /* 磁盘是瓶颈，开太多反而互相抢 */
    if (workers > cnt) workers = cnt;
    if (workers <= 1 || cnt < 64) {
        /* 太小的一组：直接串行，省掉建线程的开销 */
        unsigned char *buf = (unsigned char *)malloc(65536);
        XXH64_state_t *st = XXH64_createState();
        for (int i = 0; i < cnt; i++) {
            if (buf && st)
                oks[i] = (unsigned char)hash_one(s, nodes[i], buf, st, &hashes[i],
                                                 want_id && ids ? &ids[i] : NULL, want_id);
            else oks[i] = 0;
        }
        free(buf);
        if (st) XXH64_freeState(st);
        return;
    }

    HashPool p;
    memset(&p, 0, sizeof p);
    p.s = s; p.nodes = nodes; p.cnt = cnt;
    p.hashes = hashes; p.ids = ids; p.oks = oks; p.want_id = want_id;

    PlatThread *ths = (PlatThread *)calloc((size_t)workers, sizeof(PlatThread));
    int started = 0;
    if (ths) {
        for (int i = 0; i < workers; i++) {
            if (!plat_thread_start(&ths[i], hash_worker, &p)) break;
            started++;
        }
    }
    if (started == 0) {
        /* 线程起不来（资源紧张）：退回串行，功能不受影响 */
        free(ths);
        unsigned char *buf = (unsigned char *)malloc(65536);
        XXH64_state_t *st = XXH64_createState();
        for (int i = 0; i < cnt; i++) {
            if (buf && st)
                oks[i] = (unsigned char)hash_one(s, nodes[i], buf, st, &hashes[i],
                                                 want_id && ids ? &ids[i] : NULL, want_id);
            else oks[i] = 0;
        }
        free(buf);
        if (st) XXH64_freeState(st);
        return;
    }
    /* 主线程也一起干活：不然 workers-1 个线程跑完还得等主线程闲着 */
    hash_worker(&p);
    for (int i = 0; i < started; i++) plat_thread_join(&ths[i], -1);
    free(ths);
}

/* ==================== 三个阶段 ==================== */

typedef struct { DupGroup *groups; int n; } GAcc;

static int cmp_int_asc(const void *a, const void *b)
{
    return (*(const int *)a - *(const int *)b);
}

static void full_stage(const Scanner *s, const int *nodes, int cnt, uint64_t file_size, GAcc *acc)
{
    if (cnt < 2) return;
    uint64_t *hashes = (uint64_t *)calloc((size_t)cnt, sizeof(uint64_t));
    uint64_t *ids = (uint64_t *)calloc((size_t)cnt, sizeof(uint64_t));
    unsigned char *oks = (unsigned char *)calloc((size_t)cnt, 1);
    if (!hashes || !ids || !oks) { free(hashes); free(ids); free(oks); return; }
    parallel_hash(s, nodes, cnt, hashes, ids, oks, 1);

    HMap byFull; hm_init(&byFull, (unsigned)cnt * 2);
    HMap idmap; hm_init(&idmap, (unsigned)cnt * 2);
    for (int j = 0; j < cnt; j++) {
        if (!oks[j]) continue;
        if (ids[j] && hm_seen(&idmap, ids[j])) continue; /* 硬链接只留首个 */
        if (ids[j]) hm_add(&idmap, ids[j], nodes[j]);
        hm_add(&byFull, hashes[j], nodes[j]);
    }
    for (unsigned b = 0; b < byFull.cap; b++) {
        for (HK *k = byFull.slots[b]; k; k = k->next) {
            int earlier = 0;
            for (HK *q = byFull.slots[b]; q != k; q = q->next) if (q->key == k->key) { earlier = 1; break; }
            if (earlier) continue;
            IArr mem; mem.v = NULL; mem.n = mem.cap = 0;
            slot_members(byFull.slots[b], k->key, &mem);
            if (mem.n >= 2) {
                DupGroup *ng = (DupGroup *)realloc(acc->groups, (size_t)(acc->n + 1) * sizeof(DupGroup));
                if (!ng) { free(mem.v); continue; }
                acc->groups = ng;
                acc->groups[acc->n].size = file_size;
                acc->groups[acc->n].hash = k->key; /* 槽键即全量 xxh64 */
                qsort(mem.v, (size_t)mem.n, sizeof(int), cmp_int_asc);
                acc->groups[acc->n].members = mem.v;
                acc->groups[acc->n].n = mem.n;
                acc->n++;
            } else free(mem.v);
        }
    }
    hm_free(&byFull); hm_free(&idmap);
    free(hashes); free(ids); free(oks);
}

static void samp_stage(const Scanner *s, const int *nodes, int cnt, uint64_t file_size, GAcc *acc)
{
    if (cnt < 2) return;
    uint64_t *hashes = (uint64_t *)calloc((size_t)cnt, sizeof(uint64_t));
    unsigned char *oks = (unsigned char *)calloc((size_t)cnt, 1);
    if (!hashes || !oks) { free(hashes); free(oks); return; }
    parallel_hash(s, nodes, cnt, hashes, NULL, oks, 0);

    HMap bySamp; hm_init(&bySamp, (unsigned)cnt * 2);
    for (int j = 0; j < cnt; j++) {
        if (oks[j]) hm_add(&bySamp, hashes[j], nodes[j]);
    }
    for (unsigned b = 0; b < bySamp.cap; b++) {
        for (HK *k = bySamp.slots[b]; k; k = k->next) {
            int earlier = 0;
            for (HK *q = bySamp.slots[b]; q != k; q = q->next) if (q->key == k->key) { earlier = 1; break; }
            if (earlier) continue;
            IArr mem; mem.v = NULL; mem.n = mem.cap = 0;
            slot_members(bySamp.slots[b], k->key, &mem);
            if (mem.n >= 2) full_stage(s, mem.v, mem.n, file_size, acc);
            free(mem.v);
        }
    }
    hm_free(&bySamp);
    free(hashes); free(oks);
}

int dup_run(const Scanner *s, DupGroup **out)
{
    int N = scan_node_count(s), root = scan_root(s);
    HMap bySize; hm_init(&bySize, (unsigned)N * 2);
    for (int i = 0; i < N; i++) {
        const Node *nd = scan_node(s, i);
        if (i == root || !nd || nd->is_dir || nd->is_trunc || nd->self == 0) continue;
        hm_add(&bySize, nd->self, i);
    }
    GAcc acc; acc.groups = NULL; acc.n = 0;
    for (unsigned b = 0; b < bySize.cap; b++) {
        for (HK *k = bySize.slots[b]; k; k = k->next) {
            int earlier = 0;
            for (HK *q = bySize.slots[b]; q != k; q = q->next) if (q->key == k->key) { earlier = 1; break; }
            if (earlier) continue;
            IArr mem; mem.v = NULL; mem.n = mem.cap = 0;
            slot_members(bySize.slots[b], k->key, &mem);
            if (mem.n >= 2) samp_stage(s, mem.v, mem.n, k->key, &acc);
            free(mem.v);
        }
    }
    hm_free(&bySize);
    if (out) *out = acc.groups;
    else { for (int i = 0; i < acc.n; i++) free(acc.groups[i].members); free(acc.groups); }
    return acc.n;
}

void dup_free(DupGroup *groups, int n)
{
    for (int i = 0; i < n; i++) free(groups[i].members);
    free(groups);
}

static int cmp_p(const void *a, const void *b)
{
    return strcmp(*(const char **)a, *(const char **)b);
}

/* 组序：size 降序，同 size 按"首个成员路径"升序，最后用原下标兜底保证确定性。
 * 原来这里是插入排序（O(k²)）；组数上限 50 时看不出差别，但上限一旦放宽就会变成瓶颈，
 * 而且 qsort 的显式兜底键让"顺序"这件事不再依赖排序算法的稳定性。 */
typedef struct { int idx; uint64_t size; const char *first; } OrdEnt;

static int cmp_ord(const void *a, const void *b)
{
    const OrdEnt *x = (const OrdEnt *)a, *y = (const OrdEnt *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    int c = strcmp(x->first, y->first);
    if (c) return c;
    return x->idx - y->idx;
}

int dup_report_json(const Scanner *s, const DupGroup *groups, int n, const char *path_utf8)
{
    FILE *f = plat_fopen(path_utf8, "wb");
    if (!f) return -1;
    /* 先算好每组排序后的成员表，顺便记住首个成员路径（组序要用） */
    char ***members = (char ***)calloc((size_t)(n ? n : 1), sizeof(char **));
    OrdEnt *ord = (OrdEnt *)calloc((size_t)(n ? n : 1), sizeof(OrdEnt));
    if (!members || !ord) { free(members); free(ord); fclose(f); return -1; }
    for (int i = 0; i < n; i++) {
        const DupGroup *g = &groups[i];
        char **ps = (char **)malloc((size_t)g->n * sizeof(char *));
        if (!ps) { ps = (char **)calloc(1, sizeof(char *)); }
        for (int j = 0; j < g->n; j++) ps[j] = scan_rel_path(s, g->members[j]);
        qsort(ps, (size_t)g->n, sizeof(char *), cmp_p);
        members[i] = ps;
        ord[i].idx = i;
        ord[i].size = g->size;
        ord[i].first = (g->n > 0 && ps[0]) ? ps[0] : "";
    }
    qsort(ord, (size_t)n, sizeof(OrdEnt), cmp_ord);

    fputs("{\"v\":1,\"groups\":[", f);
    for (int oi = 0; oi < n; oi++) {
        const DupGroup *g = &groups[ord[oi].idx];
        char **ps = members[ord[oi].idx];
        fprintf(f, "%s{\"size\":%llu,\"members\":[", oi ? "," : "", (unsigned long long)g->size);
        for (int j = 0; j < g->n; j++) {
            fprintf(f, "%s\"", j ? "," : "");
            const char *p = ps[j] ? ps[j] : "";
            for (; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
            fputc('"', f);
        }
        fputs("]}", f);
    }
    fputs("]}\n", f);
    fclose(f);
    for (int i = 0; i < n; i++) {
        if (!members[i]) continue;
        for (int j = 0; j < groups[i].n; j++) free(members[i][j]);
        free(members[i]);
    }
    free(members);
    free(ord);
    return 0;
}

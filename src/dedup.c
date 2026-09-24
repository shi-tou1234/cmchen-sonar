/* 去重流水线：大小分桶 → 头尾 4KB 抽样 xxh64 → 全量 xxh64；
 * 哈希桶按"精确键"分组（槽内哈希冲突不算同组）。 */
#include "dedup.h"
#include "fsutil.h"
#include "xplat.h"
#include "xxhash.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define SAMPLE_BYTES 4096

/* ---------- 停止钩子（见 dedup.h）：stop 标志置位后尽快整批放弃 ---------- */
static volatile int32_t *g_cancel;
void dup_set_cancel(volatile int32_t *flag) { g_cancel = flag; }
static int dup_cancelled(void)
{
    return g_cancel && xatomic_load32(g_cancel) != 0;
}

typedef struct HK { uint64_t key; int node; struct HK *next; } HK;
typedef struct { HK **slots; unsigned cap; } HMap;

static void hm_init(HMap *m, unsigned cap)
{
    m->cap = 16;
    while (m->cap < cap) m->cap <<= 1;
    m->slots = (HK **)calloc(m->cap, sizeof(HK *));
    if (!m->slots) m->cap = 0;   /* 内存不够：退化成空表，add/seen 都会安静跳过（见下） */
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
    if (!m->slots) return;   /* 空表（初始化失败）：宁可不分组，也不能拿空指针去寻址 */
    unsigned i = (unsigned)(mix64(key) & (m->cap - 1));
    HK *k = (HK *)malloc(sizeof(HK));
    if (!k) return;
    k->key = key; k->node = node; k->next = m->slots[i];
    m->slots[i] = k;
}
static int hm_seen(HMap *m, uint64_t key)
{
    if (!m->slots) return 0;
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

/* 节点 → 只读句柄：rel 路径拼到根上，走平台层打开（占用/不存在返回 NULL） */
static XFile *open_node(const Scanner *s, int node)
{
    char *rel = scan_rel_path(s, node);
    if (!rel) return NULL;
    char *full = fs_path_join(scan_abspath(s), rel);
    free(rel);
    if (!full) return NULL;
    XFile *f = xfile_open_ro(full);
    free(full);
    return f;
}

static int sample_hash(const Scanner *s, int node, uint64_t *out)
{
    uint64_t size = scan_node(s, node)->self;
    if (size == 0) return 0;
    XFile *f = open_node(s, node);
    if (!f) return 0;
    unsigned char buf[SAMPLE_BYTES * 2];
    size_t got = 0, rd = 0;
    size_t head = size < SAMPLE_BYTES ? (size_t)size : SAMPLE_BYTES;
    int ok = xfile_pread(f, 0, buf, head, &rd) && rd > 0;
    got = rd;
    if (ok && size > SAMPLE_BYTES) {
        ok = xfile_pread(f, size - SAMPLE_BYTES, buf + got, SAMPLE_BYTES, &rd) && rd > 0;
        got += rd;
    }
    if (ok) *out = XXH64(buf, got, 0x5ED6ULL);
    xfile_close(f);
    return ok;
}

static int full_hash(const Scanner *s, int node, uint64_t *out, uint64_t *idkey)
{
    XFile *f = open_node(s, node);
    if (!f) return 0;
    if (idkey && !xfile_ident(f, idkey)) *idkey = 0;
    unsigned char *buf = (unsigned char *)malloc(65536);
    if (!buf) { xfile_close(f); return 0; }
    XXH64_state_t *st = XXH64_createState();
    XXH64_reset(st, 0);
    uint64_t off = 0;
    for (;;) {
        size_t rd = 0;
        if (dup_cancelled()) break;   /* 停止要求：大文件读到一半也放下（结果整批作废，见 dup_set_cancel） */
        if (!xfile_pread(f, off, buf, 65536, &rd) || rd == 0) break;
        XXH64_update(st, buf, rd);
        off += rd;
    }
    *out = XXH64_digest(st);
    XXH64_freeState(st);
    free(buf);
    xfile_close(f);
    return 1;
}

static int cmp_int_asc(const void *a, const void *b)
{
    return (*(const int *)a - *(const int *)b);
}

typedef struct { DupGroup *groups; int n; } GAcc;

static void full_stage(const Scanner *s, const int *nodes, int cnt, uint64_t file_size, GAcc *acc)
{
    HMap byFull; hm_init(&byFull, (unsigned)cnt * 2);
    HMap ids; hm_init(&ids, (unsigned)cnt * 2);
    for (int j = 0; j < cnt && !dup_cancelled(); j++) {
        uint64_t fh, idk = 0;
        if (!full_hash(s, nodes[j], &fh, &idk)) continue;
        if (idk && hm_seen(&ids, idk)) continue; /* 硬链接只留首个 */
        if (idk) hm_add(&ids, idk, nodes[j]);
        hm_add(&byFull, fh, nodes[j]);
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
                if (!ng) { free(mem.v); continue; }   /* 内存不够：这一组不放，旧表原样留着 */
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
    hm_free(&byFull); hm_free(&ids);
}

static void samp_stage(const Scanner *s, const int *nodes, int cnt, uint64_t file_size, GAcc *acc)
{
    HMap bySamp; hm_init(&bySamp, (unsigned)cnt * 2);
    for (int j = 0; j < cnt && !dup_cancelled(); j++) {
        uint64_t sh;
        if (sample_hash(s, nodes[j], &sh)) hm_add(&bySamp, sh, nodes[j]);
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
    for (unsigned b = 0; b < bySize.cap && !dup_cancelled(); b++) {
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
    if (dup_cancelled()) {
        /* 停止要求：中途可能有残缺哈希，已积累的组整批作废（见 dup_set_cancel 注释） */
        for (int i = 0; i < acc.n; i++) free(acc.groups[i].members);
        free(acc.groups);
        if (out) *out = NULL;
        return 0;
    }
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

int dup_report_json(const Scanner *s, const DupGroup *groups, int n, const char *path_utf8)
{
    char **first = (char **)calloc((size_t)(n ? n : 1), sizeof(char *));
    int *order = (int *)malloc((size_t)(n ? n : 1) * sizeof(int));
    if (!first || !order) { free(first); free(order); return -1; }
    for (int i = 0; i < n; i++) {
        const DupGroup *g = &groups[i];
        char **ps = (char **)malloc((size_t)g->n * sizeof(char *));
        if (!ps) { for (int k = 0; k < i; k++) free(first[k]); free(first); free(order); return -1; }
        for (int j = 0; j < g->n; j++) ps[j] = scan_rel_path(s, g->members[j]);
        qsort(ps, (size_t)g->n, sizeof(char *), cmp_p);
        first[i] = ps[0];
        for (int j = 1; j < g->n; j++) free(ps[j]);
        free(ps);
        order[i] = i;
    }
    for (int i = 1; i < n; i++) {
        int key = order[i];
        int j = i - 1;
        while (j >= 0 && (groups[order[j]].size < groups[key].size ||
               (groups[order[j]].size == groups[key].size && strcmp(first[order[j]], first[key]) > 0))) {
            order[j + 1] = order[j]; j--;
        }
        order[j + 1] = key;
    }
    FILE *f = xfile_fopen(path_utf8, "wb");
    if (!f) { for (int i = 0; i < n; i++) free(first[i]); free(first); free(order); return -1; }
    fputs("{\"v\":1,\"groups\":[", f);
    for (int oi = 0; oi < n; oi++) {
        const DupGroup *g = &groups[order[oi]];
        char **ps = (char **)malloc((size_t)g->n * sizeof(char *));
        if (!ps) {   /* 内存不够：报告写一半也只能收尾退出，交回 -1 让上层报错 */
            fclose(f);
            for (int i = 0; i < n; i++) free(first[i]);
            free(first); free(order);
            return -1;
        }
        for (int j = 0; j < g->n; j++) ps[j] = scan_rel_path(s, g->members[j]);
        qsort(ps, (size_t)g->n, sizeof(char *), cmp_p);
        fprintf(f, "%s{\"size\":%llu,\"members\":[", oi ? "," : "", (unsigned long long)g->size);
        for (int j = 0; j < g->n; j++) {
            fprintf(f, "%s\"", j ? "," : "");
            const char *p = ps[j];
            for (; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
            fputc('"', f);
            free(ps[j]);
        }
        free(ps);
        fputs("]}", f);
    }
    fputs("]}\n", f);
    fclose(f);
    for (int i = 0; i < n; i++) free(first[i]);
    free(first); free(order);
    return 0;
}

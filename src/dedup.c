/* 重复文件查找：大小分桶 → xxh64 头尾 4KB 抽样 → 同桶全量 xxh64；
 * 桶中剩 1 立即终止；硬链接(同卷号+文件索引)去重；0 字节文件忽略。
 *
 * 本版把流水线摆成"并行两幕"，并给出一条整机进度：
 *   候选表（整机一次算齐，纯内存）→ 第一幕·初筛（并行读头尾各 4KB 做抽样哈希）
 *   → 抽样分组（顺序）→ 第二幕·校验（并行读全量哈希）→ 分组（顺序，判据与旧版同）。
 * 为什么并行：实测（本机 NVMe，2 万文件）旧版 74% 的时间花在"打开文件"这条路径上
 * （10533 次打开 ≈ 34µs/次，读内容只占 13%）——打开是延迟活，天然可并行；独立实验
 * （同样打开+读 8KB+查属性）4 线程 ≈ 3.0×。分组与硬链接判定仍在主线程顺序做，
 * 结果与旧单线程版一致（tests/ 下的冻结判卷脚本可以钉住）。
 * 进度为什么是"整机文件计数"：去重阶段字节计数冻结，旧的"第几块盘"跳格进度像按盘
 * 单算；现在初筛 X/Y、校验 A/B 都是全盘精确计数（写=工作线程原子加，读=HTTP 线程）。 */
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

/* ---------- 云/离线文件跳过计数（见 dedup.h） ----------
 * 多工作线程并发打开文件，所以必须原子加（旧的 store(load+1) 在并行下会丢计数）。 */
static volatile int32_t g_offline;
void dup_reset_offline(void) { xatomic_store32(&g_offline, 0); }
int dup_offline_count(void) { return xatomic_load32(&g_offline); }

/* ---------- 进度钩子（见 dedup.h）：每开一个候选文件回报一次 ---------- */
static void (*g_progress)(const char *rel, void *ctx);
static void *g_progress_ctx;
void dup_set_progress(void (*cb)(const char *rel, void *ctx), void *ctx)
{
    g_progress = cb; g_progress_ctx = ctx;
}

/* ---------- 整体进度：初筛/校验各自的"已做/总数"，整机口径 ----------
 * stage: 0=不在去重 1=初筛 2=校验。写=工作线程（原子加），读=HTTP 线程（原子读）。 */
static volatile int32_t g_p_stage, g_p_c1_total, g_p_c1_done, g_p_c2_total, g_p_c2_done;

void dup_progress_get(uint32_t *c1_done, uint32_t *c1_total,
                      uint32_t *c2_done, uint32_t *c2_total, int *stage)
{
    if (c1_done) *c1_done = (uint32_t)xatomic_load32(&g_p_c1_done);
    if (c1_total) *c1_total = (uint32_t)xatomic_load32(&g_p_c1_total);
    if (c2_done) *c2_done = (uint32_t)xatomic_load32(&g_p_c2_done);
    if (c2_total) *c2_total = (uint32_t)xatomic_load32(&g_p_c2_total);
    if (stage) *stage = (int)xatomic_load32(&g_p_stage);
}

static void dup_progress_reset(void)
{
    xatomic_store32(&g_p_stage, 0);
    xatomic_store32(&g_p_c1_total, 0);
    xatomic_store32(&g_p_c1_done, 0);
    xatomic_store32(&g_p_c2_total, 0);
    xatomic_store32(&g_p_c2_done, 0);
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
    if (a->n >= a->cap) {
        int nc = a->cap ? a->cap * 2 : 64;
        int *nv = (int *)realloc(a->v, (size_t)nc * sizeof(int));
        if (!nv) return;   /* 分配失败：保持旧状态（n>0 ⇒ v 有效），宁缺毋滥 */
        a->v = nv;
        a->cap = nc;
    }
    a->v[a->n++] = x;
}

/* ---------- 分组 = 排序聚合 ----------
 * 旧版对每个分组用哈希表分桶，再从槽链上"回头找同键成员"。实测（2026-10-02，本机，
 * 10 万个同尺寸 4KB 文件）证明它**并不是 O(n²)**：earlier 检查命中同键立即 break，
 * 同键成串时每节点 O(1) 退出、只有链头做一遍数数+摊平，整链线性——真踩中 O(m²) 的
 * "多个不同键挤进同一槽"在 mix64 + 0.5 负载下几乎不存在，且 8 秒的开销大头是
 * 10 万次文件打开（见文件头注释），分组根本排不上号。
 * 仍换成排序聚合的理由是**常数与结构**（同一实测里 2 万文件去重 0.35→0.30s）：
 * 分桶要为每条候选 malloc 一个 HK、建两张 N 级哈希表、再在链上三段回扫；排序聚合
 * 把 (键,节点) 摊平成一个数组、一次 qsort 后相邻同键即同组——零逐条分配、缓存友好、
 * 三个分组函数共用一套形状，HMap 从此只剩硬链接判定这一处罕见键在用。
 * 比较器自带"同键按节点升序"的次序，旧版"组内成员升序"的口径原样保留。 */
typedef struct { uint64_t key; int node; } GKV;
static int cmp_gkv(const void *a, const void *b)
{
    const GKV *x = (const GKV *)a, *y = (const GKV *)b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->node < y->node ? -1 : (x->node > y->node ? 1 : 0);
}

/* ---------- 打开文件的上下文：扫描树 + 候选路径缓存 ----------
 * rel 路径挂在缓存上：同一候选文件在初筛、校验两幕各要开一次，旧版每次都从树上爬到根
 * 重建路径（还带两次 malloc）；现在整个去重周期每条候选路径只算一次，第二幕直接命中。
 * cand 数组里节点不重复，缓存只在各自的幕里被写过一次，并行下没有写竞争。 */
typedef struct {
    const Scanner *s;
    int *cand_idx;      /* 节点 → 候选下标（NULL=缓存建不起来，退回每次现算） */
    char **cand_rel;    /* 候选 rel 路径（懒填一次；随 DupSc 统一释放） */
} DupCtx;

/* 节点 → 只读句柄：rel 路径拼到根上，走平台层打开（占用/不存在返回 NULL） */
static XFile *open_node(const DupCtx *c, int node)
{
    const Scanner *s = c->s;
    int ci = c->cand_idx ? c->cand_idx[node] : -1;
    char *rel = (ci >= 0 && c->cand_rel) ? c->cand_rel[ci] : NULL;
    char *owned = NULL;
    if (!rel) {
        rel = scan_rel_path(s, node);
        if (!rel) return NULL;
        if (ci >= 0 && c->cand_rel) c->cand_rel[ci] = rel;   /* 缓存收编，随 DupSc 统一释放 */
        else owned = rel;
    }
    if (g_progress) g_progress(rel, g_progress_ctx);   /* 界面文件流："正在比对谁" */
    char *full = fs_path_join(scan_abspath(s), rel);
    if (owned) free(owned);
    if (!full) return NULL;
    XFile *f = xfile_open_ro(full);
    free(full);
    if (f && xfile_is_offline(f)) {
        /* 云占位符/离线/重解析点：打开不下载，ReadFile 才联网——去重绝不替用户
         * "读活"云文件（全盘去重会把整个云盘逐个下载，小时级）。跳过、计数、如实上报。 */
        xfile_close(f);
        xatomic_inc32(&g_offline);
        return NULL;
    }
    return f;
}

static int sample_hash(const DupCtx *c, int node, uint64_t *out)
{
    uint64_t size = scan_node(c->s, node)->self;
    if (size == 0) return 0;
    XFile *f = open_node(c, node);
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

/* 每工作线程一份的复用读缓冲 + 哈希状态。旧版每读一个文件 malloc 64KB + 建一次
 * XXH state——百万候选就是百万次分配；打开文件才是大头（见文件头注释），分配是白交的税。
 * 建不起来（OOM）也不致命：full_hash 检测到空指针就退回"每次现建"，行为同旧版。 */
typedef struct { unsigned char *buf; XXH64_state_t *st; } FullScratch;

static void scratch_init(FullScratch *sc)
{
    sc->buf = (unsigned char *)malloc(65536);
    sc->st = sc->buf ? XXH64_createState() : NULL;
    if (!sc->buf || !sc->st) {   /* 建一半失败：整份作废，full_hash 会走现建退路 */
        free(sc->buf);
        if (sc->st) XXH64_freeState(sc->st);
        sc->buf = NULL; sc->st = NULL;
    }
}

static void scratch_free(FullScratch *sc)
{
    if (sc->st) XXH64_freeState(sc->st);
    free(sc->buf);
    sc->buf = NULL; sc->st = NULL;
}

static int full_hash(const DupCtx *c, int node, uint64_t *out, uint64_t *idkey, FullScratch *sc)
{
    uint64_t want = scan_node(c->s, node)->self;   /* 扫描时记录的大小：必须读满才算完整 */
    XFile *f = open_node(c, node);
    if (!f) return 0;
    if (idkey && !xfile_ident(f, idkey)) *idkey = 0;
    unsigned char *buf = sc->buf;
    XXH64_state_t *st = sc->st;
    int own = 0;
    if (!buf || !st) {   /* 复用缓冲没建起来（OOM 退路）：行为同旧版，每个文件现建现毁 */
        buf = (unsigned char *)malloc(65536);
        st = buf ? XXH64_createState() : NULL;
        if (!buf || !st) { free(buf); if (st) XXH64_freeState(st); xfile_close(f); return 0; }
        own = 1;
    }
    XXH64_reset(st, 0);
    uint64_t off = 0;
    int io_ok = 1;
    for (;;) {
        size_t rd = 0;
        if (dup_cancelled()) { io_ok = 0; break; }   /* 停止要求：大文件读到一半也放下（结果整批作废，见 dup_set_cancel） */
        if (!xfile_pread(f, off, buf, 65536, &rd)) { io_ok = 0; break; }   /* 读失败与 EOF 必须分开 */
        if (rd == 0) break;   /* 正常 EOF */
        XXH64_update(st, buf, rd);
        off += rd;
    }
    /* 只有恰好读满"扫描时记录的大小"才承认这份摘要——被截断/中途失败/增长中的文件
     * 一律不进分组（否则空/前缀摘要会把不同内容误并成"重复"）。 */
    if (off != want) io_ok = 0;
    *out = XXH64_digest(st);
    if (own) { XXH64_freeState(st); free(buf); }
    xfile_close(f);
    return io_ok;
}

/* ---------- 并行工作单元：原子取号，静态数组收集结果，主线程不持锁 ---------- */
typedef struct {
    DupCtx c;                      /* 扫描树 + 候选路径缓存（两幕共用） */
    const int *nodes;              /* 输入：节点下标数组 */
    int n;
    int mode;                      /* 0=初筛（抽样哈希） 1=校验（全量哈希 + 硬链接 id） */
    volatile int32_t *next;        /* 原子取号：1 起步，拿到的新值减 1 就是本次下标 */
    volatile int32_t *done;        /* 进度：每处理完一个文件原子加 1（含打开失败） */
    uint64_t *hash;                /* 输出：哈希值 */
    unsigned char *ok;             /* 输出：成功与否（打不开/读不到=0，保持旧行为跳过） */
    uint64_t *fid;                 /* 校验幕输出：硬链接识别 id（初筛幕为 NULL） */
} DupJob;

static void *dup_worker(void *p)
{
    DupJob *j = (DupJob *)p;
    FullScratch sc = { NULL, NULL };
    if (j->mode == 1) scratch_init(&sc);   /* 建不起来也照跑：full_hash 内部走现建退路 */
    for (;;) {
        if (dup_cancelled()) break;
        int i = xatomic_inc32(j->next) - 1;
        if (i >= j->n) break;
        uint64_t h = 0;
        unsigned char ok;
        if (j->mode == 0) {
            ok = (unsigned char)(sample_hash(&j->c, j->nodes[i], &h) ? 1 : 0);
        } else {
            uint64_t id = 0;
            ok = (unsigned char)(full_hash(&j->c, j->nodes[i], &h, &id, &sc) ? 1 : 0);
            if (j->fid) j->fid[i] = id;
        }
        j->hash[i] = h;
        j->ok[i] = ok;
        xatomic_inc32(j->done);
    }
    if (j->mode == 1) scratch_free(&sc);
    return NULL;
}

/* 工作线程数：默认 4（实测打满 NVMe 的打开延迟；HDD 上也不吃亏多少）。
 * 可用环境变量 DS_DUP_THREADS 覆盖（1 = 完全退回串行，排障用）。 */
static int dup_threads(void)
{
    const char *e = getenv("DS_DUP_THREADS");
    int t = (e && e[0]) ? atoi(e) : 4;
    if (t < 1) t = 1;
    if (t > 8) t = 8;
    return t;
}

/* 跑一个工作单元：主线程也当工人（少开一条线程；线程开不出来时自然退化成串行）。
 * 返回 1=整批跑完，0=被停止或异常（结果由调用方在取消路径整体作废）。 */
static int dup_run_job(DupJob *job, int nt)
{
    volatile int32_t next = 0;   /* 给 xatomic_inc32 自增；返回的新值减 1 = 本次下标 */
    job->next = &next;
    if (nt < 2) { dup_worker(job); return dup_cancelled() ? 0 : 1; }
    XThread *th[8] = {0};
    int made = 0;
    for (int i = 0; i < nt - 1 && i < 8; i++) {
        th[i] = xthread_create(dup_worker, job);
        if (!th[i]) break;
        made++;
    }
    dup_worker(job);   /* 主线程也干一份 */
    int ok = 1;
    for (int i = 0; i < made; i++) {
        /* 单文件读取有界，理论上到不了这个超时；真到不了就放弃等待并把整批作废 */
        if (!xthread_wait(&th[i], 0x7FFFFFFFu)) { xthread_abandon(&th[i]); ok = 0; }
    }
    if (dup_cancelled()) ok = 0;
    return ok;
}

/* 一个盘的候选表：size>0 且同大小出现 ≥2 的文件（与旧版 dup_run 的口径一致）。
 * 纯内存活：排序聚合法按 (大小, 节点) 排开后，相邻同大小游程就是一组（见 cmp_gkv 处的说明）。 */
static int *dup_flatten_candidates(const Scanner *s, int *out_n)
{
    int N = scan_node_count(s), root = scan_root(s);
    GKV *kv = (GKV *)malloc((size_t)(N > 0 ? N : 1) * sizeof(GKV));
    if (!kv) { *out_n = 0; return NULL; }
    int n = 0;
    for (int i = 0; i < N; i++) {
        const Node *nd = scan_node(s, i);
        if (i == root || !nd || nd->is_dir || nd->is_trunc || nd->self == 0) continue;
        kv[n].key = nd->self;
        kv[n].node = i;
        n++;
    }
    qsort(kv, (size_t)n, sizeof(GKV), cmp_gkv);
    IArr out; out.v = NULL; out.n = out.cap = 0;
    int run = 0;
    for (int i = 1; i <= n; i++) {
        if (i < n && kv[i].key == kv[i - 1].key) continue;
        if (i - run >= 2)
            for (int j = run; j < i; j++) ia_push(&out, kv[j].node);
        run = i;
    }
    free(kv);
    *out_n = out.n;
    return out.v;
}

/* 每盘的工作集：初筛（cand→h/ok）与校验（surv→fh/fok/fid）的结果都放过这里 */
typedef struct {
    const Scanner *s;
    int *cand;  int ncand;                  /* 初筛：候选节点 */
    uint64_t *h; unsigned char *ok;         /* 初筛结果 */
    int *surv;  int nsurv;                  /* 校验：候选节点（组内已升序） */
    uint64_t *fh; unsigned char *fok; uint64_t *fid;   /* 校验结果 */
    int *cand_idx;                          /* 节点 → 候选下标（路径缓存寻址；NULL=退化不缓存） */
    char **cand_rel;                        /* 候选 rel 路径缓存（懒填一次，两幕共用） */
    DupGroup *groups; int ngroups;          /* 产出（该盘） */
} DupSc;

/* 抽样分组（顺序，纯内存）：键=(抽样哈希, 大小)——大小必须进键：不同大小可能头尾
 * 恰好同样字节，混进同一组只会白读全量（结果不会错，但白干）。
 * 产出幸存者数组：每个"抽样相同"的组摊平接在后面，组内节点升序（比较器次序保证，与旧版一致）。 */
static int *dup_sample_groups(const Scanner *s, const DupSc *sc, int *out_n)
{
    GKV *kv = (GKV *)malloc((size_t)(sc->ncand > 0 ? sc->ncand : 1) * sizeof(GKV));
    if (!kv) { *out_n = 0; return NULL; }
    int n = 0;
    for (int i = 0; i < sc->ncand; i++) {
        if (!sc->ok[i]) continue;
        uint64_t size = scan_node(s, sc->cand[i])->self;
        kv[n].key = sc->h[i] ^ (size * 0x9E3779B97F4A7C15ULL);
        kv[n].node = sc->cand[i];
        n++;
    }
    qsort(kv, (size_t)n, sizeof(GKV), cmp_gkv);
    IArr out; out.v = NULL; out.n = out.cap = 0;
    int run = 0;
    for (int i = 1; i <= n; i++) {
        if (i < n && kv[i].key == kv[i - 1].key) continue;
        if (i - run >= 2)
            for (int j = run; j < i; j++) ia_push(&out, kv[j].node);
        run = i;
    }
    free(kv);
    *out_n = out.n;
    return out.v;
}

/* 全量分组（顺序，纯内存）：键=(全量哈希, 大小)——大小必须进键（与抽样键同构）：
 * xxh64 非抗碰撞，只按 64 位哈希分组会被构造出"不同大小不同内容"的假重复组；
 * 硬链接（同 id）只留首个——这一步仍走哈希集合：硬链接是罕见键，链表开销可忽略，
 * 而且"首个"必须按 surv 的原序定义，这个循环的顺序不能动；组内成员按节点升序输出
 * （比较器次序保证，与旧版一致，给报告用）。 */
static void dup_full_groups(const Scanner *s, const DupSc *sc, DupGroup **out, int *out_n)
{
    HMap ids; hm_init(&ids, (unsigned)sc->nsurv * 2);
    GKV *kv = (GKV *)malloc((size_t)(sc->nsurv > 0 ? sc->nsurv : 1) * sizeof(GKV));
    if (!kv) { hm_free(&ids); *out = NULL; *out_n = 0; return; }
    int n = 0;
    for (int i = 0; i < sc->nsurv; i++) {
        if (!sc->fok[i]) continue;
        uint64_t idk = sc->fid ? sc->fid[i] : 0;
        if (idk && hm_seen(&ids, idk)) continue;   /* 硬链接只留首个 */
        if (idk) hm_add(&ids, idk, sc->surv[i]);
        uint64_t sz = scan_node(s, sc->surv[i])->self;
        kv[n].key = sc->fh[i] ^ (sz * 0x9E3779B97F4A7C15ULL);
        kv[n].node = sc->surv[i];
        n++;
    }
    qsort(kv, (size_t)n, sizeof(GKV), cmp_gkv);
    DupGroup *groups = NULL;
    int ng = 0;
    int run = 0;
    for (int i = 1; i <= n; i++) {
        if (i < n && kv[i].key == kv[i - 1].key) continue;
        int start = run, len = i - run;
        run = i;
        if (len < 2) continue;
        int *mem = (int *)malloc((size_t)len * sizeof(int));
        if (!mem) continue;   /* 内存不够：这一组不放，旧表原样留着 */
        for (int j = 0; j < len; j++) mem[j] = kv[start + j].node;
        DupGroup *ngrp = (DupGroup *)realloc(groups, (size_t)(ng + 1) * sizeof(DupGroup));
        if (!ngrp) { free(mem); continue; }
        groups = ngrp;
        groups[ng].size = scan_node(s, mem[0])->self;
        groups[ng].hash = kv[start].key;
        groups[ng].members = mem;
        groups[ng].n = len;
        ng++;
    }
    free(kv);
    hm_free(&ids);
    *out = groups;
    *out_n = ng;
}

/* ---------- 全盘两幕去重（webserver 的入口；CLI 的 dup_run 只是它的一盘包装） ---------- */
int dup_run_all(const Scanner *const *ss, int n, DupGroup ***out_groups, int **out_counts)
{
    DupGroup **gs = (DupGroup **)calloc((size_t)(n > 0 ? n : 1), sizeof(DupGroup *));
    int *cn = (int *)calloc((size_t)(n > 0 ? n : 1), sizeof(int));
    DupSc *sc = (DupSc *)calloc((size_t)(n > 0 ? n : 1), sizeof(DupSc));
    if (!gs || !cn || !sc) { free(gs); free(cn); free(sc); return 0; }

    dup_progress_reset();
    int nt = dup_threads();

    /* ① 候选表：每盘一张，整机一次算齐（进度分母从此固定，不再随"第几块盘"变）。
     * 顺带把"节点 → 候选下标"的反查表和 rel 路径缓存建出来（4 字节/节点，
     * 百万节点 4MB——换来两幕不再重复爬树重建路径，见 DupCtx 注释）。 */
    uint64_t total1 = 0;
    for (int i = 0; i < n; i++) {
        sc[i].s = ss[i];
        sc[i].cand = dup_flatten_candidates(ss[i], &sc[i].ncand);
        total1 += (uint64_t)sc[i].ncand;
        if (dup_cancelled()) goto abort;
        int nn = scan_node_count(ss[i]);
        sc[i].cand_idx = (int *)malloc((size_t)(nn > 0 ? nn : 1) * sizeof(int));
        sc[i].cand_rel = (char **)calloc((size_t)(sc[i].ncand > 0 ? sc[i].ncand : 1), sizeof(char *));
        if (sc[i].cand_idx && sc[i].cand_rel) {
            for (int k = 0; k < nn; k++) sc[i].cand_idx[k] = -1;
            for (int k = 0; k < sc[i].ncand; k++) sc[i].cand_idx[sc[i].cand[k]] = k;
        } else {   /* 缓存建不起来就整份退掉：open_node 走"每次现算"的老路，行为不变 */
            free(sc[i].cand_idx); sc[i].cand_idx = NULL;
            free(sc[i].cand_rel); sc[i].cand_rel = NULL;
        }
    }
    xatomic_store32(&g_p_c1_total, total1 > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int32_t)total1);

    /* ② 第一幕·初筛：并行抽样（读头尾各 4KB），结果按同一顺序写回每盘的数组 */
    xatomic_store32(&g_p_stage, 1);
    for (int i = 0; i < n; i++) {
        if (sc[i].ncand <= 0) continue;
        sc[i].h = (uint64_t *)malloc((size_t)sc[i].ncand * sizeof(uint64_t));
        sc[i].ok = (unsigned char *)calloc((size_t)sc[i].ncand, 1);
        if (!sc[i].h || !sc[i].ok) {   /* 这盘缓不过来：候选批作废（宁缺毋错） */
            free(sc[i].h); sc[i].h = NULL;
            free(sc[i].ok); sc[i].ok = NULL;
            continue;
        }
        DupJob job;
        job.c.s = ss[i]; job.c.cand_idx = sc[i].cand_idx; job.c.cand_rel = sc[i].cand_rel;
        job.nodes = sc[i].cand; job.n = sc[i].ncand; job.mode = 0;
        job.next = NULL; job.done = &g_p_c1_done;
        job.hash = sc[i].h; job.ok = sc[i].ok; job.fid = NULL;
        if (!dup_run_job(&job, nt)) goto abort;
        if (dup_cancelled()) goto abort;
    }

    /* ③ 抽样分组 → 校验候选；发布整机校验总数（第二幕的分母，此刻精确已知） */
    uint64_t total2 = 0;
    for (int i = 0; i < n; i++) {
        if (!sc[i].h) continue;
        sc[i].surv = dup_sample_groups(ss[i], &sc[i], &sc[i].nsurv);
        total2 += (uint64_t)sc[i].nsurv;
    }
    xatomic_store32(&g_p_c2_total, total2 > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int32_t)total2);
    if (dup_cancelled()) goto abort;

    /* ④ 第二幕·校验：并行全量 hash + 硬链接 id */
    xatomic_store32(&g_p_stage, 2);
    for (int i = 0; i < n; i++) {
        if (sc[i].nsurv <= 0) continue;
        sc[i].fh = (uint64_t *)malloc((size_t)sc[i].nsurv * sizeof(uint64_t));
        sc[i].fok = (unsigned char *)calloc((size_t)sc[i].nsurv, 1);
        sc[i].fid = (uint64_t *)calloc((size_t)sc[i].nsurv, sizeof(uint64_t));
        if (!sc[i].fh || !sc[i].fok || !sc[i].fid) {
            free(sc[i].fh); sc[i].fh = NULL;
            free(sc[i].fok); sc[i].fok = NULL;
            free(sc[i].fid); sc[i].fid = NULL;
            continue;
        }
        DupJob job;
        job.c.s = ss[i]; job.c.cand_idx = sc[i].cand_idx; job.c.cand_rel = sc[i].cand_rel;
        job.nodes = sc[i].surv; job.n = sc[i].nsurv; job.mode = 1;
        job.next = NULL; job.done = &g_p_c2_done;
        job.hash = sc[i].fh; job.ok = sc[i].fok; job.fid = sc[i].fid;
        if (!dup_run_job(&job, nt)) goto abort;
        if (dup_cancelled()) goto abort;
    }

    /* ⑤ 全量分组（顺序；判据与旧版一致：全量哈希相等 + 硬链接只留首个） */
    for (int i = 0; i < n; i++) {
        if (!sc[i].fh) continue;
        dup_full_groups(ss[i], &sc[i], &sc[i].groups, &sc[i].ngroups);
    }

    for (int i = 0; i < n; i++) { gs[i] = sc[i].groups; cn[i] = sc[i].ngroups; }
    for (int i = 0; i < n; i++) {   /* 中间数组在成功路径也要逐盘释放（与 abort 分支对称） */
        free(sc[i].cand); free(sc[i].h); free(sc[i].ok);
        if (sc[i].cand_rel) for (int k = 0; k < sc[i].ncand; k++) free(sc[i].cand_rel[k]);
        free(sc[i].cand_rel); free(sc[i].cand_idx);
        free(sc[i].surv); free(sc[i].fh); free(sc[i].fok); free(sc[i].fid);
    }
    free(sc);
    xatomic_store32(&g_p_stage, 0);
    *out_groups = gs;
    *out_counts = cn;
    return 1;

abort:
    for (int i = 0; i < n; i++) {
        free(sc[i].cand); free(sc[i].h); free(sc[i].ok);
        if (sc[i].cand_rel) for (int k = 0; k < sc[i].ncand; k++) free(sc[i].cand_rel[k]);
        free(sc[i].cand_rel); free(sc[i].cand_idx);
        free(sc[i].surv); free(sc[i].fh); free(sc[i].fok); free(sc[i].fid);
        if (sc[i].groups) dup_free(sc[i].groups, sc[i].ngroups);
    }
    free(sc); free(gs); free(cn);
    xatomic_store32(&g_p_stage, 0);
    return 0;
}

/* 单盘包装（CLI --dup-json 与旧调用点用）：语义与旧 dup_run 完全一致。 */
int dup_run(const Scanner *s, DupGroup **out)
{
    const Scanner *ss[1];
    ss[0] = s;
    DupGroup **gs = NULL;
    int *cn = NULL;
    if (!dup_run_all(ss, 1, &gs, &cn)) {
        if (out) *out = NULL;
        return 0;
    }
    int ng = cn ? cn[0] : 0;
    if (out) *out = gs[0];
    free(gs);
    free(cn);
    return ng;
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

/* 报告排序键 = (组大小降序，组内字典序最小的路径升序)。大小与"最小路径"唯一确定一个
 * 组（成员是互不相同的文件，最小路径不可能撞），全序无并列 → qsort 结果确定，
 * 与旧版插入排序的产出逐字节一致——旧版是 O(组²) 且比较器里带 strcmp，
 * 上千个重复组（整盘照片备份那种）能把这一段吃出秒级。 */
typedef struct { const DupGroup *g; char **ps; } GOrd;
static int cmp_gord(const void *a, const void *b)
{
    const GOrd *x = (const GOrd *)a, *y = (const GOrd *)b;
    if (x->g->size != y->g->size) return x->g->size > y->g->size ? -1 : 1;
    return strcmp(x->ps[0], y->ps[0]);
}

/* 成员路径只算一遍：旧版先算一遍取"最小路径"排组序、写报告时再算一遍
 * （每成员两次爬树 + 两次 malloc）；现在整份路径数组缓存下来，排序与输出共用。 */
static void report_free(const DupGroup *groups, GOrd *ord, char ***ps_all, int n)
{
    for (int i = 0; i < n; i++) {
        if (ps_all && ps_all[i]) {
            for (int j = 0; j < groups[i].n; j++) free(ps_all[i][j]);
            free(ps_all[i]);
        }
    }
    free(ps_all);
    free(ord);
}

int dup_report_json(const Scanner *s, const DupGroup *groups, int n, const char *path_utf8)
{
    GOrd *ord = (GOrd *)calloc((size_t)(n ? n : 1), sizeof(GOrd));
    char ***ps_all = (char ***)calloc((size_t)(n ? n : 1), sizeof(char **));
    FILE *f = NULL;
    if (!ord || !ps_all) goto oom;
    for (int i = 0; i < n; i++) {
        const DupGroup *g = &groups[i];
        char **ps = (char **)malloc((size_t)g->n * sizeof(char *));
        if (!ps) goto oom;
        for (int j = 0; j < g->n; j++) ps[j] = scan_rel_path(s, g->members[j]);
        qsort(ps, (size_t)g->n, sizeof(char *), cmp_p);
        ps_all[i] = ps;
        ord[i].g = g;
        ord[i].ps = ps;
    }
    qsort(ord, (size_t)n, sizeof(GOrd), cmp_gord);
    f = xfile_fopen(path_utf8, "wb");
    if (!f) goto oom;
    fputs("{\"v\":1,\"groups\":[", f);
    for (int oi = 0; oi < n; oi++) {
        const DupGroup *g = ord[oi].g;
        char **ps = ord[oi].ps;
        fprintf(f, "%s{\"size\":%llu,\"members\":[", oi ? "," : "", (unsigned long long)g->size);
        for (int j = 0; j < g->n; j++) {
            fprintf(f, "%s\"", j ? "," : "");
            const char *p = ps[j];
            for (; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
            fputc('"', f);
        }
        fputs("]}", f);
    }
    fputs("]}\n", f);
    fclose(f);
    report_free(groups, ord, ps_all, n);
    return 0;
oom:   /* 内存不够：报告写一半也只能收尾退出，交回 -1 让上层报错（与旧口径一致） */
    if (f) fclose(f);
    report_free(groups, ord, ps_all, n);
    return -1;
}

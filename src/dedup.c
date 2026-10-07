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
 * 单算；现在初筛 X/Y、校验 A/B 都是全盘精确计数（写=工作线程原子加，读=HTTP 线程）。 *
 * 磁盘为什么"看着更凶"：两幕的负载形状完全不同。第一幕是**延迟受限**——每次打开
 * ≈70µs（C 盘实测：24 万次打开 7.3s 里占 70%），4 条线程各等各的，磁盘队列 0.0x、
 * 有一半时间闲着；第二幕是**带宽受限**——15GB 全量读把 NVMe 喂到 ~860MB/s、队列
 * 4~24，磁盘 100% 忙碌约 20 秒。所以"任务管理器磁盘打满"指的一定是第二幕，而它省
 * 不掉（不读完没法判等）。反面参照：旧版整轮 132 磁盘秒 / 253s（忙碌 52%），新版
 * 76 磁盘秒 / 177s（忙碌 43%，末段满顶）——新版是"总账更少、末段更凶"，不是更费盘；
 * 旧版那 50% 是有一半时间在等 CPU。让"凶"不伤人靠 open_node 里的最低 I/O 优先级
 * 提示（前台优先拿盘），真要数字好看再用 DS_DUP_IO_MBPS 温柔档（见 throttle_charge）。 */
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

/* ---------- 分段计时（DS_DUP_TRACE=1 → stderr 打各段耗时与打开次数） ----------
 * 纯观测：不改变任何行为与输出，只为把"候选表/初筛/抽样分组/校验/终分组"各占多少
 * 摆到台面上（本文件头注释里的历史数字都来自它）。打开次数无条件计数——一次原子加
 * 摊在 34µs 一次的打开上不构成开销，却让 trace 之外的日常也留了账本。 */
static int dup_trace(void)
{
    static int t = -1;
    if (t < 0) { const char *e = getenv("DS_DUP_TRACE"); t = (e && e[0] && atoi(e) != 0) ? 1 : 0; }
    return t;
}
static volatile int32_t g_opens;
/* 去重幕句柄的 I/O 优先级提示（xfile_lower_io）成败计数，只有 trace 看——纯尽力而为：
 * 设不上照样扫，只是"扫盘时别抢前台"这条福利没拿到。 */
static volatile int32_t g_iohint_ok, g_iohint_fail;

/* ---------- 跨运行去重缓存（默认关；DS_DUP_CACHE=1 开启，理由见 dup_cache_enabled） ----------
 * 键 = (文件识别键 fid, 大小, 修改时间 mtime, 元数据变更时间 ctime)：扫描期枚举顺手拿到的
 * 四个指纹。四个都不变就认定内容没变——代价上限是"漏报"或（极端情况下）"误并一组"，
 * 见下面"信任级别"一段。值是**两幕的产出**：第一幕的抽样哈希（≤8KB 即全文哈希 +
 * 定案标记）+ 第二幕的全量哈希。命中的候选第一幕连文件都不开，第二幕连内容都不读：
 * 第二次全盘去重从"每个候选一次打开+读样、幸存者再全量读一遍"降到"只读这次变过的文件"
 * ——磁盘几乎不动，这是"少干活"，不是"把同样的活干得更快"。
 *
 * 为什么必须连全量哈希一起缓存：C 盘实测（93 万节点）只缓存第一幕时，第二轮初筛从
 * 110s 掉到 0.16s，但**校验幕一点没变**——5 万个 >8KB 幸存候选、15GB 全量读、磁盘
 * 100% 满载 16 秒。初筛省掉的是"打开"，校验省掉才是"那根打满盘的平顶"。
 *
 * 信任级别（要写明白）：第一幕命中只复用"抽样哈希"，错了也只是少报一组重复（真正的
 * 判等仍在第二幕现场读）；**第二幕命中直接复用全量哈希**，错了才会把不同内容并成一组。
 * 所以把指纹从三个加到四个：ctime 是 NTFS 的"元数据变更时间"/POSIX 的 st_ctime，
 * SetFileTime 改得回 mtime、改不动它——"改回时间戳伪装成没变"这条最现实的路被堵上了。
 * 这与 rsync/restic 那一类工具拿 mtime+size 当"没变"判据是同一档信任；真要不信，
 * DS_DUP_CACHE_VERIFY=1 退回"命中也要现场读全文"的保守行为（等于 v2.4.0 的口径）。 */
typedef struct {
    uint64_t fid, size, mtime, ctime, hash;   /* 键 + 第一幕抽样哈希（settled 时即全文哈希） */
    uint64_t fhash;                           /* 第二幕全量哈希（hasfull=1 时有效） */
    unsigned char settled;                    /* ≤8KB：第一幕那次读就是全文 */
    unsigned char hasfull;                    /* fhash 有效：第二幕可免读 */
} DCRec;

static DCRec *g_dc_disk;        /* 上次运行落盘的记录（开放寻址，fid==0 即空槽） */
static size_t g_dc_disk_cap, g_dc_disk_n;
static DCRec *g_dc_run;         /* 本次运行的记录集（命中拷回 + 新读追加），收尾整体写回 */
static size_t g_dc_run_n, g_dc_run_cap;
static XMutex g_dc_mu;          /* 护 g_dc_run 的追加：pass1 是 4 线程并行的 */
static int g_dc_mu_ready = 0;
static volatile int32_t g_dc_hits;
static volatile int32_t g_dc_fullhits;   /* 其中"第二幕也免读"的命中数（trace 用） */
static int g_dc_on = -1;        /* env 解析缓存：1=强制开 0=强制关 -2=未设置（跟随界面勾选） */
static int g_dc_verify = -1;    /* DS_DUP_CACHE_VERIFY=1：不复用全量哈希（保守档） */

static int g_dc_ui_want = 0;    /* 本次扫描的用户意愿（界面勾选；webserver 在去重前设置） */

void dup_cache_set(int on) { g_dc_ui_want = on ? 1 : 0; }

static int dup_cache_enabled(void)
{
    /* 优先级：DS_DUP_CACHE=1/0 显式指定时一切让人（命令行/排障）；
     * 未设置时跟随界面勾选——默认不勾不留，勾了才把匿名指纹留在盘上跨运行复用。
     * 缓存内容 = 识别键+大小+两个时间+两个哈希，无路径无文件名；存放目录刻意避开自管目录。 */
    if (g_dc_on < 0) {
        const char *e = getenv("DS_DUP_CACHE");
        g_dc_on = (e && e[0] && e[0] == '1') ? 1 : (e && e[0] && e[0] == '0') ? 0 : -2;
    }
    if (g_dc_on >= 0) return g_dc_on;
    return g_dc_ui_want;
}

/* 保守档：命中也不复用全量哈希（第二幕照样现场读）。给"要绝对当场证据"的场合。 */
static int dup_cache_verify(void)
{
    if (g_dc_verify < 0) {
        const char *e = getenv("DS_DUP_CACHE_VERIFY");
        g_dc_verify = (e && e[0] && atoi(e) != 0) ? 1 : 0;
    }
    return g_dc_verify;
}
/* 三个动作函数（lookup/record/flush）一律问 dup_cache_enabled()，不许直接摸
 * g_dc_on：env 未设置时它停在哨兵值 -2，"跟随界面勾选"的解析只发生在 enabled()
 * 里。第一版直接摸原始值，勾选了也一条记录都不写——端到端验证抓的。 */

static uint64_t mix64(uint64_t x);   /* 定义在下面的 HMap 段；缓存键先用到 */

/* 四个指纹齐不齐才算一条"能信"的记录：fid/mtime 缺一就可能撞上别的文件。ctime 允许为
 * 0（兜底枚举路线/异种 FS 拿不到）——那时它退化成 v1 的三指纹，但记录照记不误：
 * 老文件系统上少一层保护，好过整个缓存失效。 */
static int dc_key_ok(const uint64_t fid, const uint64_t mtime)
{
    return fid != 0 && mtime != 0;
}

static int dc_same(const DCRec *a, const DCRec *b)
{
    return a->fid == b->fid && a->size == b->size && a->mtime == b->mtime && a->ctime == b->ctime;
}

static uint64_t dc_key(const DCRec *r)
{
    return mix64(r->fid ^ (r->size * 0x9E3779B97F4A7C15ULL) ^ (r->mtime * 0xC2B2AE3D27D4EB4FULL) ^
                 (r->ctime * 0x9FB21C651E98DF25ULL));
}

static void dc_disk_put(const DCRec *r)
{
    if (g_dc_disk_cap == 0 || g_dc_disk_n * 2 >= g_dc_disk_cap) {   /* 负载 <0.5 */
        size_t nc = g_dc_disk_cap ? g_dc_disk_cap * 2 : 1024;
        DCRec *nv = (DCRec *)calloc(nc, sizeof(DCRec));
        if (!nv) return;   /* 扩不动：旧表原样用（查不到就走老路，行为不变） */
        for (size_t i = 0; i < g_dc_disk_cap; i++)
            if (g_dc_disk[i].fid) {
                size_t j = dc_key(&g_dc_disk[i]) & (nc - 1);
                while (nv[j].fid) j = (j + 1) & (nc - 1);
                nv[j] = g_dc_disk[i];
            }
        free(g_dc_disk);
        g_dc_disk = nv;
        g_dc_disk_cap = nc;
    }
    size_t j = dc_key(r) & (g_dc_disk_cap - 1);
    while (g_dc_disk[j].fid) {
        if (dc_same(&g_dc_disk[j], r)) return;   /* 同键：先到的那条说了算（一轮只写一条） */
        j = (j + 1) & (g_dc_disk_cap - 1);
    }
    g_dc_disk[j] = *r;
    g_dc_disk_n++;
}

static void dcache_load(void)
{
    char dir[520], path[600];
    if (!xcache_dir(dir, sizeof dir)) return;
    snprintf(path, sizeof path, "%s/dedup_cache_v2.bin", dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char magic[4];
    uint32_t n = 0;
    /* 不认识的头 / 条数离谱：当没有缓存，绝不让坏文件拖垮本次运行。
     * v1（三指纹、无全量哈希）刻意不认——格式和数据语义都变了，宁可让用户重建一次。 */
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "DSC2", 4) != 0 ||
        fread(&n, 4, 1, f) != 1 || n > (256u << 20) / sizeof(DCRec)) {
        /* 条数上限改按字节算（256MB 载荷上限 ≈ 480 万条）：旧上限按条数 32M，
         * DCRec≈56B → 一份损坏/伪造的缓存文件能许诺 1.9GB 载荷，开放寻址表再翻倍，
         * "绝不让坏文件拖垮本次运行"就成了一句空话（P1-8，2026-10-05 审查）。 */
        fclose(f);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        DCRec r;
        if (fread(&r, sizeof r, 1, f) != 1) break;
        if (r.fid) dc_disk_put(&r);
    }
    fclose(f);
}

/* 查缓存：命中回填第一幕哈希（+ 定案标记）；有全量哈希时一并回填（第二幕可免读）。
 * 保守档（DS_DUP_CACHE_VERIFY=1）不吐全量哈希——调用方于是照旧现场读。 */
static int dcache_lookup(const Node *nd, uint64_t *h, int *settled,
                         uint64_t *fhash, int *hasfull)
{
    if (!dup_cache_enabled() || !dc_key_ok(nd->fid, nd->mtime) || g_dc_disk_cap == 0) return 0;
    DCRec k;
    memset(&k, 0, sizeof k);
    k.fid = nd->fid;
    k.size = nd->self;
    k.mtime = nd->mtime;
    k.ctime = nd->ctime;
    size_t j = dc_key(&k) & (g_dc_disk_cap - 1);
    while (g_dc_disk[j].fid) {
        if (dc_same(&g_dc_disk[j], &k)) {
            *h = g_dc_disk[j].hash;
            *settled = g_dc_disk[j].settled;
            *fhash = g_dc_disk[j].fhash;
            *hasfull = g_dc_disk[j].hasfull && !dup_cache_verify();
            xatomic_inc32(&g_dc_hits);
            if (*hasfull) xatomic_inc32(&g_dc_fullhits);
            return 1;
        }
        j = (j + 1) & (g_dc_disk_cap - 1);
    }
    return 0;
}

/* 记一条本次运行的记录（命中拷回 / 新读追加都走这里）。返回它在本次记录集里的下标：
 * 第二幕算完全量哈希后按这个下标原地补 fhash——一轮每个键只写一条，收尾整体落盘。 */
static int dcache_record(const Node *nd, uint64_t h, int settled, uint64_t fhash, int hasfull)
{
    if (!dup_cache_enabled() || !dc_key_ok(nd->fid, nd->mtime)) return -1;
    xmutex_lock(&g_dc_mu);
    if (g_dc_run_n >= g_dc_run_cap) {
        size_t nc = g_dc_run_cap ? g_dc_run_cap * 2 : 4096;
        DCRec *nv = (DCRec *)realloc(g_dc_run, nc * sizeof(DCRec));
        if (!nv) { xmutex_unlock(&g_dc_mu); return -1; }
        g_dc_run = nv;
        g_dc_run_cap = nc;
    }
    DCRec *r = &g_dc_run[g_dc_run_n++];
    memset(r, 0, sizeof *r);
    r->fid = nd->fid;
    r->size = nd->self;
    r->mtime = nd->mtime;
    r->ctime = nd->ctime;
    r->hash = h;
    r->settled = (unsigned char)(settled ? 1 : 0);
    r->fhash = fhash;
    r->hasfull = (unsigned char)(hasfull ? 1 : 0);
    int idx = (int)(g_dc_run_n - 1);
    xmutex_unlock(&g_dc_mu);
    return idx;
}

/* 第二幕算完一个文件的全量哈希：补到它的记录上（idx 由第一幕给，-1=没记录）。 */
static void dcache_set_full(int idx, uint64_t fhash)
{
    if (idx < 0 || !dup_cache_enabled()) return;
    xmutex_lock(&g_dc_mu);
    if ((size_t)idx < g_dc_run_n) {
        g_dc_run[idx].fhash = fhash;
        g_dc_run[idx].hasfull = 1;
    }
    xmutex_unlock(&g_dc_mu);
}

static void dcache_flush(void)
{
    if (!dup_cache_enabled() || g_dc_run_n == 0) return;
    char dir[520], path[600], tmp[640];
    if (!xcache_dir(dir, sizeof dir)) return;
    snprintf(path, sizeof path, "%s/dedup_cache_v2.bin", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    uint32_t n = (uint32_t)g_dc_run_n;
    int ok = fwrite("DSC2", 1, 4, f) == 4 && fwrite(&n, 4, 1, f) == 1 &&
             fwrite(g_dc_run, sizeof(DCRec), g_dc_run_n, f) == g_dc_run_n;
    ok = fclose(f) == 0 && ok;
    /* 先写临时再换名：写一半的文件不会被下一轮当成缓存 */
    if (ok) {
        remove(path);
        rename(tmp, path);
    } else {
        remove(tmp);
    }
}

/* 一轮去重的缓存账本归零：上一轮的运行记录集与磁盘表整体作废。
 * 这是注释承诺的"随树自剪"真正落地的地方（旧实现 g_dc_run_n 从不归零、g_dc_disk
 * 也从不清——同一进程扫 N 轮，记录集每轮 +候选数×56B、缓存文件被历史记录越写越厚，
 * 承诺的收敛行为不存在；P0-1，2026-10-05 审查钉死）。只在 dup_run_all 入口、
 * 工作线程尚未启动时调用，无需持锁。 */
static void dcache_reset_run(void)
{
    g_dc_run_n = 0;
    if (g_dc_disk) {
        free(g_dc_disk);
        g_dc_disk = NULL;
        g_dc_disk_cap = 0;
        g_dc_disk_n = 0;
    }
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

/* 节点 → 只读句柄：rel 路径拼到根上，走平台层打开（占用/不存在返回 NULL）。
 * 曾经第二幕试过"顺序预读提示"（FILE_FLAG_SEQUENTIAL_SCAN）：本机实测第二幕磁盘
 * 忙碌占空比冲到 ~98%（初筛才 40%），看着吓人；撤掉后吞吐基本不变（缓存管理器对
 * 连续读本来就会自启预读），"温和"优先。
 * 现在改成"让路"而不是"少读"：每个句柄标成最低 I/O 优先级（xfile_lower_io）——
 * 我们照样把盘喂满，但前台程序和系统维护的读写排在队首，用电脑的人不陪等。 */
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
    xatomic_inc32(&g_opens);
    XFile *f = xfile_open_ro(full);
    free(full);
    if (f && xfile_is_offline(f)) {
        /* 云占位符/离线/重解析点：打开不下载，ReadFile 才联网——去重绝不替用户
         * "读活"云文件（全盘去重会把整个云盘逐个下载，小时级）。跳过、计数、如实上报。 */
        xfile_close(f);
        xatomic_inc32(&g_offline);
        return NULL;
    }
    if (f) {   /* 标成最低 I/O 优先级：扫盘让路给前台（见 xplat.h 的 xfile_lower_io） */
        if (xfile_lower_io(f)) xatomic_inc32(&g_iohint_ok);
        else xatomic_inc32(&g_iohint_fail);
    }
    return f;
}

/* 第一幕哈希：>8KB 读头尾各 4KB 抽样（与旧版逐字节同一函数）；≤8KB 时头尾样本本就
 * 覆盖全文（[0,4K) ∪ [size-4K,size) = [0,size)），第一幕读的已经是全文——干脆一次
 * pread 读 want+1 字节直接算全量 XXH64"定案"：恰好读到 want 说明与扫描口径一致且
 * 到了 EOF（读多 1 字节=扫描后文件长了、读不满=被截断，都不承认，与 full_hash 的
 * off==want 纪律同源）。定案条目第二幕免开免读（结果由 pass2 前的 prefill 落位）。
 * 顺手收硬链接 id（ident 本来就是一次属性查询），供第二幕前的预剔重。
 * 缓存命中时不但免开文件，还把上次算过的全量哈希一起带出来（out_fhash/out_hasfull）：
 * 第二幕据此连内容都不用读（见 DCRec 的信任级别说明）。 */
static int pass1_hash(const DupCtx *c, int node, uint64_t *out_h,
                      uint64_t *out_id, int *out_settled,
                      uint64_t *out_fhash, int *out_hasfull, int *out_dcrec)
{
    const Node *nd = scan_node(c->s, node);
    uint64_t size = nd->self;
    if (size == 0) return 0;
    *out_id = nd->fid;       /* 枚举期已知的识别键：与 xfile_ident 同式，免一次属性查询 */
    *out_settled = 0;
    *out_fhash = 0;
    *out_hasfull = 0;
    *out_dcrec = -1;
    if (dcache_lookup(nd, out_h, out_settled, out_fhash, out_hasfull)) {
        /* 四个指纹没变：第一幕连文件都不开，第二幕（有全量哈希时）连内容都不读。
         * 拷回本次记录集，收尾随树自剪——上次的记录这次没出现就等于它没了。 */
        *out_dcrec = dcache_record(nd, *out_h, *out_settled, *out_fhash, *out_hasfull);
        return 1;
    }
    XFile *f = open_node(c, node);
    if (!f) return 0;
    if (!*out_id && !xfile_ident(f, out_id)) *out_id = 0;
    unsigned char buf[SAMPLE_BYTES * 2 + 1];
    int ok = 0;
    if (size <= SAMPLE_BYTES * 2) {
        size_t rd = 0;
        if (xfile_pread(f, 0, buf, (size_t)size + 1, &rd) && rd == (size_t)size) {
            *out_h = XXH64(buf, rd, 0x5ED6ULL);
            ok = 1;
            *out_settled = 1;
        }
    } else {
        size_t got = 0, rd = 0;
        int okk = xfile_pread(f, 0, buf, SAMPLE_BYTES, &rd) && rd > 0;
        got = rd;
        if (okk) {
            okk = xfile_pread(f, size - SAMPLE_BYTES, buf + got, SAMPLE_BYTES, &rd) && rd > 0;
            got += rd;
        }
        if (okk) { *out_h = XXH64(buf, got, 0x5ED6ULL); ok = 1; }
    }
    xfile_close(f);
    if (ok) *out_dcrec = dcache_record(nd, *out_h, *out_settled, 0, 0);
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

/* ---------- 温柔档限速（默认关；DS_DUP_IO_MBPS=NN 开启，只管校验幕） ----------
 * 全盘找重复的两幕里，只有第二幕（校验）会真把盘打满：它要把幸存候选整个读一遍算
 * 全量哈希（C 盘实测 59 万候选里 18.8 万幸存 → 5 万个 >8KB 的文件、约 15GB，NVMe 上
 * 就是一根 100% 忙碌的平顶，约 20 秒）。这一段的工作量省不掉——不读完没法判等——
 * 能选的只是"多快读完"。本机 NVMe 实测（同一份 C 盘，只改这一档）：
 *   不限速（默认）：校验幕 ~860MB/s，17.9s，任务管理器一条 100% 平顶；
 *   DS_DUP_IO_MBPS=400：~370MB/s，41.7s，忙碌率 ≈50%——旧版那个观感；
 *   DS_DUP_IO_MBPS=150：~144MB/s，107s，忙碌率 ≈20%。
 * 忙碌率大致就是"限速值 ÷ 满速"；代价不只是时间——磁盘账也会略涨（77→84→90 磁盘秒），
 * 因为队列变浅、每次都变成"等一趟"：拿效率换温柔，只适合一边扫一边还要用电脑的场合。
 * 优先级比它高的是 open_node 里的最低 I/O 优先级提示：那个是白拿的让路，这个是自选的刹车。
 * 令牌桶：时间换算成字节预算，读完一块从预算里扣，欠账就睡够（最多一次 250ms，
 * 免得睡过头让进度条卡住不动）。4 个线程共享同一个桶，所以总量是 NN 而不是 4×NN。 */
static uint64_t g_thr_bpm;        /* 预算：字节/毫秒（=MB/s 换算而来）；0=不限速 */
static double   g_thr_tokens;     /* 当前可用字节预算（负=欠账） */
static double   g_thr_cap;        /* 桶容量：限制突发，够 4 个线程各一次读即可 */
static uint64_t g_thr_tick;       /* 上次折算时间用的单调刻度 */
static XMutex   g_thr_mu;
static int      g_thr_ready;

static void throttle_init(void)
{
    if (g_thr_ready) return;
    xmutex_init(&g_thr_mu);
    const char *e = getenv("DS_DUP_IO_MBPS");
    long mbps = (e && e[0]) ? atol(e) : 0;
    if (mbps > 0) {
        g_thr_bpm = (uint64_t)mbps * 1000u;          /* MB/s → 字节/毫秒 */
        g_thr_cap = (double)g_thr_bpm * 16.0;        /* 16ms 额度 */
        g_thr_tokens = g_thr_cap;
        g_thr_tick = xtick_ms();
    }
    g_thr_ready = 1;
}

static void throttle_charge(size_t bytes)
{
    if (!g_thr_bpm) return;                          /* 默认路径：一次判断，零开销 */
    xmutex_lock(&g_thr_mu);
    uint64_t now = xtick_ms();
    g_thr_tokens += (double)(now - g_thr_tick) * (double)g_thr_bpm;
    g_thr_tick = now;
    if (g_thr_tokens > g_thr_cap) g_thr_tokens = g_thr_cap;
    g_thr_tokens -= (double)bytes;
    double wait_ms = (g_thr_tokens < 0) ? (-g_thr_tokens / (double)g_thr_bpm) : 0.0;
    if (wait_ms > 250.0) wait_ms = 250.0;
    xmutex_unlock(&g_thr_mu);
    if (wait_ms >= 1.0) xsleep_ms((unsigned)wait_ms);
}

static int full_hash(const DupCtx *c, int node, uint64_t *out, uint64_t *idkey, FullScratch *sc)
{
    uint64_t want = scan_node(c->s, node)->self;   /* 扫描时记录的大小：必须读满才算完整 */
    XFile *f = open_node(c, node);
    if (!f) return 0;
    if (idkey) {
        uint64_t nid = scan_node(c->s, node)->fid;
        if (nid) *idkey = nid;
        else if (!xfile_ident(f, idkey)) *idkey = 0;
    }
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
        throttle_charge(rd);  /* 温柔档：按目标速率记账，欠账就睡（默认不限速=空转） */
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
    uint64_t *fid;                 /* 输出：硬链接识别 id（两幕都收，见 pass1_hash/full_hash） */
    unsigned char *stt;            /* 初筛幕输出：≤8KB 已定案标记（NULL=退化不标记） */
    const unsigned char *skip;     /* 校验幕输入：已定案/缓存已给全量哈希的条目跳过（结果已 prefill） */
    /* ---- 跨运行缓存（缓存没开时全为 NULL：这几张表就是白拿的，不占内存不花时间） ---- */
    uint64_t *fhash;               /* 初筛幕输出：缓存带出来的全量哈希 */
    unsigned char *hasfull;        /* 初筛幕输出：fhash 有效 */
    int *dcrec;                    /* 每候选的缓存记录下标（-1=无）：初筛写、校验读后把全量哈希补回去 */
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
        if (j->mode == 1 && j->skip && j->skip[i]) {   /* ≤8KB 定案 / 缓存已给全量哈希：零 I/O 完成 */
            xatomic_inc32(j->done);
            continue;
        }
        uint64_t h = 0;
        unsigned char ok;
        if (j->mode == 0) {
            uint64_t id = 0, fh = 0;
            int settled = 0, hasfull = 0, dcrec = -1;
            ok = (unsigned char)(pass1_hash(&j->c, j->nodes[i], &h, &id, &settled,
                                            &fh, &hasfull, &dcrec) ? 1 : 0);
            if (j->fid) j->fid[i] = id;
            if (j->stt) j->stt[i] = (unsigned char)(ok ? settled : 0);
            if (j->fhash) j->fhash[i] = fh;
            if (j->hasfull) j->hasfull[i] = (unsigned char)(ok ? hasfull : 0);
            if (j->dcrec) j->dcrec[i] = dcrec;   /* 表是每次任务现填的，写回去 */
        } else {
            uint64_t id = 0;
            ok = (unsigned char)(full_hash(&j->c, j->nodes[i], &h, &id, &sc) ? 1 : 0);
            if (j->fid) j->fid[i] = id;
            /* 现场读出来的全量哈希补进缓存记录：下一轮这一条就能免读了 */
            if (ok && j->dcrec && j->c.cand_idx) {
                int ci = j->c.cand_idx[j->nodes[i]];
                if (ci >= 0) dcache_set_full(j->dcrec[ci], h);
            }
        }
        j->hash[i] = h;
        j->ok[i] = ok;
        xatomic_inc32(j->done);
    }
    if (j->mode == 1) scratch_free(&sc);
    return NULL;
}

/* 工作线程数（按盘）：DS_DUP_THREADS 手动指定时一切让人；否则默认 4——
 * 只"降"不"升"：探测到机械盘（有寻道惩罚）降到 2，随机读开满只会让磁头来回抖、
 * 整机跟着卡；SSD/探测不了维持 4。要快可以手动 DS_DUP_THREADS=8（C 盘实测
 * pass1 -25%），但那属于用户自选的暴力档，不做默认。 */
static int dup_threads_for(const char *root)
{
    const char *e = getenv("DS_DUP_THREADS");
    if (e && e[0]) {
        int t = atoi(e);
        if (t < 1) t = 1;
        if (t > 8) t = 8;
        return t;
    }
    if (xvol_seek_penalty(root) > 0) return 2;
    return 4;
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

/* 每盘的工作集：初筛（cand→h/ok/fid/settled）与校验（surv→fh/fok/fid）的结果都放过这里 */
typedef struct {
    const Scanner *s;
    int *cand;  int ncand;                  /* 初筛：候选节点 */
    uint64_t *h; unsigned char *ok;         /* 初筛结果：哈希（≤8KB 条目即全量哈希） */
    uint64_t *cand_fid;                     /* 初筛结果：硬链接 id（第一幕顺手收，供预剔重） */
    unsigned char *settled;                 /* 初筛结果：≤8KB 已定案标记 */
    /* ---- 跨运行缓存（缓存没开时全 NULL：不占内存也不参与任何判断） ---- */
    uint64_t *cand_fhash;                   /* 初筛结果：缓存带出来的全量哈希 */
    unsigned char *cand_hasfull;            /* 初筛结果：cand_fhash 有效 → 校验幕免读 */
    int *cand_dcrec;                        /* 初筛结果：缓存记录下标（校验幕算完补回去） */
    int *surv;  int nsurv;                  /* 校验：候选节点（组内已升序，已剔硬链接副本） */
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

/* 第一幕前的硬链接预剔（免开文件版）：扫描期枚举已经把每个文件的识别键挂在节点上
 * （Node.fid），这里沿候选原序（同尺寸组内节点升序，与旧"读完才剔"的 keep-first
 * 口径一致）过一遍哈希集合，同键只留首个——它的硬链接副本连第一幕的打开+读样都
 * 省掉（系统盘 WinSxS 一类重灾区，C 盘 64.6 万候选里免掉 5.9 万次打开）。
 * fid 未知（=0，异种 FS/枚举兜底）的不剔，交回第一幕现场 ident + 第二幕前的老预剔
 * 兜底。识别键是扫描时刻的快照：扫描后文件被整体替换的极端竞态下，代价是"漏报一个
 * 重复"（少读一个，不会多并一组）——宁缺勿错。返回剔除个数。 */
static int dup_prefilter_hardlinks_node(const Scanner *s, int *cand, int ncand)
{
    HMap ids;
    hm_init(&ids, (unsigned)(ncand > 0 ? ncand : 1) * 2);
    if (!ids.slots) return 0;
    int w = 0, dropped = 0;
    for (int k = 0; k < ncand; k++) {
        uint64_t idk = scan_node(s, cand[k])->fid;
        if (idk && hm_seen(&ids, idk)) { dropped++; continue; }
        if (idk) hm_add(&ids, idk, cand[k]);
        cand[w++] = cand[k];
    }
    hm_free(&ids);
    return dropped;
}

/* 硬链接预剔重（顺序，纯内存）：第一幕开每个候选时都收了 ident（pass1_hash），
 * 这里沿 surv 原序走一遍哈希集合，同 id 只留首个——硬链接副本从此不再进第二幕，
 * WinSxS 一类重灾区省掉的是"每个副本一次完整打开+全量读"。剔除口径与
 * dup_full_groups 的 hm_seen 完全一致（surv 原序首见），且剔完后 full_groups 里
 * 的 hm_seen 仍在，双保险不改判据。ident 收不到（=0）的不剔，交回原逻辑兜底。
 * 返回剔除个数。 */
static int dup_prefilter_hardlinks(DupSc *sc)
{
    if (!sc->cand_idx || !sc->cand_fid || sc->nsurv <= 0) return 0;
    HMap ids; hm_init(&ids, (unsigned)sc->nsurv * 2);
    if (!ids.slots) return 0;   /* 集合建不起来：不剔（第二幕照旧，full_groups 仍会剔） */
    int w = 0, dropped = 0;
    for (int j = 0; j < sc->nsurv; j++) {
        int ci = sc->cand_idx[sc->surv[j]];
        uint64_t idk = (ci >= 0) ? sc->cand_fid[ci] : 0;
        if (idk && hm_seen(&ids, idk)) { dropped++; continue; }
        if (idk) hm_add(&ids, idk, sc->surv[j]);
        sc->surv[w++] = sc->surv[j];
    }
    sc->nsurv = w;
    hm_free(&ids);
    return dropped;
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
    xatomic_store32(&g_opens, 0);
    xatomic_store32(&g_dc_hits, 0);
    xatomic_store32(&g_dc_fullhits, 0);
    xatomic_store32(&g_iohint_ok, 0);
    xatomic_store32(&g_iohint_fail, 0);
    throttle_init();   /* 温柔档：读 DS_DUP_IO_MBPS，未设就是空开关（见 throttle_charge） */
    if (dup_cache_enabled()) {
        if (!g_dc_mu_ready) { xmutex_init(&g_dc_mu); g_dc_mu_ready = 1; }
        dcache_reset_run();   /* 先清上一轮的账（P0-1），再从文件装载 */
        dcache_load();
    }
    uint64_t T0 = xtick_ms();
    uint64_t t_cand = 0, t_pass1 = 0, t_sgrp = 0, t_pref = 0, t_pass2 = 0, t_fgrp = 0;
    int sum_cand = 0, sum_surv = 0, sum_groups = 0, opens_p1 = 0, opens_p2 = 0, sum_skip = 0;
    int sum_fullskip = 0;   /* 其中"靠缓存的全量哈希免读"的条数（trace 用：磁盘平顶消失的证据） */
    int dropped_pre = 0, nt_min = 99, nt_max = 0;

    /* ① 候选表：每盘一张，整机一次算齐（进度分母从此固定，不再随"第几块盘"变）。
     * 顺带把"节点 → 候选下标"的反查表和 rel 路径缓存建出来（4 字节/节点，
     * 百万节点 4MB——换来两幕不再重复爬树重建路径，见 DupCtx 注释）。 */
    uint64_t total1 = 0;
    uint64_t _ts = xtick_ms();
    for (int i = 0; i < n; i++) {
        sc[i].s = ss[i];
        sc[i].cand = dup_flatten_candidates(ss[i], &sc[i].ncand);
        if (sc[i].cand) {
            int dpre = dup_prefilter_hardlinks_node(ss[i], sc[i].cand, sc[i].ncand);
            sc[i].ncand -= dpre;
            dropped_pre += dpre;
        }
        total1 += (uint64_t)sc[i].ncand;
        sum_cand += sc[i].ncand;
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
        sc[i].cand_fid = (uint64_t *)calloc((size_t)(sc[i].ncand > 0 ? sc[i].ncand : 1), sizeof(uint64_t));
        sc[i].settled = (unsigned char *)calloc((size_t)(sc[i].ncand > 0 ? sc[i].ncand : 1), 1);
        /* 这三张建不起来只是退化：worker 不收 id、不标定案，第二幕照旧全读（行为同旧版） */
        if (dup_cache_enabled()) {
            size_t nc = (size_t)(sc[i].ncand > 0 ? sc[i].ncand : 1);
            sc[i].cand_fhash = (uint64_t *)calloc(nc, sizeof(uint64_t));
            sc[i].cand_hasfull = (unsigned char *)calloc(nc, 1);
            sc[i].cand_dcrec = (int *)malloc(nc * sizeof(int));
            if (sc[i].cand_dcrec)
                for (size_t k = 0; k < nc; k++) sc[i].cand_dcrec[k] = -1;
            if (!sc[i].cand_fhash || !sc[i].cand_hasfull || !sc[i].cand_dcrec) {
                /* 缓存那几张表建不起来：宁可整份退掉（第二幕照旧现场读），也不半套跑 */
                free(sc[i].cand_fhash); sc[i].cand_fhash = NULL;
                free(sc[i].cand_hasfull); sc[i].cand_hasfull = NULL;
                free(sc[i].cand_dcrec); sc[i].cand_dcrec = NULL;
            }
        }
    }
    t_cand += xtick_ms() - _ts;
    xatomic_store32(&g_p_c1_total, total1 > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int32_t)total1);

    /* ② 第一幕·初筛：并行抽样（读头尾各 4KB），结果按同一顺序写回每盘的数组 */
    xatomic_store32(&g_p_stage, 1);
    _ts = xtick_ms();
    for (int i = 0; i < n; i++) {
        if (sc[i].ncand <= 0) continue;
        sc[i].h = (uint64_t *)malloc((size_t)sc[i].ncand * sizeof(uint64_t));
        sc[i].ok = (unsigned char *)calloc((size_t)sc[i].ncand, 1);
        if (!sc[i].h || !sc[i].ok) {   /* 这盘缓不过来：候选批作废（宁缺毋错） */
            free(sc[i].h); sc[i].h = NULL;
            free(sc[i].ok); sc[i].ok = NULL;
            continue;
        }
        int nt = dup_threads_for(scan_abspath(ss[i]));
        if (nt < nt_min) nt_min = nt;
        if (nt > nt_max) nt_max = nt;
        DupJob job;
        job.c.s = ss[i]; job.c.cand_idx = sc[i].cand_idx; job.c.cand_rel = sc[i].cand_rel;
        job.nodes = sc[i].cand; job.n = sc[i].ncand; job.mode = 0;
        job.next = NULL; job.done = &g_p_c1_done;
        job.hash = sc[i].h; job.ok = sc[i].ok;
        job.fid = sc[i].cand_fid;                          /* 第一幕顺手收硬链接 id */
        job.stt = (sc[i].settled && sc[i].cand_fid) ? sc[i].settled : NULL;
        job.skip = NULL;
        job.fhash = sc[i].cand_fhash;                      /* 缓存带出来的全量哈希（没开缓存=NULL） */
        job.hasfull = sc[i].cand_hasfull;
        job.dcrec = sc[i].cand_dcrec;
        if (!dup_run_job(&job, nt)) goto abort;
        if (dup_cancelled()) goto abort;
    }

    t_pass1 += xtick_ms() - _ts;
    opens_p1 = (int)xatomic_load32(&g_opens);

    /* ③ 抽样分组 → 硬链接预剔重 → 发布整机校验总数（分母=剔后，第二幕真实工作量） */
    uint64_t total2 = 0;
    int dropped_hl = 0;
    _ts = xtick_ms();
    for (int i = 0; i < n; i++) {
        if (!sc[i].h) continue;
        sc[i].surv = dup_sample_groups(ss[i], &sc[i], &sc[i].nsurv);
        sum_surv += sc[i].nsurv;
    }
    t_sgrp += xtick_ms() - _ts;
    _ts = xtick_ms();
    for (int i = 0; i < n; i++) {
        if (!sc[i].surv) continue;
        dropped_hl += dup_prefilter_hardlinks(&sc[i]);
    }
    t_pref += xtick_ms() - _ts;
    for (int i = 0; i < n; i++) total2 += (uint64_t)sc[i].nsurv;
    sum_surv -= dropped_hl;   /* trace 里的 surv 用剔后口径 */
    xatomic_store32(&g_p_c2_total, total2 > 0x7FFFFFFFULL ? 0x7FFFFFFF : (int32_t)total2);
    if (dup_cancelled()) goto abort;

    /* ④ 第二幕·校验：并行全量 hash + 硬链接 id */
    xatomic_store32(&g_p_stage, 2);
    _ts = xtick_ms();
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
        int nt = dup_threads_for(scan_abspath(ss[i]));
        DupJob job;
        job.c.s = ss[i]; job.c.cand_idx = sc[i].cand_idx; job.c.cand_rel = sc[i].cand_rel;
        job.nodes = sc[i].surv; job.n = sc[i].nsurv; job.mode = 1;
        job.next = NULL; job.done = &g_p_c2_done;
        job.hash = sc[i].fh; job.ok = sc[i].fok; job.fid = sc[i].fid;
        job.fhash = NULL; job.hasfull = NULL; job.dcrec = sc[i].cand_dcrec;
        /* ④ 免读条目此刻结果落位，worker 遇到即零 I/O 跳过、进度照加（cand_idx 缺表则整体不跳）：
         *   a) ≤8KB 已定案：第一幕那次读就是全文，fh 取第一幕的 plain 全量 XXH64
         *      （seed 0x5ED6，与 full_hash 的 seed 0 不是同一个值——判等安全由
         *      "同组口径一致"保证：同组要么全定案、要么全走 full_hash，不交叉比较）；
         *   b) >8KB 但缓存里存着上次算过的全量哈希，且四个指纹都没变：直接用，
         *      连打开都省了（磁盘上最贵的那 15GB 就是这么省掉的）。 */
        unsigned char *skip = NULL;
        if (sc[i].cand_idx && sc[i].cand_fid) {
            skip = (unsigned char *)calloc((size_t)sc[i].nsurv, 1);
            if (skip) {
                for (int j = 0; j < sc[i].nsurv; j++) {
                    int ci = sc[i].cand_idx[sc[i].surv[j]];
                    if (ci < 0) continue;
                    uint64_t fh;
                    if (sc[i].settled && sc[i].settled[ci]) {
                        fh = sc[i].h[ci];
                    } else if (sc[i].cand_hasfull && sc[i].cand_hasfull[ci]) {
                        fh = sc[i].cand_fhash[ci];
                        sum_fullskip++;
                    } else {
                        continue;
                    }
                    sc[i].fh[j] = fh;
                    sc[i].fok[j] = 1;
                    sc[i].fid[j] = sc[i].cand_fid[ci];
                    skip[j] = 1;
                    sum_skip++;
                }
            }
        }
        job.skip = skip;
        if (!dup_run_job(&job, nt)) { free(skip); goto abort; }
        free(skip);
        if (dup_cancelled()) goto abort;
    }

    t_pass2 += xtick_ms() - _ts;
    opens_p2 = (int)xatomic_load32(&g_opens) - opens_p1;

    /* ⑤ 全量分组（顺序；判据与旧版一致：全量哈希相等 + 硬链接只留首个） */
    _ts = xtick_ms();
    for (int i = 0; i < n; i++) {
        if (!sc[i].fh) continue;
        dup_full_groups(ss[i], &sc[i], &sc[i].groups, &sc[i].ngroups);
        sum_groups += sc[i].ngroups;
    }
    t_fgrp += xtick_ms() - _ts;

    for (int i = 0; i < n; i++) { gs[i] = sc[i].groups; cn[i] = sc[i].ngroups; }
    for (int i = 0; i < n; i++) {   /* 中间数组在成功路径也要逐盘释放（与 abort 分支对称） */
        free(sc[i].cand); free(sc[i].h); free(sc[i].ok);
        free(sc[i].cand_fid); free(sc[i].settled);
        free(sc[i].cand_fhash); free(sc[i].cand_hasfull); free(sc[i].cand_dcrec);
        if (sc[i].cand_rel) for (int k = 0; k < sc[i].ncand; k++) free(sc[i].cand_rel[k]);
        free(sc[i].cand_rel); free(sc[i].cand_idx);
        free(sc[i].surv); free(sc[i].fh); free(sc[i].fok); free(sc[i].fid);
    }
    free(sc);
    xatomic_store32(&g_p_stage, 0);
    dcache_flush();
    if (dup_trace()) {
        fprintf(stderr, "[dup-trace] threads=%d..%d opens=%d\n", nt_min, nt_max, (int)xatomic_load32(&g_opens));
        fprintf(stderr, "[dup-trace] candidates %6.0f ms (%d cand, -%d hl by node id)\n", (double)t_cand, sum_cand, dropped_pre);
        fprintf(stderr, "[dup-trace] pass1      %6.0f ms (%d opens, %d cache-hits, %d with-full-hash)\n",
                (double)t_pass1, opens_p1, (int)xatomic_load32(&g_dc_hits),
                (int)xatomic_load32(&g_dc_fullhits));
        fprintf(stderr, "[dup-trace] sampleg    %6.0f ms (surv %d)\n", (double)t_sgrp, sum_surv);
        fprintf(stderr, "[dup-trace] prefilt    %6.0f ms (-%d hardlink dups)\n", (double)t_pref, dropped_hl);
        fprintf(stderr, "[dup-trace] pass2      %6.0f ms (%d opens, %d skip: %d settled + %d cache-full)\n",
                (double)t_pass2, opens_p2, sum_skip, sum_skip - sum_fullskip, sum_fullskip);
        fprintf(stderr, "[dup-trace] fullg      %6.0f ms (%d groups)\n", (double)t_fgrp, sum_groups);
        fprintf(stderr, "[dup-trace] io-hint    ok=%d fail=%d | throttle=%s\n",
                (int)xatomic_load32(&g_iohint_ok), (int)xatomic_load32(&g_iohint_fail),
                g_thr_bpm ? "on(DS_DUP_IO_MBPS)" : "off");
        fprintf(stderr, "[dup-trace] TOTAL      %6.0f ms\n", (double)(xtick_ms() - T0));
    }
    *out_groups = gs;
    *out_counts = cn;
    return 1;

abort:
    for (int i = 0; i < n; i++) {
        free(sc[i].cand); free(sc[i].h); free(sc[i].ok);
        free(sc[i].cand_fid); free(sc[i].settled);
        free(sc[i].cand_fhash); free(sc[i].cand_hasfull); free(sc[i].cand_dcrec);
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
    /* 逐字符转义写盘同上：1MB 缓冲区把 flush 频率压下去（成员路径多时收益明显） */
    setvbuf(f, NULL, _IOFBF, 1u << 20);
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

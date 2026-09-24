#include "snap.h"
#include "xplat.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* CRC32（自建表，多项式 0xEDB88320）——快照尾校验，数据结构课设自建件之一 */
static uint32_t crc_table[256];
static int crc_ready = 0;
static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[i] = c;
    }
    crc_ready = 1;
}
static uint32_t crc32_upd(uint32_t c, const void *buf, size_t n)
{
    if (!crc_ready) crc_init();
    const unsigned char *p = (const unsigned char *)buf;
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}

#pragma pack(push, 1)
typedef struct {
    char magic[4];      /* DSNK */
    uint32_t version;   /* 1 */
    int32_t count, root;
    uint32_t pool_size;
    uint64_t files, dirs, denied, truncated;
} SnapHead;
typedef struct {
    uint64_t size, self;
    int32_t parent, first_child, next_sib, nchild;
    uint32_t flags, name_off, name_len;
} SnapDiskNode;
#pragma pack(pop)

int snap_save(const Scanner *s, const char *path_utf8)
{
    SnapNode *ns = NULL; char **nm = NULL; int root = 0; uint64_t st[4];
    int n = scan_export(s, &ns, &nm, &root, st);
    if (n <= 0) return SNAP_IO;
    size_t pool_sz = 0;
    for (int i = 0; i < n; i++) pool_sz += strlen(nm[i]) + 1;
    size_t total = sizeof(SnapHead) + (size_t)n * sizeof(SnapDiskNode) + pool_sz + 4;
    unsigned char *blob = (unsigned char *)malloc(total);
    if (!blob) { for (int i = 0; i < n; i++) free(nm[i]); free(nm); free(ns); return SNAP_IO; }
    SnapHead *h = (SnapHead *)blob;
    memcpy(h->magic, "DSNK", 4);
    h->version = 1; h->count = n; h->root = root; h->pool_size = (uint32_t)pool_sz;
    h->files = st[0]; h->dirs = st[1]; h->denied = st[2]; h->truncated = st[3];
    size_t off = sizeof(SnapHead);
    size_t poff = 0;
    for (int i = 0; i < n; i++) {
        SnapDiskNode *dn = (SnapDiskNode *)(blob + off);
        size_t l = strlen(nm[i]);
        dn->size = ns[i].size; dn->self = ns[i].self;
        dn->parent = ns[i].parent; dn->first_child = ns[i].first_child;
        dn->next_sib = ns[i].next_sib; dn->nchild = ns[i].nchild;
        dn->flags = ns[i].flags; dn->name_off = (uint32_t)poff; dn->name_len = (uint32_t)l;
        memcpy(blob + sizeof(SnapHead) + (size_t)n * sizeof(SnapDiskNode) + poff, nm[i], l + 1);
        poff += l + 1;
        off += sizeof(SnapDiskNode);
    }
    uint32_t crc = crc32_upd(0xFFFFFFFF, blob, total - 4) ^ 0xFFFFFFFF;
    memcpy(blob + total - 4, &crc, 4);
    FILE *f = xfile_fopen(path_utf8, "wb");
    int rc = SNAP_IO;
    if (f) {
        rc = (fwrite(blob, 1, total, f) == total) ? SNAP_OK : SNAP_IO;
        fclose(f);
    }
    free(blob);
    for (int i = 0; i < n; i++) free(nm[i]);
    free(nm); free(ns);
    return rc;
}

Scanner *snap_load(const char *path_utf8, int *err)
{
    if (err) *err = SNAP_OK;
    FILE *f = xfile_fopen(path_utf8, "rb");
    if (!f) { if (err) *err = SNAP_IO; return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < (long)(sizeof(SnapHead) + 4)) { fclose(f); if (err) *err = SNAP_FORMAT; return NULL; }
    unsigned char *blob = (unsigned char *)malloc((size_t)sz);
    size_t rd = fread(blob, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { free(blob); if (err) *err = SNAP_IO; return NULL; }
    SnapHead *h = (SnapHead *)blob;
    if (memcmp(h->magic, "DSNK", 4) != 0 || h->version != 1 || h->count <= 0) {
        free(blob); if (err) *err = SNAP_FORMAT; return NULL;
    }
    size_t need = sizeof(SnapHead) + (size_t)h->count * sizeof(SnapDiskNode) + h->pool_size + 4;
    if ((size_t)sz != need) { free(blob); if (err) *err = SNAP_FORMAT; return NULL; }
    uint32_t want;
    memcpy(&want, blob + sz - 4, 4);
    uint32_t got = crc32_upd(0xFFFFFFFF, blob, sz - 4) ^ 0xFFFFFFFF;
    if (want != got) { free(blob); if (err) *err = SNAP_CRC; return NULL; }
    SnapNode *ns = (SnapNode *)malloc((size_t)h->count * sizeof(SnapNode));
    char **nm = (char **)malloc((size_t)h->count * sizeof(char *));
    if (!ns || !nm) { free(ns); free(nm); free(blob); if (err) *err = SNAP_IO; return NULL; }
    size_t off = sizeof(SnapHead);
    for (int i = 0; i < h->count; i++) {
        SnapDiskNode *dn = (SnapDiskNode *)(blob + off);
        ns[i].size = dn->size; ns[i].self = dn->self;
        ns[i].parent = dn->parent; ns[i].first_child = dn->first_child;
        ns[i].next_sib = dn->next_sib; ns[i].nchild = dn->nchild;
        ns[i].flags = dn->flags;
        nm[i] = (char *)malloc(dn->name_len + 1);
        const unsigned char *pool = blob + sizeof(SnapHead) + (size_t)h->count * sizeof(SnapDiskNode);
        memcpy(nm[i], pool + dn->name_off, dn->name_len);
        nm[i][dn->name_len] = 0;
        off += sizeof(SnapDiskNode);
    }
    Scanner *s = scan_build(h->count, ns, (const char *const *)nm, h->root,
                            h->files, h->dirs, h->denied, h->truncated);
    for (int i = 0; i < h->count; i++) free(nm[i]);
    free(nm); free(ns); free(blob);
    if (!s) { if (err) *err = SNAP_IO; }
    return s;
}

/* ---- diff：两张"relpath → 大小"有序表，双指针归并一趟扫完（O(n+m)，不是每个节点二分 O(n log m)） ---- */
typedef struct { char *path; uint64_t size; uint64_t prev; } DEntry;
typedef struct { DEntry *v; int n, cap; } DArr;
static int cmp_de(const void *a, const void *b)
{
    return strcmp(((const DEntry *)a)->path, ((const DEntry *)b)->path);
}
static void dpush(DArr *m, const char *p, uint64_t sz)
{
    if (m->n >= m->cap) { m->cap = m->cap ? m->cap * 2 : 512; m->v = (DEntry *)realloc(m->v, (size_t)m->cap * sizeof(DEntry)); }
    m->v[m->n].path = strdup(p);
    m->v[m->n].size = sz;
    m->v[m->n].prev = 0;
    m->n++;
}
static void build_map(const Scanner *s, DArr *m)
{
    int N = scan_node_count(s), root = scan_root(s);
    for (int i = 0; i < N; i++) {
        const Node *nd = scan_node(s, i);
        char *rel = (i == root) ? strdup("") : scan_rel_path(s, i);
        if (rel) dpush(m, rel, nd->size);
        free(rel);
    }
    qsort(m->v, (size_t)m->n, sizeof(DEntry), cmp_de);
}
static void free_map(DArr *m)
{
    for (int i = 0; i < m->n; i++) free(m->v[i].path);
    free(m->v);
}
static void json_arr(FILE *f, const char *key, const DEntry *items, int n, int delta_mode)
{
    fprintf(f, "\"%s\":[", key);
    for (int i = 0; i < n; i++) {
        long long v = (long long)items[i].size;
        if (delta_mode) v = (long long)items[i].size - (long long)items[i].prev;   /* 变化量＝新值－旧值 */
        fprintf(f, "%s{\"path\":\"", i ? "," : "");
        for (const char *p = items[i].path; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
        fprintf(f, "\",\"%s\":%lld}", delta_mode ? "delta" : "size", v);
    }
    fputs("]", f);
}

int snap_diff_files(const char *a_path_utf8, const char *b_path_utf8, const char *out_json_utf8)
{
    int e1 = 0, e2 = 0;
    Scanner *a = snap_load(a_path_utf8, &e1);
    if (!a) return e1;
    Scanner *b = snap_load(b_path_utf8, &e2);
    if (!b) { scan_free(a); return e2; }
    int r = snap_diff_json(a, b, out_json_utf8);
    scan_free(a); scan_free(b);
    return r;
}

int snap_compare(const Scanner *a, const Scanner *b,
                 SnapChange **added, int *na,
                 SnapChange **changed, int *nc,
                 SnapChange **removed, int *nr)
{
    if (added) *added = NULL;
    if (changed) *changed = NULL;
    if (removed) *removed = NULL;
    if (na) *na = 0;
    if (nc) *nc = 0;
    if (nr) *nr = 0;
    if (!a || !b) return SNAP_IO;
    DArr A; A.v = NULL; A.n = A.cap = 0;
    DArr B; B.v = NULL; B.n = B.cap = 0;
    build_map(a, &A);
    build_map(b, &B);
    SnapChange *ad = (SnapChange *)calloc((size_t)(B.n ? B.n : 1), sizeof(SnapChange));
    SnapChange *ch = (SnapChange *)calloc((size_t)(A.n ? A.n : 1), sizeof(SnapChange));
    SnapChange *rm = (SnapChange *)calloc((size_t)(A.n ? A.n : 1), sizeof(SnapChange));
    if (!ad || !ch || !rm) {
        free(ad); free(ch); free(rm); free_map(&A); free_map(&B);
        return SNAP_IO;
    }
    int iad = 0, ich = 0, irm = 0;
    /* 双指针归并：两张表都已按路径升序，谁小谁先走，一趟扫完 O(n+m) */
    int i = 0, j = 0;
    while (i < A.n && j < B.n) {
        int c = strcmp(A.v[i].path, B.v[j].path);
        if (c == 0) {
            if (A.v[i].size != B.v[j].size) {
                ch[ich].path = strdup(B.v[j].path); ch[ich].size = B.v[j].size; ch[ich].prev = A.v[i].size; ich++;
            }
            i++; j++;
        } else if (c < 0) {
            rm[irm].path = strdup(A.v[i].path); rm[irm].size = 0; rm[irm].prev = A.v[i].size; irm++;
            i++;
        } else {
            ad[iad].path = strdup(B.v[j].path); ad[iad].size = B.v[j].size; ad[iad].prev = 0; iad++;
            j++;
        }
    }
    while (i < A.n) { rm[irm].path = strdup(A.v[i].path); rm[irm].size = 0; rm[irm].prev = A.v[i].size; irm++; i++; }
    while (j < B.n) { ad[iad].path = strdup(B.v[j].path); ad[iad].size = B.v[j].size; ad[iad].prev = 0; iad++; j++; }
    free_map(&A);
    free_map(&B);
    if (added) *added = ad; else { for (int i = 0; i < iad; i++) free(ad[i].path); free(ad); }
    if (changed) *changed = ch; else { for (int i = 0; i < ich; i++) free(ch[i].path); free(ch); }
    if (removed) *removed = rm; else { for (int i = 0; i < irm; i++) free(rm[i].path); free(rm); }
    if (na) *na = iad;
    if (nc) *nc = ich;
    if (nr) *nr = irm;
    return SNAP_OK;
}

int snap_diff_json(const Scanner *a, const Scanner *b, const char *path_utf8)
{
    DArr A; A.v = NULL; A.n = A.cap = 0;
    DArr B; B.v = NULL; B.cap = 0; B.n = 0;
    build_map(a, &A); build_map(b, &B);
    DEntry *added = (DEntry *)malloc((size_t)(B.n ? B.n : 1) * sizeof(DEntry));
    DEntry *removed = (DEntry *)malloc((size_t)(A.n ? A.n : 1) * sizeof(DEntry));
    DEntry *changed = (DEntry *)malloc((size_t)(A.n ? A.n : 1) * sizeof(DEntry));
    int na = 0, nr = 0, nc = 0;
    if (!added || !removed || !changed) {
        free(added); free(removed); free(changed); free_map(&A); free_map(&B);
        return SNAP_IO;
    }
    /* 双指针归并（同 snap_compare）：added/changed 按 B 的顺序、removed 按 A 的顺序落袋 */
    int i = 0, j = 0;
    while (i < A.n && j < B.n) {
        int c = strcmp(A.v[i].path, B.v[j].path);
        if (c == 0) {
            if (A.v[i].size != B.v[j].size) { changed[nc] = B.v[j]; changed[nc].prev = A.v[i].size; nc++; }
            i++; j++;
        } else if (c < 0) {
            removed[nr++] = A.v[i]; i++;
        } else {
            added[na] = B.v[j]; added[na].prev = 0; na++; j++;
        }
    }
    while (i < A.n) removed[nr++] = A.v[i++];
    while (j < B.n) { added[na] = B.v[j]; added[na].prev = 0; na++; j++; }
    FILE *f = xfile_fopen(path_utf8, "wb");
    if (!f) { free(added); free(removed); free(changed); free_map(&A); free_map(&B); return SNAP_IO; }
    fputs("{\"v\":1,", f);
    json_arr(f, "added", added, na, 0); fputc(',', f);
    json_arr(f, "changed", changed, nc, 1); fputc(',', f);
    json_arr(f, "removed", removed, nr, 0);
    fputs("}\n", f);
    fclose(f);
    free(added); free(removed); free(changed);
    free_map(&A); free_map(&B);
    return SNAP_OK;
}

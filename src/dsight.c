/* cmchen Sonar 主入口：CLI 验收旗标 + --serve 本机网页服务。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cli_wargs.h"
#include "fsutil.h"
#include "xplat.h"
#include "scan.h"
#include "topk.h"
#include "dedup.h"
#include "rules.h"
#include "trash.h"
#include "plan.h"
#include "webserver.h"
#include "webassets.h"
#include "webcrypt.h"
#include "appwin.h"

#ifndef _WIN32
/* CLI paths may go through a standard alias such as macOS /tmp. Resolve the
 * parent chosen by the operator, preserving the target leaf itself. */
static char *trash_cli_path(const char *path)
{
    char *absolute = xpath_abs(path);
    if (!absolute) return NULL;
    char *slash = strrchr(absolute, '/');
    char *parent = NULL, *resolved = NULL;
    if (slash && slash[1]) {
        *slash = 0;
        parent = xrealpath_utf8(slash == absolute ? "/" : absolute);
        *slash = '/';
        if (parent) resolved = fs_path_join(parent, slash + 1);
    }
    free(parent);
    if (!resolved) return absolute;
    free(absolute);
    return resolved;
}
#endif

/* FNV-1a 32 位指纹：内嵌资源自检用（与 tools/asset_manifest.json 里的值一致） */
static unsigned fnv1a32(const unsigned char *d, size_t n)
{
    unsigned h = 0x811C9DC5u;
    for (size_t i = 0; i < n; i++) { h ^= d[i]; h *= 0x01000193u; }
    return h;
}

/* CLI 输出路径守卫：写目标不允许是目录或（POSIX）符号链接——少一个"被包装脚本
 * 指向敏感文件"的口子；已存在的普通文件允许覆盖（验收脚本依赖覆盖写同一路径）。 */
static int out_path_refuse(const char *path)
{
    int isdir = 0, islink = 0;
    if (xstat(path, NULL, &isdir, &islink)) {
        if (isdir || islink) return 1;
    }
    return 0;
}

/* 定长 K 堆收集 Top-K：want_dir=0 只文件；=1 只目录（排除根与 trunc）。
 * 选择算法=src/topk.c 自建小顶堆；输出排序用 tk_sorted（堆排+小规模稳定 tie 排序）。 */
static int collect_top(const Scanner *s, int want_dir, int K, DSPair **out)
{
    int n = scan_node_count(s), root = scan_root(s);
    TKItem *heap = (TKItem *)malloc((size_t)K * sizeof(TKItem));
    if (!heap) return -1;
    TopK t; tk_init(&t, heap, K);
    for (int i = 0; i < n; i++) {
        const Node *nd = scan_node(s, i);
        if (!nd || i == root || nd->is_trunc) continue;
        if (nd->is_dir != (unsigned)want_dir) continue;
        /* 先比后建（与 webserver 报告路同款闸门，N5）：确定能入堆才爬树拼路径——
         * 旧版百万节点每个都 malloc+拼路径再 free，堆只收 20 个。
         * 门槛用 >=：同 size 的项要进来比 path（否则"同大小谁上榜"又变回到达顺序）。 */
        if (!(t.n < t.cap || nd->size >= t.buf[0].size)) continue;
        char *path = scan_rel_path(s, i);
        if (!path) continue;
        TKItem ev;
        int acc = tk_push_ex(&t, nd->size, path, &ev);
        if (acc == 0) free(path);
        else if (acc == 2) free((void *)ev.path);
    }
    TKItem *sorted = (TKItem *)malloc((size_t)(t.n ? t.n : 1) * sizeof(TKItem));
    if (!sorted) { for (int i = 0; i < t.n; i++) free((void *)t.buf[i].path); free(heap); return -1; }
    int cnt = tk_sorted(&t, sorted, t.n);
    DSPair *res = (DSPair *)malloc((size_t)(cnt ? cnt : 1) * sizeof(DSPair));
    if (!res) { free(sorted); for (int i = 0; i < t.n; i++) free((void *)t.buf[i].path); free(heap); return -1; }
    for (int i = 0; i < cnt; i++) { res[i].size = sorted[i].size; res[i].path = (char *)sorted[i].path; }
    free(sorted);
    free(heap); /* path 已随 item 移交 res（不 free） */
    *out = res;
    return cnt;
}

static void free_top(DSPair *p, int n) { for (int i = 0; i < n; i++) free(p[i].path); free(p); }

int main(int argc, char **argv)
{
    Args a;
#ifdef _WIN32
    (void)argc; (void)argv;
    if (!args_parse(&a)) { printf("args fail\n"); return 3; }
#else
    if (!args_set_from_argv(&a, argc, argv)) { printf("args fail\n"); return 3; }
#endif
    int rc = 0;
    if (a.argc == 1) {
        /* 双击/无参数 = 打开本程序自己的应用窗口。
         * Windows=WebView2；macOS=WKWebView；Linux=WebKitGTK（appwin_*.c 各平台一份）。
         * 窗口这条路走不通时退回"起本机服务 + 开浏览器"。 */
        rc = app_run();
        if (rc) {
            printf("APP_FALLBACK -> 改用浏览器打开\n");
            fflush(stdout);
            rc = web_serve(0, NULL);
        }
        if (rc) printf("SERVE_EXIT %d\n", rc);
    } else if (a.argc >= 4 && strcmp(a.argv[1], "--dump-json") == 0) {
        Scanner *s = scan_begin(a.argv[2], 0);
        while (s && !scan_done(s)) scan_step_ms(s, 5000);
        if (!s || scan_err(s)) {
            printf("SCAN_FAIL %s\n", s ? scan_err(s) : "OOM");
            scan_free(s);
            rc = 1;
        } else {
            DSPair *tf = NULL, *td = NULL;
            int ntf = collect_top(s, 0, 20, &tf);
            int ntd = collect_top(s, 1, 20, &td);
            char *dig = scan_tree_digest_hex(s);
            if (ntf < 0 || ntd < 0 || !dig) { rc = 1; printf("OOM\n"); }
            else if (out_path_refuse(a.argv[3])) { rc = 1; printf("OUT_REFUSE %s\n", a.argv[3]); }
            else {
                if (scan_dump_json(s, a.argv[3], tf, ntf, td, ntd, dig) != 0) { rc = 1; printf("DUMP_WRITE_FAIL\n"); }
                else printf("DUMP_OK %llu bytes total\n", (unsigned long long)(scan_node(s, scan_root(s))->size));
            }
            free(dig);
            if (tf) free_top(tf, ntf);
            if (td) free_top(td, ntd);
            scan_free(s);
        }
    } else if (a.argc >= 4 && strcmp(a.argv[1], "--tiers-json") == 0) {
        Scanner *s = scan_begin(a.argv[2], 0);
        while (s && !scan_done(s)) scan_step_ms(s, 5000);
        if (!s || scan_err(s)) {
            printf("SCAN_FAIL %s\n", s ? scan_err(s) : "OOM");
            scan_free(s);
            rc = 1;
        } else {
            TierTotals t = rules_scan_totals(s);
            int refuse = out_path_refuse(a.argv[3]);
            FILE *f = refuse ? NULL : xfile_fopen(a.argv[3], "wb");
            if (!f) {
                rc = 1;
                if (refuse) printf("OUT_REFUSE %s\n", a.argv[3]);
                else printf("TIERS_WRITE_FAIL\n");
            }
            else {
                fprintf(f, "{\"v\":1,\"green\":%llu,\"yellow\":%llu,\"red\":%llu,\"other\":%llu,\"total\":%llu}\n",
                        (unsigned long long)t.green, (unsigned long long)t.yellow,
                        (unsigned long long)t.red, (unsigned long long)t.other,
                        (unsigned long long)scan_node(s, scan_root(s))->size);
                fclose(f);
                printf("TIERS_OK g=%llu y=%llu r=%llu o=%llu\n",
                       (unsigned long long)t.green, (unsigned long long)t.yellow,
                       (unsigned long long)t.red, (unsigned long long)t.other);
            }
            scan_free(s);
        }
    } else if (a.argc >= 3 && strcmp(a.argv[1], "--trash") == 0) {
        char msg[300];
#ifdef _WIN32
        int r = ds_trash_ex(a.argv[2], msg, sizeof msg);
#else
        char *path = trash_cli_path(a.argv[2]);
        int r = ds_trash_ex(path ? path : a.argv[2], msg, sizeof msg);
        free(path);
#endif
        if (r == DS_TRASH_OK) { printf("TRASHED %s\n", a.argv[2]); rc = 0; }
        else { printf("TRASH_FAIL code=%s %s\n", ds_trash_code_name(r), msg); rc = 3; }
    } else if (a.argc >= 2 && strcmp(a.argv[1], "--assets-info") == 0) {
        /* 自检：把内嵌资源当场解密出来（gzip 长度 + 指纹），给 run_tests 和 tools/asset_manifest.json 对账。
         * 加解密/掩码写错了这一步立刻变红，不必开浏览器才发现"页面白屏"。 */
        for (const WebAsset *w = ds_web_assets; w->path; w++) {
            size_t n = 0;
            unsigned char *p = ds_web_asset_plain(w, &n);
            if (!p) { printf("ASSET_FAIL %s\n", w->path); rc = 6; continue; }
            printf("ASSET %s gz=%llu fnv1a32=%u\n", w->path, (unsigned long long)n, fnv1a32(p, n));
            ds_web_asset_wipe(p, n);   /* 自检也照规矩：用完就擦 */
        }
        printf("ASSETS_DONE\n");
    } else if (a.argc >= 3 && strcmp(a.argv[1], "--plan") == 0) {
        const char *root = NULL;
        for (int i = 2; i + 1 < a.argc; i++)
            if (strcmp(a.argv[i], "--root") == 0) root = a.argv[i + 1];
        ScanPlan *p = plan_build(a.argv[2], root);
        if (!p) { printf("PLAN_FAIL (mode full|quick|custom; custom needs --root PATH)\n"); rc = 2; }
        else {
            plan_print_json(p, stdout);
            printf("\n");
            plan_free(p);
        }
    } else if (a.argc >= 2 && strcmp(a.argv[1], "--serve") == 0) {
        int port = 0;
        const char *rootarg = NULL;
        for (int i = 2; i + 1 < a.argc; i++) {
            if (strcmp(a.argv[i], "--port") == 0) port = atoi(a.argv[i + 1]);
            else if (strcmp(a.argv[i], "--root") == 0) rootarg = a.argv[i + 1];
        }
        rc = web_serve(port, rootarg);
        if (rc) printf("SERVE_EXIT %d\n", rc);
    } else if (a.argc >= 4 && strcmp(a.argv[1], "--dup-json") == 0) {
        Scanner *s = scan_begin(a.argv[2], 1);
        while (s && !scan_done(s)) scan_step_ms(s, 5000);
        if (!s || scan_err(s)) {
            printf("SCAN_FAIL %s\n", s ? scan_err(s) : "OOM");
            scan_free(s);
            rc = 1;
        } else {
            DupGroup *gs = NULL;
            int ng = dup_run(s, &gs);
            rc = (out_path_refuse(a.argv[3]) || dup_report_json(s, gs, ng, a.argv[3]) != 0) ? 1 : 0;
            if (rc) printf("OUT_REFUSE_OR_WRITE_FAIL\n");
            printf("DUP_OK groups=%d\n", ng);
            dup_free(gs, ng);
            scan_free(s);
        }
    } else {
        printf("usage: --dump-json|--dup-json <root> <out> | --plan <full|quick|custom> [--root PATH] | --serve [--port N] [--root PATH] | --tiers-json|--trash <path>|--assets-info\n");
        rc = 2;
    }
    fflush(stdout);
    args_free(&a);
    return rc;
}

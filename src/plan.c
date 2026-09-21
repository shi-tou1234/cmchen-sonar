/* 扫描计划：三模式生成"扫哪里、跳哪里"。
 *   full   = 全部本地固定盘（Windows 枚举 DRIVE_FIXED 盘符；POSIX 就是 "/"）
 *   quick  = 平台定义的"主要位置"但跳过系统目录
 *            （Windows: C:\ 但整棵跳过 C:\Windows\；POSIX: / 但跳过 /proc /usr /var/lib…）
 *   custom = 用户指定的 1 个目录（原样回显，不归一化）
 * 计划 JSON（--plan 验收格式 v1）：
 *   {"roots":["C:\\"],"excluded":["C:\\Windows\\"]}
 *
 * 平台差异（枚举盘符、快速模式的跳过清单、回收站路径）都在 plat_* 里，
 * 这个文件只负责"组织成一张计划表"这件与平台无关的事。 */
#include "plan.h"
#include "plat.h"
#include "pathutil.h"
#include <stdlib.h>
#include <string.h>

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static int plan_push(char ***arr, int *n, const char *s)
{
    char *d = dup_str(s);
    if (!d) return -1;
    char **na = (char **)realloc(*arr, (size_t)(*n + 1) * sizeof(char *));
    if (!na) { free(d); return -1; }
    *arr = na;
    (*arr)[(*n)++] = d;
    return 0;
}

ScanPlan *plan_build(const char *mode, const char *custom_root)
{
    if (!mode) return NULL;
    ScanPlan *p = (ScanPlan *)calloc(1, sizeof(ScanPlan));
    if (!p) return NULL;
    if (strcmp(mode, "full") == 0) {
        char **roots = NULL;
        int nroots = 0;
        if (plat_fixed_roots(&roots, &nroots) != 0) { free(p); return NULL; }
        for (int i = 0; i < nroots; i++) {
            if (plan_push(&p->roots, &p->nroots, roots[i]) != 0) {
                plat_free_roots(roots, nroots);
                plan_free(p);
                return NULL;
            }
        }
        plat_free_roots(roots, nroots);
        if (p->nroots < 1) { plan_free(p); return NULL; }
    } else if (strcmp(mode, "quick") == 0) {
        char *root = NULL;
        char **ex = NULL;
        int nex = 0;
        if (plat_quick_plan(&root, &ex, &nex) != 0) { plan_free(p); return NULL; }
        int rc = plan_push(&p->roots, &p->nroots, root);
        free(root);
        for (int i = 0; i < nex && rc == 0; i++) rc = plan_push(&p->excluded, &p->nexcluded, ex[i]);
        plat_free_roots(ex, nex);
        if (rc != 0) { plan_free(p); return NULL; }
    } else if (strcmp(mode, "custom") == 0) {
        if (!custom_root || !custom_root[0]) { plan_free(p); return NULL; }
        if (plan_push(&p->roots, &p->nroots, custom_root) != 0) { plan_free(p); return NULL; }
    } else {
        free(p);
        return NULL;
    }
    /* 每个根底下都跳过回收站。
     * 为什么是"跳过"而不是"事后过滤"：用户把东西移进回收站，就是认为它"已经删了"。
     * 扫描再把回收站里的内容算进总大小、占用排行、三盏灯，用户就会看到
     * "我明明删了它还在"——最伤信任的一种表现。回收站自己的占用由「回收站」卡片
     * 走系统接口单独报，跟扫描结果不混在一起。
     * 顺带还快一点：回收站里经常躺着好几个 GB。
     * 回收站的具体路径各平台不同（Windows 每个盘一个 $Recycle.Bin；
     * POSIX 是 home 回收站 + macOS 废纸篓），由 plat_trash_exclude_dirs 给出。 */
    for (int i = 0; i < p->nroots; i++) {
        /* 排除前缀必须绝对化：扫描层是拿"根绝对路径 + 相对段"去比对的，
         * 自定义扫描的根常常是 "build/xxx" 这种相对写法，不绝对化就永远比不中。 */
        char *rootabs = plat_abs_path(p->roots[i]);
        const char *base = rootabs ? rootabs : p->roots[i];
        char **ex = NULL;
        int nex = 0;
        int rc = 0;
        if (plat_trash_exclude_dirs(base, &ex, &nex) == 0) {
            for (int k = 0; k < nex && rc == 0; k++) rc = plan_push(&p->excluded, &p->nexcluded, ex[k]);
            plat_free_roots(ex, nex);
        }
        free(rootabs);
        if (rc != 0) { plan_free(p); return NULL; }
    }
    return p;
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', f);
        if ((unsigned char)*s >= 0x20) fputc(*s, f);
    }
    fputc('"', f);
}

int plan_print_json(const ScanPlan *p, FILE *f)
{
    if (!p) return -1;
    fputs("{\"roots\":[", f);
    for (int i = 0; i < p->nroots; i++) {
        if (i) fputc(',', f);
        json_str(f, p->roots[i]);
    }
    fputs("],\"excluded\":[", f);
    for (int i = 0; i < p->nexcluded; i++) {
        if (i) fputc(',', f);
        json_str(f, p->excluded[i]);
    }
    fputs("]}", f);
    return 0;
}

int plan_json_buf(const ScanPlan *p, char *buf, size_t bufsz)
{
    if (!p) return -1;
    /* 长度估算：上界 = 3 + 每串 *2（转义） + 分隔，足够小表 */
    size_t need = 32;
    for (int i = 0; i < p->nroots; i++) need += strlen(p->roots[i]) * 2 + 4;
    for (int i = 0; i < p->nexcluded; i++) need += strlen(p->excluded[i]) * 2 + 4;
    need += 16;
    if (!buf) return (int)need;
    if (bufsz < need + 1) return -1;
    /* 直接拼装 */
    size_t off = 0;
    off += (size_t)snprintf(buf + off, bufsz - off, "{\"roots\":[");
    for (int i = 0; i < p->nroots; i++) {
        if (i) off += (size_t)snprintf(buf + off, bufsz - off, ",");
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
        for (const char *s = p->roots[i]; *s; s++) {
            if (*s == '"' || *s == '\\') off += (size_t)snprintf(buf + off, bufsz - off, "\\");
            off += (size_t)snprintf(buf + off, bufsz - off, "%c", *s);
        }
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
    }
    off += (size_t)snprintf(buf + off, bufsz - off, "],\"excluded\":[");
    for (int i = 0; i < p->nexcluded; i++) {
        if (i) off += (size_t)snprintf(buf + off, bufsz - off, ",");
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
        for (const char *s = p->excluded[i]; *s; s++) {
            if (*s == '"' || *s == '\\') off += (size_t)snprintf(buf + off, bufsz - off, "\\");
            off += (size_t)snprintf(buf + off, bufsz - off, "%c", *s);
        }
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
    }
    snprintf(buf + off, bufsz - off, "]}");
    return (int)off;
}

void plan_free(ScanPlan *p)
{
    if (!p) return;
    for (int i = 0; i < p->nroots; i++) free(p->roots[i]);
    for (int i = 0; i < p->nexcluded; i++) free(p->excluded[i]);
    free(p->roots);
    free(p->excluded);
    free(p);
}

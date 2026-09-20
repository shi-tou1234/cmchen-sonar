#include "plan.h"
#include "fsutil.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

/* quick 模式跳过的系统目录：整棵 C:\Windows 不进（拍板 3）。
 * 前缀匹配在扫描层做，规则=目录全路径等于前缀或前缀+\"，大小写不敏感。 */
static const char *const QUICK_EXCLUDED[] = { "C:\\Windows\\" };

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* UTF-8 路径绝对化（失败返回 NULL）。
 * 排除前缀必须绝对化：扫描层是拿"根绝对路径 + 相对段"去比对的，
 * 自定义扫描的根常常是 "build/xxx" 这种相对写法，不绝对化就永远比不中。 */
static char *abs_utf8(const char *utf8)
{
    wchar_t *w = fs_utf8_to_utf16(utf8, -1);
    if (!w) return NULL;
    size_t need = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *wa = need ? (wchar_t *)malloc((need + 2) * sizeof(wchar_t)) : NULL;
    char *out = NULL;
    if (wa && GetFullPathNameW(w, (DWORD)need + 2, wa, NULL)) out = fs_utf16_to_utf8(wa);
    free(wa);
    free(w);
    return out;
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
        wchar_t buf[1024];
        DWORD n = GetLogicalDriveStringsW(1024, buf);
        if (n == 0 || n > 1024) { free(p); return NULL; }
        for (DWORD i = 0; buf[i]; i += wcslen(buf + i) + 1) {
            if (GetDriveTypeW(buf + i) != DRIVE_FIXED) continue;
            char *u = fs_utf16_to_utf8(buf + i); /* "C:\"（含尾反斜杠） */
            if (!u || plan_push(&p->roots, &p->nroots, u) != 0) { free(u); plan_free(p); return NULL; }
            free(u);
        }
        if (p->nroots < 1) { plan_free(p); return NULL; }
    } else if (strcmp(mode, "quick") == 0) {
        if (plan_push(&p->roots, &p->nroots, "C:\\") != 0) { plan_free(p); return NULL; }
        for (int i = 0; i < (int)(sizeof(QUICK_EXCLUDED) / sizeof(QUICK_EXCLUDED[0])); i++)
            if (plan_push(&p->excluded, &p->nexcluded, QUICK_EXCLUDED[i]) != 0) { plan_free(p); return NULL; }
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
     * 走系统接口（SHQueryRecycleBin）单独报，跟扫描结果不混在一起。
     * 顺带还快一点：回收站里经常躺着好几个 GB。 */
    for (int i = 0; i < p->nroots; i++) {
        char *rootabs = abs_utf8(p->roots[i]);      /* 见 abs_utf8 的注释：必须绝对化 */
        const char *base = rootabs ? rootabs : p->roots[i];
        size_t rl = strlen(base);
        const char *tail = "$Recycle.Bin\\";
        int need_sep = (rl > 0 && base[rl - 1] != '\\' && base[rl - 1] != '/');
        char *ex = (char *)malloc(rl + 2 + strlen(tail));
        if (!ex) { free(rootabs); plan_free(p); return NULL; }
        memcpy(ex, base, rl);
        size_t at = rl;
        if (need_sep) ex[at++] = '\\';
        strcpy(ex + at, tail);
        int rc = plan_push(&p->excluded, &p->nexcluded, ex);
        free(ex);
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

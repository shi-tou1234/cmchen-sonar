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

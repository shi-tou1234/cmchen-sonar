#include "pathutil.h"
#include <stdlib.h>
#include <string.h>

char *path_join(const char *a, const char *b)
{
    size_t la = a ? strlen(a) : 0, lb = b ? strlen(b) : 0;
    if (la == 0) {
        char *o = (char *)malloc(lb + 1);
        if (o) memcpy(o, b, lb + 1);
        return o;
    }
    int need = (a[la - 1] != '/') ? 1 : 0;
    while (lb > 0 && *b == '/') { b++; lb--; }
    char *out = (char *)malloc(la + (size_t)need + lb + 1);
    if (!out) return NULL;
    memcpy(out, a, la);
    size_t p = la;
    if (need) out[p++] = '/';
    memcpy(out + p, b, lb);
    out[p + lb] = 0;
    return out;
}

size_t path_strip_trailing_sep(char *p)
{
    size_t l = strlen(p);
    /* 根要留着："/" 与 "C:/" 不能被削成 "" 与 "C:"（后者在 Windows 上含义变了） */
    while (l > 1 && (p[l - 1] == '/' || p[l - 1] == '\\')) {
        if (l == 3 && p[1] == ':') break;
        p[--l] = 0;
    }
    return l;
}

const char *path_basename(const char *p)
{
    if (!p) return "";
    size_t l = strlen(p);
    /* 先削掉尾部斜杠，但保住根 */
    while (l > 1 && (p[l - 1] == '/' || p[l - 1] == '\\')) {
        if (l == 3 && p[1] == ':') break;
        l--;
    }
    const char *base = p + l;
    while (base > p && base[-1] != '/' && base[-1] != '\\') base--;
    return base;
}

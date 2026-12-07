#include "fsutil.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

char *fs_path_join(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    int need = (la > 0 && a[la - 1] != '/') ? 1 : 0;
    while (*b == '/') { b++; lb--; }
    char *out = (char *)malloc(la + lb + 2);
    if (!out) return NULL;
    memcpy(out, a, la);
    size_t p = la;
    if (need && la > 0) { out[p++] = '/'; }
    memcpy(out + p, b, lb);
    out[p + lb] = 0;
    return out;
}

#ifdef _WIN32

wchar_t *fs_utf8_to_utf16(const char *s, int n)
{
    if (n < 0) n = (int)strlen(s);
    int wn = MultiByteToWideChar(CP_UTF8, 0, s, n, NULL, 0);
    if (wn <= 0) return NULL;
    wchar_t *out = (wchar_t *)malloc((size_t)(wn + 1) * sizeof(wchar_t));
    if (!out) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, s, n, out, wn);
    out[wn] = 0;
    return out;
}

char *fs_utf16_to_utf8(const wchar_t *w)
{
    int wn = (int)wcslen(w);
    int cn = WideCharToMultiByte(CP_UTF8, 0, w, wn, NULL, 0, NULL, NULL);
    if (cn <= 0) return NULL;
    char *out = (char *)malloc((size_t)cn + 1);
    if (!out) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, wn, out, cn, NULL, NULL);
    out[cn] = 0;
    return out;
}

/* 扫描热路径先用调用方缓冲。超长路径仍走 fs_to_extended 的精确分配。 */
int fs_extended_into(const char *utf8_abs, wchar_t *out, int cap)
{
    if (!utf8_abs[0] || cap <= 4) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8_abs, -1, out + 4, cap - 4);
    if (n <= 0) return 0;
    memcpy(out, L"\\\\?\\", 4 * sizeof(*out));
    for (int i = 4; i < 4 + n - 1; i++) if (out[i] == L'/') out[i] = L'\\';
    return 1;
}

wchar_t *fs_to_extended(const char *utf8_abs)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8_abs, -1, NULL, 0);
    if (n <= 1 || n > INT_MAX - 4) return NULL;
    int cap = n + 4;
    wchar_t *out = (wchar_t *)malloc((size_t)cap * sizeof(*out));
    if (out && !fs_extended_into(utf8_abs, out, cap)) {
        free(out);
        return NULL;
    }
    return out;
}

#endif /* _WIN32 */

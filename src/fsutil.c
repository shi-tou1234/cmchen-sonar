#include "fsutil.h"
#include <stdlib.h>
#include <string.h>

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

wchar_t *fs_to_extended(const char *utf8_abs)
{
    /* 统一分隔符为 '\'，再转宽串，再加 \\?\ */
    size_t n = strlen(utf8_abs);
    char *tmp = (char *)malloc(n + 1);
    if (!tmp) return NULL;
    for (size_t i = 0; i < n; i++) tmp[i] = (utf8_abs[i] == '/') ? '\\' : utf8_abs[i];
    tmp[n] = 0;
    wchar_t *w = fs_utf8_to_utf16(tmp, (int)n);
    free(tmp);
    if (!w) return NULL;
    size_t wl = wcslen(w);
    wchar_t *out = (wchar_t *)malloc((wl + 5) * sizeof(wchar_t));
    if (!out) { free(w); return NULL; }
    out[0] = L'\\'; out[1] = L'\\'; out[2] = L'?'; out[3] = L'\\';
    memcpy(out + 4, w, (wl + 1) * sizeof(wchar_t));
    free(w);
    return out;
}

#endif /* _WIN32 */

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
    /* "\\?\" + 绝对路径：一次分配、一次 MultiByteToWideChar。旧实现 3 次 malloc、
     * 2 次 free、2 次转换，而枚举热路径上每个目录都要调它一次。 */
    int n = (int)strlen(utf8_abs);
    if (n <= 0) return NULL;
    int wn = MultiByteToWideChar(CP_UTF8, 0, utf8_abs, n, NULL, 0);
    if (wn <= 0) return NULL;
    wchar_t *out = (wchar_t *)malloc((size_t)(wn + 5) * sizeof(wchar_t));
    if (!out) return NULL;
    out[0] = L'\\'; out[1] = L'\\'; out[2] = L'?'; out[3] = L'\\';
    if (MultiByteToWideChar(CP_UTF8, 0, utf8_abs, n, out + 4, wn) <= 0) { free(out); return NULL; }
    for (int i = 0; i < wn; i++) if (out[4 + i] == L'/') out[4 + i] = L'\\';
    out[4 + wn] = 0;
    return out;
}

#endif /* _WIN32 */

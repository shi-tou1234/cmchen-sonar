#include "cli_wargs.h"
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>

int args_parse(Args *a)
{
    int wn = 0;
    LPWSTR *wv = CommandLineToArgvW(GetCommandLineW(), &wn);
    if (!wv || wn <= 0) return 0;
    a->argc = wn;
    a->argv = (char **)calloc((size_t)wn, sizeof(char *));
    if (!a->argv) { LocalFree(wv); return 0; }
    for (int i = 0; i < wn; i++) {
        int cn = WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, NULL, 0, NULL, NULL);
        if (cn <= 0) { args_free(a); LocalFree(wv); return 0; }
        a->argv[i] = (char *)malloc((size_t)cn);
        if (!a->argv[i]) { args_free(a); LocalFree(wv); return 0; }
        WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, a->argv[i], cn, NULL, NULL);
    }
    LocalFree(wv);
    return 1;
}

#else /* POSIX：argv 本来就是本地编码（macOS/Linux 统一 UTF-8），直接转写 */

int args_parse(Args *a)
{
    (void)a;
    return 0;   /* main(argc, argv) 路径走 args_parse_from（见下），本入口保留给 Windows 调用习惯 */
}

/* POSIX 的 main 直接拿到 argv：由 dsight.c 调 args_set_from_argv 装填 */
int args_set_from_argv(Args *a, int argc, char **argv)
{
    if (argc <= 0 || !argv) return 0;
    a->argc = argc;
    a->argv = (char **)calloc((size_t)argc, sizeof(char *));
    if (!a->argv) return 0;
    for (int i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]) + 1;
        a->argv[i] = (char *)malloc(n);
        if (!a->argv[i]) { args_free(a); return 0; }
        memcpy(a->argv[i], argv[i], n);
    }
    return 1;
}

#endif

void args_free(Args *a)
{
    if (!a->argv) return;
    for (int i = 0; i < a->argc; i++) free(a->argv[i]);
    free(a->argv); a->argv = NULL; a->argc = 0;
}

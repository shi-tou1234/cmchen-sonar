#include "cli_wargs.h"
#include "plat.h"
#include <stdlib.h>
#include <string.h>

#if DS_OS_WINDOWS
#include <windows.h>

int args_parse(Args *a, int argc, char **argv)
{
    (void)argc; (void)argv;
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

#else

int args_parse(Args *a, int argc, char **argv)
{
    if (argc <= 0 || !argv) return 0;
    a->argc = argc;
    a->argv = (char **)calloc((size_t)argc, sizeof(char *));
    if (!a->argv) return 0;
    for (int i = 0; i < argc; i++) {
        size_t l = strlen(argv[i]);
        a->argv[i] = (char *)malloc(l + 1);
        if (!a->argv[i]) { args_free(a); return 0; }
        memcpy(a->argv[i], argv[i], l + 1);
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

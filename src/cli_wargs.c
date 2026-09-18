#include "cli_wargs.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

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

void args_free(Args *a)
{
    if (!a->argv) return;
    for (int i = 0; i < a->argc; i++) free(a->argv[i]);
    free(a->argv); a->argv = NULL; a->argc = 0;
}

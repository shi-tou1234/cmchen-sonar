#include "trash.h"
#include "fsutil.h"
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <stdlib.h>
#include <string.h>

static int com_ready = 0;

int ds_trash_path(const char *path_utf8)
{
    if (!com_ready) {
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        com_ready = 1;
    }
    wchar_t *w0 = fs_utf8_to_utf16(path_utf8, -1);
    if (!w0) return -2;
    wchar_t fullbuf[4096];
    DWORD got = GetFullPathNameW(w0, 4096, fullbuf, NULL);
    free(w0);
    if (got == 0 || got >= 4096) return -2;
    if (GetFileAttributesW(fullbuf) == INVALID_FILE_ATTRIBUTES) return -1;
    wchar_t wfrom[4200];
    memset(wfrom, 0, sizeof(wfrom));
    wcscpy(wfrom, fullbuf); /* 双 NUL 由 memset 保证 */
    SHFILEOPSTRUCTW op;
    memset(&op, 0, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = wfrom;
    op.fFlags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI;
    int r = SHFileOperationW(&op);
    if (r != 0 || op.fAnyOperationsAborted) return -2;
    return 0;
}

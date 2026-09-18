/* 任务0-4：SHFileOperationW 回收站探针（宽路径版：cwd 可能含中文，必须走 W API）。exit 0=已进回收站 */
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    char name[256];
    sprintf(name, "build/ds_probe_%lu.txt", (unsigned long)GetTickCount());
    FILE *f = fopen(name, "wb");
    if (!f) { printf("cannot create probe file\n"); fflush(stdout); return 1; }
    fprintf(f, "DiskSight trash probe %lu\n", (unsigned long)GetTickCount());
    fclose(f);
    wchar_t wname[512];
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 512);
    wchar_t full[4096];
    if (!GetFullPathNameW(wname, 4096, full, NULL)) { printf("fullpath fail\n"); fflush(stdout); return 1; }
    wchar_t wfrom[4200];
    memset(wfrom, 0, sizeof(wfrom));
    wcscpy(wfrom, full); /* 双 NUL：memset 备好第二个 */
    SHFILEOPSTRUCTW op;
    memset(&op, 0, sizeof(op));
    op.wFunc = FO_DELETE;
    op.pFrom = wfrom;
    op.fFlags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI;
    int r = SHFileOperationW(&op);
    if (r != 0 || op.fAnyOperationsAborted) {
        printf("SHFileOperation failed r=%d aborted=%d\n", r, op.fAnyOperationsAborted);
        fflush(stdout);
        return 2;
    }
    printf("TRASHED ok\n");
    fflush(stdout);
    return 0;
}

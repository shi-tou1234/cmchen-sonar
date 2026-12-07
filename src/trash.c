/* Windows 回收站入口。只有 Shell 明确返回回收站条目时才报告成功。 */
#define WIN32_LEAN_AND_MEAN 1
#define COBJMACROS
#include "trash.h"
#include "fsutil.h"
#include "topk.h"
#include <windows.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <sherrors.h>
#include <objbase.h>
#include "xplat.h"
#include <restartmanager.h>   /* 只为了 RM_PROCESS_INFO 等类型定义；函数是运行时从 DLL 里取的 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void set_msg(char *msg, size_t n, const char *text)
{
    if (msg && n) snprintf(msg, n, "%s", text);
}

/* ---------- 路径规整：UTF-8 → 绝对宽路径（不含 \\?\ 前缀） ---------- */
static wchar_t *normalize(const char *path_utf8)
{
    if (!path_utf8 || !*path_utf8) return NULL;
    wchar_t *w = fs_utf8_to_utf16(path_utf8, -1);
    if (!w) return NULL;
    size_t wl = wcslen(w);
    while (wl > 3 && (w[wl - 1] == L'\\' || w[wl - 1] == L'/')) w[--wl] = 0; /* 尾部斜杠会骗到 shell */
    for (size_t i = 0; i < wl; i++) if (w[i] == L'/') w[i] = L'\\';
    DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
    if (need == 0) { free(w); return NULL; }
    wchar_t *full = (wchar_t *)malloc(((size_t)need + 2) * sizeof(wchar_t));
    if (!full) { free(w); return NULL; }
    DWORD got = GetFullPathNameW(w, need + 2, full, NULL);
    free(w);
    if (got == 0 || got > need + 1) { free(full); return NULL; }
    size_t fl = wcslen(full);
    while (fl > 3 && full[fl - 1] == L'\\') full[--fl] = 0;
    return full;
}

/* 加 \\?\ 前缀（长路径安全）；调用方 free */
static wchar_t *extended(const wchar_t *full)
{
    size_t l = wcslen(full);
    if (l >= 4 && full[0] == L'\\' && full[1] == L'\\' && full[2] == L'?' && full[3] == L'\\') {
        wchar_t *c = (wchar_t *)malloc((l + 1) * sizeof(wchar_t));
        if (c) memcpy(c, full, (l + 1) * sizeof(wchar_t));
        return c;
    }
    wchar_t *out = (wchar_t *)malloc((l + 5) * sizeof(wchar_t));
    if (!out) return NULL;
    out[0] = L'\\'; out[1] = L'\\'; out[2] = L'?'; out[3] = L'\\';
    memcpy(out + 4, full, (l + 1) * sizeof(wchar_t));
    return out;
}

static DWORD attrs_ext(const wchar_t *full, DWORD *error)
{
    wchar_t *e = extended(full);
    if (!e) { *error = ERROR_NOT_ENOUGH_MEMORY; return INVALID_FILE_ATTRIBUTES; }
    DWORD a = GetFileAttributesW(e);
    *error = a == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    free(e);
    return a;
}

static int is_missing(DWORD error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

/* Shell 接收普通 DOS 路径。拒绝会被 Win32 改写的尾点/空格、数据流及设备路径。 */
static int shell_path_ok(const wchar_t *full)
{
    if (wcslen(full) < 4 || full[1] != L':' || full[2] != L'\\') return 0;
    for (const wchar_t *part = full + 3; *part;) {
        const wchar_t *end = wcschr(part, L'\\');
        if (!end) end = part + wcslen(part);
        size_t n = (size_t)(end - part);
        if (!n || end[-1] == L'.' || end[-1] == L' ' || end[-1] == L'\t') return 0;
        if (n == 12 && _wcsnicmp(part, L"$Recycle.Bin", n) == 0) return 0;
        for (const wchar_t *c = part; c < end; c++)
            if (*c < 32 || wcschr(L"<>:\"|?*", *c)) return 0;
        part = *end ? end + 1 : end;
    }
    return 1;
}

static int volume_recyclable(const wchar_t *full)
{
    wchar_t root[MAX_PATH];
    return GetVolumePathNameW(full, root, MAX_PATH) && GetDriveTypeW(root) == DRIVE_FIXED;
}

typedef struct {
    IFileOperationProgressSink iface;
    ULONG refs;
    HRESULT result;
    BOOL recycled;
} RecycleSink;

static ULONG STDMETHODCALLTYPE sink_addref(IFileOperationProgressSink *iface)
{
    return ++((RecycleSink *)iface)->refs;
}

static ULONG STDMETHODCALLTYPE sink_release(IFileOperationProgressSink *iface)
{
    return --((RecycleSink *)iface)->refs;
}

static HRESULT STDMETHODCALLTYPE sink_query(IFileOperationProgressSink *iface, REFIID iid, void **obj)
{
    *obj = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IFileOperationProgressSink))
        return E_NOINTERFACE;
    *obj = iface;
    sink_addref(iface);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sink_pre_delete(IFileOperationProgressSink *iface, DWORD flags, IShellItem *item)
{
    (void)item;
    if (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) return S_OK;
    ((RecycleSink *)iface)->result = COPYENGINE_E_RECYCLE_FORCE_NUKE;
    return E_ABORT;
}

static HRESULT STDMETHODCALLTYPE sink_post_delete(IFileOperationProgressSink *iface, DWORD flags,
                                                 IShellItem *item, HRESULT hr, IShellItem *created)
{
    (void)flags; (void)item;
    RecycleSink *sink = (RecycleSink *)iface;
    sink->recycled = SUCCEEDED(hr) && created != NULL;
    sink->result = SUCCEEDED(hr) && !created ? COPYENGINE_E_RECYCLE_FORCE_NUKE : hr;
    return S_OK;
}

/* 逐项回调仍提供完整的 COM vtable。只有删除回调会记录结果。 */
static HRESULT STDMETHODCALLTYPE sink_tick(IFileOperationProgressSink *iface)
{
    (void)iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sink_finish(IFileOperationProgressSink *iface, HRESULT hr)
{
    (void)iface; (void)hr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sink_progress(IFileOperationProgressSink *iface, UINT total, UINT done)
{
    (void)iface; (void)total; (void)done;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sink_pre_rename(IFileOperationProgressSink *iface, DWORD flags, IShellItem *item, LPCWSTR name)
{
    (void)iface; (void)flags; (void)item; (void)name;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE sink_post_rename(IFileOperationProgressSink *iface, DWORD flags, IShellItem *item,
                                                 LPCWSTR name, HRESULT hr, IShellItem *created)
{
    (void)iface; (void)flags; (void)item; (void)name; (void)hr; (void)created;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE sink_pre_transfer(IFileOperationProgressSink *iface, DWORD flags, IShellItem *item,
                                                  IShellItem *dest, LPCWSTR name)
{
    (void)dest;
    return sink_pre_rename(iface, flags, item, name);
}

static HRESULT STDMETHODCALLTYPE sink_post_transfer(IFileOperationProgressSink *iface, DWORD flags, IShellItem *item,
                                                   IShellItem *dest, LPCWSTR name, HRESULT hr, IShellItem *created)
{
    (void)dest;
    return sink_post_rename(iface, flags, item, name, hr, created);
}

static HRESULT STDMETHODCALLTYPE sink_post_new(IFileOperationProgressSink *iface, DWORD flags, IShellItem *dest,
                                              LPCWSTR name, LPCWSTR tpl, DWORD attrs, HRESULT hr, IShellItem *created)
{
    (void)tpl; (void)attrs;
    return sink_post_rename(iface, flags, dest, name, hr, created);
}

/* 这是只传给 DeleteItem 的逐项回调，不注册到整批文件操作。 */
static IFileOperationProgressSinkVtbl recycle_callbacks = {
    .QueryInterface = sink_query,
    .AddRef = sink_addref,
    .Release = sink_release,
    .StartOperations = sink_tick,
    .FinishOperations = sink_finish,
    .PreRenameItem = sink_pre_rename,
    .PostRenameItem = sink_post_rename,
    .PreMoveItem = sink_pre_transfer,
    .PostMoveItem = sink_post_transfer,
    .PreCopyItem = sink_pre_transfer,
    .PostCopyItem = sink_post_transfer,
    .PreDeleteItem = sink_pre_delete,
    .PostDeleteItem = sink_post_delete,
    .PreNewItem = sink_pre_rename,
    .PostNewItem = sink_post_new,
    .UpdateProgress = sink_progress,
    .ResetTimer = sink_tick,
    .PauseTimer = sink_tick,
    .ResumeTimer = sink_tick
};

static HRESULT shell_recycle(const wchar_t *full)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hr)) return hr;
    IFileOperation *op = NULL;
    IShellItem *item = NULL;
    RecycleSink sink = { { &recycle_callbacks }, 1, E_UNEXPECTED, FALSE };
    hr = CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOperation, (void **)&op);
    if (SUCCEEDED(hr))
        hr = IFileOperation_SetOperationFlags(op, FOF_SILENT | FOF_NOCONFIRMATION |
                                             FOF_NOERRORUI | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE);
    if (SUCCEEDED(hr))
        hr = SHCreateItemFromParsingName(full, NULL, &IID_IShellItem, (void **)&item);
    if (SUCCEEDED(hr)) hr = IFileOperation_DeleteItem(op, item, &sink.iface);
    if (SUCCEEDED(hr)) {
        HRESULT run = IFileOperation_PerformOperations(op);
        BOOL aborted = TRUE;
        HRESULT status = IFileOperation_GetAnyOperationsAborted(op, &aborted);
        if (sink.recycled && SUCCEEDED(run) && SUCCEEDED(status) && !aborted) hr = S_OK;
        else if (sink.result != E_UNEXPECTED && FAILED(sink.result)) hr = sink.result;
        else if (FAILED(run)) hr = run;
        else if (FAILED(status)) hr = status;
        else hr = E_ABORT;
    }
    if (item) IShellItem_Release(item);
    if (op) IFileOperation_Release(op);
    CoUninitialize();
    return hr;
}

static int explain_shell(HRESULT hr, char *msg, size_t n)
{
    DWORD error = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : ERROR_SUCCESS;
    if (is_missing(error) || hr == COPYENGINE_E_PATH_NOT_FOUND_SRC) {
        set_msg(msg, n, "源路径已经不存在。");
        return DS_TRASH_GONE;
    }
    if (hr == COPYENGINE_E_REQUIRES_ELEVATION || hr == COPYENGINE_E_ACCESS_DENIED_SRC ||
        hr == COPYENGINE_E_ACCESSDENIED_READONLY || hr == COPYENGINE_E_SHARING_VIOLATION_SRC ||
        error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) {
        set_msg(msg, n, "Windows 拒绝了操作。请检查文件是否被占用、标记为只读，或当前账户是否具有删除权限。");
        return DS_TRASH_BUSY;
    }
    if (hr == COPYENGINE_E_RECYCLE_PATH_TOO_LONG || hr == COPYENGINE_E_PATH_TOO_DEEP_SRC ||
        error == ERROR_FILENAME_EXCED_RANGE) {
        set_msg(msg, n, "路径超出 Windows 回收站接口支持的长度。");
        return DS_TRASH_TOOLONG;
    }
    if (hr == COPYENGINE_E_RECYCLE_FORCE_NUKE || hr == COPYENGINE_E_RECYCLE_BIN_NOT_FOUND ||
        hr == COPYENGINE_E_RECYCLE_SIZE_TOO_BIG) {
        set_msg(msg, n, "Windows 无法将此项移入回收站。请检查该卷的回收站设置和可用容量。");
        return DS_TRASH_NORECYCLE;
    }
    if (msg && n) snprintf(msg, n, "Windows 回收操作未完成（0x%08lX）。", (unsigned long)(DWORD)hr);
    return DS_TRASH_FAIL;
}

static int recycle_target(const wchar_t *full, char *msg, size_t msgsz)
{
    if (full[0] == L'\\' && full[1] == L'\\') {
        set_msg(msg, msgsz, "Windows 回收站只处理受支持的本地磁盘路径。");
        return DS_TRASH_NORECYCLE;
    }
    if (!shell_path_ok(full)) {
        set_msg(msg, msgsz, "Windows 回收站无法处理此路径，请选择盘内的普通文件或目录。");
        return DS_TRASH_BADPATH;
    }
    DWORD error;
    DWORD attrs = attrs_ext(full, &error);
    if (attrs == INVALID_FILE_ATTRIBUTES) return explain_shell(HRESULT_FROM_WIN32(error), msg, msgsz);
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        set_msg(msg, msgsz, "该项是 Windows 重解析点，清理已跳过。");
        return DS_TRASH_BADPATH;
    }
    if (wcslen(full) >= MAX_PATH) {
        set_msg(msg, msgsz, "路径超出 Windows 回收站接口支持的长度。");
        return DS_TRASH_TOOLONG;
    }
    if (!volume_recyclable(full)) {
        set_msg(msg, msgsz, "该位置所在的卷无法使用 Windows 回收站。");
        return DS_TRASH_NORECYCLE;
    }
    return DS_TRASH_OK;
}

static int recycle_one(const wchar_t *full, char *msg, size_t msgsz)
{
    int code = recycle_target(full, msg, msgsz);
    if (code != DS_TRASH_OK) return code;
    HRESULT hr = shell_recycle(full);
    if (FAILED(hr)) return explain_shell(hr, msg, msgsz);
    DWORD error;
    if (attrs_ext(full, &error) == INVALID_FILE_ATTRIBUTES && is_missing(error)) return DS_TRASH_OK;
    set_msg(msg, msgsz, "Windows 已返回回收站条目，但无法确认源路径已经移除，请刷新扫描结果。");
    return DS_TRASH_PARTIAL;
}

int ds_trash_ex(const char *path_utf8, char *msg, size_t msgsz)
{
    set_msg(msg, msgsz, "");
    wchar_t *full = normalize(path_utf8);
    if (!full) {
        set_msg(msg, msgsz, "路径写法不合法或未指定路径。");
        return DS_TRASH_BADPATH;
    }
    int code = recycle_one(full, msg, msgsz);
    free(full);
    return code;
}

int ds_trash_path(const char *path_utf8)
{
    return ds_trash_ex(path_utf8, NULL, 0);
}

/* ---------- 只清"没被占用"的文件 ----------
 * 场景：C:\Users\x\AppData\Local\Temp 这种目录，整体删永远失败（总有几个文件被占着）。
 * 做法：递归扫一遍，挑出最大的 IDLE_MAX_FILES 个文件，从大到小逐个试着移进回收站；
 *       谁的删除失败（被占用）就跳过谁，不影响其余文件。全程仍然只进回收站。 */
#define IDLE_MAX_FILES 400      /* 单次最多处理多少个文件 */
#define IDLE_MAX_SCAN 40000     /* 扫描上限，防超大目录把时间耗光 */
#define IDLE_BUDGET_MS 9000     /* 墙钟预算：到点就收手，把结果如实报回去 */

typedef struct {
    TopK top;
    TKItem items[IDLE_MAX_FILES];
    int scanned;
} IdleList;

static void idle_push(IdleList *l, const wchar_t *full, uint64_t size)
{
    if (l->top.n == l->top.cap && size < l->top.buf[0].size) return;
    char *path = fs_utf16_to_utf8(full);
    if (!path) return;
    TKItem evicted;
    int added = tk_push_ex(&l->top, size, path, &evicted);
    if (!added) free(path);
    if (added == 2) free((void *)evicted.path);
}

/* 递归收集文件（不收集目录；目录先留着，免得把还在用的东西一起端了） */
static void idle_walk(const wchar_t *dir, IdleList *l, int depth, uint64_t deadline)
{
    if (depth > 32 || l->scanned >= IDLE_MAX_SCAN || GetTickCount64() > deadline) return;
    size_t pl = wcslen(dir) + 3;
    wchar_t *pat = (wchar_t *)malloc(pl * sizeof(wchar_t));
    if (!pat) return;
    wcscpy(pat, dir);
    wcscat(pat, L"\\*");
    wchar_t *pe = extended(pat);
    free(pat);
    if (!pe) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pe, &fd);
    free(pe);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (l->scanned++ >= IDLE_MAX_SCAN || GetTickCount64() > deadline) break;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        size_t need = wcslen(dir) + wcslen(fd.cFileName) + 2;
        wchar_t *child = (wchar_t *)malloc(need * sizeof(wchar_t));
        if (!child) break;
        wcscpy(child, dir);
        wcscat(child, L"\\");
        wcscat(child, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            idle_walk(child, l, depth + 1, deadline);
        } else {
            idle_push(l, child, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
        }
        free(child);
        if (GetTickCount64() > deadline) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

int ds_trash_idle(const char *dir_utf8, uint64_t *moved, uint64_t *bytes,
                  uint64_t *skipped, char *msg, size_t msgsz)
{
    if (moved) *moved = 0;
    if (bytes) *bytes = 0;
    if (skipped) *skipped = 0;
    set_msg(msg, msgsz, "");
    IdleList l;
    tk_init(&l.top, l.items, IDLE_MAX_FILES);
    l.scanned = 0;
    wchar_t *full = normalize(dir_utf8);
    if (!full) { set_msg(msg, msgsz, "路径不合法。"); return DS_TRASH_BADPATH; }
    int code = recycle_target(full, msg, msgsz);
    if (code != DS_TRASH_OK) { free(full); return code; }
    DWORD error;
    DWORD attrs = attrs_ext(full, &error);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        free(full);
        if (attrs == INVALID_FILE_ATTRIBUTES) return explain_shell(HRESULT_FROM_WIN32(error), msg, msgsz);
        set_msg(msg, msgsz, "只清理未占用文件的操作需要选择一个目录。");
        return DS_TRASH_BADPATH;
    }
    uint64_t deadline = GetTickCount64() + IDLE_BUDGET_MS;
    idle_walk(full, &l, 0, deadline);
    free(full);

    TKItem items[IDLE_MAX_FILES];
    int count = tk_sorted(&l.top, items, IDLE_MAX_FILES);
    uint64_t mv = 0, by = 0, sk = 0;
    int last_error = DS_TRASH_FAIL;
    for (int i = 0; i < count; i++) {
        if (GetTickCount64() > deadline) { sk += (uint64_t)(count - i); break; }
        /* 目录枚举完成后，重新确认候选的真实路径，避免走进后来换上的 junction。 */
        char *real = xrealpath_utf8(items[i].path);
        if (real && strcmp(real, items[i].path) == 0) {
            wchar_t *w = fs_utf8_to_utf16(real, -1);
            code = w ? recycle_one(w, msg, msgsz) : DS_TRASH_BADPATH;
            free(w);
        } else {
            code = DS_TRASH_BADPATH;
            set_msg(msg, msgsz, "Windows 无法确认文件仍在原来的位置，已跳过。");
        }
        free(real);
        if (code == DS_TRASH_OK) { mv++; by += items[i].size; }
        else { sk++; last_error = code; }
    }
    for (int i = 0; i < count; i++) free((void *)items[i].path);
    if (moved) *moved = mv;
    if (bytes) *bytes = by;
    if (skipped) *skipped = sk;
    if (mv == 0) {
        if (!msg || !msgsz || !*msg)
            set_msg(msg, msgsz, "这次没有找到可移入回收站的文件，或已到处理时限。");
        return last_error;
    }
    set_msg(msg, msgsz, "");
    return DS_TRASH_OK;
}

/* ---------- 到底是谁占着它？（Windows Restart Manager，只查不杀） ----------
 * 目标：把"文件被别的程序占用"升级成"是 Chrome 占着它"——用户才知道该关哪个。
 * 为什么运行时加载 DLL 而不是链接：MinGW 没带 RstrtMgr 的导入库（链接器会找不到），
 * 而且这样链接参数一个字都不用改；万一系统缺这个 DLL，就静默退化成原来那句话。 */
typedef DWORD (WINAPI *fn_RmStartSession)(DWORD *, DWORD, WCHAR *);
typedef DWORD (WINAPI *fn_RmRegisterResources)(DWORD, UINT, LPCWSTR *, UINT, const RM_UNIQUE_PROCESS *, UINT, LPCWSTR *);
typedef DWORD (WINAPI *fn_RmGetList)(DWORD, UINT *, UINT *, RM_PROCESS_INFO *, LPDWORD);
typedef DWORD (WINAPI *fn_RmEndSession)(DWORD);

static int rm_load(fn_RmStartSession *p1, fn_RmRegisterResources *p2, fn_RmGetList *p3, fn_RmEndSession *p4)
{
    static int tried = 0;
    static fn_RmStartSession a; static fn_RmRegisterResources b;
    static fn_RmGetList c; static fn_RmEndSession d;
    if (!tried) {
        tried = 1;
        HMODULE mod = LoadLibraryW(L"RstrtMgr.dll");
        if (mod) {
            /* 先经 void* 一转：直接 FARPROC→函数指针会被 -Wcast-function-type 报类型不兼容 */
            a = (fn_RmStartSession)(void *)GetProcAddress(mod, "RmStartSession");
            b = (fn_RmRegisterResources)(void *)GetProcAddress(mod, "RmRegisterResources");
            c = (fn_RmGetList)(void *)GetProcAddress(mod, "RmGetList");
            d = (fn_RmEndSession)(void *)GetProcAddress(mod, "RmEndSession");
            if (!a || !b || !c || !d) { a = NULL; b = NULL; c = NULL; d = NULL; }
        }
    }
    if (!a || !b || !c || !d) return 0;
    *p1 = a; *p2 = b; *p3 = c; *p4 = d;
    return 1;
}

static int holder_dup(const char *out, const char *nm)
{
    size_t l = strlen(nm);
    for (const char *p = out; *p; ) {
        const char *nl = strchr(p, '\n');
        size_t seg = nl ? (size_t)(nl - p) : strlen(p);
        if (seg == l && _strnicmp(p, nm, seg) == 0) return 1;
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

int ds_trash_holders(const char *path_utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    if (!path_utf8 || !path_utf8[0] || !out || outsz < 4) return 0;
    fn_RmStartSession f1; fn_RmRegisterResources f2; fn_RmGetList f3; fn_RmEndSession f4;
    if (!rm_load(&f1, &f2, &f3, &f4)) return 0;
    wchar_t *wpath = fs_utf8_to_utf16(path_utf8, -1);
    if (!wpath) return 0;
    DWORD sess = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1];
    memset(key, 0, sizeof key);
    if (f1(&sess, 0, key) != ERROR_SUCCESS) { free(wpath); return 0; }
    LPCWSTR files[1] = { wpath };
    int n = 0;
    if (f2(sess, 1, files, 0, NULL, 0, NULL) == ERROR_SUCCESS) {
        UINT need = 0, got = 0;
        DWORD reasons = 0;
        DWORD rc = f3(sess, &need, &got, NULL, &reasons);   /* 先问要多大缓冲 */
        if (rc == ERROR_MORE_DATA && need > 0 && need <= 1024) {
            RM_PROCESS_INFO *infos = (RM_PROCESS_INFO *)calloc(need, sizeof(RM_PROCESS_INFO));
            if (infos) {
                got = need;
                if (f3(sess, &need, &got, infos, &reasons) == ERROR_SUCCESS) {
                    size_t used = 0;
                    for (UINT i = 0; i < got && n < 3; i++) {
                        char *nm = fs_utf16_to_utf8(infos[i].strAppName);
                        if (!nm) continue;
                        /* 带上 PID：像 "Python" 这种通用宿主名，用户得靠 PID 在任务管理器里认出它 */
                        char label[128];
                        if (nm[0]) snprintf(label, sizeof label, "%s（PID %lu）", nm, (unsigned long)infos[i].Process.dwProcessId);
                        else snprintf(label, sizeof label, "PID %lu", (unsigned long)infos[i].Process.dwProcessId);
                        if (!holder_dup(out, label)) {
                            size_t l = strlen(label);
                            if (used + l + 2 <= outsz) {
                                if (used) out[used++] = '\n';
                                memcpy(out + used, label, l);
                                used += l;
                                out[used] = 0;
                                n++;
                            }
                        }
                        free(nm);
                    }
                }
                free(infos);
            }
        }
    }
    f4(sess);
    free(wpath);
    return n;
}

/* ds_trash_code_name 移到了 trash.h（static inline）：POSIX 版实现共享同一份映射。 */

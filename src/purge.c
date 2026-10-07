/* 永久删除（不进回收站、不可恢复）。
 *
 * 这是业务代码里**唯一**一处物理删除（按用户要求给"绿灯项"开放）。
 * 正因为它是唯一一处，闸门全部做死在服务端，不靠前端藏按钮：
 *   ① 只允许对规则判定为**绿灯**的路径动手（判定在 webserver 里做，见 purge_green_check）；
 *   ② 盘根 / 扫描范围之外 / 回收站内部 一律拒绝；
 *   ③ 界面上它是次级红色按钮，写着"不可恢复"，并且还要再点一次确认。
 *
 * 跨平台：递归删的算法不变（先清只读 → 递归清空 → 目录最后 rmdir），
 * 链接（junction / 符号链接）只摘链接本身、绝不顺着它进目标——理由见 purge_walk。
 * 碰系统的三件事全走 xplat：xstat / xset_writable / xunlink / xrmdir。
 * 红线断言盯着调用点：原始物理删除 API 只许出现在平台层 xplat_*.c，
 * 业务侧删除原语只许出现在本文件（和 trash_posix.c 的"挪进回收站"里）。 */
#include "purge.h"
#include "fsutil.h"
#include "xplat.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void set_msg(char *msg, size_t n, const char *text)
{
    if (msg && n) snprintf(msg, n, "%s", text);
}

/* 递归删。返回 1=这棵子树已经彻底没了；0=有东西没删掉（多半被占用） */
static int purge_walk(const char *full, uint64_t *files, uint64_t *bytes, int depth)
{
    if (depth > 96) return 0;
    uint64_t sz = 0;
    int is_dir = 0, is_link = 0;
    if (!xstat(full, &sz, &is_dir, &is_link)) return 1;   /* 已经不在了，也算干净 */
    xset_writable(full);                                  /* 只读先清掉（失败时删除基本必挂，清了才有一线生机） */
    if (!is_dir || is_link) {
        /* 链接当叶子删：只摘链接本身，一步都不进目标。
         * 为什么必须拦住：junction / 目录符号链接在 xstat 眼里同样是"目录"，顺着它递归就会把
         * 链接那头的真实数据一起永久删掉——那头可能是用户的项目目录，甚至指回扫描根本身。
         * 摘链接的手法分平台：POSIX 上"删目录"的接口见到符号链接直接报 ENOTDIR，只能按删文件摘；
         * Windows 上目录链接反过来——"删文件"的接口对目录一律失败，得走平台层删目录的那个接口。
         * 两条路各试一次、哪条能成就成（多试的那一次失败无害）。 */
        int ok = xunlink(full);
        if (!ok && is_dir) ok = xrmdir(full);
        if (ok) { if (files) (*files)++; if (bytes) *bytes += sz; }
        return ok;
    }
    int ok = 1;
    XDir *d = xdir_open(full);
    if (d) {
        XDirEnt e;
        while (xdir_next(d, &e) > 0) {
            const char *nm = e.name;
            if (!nm || !nm[0]) continue;
            if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
            char *child = fs_path_join(full, nm);
            if (!child) { ok = 0; continue; }
            if (e.is_link) {
                /* 枚举时就看到是重解析点：当叶子处理，只摘链接本身、绝不递归进去。
                 * 这是对"检查-使用分离"窗口的最小收口（真正的句柄相对枚举代价更大）。 */
                int okc = xunlink(child);
                if (!okc && e.is_dir) okc = xrmdir(child);
                if (okc) { if (files) (*files)++; if (bytes) *bytes += e.size; }
                else ok = 0;
                free(child);
                continue;
            }
            ok &= purge_walk(child, files, bytes, depth + 1);
            free(child);
        }
        xdir_close(d);
    } else {
        ok = 0;   /* 目录打不开：别当它空了 */
    }
    if (ok) ok = xrmdir(full);
    return ok;
}

int ds_purge_ex(const char *path_utf8, uint64_t *files, uint64_t *bytes, char *msg, size_t msgsz)
{
    if (files) *files = 0;
    if (bytes) *bytes = 0;
    set_msg(msg, msgsz, "");
    if (!path_utf8 || !path_utf8[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }
    char *full = xpath_abs(path_utf8);
    if (!full) { set_msg(msg, msgsz, "路径写法不合法。"); return DS_TRASH_BADPATH; }
    /* 去尾分隔符（"D:\x\" → "D:\x"；根本身下面的检查会拒） */
    size_t fl = strlen(full);
    while (fl > 1 && (full[fl - 1] == '\\' || full[fl - 1] == '/')) {
        if (fl == 3 && full[1] == ':') break;   /* Windows 盘根保留 "D:\" 形状给下面拒 */
        full[--fl] = 0;
    }
#ifdef _WIN32
    if (fl < 4 || (fl == 3 && full[1] == ':')) {   /* 盘根：永久删除更不许碰 */
        free(full);
        set_msg(msg, msgsz, "不能永久删除整个盘符。");
        return DS_TRASH_BADPATH;
    }
#else
    if (strcmp(full, "/") == 0) {                  /* 整个根：同样不许碰 */
        free(full);
        set_msg(msg, msgsz, "不能永久删除整个根目录。");
        return DS_TRASH_BADPATH;
    }
#endif

    uint64_t f = 0, b = 0;
    int ok = purge_walk(full, &f, &b, 0);
    free(full);
    if (files) *files = f;
    if (bytes) *bytes = b;
    if (ok) return DS_TRASH_OK;
    if (f == 0) {
        set_msg(msg, msgsz, "一个都没删掉：里面的东西正被程序占用着。关掉相关程序后再试。");
        return DS_TRASH_BUSY;
    }
    char t[220];
    snprintf(t, sizeof t, "删掉了 %llu 个文件（约 %llu MB），但有一部分正被程序占用、没能删掉。",
             (unsigned long long)f, (unsigned long long)(b / 1048576));
    set_msg(msg, msgsz, t);
    return DS_TRASH_PARTIAL;
}

int purge_housekeeping_delete(const char *path_utf8)
{
    if (!path_utf8 || !path_utf8[0]) return 1;
    if (!xstat(path_utf8, NULL, NULL, NULL)) return 1;   /* 本来就不在 */
    return xunlink(path_utf8);
}

int purge_housekeeping_rmdir(const char *path_utf8)
{
    if (!path_utf8 || !path_utf8[0]) return 1;
    if (!xstat(path_utf8, NULL, NULL, NULL)) return 1;   /* 本来就不在 */
    return xrmdir(path_utf8);                            /* 只移除空目录；非空会失败（无害） */
}

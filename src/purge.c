/* 永久删除（不进回收站、不可恢复）。
 *
 * 这是全工程**唯一**一处物理删除，按用户要求给"绿灯项"开放。
 * 正因为它是唯一一处，闸门全部做死在服务端，不靠前端藏按钮：
 *   ① 只允许对规则判定为**绿灯**的路径动手（判定在 webserver 里做，见 tier_of_path）；
 *   ② 盘根 / 扫描范围之外 / 回收站内部 一律拒绝；
 *   ③ 界面上它是次级红色按钮，写着"不可恢复"，并且还要再点一次确认。
 *
 * 实现上就是"自己递归删"：先清只读再删，删目录要等子项都删完。
 * 删除动作只经由 plat_unlink / plat_rmdir 两个平台原语，所以"哪里能物理删"这件事
 * 在三个平台上都只有这一个文件能碰到（验收里有一条断言专门盯这个不变量）。
 */
#include "purge.h"
#include "plat.h"
#include "pathutil.h"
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
    int is_dir = 0;
    if (!plat_stat(full, &sz, &is_dir, NULL)) return 1;   /* 已经不在了，也算干净 */
    plat_clear_readonly(full);
    if (!is_dir) {
        int ok = plat_unlink(full);
        if (ok) { if (files) (*files)++; if (bytes) *bytes += sz; }
        return ok;
    }
    PlatDir *d = plat_dir_open(full);
    int ok = 1;
    if (d) {
        PlatEntry e;
        while (plat_dir_next(d, &e)) {
            char *child = path_join(full, e.name);
            if (child) {
                ok &= purge_walk(child, files, bytes, depth + 1);
                free(child);
            } else {
                ok = 0;
            }
            free(e.name);
        }
        plat_dir_close(d);
    }
    if (ok) ok = plat_rmdir(full);
    return ok;
}

int ds_purge_ex(const char *path_utf8, uint64_t *files, uint64_t *bytes, char *msg, size_t msgsz)
{
    if (files) *files = 0;
    if (bytes) *bytes = 0;
    set_msg(msg, msgsz, "");
    if (!path_utf8 || !path_utf8[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }

    char *full = plat_abs_path(path_utf8);
    if (!full) { set_msg(msg, msgsz, "路径写法不合法。"); return DS_TRASH_BADPATH; }
    if (plat_path_is_root(full)) {   /* 盘根：永久删除更不许碰 */
        free(full);
        set_msg(msg, msgsz, "不能永久删除整个盘（或根目录）。");
        return DS_TRASH_BADPATH;
    }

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
    char t[240];
    snprintf(t, sizeof t, "删掉了 %llu 个文件（约 %llu MB），但有一部分正被程序占用、没能删掉。",
             (unsigned long long)f, (unsigned long long)(b / 1048576));
    set_msg(msg, msgsz, t);
    return DS_TRASH_PARTIAL;
}

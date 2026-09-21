/* POSIX 的"选择文件夹"窗口。
 *
 * 为什么必须在服务端做：浏览器出于安全**拿不到本机绝对路径**，而这个程序的界面是网页、
 * 本体是本机进程——所以由本体弹窗、把结果回传给页面。这条理由三平台完全一样。
 *
 * 实现上走系统自带的对话框程序，不链接任何 GUI 工具包：
 *   macOS → osascript 调 Finder 的 choose folder（就是"访达"里那个选择窗口）
 *   Linux → zenity（GNOME/多数发行版自带），退而求其次 kdialog（KDE）
 * 一个都没有时不报错崩溃，而是返回 -1 并给出人话，让用户改用手填路径。
 *
 * 与 Windows 侧一样，弹窗本身会阻塞，所以调用方（webserver 的 pick_thread）把它放在后台线程上。
 */
#include "plat.h"

#if !DS_OS_WINDOWS

#include "pathutil.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>
#include <limits.h>

#define PICK_TITLE "选一个要扫描的文件夹"

/* 单引号包裹 + 转义内部单引号：预选路径里带空格/引号也不会变成命令注入 */
static void shell_quote(const char *s, char *out, size_t outsz)
{
    size_t at = 0;
    if (at + 1 < outsz) out[at++] = '\'';
    for (; *s && at + 6 < outsz; s++) {
        if (*s == '\'') { memcpy(out + at, "'\\''", 4); at += 4; }
        else out[at++] = *s;
    }
    if (at + 1 < outsz) out[at++] = '\'';
    out[at] = 0;
}

int plat_pick_dir(const char *start_utf8, char **out_utf8, char *msg, size_t msgsz)
{
    if (out_utf8) *out_utf8 = NULL;
    if (msg && msgsz) msg[0] = 0;

    /* 预选位置：绝对化 + 尾部分隔符（zenity 用 --filename=dir/ 表示"进这个目录"） */
    char *start = start_utf8 && start_utf8[0] ? plat_abs_path(start_utf8) : NULL;
    char quoted[PATH_MAX * 2];
    shell_quote(start ? start : "", quoted, sizeof quoted);

    char cmd[PATH_MAX * 4 + 512];
#if DS_OS_MACOS
    snprintf(cmd, sizeof cmd,
             "osascript -e 'try' -e 'POSIX path of (choose folder with prompt \"%s\""
             " default location POSIX file \"%s\")' -e 'on error' -e 'return \"\"' -e 'end try' 2>/dev/null",
             PICK_TITLE, start ? start : "/");
#else
    /* 依次尝试 zenity / kdialog；都没有就退 127，由下面统一说人话 */
    snprintf(cmd, sizeof cmd,
             "if command -v zenity >/dev/null 2>&1; then "
             "  zenity --file-selection --directory --title='%s' --ok-label='就扫这个' --filename=%s 2>/dev/null; "
             "elif command -v kdialog >/dev/null 2>&1; then "
             "  kdialog --getexistingdirectory %s --title '%s' 2>/dev/null; "
             "else exit 127; fi",
             PICK_TITLE, quoted, quoted, PICK_TITLE);
#endif
    free(start);

    FILE *p = popen(cmd, "r");
    if (!p) {
        if (msg && msgsz) snprintf(msg, msgsz, "起不了选择窗口，请直接在输入框里手填路径。");
        return -1;
    }
    char buf[PATH_MAX * 2];
    size_t got = 0;
    if (fgets(buf, sizeof buf, p)) got = strlen(buf);
    int st = pclose(p);

    while (got > 0 && (buf[got - 1] == '\n' || buf[got - 1] == '\r')) buf[--got] = 0;
    if (got == 0) {
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        if (code == 127) {
            if (msg && msgsz)
                snprintf(msg, msgsz,
                         "系统里没找到可用的文件夹选择窗口（zenity / kdialog 都没有）。"
                         "请直接在输入框里手填路径——一样能用。");
            return -1;
        }
        return 0;   /* 用户取消：不是错误，也别多说话 */
    }

    char *abs = plat_abs_path(buf);
    if (!abs) {
        if (msg && msgsz) snprintf(msg, msgsz, "选中的位置解析不了，换一个再试。");
        return -1;
    }
    uint64_t sz = 0;
    int is_dir = 0;
    if (!plat_stat(abs, &sz, &is_dir, NULL) || !is_dir) {
        free(abs);
        if (msg && msgsz) snprintf(msg, msgsz, "选中的位置不是本机磁盘上的文件夹，换一个再试。");
        return -1;
    }
    if (out_utf8) *out_utf8 = abs;
    else free(abs);
    return 1;
}

#endif /* !DS_OS_WINDOWS */

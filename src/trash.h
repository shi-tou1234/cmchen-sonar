/* 回收站删除的唯一入口：全工程只有这里碰"移进回收站"的删除语义。
 * Windows=IFileOperation（trash.c）；macOS=~/.Trash；Linux=XDG Trash（trash_posix.c）。
 * 三平台都遵守同一条红线：绝不退化成永久删除。 */
#ifndef TRASH_H
#define TRASH_H

#include <stddef.h>
#include <stdint.h>

/* 删不掉的原因分类——网页据此给不同的话术与后续动作（gone 不算失败，是"这条已经不用删了"） */
typedef enum {
    DS_TRASH_OK = 0,        /* 已进回收站 */
    DS_TRASH_GONE = 1,      /* 路径已经不在了 */
    DS_TRASH_BADPATH = 2,   /* 空路径 / 盘根(根) / 非法写法 */
    DS_TRASH_TOOLONG = 3,   /* 超过 shell 接口能处理的长路径 */
    DS_TRASH_BUSY = 4,      /* 被占用 / 只读 / 无权限 */
    DS_TRASH_NORECYCLE = 5, /* 该卷没有可用的回收站（U盘/网络盘/被策略关掉） */
    DS_TRASH_FAIL = 6,      /* 其它 shell 失败 */
    DS_TRASH_PARTIAL = 7    /* shell 报成功但东西还在（里面有文件被占用，只删掉一部分） */
} DsTrashCode;

/* 删除主入口：返回 DsTrashCode；msg 收人话说明（可为 NULL） */
int ds_trash_ex(const char *path_utf8, char *msg, size_t msgsz);

/* 只要成败的简写（0=成功，非 0 见上面枚举） */
int ds_trash_path(const char *path_utf8);

/* "只清掉里面没被占用的文件"。
 * 为什么需要它：系统 Temp 这类目录整体删不掉——它总有几个文件被浏览器/编辑器占着，
 * 于是系统接口直接放弃、一个都不删。可里面绝大多数文件其实早就没人用了。
 * 做法：递归挑出最大的若干文件，逐个试；删不掉的（被占用）跳过，不影响其它的。
 * 全部动作仍然只进回收站。返回 0 表示跑完（不等于全删成功，看统计）。 */
int ds_trash_idle(const char *dir_utf8, uint64_t *moved, uint64_t *bytes,
                  uint64_t *skipped, char *msg, size_t msgsz);

/* 枚举 → 机器可读代号（写进 JSON 给前端分流用）。
 * 放头文件做 static inline：两张平台实现表共享同一份映射，谁也不用复制粘贴。 */
static inline const char *ds_trash_code_name(int code)
{
    switch (code) {
        case DS_TRASH_OK: return "ok";
        case DS_TRASH_GONE: return "gone";
        case DS_TRASH_BADPATH: return "badpath";
        case DS_TRASH_TOOLONG: return "toolong";
        case DS_TRASH_BUSY: return "busy";
        case DS_TRASH_NORECYCLE: return "norecycle";
        case DS_TRASH_PARTIAL: return "partial";
        default: return "fail";
    }
}

/* 查"到底是谁占着这个路径"（Windows=Restart Manager，只读查询、绝不结束任何进程）。
 * 找到的进程名写进 out（'\n' 分隔，最多 3 个，同名去重）；返回写了几个。
 * 查不到、系统没这个组件、或压根没被占用 → 返回 0（调用方照旧说"被别的程序占用"）。
 * POSIX 无对应物：unlink 不怕文件被打开着，busy 场景天然罕见，实现恒返回 0。 */
int ds_trash_holders(const char *path_utf8, char *out, size_t outsz);

#endif

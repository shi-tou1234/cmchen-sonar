/* 回收站删除的唯一入口：全工程只有这里碰删除语义，且永远 FOF_ALLOWUNDO。 */
#ifndef TRASH_H
#define TRASH_H

#include <stddef.h>

/* 删不掉的原因分类——网页据此给不同的话术与后续动作（gone 不算失败，是"这条已经不用删了"） */
typedef enum {
    DS_TRASH_OK = 0,        /* 已进回收站 */
    DS_TRASH_GONE = 1,      /* 路径已经不在了 */
    DS_TRASH_BADPATH = 2,   /* 空路径 / 盘根 / 非法写法 */
    DS_TRASH_TOOLONG = 3,   /* 超过 shell 接口能处理的长路径 */
    DS_TRASH_BUSY = 4,      /* 被占用 / 无权限 */
    DS_TRASH_NORECYCLE = 5, /* 该卷没有可用的回收站（U盘/网络盘/被策略关掉） */
    DS_TRASH_FAIL = 6,      /* 其它 shell 失败 */
    DS_TRASH_PARTIAL = 7    /* shell 报成功但东西还在（里面有文件被占用，只删掉一部分） */
} DsTrashCode;

/* 删除主入口：返回 DsTrashCode；msg 收人话说明（可为 NULL） */
int ds_trash_ex(const char *path_utf8, char *msg, size_t msgsz);

/* 只要成败的简写（0=成功，非 0 见上面枚举） */
int ds_trash_path(const char *path_utf8);

/* 枚举 → 机器可读代号（写进 JSON 给前端分流用） */
const char *ds_trash_code_name(int code);

#endif

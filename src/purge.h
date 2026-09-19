/* 永久删除（不进回收站、不可恢复）——全工程唯一的物理删除，只在绿灯项上开放。
 * 服务端的白名单与范围校验在 webserver.c；这里只管"把给定路径彻底删掉"。 */
#ifndef PURGE_H
#define PURGE_H

#include <stddef.h>
#include <stdint.h>
#include "trash.h"   /* 复用 DsTrashCode 这套返回码，前端好统一处理 */

/* 彻底删除 path。files/bytes 回填实际删掉的量与大小（可为 NULL）。
 * 返回 DS_TRASH_OK / DS_TRASH_BADPATH / DS_TRASH_GONE / DS_TRASH_BUSY / DS_TRASH_PARTIAL。 */
int ds_purge_ex(const char *path_utf8, uint64_t *files, uint64_t *bytes, char *msg, size_t msgsz);

#endif

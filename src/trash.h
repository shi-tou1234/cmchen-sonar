/* 回收站删除的唯一入口：全工程只有这里碰删除语义，且永远 FOF_ALLOWUNDO。
 * 返回值：0=成功；-1=路径不存在；-2=shell 操作失败。 */
#ifndef TRASH_H
#define TRASH_H

int ds_trash_path(const char *path_utf8);

#endif

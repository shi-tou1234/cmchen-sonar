/* 快照：自定义二进制（magic+version+节点+名字池+CRC32 尾）与两快照 diff。 */
#ifndef SNAP_H
#define SNAP_H

#include "scan.h"

/* 错误码 */
enum { SNAP_OK = 0, SNAP_IO = 1, SNAP_FORMAT = 2, SNAP_CRC = 3 };

int snap_save(const Scanner *s, const char *path_utf8);
/* 返回重建的 Scanner（done 态，可直接用全部只读接口）；err 给错误码；root_abspath 从文件里来 */
Scanner *snap_load(const char *path_utf8, int *err);
/* a→b 的 diff 报告 JSON：added/removed 带 size，changed 带 delta（含根 ""），路径升序 */
int snap_diff_json(const Scanner *a, const Scanner *b, const char *path_utf8);
/* 直接对两个快照文件做 diff（GUI/CLI 便捷入口）；读失败返回 SNAP_CRC/SNAP_FORMAT */
int snap_diff_files(const char *a_path_utf8, const char *b_path_utf8, const char *out_json_utf8);

#endif

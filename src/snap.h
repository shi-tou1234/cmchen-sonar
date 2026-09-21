/* 快照：自定义二进制（magic+version+节点+名字池+CRC32 尾）与两快照 diff。 */
#ifndef SNAP_H
#define SNAP_H

#include <stdint.h>   /* uint64_t：本头文件直接用它，不靠 scan.h 传递 */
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

/* 一次"变化"：path 是相对根的路径（根是 ""）；size 是新大小，prev 是旧大小。
 * added 的 prev=0、removed 的 size=0。数组与里面的 path 都要调用方 free。 */
typedef struct { char *path; uint64_t size; uint64_t prev; } SnapChange;

/* 内存版 diff（网页接口要现场用，不落盘）：和 snap_diff_json 同一套逻辑。
 * 三张表都按路径升序；条数分别写在 na、nc、nr 里（指针可传 NULL 表示不关心）。返回 SNAP_OK。 */
int snap_compare(const Scanner *a, const Scanner *b,
                 SnapChange **added, int *na,
                 SnapChange **changed, int *nc,
                 SnapChange **removed, int *nr);

#endif

/* 重复文件查找：大小分桶 → xxh64 头尾 4KB 抽样 → 同桶全量 xxh64；
 * 桶中剩 1 立即终止；硬链接(同卷号+文件索引)去重；0 字节文件忽略。 */
#ifndef DEDUP_H
#define DEDUP_H

#include "scan.h"

typedef struct { uint64_t size; uint64_t hash; int *members; int n; } DupGroup;
/* hash = 全量 xxh64（组内成员一致）；跨 Scanner 合并组时按 (size,hash) 精确配对，防同大小异内容假并 */

/* 运行扫描；返回组数（malloc 数组，dup_free 释放）。out 可为 NULL 只计数。 */
int dup_run(const Scanner *s, DupGroup **out);
/* 可选的停止钩子：传一个 stop 标志指针（不传/传 NULL = 关掉）。置位后流水线在
 * 阶段间、桶间与逐文件读取循环里尽快收手，把已积累的组整批放弃、回 0 组——
 * 半途中断可能产生残缺哈希，所以"取消=全部作废"，绝不把可疑组交出去。
 * 扫描服务把 &stop_req 挂上来，页面点「停止扫描」就能打断最慢的去重阶段。
 * 类型是 int32_t（不是 long）：LP64 上 long 是 8 字节，跨平台原子宽度必须钉死。 */
void dup_set_cancel(volatile int32_t *flag);
void dup_free(DupGroup *groups, int n);
/* 导出 JSON 报告（组按 size 降序、同 size 首路径升序；成员路径升序） */
int dup_report_json(const Scanner *s, const DupGroup *groups, int n, const char *path_utf8);

#endif

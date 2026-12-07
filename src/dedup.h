/* 重复文件查找：大小分桶 → xxh64 头尾 4KB 抽样 → 同桶全量 xxh64；
 * 桶中剩 1 立即终止；硬链接(同卷号+文件索引)去重；0 字节文件忽略。 */
#ifndef DEDUP_H
#define DEDUP_H

#include "scan.h"

typedef struct { uint64_t size; uint64_t hash; int *members; int n; } DupGroup;
/* hash = 文件内容的**全量 xxh64 原值**（不再与大小混合）；组身份是 (size,hash) 两个
 * 独立字段的成对相等——跨 Scanner 合并组时同样按这一对精确配对，防同大小异内容假并。 */

/* 运行扫描；返回组数（malloc 数组，dup_free 释放）。out 可为 NULL 只计数。 */
int dup_run(const Scanner *s, DupGroup **out);

/* 全盘两幕并行去重（webserver 用；单盘调用点走上面的 dup_run 包装）：
 * 候选表一次算齐 → 初筛并行抽样 → 抽样分组 → 校验并行全量 hash → 分组。
 * out_groups/out_counts 各自 malloc、每盘一份，所有权交回调用方（逐盘 dup_free）。
 * 返回 1=完成；0=被停止/异常（结果已作废，两者都无需释放）。 */
int dup_run_all(const Scanner *const *ss, int n, DupGroup ***out_groups, int **out_counts);

/* 整体进度（初筛/校验各自的精确文件计数，整机口径；stage: 0=无 1=初筛 2=校验）。
 * 写=工作线程原子加、读=HTTP 线程原子读；界面据此画"不是按每块盘"的进度。 */
void dup_progress_get(uint32_t *c1_done, uint32_t *c1_total,
                      uint32_t *c2_done, uint32_t *c2_total, int *stage);

/* 可选的停止钩子：传一个 stop 标志指针（不传/传 NULL = 关掉）。置位后流水线在
 * 阶段间、桶间与逐文件读取循环里尽快收手，把已积累的组整批放弃、回 0 组——
 * 半途中断可能产生残缺哈希，所以"取消=全部作废"，绝不把可疑组交出去。
 * 扫描服务把 &stop_req 挂上来，页面点「停止扫描」就能打断最慢的去重阶段。
 * 类型是 int32_t（不是 long）：LP64 上 long 是 8 字节，跨平台原子宽度必须钉死。 */
void dup_set_cancel(volatile int32_t *flag);
/* 云占位符/离线/虚拟/重解析点的跳过计数（见 xfile_is_offline）：服务端每轮扫描开始清零、
 * 去重累计；/api/status 与报告各带一份 dup_offline，如实告诉用户"这些没参与比对"。 */
/* 可选的进度钩子：每打开一个候选文件回报它的相对路径（'' 已统一成 '/'）。
 * 去重阶段字节计数是冻结的、界面文件流也拿不到新条目——界面会一直停在扫描段最后
 * 那个文件名上，看起来像卡死。服务端挂上它，把"正在比对谁"喂给同一套文件流动画。
 * 回调在工作线程里调（界面侧自己加锁），频率=每候选文件一次；不挂则完全不产生开销。 */
void dup_set_progress(void (*cb)(const char *name, void *ctx), void *ctx);
void dup_reset_offline(void);
/* 跨运行结果缓存的用户开关（扫描前由界面勾选决定；DS_DUP_CACHE=1/0 可强制覆盖）。
 * 见 dedup.c 的 dup_cache_enabled：缓存把匿名指纹（识别键+大小+时间+哈希，无路径无名）
 * 留在盘上跨运行复用——默认不勾不留。 */
void dup_cache_set(int on);
int  dup_offline_count(void);   /* 跨线程读：计数用原子存取维护 */
void dup_free(DupGroup *groups, int n);
/* 导出 JSON 报告（组按 size 降序、同 size 首路径升序；成员路径升序） */
int dup_report_json(const Scanner *s, const DupGroup *groups, int n, const char *path_utf8);

#endif

/* 三级清理规则表：路径模式(小写子串) → 绿/黄/红 + 说明 + 归属统计。
 * 口径（学 storage-analyzer）：只有"存在删除决策"的目录进灯；文件按最近的匹配祖先归灯。 */
#ifndef RULES_H
#define RULES_H

#include "scan.h"
#include <stdint.h>

typedef enum { TIER_NONE = 0, TIER_GREEN, TIER_YELLOW, TIER_RED } Tier;

/* 文件 relpath（UTF-8，'/' 风格）→ 级别；规则表有序，同级别取更深匹配 */
Tier rules_tier_for_path(const char *relpath_utf8);

typedef struct { uint64_t green, yellow, red, other; } TierTotals;
TierTotals rules_scan_totals(const Scanner *s);
const char *rules_tier_name(Tier t);
/* 命中该文件归属的规则描述（无匹配返回 ""，静态串） */
const char *rules_desc_for_path(const char *relpath_utf8);

#endif

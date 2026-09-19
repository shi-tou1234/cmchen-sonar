/* 三级清理规则表：路径模式(小写子串) → 绿/黄/红 + 说明 + 归属统计。
 * 口径（学 storage-analyzer）：只有"存在删除决策"的目录进灯；文件按最近的匹配祖先归灯。 */
#ifndef RULES_H
#define RULES_H

#include "scan.h"
#include <stdint.h>

typedef enum { TIER_NONE = 0, TIER_GREEN, TIER_YELLOW, TIER_RED } Tier;

/* 文件 relpath（UTF-8，'/' 风格）→ 级别；规则表有序，同级别取更深匹配 */
Tier rules_tier_for_path(const char *relpath_utf8);

/* 深度优先匹配变体：同时给出模式命中结束位置（组卡片的聚合锚点）与规则序号 */
Tier rules_match(const char *relpath_utf8, int *match_end_out, int *rule_out);

/* 小白四段人话（对应规则序号，静态串，不用释放） */
typedef struct {
    const char *label;        /* 卡片标题 */
    const char *what;         /* 这是什么 */
    const char *can_delete;   /* 能不能删 */
    const char *consequence;  /* 删了会怎样 */
    const char *how;          /* 怎么删 */
} RuleCopy;
void rules_copy(int rule, RuleCopy *out);

typedef struct { uint64_t green, yellow, red, other; } TierTotals;
TierTotals rules_scan_totals(const Scanner *s);
const char *rules_tier_name(Tier t);
/* 命中该文件归属的规则描述（无匹配返回 ""，静态串） */
const char *rules_desc_for_path(const char *relpath_utf8);

#endif

/* 三级清理规则表：路径段模式 → 绿/黄/红 + 说明 + 归属统计。
 * 口径（学 storage-analyzer）：只有"存在删除决策"的目录进灯；文件按最近的匹配祖先归灯。 */
#ifndef RULES_H
#define RULES_H

#include "scan.h"
#include <stdint.h>

enum { RULE_PATH_LIMIT = 1024 };
typedef enum { TIER_NONE = 0, TIER_GREEN, TIER_YELLOW, TIER_RED } Tier;

/* 文件 relpath（UTF-8，'/' 风格）→ 级别；命中裁决 = (档位优先级, 深度) 字典序：
 * 红 > 黄 > 绿（高档位优先——绿灯是唯一开放永久删除的档，不许被更深的低档命中提级），
 * 同档位内取更深匹配。 */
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

/* 永久删除的绿灯第二道闸（P1-5 收敛）：绿灯是唯一开放"不可恢复删除"的档。
 * rule = rules_match 给出的规则序号；rel_utf8 = 命中节点的相对路径（大小写随意）。
 * 结构性模式（含 '/'、'\\' 或 '*'，如 chrome 缓存目录等星号段模式、.cache/）自带多段
 * 锚点 → 放行；裸段名（temp / npm-cache / pip-cache——用户自己的工作目录也可能叫
 * 这些名字）必须再对得出"系统级缓存/临时位置"的出身特征才放行。
 * 只影响 /api/purge 的服务端闸门；回收站删除不受影响（可还原）。1=放行 */
int rules_purge_green_ok(int rule, const char *rel_utf8);

typedef struct { uint64_t green, yellow, red, other; } TierTotals;
TierTotals rules_scan_totals(const Scanner *s);
const char *rules_tier_name(Tier t);

#endif

#include "rules.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

typedef struct { const char *pat; Tier tier; const char *desc; } Rule;

/* 真实模式在前，fixture 样本目录模式（green/… 等目录名本身就是通用词）复用同一判据 */
static const Rule RULES[] = {
    { "temp",        TIER_GREEN,  "临时文件，可再生" },
    { "npm-cache",   TIER_GREEN,  "npm 下载缓存，可再生" },
    { "pip/cache",   TIER_GREEN,  "pip 下载缓存，可再生" },
    { "pip-cache",   TIER_GREEN,  "pip 下载缓存，可再生" },
    { "pip\\cache",  TIER_GREEN,  "pip 下载缓存，可再生" },
    { "nuget/packages/", TIER_GREEN, "NuGet 包缓存，可再生" },
    { "google/chrome",   TIER_GREEN, "浏览器缓存" },
    { "mozilla",         TIER_GREEN, "浏览器缓存" },
    { "node_modules", TIER_YELLOW, "依赖目录，删了要重装才回来" },
    { "downloads",    TIER_YELLOW, "下载内容，自行确认后再清" },
    { "documents",    TIER_YELLOW, "个人文档" },
    { "pictures",     TIER_YELLOW, "个人图片" },
    { "appdata_huge", TIER_RED,    "疑似应用数据主体，不建议手动删" },
    { "program files", TIER_RED,    "应用本体，走自带卸载器" },
    { "programdata",  TIER_RED,    "应用公共数据，不建议手删" },
    { NULL, TIER_NONE, NULL }
};

const char *rules_tier_name(Tier t)
{
    switch (t) { case TIER_GREEN: return "green"; case TIER_YELLOW: return "yellow"; case TIER_RED: return "red"; default: return "none"; }
}

Tier rules_tier_for_path(const char *rel)
{
    /* 取"最深"匹配：规则命中位置最靠后的优先（位置按 pat 在路径中最后出现点比较） */
    Tier best = TIER_NONE;
    size_t best_pos = 0;
    size_t plen = strlen(rel);
    char low[1024];
    size_t n = plen < sizeof(low) - 1 ? plen : sizeof(low) - 1;
    for (size_t i = 0; i < n; i++) low[i] = (char)tolower((unsigned char)rel[i]);
    low[n] = 0;
    for (int i = 0; RULES[i].pat; i++) {
        const char *p = NULL;
        size_t l = strlen(RULES[i].pat);
        for (size_t j = 0; j + l <= n; j++) {
            if (strncmp(low + j, RULES[i].pat, l) == 0) p = low + j;
        }
        if (p) {
            size_t pos = (size_t)((const char *)p - low);
            if (pos + l > best_pos) { best_pos = pos + l; best = RULES[i].tier; }
        }
    }
    return best;
}

const char *rules_desc_for_path(const char *rel)
{
    Tier want = rules_tier_for_path(rel);
    if (want == TIER_NONE) return "";
    static char nonebuf[] = "";
    char low[1024];
    size_t n = strlen(rel); if (n > sizeof(low) - 1) n = sizeof(low) - 1;
    for (size_t i = 0; i < n; i++) low[i] = (char)tolower((unsigned char)rel[i]);
    low[n] = 0;
    const char *bestdesc = nonebuf; size_t best_end = 0;
    for (int i = 0; RULES[i].pat; i++) {
        if (RULES[i].tier != want) continue;
        size_t l = strlen(RULES[i].pat);
        const char *p = NULL;
        for (size_t j = 0; j + l <= n; j++) if (strncmp(low + j, RULES[i].pat, l) == 0) p = low + j;
        if (p && (size_t)(p - low) + l > best_end) { best_end = (size_t)(p - low) + l; bestdesc = RULES[i].desc; }
    }
    return bestdesc;
}

TierTotals rules_scan_totals(const Scanner *s)
{
    TierTotals t = { 0, 0, 0, 0 };
    int N = scan_node_count(s), root = scan_root(s);
    for (int i = 0; i < N; i++) {
        const Node *nd = scan_node(s, i);
        if (!nd || i == root || nd->is_dir || nd->is_trunc) continue;
        char *rel = scan_rel_path(s, i);
        if (!rel) continue;
        switch (rules_tier_for_path(rel)) {
            case TIER_GREEN: t.green += nd->self; break;
            case TIER_YELLOW: t.yellow += nd->self; break;
            case TIER_RED: t.red += nd->self; break;
            default: t.other += nd->self;
        }
        free(rel);
    }
    return t;
}

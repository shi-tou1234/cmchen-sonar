#include "rules.h"
#include "xplat.h"      /* xatomic_*：g_pat_ready 的发布/订阅必须带内存序（P1-7） */
#include "strblob.h"
#include "strmask.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

/* 规则表：模式(小写子串) → 三级 + 一句 desc（兼容旧口径）+ 小白四段人话。
 * 四段口径（学 storage-analyzer，面向小白）：
 *   what        这是什么（一句大白话+比喻）
 *   can_delete  能不能删（🟢放心删/🟡先看再删/🔴别手动删）
 *   consequence 删了会怎样（丢不丢数据/会不会自己长回来）
 *   how         怎么删（对应页面按钮或正规途径） */
typedef struct {
    const unsigned char *pat; unsigned short plen; Tier tier; const char *desc;
    const char *label;
    const char *what, *can_delete, *consequence, *how;
} Rule;

/* 回收站识别按平台：已在回收站里的东西不该再被"建议删除"（理由见下方注释）。 */
static int rules_in_trash(const char *rel);

#ifdef _WIN32

/* 真实模式在前，fixture 样本目录模式（green/… 等目录名本身就是通用词）复用同一判据 */
static const Rule RULES[] = {
    { RULE_PAT(temp), TIER_GREEN, "临时文件，可再生", "临时文件",
      "软件和 Windows 运行时留下的临时文件，用完就没用了，像做完手工剩下的碎纸屑。",
      "可以放心删，是三级里最安全的一档。",
      "删了不影响软件运行；个别正在用的临时文件删不掉会自动跳过，下次再清即可。",
      "在下面「具体位置」里挑要清的一处，点「移到回收站」；后悔了可以去回收站还原。" },
    { RULE_PAT(npm_cache), TIER_GREEN, "npm 下载缓存，可再生", "npm 下载缓存",
      "Node.js 安装依赖时下载的安装包备份，留着只是为了下次装得快一点。",
      "可以放心删。",
      "不丢任何项目代码；下次安装依赖会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(pip_cache), TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(pip_cache_dash), TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(pip_cache_win), TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(nuget_packages), TIER_GREEN, "NuGet 包缓存，可再生", "NuGet 包缓存",
      ".NET 开发工具 NuGet 下载的组件包备份。",
      "可以放心删。",
      "不影响已写好的程序；下次编译需要时会重新联网下载。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(chrome_cache), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Chrome 缓存目录",
      "Chrome 的网页图片、脚本缓存目录（只精确匹配 Cache 这一个子目录）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态都在别的位置，不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(chrome_code_cache), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Chrome 代码缓存目录",
      "Chrome 存编译后脚本的缓存目录（Code Cache，可再生）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(chrome_gpucache), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Chrome GPU 缓存目录",
      "Chrome 存图形资源副本的缓存目录（GPUCache，可再生）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(ff_cache2), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Firefox 缓存目录",
      "Firefox 的网页缓存目录（cache2；只匹配这一个子目录）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态在资料根的其他位置，不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(node_modules), TIER_YELLOW, "依赖目录，删了要重装才回来", "项目依赖包（node_modules）",
      "编程项目的「零件库」，项目代码要靠它才能跑起来。",
      "看情况删：先想想这个项目以后还用不用。",
      "删了项目文件不会坏，但要再运行就得重新联网安装（npm install），第一次会慢。",
      "确定不用了再点「移到回收站」；还在用的项目别删。" },
    { RULE_PAT(downloads), TIER_YELLOW, "下载内容，自行确认后再清", "下载文件夹",
      "你从网上下载的东西：安装包、压缩包、文档，什么都可能有。",
      "先自己看一眼再决定，机器替你判断不了。",
      "删了的文件不会自己长回来；安装包删了能重新下载，自己的文件删了就真没了。",
      "点「打开位置」去文件夹里翻一遍，想清楚再删。" },
    { RULE_PAT(documents), TIER_YELLOW, "个人文档", "个人文档",
      "你自己写的文档、表格这类个人文件。",
      "别让工具自动删，这是你的个人数据。",
      "删了就是真没了，除非另有备份。",
      "点「打开位置」自己整理；重要的先备份再动手。" },
    { RULE_PAT(pictures), TIER_YELLOW, "个人图片", "个人图片",
      "你保存的照片、截图、图片素材。",
      "别让工具自动删，这是你的个人数据。",
      "删了就是真没了，除非另有备份。",
      "点「打开位置」自己整理；重要的先备份再动手。" },
    { RULE_PAT(appdata_huge), TIER_RED, "疑似应用数据主体，不建议手动删", "应用数据主体",
      "某个软件存放聊天记录、账号信息、配置的地方（AppData）。",
      "不建议手动删。",
      "手动删可能丢聊天记录、要重新登录，甚至软件打不开。",
      "想省空间，去软件自己的「设置→存储/清理」里清，或正规卸载重装该软件。" },
    { RULE_PAT(program_files), TIER_RED, "应用本体，走自带卸载器", "安装的软件本体",
      "正常安装的软件的程序文件。",
      "别在文件夹里手动删。",
      "直接删文件夹会留下卸载残留、注册表垃圾，软件还可能卸不干净。",
      "要卸载用系统「设置→应用→安装的应用」里对应的「卸载」按钮。" },
    { RULE_PAT(programdata), TIER_RED, "应用公共数据，不建议手删", "应用公共数据",
      "多个软件共用的数据目录（ProgramData），常存服务、更新缓存等。",
      "不建议手动删。",
      "可能导致软件或系统服务启动异常。",
      "用软件自带的清理入口，或正规卸载不需要的软件。" },
    { NULL, 0, TIER_NONE, NULL, NULL, NULL, NULL, NULL, NULL }
};

#else /* ---------------------------------------------------------------- */
/* POSIX 规则表：Windows 表的模式全部保留（它们只是普通子串词，POSIX 上无害，
 * 也让 fixture/判卷在三平台命中同一套），再补 POSIX 特有的几条。
 * 口径与 Windows 版一致：真实模式在前、同结尾取更深命中、只有"存在删除决策"的进灯。 */
static const Rule RULES[] = {
    { RULE_PAT(temp), TIER_GREEN, "临时文件，可再生", "临时文件",
      "软件和系统运行时留下的临时文件，用完就没用了，像做完手工剩下的碎纸屑。",
      "可以放心删，是三级里最安全的一档。",
      "删了不影响软件运行；个别正在用的临时文件删不掉会自动跳过，下次再清即可。",
      "在下面「具体位置」里挑要清的一处，点「移到回收站」；后悔了可以去回收站还原。" },
    { RULE_PAT(npm_cache), TIER_GREEN, "npm 下载缓存，可再生", "npm 下载缓存",
      "Node.js 安装依赖时下载的安装包备份，留着只是为了下次装得快一点。",
      "可以放心删。",
      "不丢任何项目代码；下次安装依赖会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(npm_cacache), TIER_GREEN, "npm 下载缓存，可再生", "npm 下载缓存",
      "Node.js 安装依赖时下载的安装包备份（~/.npm/_cacache）。",
      "可以放心删。",
      "不丢任何项目代码；下次安装依赖会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(pip_cache), TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(pip_cache_dash), TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(dot_cache), TIER_GREEN, "用户缓存目录，可再生", "用户缓存（.cache）",
      "各种软件在你家目录里攒下的缓存（图片、网页副本、下载碎片），像鞋柜里的旧鞋盒。",
      "可以放心删。",
      "对应软件下次用到时会自己重建，头一回稍微慢点；配置和账号都不受影响。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(var_cache), TIER_GREEN, "系统包缓存，可再生", "系统包缓存（/var/cache）",
      "系统包管理器（apt/dnf 等）攒下的软件包下载副本。",
      "可以放心删。",
      "已安装的软件不受影响；下次安装同类包要重新下载。",
      "优先用包管理器自带的清理命令（如 apt clean）；也可以在这里点「移到回收站」。" },
    { RULE_PAT(nuget_packages), TIER_GREEN, "NuGet 包缓存，可再生", "NuGet 包缓存",
      ".NET 开发工具 NuGet 下载的组件包备份。",
      "可以放心删。",
      "不影响已写好的程序；下次编译需要时会重新联网下载。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(chrome_cache), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Chrome 缓存目录",
      "Chrome 的网页图片、脚本缓存目录（只精确匹配 Cache 这一个子目录）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态都在别的位置，不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(chrome_code_cache), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Chrome 代码缓存目录",
      "Chrome 存编译后脚本的缓存目录（Code Cache，可再生）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(chrome_gpucache), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Chrome GPU 缓存目录",
      "Chrome 存图形资源副本的缓存目录（GPUCache，可再生）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(ff_cache2), TIER_GREEN, "浏览器缓存（仅缓存子目录）", "Firefox 缓存目录",
      "Firefox 的网页缓存目录（cache2；只匹配这一个子目录）。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "删的只是这一层缓存；书签、密码、登录状态在资料根的其他位置，不在本项范围内。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { RULE_PAT(node_modules), TIER_YELLOW, "依赖目录，删了要重装才回来", "项目依赖包（node_modules）",
      "编程项目的「零件库」，项目代码要靠它才能跑起来。",
      "看情况删：先想想这个项目以后还用不用。",
      "删了项目文件不会坏，但要再运行就得重新联网安装（npm install），第一次会慢。",
      "确定不用了再点「移到回收站」；还在用的项目别删。" },
    { RULE_PAT(downloads), TIER_YELLOW, "下载内容，自行确认后再清", "下载文件夹",
      "你从网上下载的东西：安装包、压缩包、文档，什么都可能有。",
      "先自己看一眼再决定，机器替你判断不了。",
      "删了的文件不会自己长回来；安装包删了能重新下载，自己的文件删了就真没了。",
      "点「打开位置」去文件夹里翻一遍，想清楚再删。" },
    { RULE_PAT(documents), TIER_YELLOW, "个人文档", "个人文档",
      "你自己写的文档、表格这类个人文件。",
      "别让工具自动删，这是你的个人数据。",
      "删了就是真没了，除非另有备份。",
      "点「打开位置」自己整理；重要的先备份再动手。" },
    { RULE_PAT(pictures), TIER_YELLOW, "个人图片", "个人图片",
      "你保存的照片、截图、图片素材。",
      "别让工具自动删，这是你的个人数据。",
      "删了就是真没了，除非另有备份。",
      "点「打开位置」自己整理；重要的先备份再动手。" },
    { RULE_PAT(appdata_huge), TIER_RED, "疑似应用数据主体，不建议手动删", "应用数据主体",
      "某个软件存放聊天记录、账号信息、配置的地方。",
      "不建议手动删。",
      "手动删可能丢聊天记录、要重新登录，甚至软件打不开。",
      "想省空间，去软件自己的「设置→存储/清理」里清，或正规卸载重装该软件。" },
    { RULE_PAT(program_files), TIER_RED, "应用本体，走自带卸载器", "安装的软件本体",
      "正常安装的软件的程序文件。",
      "别在文件夹里手动删。",
      "直接删文件夹会留下卸载残留，软件还可能卸不干净。",
      "要卸载用系统「卸载应用」入口里对应的「卸载」按钮。" },
    { RULE_PAT(programdata), TIER_RED, "应用公共数据，不建议手删", "应用公共数据",
      "多个软件共用的数据目录，常存服务、更新缓存等。",
      "不建议手动删。",
      "可能导致软件或系统服务启动异常。",
      "用软件自带的清理入口，或正规卸载不需要的软件。" },
    { RULE_PAT(etc_dir), TIER_RED, "系统配置目录，别手动删", "系统配置（/etc 等）",
      "系统与软件的配置文件所在地（Linux 的 /etc 一类）。",
      "别手动删。",
      "删了系统或软件可能起不来、丢配置。",
      "改配置用编辑器动单个文件，永远不要整目录删。" },
    { RULE_PAT(ssh_dir), TIER_RED, "SSH 密钥目录，绝对别删", "SSH 密钥（.ssh）",
      "你登录服务器的钥匙（私钥）和授权名单。",
      "绝对别删。",
      "删了就登不上对应的服务器；泄露了等于家门钥匙丢了。",
      "要作废某个密钥就用 ssh-keygen 正规删除那一把，别动整个目录。" },
    { NULL, 0, TIER_NONE, NULL, NULL, NULL, NULL, NULL, NULL }
};

#endif /* _WIN32 ------------------------------------------------------------ */

/* 规则模式明解码表：掩码只防静态扫盘，匹配需要明文——旧版每路径×每规则现场 ds_unmask
 * 一次（rules_scan_totals 对全量文件节点各跑一遍，百万文件就是千万级解码循环）。
 * 首次匹配前一次性解到这张静态表，之后纯读。解码幂等（逐字节写相同值），HTTP 线程与
 * 扫描线程并发首次进入最坏各解一遍，结果一致。plen 越界的条目解成空串（同旧 continue 口径）。 */
#define NRULES ((int)(sizeof(RULES) / sizeof(RULES[0])))
enum { RULE_BUCKETS = 256 };
typedef struct {
    char text[64];
    int next;
    unsigned len, head_len;
    unsigned wildcard : 1, trailing_slash : 1;
} IndexedRule;

static IndexedRule g_rules[NRULES];
/* 链的 0 表示结束，其余值为规则下标 + 1。另留一桶给首段通配符。 */
static int g_rule_heads[RULE_BUCKETS + 1];
static volatile int32_t g_rule_state;  /* 0 未初始化，1 初始化中，2 已发布 */

static void rules_init(void)
{
    if (xatomic_load32(&g_rule_state) == 2) return;
    if (xatomic_cas32(&g_rule_state, 0, 1) != 0) {
        while (xatomic_load32(&g_rule_state) != 2) xsleep_ms(1);
        return;
    }
    for (int i = 0; RULES[i].pat; i++) {
        IndexedRule *rule = &g_rules[i];
        if (!RULES[i].plen || RULES[i].plen >= sizeof rule->text) continue;
        ds_unmask(RULES[i].pat, RULES[i].plen, rule->text, sizeof rule->text);
        rule->len = RULES[i].plen;
        rule->head_len = (unsigned)strcspn(rule->text, "/");
        rule->wildcard = strchr(rule->text, '*') != NULL;
        rule->trailing_slash = rule->text[rule->len - 1] == '/';
        unsigned bucket = rule->head_len == 1 && rule->text[0] == '*'
                        ? RULE_BUCKETS : (unsigned char)rule->text[0];
        rule->next = g_rule_heads[bucket];
        g_rule_heads[bucket] = i + 1;
    }
    xatomic_store32(&g_rule_state, 2);
}

const char *rules_tier_name(Tier t)
{
    switch (t) { case TIER_GREEN: return "green"; case TIER_YELLOW: return "yellow"; case TIER_RED: return "red"; default: return "none"; }
}

/* 路径是否在回收站里（大小写不敏感子串，模式按平台分）。
 * 为什么必须单独判一次：东西被移进回收站后，物理路径变成
 *   C:\$Recycle.Bin\<SID>\$RXXXXX\...\Temp\xxx\a.tmp（Windows）
 *   ~/.local/share/Trash/files/xxx.tmp 或 ~/.Trash/xxx（POSIX）
 * 路径里**仍然带着原来的 Temp / cache 字样**，于是下一次扫描又把它归进"临时文件"绿灯——
 * 用户看到的就是"我明明删了，重扫它还在"（其实扫到的是回收站里的那一份）。
 * 已经在回收站里的东西不该再被"建议删除"，所以这里直接不归类。 */
static int ci_find(const char *hay, const char *needle_lower)
{
    size_t nl = strlen(needle_lower);
    for (const char *p = hay; *p; p++) {
        size_t k = 0;
        while (k < nl && p[k]) {
            char a = p[k];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (a != needle_lower[k]) break;
            k++;
        }
        if (k == nl) return 1;
    }
    return 0;
}

static int rules_in_trash(const char *rel)
{
#ifdef _WIN32
    const char *p = strchr(rel, '$');
    return p && ci_find(p, "$recycle.bin");
#else
    /* XDG 与 macOS 的家目录回收站（plan 会整体排除它们，这里是第二道保险） */
    return ci_find(rel, ".local/share/trash/") || ci_find(rel, ".trash/");
#endif
}

/* —— 段通配：模式里单独的 "*" 段匹配恰好一个路径段
 * （例：chrome / user data / * / cache 这样逐段给）。只支持整段 '*'；
 * 其余段必须整段相等（大小写已在 low 里折叠）。返回匹配右沿偏移或 0。 */
static size_t seg_len_at(const char *s)
{
    const char *p = s;
    while (*p && *p != '/') p++;
    return (size_t)(p - s);
}
static size_t wild_match_end(const char *low, size_t from, const char *pat)
{
    const char *lp = low + from;
    const char *pp = pat;
    for (;;) {
        size_t pl = seg_len_at(pp);
        int wild = (pl == 1 && pp[0] == '*');
        size_t sl = seg_len_at(lp);
        if (sl == 0) return 0;                     /* 路径段用尽 */
        if (!wild) {
            if (sl != pl || memcmp(lp, pp, pl) != 0) return 0;
        }
        lp += sl;
        pp += pl;
        if (*pp == '/') pp++;
        if (!*pp) {                                /* 模式用尽：必须停在段尾 */
            if (*lp != 0 && *lp != '/') return 0;
            return (size_t)(lp - low);
        }
        if (*lp != '/') return 0;                  /* 还有模式段但路径段断了 */
        lp++;                                      /* 越过 '/' */
    }
}

typedef struct {
    Tier tier;
    size_t end;
    int rule;
} RuleMatch;

static void match_bucket(int link, const char *low, size_t n, size_t start,
                         size_t head_len, int literal_head, RuleMatch *best)
{
    for (; link; link = g_rules[link - 1].next) {
        int i = link - 1;
        const IndexedRule *rule = &g_rules[i];
        Tier tier = RULES[i].tier;
        if (tier < best->tier) continue;
        if (literal_head && (rule->head_len != head_len ||
                             memcmp(low + start, rule->text, head_len) != 0)) continue;
        size_t end = start + rule->len;
        if (rule->wildcard) {
            end = wild_match_end(low, start, rule->text);
            if (!end) continue;
        } else {
            if (end > n || (!rule->trailing_slash && low[end] && low[end] != '/')) continue;
            if (memcmp(low + start + head_len, rule->text + head_len, rule->len - head_len) != 0)
                continue;
        }
        if (tier > best->tier || end > best->end ||
            (end == best->end && i < best->rule)) {
            *best = (RuleMatch){ tier, end, i };
        }
    }
}

/* 每个路径段只检查首段可能命中的规则。裁决保持红 > 黄 > 绿，
 * 同档比较命中右沿，同右沿按规则表里的原有顺序。 */
Tier rules_match(const char *rel, int *match_end_out, int *rule_out)
{
    if (match_end_out) *match_end_out = 0;
    if (rule_out) *rule_out = -1;
    size_t n = strlen(rel);
    if (n >= RULE_PATH_LIMIT || !n || rules_in_trash(rel)) return TIER_NONE;

    const char *low = rel;
    char lowbuf[RULE_PATH_LIMIT];
    for (size_t i = 0; i < n; i++) {
        if (rel[i] >= 'A' && rel[i] <= 'Z') {
            for (size_t k = 0; k < n; k++) lowbuf[k] = (char)tolower((unsigned char)rel[k]);
            lowbuf[n] = 0;
            low = lowbuf;
            break;
        }
    }

    rules_init();
    RuleMatch best = { TIER_NONE, 0, -1 };
    for (size_t start = 0; start < n;) {
        const char *slash = strchr(low + start, '/');
        size_t next = slash ? (size_t)(slash - low) : n;
        match_bucket(g_rule_heads[(unsigned char)low[start]], low, n, start, next - start, 1, &best);
        if (g_rule_heads[RULE_BUCKETS])
            match_bucket(g_rule_heads[RULE_BUCKETS], low, n, start, next - start, 0, &best);
        start = next + 1;
    }
    /* 尾部含斜杠的规则把锚点延伸到下一段末尾，供报告定位。 */
    if (best.end > 0)
        while (best.end < n && low[best.end] != '/') best.end++;
    if (match_end_out) *match_end_out = (int)best.end;
    if (rule_out) *rule_out = best.rule;
    return best.tier;
}

Tier rules_tier_for_path(const char *rel)
{
    return rules_match(rel, NULL, NULL);
}

void rules_copy(int rule, RuleCopy *out)
{
    if (rule < 0 || (size_t)rule >= sizeof(RULES) / sizeof(RULES[0]) - 1 || !RULES[rule].pat) {
        memset(out, 0, sizeof(*out));
        return;
    }
    out->label = RULES[rule].label;
    out->what = RULES[rule].what;
    out->can_delete = RULES[rule].can_delete;
    out->consequence = RULES[rule].consequence;
    out->how = RULES[rule].how;
}

/* 永久删除的绿灯第二道闸（见 rules.h）。出身特征清单刻意收窄到"用户不会拿它当
 * 工作目录"的系统位置；对不出身就只许走回收站（可还原），永久删除这条路不开。 */
int rules_purge_green_ok(int rule, const char *rel_utf8)
{
    if (rule < 0 || (size_t)rule >= sizeof(RULES) / sizeof(RULES[0]) - 1 || !RULES[rule].pat)
        return 0;
    if (RULES[rule].tier != TIER_GREEN) return 0;
    rules_init();
    const char *pat = g_rules[rule].text;
    if (strchr(pat, '/') || strchr(pat, '\\') || strchr(pat, '*'))
        return 1;   /* 结构性模式：多段锚点自带出处（chrome 缓存目录等星号段模式、.cache/ 等） */
    /* 裸段名模式：必须对得出系统级缓存/临时位置的特征（小写子串，rel 用 '/' 风格） */
    static const char *const MARKS[] = {
        "appdata/local/temp",       /* 用户临时目录（%LocalAppData%\Temp） */
        "windows/temp",             /* 系统临时目录 */
        "appdata/local/npm-cache",  /* npm 在 Windows 的缓存根 */
        "appdata/roaming/npm-cache",
    };
    size_t n = strlen(rel_utf8);
    if (n >= RULE_PATH_LIMIT) return 0;
    char low[RULE_PATH_LIMIT];
    for (size_t i = 0; i <= n; i++) low[i] = (char)tolower((unsigned char)rel_utf8[i]);
    for (int i = 0; i < (int)(sizeof MARKS / sizeof MARKS[0]); i++)
        if (strstr(low, MARKS[i])) return 1;
    return 0;
}

static void add_tier_total(const char *rel, uint64_t size, void *ctx)
{
    TierTotals *t = (TierTotals *)ctx;
    switch (rules_tier_for_path(rel)) {
        case TIER_GREEN: t->green += size; break;
        case TIER_YELLOW: t->yellow += size; break;
        case TIER_RED: t->red += size; break;
        default: t->other += size; break;
    }
}

TierTotals rules_scan_totals(const Scanner *s)
{
    TierTotals t = { 0, 0, 0, 0 };
    scan_visit_files(s, add_tier_total, &t);
    return t;
}

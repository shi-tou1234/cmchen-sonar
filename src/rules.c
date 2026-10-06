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
static char g_pat[NRULES][64];
/* 发布/订阅必须带内存序：普通 volatile 在弱内存序平台（Apple Silicon）上可能读到
 * g_pat 还没写完的半初始化状态 → 误判档位，而绿灯是永久删除白名单（P1-7）。
 * xatomic_store32/load32 在两平台都是全屏障原语，先写表后置位 / 先读位后用表。 */
static volatile int32_t g_pat_ready = 0;

static void rules_decode_all(void)
{
    for (int i = 0; RULES[i].pat; i++) {
        if (RULES[i].plen == 0 || RULES[i].plen >= sizeof g_pat[0]) { g_pat[i][0] = 0; continue; }
        ds_unmask(RULES[i].pat, RULES[i].plen, g_pat[i], sizeof g_pat[0]);
    }
    xatomic_store32(&g_pat_ready, 1);   /* release：表写完了才放行 */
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
    return ci_find(rel, "$recycle.bin");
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

/* 深度优先匹配：返回 tier；match_end_out = 命中模式在 rel 中结束的字节位置；
 * rule_out = 命中的 RULES 下标。无匹配 tier=TIER_NONE。 */
Tier rules_match(const char *rel, int *match_end_out, int *rule_out)
{
    if (rules_in_trash(rel)) {   /* 回收站里的内容一律不归类（理由见上；实现在 #ifdef 两侧） */
        if (match_end_out) *match_end_out = 0;
        if (rule_out) *rule_out = -1;
        return TIER_NONE;
    }
    size_t plen = strlen(rel);
    if (plen >= 1024) {
        /* 超长相对路径（≥1023 字节）：截断后的段尾判定可能把"切断处"当成段边界，
         * 让被截断的段名骗到绿灯——绿灯是永久删除白名单，宁可"不归类"也不冒这个险。 */
        if (match_end_out) *match_end_out = 0;
        if (rule_out) *rule_out = -1;
        return TIER_NONE;
    }
    const size_t n = plen;
    /* 小写化按需：匹配器全程只读 low（原串可安全替代）；只有真含 A-Z 才填 1KB 栈缓冲。
     * rules_scan_totals 对全量文件跑这套，"每路径一次 1KB 填充 × 百万路径"是实打实的
     * 内存带宽，而全小写路径（POSIX 居多）从此零拷贝。 */
    const char *low = rel;
    char lowbuf[1024];
    for (size_t i = 0; i < n; i++) {
        if (rel[i] >= 'A' && rel[i] <= 'Z') {
            for (size_t k = 0; k < n; k++) lowbuf[k] = (char)tolower((unsigned char)rel[k]);
            lowbuf[n] = 0;
            low = lowbuf;
            break;
        }
    }
    Tier best = TIER_NONE;
    int best_rule = -1;
    size_t best_end = 0;
    int best_prio = -1;   /* 命中裁决键 = (档位优先级, 深度)：红>黄>绿，同档内才比深度。
                           * 旧实现是"全局最深"不看档位——C:\Program Files\App\Temp\ 下的文件
                           * 会被更深的 temp(绿) 盖过更浅的 program_files(红) 提成绿灯，
                           * 而绿灯是唯一开放永久删除的档（N1，2026-10-05 审查）。 */
    /* 规则表里存的是段名（temp / node_modules / downloads…），所以按"整个路径段"匹配：
     * 匹配起点必须是段首（字符串开头或 '/' 之后），匹配终点必须是段尾（字符串结尾或 '/' 之前）。
     * 为什么必须卡边界：子串匹配会让 "temp" 命中 "template"、"mozilla" 命中 "my-mozilla-backup"——
     * 用户自己起名带这些词的普通目录会被误判成"可再生的缓存/临时文件"绿灯，而绿灯是唯一开放
     * 永久删除（不进回收站）的一档。以 '/' 结尾的模式（.cache/、var/cache/）自带尾边界。
     * 含单独 '*' 段的模式（例：chrome / user data / * / cache 这样逐段给）走"逐段走"的通配分支：
     * '*' 恰好吃一段，其余整段相等——用途是把浏览器缓存精确锁到缓存子目录。 */
    if (!xatomic_load32(&g_pat_ready)) rules_decode_all();   /* acquire：见上面的内存序说明 */
    for (int i = 0; RULES[i].pat; i++) {
        /* 模式首次匹配前已整表解好（见文件上部 g_pat 注释）；掩码只防静态扫盘，明文只活内存。 */
        const char *pat = g_pat[i];
        size_t l = strlen(pat);
        if (!l) continue;
        size_t end_i = 0;
        if (strchr(pat, '*')) {
            for (size_t j = 0; j <= n; j++) {
                if (j > 0 && low[j - 1] != '/') continue;   /* 段首对齐 */
                size_t e = wild_match_end(low, j, pat);
                if (e > end_i) end_i = e;
            }
        } else {
            int tail_slash = pat[l - 1] == '/';
            for (size_t j = 0; j + l <= n; j++) {
                if (j > 0 && low[j - 1] != '/') continue;                    /* 段首对齐 */
                if (!tail_slash && low[j + l] && low[j + l] != '/') continue; /* 段尾对齐 */
                if (strncmp(low + j, pat, l) == 0) end_i = j + l;
            }
        }
        if (end_i == 0) continue;   /* 本规则没命中 */
        {
            int prio = RULES[i].tier == TIER_RED ? 3 : RULES[i].tier == TIER_YELLOW ? 2 : 1;
            if (prio > best_prio || (prio == best_prio && end_i > best_end)) {
                best_prio = prio;
                best_end = end_i; best = RULES[i].tier; best_rule = i;
            }
        }
    }
    /* 命中位置要对齐到"整个路径段"的末尾再交出去：上面的匹配已保证段对齐，但以 '/' 结尾的
     * 模式（.cache/ 等）命中点落在斜杠之后，这里再顺延到下一个段尾，聚合锚点才会指向一个
     * 磁盘上真实存在的条目——锚点存在，用户点它才等得及"打开位置"、才敢开放永久删除。 */
    if (best_end > 0 && best_end < n && low[best_end] != '/') {
        while (best_end < n && low[best_end] != '/') best_end++;
    }
    if (match_end_out) *match_end_out = (int)best_end;
    if (rule_out) *rule_out = best_rule;
    return best;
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
    if (!xatomic_load32(&g_pat_ready)) rules_decode_all();
    const char *pat = g_pat[rule];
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
    if (n >= 1024) return 0;
    char low[1024];
    for (size_t i = 0; i <= n; i++) low[i] = (char)tolower((unsigned char)rel_utf8[i]);
    for (int i = 0; i < (int)(sizeof MARKS / sizeof MARKS[0]); i++)
        if (strstr(low, MARKS[i])) return 1;
    return 0;
}

TierTotals rules_scan_totals(const Scanner *s)
{
    TierTotals t = { 0, 0, 0, 0 };
    int root = scan_root(s);
    if (root < 0) return t;
    /* 显式栈 DFS + 增量前缀：旧版每个文件节点 scan_rel_path 一次（malloc + 沿父链爬到根，
     * 深树还是 O(深度²) 字符搬运），百万文件就是百万次分配外加整树重爬；这里前缀串沿栈帧
     * 逐段继承（与 scan.c dig_node 同一模式），每节点摊还 O(自己的段长)。汇总口径不变：
     * 只统计非目录、非 truncated 节点（root 本身是目录，天然排除）。 */
    typedef struct { int node; int next; char *prefix; } TF;
    int cap = 64, sp = 0;
    TF *st = (TF *)malloc((size_t)cap * sizeof(TF));
    if (!st) return t;
    char *rp = (char *)calloc(1, 1);   /* 根前缀 = 空串（scan_rel_path 口径） */
    if (!rp) { free(st); return t; }
    st[sp].node = root; st[sp].next = scan_node(s, root)->first_child; st[sp].prefix = rp; sp++;
    while (sp > 0) {
        TF *fr = &st[sp - 1];
        int c = fr->next;
        if (c < 0) { free(fr->prefix); sp--; continue; }
        fr->next = scan_node(s, c)->next_sib;
        const Node *nd = scan_node(s, c);
        if (!nd) continue;
        const char *nm = scan_name(s, c);
        size_t pl = strlen(fr->prefix), nl = strlen(nm);
        char *cp = (char *)malloc(pl + 1 + nl + 1);
        if (!cp) continue;   /* 内存不够：跳这一个孩子（同旧版 rel=NULL 就 continue 的口径） */
        memcpy(cp, fr->prefix, pl);
        if (pl) cp[pl] = '/';   /* 根的直接孩子继承空前缀，不带分隔符（同 scan_rel_path） */
        memcpy(cp + pl + (pl ? 1 : 0), nm, nl + 1);
        if (!nd->is_dir && !nd->is_trunc) {
            switch (rules_tier_for_path(cp)) {
                case TIER_GREEN: t.green += nd->self; break;
                case TIER_YELLOW: t.yellow += nd->self; break;
                case TIER_RED: t.red += nd->self; break;
                default: t.other += nd->self; break;
            }
        }
        if (nd->first_child >= 0) {
            if (sp >= cap) {
                int nc = cap * 2;
                TF *np = (TF *)realloc(st, (size_t)nc * sizeof(TF));
                if (!np) { free(cp); continue; }   /* 扩不动：这孩子的子树不下（宁缺毋滥） */
                st = np; cap = nc;                 /* np 之后本圈不再碰 fr，栈帧指针循环顶重取 */
            }
            st[sp].node = c; st[sp].next = nd->first_child; st[sp].prefix = cp; sp++;
        } else {
            free(cp);
        }
    }
    free(st);
    return t;
}

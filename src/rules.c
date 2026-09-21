#include "rules.h"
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
    const char *pat; Tier tier; const char *desc;
    const char *label;
    const char *what, *can_delete, *consequence, *how;
} Rule;

/* 真实模式在前，fixture 样本目录模式（green/… 等目录名本身就是通用词）复用同一判据 */
static const Rule RULES[] = {
    { "temp", TIER_GREEN, "临时文件，可再生", "临时文件",
      "软件和 Windows 运行时留下的临时文件，用完就没用了，像做完手工剩下的碎纸屑。",
      "可以放心删，是三级里最安全的一档。",
      "删了不影响软件运行；个别正在用的临时文件删不掉会自动跳过，下次再清即可。",
      "在下面「具体位置」里挑要清的一处，点「移到回收站」；后悔了可以去回收站还原。" },
    { "npm-cache", TIER_GREEN, "npm 下载缓存，可再生", "npm 下载缓存",
      "Node.js 安装依赖时下载的安装包备份，留着只是为了下次装得快一点。",
      "可以放心删。",
      "不丢任何项目代码；下次安装依赖会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "pip/cache", TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "pip-cache", TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "pip\\cache", TIER_GREEN, "pip 下载缓存，可再生", "pip 下载缓存",
      "Python 的 pip 装库时下载的安装包备份，纯粹为了下次装得快。",
      "可以放心删。",
      "不丢任何项目代码；下次安装会重新下载，只是慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "nuget/packages/", TIER_GREEN, "NuGet 包缓存，可再生", "NuGet 包缓存",
      ".NET 开发工具 NuGet 下载的组件包备份。",
      "可以放心删。",
      "不影响已写好的程序；下次编译需要时会重新联网下载。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "google/chrome", TIER_GREEN, "浏览器缓存", "Chrome 浏览器缓存",
      "Chrome 看网页时存的图片、脚本等临时副本，为了下次打开快一点。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "书签、密码、登录状态都不会丢；只是网页第一次打开会稍微慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "mozilla", TIER_GREEN, "浏览器缓存", "Firefox 浏览器缓存",
      "Firefox 看网页时存的图片、脚本等临时副本，为了下次打开快一点。",
      "可以放心删；建议先关掉浏览器，免得个别文件正被占用。",
      "书签、密码、登录状态都不会丢；只是网页第一次打开会稍微慢一点。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "node_modules", TIER_YELLOW, "依赖目录，删了要重装才回来", "项目依赖包（node_modules）",
      "编程项目的「零件库」，项目代码要靠它才能跑起来。",
      "看情况删：先想想这个项目以后还用不用。",
      "删了项目文件不会坏，但要再运行就得重新联网安装（npm install），第一次会慢。",
      "确定不用了再点「移到回收站」；还在用的项目别删。" },
    { "downloads", TIER_YELLOW, "下载内容，自行确认后再清", "下载文件夹",
      "你从网上下载的东西：安装包、压缩包、文档，什么都可能有。",
      "先自己看一眼再决定，机器替你判断不了。",
      "删了的文件不会自己长回来；安装包删了能重新下载，自己的文件删了就真没了。",
      "点「打开位置」去文件夹里翻一遍，想清楚再删。" },
    { "documents", TIER_YELLOW, "个人文档", "个人文档",
      "你自己写的文档、表格这类个人文件。",
      "别让工具自动删，这是你的个人数据。",
      "删了就是真没了，除非另有备份。",
      "点「打开位置」自己整理；重要的先备份再动手。" },
    { "pictures", TIER_YELLOW, "个人图片", "个人图片",
      "你保存的照片、截图、图片素材。",
      "别让工具自动删，这是你的个人数据。",
      "删了就是真没了，除非另有备份。",
      "点「打开位置」自己整理；重要的先备份再动手。" },
    { "appdata_huge", TIER_RED, "疑似应用数据主体，不建议手动删", "应用数据主体",
      "某个软件存放聊天记录、账号信息、配置的地方（AppData）。",
      "不建议手动删。",
      "手动删可能丢聊天记录、要重新登录，甚至软件打不开。",
      "想省空间，去软件自己的「设置→存储/清理」里清，或正规卸载重装该软件。" },
    { "program files", TIER_RED, "应用本体，走自带卸载器", "安装的软件本体",
      "正常安装的软件的程序文件。",
      "别在文件夹里手动删。",
      "直接删文件夹会留下卸载残留、注册表垃圾，软件还可能卸不干净。",
      "要卸载用系统「设置→应用→安装的应用」里对应的「卸载」按钮。" },
    { "programdata", TIER_RED, "应用公共数据，不建议手删", "应用公共数据",
      "多个软件共用的数据目录（ProgramData），常存服务、更新缓存等。",
      "不建议手动删。",
      "可能导致软件或系统服务启动异常。",
      "用软件自带的清理入口，或正规卸载不需要的软件。" },
    /* ---- 下面是 macOS / Linux 的规则。为什么不能只靠上面那几条：
     * "temp" 匹配不到 "/tmp"，"google/chrome" 匹配不到 "~/.cache/google-chrome"——
     * 不补这一组，POSIX 上三盏灯会全灭，功能等于没有。---- */
    { ".cache/", TIER_GREEN, "用户缓存，可再生", "用户缓存目录（~/.cache）",
      "软件自己攒的临时副本，为了下次打开快一点，用完就没人要了。",
      "可以放心删，是三级里最安全的一档。",
      "软件下次运行会自己重建；个别正在用的文件删不掉会自动跳过，下次再清即可。",
      "在下面「具体位置」里挑要清的一处，点「移到回收站」；后悔了可以去回收站还原。" },
    { "library/caches", TIER_GREEN, "应用缓存，可再生", "应用缓存（macOS ~/Library/Caches）",
      "macOS 上各个软件攒的临时副本，纯为了下次打开快一点。",
      "可以放心删；建议先关掉对应的软件，免得个别文件正被占用。",
      "软件下次运行会自己重建，不会丢配置或文档。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "library/logs", TIER_GREEN, "日志文件，可再生", "应用日志（macOS ~/Library/Logs）",
      "软件运行留下的记录文件，只在排查问题时才有用。",
      "可以放心删。",
      "不影响软件运行；需要排查问题时新日志会重新生成。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "var/cache/", TIER_GREEN, "系统缓存，可再生", "系统缓存（/var/cache）",
      "系统包管理器和后台服务攒的缓存，删了会自动重建。",
      "可以放心删；个别需要管理员权限的位置删不掉会自动跳过。",
      "系统会按需重新下载/生成，不会影响已装的软件。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { "/tmp/", TIER_GREEN, "临时目录，重启即清", "临时目录（/tmp）",
      "系统和软件放临时文件的地方，重启后本来就该空。",
      "可以放心删；正在用的文件删不掉会自动跳过。",
      "不影响运行中的软件；个别程序重启后可能慢一次。",
      "点开卡片，在「具体位置」里点「移到回收站」即可。" },
    { ".local/share/trash", TIER_NONE, "回收站本体，不归类", "回收站本体",
      "这里就是回收站自己。", "不该由这里建议删除。", "删它等于清空回收站，请去系统回收站操作。",
      "用系统回收站自己的「清空」。" },
    { ".config/", TIER_YELLOW, "软件配置，删了要重设", "软件配置（~/.config）",
      "各个软件的设置、账号、快捷键这些存在这里。",
      "别让工具自动删，这是你的个人设置。",
      "删了软件要重新配置、重新登录，有些数据找不回来。",
      "点「打开位置」自己看一眼；确认某个软件不用了再动手。" },
    { "library/application support", TIER_YELLOW, "应用数据主体，先看再删", "应用数据（macOS）",
      "macOS 软件存聊天记录、账号信息、配置的地方。",
      "不建议手动删。",
      "手动删可能丢聊天记录、要重新登录，甚至软件打不开。",
      "想省空间，去软件自己的「设置→存储/清理」里清，或正规卸载该软件。" },
    { "/applications/", TIER_RED, "应用本体，走自带卸载器", "安装的软件本体（macOS）",
      "macOS 上安装的应用程序本体。",
      "别在文件夹里手动删。",
      "直接删会留下配置残留，有些软件还会装后台服务，卸不干净。",
      "要卸载把应用拖进废纸篓，再清掉 ~/Library 下它留下的配置。" },
    { "/usr/", TIER_RED, "系统本体，别碰", "系统本体（/usr）",
      "系统和你装的软件的程序文件都在这儿。",
      "绝对不要手动删。",
      "删了系统或软件直接坏掉，可能开不了机。",
      "要清理用系统的包管理器（apt / dnf / pacman）。" },
    { "/var/lib/", TIER_RED, "系统数据，别碰", "系统数据（/var/lib）",
      "系统服务存数据库、状态、包管理信息的地方。",
      "绝对不要手动删。",
      "可能导致系统服务起不来、包管理器损坏。",
      "用系统自己的清理/维护命令。" },
    { NULL, TIER_NONE, NULL, NULL, NULL, NULL, NULL, NULL }
};

const char *rules_tier_name(Tier t)
{
    switch (t) { case TIER_GREEN: return "green"; case TIER_YELLOW: return "yellow"; case TIER_RED: return "red"; default: return "none"; }
}

/* 路径是否在回收站里（大小写不敏感子串）。
 * 为什么必须单独判一次：东西被移进回收站后，物理路径变成
 *   Windows: C:\$Recycle.Bin\<SID>\$RXXXXX\...\Temp\xxx\a.tmp
 *   Linux  : /home/x/.local/share/Trash/files/xxx/a.tmp
 *   macOS  : /Users/x/.Trash/a.tmp
 * 路径里**仍然带着原来的 Temp / cache 字样**，于是下一次扫描又把它归进"临时文件"绿灯——
 * 用户看到的就是"我明明删了，重扫它还在"（其实扫到的是回收站里的那一份）。
 * 已经在回收站里的东西不该再被"建议删除"，所以这里直接不归类。
 * 三个平台的回收站路径形态完全不同，所以要逐个认——只认 Windows 那份，POSIX 上就会复发这个 bug。 */
static int in_recycle_bin(const char *rel)
{
    static const char *const PATS[] = {
        "$recycle.bin",          /* Windows */
        "/trash/files/",         /* freedesktop（Linux） */
        "/.trash/",              /* macOS 用户废纸篓 */
        NULL
    };
    size_t n = strlen(rel);
    char low[2048];
    size_t ln = n < sizeof(low) - 1 ? n : sizeof(low) - 1;
    for (size_t i = 0; i < ln; i++) low[i] = (char)tolower((unsigned char)rel[i]);
    low[ln] = 0;
    for (int p = 0; PATS[p]; p++) {
        size_t pl = strlen(PATS[p]);
        if (pl > ln) continue;
        for (size_t i = 0; i + pl <= ln; i++)
            if (strncmp(low + i, PATS[p], pl) == 0) return 1;
    }
    return 0;
}

/* 深度优先匹配：返回 tier；match_end_out = 命中模式在 rel 中结束的字节位置；
 * rule_out = 命中的 RULES 下标。无匹配 tier=TIER_NONE。 */
Tier rules_match(const char *rel, int *match_end_out, int *rule_out)
{
    if (in_recycle_bin(rel)) {   /* 回收站里的内容一律不归类（理由见上） */
        if (match_end_out) *match_end_out = 0;
        if (rule_out) *rule_out = -1;
        return TIER_NONE;
    }
    size_t plen = strlen(rel);
    char low[1024];
    size_t n = plen < sizeof(low) - 1 ? plen : sizeof(low) - 1;
    for (size_t i = 0; i < n; i++) low[i] = (char)tolower((unsigned char)rel[i]);
    low[n] = 0;
    Tier best = TIER_NONE;
    int best_rule = -1;
    size_t best_end = 0;
    for (int i = 0; RULES[i].pat; i++) {
        size_t l = strlen(RULES[i].pat);
        const char *p = NULL;
        for (size_t j = 0; j + l <= n; j++) {
            if (strncmp(low + j, RULES[i].pat, l) == 0) p = low + j;
        }
        if (p) {
            size_t end = (size_t)(p - low) + l;
            if (end > best_end) { best_end = end; best = RULES[i].tier; best_rule = i; }
        }
    }
    /* 命中位置要对齐到"整个路径段"的末尾再交出去。
     * 规则是子串匹配："temp" 会命中 "template" 里的前 4 个字符。如果直接拿命中位置去切聚合锚点，
     * 就会切出 `.../temp` 这种**磁盘上根本不存在的路径**（真实目录叫 template）——真机上实测
     * 69 个"位置"里有 33 个是这种幽灵路径，用户看到的是三条症状同时出现：
     * 点删除说"已经不在了"、点永久删除说"不是绿灯"、点开还"下拉失败"。
     * 对齐到段尾之后，锚点必定指向一个真实存在的条目。 */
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

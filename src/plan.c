#include "plan.h"
#include "fsutil.h"
#include "xplat.h"
#include <stdlib.h>
#include <string.h>

/* quick 模式的根与系统排除（按平台）。
 * 前缀匹配在扫描层做，规则=目录全路径等于前缀或前缀+分隔符，大小写不敏感；
 * scan_set_excludes 会剥尾分隔符并小写化，这里给绝对路径即可。 */
#ifdef _WIN32
/* 整棵 C:\Windows 不进（拍板 3）。 */
static const char *const QUICK_EXCLUDED[] = { "C:\\Windows\\" };
static const char *const QUICK_ROOT = "C:\\";
#elif defined(__APPLE__)
/* macOS quick：根=/，跳过只读系统区、外接卷与 /private（var/db、vm 交换区都在里面）。 */
static const char *const QUICK_EXCLUDED[] = { "/System", "/Volumes", "/private" };
static const char *const QUICK_ROOT = "/";
#else
/* Linux quick：根=/，跳过伪文件系统与运行时（proc/sys/dev/run 全是内存态，扫了也没意义）。 */
static const char *const QUICK_EXCLUDED[] = { "/proc", "/sys", "/dev", "/run" };
static const char *const QUICK_ROOT = "/";
#endif

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* UTF-8 路径绝对化（失败返回 NULL）。
 * 排除前缀必须绝对化：扫描层是拿"根绝对路径 + 相对段"去比对的，
 * 自定义扫描的根常常是 "build/xxx" 这种相对写法，不绝对化就永远比不中。 */
static char *abs_utf8(const char *utf8)
{
    return xpath_abs(utf8);
}

static int plan_push(char ***arr, int *n, const char *s)
{
    char *d = dup_str(s);
    if (!d) return -1;
    char **na = (char **)realloc(*arr, (size_t)(*n + 1) * sizeof(char *));
    if (!na) { free(d); return -1; }
    *arr = na;
    (*arr)[(*n)++] = d;
    return 0;
}

ScanPlan *plan_build(const char *mode, const char *custom_root)
{
    if (!mode) return NULL;
    ScanPlan *p = (ScanPlan *)calloc(1, sizeof(ScanPlan));
    if (!p) return NULL;
    if (strcmp(mode, "full") == 0) {
        XVolume vs[XMAX_VOLUMES];
        int nv = xvolumes(vs, XMAX_VOLUMES);
        if (nv <= 0) { free(p); return NULL; }
        for (int i = 0; i < nv; i++) {
            if (vs[i].type != XVOL_FIXED) continue;   /* 只扫本地固定卷（与旧 GetDriveTypeW==DRIVE_FIXED 同口径） */
            if (plan_push(&p->roots, &p->nroots, vs[i].path) != 0) { plan_free(p); return NULL; }
        }
        if (p->nroots < 1) { plan_free(p); return NULL; }
    } else if (strcmp(mode, "quick") == 0) {
        if (plan_push(&p->roots, &p->nroots, QUICK_ROOT) != 0) { plan_free(p); return NULL; }
        for (int i = 0; i < (int)(sizeof(QUICK_EXCLUDED) / sizeof(QUICK_EXCLUDED[0])); i++)
            if (plan_push(&p->excluded, &p->nexcluded, QUICK_EXCLUDED[i]) != 0) { plan_free(p); return NULL; }
    } else if (strcmp(mode, "custom") == 0) {
        if (!custom_root || !custom_root[0]) { plan_free(p); return NULL; }
        if (plan_push(&p->roots, &p->nroots, custom_root) != 0) { plan_free(p); return NULL; }
    } else {
        free(p);
        return NULL;
    }
    /* 每个根底下都跳过回收站。
     * 为什么是"跳过"而不是"事后过滤"：用户把东西移进回收站，就是认为它"已经删了"。
     * 扫描再把回收站里的内容算进总大小、占用排行、三盏灯，用户就会看到
     * "我明明删了它还在"——最伤信任的一种表现。回收站自己的占用由「回收站」卡片
     * 走系统接口（xtrash_query）单独报，跟扫描结果不混在一起。
     * 顺带还快一点：回收站里经常躺着好几个 GB。 */
    for (int i = 0; i < p->nroots; i++) {
        char *rootabs = abs_utf8(p->roots[i]);      /* 见 abs_utf8 的注释：必须绝对化 */
        const char *base = rootabs ? rootabs : p->roots[i];
#ifdef _WIN32
        size_t rl = strlen(base);
        const char *tail = "$Recycle.Bin\\";
        int need_sep = (rl > 0 && base[rl - 1] != '\\' && base[rl - 1] != '/');
        char *ex = (char *)malloc(rl + 2 + strlen(tail));
        if (!ex) { free(rootabs); plan_free(p); return NULL; }
        memcpy(ex, base, rl);
        size_t at = rl;
        if (need_sep) ex[at++] = '\\';
        strcpy(ex + at, tail);
        int rc = plan_push(&p->excluded, &p->nexcluded, ex);
        free(ex);
        free(rootabs);
        if (rc != 0) { plan_free(p); return NULL; }
#else
        /* POSIX：根下可能的站点回收站（扫 $HOME 或 / 时会撞见），逐根排除。
         * 尾巴不带前导 '/'：分隔符由 need_sep 负责，根 "/" 也拼不出 "//"。 */
        static const char *const PTAILS[] = { ".Trash", ".local/share/Trash" };
        for (int k = 0; k < 2; k++) {
            size_t rl = strlen(base);
            const char *tail = PTAILS[k];
            int need_sep = (rl > 0 && base[rl - 1] != '/');
            char *ex = (char *)malloc(rl + 1 + strlen(tail) + 1);
            if (!ex) { free(rootabs); plan_free(p); return NULL; }
            memcpy(ex, base, rl);
            size_t at = rl;
            if (need_sep) ex[at++] = '/';
            strcpy(ex + at, tail);
            int rc = plan_push(&p->excluded, &p->nexcluded, ex);
            free(ex);
            if (rc != 0) { free(rootabs); plan_free(p); return NULL; }
        }
        free(rootabs);
#endif
    }
#ifndef _WIN32
    /* 全局第二道：家目录回收站与根无关（扫 / 或自定义目录时它都在），永远排除。
     * 注意不能给空前缀（scan_set_excludes 拒绝"排除整个根"），HOME 缺失就跳过。 */
    {
        const char *home = getenv("HOME");
        if (home && home[0] && home[0] == '/') {
            static const char *const HOME_TAILS[] = { ".Trash", ".local/share/Trash" };
            for (int k = 0; k < 2; k++) {
                size_t hl = strlen(home);
                const char *tail = HOME_TAILS[k];
                int need_sep = (hl > 0 && home[hl - 1] != '/');
                char *ex = (char *)malloc(hl + 1 + strlen(tail) + 1);
                if (!ex) { plan_free(p); return NULL; }
                memcpy(ex, home, hl);
                size_t at = hl;
                if (need_sep) ex[at++] = '/';
                strcpy(ex + at, tail);
                int rc = plan_push(&p->excluded, &p->nexcluded, ex);
                free(ex);
                if (rc != 0) { plan_free(p); return NULL; }
            }
        }
    }
#endif
    return p;
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', f);
        if ((unsigned char)*s >= 0x20) fputc(*s, f);
    }
    fputc('"', f);
}

int plan_print_json(const ScanPlan *p, FILE *f)
{
    if (!p) return -1;
    fputs("{\"roots\":[", f);
    for (int i = 0; i < p->nroots; i++) {
        if (i) fputc(',', f);
        json_str(f, p->roots[i]);
    }
    fputs("],\"excluded\":[", f);
    for (int i = 0; i < p->nexcluded; i++) {
        if (i) fputc(',', f);
        json_str(f, p->excluded[i]);
    }
    fputs("]}", f);
    return 0;
}

int plan_json_buf(const ScanPlan *p, char *buf, size_t bufsz)
{
    if (!p) return -1;
    /* 长度估算：上界 = 3 + 每串 *2（转义） + 分隔，足够小表 */
    size_t need = 32;
    for (int i = 0; i < p->nroots; i++) need += strlen(p->roots[i]) * 2 + 4;
    for (int i = 0; i < p->nexcluded; i++) need += strlen(p->excluded[i]) * 2 + 4;
    need += 16;
    if (!buf) return (int)need;
    if (bufsz < need + 1) return -1;
    /* 直接拼装 */
    size_t off = 0;
    off += (size_t)snprintf(buf + off, bufsz - off, "{\"roots\":[");
    for (int i = 0; i < p->nroots; i++) {
        if (i) off += (size_t)snprintf(buf + off, bufsz - off, ",");
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
        for (const char *s = p->roots[i]; *s; s++) {
            if (*s == '"' || *s == '\\') off += (size_t)snprintf(buf + off, bufsz - off, "\\");
            off += (size_t)snprintf(buf + off, bufsz - off, "%c", *s);
        }
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
    }
    off += (size_t)snprintf(buf + off, bufsz - off, "],\"excluded\":[");
    for (int i = 0; i < p->nexcluded; i++) {
        if (i) off += (size_t)snprintf(buf + off, bufsz - off, ",");
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
        for (const char *s = p->excluded[i]; *s; s++) {
            if (*s == '"' || *s == '\\') off += (size_t)snprintf(buf + off, bufsz - off, "\\");
            off += (size_t)snprintf(buf + off, bufsz - off, "%c", *s);
        }
        off += (size_t)snprintf(buf + off, bufsz - off, "\"");
    }
    snprintf(buf + off, bufsz - off, "]}");
    return (int)off;
}

void plan_free(ScanPlan *p)
{
    if (!p) return;
    for (int i = 0; i < p->nroots; i++) free(p->roots[i]);
    for (int i = 0; i < p->nexcluded; i++) free(p->excluded[i]);
    free(p->roots);
    free(p->excluded);
    free(p);
}

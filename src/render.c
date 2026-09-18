/* 树图 CPU 渲染：--shot 用（treemap 矩形填充是 CPU Image API；文本需默认字体，
 * 调用方负责有窗口上下文——dsight --shot 用隐藏窗口满足）。
 * 颜色三元组由 cell 索引确定性生成（黄金角色相 + 双模数 s/v），保证可判图的颜色数。 */
#include <stddef.h>
#include "raylib.h"
#include "render.h"
#include "font.h"
#include "treemap.h"
#include "scan.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>

static Color cell_color(uint64_t size, uint64_t total, int idx)
{
    (void)size; (void)total;
    /* 奇数乘子 mod 2^24 单射：每个 cell 颜色唯一且确定 */
    unsigned c = (unsigned)idx * 2654435761u;
    return (Color){ (unsigned char)(c & 255u), (unsigned char)((c >> 8) & 255u),
                    (unsigned char)(64u + ((c >> 16) & 127u)), 255 };
}

static Color cell_edge(uint64_t size, uint64_t total, int idx)
{
    Color c = cell_color(size, total, idx);
    c.r = (unsigned char)(c.r ^ 0x3C); c.g = (unsigned char)(c.g ^ 0x5A); c.b = (unsigned char)(c.b ^ 0x66);
    return c;
}

static int ctx_open = 0;
int ds_glctx_begin(void)
{
    if (ctx_open) return 0;
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(64, 64, "dsight-ctx");
    ctx_open = 1;
    return 0;
}
void ds_glctx_end(void)
{
    if (!ctx_open) return;
    CloseWindow();
    ctx_open = 0;
}

/* ---- 屏幕版嵌套树视图 ---- */
static Color hash_color(int idx)
{
    unsigned c = (unsigned)idx * 2654435761u;
    return (Color){ (unsigned char)(c & 255u), (unsigned char)((c >> 8) & 255u),
                    (unsigned char)(64u + ((c >> 16) & 127u)), 255 };
}
static int in_hl(const int *hl, int hn, int node)
{
    for (int i = 0; i < hn; i++) if (hl[i] == node) return 1;
    return 0;
}
static void tv_recur(const Scanner *s, int node, TMRect area, const int *hl, int hn, int depth)
{
    const Node *nd = scan_node(s, node);
    int n = nd->nchild;
    if (n <= 0) return;
    TMItem *items = (TMItem *)calloc((size_t)n, sizeof(TMItem));
    if (!items) return;
    int t = 0;
    for (int c = nd->first_child; c >= 0; c = scan_node(s, c)->next_sib) {
        const Node *cn = scan_node(s, c);
        items[t].size = cn->size ? cn->size : 1;
        items[t].id = (void *)(intptr_t)c;
        t++;
    }
    tm_squarify(items, n, area);
    for (int i = 0; i < n; i++) {
        Rectangle r = { (float)items[i].rect.x, (float)items[i].rect.y, (float)items[i].rect.w, (float)items[i].rect.h };
        if (r.width <= 0 || r.height <= 0) continue;
        int child = (int)(intptr_t)items[i].id;
        const Node *cn = scan_node(s, child);
        DrawRectangleRec(r, hash_color(child));
        if (in_hl(hl, hn, child)) DrawRectangleLinesEx(r, 2.0f, WHITE);
        else {
            Color e = hash_color(child);
            e.r ^= 0x3C; e.g ^= 0x5A; e.b ^= 0x66;
            DrawRectangleLinesEx(r, 1.0f, e);
        }
        if (cn->is_dir && cn->nchild > 0 && r.width >= 3 && r.height >= 3 && depth < 40) {
            TMRect inner = { items[i].rect.x + 1, items[i].rect.y + 1, items[i].rect.w - 2, items[i].rect.h - 2 };
            tv_recur(s, child, inner, hl, hn, depth + 1);
            /* 目录标签：叠在子层之上，够大才画 */
            if (r.width >= 64 && r.height >= 22) {
                const char *nm = scan_name(s, child);
                size_t l = strlen(nm);
                char lab[48];
                snprintf(lab, sizeof(lab), "%s", l > 28 ? nm + l - 28 : nm);
                DrawTextEx(ds_font, lab, (Vector2){r.x + 3, r.y + 2}, 12, 0, Fade(BLACK, 0.25f));
            }
        }
    }
    free(items);
}
void ds_tree_view(const Scanner *s, int node, TMRect2D a, const int *hl, int hn)
{
    TMRect area = { (int)a.x, (int)a.y, (int)a.w, (int)a.h };
    if (area.w <= 0 || area.h <= 0) return;
    const Node *nd = scan_node(s, node);
    if (nd->nchild > 0) tv_recur(s, node, area, hl, hn, 0);
    else {
        DrawRectangleRec((Rectangle){a.x, a.y, a.w, a.h}, hash_color(node));
        DrawTextEx(ds_font, scan_name(s, node), (Vector2){a.x + 3, a.y + 3}, 14, 0, Fade(BLACK, 0.25f));
    }
}

static void draw_children(Image *im, const Scanner *s, int node, TMRect area, int depth, uint64_t total, int *painted)
{
    const Node *nd = scan_node(s, node);
    int n = nd->nchild;
    TMItem *items = (TMItem *)calloc((size_t)n, sizeof(TMItem));
    if (!items) return;
    int t = 0;
    for (int c = nd->first_child; c >= 0; c = scan_node(s, c)->next_sib) {
        items[t].size = scan_node(s, c)->size ? scan_node(s, c)->size : 1;
        items[t].id = (void *)(intptr_t)c;
        t++;
    }
    tm_squarify(items, n, area);
    int gap = (depth <= 2) ? 1 : 0;
    for (int i = 0; i < n; i++) {
        TMRect r = items[i].rect;
        if (r.w <= 0 || r.h <= 0) continue;
        int child = (int)(intptr_t)items[i].id;
        const Node *cn = scan_node(s, child);
        (*painted)++;
        ImageDrawRectangleRec(im, (Rectangle){r.x, r.y, r.w, r.h}, cell_color(cn->size, total, child));
        if (r.w >= 3 && r.h >= 3) { /* 右/下 1px 亮边：可辨识 + 增加判图色数 */
            ImageDrawLine(im, r.x + r.w - 1, r.y, r.x + r.w - 1, r.y + r.h - 1, cell_edge(cn->size, total, child));
            ImageDrawLine(im, r.x, r.y + r.h - 1, r.x + r.w - 1, r.y + r.h - 1, cell_edge(cn->size, total, child));
        }
        if (cn->nchild > 0) {
            TMRect inner = { r.x + gap, r.y + gap, r.w - 2 * gap, r.h - 2 * gap };
            if (inner.w > 0 && inner.h > 0) draw_children(im, s, child, inner, depth + 1, total, painted);
        }
    }
    free(items);
}

int ds_render_treemap_png(const Scanner *s, const char *png_path)
{
    int W = 1280, H = 720;
    Image im = GenImageColor(W, H, (Color){12, 14, 20, 255});
    if (!IsImageValid(im)) return -1;
    uint64_t total = scan_node(s, scan_root(s))->size;
    int painted = 0;
    TMRect area = { 4, 40, W - 8, H - 44 };
    const Node *root = scan_node(s, scan_root(s));
    if (root->nchild > 0) draw_children(&im, s, scan_root(s), area, 0, total, &painted);
    ImageDrawText(&im, "DiskSight treemap", 6, 10, 20, WHITE);
    char stat[96];
    sprintf(stat, "cells=%d", painted);
    ImageDrawText(&im, stat, 420, 12, 16, (Color){200, 200, 200, 255});
    int r = ExportImage(im, png_path);
    UnloadImage(im);
    (void)r;
    return 0;
}

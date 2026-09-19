/* DiskSight GUI 入口（raylib + raygui 单一可执行，无子进程无网络）。
 * 本 TU 禁止 include windows.h（与 raylib 冲突，见 PROGRESS 规矩）。
 * 无头测试钩子（env）：DS_HIDDEN=1 隐藏窗口；DS_FRAMES=n 自动退出；
 * DS_SHOTS=<前缀> 在第 60/90/120 帧分别把 树图/重复/建议 屏 RT 截图为 <前缀>_{tree,dup,tiers}.png。 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "raylib.h"
#include "raymath.h"
#define RAYGUI_IMPLEMENTATION
#include "raygui.h"
#include "font.h"
#include "render.h"
#include "scan.h"
#include "treemap.h"
#include "dedup.h"
#include "rules.h"
#include "trash.h"
#include "snap.h"

typedef struct {
    char path[1024];
    unsigned long long size;
    int tier;
} TierItem;

typedef struct {
    Scanner *sc;
    char path[1024];
    int scanning;
    int cur;              /* 下钻位置 */
    int sel;              /* 选中节点或 -1 */
    int hist[96]; int hsp;
    int *kids; int nkids; int kids_valid;  /* cur 的孩子，尺寸降序 */
    /* dup */
    DupGroup *dups; int ndup; int dup_valid; int dup_sel;
    /* tiers */
    TierTotals tiers; TierItem titems[160]; int nti; int tiers_valid;
    /* snapshots */
    char snaps[8][512]; int nsnaps; int snap_a, snap_b;
    char status[256];
    /* dialog */
    int confirm; char confirm_path[1024]; char confirm_desc[256];
    int tab;
    char input[1024]; int edit_focus;
    int hover;            /* treemap 悬停节点 */
    int frames;
    /* 滚动与右键菜单 */
    int scroll_list, scroll_dup;
    int rmenu; Vector2 rmenu_pos; int rmenu_node;
} UI;

static UI ui;

static const char *human(unsigned long long b, char *buf, size_t n)
{
    if (b < 1024) { snprintf(buf, n, "%lluB", (unsigned long long)b); return buf; }
    static const char *u = "KMGTP";
    int i = -1;
    double d = (double)b;
    do { d /= 1024.0; i++; } while (d >= 1024 && i < 4);
    snprintf(buf, n, "%.1f%cB", d, u[i]);
    return buf;
}

static void invalidate_caches(void)
{
    ui.kids_valid = 0;
    ui.dup_valid = 0;
    ui.tiers_valid = 0;
}

static void start_scan(const char *root)
{
    if (ui.sc) scan_free(ui.sc);
    ui.sc = scan_begin(root);
    ui.scanning = 1;
    ui.cur = ui.sc ? scan_root(ui.sc) : -1;
    ui.sel = -1; ui.hsp = 0; ui.hover = -1;
    invalidate_caches();
    snprintf(ui.status, sizeof(ui.status), "扫描中：%s", root);
    if (root != ui.input) { snprintf(ui.input, sizeof(ui.input), "%s", root); }
}

/* ---------- 缓存构建 ---------- */
static int cmp_kid_sz_desc(const void *a, const void *b)
{
    const Node *na = scan_node(ui.sc, *(const int *)a);
    const Node *nb = scan_node(ui.sc, *(const int *)b);
    if (na->size != nb->size) return (na->size < nb->size) ? 1 : -1;
    return strcmp(scan_name(ui.sc, *(const int *)a), scan_name(ui.sc, *(const int *)b));
}
static void rebuild_kids(void)
{
    free(ui.kids); ui.kids = NULL; ui.nkids = 0;
    ui.scroll_list = 0;
    const Node *nd = scan_node(ui.sc, ui.cur);
    if (!nd) { ui.kids_valid = 1; return; }
    ui.kids = (int *)malloc((size_t)(nd->nchild > 0 ? nd->nchild : 1) * sizeof(int));
    for (int c = nd->first_child; c >= 0; c = scan_node(ui.sc, c)->next_sib)
        ui.kids[ui.nkids++] = c;
    qsort(ui.kids, (size_t)ui.nkids, sizeof(int), cmp_kid_sz_desc);
    ui.kids_valid = 1;
}
static void build_dup(void)
{
    if (ui.dups) dup_free(ui.dups, ui.ndup);
    ui.dups = NULL; ui.ndup = 0; ui.dup_sel = 0;
    int ng = dup_run(ui.sc, &ui.dups);
    ui.ndup = ng;
    ui.dup_valid = 1;
    unsigned long long tot = 0;
    for (int i = 0; i < ng; i++) tot += ui.dups[i].size * (unsigned long long)(ui.dups[i].n - 1);
    char hb[32]; human(tot, hb, sizeof(hb));
    snprintf(ui.status, sizeof(ui.status), "去重完成：%d 组（约可回收 %s）", ng, hb);
}
static void build_tiers(void)
{
    ui.tiers = rules_scan_totals(ui.sc);
    ui.nti = 0;
    int N = scan_node_count(ui.sc), root = scan_root(ui.sc);
    /* 每个灯取最大的 8 个目录（最近祖先命中规则的目录本身） */
    for (int tier = TIER_GREEN; tier <= TIER_RED; tier++) {
        int taken = 0;
        /* 线性选最大：目录数量不大，8×n 遍 */
        int used[2048]; int nu = 0;
        while (taken < 8) {
            unsigned long long best = 0; int bi = -1;
            for (int i = 0; i < N && i < 4096; i++) {
                const Node *nd = scan_node(ui.sc, i);
                if (!nd || i == root || !nd->is_dir || nd->is_trunc) continue;
                if (nd->size == 0) continue;
                int dupskip = 0;
                for (int k = 0; k < nu; k++) if (used[k] == i) { dupskip = 1; break; }
                if (dupskip) continue;
                char *rel = scan_rel_path(ui.sc, i);
                int t = rel ? rules_tier_for_path(rel) : TIER_NONE;
                /* 只有"最深命中=本级"的目录才算该档样本：其父链更深命中归子目录 */
                free(rel);
                if (t != tier) continue;
                if (nd->size > best) { best = nd->size; bi = i; }
            }
            if (bi < 0) break;
            used[nu++] = bi;
            char *rel = scan_rel_path(ui.sc, bi);
            snprintf(ui.titems[ui.nti].path, sizeof(ui.titems[0].path), "%s", rel ? rel : "");
            free(rel);
            ui.titems[ui.nti].size = best;
            ui.titems[ui.nti].tier = tier;
            ui.nti++;
            taken++;
        }
    }
    ui.tiers_valid = 1;
}

/* ---------- 回收站动作 ---------- */
static char *full_of_rel(const char *rel) /* malloc；abspath+rel */
{
    char *out = (char *)malloc(2048);
    if (!out) return NULL;
    snprintf(out, 2048, "%s/%s", scan_abspath(ui.sc), rel);
    return out;
}
static int do_trash_rel(const char *rel)
{
    char *full = full_of_rel(rel);
    if (!full) return -1;
    int r = ds_trash_path(full);
    free(full);
    if (r == 0) invalidate_caches();
    return r;
}

/* ---------- 绘制 ---------- */
static Vector2 mp(void) { return GetMousePosition(); }

static void draw_treemap(Rectangle box)
{
    const Node *nd = scan_node(ui.sc, ui.cur);
    if (!nd || ui.nkids == 0) {
        DrawRectangleRec(box, (Color){20, 24, 32, 255});
        DrawTextEx(ds_font, "（空）", (Vector2){box.x + 10, box.y + 10}, 20, 1, LIGHTGRAY);
        return;
    }
    TMItem *items = (TMItem *)calloc((size_t)(ui.nkids ? ui.nkids : 1), sizeof(TMItem));
    for (int i = 0; i < ui.nkids; i++) {
        unsigned long long sz = scan_node(ui.sc, ui.kids[i])->size;
        items[i].size = sz ? sz : 1;
        items[i].id = (void *)(intptr_t)ui.kids[i];
    }
    TMRect area = { (int)box.x, (int)box.y, (int)box.width, (int)box.height };
    tm_squarify(items, ui.nkids, area);
    /* 嵌套全展开渲染（每个后代一格、唯一色） */
    ds_tree_view(ui.sc, ui.cur, (TMRect2D){ box.x, box.y, box.width, box.height }, NULL, 0);
    ui.hover = -1;
    Vector2 m = mp();
    for (int i = 0; i < ui.nkids; i++) {
        Rectangle r = { (float)items[i].rect.x, (float)items[i].rect.y, (float)items[i].rect.w, (float)items[i].rect.h };
        if (r.width <= 0 || r.height <= 0) continue;
        int idx = (int)(intptr_t)items[i].id;
        if (idx == ui.sel) DrawRectangleLinesEx(r, 2.5f, (Color){250, 220, 120, 255});
        if (r.width >= 90 && r.height >= 40) { /* 顶层格名叠在子格之上 */
            const char *nm = scan_name(ui.sc, idx);
            char hbuf[32]; human(scan_node(ui.sc, idx)->size, hbuf, sizeof(hbuf));
            char lab[128]; snprintf(lab, sizeof(lab), "%s %s", nm, hbuf);
            DrawRectangle((int)r.x, (int)r.y, (int)(MeasureTextEx(ds_font, lab, 14, 0.5f).x + 8), 20, Fade(BLACK, 0.55f));
            DrawTextEx(ds_font, lab, (Vector2){r.x + 4, r.y + 3}, 14, 0.5f, (Color){235, 235, 240, 255});
        }
        if (CheckCollisionPointRec(m, r)) ui.hover = idx;
    }
    if (ui.hover >= 0) {
        char line[256];
        const char *nm = scan_name(ui.sc, ui.hover);
        char hb[32]; human(scan_node(ui.sc, ui.hover)->size, hb, sizeof(hb));
        snprintf(line, sizeof(line), "%s   %s   单击%s", nm, hb,
                 scan_node(ui.sc, ui.hover)->is_dir ? "下钻" : "选中");
        DrawRectangle((int)box.x, (int)(box.y + box.height - 26), (int)box.width, 24, (Color){0, 0, 0, 170});
        DrawTextEx(ds_font, line, (Vector2){box.x + 8, box.y + box.height - 24}, 16, 0.5f, WHITE);
    }
    free(items);
}

static void handle_treemap_click(void)
{
    if (ui.hover < 0) return;
    const Node *nd = scan_node(ui.sc, ui.hover);
    if (nd && nd->is_dir && nd->nchild > 0) {
        if (ui.hsp < 95) ui.hist[ui.hsp++] = ui.cur;
        ui.cur = ui.hover; ui.sel = -1;
        ui.kids_valid = 0;
    } else ui.sel = ui.hover;
}

static void draw_list(Rectangle box)
{
    DrawRectangleRec(box, (Color){16, 18, 24, 255});
    float row = 26, y = box.y + 30;
    /* 滚轮滚动（鼠标在列表内才响应）；行级偏移 */
    if (CheckCollisionPointRec(mp(), box)) ui.scroll_list -= (int)GetMouseWheelMove();
    if (ui.scroll_list < 0) ui.scroll_list = 0;
    if (ui.scroll_list > ui.nkids - 1) ui.scroll_list = ui.nkids > 0 ? ui.nkids - 1 : 0;
    DrawTextEx(ds_font, "当前目录（大小降序）", (Vector2){box.x + 8, box.y + 6}, 16, 0.5f, GRAY);
    int visible = (int)((box.height - 34) / row);
    for (int k = 0; k < visible && ui.scroll_list + k < ui.nkids; k++) {
        int idx = ui.kids[ui.scroll_list + k];
        y = box.y + 30 + k * row;
        const Node *nd = scan_node(ui.sc, idx);
        Rectangle r = { box.x + 2, y, box.width - 6, row - 3 };
        Color hov = CheckCollisionPointRec(mp(), r) ? (Color){34, 40, 52, 255} : (Color){22, 26, 34, 255};
        DrawRectangleRec(r, idx == ui.sel ? (Color){70, 86, 120, 255} : hov);
        char hb[32]; human(nd->size, hb, sizeof(hb));
        DrawTextEx(ds_font, nd->is_dir ? ">" : "·", (Vector2){r.x + 6, r.y + 3}, 15, 0, SKYBLUE);
        const char *nm = scan_name(ui.sc, idx);
        size_t l = strlen(nm);
        char trunc[80];
        snprintf(trunc, sizeof(trunc), "%s", l > 44 ? nm + l - 44 : nm);
        DrawTextEx(ds_font, trunc, (Vector2){r.x + 24, r.y + 3}, 15, 0.3f, RAYWHITE);
        DrawTextEx(ds_font, hb, (Vector2){r.x + r.width - 86, r.y + 3}, 15, 0.3f, GOLD);
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp(), r)) {
            if (nd->is_dir && nd->nchild > 0) {
                if (ui.hsp < 95) ui.hist[ui.hsp++] = ui.cur;
                ui.cur = idx; ui.sel = -1; ui.kids_valid = 0;
            } else ui.sel = idx;
        }
        if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) && CheckCollisionPointRec(mp(), r)) {
            ui.rmenu = 1; ui.rmenu_node = idx; ui.rmenu_pos = mp();
        }
    }
}

static void draw_tabs(void)
{
    const char *names[] = { "树图", "重复文件", "清理建议", "快照对比" };
    for (int i = 0; i < 4; i++) {
        Rectangle r = { 10 + i * 120, 84, 112, 32 };
        Color c = ui.tab == i ? (Color){44, 86, 142, 255} : (Color){28, 32, 40, 255};
        DrawRectangleRec(r, c);
        DrawRectangleLinesEx(r, 1.2f, (Color){80, 96, 120, 255});
        DrawTextEx(ds_font, names[i], (Vector2){r.x + (r.width - MeasureTextEx(ds_font, names[i], 17, 0.5f).x) / 2, r.y + 7}, 17, 0.5f, RAYWHITE);
        if (CheckCollisionPointRec(mp(), r) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            if (ui.tab != i) { ui.tab = i; }
            if (i == 1 && !ui.dup_valid && !ui.scanning) build_dup();
            if (i == 2 && !ui.tiers_valid && !ui.scanning) build_tiers();
        }
    }
    /* 右侧状态 */
    DrawTextEx(ds_font, ui.status, (Vector2){600, 92}, 16, 0.4f, ui.scanning ? GOLD : GRAY);
}

static void drill_to(int idx)
{
    if (ui.hsp < 95) ui.hist[ui.hsp++] = ui.cur;
    ui.cur = idx; ui.sel = -1; ui.kids_valid = 0;
}

/* 右键上下文菜单：下钻 / 选中 / 移到回收站（复用确认框与唯一删除入口） */
static void draw_rmenu(void)
{
    if (!ui.rmenu) return;
    const Node *nd = ui.rmenu_node >= 0 ? scan_node(ui.sc, ui.rmenu_node) : NULL;
    if (!nd) { ui.rmenu = 0; return; }
    int nitems = nd->is_dir ? 3 : 2;
    Rectangle m = { ui.rmenu_pos.x, ui.rmenu_pos.y, 190, 26.0f * nitems + 10 };
    if (m.x + m.width > GetScreenWidth()) m.x = GetScreenWidth() - m.width - 4;
    if (m.y + m.height > GetScreenHeight()) m.y = GetScreenHeight() - m.height - 4;
    DrawRectangleRec(m, (Color){26, 30, 40, 245});
    DrawRectangleLinesEx(m, 1.5f, (Color){120, 130, 150, 255});
    const char *labels[3] = { "下钻进入", "选中此项", "移到回收站" };
    float y = m.y + 5;
    int hit = -1;
    for (int it = 0; it < nitems; it++, y += 26) {
        int item = nd->is_dir ? it : (it == 0 ? 1 : 2); /* 文件没有"下钻" */
        Rectangle r = { m.x + 3, y, m.width - 6, 24 };
        if (CheckCollisionPointRec(mp(), r)) DrawRectangleRec(r, (Color){44, 60, 84, 255});
        DrawTextEx(ds_font, labels[item], (Vector2){r.x + 8, r.y + 3}, 15, 0.3f,
                   item == 2 ? (Color){235, 190, 120, 255} : RAYWHITE);
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp(), r)) hit = item;
    }
    if (hit >= 0) {
        ui.rmenu = 0;
        if (hit == 0) drill_to(ui.rmenu_node);
        else if (hit == 1) ui.sel = ui.rmenu_node;
        else {
            char *rel = scan_rel_path(ui.sc, ui.rmenu_node);
            char hb[32]; human(nd->size, hb, sizeof(hb));
            char d[256];
            snprintf(d, sizeof(d), "%s 约 %s，移入回收站可还原", rel ? rel : "?", hb);
            snprintf(ui.confirm_path, sizeof(ui.confirm_path), "node:%s", rel ? rel : "");
            snprintf(ui.confirm_desc, sizeof(ui.confirm_desc), "%s", d);
            free(rel);
            ui.confirm = 1;
        }
    } else if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) || IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || IsKeyPressed(KEY_ESCAPE)) {
        ui.rmenu = 0;
    }
}

static void draw_tab_tree(void)
{
    Rectangle top = { 10, 124, 1380, 30 };
    if (GuiButton((Rectangle){10, 124, 76, 26}, "上级") && ui.hsp > 0) {
        ui.cur = ui.hist[--ui.hsp]; ui.sel = -1; ui.kids_valid = 0;
    }
    DrawTextEx(ds_font, scan_name(ui.sc, ui.cur), (Vector2){100, 128}, 18, 0.5f, RAYWHITE);
    Rectangle left = { 10, 158, 420, 620 };
    Rectangle tree = { 440, 158, 950, 620 };
    draw_list(left);
    draw_treemap(tree);
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp(), tree)) handle_treemap_click();
    if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) && CheckCollisionPointRec(mp(), tree) && ui.hover >= 0) {
        ui.rmenu = 1; ui.rmenu_node = ui.hover; ui.rmenu_pos = mp();
    }
    draw_rmenu();
    (void)top;
}

static void draw_tab_dup(void)
{
    if (ui.scanning) { DrawTextEx(ds_font, "扫描完成后才能去重", (Vector2){20, 160}, 20, 0.5f, GOLD); return; }
    if (!ui.dup_valid) build_dup();
    char hb[32];
    if (ui.ndup == 0) { DrawTextEx(ds_font, "未发现重复文件", (Vector2){20, 160}, 22, 0.6f, GREEN); return; }
    unsigned long long reclaim = 0;
    for (int i = 0; i < ui.ndup; i++) reclaim += ui.dups[i].size * (ui.dups[i].n - 1);
    human(reclaim, hb, sizeof(hb));
    snprintf(ui.status, sizeof(ui.status), "重复组 %d 个，重复内容合计约 %s", ui.ndup, hb);
    Rectangle list = { 10, 158, 430, 620 };
    DrawRectangleRec(list, (Color){16, 18, 24, 255});
    if (CheckCollisionPointRec(mp(), list)) ui.scroll_dup -= (int)GetMouseWheelMove();
    if (ui.scroll_dup < 0) ui.scroll_dup = 0;
    if (ui.scroll_dup > (ui.ndup > 0 ? ui.ndup - 1 : 0)) ui.scroll_dup = ui.ndup > 0 ? ui.ndup - 1 : 0;
    int visg = (int)(list.height / 30);
    for (int k = 0; k < visg && ui.scroll_dup + k < ui.ndup; k++) {
        int i = ui.scroll_dup + k;
        float y = list.y + 6 + k * 30;
        Rectangle r = { list.x + 2, y, list.width - 4, 28 };
        DrawRectangleRec(r, i == ui.dup_sel ? (Color){70, 86, 120, 255} : (Color){22, 26, 34, 255});
        char row[128];
        human(ui.dups[i].size, hb, sizeof(hb));
        snprintf(row, sizeof(row), "组%d  %s × %d 份", i + 1, hb, ui.dups[i].n);
        DrawTextEx(ds_font, row, (Vector2){r.x + 8, r.y + 4}, 16, 0.4f, RAYWHITE);
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp(), r)) ui.dup_sel = i;
    }
    Rectangle det = { 452, 158, 938, 430 };
    DrawRectangleRec(det, (Color){16, 18, 24, 255});
    if (ui.dup_sel < ui.ndup) {
        const DupGroup *g = &ui.dups[ui.dup_sel];
        float y = det.y + 8;
        for (int j = 0; j < g->n && y + 26 < det.y + det.height; j++, y += 26) {
            char *rel = scan_rel_path(ui.sc, g->members[j]);
            char row[512];
            snprintf(row, sizeof(row), "%s   %s", j == 0 ? "保留" : "将移入回收站", rel ? rel : "?");
            DrawTextEx(ds_font, row, (Vector2){det.x + 8, y}, 16, 0.4f, j == 0 ? GREEN : RAYWHITE);
            free(rel);
        }
        Rectangle btn = { det.x + 8, det.y + det.height - 36, 200, 28 };
        if (GuiButton(btn, "移到回收站(保留首个)")) {
            human(g->size * (unsigned long long)(g->n - 1), hb, sizeof(hb));
            char d[128]; snprintf(d, sizeof(d), "重复组 %d 的 %d 个成员，约 %s，可还原", ui.dup_sel + 1, g->n - 1, hb);
            snprintf(ui.confirm_path, sizeof(ui.confirm_path), "dupgroup:%d", ui.dup_sel);
            snprintf(ui.confirm_desc, sizeof(ui.confirm_desc), "%s", d);
            ui.confirm = 1;
        }
        /* 定位预览：整树嵌套图，白框=本组成员 */
        Rectangle prev = { 452, 600, 938, 178 };
        DrawTextEx(ds_font, "位置预览（白框=本组重复文件）", (Vector2){prev.x + 4, prev.y - 4}, 14, 0.4f, GRAY);
        ds_tree_view(ui.sc, scan_root(ui.sc),
                     (TMRect2D){ prev.x, prev.y + 14, prev.width, prev.height - 14 },
                     g->members, g->n);
    }
}

static void draw_bar(Rectangle box)
{
    unsigned long long total = ui.tiers.green + ui.tiers.yellow + ui.tiers.red + ui.tiers.other;
    if (!total) total = 1;
    float x = box.x;
    const unsigned long long segs[4] = { ui.tiers.green, ui.tiers.yellow, ui.tiers.red, ui.tiers.other };
    const Color cols[4] = { GREEN, GOLD, MAROON, (Color){60, 70, 90, 255} };
    for (int i = 0; i < 4; i++) {
        float w = (float)box.width * (float)((double)segs[i] / (double)total);
        DrawRectangle((int)x, (int)box.y, (int)(w > 0 ? w : 0), (int)box.height, cols[i]);
        x += w;
    }
    DrawRectangleLinesEx(box, 1.2f, DARKGRAY);
}

static void draw_tab_tiers(void)
{
    if (ui.scanning) { DrawTextEx(ds_font, "扫描完成后计算三档", (Vector2){20, 160}, 20, 0.5f, GOLD); return; }
    if (!ui.tiers_valid) build_tiers();
    draw_bar((Rectangle){10, 130, 1380, 22});
    const char *tl[3] = { "绿灯 可自动清理（可再生缓存）", "黄灯 需人工判断", "红灯 不建议手删" };
    unsigned long long tv[3] = { ui.tiers.green, ui.tiers.yellow, ui.tiers.red };
    const Color tc[3] = { GREEN, GOLD, (Color){200, 80, 80, 255} };
    float y = 176;
    char hb[32];
    for (int tier = 0; tier < 3; tier++) {
        snprintf(hb, sizeof(hb), "%s", tl[tier]);
        char row[96]; human(tv[tier], hb, sizeof(hb));
        char line[160]; snprintf(line, sizeof(line), "%s  合计 %s", tl[tier], hb);
        DrawTextEx(ds_font, line, (Vector2){14, y}, 18, 0.5f, tc[tier]);
        y += 30;
        for (int i = 0; i < ui.nti; i++) {
            if (ui.titems[i].tier != tier + 1) continue;
            Rectangle r = { 24, y, 1366, 26 };
            DrawRectangleRec(r, (Color){22, 26, 34, 255});
            human(ui.titems[i].size, hb, sizeof(hb));
            DrawTextEx(ds_font, ui.titems[i].path, (Vector2){r.x + 6, r.y + 4}, 15, 0.3f, RAYWHITE);
            DrawTextEx(ds_font, hb, (Vector2){r.x + 900, r.y + 4}, 15, 0.3f, tc[tier]);
            if (tier == 0 && GuiButton((Rectangle){r.x + r.width - 130, r.y + 1, 120, 24}, "移到回收站")) {
                char d[160]; human(ui.titems[i].size, hb, sizeof(hb));
                snprintf(d, sizeof(d), "绿档目录 /%s 约 %s，可还原", ui.titems[i].path, hb);
                snprintf(ui.confirm_path, sizeof(ui.confirm_path), "tier:%s", ui.titems[i].path);
                snprintf(ui.confirm_desc, sizeof(ui.confirm_desc), "%s", d);
                ui.confirm = 1;
            } else if (tier == 0) {
                DrawTextEx(ds_font, rules_desc_for_path(ui.titems[i].path), (Vector2){r.x + 1020, r.y + 4}, 13, 0.2f, GRAY);
            } else {
                DrawTextEx(ds_font, "请自行确认", (Vector2){r.x + r.width - 120, r.y + 4}, 14, 0.3f, GRAY);
            }
            y += 28;
        }
        y += 10;
    }
}

static void draw_tab_snaps(void)
{
    if (GuiButton((Rectangle){10, 140, 180, 30}, "保存当前快照")) {
        char ts[64]; time_t t = time(NULL); struct tm *lt = localtime(&t);
        strftime(ts, sizeof(ts), "%Y%m%d_%H%M%S", lt);
        snprintf(ui.snaps[ui.nsnaps % 8], 512, "ds_snap_%s.dsnk", ts);
        if (snap_save(ui.sc, ui.snaps[ui.nsnaps % 8]) == SNAP_OK) ui.nsnaps++;
        snprintf(ui.status, sizeof(ui.status), "快照已保存：%s", ui.snaps[(ui.nsnaps - 1 + 8) % 8]);
    }
    if (ui.nsnaps >= 2 && GuiButton((Rectangle){200, 140, 200, 30}, "对比最近两个快照")) {
        char out[256];
        snprintf(out, sizeof(out), "ds_diff.json");
        if (snap_diff_files(ui.snaps[(ui.nsnaps - 2 + 8) % 8], ui.snaps[(ui.nsnaps - 1 + 8) % 8], out) == SNAP_OK)
            snprintf(ui.status, sizeof(ui.status), "差异已写出 %s", out);
        else snprintf(ui.status, sizeof(ui.status), "快照读取失败（格式或校验）");
    }
    float y = 184;
    for (int i = 0; i < ui.nsnaps; i++) {
        DrawTextEx(ds_font, ui.snaps[i], (Vector2){14, y}, 15, 0.3f, LIGHTGRAY);
        y += 22;
    }
}

static void draw_topbar(void)
{
    DrawTextEx(ds_font, "路径", (Vector2){10, 16}, 18, 0.5f, GRAY);
    Rectangle tb = { 56, 10, 700, 28 };
    static char textbuf[1024];
    if (!ui.edit_focus && strcmp(textbuf, ui.input)) snprintf(textbuf, sizeof(textbuf), "%s", ui.input);
    GuiTextBox(tb, textbuf, sizeof(textbuf), ui.edit_focus);
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp(), tb)) ui.edit_focus = 1;
    else if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) { if (ui.edit_focus) snprintf(ui.input, sizeof(ui.input), "%s", textbuf); ui.edit_focus = 0; }
    if (ui.edit_focus && IsKeyPressed(KEY_ENTER)) { snprintf(ui.input, sizeof(ui.input), "%s", textbuf); ui.edit_focus = 0; start_scan(ui.input); }
    if (GuiButton((Rectangle){768, 10, 90, 28}, "扫描")) { snprintf(ui.input, sizeof(ui.input), "%s", textbuf); start_scan(ui.input); }
    static int drive_open = 0;
    if (GuiButton((Rectangle){866, 10, 70, 28}, "盘符")) drive_open = !drive_open;
    if (drive_open) {
        Rectangle dd = { 866, 40, 150, 90 };
        DrawRectangleRec(dd, (Color){24, 28, 36, 240});
        int i = 0;
        for (const char **it = (const char *[]){"C:/", "D:/", "E:/", "F:/"}; i < 4; i++) {
            Rectangle r = { dd.x + 4, dd.y + 4 + i * 20, dd.width - 8, 20 };
            if (CheckCollisionPointRec(mp(), r)) DrawRectangleRec(r, (Color){44, 60, 84, 255});
            DrawTextEx(ds_font, it[i], (Vector2){r.x + 6, r.y + 1}, 16, 0.3f, RAYWHITE);
            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp(), r)) {
                snprintf(ui.input, sizeof(ui.input), "%s", it[i]);
                start_scan(ui.input);
                drive_open = 0;
            }
        }
        if (!CheckCollisionPointRec(mp(), dd) && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) drive_open = 0;
    }
    if (ui.sc) {
        char hb[32];
        human(scan_node(ui.sc, scan_root(ui.sc))->size, hb, sizeof(hb));
        char st[96];
        snprintf(st, sizeof(st), "合计 %s  节点 %d  %s", hb, scan_node_count(ui.sc),
                 ui.scanning ? "扫描中..." : "就绪");
        DrawTextEx(ds_font, st, (Vector2){980, 16}, 16, 0.4f, ui.scanning ? GOLD : GRAY);
    }
}

static void draw_confirm(void)
{
    if (!ui.confirm) return;
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), (Color){0, 0, 0, 140});
    Rectangle d = { 380, 330, 640, 170 };
    DrawRectangleRec(d, (Color){26, 30, 40, 255});
    DrawRectangleLinesEx(d, 2, GOLD);
    DrawTextEx(ds_font, "确认——移入回收站（可还原，不直接删除）", (Vector2){d.x + 18, d.y + 14}, 20, 0.5f, GOLD);
    DrawTextEx(ds_font, ui.confirm_desc, (Vector2){d.x + 18, d.y + 48}, 17, 0.4f, RAYWHITE);
    if (GuiButton((Rectangle){d.x + 400, d.y + 110, 100, 32}, "取消")) ui.confirm = 0;
    if (GuiButton((Rectangle){d.x + 512, d.y + 110, 100, 32}, "确认")) {
        ui.confirm = 0;
        if (strncmp(ui.confirm_path, "dupgroup:", 9) == 0) {
            int gi = atoi(ui.confirm_path + 9);
            if (gi < ui.ndup) {
                const DupGroup *g = &ui.dups[gi];
                int ok = 0;
                for (int j = 1; j < g->n; j++) {
                    char *rel = scan_rel_path(ui.sc, g->members[j]);
                    if (rel && do_trash_rel(rel) == 0) ok++;
                    free(rel);
                }
                snprintf(ui.status, sizeof(ui.status), "%d 个成员已移入回收站（重新扫描后空间才会变化）", ok);
                ui.dup_valid = 0;
            }
        } else if (strncmp(ui.confirm_path, "tier:", 5) == 0) {
            if (do_trash_rel(ui.confirm_path + 5) == 0)
                snprintf(ui.status, sizeof(ui.status), "目录已移入回收站（重新扫描后空间才会变化）");
            else snprintf(ui.status, sizeof(ui.status), "回收站操作失败");
            ui.tiers_valid = 0;
        }
    }
}

/* ---------- 截图（无头验收） ---------- */
static void shoot(int tab, const char *path)
{
    RenderTexture2D rt = LoadRenderTexture((int)GetScreenWidth(), (int)GetScreenHeight());
    BeginTextureMode(rt);
    ClearBackground((Color){12, 14, 20, 255});
    draw_topbar(); draw_tabs();
    if (tab == 0) draw_tab_tree();
    else if (tab == 1) draw_tab_dup();
    else if (tab == 2) draw_tab_tiers();
    else draw_tab_snaps();
    if (ui.confirm) draw_confirm();
    EndTextureMode();
    Image img = LoadImageFromTexture(rt.texture);
    ImageFlipVertical(&img);
    ExportImage(img, path);
    UnloadImage(img);
    UnloadRenderTexture(rt);
}

int main(void)
{
    const char *root = getenv("DS_ROOT");
    if (!root || !*root) root = getenv("USERPROFILE");
    snprintf(ui.input, sizeof(ui.input), "%s", root ? root : "C:/");
    snprintf(ui.path, sizeof(ui.path), "%s", ui.input);
    int hidden = getenv("DS_HIDDEN") != NULL;
    int maxf = getenv("DS_FRAMES") ? atoi(getenv("DS_FRAMES")) : 0;
    const char *shots = getenv("DS_SHOTS");
    SetConfigFlags(hidden ? FLAG_WINDOW_HIDDEN : 0);
    InitWindow(1400, 860, "DiskSight 磁盘空间分析器");
    SetTargetFPS(60);
    if (ds_font_load() != 0) { TraceLog(LOG_ERROR, "FONT load failed"); }
    GuiSetFont(ds_font);
    GuiSetStyle(DEFAULT, TEXT_SIZE, 18);
    GuiSetStyle(BUTTON, TEXT_SIZE, 16);
    start_scan(ui.path);
    while (!WindowShouldClose()) {
        if (ui.scanning) {
            scan_step_ms(ui.sc, 4);
            if (scan_done(ui.sc)) {
                ui.scanning = 0;
                invalidate_caches();
                snprintf(ui.status, sizeof(ui.status), "扫描完成：节点 %d", scan_node_count(ui.sc));
            }
        }
        if (!ui.kids_valid && !ui.scanning) rebuild_kids();
        BeginDrawing();
        ClearBackground((Color){12, 14, 20, 255});
        draw_topbar();
        draw_tabs();
        switch (ui.tab) {
            case 0: draw_tab_tree(); break;
            case 1: draw_tab_dup(); break;
            case 2: draw_tab_tiers(); break;
            default: draw_tab_snaps(); break;
        }
        if (ui.confirm) draw_confirm();
        EndDrawing();
        ui.frames++;
        if (shots) {
            char p[600];
            if (ui.frames == 60) { snprintf(p, sizeof(p), "%s_main.png", shots); shoot(0, p); }
            else if (ui.frames == 95) {
                /* 下钻进子目录再截，呈现真正的树图 */
                if (ui.scanning) { /* 未完成则等下一帧 */ }
                else {
                    if (ui.hsp == 0) {
                        int pick = -1;
                        for (int i = 0; i < ui.nkids; i++) {
                            if (!scan_node(ui.sc, ui.kids[i])->is_dir) continue;
                            if (strcmp(scan_name(ui.sc, ui.kids[i]), "s") == 0) { pick = ui.kids[i]; break; }
                            if (pick < 0 && scan_node(ui.sc, ui.kids[i])->nchild > 0) pick = ui.kids[i];
                        }
                        if (pick >= 0) { ui.hist[ui.hsp++] = ui.cur; ui.cur = pick; ui.kids_valid = 0; }
                        if (!ui.kids_valid) rebuild_kids();
                    }
                    snprintf(p, sizeof(p), "%s_tree.png", shots); shoot(0, p);
                }
            }
            else if (ui.frames == 130) { snprintf(p, sizeof(p), "%s_dup.png", shots); shoot(1, p); }
        }
        if (maxf && ui.frames >= maxf) break;
    }
    CloseWindow();
    return 0;
}

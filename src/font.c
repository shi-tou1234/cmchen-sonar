#include "font.h"
#include <stdlib.h>

Font ds_font;
int ds_font_glyph_count = 0;

int ds_font_load(void)
{
    int cap = 95 + (0xFF5E - 0xFF01 + 1) + (0x9FA5 - 0x4E00 + 1) + 8;
    int *cp = (int *)malloc((size_t)cap * sizeof(int));
    if (!cp) return 1;
    int n = 0;
    for (int c = 32; c <= 126; c++) cp[n++] = c;            /* ASCII 全段（坑③：漏 ASCII 会画成首字） */
    for (int c = 0xFF01; c <= 0xFF5E; c++) cp[n++] = c;     /* 全角标点/字母数字区 */
    cp[n++] = 0x3001; cp[n++] = 0x3002;                     /* 顿号 句号 */
    cp[n++] = 0x00B7;                                       /* 间隔号 · */
    cp[n++] = 0x00D7;                                       /* 乘号 × */
    cp[n++] = 0x2014;                                       /* 破折号 — */
    for (int c = 0x4E00; c <= 0x9FA5; c++) cp[n++] = c;     /* CJK 基本区：中文文件名/路径可显示 */
    ds_font = LoadFontEx("C:/Windows/Fonts/Deng.ttf", 22, cp, n);
    free(cp);
    if (!IsFontValid(ds_font)) return 2;
    ds_font_glyph_count = ds_font.glyphCount;
    return (ds_font_glyph_count >= n * 4 / 5) ? 0 : 3; /* 收字率低于 80% 视为失败（atlas 溢出等） */
}

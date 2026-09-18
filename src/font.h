/* 中文字体加载：Deng.ttf + 全覆盖码点表（ASCII+全角区+常用汉字区），
 * 以及缺字静默画错的防线（tools/font_cover.py 校验源码字面量 ⊆ 已载码点）。 */
#ifndef FONT_H
#define FONT_H
#include "raylib.h"

int ds_font_load(void);          /* 0=成功 */
extern Font ds_font;             /* 加载后可用（GUI 与 GuiSetFont 共用） */
extern int ds_font_glyph_count;  /* 实际收到字形数（判缺字） */

#endif

/* 任务0-1/0-3 探针：验证编译链接与运行；非产品代码，任务0后可删 */
#include <stddef.h>
#include "raylib.h"
int main(void)
{
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(320, 240, "t0 probe");
    SetTargetFPS(60);
    Font f = LoadFontEx("C:/Windows/Fonts/Deng.ttf", 20, NULL, 0);
    int fontOk = IsFontValid(f) ? 1 : 0;
    int frames = 0;
    while (!WindowShouldClose() && frames < 30) {
        BeginDrawing();
        ClearBackground(RAYWHITE);
        if (fontOk) DrawTextEx(f, "probe 预", (Vector2){10, 10}, 20, 1, BLACK);
        else DrawText("probe", 10, 10, 20, BLACK);
        EndDrawing();
        frames++;
    }
    UnloadFont(f);
    CloseWindow();
    TraceLog(LOG_INFO, "PROBE frames=%d fontOk=%d", frames, fontOk);
    return fontOk ? 0 : 1;
}

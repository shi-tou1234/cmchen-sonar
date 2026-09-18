/* 任务0-3：raygui 5.0 × raylib 5.5 兼容试验。
 * 判据：编译 0 错误、能画 GuiButton、RT 截图非纯色。退出码 0=可用。 */
#include <stddef.h>
#include "raylib.h"
#include "raymath.h"
#define RAYGUI_IMPLEMENTATION
#include "raygui.h"

int main(void)
{
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(400, 240, "raygui probe");
    RenderTexture2D rt = LoadRenderTexture(400, 240);
    if (!IsRenderTextureValid(rt)) { TraceLog(LOG_ERROR, "RT invalid"); return 2; }
    SetTargetFPS(60);
    int clicked = 0, frames = 0;
    while (!WindowShouldClose() && frames < 60) {
        BeginTextureMode(rt);
        ClearBackground(RAYWHITE);
        if (GuiButton((Rectangle){30, 40, 160, 30}, "probe-ok")) clicked = 1;
        float v = (float)frames / 60.0f;
        GuiProgressBar((Rectangle){30, 90, 300, 20}, "0.0", "100.0", &v, 0.0f, 1.0f);
        DrawFPS(10, 210);
        EndTextureMode();
        BeginDrawing();
        ClearBackground(BLACK);
        DrawTexturePro(rt.texture, (Rectangle){0, 0, (float)rt.texture.width, -(float)rt.texture.height},
                       (Rectangle){0, 0, 400, 240}, (Vector2){0, 0}, 0, WHITE);
        EndDrawing();
        frames++;
    }
    Image img = LoadImageFromTexture(rt.texture);
    ExportImage(img, "build/raygui_probe.png");
    UnloadImage(img);
    UnloadRenderTexture(rt);
    CloseWindow();
    TraceLog(LOG_INFO, "RAYGUI_PROBE frames=%d clicked=%d", frames, clicked);
    return 0;
}

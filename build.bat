@echo off
rem DiskSight 构建脚本。用法: build.bat [cli|gui]（默认 cli）。源文件清单随模块增量维护。
setlocal
set GCC=D:\mingw64\bin\gcc.exe
set RL=third_party\raylib
set FLAGS=-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
set CORE=src\fsutil.c src\cli_wargs.c src\scan.c src\topk.c src\treemap.c
set CLI_SRC=%CORE% src\dsight.c
rem T4+ 起在此追加: src\dedup.c src\xxh_impl.c src\rules.c src\trash.c src\snap.c
if not exist build mkdir build

if "%1"=="gui" goto gui
goto cli

:cli
%GCC% %FLAGS% -Ithird_party %CLI_SRC% -o build\dsight_cli.exe -lbcrypt -lshell32 -lole32
if errorlevel 1 exit /b 1
echo CLI_BUILD_OK
exit /b 0

:gui
%GCC% %FLAGS% -Wno-unused-parameter -I%RL%\include -Ithird_party src\render.c src\ui.c src\gui_main.c %CLI_SRC% -o build\dsight.exe -L%RL%\lib -lraylib -lopengl32 -lgdi32 -lwinmm -lbcrypt -lshell32 -lole32 -mwindows
if errorlevel 1 exit /b 1
echo GUI_BUILD_OK
exit /b 0

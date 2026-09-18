@echo off
rem DiskSight build. Usage: build.bat [cli|gui] (default cli). Source lists maintained per module.
setlocal
set GCC=D:\mingw64\bin\gcc.exe
set RL=third_party\raylib
set FLAGS=-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
set CORE=src\fsutil.c src\cli_wargs.c src\scan.c src\topk.c src\treemap.c src\dedup.c src\xxh_impl.c src\rules.c src\trash.c src\snap.c
set CLI_SRC=%CORE% src\render.c src\dsight.c
rem T7+: add src\snap.c to CLI_SRC
if not exist build mkdir build

if "%1"=="gui" goto gui
goto cli

:cli
%GCC% %FLAGS% -Ithird_party -I%RL%\include %CLI_SRC% -o build\dsight_cli.exe -L%RL%\lib -lraylib -lopengl32 -lgdi32 -lwinmm -lbcrypt -lshell32 -lole32
if errorlevel 1 exit /b 1
echo CLI_BUILD_OK
exit /b 0

:gui
%GCC% %FLAGS% -Wno-unused-parameter -Ithird_party -I%RL%\include src\render.c src\ui.c src\gui_main.c %CORE% -o build\dsight.exe -L%RL%\lib -lraylib -lopengl32 -lgdi32 -lwinmm -lbcrypt -lshell32 -lole32 -mwindows
if errorlevel 1 exit /b 1
echo GUI_BUILD_OK
exit /b 0

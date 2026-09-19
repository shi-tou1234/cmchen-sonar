@echo off
rem DiskSight build. Usage: build.bat [cli|clean] (default cli). No raylib since the web UI.
setlocal
set GCC=D:\mingw64\bin\gcc.exe
set FLAGS=-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
set CORE=src\fsutil.c src\cli_wargs.c src\plan.c src\scan.c src\topk.c src\treemap.c src\dedup.c src\xxh_impl.c src\rules.c src\trash.c src\snap.c
set CLI_SRC=%CORE% src\webserver.c src\dsight.c
if not exist build mkdir build

if "%1"=="clean" goto clean
goto cli

:cli
%GCC% %FLAGS% -Ithird_party %CLI_SRC% -o build\dsight_cli.exe -lbcrypt -lshell32 -lole32 -lws2_32
if errorlevel 1 exit /b 1
copy /y build\dsight_cli.exe build\dsight.exe >nul
echo CLI_BUILD_OK
exit /b 0

:clean
if exist build\rlsrc rmdir /s /q build\rlsrc
if exist build\rlzip rmdir /s /q build\rlzip
del /q build\*.exe build\*.json build\*.dsnk build\*.log build\*.png build\*.txt build\*.bak build\*.zip 2>nul
echo CLEAN_OK
exit /b 0

@echo off
rem cmchen Sonar build. Usage: build.bat [cli|clean] (default cli). Single exe, web UI embedded.
setlocal
set GCC=D:\mingw64\bin\gcc.exe
set WINDRES=D:\mingw64\bin\windres.exe
set FLAGS=-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
set CORE=src\fsutil.c src\cli_wargs.c src\plan.c src\scan.c src\topk.c src\treemap.c src\dedup.c src\xxh_impl.c src\rules.c src\trash.c src\snap.c
set CLI_SRC=%CORE% src\webserver.c src\webassets.c src\dsight.c
if not exist build mkdir build

rem regen embedded assets when python exists; committed src\webassets.c is the fallback
where python >nul 2>&1 && python tools\embed_assets.py >nul

rem icon + version resource
%WINDRES% assets\resources.rc -O coff -o build\resources.o
if errorlevel 1 exit /b 1

if "%1"=="clean" goto clean
goto cli

:cli
%GCC% %FLAGS% -Ithird_party %CLI_SRC% build\resources.o -static -s -o build\cmchen-sonar.exe -lbcrypt -lshell32 -lole32 -lws2_32
if errorlevel 1 exit /b 1
echo BUILD_OK
exit /b 0

:clean
del /q build\*.exe build\*.o build\*.json build\*.dsnk build\*.log 2>nul
echo CLEAN_OK
exit /b 0

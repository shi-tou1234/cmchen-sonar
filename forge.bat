@echo off
rem cmchen Sonar build. Usage: forge.bat [cli|clean] (default cli). Single exe, web UI embedded.
rem -mwindows = GUI subsystem: no console window flashes on double-click; stdout is
rem still fine when redirected (the test scripts capture --serve output that way).
rem NOTE: keep this file pure ASCII -- cmd.exe reads .bat in the OEM codepage, and UTF-8
rem Chinese comments shift bytes badly enough to break line parsing (hit for real).
rem HARDEN/LDX = exe hardening: strip symbols, drop compiler fingerprints, gc unused
rem sections, keep DEP + ASLR + high-entropy VA on.
rem
rem LINE ENDINGS: this file must stay CRLF. Writing it back as LF-only makes cmd.exe
rem mis-parse the multi-line blocks below (for/if blocks fall apart into stray commands)
rem -- hit for real while editing it with a tool that normalised to LF.
setlocal
rem Toolchain: default to the local MinGW-w64 install, but let the environment win --
rem CI runners have MinGW somewhere else (chocolatey), and hardcoding a path made this
rem script unusable there (which is why release.yml used to call gcc directly).
if not defined GCC set GCC=D:\mingw64\bin\gcc.exe
if not defined WINDRES set WINDRES=D:\mingw64\bin\windres.exe
if not defined OBJCOPY set OBJCOPY=D:\mingw64\bin\objcopy.exe
set FLAGS=-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0A00
set HARDEN=-fno-ident -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections
set LDX=-mwindows -static -s -Wl,--gc-sections -Wl,--nxcompat -Wl,--dynamicbase -Wl,--high-entropy-va
rem PLATFORM LAYER: plat_win.c is the ONLY file that touches Win32; crypto.c is the
rem shared AES/SHA used by all three platforms (so crypto verified on Windows is
rem verified on macOS/Linux too). The POSIX side builds with the Makefile instead.
set CORE=src\pathutil.c src\crypto.c src\plat_win.c src\fsutil.c src\cli_wargs.c src\plan.c src\scan.c src\topk.c src\treemap.c src\dedup.c src\xxh_impl.c src\rules.c src\trash.c src\trash_win.c src\purge.c src\pickdir_win.c src\snap.c src\webcrypt.c src\appwin_win.c
set CLI_SRC=%CORE% src\webserver.c src\webassets.c src\dsight.c
if not exist build mkdir build

rem If a previous copy is still running, the linker only reports a bare
rem "Permission denied" and it looks like a code problem. Say it plainly first.
tasklist /FI "IMAGENAME eq cmchen-sonar.exe" 2>nul | find /i "cmchen-sonar.exe" >nul
if not errorlevel 1 (
  echo BUILD_FAILED: cmchen-sonar.exe is running - close its window, then build again.
  exit /b 1
)

rem regen embedded assets when python exists; committed src\webassets.c is the fallback
where python >nul 2>&1 && python tools\embed_assets.py >nul

rem icon + version resource
rem --codepage=65001 is required: the .rc is UTF-8, and without it windres drops the
rem Chinese text in the version info ("cmchen Sonar - " and nothing after the dash).
%WINDRES% --codepage=65001 assets\resources.rc -O coff -o build\resources.o
if errorlevel 1 exit /b 1

if "%1"=="clean" goto clean
goto cli

:cli
%GCC% %FLAGS% %HARDEN% -Ithird_party %CLI_SRC% build\resources.o %LDX% -o build\cmchen-sonar.exe -lbcrypt -lshell32 -lole32 -luuid -lws2_32
if errorlevel 1 exit /b 1
rem .comment carries a GCC version string (a free hint for reverse engineers); drop it.
rem If objcopy refuses, keep the working exe -- hardening is best-effort, correctness is not.
if exist "%OBJCOPY%" "%OBJCOPY%" --remove-section=.comment --remove-section=.note.gnu.gold-version build\cmchen-sonar.exe 2>nul
echo BUILD_OK
exit /b 0

:clean
rem Also remove the directories and PNGs the acceptance scripts leave behind:
rem Edge user-data dirs are tens of MB each, and the old clean target only deleted a
rem few file types, so "clean" still left 80+ MB sitting in build\.
for %%D in (_edgeprofile _edgeprofile_dup uitest snap_test tm_probe isolated appui trash_home) do (
  if exist "build\%%D" rd /s /q "build\%%D" 2>nul
)
del /q build\*.exe build\*.o build\*.json build\*.dsnk build\*.log build\*.png build\*.root 2>nul
echo CLEAN_OK
exit /b 0

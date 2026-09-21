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
rem Toolchain: prefer the local MinGW-w64 install, but let the environment win --
rem CI runners have MinGW somewhere else (chocolatey). If the configured path does not
rem exist, fall back to whatever is on PATH. Without this fallback a wrong hardcoded
rem path fails in a way that looks like "every single test failed" rather than
rem "compiler not found", which costs a lot of time to diagnose.
if not defined GCC set GCC=D:\mingw64\bin\gcc.exe
if not exist "%GCC%" for %%G in (gcc.exe) do set GCC=%%~$PATH:G
if not defined WINDRES set WINDRES=D:\mingw64\bin\windres.exe
if not exist "%WINDRES%" for %%G in (windres.exe) do set WINDRES=%%~$PATH:G
if not defined OBJCOPY set OBJCOPY=D:\mingw64\bin\objcopy.exe
if not exist "%OBJCOPY%" for %%G in (objcopy.exe) do set OBJCOPY=%%~$PATH:G
if not exist "%GCC%" (
  echo BUILD_FAILED: gcc not found. Set GCC to a MinGW-w64 gcc, or put it on PATH.
  exit /b 1
)
if not exist "%WINDRES%" (
  echo BUILD_FAILED: windres not found. Set WINDRES, or put MinGW-w64 bin on PATH.
  exit /b 1
)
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
%GCC% %FLAGS% %STRICT% %HARDEN% -Ithird_party %CLI_SRC% build\resources.o %LDX% -o build\cmchen-sonar.exe -lbcrypt -lshell32 -lole32 -luuid -lws2_32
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

rem STRICT: promote the warnings that the cloud GCC treats as ERRORS by default.
rem Local MinGW 8.1 only warns about these, which is exactly how a broken build
rem (implicit declaration / pointer-from-int) once shipped: it built here and failed
rem on CI. Making the local build as strict as the cloud one closes that gap.
set STRICT=-Werror=implicit-function-declaration -Werror=incompatible-pointer-types -Werror=int-conversion -Werror=implicit-int
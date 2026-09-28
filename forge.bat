@echo off
rem cmchen Sonar build wrapper. Usage: forge.bat [cli|clean] (default cli).
rem The Makefile is the SINGLE source of truth for sources and flags on all three
rem OSes (Windows/macOS/Linux); this wrapper only adds two Windows-specific bits:
rem   1) refuse to build while the exe is running -- otherwise the linker just says
rem      "Permission denied" and it looks like a code problem;
rem   2) forward to MinGW-w64's mingw32-make (plain `make` does not exist on Windows).
rem The PE fingerprint stripping (objcopy .comment) lives in the Makefile now.
rem NOTE: keep this file pure ASCII -- cmd.exe reads .bat in the OEM codepage, and UTF-8
rem Chinese comments shift bytes badly enough to break line parsing (hit for real).
setlocal
rem only [cli|clean] (empty = cli): keep an untrusted argument from becoming a cmd fragment
if not "%~1"=="" if /i not "%~1"=="cli" if /i not "%~1"=="clean" (
  echo BUILD_FAILED: unknown argument "%~1" ^(usage: forge.bat [cli^|clean]^)
  exit /b 2
)
tasklist /FI "IMAGENAME eq cmchen-sonar.exe" 2>nul | find /i "cmchen-sonar.exe" >nul
if not errorlevel 1 (
  echo BUILD_FAILED: cmchen-sonar.exe is running - close its window, then build again.
  exit /b 1
)
if exist D:\mingw64\bin\mingw32-make.exe (
  D:\mingw64\bin\mingw32-make.exe %1
) else (
  mingw32-make %1
)
if errorlevel 1 exit /b 1
rem BUILD_OK is a contract: run_tests.sh greps for it after `forge.bat cli`.
if not "%1"=="clean" echo BUILD_OK
exit /b 0

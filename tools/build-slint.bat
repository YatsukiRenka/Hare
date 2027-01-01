@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Copyright (C) 2026 Yatsuki Renka
rem One-time bootstrap script to build and cache the minimal Slint 1.19.1 C++ SDK
rem for x64 and Win32 into deps\slint\1.19.1\.

setlocal

set "NoDefaultCurrentDirectoryInExePath="

where pwsh >nul 2>nul
if errorlevel 1 (
  echo ERROR: pwsh.exe ^(PowerShell 7^) was not found on PATH.
  exit /b 1
)

pwsh -NoProfile -ExecutionPolicy Bypass -File "%~dp0build-slint.ps1" %*
set "BUILD_RESULT=%ERRORLEVEL%"

exit /b %BUILD_RESULT%

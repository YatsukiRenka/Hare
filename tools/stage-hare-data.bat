@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Copyright (C) 2026 Yatsuki Renka
rem Stage tracked Hare Lua assets from share\lua\hare\ into output\data\lua\hare\.

setlocal

pushd "%~dp0.."
set "HARE_ROOT=%CD%"
set "SRC_DIR=%HARE_ROOT%\share\lua\hare"
set "DST_DIR=%HARE_ROOT%\output\data\lua\hare"

for %%f in (symbols.lua symbols_data.lua) do (
  if not exist "%SRC_DIR%\%%f" (
    echo ERROR: missing tracked Hare Lua asset: %SRC_DIR%\%%f
    goto error
  )
)

if not exist "%DST_DIR%" (
  mkdir "%DST_DIR%"
  if errorlevel 1 (
    echo ERROR: failed to create staging directory: %DST_DIR%
    goto error
  )
)

for %%f in (symbols.lua symbols_data.lua) do (
  copy /Y /B "%SRC_DIR%\%%f" "%DST_DIR%\%%f" >nul
  if errorlevel 1 (
    echo ERROR: failed to copy %%f to %DST_DIR%
    goto error
  )
  fc /B "%SRC_DIR%\%%f" "%DST_DIR%\%%f" >nul
  if errorlevel 1 (
    echo ERROR: staged file verification failed for %%f
    goto error
  )
)

popd
exit /b 0

:error
popd
exit /b 1

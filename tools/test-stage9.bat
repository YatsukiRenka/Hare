@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Copyright (C) 2026 Yatsuki Renka
rem Build and run real-librime TestStage9Core for x64 and Win32 Release,
rem plus build both Release HareDeployer targets without invoking build.bat.

setlocal

set "NoDefaultCurrentDirectoryInExePath="
rem MSBuild treats environment names case-insensitively and rejects duplicates.
set "http_proxy="
set "https_proxy="
rem VS 2026 18.9 file tracking can leave CL.exe suspended after Tracker exits.
set "TrackFileAccess=false"

pushd "%~dp0.."
set "HARE_ROOT=%CD%"
if not exist "%HARE_ROOT%\.temp" mkdir "%HARE_ROOT%\.temp"
set "TEMP=%HARE_ROOT%\.temp"
set "TMP=%HARE_ROOT%\.temp"

call "%HARE_ROOT%\tools\stage-hare-data.bat"
if not "%ERRORLEVEL%"=="0" goto error

call env.bat
if not "%ERRORLEVEL%"=="0" goto error

if defined VSPATH if exist "%VSPATH%\VC\Tools\MSVC\*\atlmfc\include\atlbase.h" goto have_vs
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo ERROR: vswhere.exe not found, cannot locate Visual Studio
  goto error
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -all -prerelease -products * -sort -property installationPath`) do (
  if not defined VSPATH (
    for /d %%t in ("%%i\VC\Tools\MSVC\*") do (
      if exist "%%~t\atlmfc\include\atlbase.h" set "VSPATH=%%i"
    )
  )
)
if not defined VSPATH (
  echo ERROR: no Visual Studio installation with the C++ ATL headers was found
  goto error
)

:have_vs
call "%VSPATH%\VC\Auxiliary\Build\vcvarsall.bat" x64
if not "%ERRORLEVEL%"=="0" goto error

if not defined VERSION_MAJOR set "VERSION_MAJOR=0"
if not defined VERSION_MINOR set "VERSION_MINOR=18"
if not defined VERSION_PATCH set "VERSION_PATCH=0"
if not defined PRODUCT_VERSION set "PRODUCT_VERSION=0.18.0.0"
if not defined FILE_VERSION set "FILE_VERSION=0.18.0.0"

set WEASEL_PROJECT_PROPERTIES=BOOST_ROOT^
  PLATFORM_TOOLSET^
  VERSION_MAJOR^
  VERSION_MINOR^
  VERSION_PATCH^
  PRODUCT_VERSION^
  FILE_VERSION
cscript.exe render.js weasel.props %WEASEL_PROJECT_PROPERTIES%
if not "%ERRORLEVEL%"=="0" goto error

for %%p in (x64 Win32) do (
  call :run_step msbuild.exe test\TestStage9Core\TestStage9Core.vcxproj /t:Build /p:Configuration=Release /p:Platform=%%p /p:SolutionDir="%HARE_ROOT%\\" /nr:false /nologo /verbosity:minimal
  if errorlevel 1 goto error
  call :run_step "msbuild\Release\%%p\TestStage9Core.exe"
  if errorlevel 1 goto error
)

for %%p in (x64 Win32) do (
  call :run_step msbuild.exe WeaselDeployer\WeaselDeployer.vcxproj /t:Build /p:Configuration=Release /p:Platform=%%p /p:SolutionDir="%HARE_ROOT%\\" /nr:false /nologo /verbosity:minimal
  if errorlevel 1 goto error
)

popd
exit /b 0

:run_step
%*
if not "%ERRORLEVEL%"=="0" exit /b 1
exit /b 0

:error
popd
exit /b 1

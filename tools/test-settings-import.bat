@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Copyright (C) 2026 Yatsuki Renka
rem Build and run settings and user-data import tests for x64 and Win32
rem without invoking build.bat.

setlocal

set "NoDefaultCurrentDirectoryInExePath="
rem MSBuild treats environment names case-insensitively and rejects duplicates.
set "http_proxy="
set "https_proxy="
set "HARE_TFA=true"
if defined HARE_TRACK_FILE_ACCESS (
  if /i "%HARE_TRACK_FILE_ACCESS%"=="true" (
    set "HARE_TFA=true"
  ) else if "%HARE_TRACK_FILE_ACCESS%"=="1" (
    set "HARE_TFA=true"
  ) else if /i "%HARE_TRACK_FILE_ACCESS%"=="false" (
    set "HARE_TFA=false"
  ) else if "%HARE_TRACK_FILE_ACCESS%"=="0" (
    set "HARE_TFA=false"
  ) else (
    echo ERROR: invalid HARE_TRACK_FILE_ACCESS="%HARE_TRACK_FILE_ACCESS%" ^(expected true, false, 1, or 0^).
    exit /b 1
  )
)
set "TrackFileAccess=%HARE_TFA%"

pushd "%~dp0.."
set "HARE_ROOT=%CD%"
if not exist "%HARE_ROOT%\.temp" mkdir "%HARE_ROOT%\.temp"
set "TEMP=%HARE_ROOT%\.temp"
set "TMP=%HARE_ROOT%\.temp"
set "HARE_PLATFORMS=x64 Win32"
if defined HARE_ARCH (
  if /i "%HARE_ARCH%"=="x64" (
    set "HARE_PLATFORMS=x64"
  ) else if /i "%HARE_ARCH%"=="Win32" (
    set "HARE_PLATFORMS=Win32"
  ) else if /i "%HARE_ARCH%"=="both" (
    set "HARE_PLATFORMS=x64 Win32"
  ) else (
    echo ERROR: invalid HARE_ARCH="%HARE_ARCH%" ^(expected x64, Win32, or both^).
    goto error
  )
)
if not defined HARE_MSBUILD_PROCS set "HARE_MSBUILD_PROCS=2"
if not defined HARE_CL_MP_COUNT set "HARE_CL_MP_COUNT=4"
set "HARE_MSBUILD_MP=/m:%HARE_MSBUILD_PROCS% /p:CL_MP=true /p:CL_MPCount=%HARE_CL_MP_COUNT% /p:TrackFileAccess=%TrackFileAccess%"
call env.bat
if errorlevel 1 goto error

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
if errorlevel 1 goto error

call "%~dp0hare-version.bat"
if errorlevel 1 goto error

set WEASEL_PROJECT_PROPERTIES=BOOST_ROOT^
  PLATFORM_TOOLSET^
  VERSION_MAJOR^
  VERSION_MINOR^
  VERSION_PATCH^
  WEASEL_BUILD^
  PRODUCT_VERSION^
  FILE_VERSION
cscript.exe render.js weasel.props %WEASEL_PROJECT_PROPERTIES%
if errorlevel 1 goto error
cscript.exe //nologo render.js include\HareBuildVersion.h PRODUCT_VERSION
if errorlevel 1 goto error

for %%p in (%HARE_PLATFORMS%) do (
  call :run_step msbuild.exe test\TestSettingsCore\TestSettingsCore.vcxproj /t:Build /p:Configuration=Release /p:Platform=%%p /p:SolutionDir="%HARE_ROOT%\\" %HARE_MSBUILD_MP% /nr:false /nologo /verbosity:minimal
  if errorlevel 1 goto error
  call :run_step "msbuild\Release\%%p\TestSettingsCore.exe"
  if errorlevel 1 goto error
  call :run_step msbuild.exe test\TestUserDataImport\TestUserDataImport.vcxproj /t:Build /p:Configuration=Release /p:Platform=%%p /p:SolutionDir="%HARE_ROOT%\\" %HARE_MSBUILD_MP% /nr:false /nologo /verbosity:minimal
  if errorlevel 1 goto error
  call :run_import_test %%p
  if errorlevel 1 goto error
)

popd
exit /b 0

:run_import_test
setlocal
if /i "%~1"=="Win32" (
  set "PATH=%HARE_ROOT%\output\Win32;%PATH%"
) else (
  set "PATH=%HARE_ROOT%\output;%PATH%"
)
"msbuild\Release\%~1\TestUserDataImport.exe"
if not "%ERRORLEVEL%"=="0" (
  endlocal
  exit /b 1
)
endlocal
exit /b 0

:run_step
%*
if not "%ERRORLEVEL%"=="0" exit /b 1
exit /b 0

:error
popd
exit /b 1

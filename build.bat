@echo off

setlocal

if not exist env.bat copy env.bat.template env.bat

if exist env.bat call env.bat

if not defined WEASEL_ROOT set WEASEL_ROOT=%CD%

call "%WEASEL_ROOT%\tools\hare-version.bat"
if errorlevel 1 exit /b 1

echo PRODUCT_VERSION=%PRODUCT_VERSION%
echo WEASEL_VERSION=%WEASEL_VERSION%
echo WEASEL_BUILD=%WEASEL_BUILD%
echo WEASEL_ROOT=%WEASEL_ROOT%
echo WEASEL_BUNDLED_RECIPES=%WEASEL_BUNDLED_RECIPES%
echo.

if defined GITHUB_ENV (
	setlocal enabledelayedexpansion
	echo git_ref_name=%PRODUCT_VERSION%>>!GITHUB_ENV!
	endlocal
)

if defined BOOST_ROOT (
  if exist "%BOOST_ROOT%\boost" goto boost_found
)
echo Error: Boost not found! Please set BOOST_ROOT in env.bat.
exit /b 1

:boost_found
echo BOOST_ROOT=%BOOST_ROOT%
echo.

if not defined BJAM_TOOLSET (
  rem the number actually means platform toolset, not %VisualStudioVersion%
  set BJAM_TOOLSET=msvc-14.2
)

if not defined PLATFORM_TOOLSET (
  set PLATFORM_TOOLSET=v142
)

if defined DEVTOOLS_PATH set PATH=%DEVTOOLS_PATH%%PATH%

set build_config=Release
set build_option=/t:Build
set build_boost=0
set boost_build_variant=release
set build_data=0
set build_opencc=0
set build_rime=0
set rime_build_variant=release
set build_weasel=0
set build_tests=0
set build_installer=0
set build_installer_only=0
set build_arm64=0
set is_rebuild=0

rem parse the command line options
:parse_cmdline_options
  if "%1" == "" goto end_parsing_cmdline_options
  if "%1" == "debug" (
    set build_config=Debug
    set boost_build_variant=debug
    set rime_build_variant=debug
  )
  if "%1" == "release" (
    set build_config=Release
    set boost_build_variant=release
    set rime_build_variant=release
  )
  if "%1" == "rebuild" (
    set build_option=/t:Rebuild
    set is_rebuild=1
  )
  if "%1" == "boost" set build_boost=1
  if "%1" == "data" set build_data=1
  if "%1" == "opencc" set build_opencc=1
  if "%1" == "rime" set build_rime=1
  if "%1" == "librime" set build_rime=1
  if "%1" == "weasel" set build_weasel=1
  if "%1" == "tests" set build_tests=1
  if "%1" == "installer" set build_installer=1
  if "%1" == "installer-only" (
    set build_installer=1
    set build_installer_only=1
  )
  if "%1" == "arm64" set build_arm64=1
  if "%1" == "all" (
    set build_boost=1
    set build_data=1
    set build_opencc=1
    set build_rime=1
    set build_weasel=1
    set build_installer=1
    set build_arm64=1
  )
  shift
  goto parse_cmdline_options
:end_parsing_cmdline_options

if %build_installer_only% == 0 (
if %build_weasel% == 0 (
if %build_boost% == 0 (
if %build_data% == 0 (
if %build_opencc% == 0 (
if %build_rime% == 0 (
  set build_weasel=1
))))))

rem quit WeaselServer.exe before building
cd /d %WEASEL_ROOT%
if %build_installer_only% == 0 (
  if exist output\HareServer.exe (
    output\HareServer.exe /q
  )
)

rem build booost
if %build_boost% == 1 (
  call :build_boost
  if errorlevel 1 exit /b 1
  cd /d %WEASEL_ROOT%
)

rem -------------------------------------------------------------------------
rem build librime x64 and Win32
if %build_rime% == 1 (
  if not exist librime\build.bat (
    git submodule update --init --recursive
  )
  cd %WEASEL_ROOT%\librime
  rem clean cache before building
  for %%a in ( build dist lib ^
    deps\glog\build ^
    deps\googletest\build ^
    deps\leveldb\build ^
    deps\marisa-trie\build ^
    deps\opencc\build ^
    deps\yaml-cpp\build ) do (
      if exist %%a rd /s /q %%a
  )

  rem build x64 librime
  set ARCH=x64
  call :build_librime_platform x64 %WEASEL_ROOT%\lib64 %WEASEL_ROOT%\output
  rem build Win32 librime
  set ARCH=Win32
  call :build_librime_platform Win32 %WEASEL_ROOT%\lib %WEASEL_ROOT%\output\Win32
  rem clean the modified file
  rem git checkout .
  rem git submodule foreach git checkout .
)

rem -------------------------------------------------------------------------
if %build_weasel% == 1 (
  if not exist output\data\essay.txt (
    set build_data=1
  )
  if not exist output\data\opencc\TSCharacters.ocd* (
    set build_opencc=1
  )
)
if %build_data% == 1 call :build_data
if %build_opencc% == 1 call :build_opencc_data
set stage_hare_lua=0
if %build_data% == 1 set stage_hare_lua=1
if %build_weasel% == 1 set stage_hare_lua=1
if %build_installer% == 1 set stage_hare_lua=1
if %stage_hare_lua% == 1 (
  copy /Y "%WEASEL_ROOT%\README.md" "%WEASEL_ROOT%\output\README.txt" >nul
  if errorlevel 1 goto error
  call "%WEASEL_ROOT%\tools\stage-hare-data.bat"
  if errorlevel 1 goto error
)

if %build_weasel% == 0 (
  if %build_installer% == 1 goto build_installer_step
  goto end
)

cd /d %WEASEL_ROOT%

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

del msbuild*.log

if defined SDKVER set build_sdk_option=/p:WindowsTargetPlatformVersion=%SDKVER%
if not defined SDKVER set build_sdk_option=

set build_x64=1
set build_win32=1
if defined HARE_ARCH (
  if /i "%HARE_ARCH%"=="x64" (
    set build_x64=1
    set build_win32=0
  ) else if /i "%HARE_ARCH%"=="Win32" (
    set build_x64=0
    set build_win32=1
  ) else if /i "%HARE_ARCH%"=="both" (
    set build_x64=1
    set build_win32=1
  ) else (
    echo ERROR: invalid HARE_ARCH="%HARE_ARCH%" ^(expected x64, Win32, or both^).
    goto error
  )
)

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
    goto error
  )
)
set "TrackFileAccess=%HARE_TFA%"
if not defined HARE_MSBUILD_PROCS set "HARE_MSBUILD_PROCS=2"
if not defined HARE_CL_MP_COUNT set "HARE_CL_MP_COUNT=4"
set "build_mp_option=/m:%HARE_MSBUILD_PROCS% /p:CL_MP=true /p:CL_MPCount=%HARE_CL_MP_COUNT% /p:TrackFileAccess=%TrackFileAccess%"

if %build_tests% == 1 (
  set "x64_targets=%build_option%"
  set "win32_targets=%build_option%"
) else if %is_rebuild% == 1 (
  set "x64_targets=/t:WeaselTSF:Rebuild;WeaselServer:Rebuild;WeaselDeployer:Rebuild"
  set "win32_targets=/t:WeaselTSF:Rebuild;WeaselServer:Rebuild;WeaselDeployer:Rebuild;WeaselSetup:Rebuild"
) else (
  set "x64_targets=/t:WeaselTSF;WeaselServer;WeaselDeployer"
  set "win32_targets=/t:WeaselTSF;WeaselServer;WeaselDeployer;WeaselSetup"
)

if %build_arm64% == 1 (

  msbuild.exe weasel.sln %build_option% /p:Configuration=%build_config% /p:Platform="ARM" /fl6 %build_mp_option% %build_sdk_option%
  if errorlevel 1 goto error
  msbuild.exe weasel.sln %build_option% /p:Configuration=%build_config% /p:Platform="ARM64" /fl5 %build_mp_option% %build_sdk_option%
  if errorlevel 1 goto error
)

if %build_x64% == 1 (
  msbuild.exe weasel.sln "%x64_targets%" /p:Configuration=%build_config% /p:Platform="x64" /fl2 %build_mp_option% %build_sdk_option%
  if errorlevel 1 goto error
)
if %build_win32% == 1 (
  msbuild.exe weasel.sln "%win32_targets%" /p:Configuration=%build_config% /p:Platform="Win32" /fl1 %build_mp_option% %build_sdk_option%
  if errorlevel 1 goto error
)

if %build_arm64% == 1 (
  pushd arm64x_wrapper
  call build.bat
  if errorlevel 1 goto error
  popd

  copy arm64x_wrapper\hareARM64X.dll output
  if errorlevel 1 goto error
)

:build_installer_step
if %build_installer% == 0 goto end
cd /d %WEASEL_ROOT%
copy /Y "%WEASEL_ROOT%\README.md" "%WEASEL_ROOT%\output\README.txt" >nul
if errorlevel 1 goto error
for %%f in (
  "output\hare.dll"
  "output\harex64.dll"
  "output\HareDeployer.exe"
  "output\HareServer.exe"
  "output\HareSetup.exe"
  "output\rime.dll"
  "output\slint_cpp.dll"
  "output\VCRUNTIME140.dll"
  "output\WinSparkle.dll"
  "output\Win32\HareDeployer.exe"
  "output\Win32\HareServer.exe"
  "output\Win32\rime.dll"
  "output\Win32\slint_cpp.dll"
  "output\Win32\VCRUNTIME140.dll"
  "output\Win32\WinSparkle.dll"
  "output\data\lua\hare\symbols.lua"
  "output\data\lua\hare\symbols_data.lua"
) do (
  if not exist %%f (
    echo ERROR: missing required installer payload: %%~f
    goto error
  )
)
powershell.exe -NoProfile -Command "$dataDir = 'output\data'; $def = Join-Path $dataDir 'default.yaml'; if (-not (Test-Path -LiteralPath $def)) { Write-Error ('Missing ' + $def); exit 1 }; $inList = $false; $schemas = @(); foreach ($line in [IO.File]::ReadAllLines($def, [Text.Encoding]::UTF8)) { if ($line -match '^\s*(#.*)?$') { continue }; if (-not $inList) { if ($line -match '^schema_list\s*:\s*(#.*)?$') { $inList = $true }; continue }; if ($line -match '^\S') { break }; if ($line -match '^\s*-\s*schema\s*:\s*([^\s#]+)') { $id = $Matches[1].Trim([char]39, [char]34); if ($id -ne '') { $schemas += $id } } }; if ($schemas.Count -lt 1) { Write-Error ('No schema_list entries found in ' + $def); exit 1 }; $missing = @(); foreach ($s in $schemas) { $f = $s + '.schema.yaml'; if (-not (Test-Path -LiteralPath (Join-Path $dataDir $f))) { $missing += $f } }; if ($missing.Count -gt 0) { Write-Error ('Missing default schema file(s) in ' + $dataDir + ': ' + ($missing -join ', ')); exit 1 }"
if errorlevel 1 goto error
powershell.exe -NoProfile -Command "$checks = @(@{ Arch = 'x64'; Dir = 'output'; Machine = 0x8664 }, @{ Arch = 'Win32'; Dir = 'output\Win32'; Machine = 0x014C }); $sha = [Security.Cryptography.SHA256]::Create(); try { foreach ($c in $checks) { $mp = 'deps\slint\1.19.1\' + $c.Arch + '\manifest.json'; if (-not (Test-Path -LiteralPath $mp)) { Write-Error ('Missing Slint manifest: ' + $mp); exit 1 }; $m = Get-Content -LiteralPath $mp -Raw -Encoding UTF8 | ConvertFrom-Json; foreach ($f in @(@{ Name = 'slint_cpp.dll'; Rel = $c.Arch + '/bin/slint_cpp.dll' }, @{ Name = 'VCRUNTIME140.dll'; Rel = $c.Arch + '/redist/VCRUNTIME140.dll' })) { $p = Join-Path $c.Dir $f.Name; if (-not (Test-Path -LiteralPath $p)) { Write-Error ('Missing runtime payload: ' + $p); exit 1 }; $b = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $p).Path); $pe = [BitConverter]::ToInt32($b, 0x3C); $mach = [BitConverter]::ToUInt16($b, $pe + 4); if ($mach -ne $c.Machine) { Write-Error ('PE machine mismatch for ' + $p + ' (got 0x' + $mach.ToString('X4') + ', expected 0x' + $c.Machine.ToString('X4') + ')'); exit 1 }; $me = $m.files | Where-Object { $_.relative_path -eq $f.Rel } | Select-Object -First 1; if ($null -eq $me) { Write-Error ('Missing manifest entry ' + $f.Rel + ' in ' + $mp); exit 1 }; $h = ([BitConverter]::ToString($sha.ComputeHash($b)) -replace '-', '').ToLowerInvariant(); if ($h -ne ([string]$me.sha256).ToLowerInvariant()) { Write-Error ('SHA-256 mismatch for ' + $p + ' vs ' + $mp); exit 1 } } } } finally { $sha.Dispose() }"
if errorlevel 1 goto error
if %build_installer_only% == 0 goto skip_provenance_check
if "%HARE_ALLOW_VERSION_MISMATCH%"=="1" goto skip_provenance_check
powershell.exe -NoProfile -Command "$exp = $env:PRODUCT_VERSION; $bins = @('output\HareDeployer.exe','output\HareServer.exe','output\harex64.dll','output\hare.dll','output\HareSetup.exe','output\Win32\HareDeployer.exe','output\Win32\HareServer.exe'); $bad = @(); foreach ($b in $bins) { $pv = [Diagnostics.FileVersionInfo]::GetVersionInfo((Resolve-Path $b).Path).ProductVersion; if ($pv -ne $exp) { $bad += ($b + ' (' + $pv + ' != ' + $exp + ')') } }; if ($bad.Count -gt 0) { Write-Error ('Staged PE ProductVersion mismatch (expected ' + $exp + '; set HARE_ALLOW_VERSION_MISMATCH=1 to override): ' + ($bad -join '; ')); exit 1 }"
if errorlevel 1 goto error
:skip_provenance_check
"%ProgramFiles(x86)%"\NSIS\Bin\makensis.exe ^
  /DWEASEL_VERSION=%WEASEL_VERSION% ^
  /DWEASEL_BUILD=%WEASEL_BUILD% ^
  /DPRODUCT_VERSION=%PRODUCT_VERSION% ^
  output\install.nsi
if errorlevel 1 goto error

goto end

rem -------------------------------------------------------------------------
rem build boost
:build_boost
  set BJAM_OPTIONS_COMMON=-j%NUMBER_OF_PROCESSORS%^
    --with-filesystem^
    --with-json^
    --with-locale^
    --with-regex^
    --with-serialization^
    --with-system^
    --with-thread^
    define=BOOST_USE_WINAPI_VERSION=0x0603^
    toolset=%BJAM_TOOLSET%^
    link=static^
    runtime-link=static^
    --build-type=complete
  
  set BJAM_OPTIONS_X86=%BJAM_OPTIONS_COMMON%^
    architecture=x86^
    address-model=32
  
  set BJAM_OPTIONS_X64=%BJAM_OPTIONS_COMMON%^
    architecture=x86^
    address-model=64
  
  set BJAM_OPTIONS_ARM32=%BJAM_OPTIONS_COMMON%^
    define=BOOST_USE_WINAPI_VERSION=0x0A00^
    architecture=arm^
    address-model=32
  
  set BJAM_OPTIONS_ARM64=%BJAM_OPTIONS_COMMON%^
    define=BOOST_USE_WINAPI_VERSION=0x0A00^
    architecture=arm^
    address-model=64
  
  cd /d %BOOST_ROOT%
  if not exist b2.exe call bootstrap.bat
  if errorlevel 1 goto error
  b2 %BJAM_OPTIONS_X86% stage %BOOST_COMPILED_LIBS%
  if errorlevel 1 goto error
  b2 %BJAM_OPTIONS_X64% stage %BOOST_COMPILED_LIBS%
  if errorlevel 1 goto error
  
  if %build_arm64% == 1 (
    b2 %BJAM_OPTIONS_ARM32% stage %BOOST_COMPILED_LIBS%
    if errorlevel 1 goto error
    b2 %BJAM_OPTIONS_ARM64% stage %BOOST_COMPILED_LIBS%
    if errorlevel 1 goto error
  )
  exit /b

rem ---------------------------------------------------------------------------
:build_data
  copy /Y %WEASEL_ROOT%\LICENSE.txt output\
  copy /Y %WEASEL_ROOT%\README.md output\README.txt
  copy /Y %WEASEL_ROOT%\plum\rime-install.bat output\
  set plum_dir=plum
  set rime_dir=output/data
  set WSLENV=plum_dir:rime_dir
  set "HARE_BUNDLED_RECIPES=%WEASEL_BUNDLED_RECIPES%"
  if not defined HARE_BUNDLED_RECIPES set "HARE_BUNDLED_RECIPES=:preset quick"
  bash plum/rime-install %HARE_BUNDLED_RECIPES%
  if errorlevel 1 goto error
  exit /b

rem ---------------------------------------------------------------------------
:build_opencc_data
  if not exist %WEASEL_ROOT%\librime\share\opencc\TSCharacters.ocd2 (
    cd %WEASEL_ROOT%\librime
    call build.bat deps %rime_build_variant%
    if errorlevel 1 goto error
  )
  cd %WEASEL_ROOT%
  if not exist output\data\opencc mkdir output\data\opencc
  copy %WEASEL_ROOT%\librime\share\opencc\*.* output\data\opencc\
  if errorlevel 1 goto error
  exit /b

rem ---------------------------------------------------------------------------
rem %1 : ARCH
rem %2 : push | pop , push to backup when pop to restore
:stash_build
  pushd %WEASEL_ROOT%\librime
  for %%a in ( build dist lib ^
    deps\glog\build ^
    deps\googletest\build ^
    deps\leveldb\build ^
    deps\marisa-trie\build ^
    deps\opencc\build ^
    deps\yaml-cpp\build ) do (
    if "%2"=="push" (
      if exist %%a  move %%a %%a_%1 
    )
    if "%2"=="pop" (
      if exist %%a_%1  move %%a_%1 %%a 
    )
  )
  popd
  exit /b

rem ---------------------------------------------------------------------------
rem %1 : ARCH
rem %2 : target_path of rime.lib, base %WEASEL_ROOT% or abs path
rem %3 : target_path of rime.dll, base %WEASEL_ROOT% or abs path
:build_librime_platform
  rem restore backuped %1 build
  call :stash_build %1 pop

  cd %WEASEL_ROOT%\librime
  if not exist env.bat (
    copy %WEASEL_ROOT%\env.bat env.bat
  )
  if not exist lib\opencc.lib (
    call build.bat deps %rime_build_variant%
    if errorlevel 1 (
      call :stash_build %1 push
      goto error
    )
  )
  call build.bat %rime_build_variant%
  if errorlevel 1 (
    call :stash_build %1 push
    goto error
  )

  cd %WEASEL_ROOT%\librime
  call :stash_build %1 push

  copy /Y %WEASEL_ROOT%\librime\dist_%1\include\rime_*.h %WEASEL_ROOT%\include\
  if errorlevel 1 goto error
  copy /Y %WEASEL_ROOT%\librime\dist_%1\lib\rime.lib %2\
  if errorlevel 1 goto error
  copy /Y %WEASEL_ROOT%\librime\dist_%1\lib\rime.dll %3\
  if errorlevel 1 goto error

  exit /b
rem ---------------------------------------------------------------------------

:error

cd %WEASEL_ROOT%
echo error building weasel...
exit /b 1

:end
cd %WEASEL_ROOT%

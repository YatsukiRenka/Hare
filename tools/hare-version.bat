@echo off
rem SPDX-License-Identifier: AGPL-3.0-or-later
rem Copyright (C) 2026 Yatsuki Renka
rem Shared authoritative version resolver for Hare Windows builds and tests.
rem Usage: call tools\hare-version.bat [numeric]

setlocal EnableExtensions DisableDelayedExpansion

set "_HV_MODE=%~1"
if not defined _HV_MODE set "_HV_MODE=build"
if /i not "%_HV_MODE%"=="build" (
  if /i not "%_HV_MODE%"=="numeric" (
    echo ERROR: hare-version.bat: unknown mode "%_HV_MODE%" ^(expected empty or numeric^).
    endlocal & exit /b 1
  )
)
if not "%~2"=="" (
  echo ERROR: hare-version.bat: unexpected extra argument "%~2".
  endlocal & exit /b 1
)

set "_HV_ROOT="
if defined WEASEL_ROOT set "_HV_ROOT=%WEASEL_ROOT%"
if not defined _HV_ROOT (
  if exist "%CD%\VERSION" (
    set "_HV_ROOT=%CD%"
  ) else (
    for %%I in ("%~dp0..") do set "_HV_ROOT=%%~fI"
  )
)

rem Guard against quotes or trailing slash issues in WEASEL_ROOT
call :strip_trailing_slash _HV_ROOT
if not exist "%_HV_ROOT%\VERSION" (
  echo ERROR: hare-version.bat: VERSION file not found under "%_HV_ROOT%".
  endlocal & exit /b 1
)

rem Read VERSION file strictly: exactly one non-empty line, no leading/trailing junk
set "_HV_FILE_VER="
set "_HV_LINE_COUNT=0"
for /f "usebackq delims=" %%L in ("%_HV_ROOT%\VERSION") do (
  set /a "_HV_LINE_COUNT+=1"
  if not defined _HV_FILE_VER set "_HV_FILE_VER=%%L"
)
if not "%_HV_LINE_COUNT%"=="1" (
  echo ERROR: hare-version.bat: VERSION must contain exactly one line ^(found %_HV_LINE_COUNT%^).
  endlocal & exit /b 1
)
call :parse_semver3 _HV_FILE_VER _HV_FILE_MAJ _HV_FILE_MIN _HV_FILE_PAT
if errorlevel 1 (
  echo ERROR: hare-version.bat: invalid VERSION value.
  endlocal & exit /b 1
)

rem Resolve WEASEL_VERSION and VERSION_MAJOR/MINOR/PATCH with explicit override checks
set "_HV_MAJOR="
set "_HV_MINOR="
set "_HV_PATCH="
set "_HV_VERSION="

if not defined WEASEL_VERSION goto hv_from_file

call :parse_semver3 WEASEL_VERSION _WV_MAJ _WV_MIN _WV_PAT
if errorlevel 1 (
  echo ERROR: hare-version.bat: invalid WEASEL_VERSION override.
  endlocal & exit /b 1
)
call :resolve_component_match VERSION_MAJOR _WV_MAJ _HV_MAJOR
if errorlevel 1 (
  echo ERROR: hare-version.bat: VERSION_MAJOR override is invalid or conflicts with WEASEL_VERSION.
  endlocal & exit /b 1
)
call :resolve_component_match VERSION_MINOR _WV_MIN _HV_MINOR
if errorlevel 1 (
  echo ERROR: hare-version.bat: VERSION_MINOR override is invalid or conflicts with WEASEL_VERSION.
  endlocal & exit /b 1
)
call :resolve_component_match VERSION_PATCH _WV_PAT _HV_PATCH
if errorlevel 1 (
  echo ERROR: hare-version.bat: VERSION_PATCH override is invalid or conflicts with WEASEL_VERSION.
  endlocal & exit /b 1
)
goto hv_ver_done

:hv_from_file
call :resolve_component_default VERSION_MAJOR _HV_FILE_MAJ _HV_MAJOR
if errorlevel 1 (
  echo ERROR: hare-version.bat: invalid VERSION_MAJOR override.
  endlocal & exit /b 1
)
call :resolve_component_default VERSION_MINOR _HV_FILE_MIN _HV_MINOR
if errorlevel 1 (
  echo ERROR: hare-version.bat: invalid VERSION_MINOR override.
  endlocal & exit /b 1
)
call :resolve_component_default VERSION_PATCH _HV_FILE_PAT _HV_PATCH
if errorlevel 1 (
  echo ERROR: hare-version.bat: invalid VERSION_PATCH override.
  endlocal & exit /b 1
)

:hv_ver_done
set "_HV_VERSION=%_HV_MAJOR%.%_HV_MINOR%.%_HV_PATCH%"

rem Resolve WEASEL_BUILD
set "_HV_HAS_EXPLICIT_BUILD=0"
set "_HV_BUILD=0"
if defined WEASEL_BUILD (
  call :validate_u16 WEASEL_BUILD
  if errorlevel 1 (
    echo ERROR: hare-version.bat: invalid WEASEL_BUILD override.
    endlocal & exit /b 1
  )
  set "_HV_HAS_EXPLICIT_BUILD=1"
  set "_HV_BUILD=%WEASEL_BUILD%"
)

rem Validate explicit FILE_VERSION and PRODUCT_VERSION overrides if present
set "_HV_HAS_EXPLICIT_FV=0"
set "_HV_FILE_VERSION="
if defined FILE_VERSION (
  call :parse_quad4 FILE_VERSION
  if errorlevel 1 (
    echo ERROR: hare-version.bat: invalid FILE_VERSION override ^(expected A.B.C.D^).
    endlocal & exit /b 1
  )
  set "_HV_HAS_EXPLICIT_FV=1"
  set "_HV_FILE_VERSION=%FILE_VERSION%"
)

set "_HV_HAS_EXPLICIT_PV=0"
set "_HV_PRODUCT_VERSION="
if defined PRODUCT_VERSION (
  call :validate_product_version PRODUCT_VERSION
  if errorlevel 1 (
    echo ERROR: hare-version.bat: invalid PRODUCT_VERSION override.
    endlocal & exit /b 1
  )
  set "_HV_HAS_EXPLICIT_PV=1"
  set "_HV_PRODUCT_VERSION=%PRODUCT_VERSION%"
)

rem Query Git only in default build mode
set "_HV_GIT_OK=0"
set "_HV_SHORT_HASH="
if /i "%_HV_MODE%"=="numeric" goto compute_outputs

git -C "%_HV_ROOT%" rev-parse --short HEAD >nul 2>&1
if errorlevel 1 goto compute_outputs

for /f "usebackq delims=" %%H in (`git -C "%_HV_ROOT%" rev-parse --short HEAD 2^>nul`) do (
  set "_HV_SHORT_HASH=%%H"
)
call :validate_hex _HV_SHORT_HASH
if errorlevel 1 goto compute_outputs
set "_HV_GIT_OK=1"

if "%_HV_HAS_EXPLICIT_BUILD%"=="1" goto compute_outputs

rem Look up ONLY the exact tag refs/tags/<WEASEL_VERSION>^{commit} and verify ancestry
set "_HV_TAG_REF=refs/tags/%_HV_VERSION%^{commit}"
set "_HV_TAG_OBJ="
for /f "usebackq delims=" %%T in (`git -C "%_HV_ROOT%" rev-parse --verify --quiet "%_HV_TAG_REF%" 2^>nul`) do (
  set "_HV_TAG_OBJ=%%T"
)
if not defined _HV_TAG_OBJ goto compute_outputs

git -C "%_HV_ROOT%" merge-base --is-ancestor "%_HV_TAG_REF%" HEAD >nul 2>&1
if errorlevel 1 goto compute_outputs

set "_HV_COUNT="
for /f "usebackq delims=" %%C in (`git -C "%_HV_ROOT%" rev-list "%_HV_TAG_REF%..HEAD" --count 2^>nul`) do (
  set "_HV_COUNT=%%C"
)
call :validate_u16 _HV_COUNT
if errorlevel 1 (
  echo ERROR: hare-version.bat: git commit count since tag %_HV_VERSION% is out of range ^(0..65535^) or invalid.
  endlocal & exit /b 1
)
set "_HV_BUILD=%_HV_COUNT%"

:compute_outputs
set "_HV_IS_RELEASE=0"
if defined RELEASE_BUILD (
  if not "%RELEASE_BUILD%"=="0" set "_HV_IS_RELEASE=1"
)

if "%_HV_HAS_EXPLICIT_FV%"=="0" set "_HV_FILE_VERSION=%_HV_VERSION%.%_HV_BUILD%"

if "%_HV_HAS_EXPLICIT_PV%"=="0" (
  if /i "%_HV_MODE%"=="numeric" (
    set "_HV_PRODUCT_VERSION=%_HV_VERSION%.%_HV_BUILD%"
  ) else if "%_HV_IS_RELEASE%"=="1" (
    set "_HV_PRODUCT_VERSION=%_HV_VERSION%.%_HV_BUILD%"
  ) else if "%_HV_GIT_OK%"=="0" (
    set "_HV_PRODUCT_VERSION=%_HV_VERSION%.%_HV_BUILD%"
  ) else (
    set "_HV_PRODUCT_VERSION=%_HV_VERSION%.%_HV_BUILD%.%_HV_SHORT_HASH%"
  )
)

rem Export strictly validated variables back to caller without leaking _HV_*
endlocal & set "VERSION_MAJOR=%_HV_MAJOR%" & set "VERSION_MINOR=%_HV_MINOR%" & set "VERSION_PATCH=%_HV_PATCH%" & set "WEASEL_VERSION=%_HV_VERSION%" & set "WEASEL_BUILD=%_HV_BUILD%" & set "FILE_VERSION=%_HV_FILE_VERSION%" & set "PRODUCT_VERSION=%_HV_PRODUCT_VERSION%" & exit /b 0

rem ---------------------------------------------------------------------------
:strip_trailing_slash
setlocal EnableDelayedExpansion
set "_p=!%~1!"
if not defined _p ( endlocal & exit /b 0 )
if "!_p:~-1!"=="\" (
  if not "!_p:~2!"=="" set "_p=!_p:~0,-1!"
)
for /f "delims=" %%R in ("!_p!") do (
  endlocal
  set "%~1=%%R"
)
exit /b 0

rem ---------------------------------------------------------------------------
:resolve_component_match
rem %1 = env var name, %2 = expected var name, %3 = output var name
if not defined %~1 (
  call set "%~3=%%%~2%%"
  exit /b 0
)
call :validate_u16 %~1
if errorlevel 1 exit /b 1
setlocal EnableDelayedExpansion
set "_a=!%~1!"
set "_b=!%~2!"
if not "!_a!"=="!_b!" ( endlocal & exit /b 1 )
for /f "delims=" %%R in ("!_a!") do (
  endlocal
  set "%~3=%%R"
)
exit /b 0

rem ---------------------------------------------------------------------------
:resolve_component_default
rem %1 = env var name, %2 = fallback var name, %3 = output var name
if not defined %~1 (
  call set "%~3=%%%~2%%"
  exit /b 0
)
call :validate_u16 %~1
if errorlevel 1 exit /b 1
setlocal EnableDelayedExpansion
set "_a=!%~1!"
for /f "delims=" %%R in ("!_a!") do (
  endlocal
  set "%~3=%%R"
)
exit /b 0

rem ---------------------------------------------------------------------------
:validate_u16
rem %1 = variable name containing value to validate as integer 0..65535 (no leading zero except "0")
setlocal EnableDelayedExpansion
set "_v=!%~1!"
if not defined _v ( endlocal & exit /b 1 )
rem Reject embedded quotes, spaces, or cmd metacharacters
set "_q=!_v!"
set "_q=!_q:"=!"
if not "!_q!"=="!_v!" ( endlocal & exit /b 1 )
set "_chk=!_v!"
for %%D in (0 1 2 3 4 5 6 7 8 9) do if defined _chk set "_chk=!_chk:%%D=!"
if defined _chk (
  endlocal & exit /b 1
)
rem Length must be 1..5
if "!_v:~5,1!" neq "" (
  endlocal & exit /b 1
)
rem Reject leading zero when length > 1
if "!_v:~0,1!"=="0" (
  if not "!_v!"=="0" ( endlocal & exit /b 1 )
)
set /a "_n=_v" 2>nul
if errorlevel 1 ( endlocal & exit /b 1 )
if !_n! lss 0 ( endlocal & exit /b 1 )
if !_n! gtr 65535 ( endlocal & exit /b 1 )
endlocal & exit /b 0

rem ---------------------------------------------------------------------------
:parse_semver3
rem %1 = input var name, %2 = out major, %3 = out minor, %4 = out patch
setlocal EnableDelayedExpansion
set "_s=!%~1!"
if not defined _s ( endlocal & exit /b 1 )
set "_q=!_s!"
set "_q=!_q:"=!"
if not "!_q!"=="!_s!" ( endlocal & exit /b 1 )
rem Reject whitespace or cmd special characters by stripping allowed [0-9.]
set "_chk=!_s!"
for %%C in (0 1 2 3 4 5 6 7 8 9 .) do if defined _chk set "_chk=!_chk:%%C=!"
if defined _chk ( endlocal & exit /b 1 )
for /f "tokens=1,2,3,4 delims=." %%A in ("!_s!") do (
  set "_a=%%A"
  set "_b=%%B"
  set "_c=%%C"
  set "_d=%%D"
)
if not defined _a ( endlocal & exit /b 1 )
if not defined _b ( endlocal & exit /b 1 )
if not defined _c ( endlocal & exit /b 1 )
if defined _d ( endlocal & exit /b 1 )
if not "!_a!.!_b!.!_c!"=="!_s!" ( endlocal & exit /b 1 )
call :validate_u16 _a
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _b
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _c
if errorlevel 1 ( endlocal & exit /b 1 )
for /f "tokens=1-3" %%A in ("!_a! !_b! !_c!") do (
  endlocal
  set "%~2=%%A"
  set "%~3=%%B"
  set "%~4=%%C"
)
exit /b 0

rem ---------------------------------------------------------------------------
:parse_quad4
rem %1 = input var name, expects exact u16.u16.u16.u16
setlocal EnableDelayedExpansion
set "_s=!%~1!"
if not defined _s ( endlocal & exit /b 1 )
set "_q=!_s!"
set "_q=!_q:"=!"
if not "!_q!"=="!_s!" ( endlocal & exit /b 1 )
set "_chk=!_s!"
for %%C in (0 1 2 3 4 5 6 7 8 9 .) do if defined _chk set "_chk=!_chk:%%C=!"
if defined _chk ( endlocal & exit /b 1 )
for /f "tokens=1,2,3,4,5 delims=." %%A in ("!_s!") do (
  set "_a=%%A"
  set "_b=%%B"
  set "_c=%%C"
  set "_d=%%D"
  set "_e=%%E"
)
if not defined _a ( endlocal & exit /b 1 )
if not defined _b ( endlocal & exit /b 1 )
if not defined _c ( endlocal & exit /b 1 )
if not defined _d ( endlocal & exit /b 1 )
if defined _e ( endlocal & exit /b 1 )
if not "!_a!.!_b!.!_c!.!_d!"=="!_s!" ( endlocal & exit /b 1 )
call :validate_u16 _a
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _b
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _c
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _d
if errorlevel 1 ( endlocal & exit /b 1 )
endlocal & exit /b 0

rem ---------------------------------------------------------------------------
:validate_product_version
rem %1 = input var name, expects u16.u16.u16.u16 or u16.u16.u16.u16.<suffix> with safe chars [0-9A-Za-z._-]
setlocal EnableDelayedExpansion
set "_s=!%~1!"
if not defined _s ( endlocal & exit /b 1 )
set "_q=!_s!"
set "_q=!_q:"=!"
if not "!_q!"=="!_s!" ( endlocal & exit /b 1 )
if not "!_s!"=="!_s: =!" ( endlocal & exit /b 1 )
set "_chk=!_s!"
for %%C in (0 1 2 3 4 5 6 7 8 9 . _ - a b c d e f g h i j k l m n o p q r s t u v w x y z) do if defined _chk set "_chk=!_chk:%%C=!"
if defined _chk ( endlocal & exit /b 1 )
for /f "tokens=1,2,3,4,5 delims=." %%A in ("!_s!") do (
  set "_a=%%A"
  set "_b=%%B"
  set "_c=%%C"
  set "_d=%%D"
  set "_e=%%E"
)
if not defined _a ( endlocal & exit /b 1 )
if not defined _b ( endlocal & exit /b 1 )
if not defined _c ( endlocal & exit /b 1 )
if not defined _d ( endlocal & exit /b 1 )
set "_prefix=!_a!.!_b!.!_c!.!_d!"
if not defined _e (
  if not "!_prefix!"=="!_s!" ( endlocal & exit /b 1 )
) else (
  if not "!_s:~0,1!"=="!_a:~0,1!" ( endlocal & exit /b 1 )
  call set "_rest=%%_s:!_prefix!.=%%"
  if "!_prefix!.!_rest!" neq "!_s!" ( endlocal & exit /b 1 )
  if "!_rest!"=="" ( endlocal & exit /b 1 )
)
call :validate_u16 _a
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _b
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _c
if errorlevel 1 ( endlocal & exit /b 1 )
call :validate_u16 _d
if errorlevel 1 ( endlocal & exit /b 1 )
endlocal & exit /b 0

rem ---------------------------------------------------------------------------
:validate_hex
setlocal EnableDelayedExpansion
set "_h=!%~1!"
if not defined _h ( endlocal & exit /b 1 )
set "_q=!_h!"
set "_q=!_q:"=!"
if not "!_q!"=="!_h!" ( endlocal & exit /b 1 )
set "_chk=!_h!"
for %%C in (0 1 2 3 4 5 6 7 8 9 a b c d e f) do if defined _chk set "_chk=!_chk:%%C=!"
if defined _chk ( endlocal & exit /b 1 )
endlocal & exit /b 0

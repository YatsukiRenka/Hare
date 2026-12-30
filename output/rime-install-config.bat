rem Location of download cache
rem set download_cache_dir=%TEMP%

rem Do not update packages; only download missing files.
rem CAUTION: may suffer from incomplete downloads.
rem set no_update=1

rem Rime configuration manager and downloaded packages
set plum_dir=%APPDATA%\plum

rem Location of Rime user directory (default: %APPDATA%\Hare)
set "rime_dir="
call :hare_resolve_user_dir
goto :hare_after_user_dir

:hare_resolve_user_dir
setlocal disabledelayedexpansion
set "hare_reg_subkey=SOFTWARE\Rime\Hare"
if defined HARE_RIME_REG_SUBKEY set "hare_reg_subkey=%HARE_RIME_REG_SUBKEY%"
set "hare_ps_status="
set "hare_ps_value="
for /f "usebackq tokens=1* delims==" %%a in (`powershell.exe -NoProfile -Command "$ErrorActionPreference='Stop'; function Test-SafeAbsPath([string]$p) { if ([string]::IsNullOrWhiteSpace($p)) { return $false }; if ($p.IndexOf([char]33) -ge 0 -or $p.IndexOf([char]34) -ge 0) { return $false }; foreach ($c in $p.ToCharArray()) { if ([int]$c -lt 32) { return $false } }; return ($p -match '^[A-Za-z]:\\') -or ($p -match '^\\\\[^\\]+\\[^\\]+') }; function Emit-Default { if ([string]::IsNullOrWhiteSpace($env:APPDATA)) { 'STATUS=NOAPPDATA'; return }; $def = Join-Path $env:APPDATA 'Hare'; if (Test-SafeAbsPath $def) { 'STATUS=OK'; 'VALUE=' + $def } else { 'STATUS=BADPATH' } }; try { $k=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey($env:hare_reg_subkey); if ($null -eq $k) { Emit-Default; exit 0 }; $names=$k.GetValueNames(); if ($names -notcontains 'RimeUserDir') { Emit-Default; exit 0 }; $kind=$k.GetValueKind('RimeUserDir'); $raw=$k.GetValue('RimeUserDir', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames); if ($kind -eq [Microsoft.Win32.RegistryValueKind]::String) { if ([string]::IsNullOrEmpty($raw)) { Emit-Default } elseif (Test-SafeAbsPath $raw) { 'STATUS=OK'; 'VALUE=' + $raw } else { 'STATUS=BADPATH' } } elseif ($kind -eq [Microsoft.Win32.RegistryValueKind]::ExpandString) { if ([string]::IsNullOrEmpty($raw)) { Emit-Default } else { $exp=[Environment]::ExpandEnvironmentVariables($raw); if (Test-SafeAbsPath $exp) { 'STATUS=OK'; 'VALUE=' + $exp } else { 'STATUS=BADPATH' } } } else { 'STATUS=BADTYPE'; 'VALUE=' + $kind } } catch { 'STATUS=ERROR' }"`) do (
  if "%%a"=="STATUS" set "hare_ps_status=%%b"
  if "%%a"=="VALUE" set "hare_ps_value=%%b"
)
if "%hare_ps_status%"=="OK" goto :hare_use_value
if "%hare_ps_status%"=="BADTYPE" goto :hare_err_badtype
if "%hare_ps_status%"=="BADPATH" goto :hare_err_badpath
if "%hare_ps_status%"=="NOAPPDATA" goto :hare_err_noappdata
echo ERROR: Failed to read HKCU\%hare_reg_subkey%\RimeUserDir. 1>&2
endlocal
set "rime_dir="
exit 1

:hare_err_badtype
echo ERROR: Unsupported registry type %hare_ps_value% for HKCU\%hare_reg_subkey%\RimeUserDir. 1>&2
endlocal
set "rime_dir="
exit 1

:hare_err_badpath
echo ERROR: Invalid or unsupported Hare user directory in HKCU\%hare_reg_subkey%\RimeUserDir (must be an absolute path without '!' or quotes). 1>&2
endlocal
set "rime_dir="
exit 1

:hare_err_noappdata
echo ERROR: APPDATA is not set; cannot resolve default Hare user directory. 1>&2
endlocal
set "rime_dir="
exit 1

:hare_use_value
if "%hare_ps_value%"=="" goto :hare_err_badpath
for /f "delims=" %%R in ("%hare_ps_value%") do (
  endlocal
  set "rime_dir=%%R"
)
if "%rime_dir%"=="" (
  echo ERROR: Failed to resolve Hare user directory. 1>&2
  exit 1
)
exit /b 0

:hare_after_user_dir

rem Disable /plum/ bash script; use batch installer only.
rem set use_plum=0

rem set git version as 2.45.1
set git_version=2.45.1

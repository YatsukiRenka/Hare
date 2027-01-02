#!/usr/bin/env pwsh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka
# Unified single-entry build and verification runner for Hare.

param(
  [switch]$Fast,
  [switch]$Full,
  [switch]$Stress,
  [switch]$InstallerOnly,
  [switch]$NoInstaller,
  [switch]$Changed,
  [ValidateSet('', 'x64', 'Win32', 'Both')]
  [string]$Arch = '',
  [string[]]$Suite = @(),
  [string]$Case = '',
  [switch]$NoBuild,
  [int]$MsBuildProcs = 2,
  [int]$ClMpCount = 4
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$tempDir = Join-Path $repoRoot '.temp'
$timings = New-Object System.Collections.Generic.List[object]
$exitCode = 0

function Write-PowerStatusBanner {
  $batteries = @(Get-CimInstance -ClassName Win32_Battery -ErrorAction SilentlyContinue)
  if ($batteries.Count -eq 0) {
    Write-Host '[INFO] Power status: AC Power (no battery detected)'
    return
  }
  $onBattery = $false
  $parts = @()
  foreach ($b in $batteries) {
    if ($b.BatteryStatus -in @(1, 4, 5)) {
      $onBattery = $true
    }
    $parts += "$($b.EstimatedChargeRemaining)% status=$($b.BatteryStatus)"
  }
  $detail = $parts -join ', '
  if ($onBattery) {
    Write-Host "[WARN] Power status: ON BATTERY ($detail) - C++ builds are ~3.4x slower than on AC power!" -ForegroundColor Yellow
  } else {
    Write-Host "[INFO] Power status: AC Power (battery $detail)"
  }
}

function Invoke-TimedStep {
  param(
    [Parameter(Mandatory = $true)][string]$Name,
    [Parameter(Mandatory = $true)][scriptblock]$Action
  )
  Write-Host "`n=== [$Name] ===" -ForegroundColor Cyan
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $global:LASTEXITCODE = 0
  $code = 0
  try {
    & $Action
    if ($null -ne $LASTEXITCODE) {
      $code = [int]$LASTEXITCODE
    }
  } catch {
    Write-Host "[ERROR] $Name threw: $($_.Exception.Message)" -ForegroundColor Red
    $code = if ($LASTEXITCODE -ne 0) { [int]$LASTEXITCODE } else { 1 }
  } finally {
    $sw.Stop()
    $timings.Add([PSCustomObject]@{
      Step     = $Name
      Seconds  = [Math]::Round($sw.Elapsed.TotalSeconds, 2)
      ExitCode = $code
    })
  }
  if ($code -ne 0) {
    Write-Host "[FAIL] $Name exited with code $code ($([Math]::Round($sw.Elapsed.TotalSeconds, 2)) s)" -ForegroundColor Red
    $script:exitCode = $code
    throw "__HARE_STEP_FAILED__:$code"
  }
  Write-Host "[OK] $Name ($([Math]::Round($sw.Elapsed.TotalSeconds, 2)) s)" -ForegroundColor Green
}

function Clear-ConflictingEnvVars {
  $blocked = @('NoDefaultCurrentDirectoryInExePath', 'http_proxy', 'https_proxy')
  $names = @([Environment]::GetEnvironmentVariables('Process').Keys)
  foreach ($name in $names) {
    foreach ($b in $blocked) {
      if ([string]::Equals($name, $b, [System.StringComparison]::OrdinalIgnoreCase)) {
        [Environment]::SetEnvironmentVariable($name, [NullString]::Value, 'Process')
      }
    }
  }
}

function Resolve-TrackFileAccess {
  param([string]$Override = $env:HARE_TRACK_FILE_ACCESS)
  if ([string]::IsNullOrWhiteSpace($Override)) {
    return 'true'
  }
  switch ($Override.Trim().ToLowerInvariant()) {
    'true'  { return 'true' }
    '1'     { return 'true' }
    'false' { return 'false' }
    '0'     { return 'false' }
    default {
      throw "Invalid HARE_TRACK_FILE_ACCESS='$Override' (expected true, false, 1, or 0)."
    }
  }
}

function Initialize-BaseEnvironment {
  if (-not (Test-Path -LiteralPath $tempDir)) {
    New-Item -ItemType Directory -Path $tempDir -Force | Out-Null
  }
  Clear-ConflictingEnvVars
  $env:TEMP = $tempDir
  $env:TMP = $tempDir
  $env:TrackFileAccess = Resolve-TrackFileAccess
  $env:HARE_MSBUILD_PROCS = "$MsBuildProcs"
  $env:HARE_CL_MP_COUNT = "$ClMpCount"
  if ($Stress) {
    $env:HARE_TEST_STRESS = '1'
  } else {
    [Environment]::SetEnvironmentVariable('HARE_TEST_STRESS', [NullString]::Value, 'Process')
  }
}

function Import-VsEnvironment {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  if (-not (Test-Path -LiteralPath $vswhere)) {
    throw "vswhere.exe not found at $vswhere"
  }
  $vsPath = $null
  $candidates = @(& $vswhere -all -prerelease -products * -sort -property installationPath)
  if ($LASTEXITCODE -ne 0) {
    throw "vswhere.exe failed with exit code $LASTEXITCODE"
  }
  foreach ($cand in $candidates) {
    if ([string]::IsNullOrWhiteSpace($cand)) { continue }
    $atlMatches = @(Get-ChildItem -Path (Join-Path $cand 'VC\Tools\MSVC\*\atlmfc\include\atlbase.h') -ErrorAction SilentlyContinue)
    if ($atlMatches.Count -gt 0) {
      $vsPath = $cand
      break
    }
  }
  if (-not $vsPath) {
    throw 'No Visual Studio installation with C++ ATL headers (atlbase.h) was found.'
  }
  Write-Host "[INFO] Using Visual Studio at $vsPath"

  $vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvarsall.bat'
  $marker = '===HARE_ENV_START==='
  $cmdLine = "call `"$repoRoot\env.bat`" && call `"$vcvars`" x64 && echo $marker&& set"
  $output = @(& cmd.exe /d /c $cmdLine)
  if ($LASTEXITCODE -ne 0) {
    throw "Failed to initialize VS x64 environment (exit $LASTEXITCODE)"
  }
  $started = $false
  $blocked = @('NoDefaultCurrentDirectoryInExePath', 'http_proxy', 'https_proxy')
  foreach ($line in $output) {
    if (-not $started) {
      if ($line.Trim() -eq $marker) { $started = $true }
      continue
    }
    if ($line -match '^([^=]+)=(.*)$') {
      $k = $Matches[1]
      $v = $Matches[2]
      $skip = $false
      foreach ($b in $blocked) {
        if ([string]::Equals($k, $b, [System.StringComparison]::OrdinalIgnoreCase)) {
          $skip = $true
          break
        }
      }
      if (-not $skip) {
        [Environment]::SetEnvironmentVariable($k, $v, 'Process')
      }
    }
  }
  if (-not $started) {
    throw 'VS environment capture marker was not found.'
  }
  Initialize-BaseEnvironment
}

function Resolve-VersionAndRenderProps {
  param([ValidateSet('build', 'numeric')][string]$Mode)
  $hvArgs = if ($Mode -eq 'numeric') { ' numeric' } else { '' }
  $marker = '===HARE_VER_START==='
  $propsList = 'BOOST_ROOT PLATFORM_TOOLSET VERSION_MAJOR VERSION_MINOR VERSION_PATCH WEASEL_BUILD PRODUCT_VERSION FILE_VERSION'
  $cmdLine = "call `"$repoRoot\env.bat`" && call `"$repoRoot\tools\hare-version.bat`"$hvArgs && echo $marker&& set VERSION_ && set WEASEL_ && set FILE_VERSION && set PRODUCT_VERSION && cscript.exe //nologo `"$repoRoot\render.js`" `"$repoRoot\weasel.props`" $propsList && cscript.exe //nologo `"$repoRoot\render.js`" `"$repoRoot\include\HareBuildVersion.h`" PRODUCT_VERSION"
  $output = @(& cmd.exe /d /c $cmdLine)
  $code = $LASTEXITCODE
  $started = $false
  foreach ($line in $output) {
    if (-not $started) {
      if ($line.Trim() -eq $marker) { $started = $true; continue }
      Write-Host $line
      continue
    }
    if ($line -match '^(VERSION_MAJOR|VERSION_MINOR|VERSION_PATCH|WEASEL_VERSION|WEASEL_BUILD|FILE_VERSION|PRODUCT_VERSION)=(.*)$') {
      [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    } else {
      Write-Host $line
    }
  }
  if ($code -ne 0) {
    $global:LASTEXITCODE = $code
    throw "hare-version/render.js failed with exit code $code"
  }
  $global:LASTEXITCODE = 0
}

function Resolve-SuitesForChangedPaths {
  param([Parameter(Mandatory = $true)][string[]]$Paths)
  $allTestSuites = @('skins', 'import', 'symbols', 'stage9', 'cloud', 'slint', 'version')
  $picked = New-Object System.Collections.Generic.HashSet[string]([System.StringComparer]::OrdinalIgnoreCase)
  $fallbackAll = $false
  foreach ($p in $Paths) {
    if ($p -match '^(README\.md|CHANGELOG\.md|docs/|LICENSE\.txt$)') {
      continue
    } elseif ($p -match '^(VERSION$|tools/hare-version\.bat$|update/bump-version\.|test/TestHareVersion\.ps1$|output/install\.nsi$|render\.js$|weasel\.props\.template$)') {
      [void]$picked.Add('version')
    } elseif ($p -match '^(WeaselUI/|test/TestSkin|tools/test-skins\.bat$)') {
      [void]$picked.Add('skins')
    } elseif ($p -match '^WeaselDeployer/(SettingsSession|SettingsProduction|NativeSettingsWindow|SettingsBindings|SettingsDropTarget|PreviewImageAdapter)\.') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
      [void]$picked.Add('live')
    } elseif ($p -match '^WeaselDeployer/CloudSettingsController\.') {
      [void]$picked.Add('cloud')
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
    } elseif ($p -match '^WeaselDeployer/DictionaryController\.') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/SettingsRoute\.h$') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
      [void]$picked.Add('live')
    } elseif ($p -match '^WeaselDeployer/(Shortcut(Keys|Yaml|Settings)|ShortcutsSettingsController)\.') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/(Schemas|Plugins|Appearance|General)SettingsController\.') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/SkinsSettingsController\.') {
      [void]$picked.Add('skins')
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/ImportSettingsController\.') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/SettingsAppearance\.') {
      [void]$picked.Add('import')
      [void]$picked.Add('slint')
      [void]$picked.Add('live')
    } elseif ($p -match '^WeaselDeployer/Slint\.(props|targets)$') {
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
      [void]$picked.Add('live')
    } elseif ($p -match '^(WeaselDeployer/slint/|test/TestSettingsSlint/|tools/test-settings-slint\.ps1$|tools/build-slint\.(bat|ps1)$)') {
      [void]$picked.Add('slint')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/(Skin|Ssf)') {
      [void]$picked.Add('skins')
      [void]$picked.Add('stage9')
    } elseif ($p -match '^WeaselDeployer/WeaselDeployer\.') {
      [void]$picked.Add('stage9')
      [void]$picked.Add('slint')
      [void]$picked.Add('live')
    } elseif ($p -match '^(WeaselDeployer/(Cloud|S3Backend|WebDavBackend|WorkerBackend)|test/TestCloudSyncCore/|tools/test-cloud-sync\.bat$)') {
      [void]$picked.Add('cloud')
    } elseif ($p -match '^(WeaselDeployer/(UserDataImport|Import)|test/Test(SettingsCore|UserDataImport)/|tools/test-settings-import\.bat$)') {
      [void]$picked.Add('import')
    } elseif ($p -match '^(share/lua/hare/|test/TestSymbolCandidates/|tools/test-symbols\.bat$|tools/stage-hare-data\.bat$)') {
      [void]$picked.Add('symbols')
    } elseif ($p -match '^third_party/') {
      $fallbackAll = $true
    } elseif ($p -match '^WeaselDeployer/HareDeployerCore\.vcxproj$') {
      [void]$picked.Add('live')
      $fallbackAll = $true
    } elseif ($p -match '^WeaselDeployer/UserDictionaryService\.') {
      [void]$picked.Add('stage9')
    } elseif ($p -match '^(WeaselDeployer/|test/TestStage9Core/|tools/test-stage9\.bat$)') {
      [void]$picked.Add('stage9')
    } elseif ($p -match '^(WeaselTSF/|WeaselServer/|tools/test-post-install\.ps1$)') {
      [void]$picked.Add('live')
      $fallbackAll = $true
    } elseif ($p -match '^(WeaselSetup/|RimeWithWeasel/|WeaselIPC/|WeaselIPCServer/|include/|build\.bat$|weasel\.sln$|env\.bat|tools/verify-hare\.ps1$|\.vcxproj$)' -or $p -match '\.vcxproj$') {
      $fallbackAll = $true
    } else {
      $fallbackAll = $true
    }
  }
  if ($fallbackAll) {
    $suites = if ($picked.Contains('live')) { $allTestSuites + @('live') } else { $allTestSuites }
    return [PSCustomObject]@{ Suites = $suites; FallbackAll = $true }
  }
  return [PSCustomObject]@{ Suites = @($picked); FallbackAll = $false }
}

function Get-SuitesFromGitStatus {
  $lines = @(& git -C $repoRoot -c core.quotepath=false status --porcelain=v1 -uall)
  if ($LASTEXITCODE -ne 0) {
    throw "git status failed with exit code $LASTEXITCODE"
  }
  $allTestSuites = @('skins', 'import', 'symbols', 'stage9', 'cloud', 'slint', 'version')
  $paths = New-Object System.Collections.Generic.List[string]
  foreach ($line in $lines) {
    if ($line.Length -lt 4) { continue }
    $raw = $line.Substring(3)
    if ($raw -match '^(.*) -> (.*)$') {
      $paths.Add(($Matches[1] -replace '\\', '/').Trim('"'))
      $paths.Add(($Matches[2] -replace '\\', '/').Trim('"'))
    } else {
      $paths.Add(($raw -replace '\\', '/').Trim('"'))
    }
  }
  if ($paths.Count -eq 0) {
    Write-Host '[INFO] -Changed: working tree clean; defaulting to all test suites.'
    return $allTestSuites
  }
  $res = Resolve-SuitesForChangedPaths -Paths @($paths)
  if ($res.FallbackAll) {
    Write-Host "[INFO] -Changed: $($paths.Count) changed file(s) include shared/build/unknown paths; selecting all test suites."
    return $res.Suites
  }
  if ($res.Suites.Count -eq 0) {
    Write-Host "[INFO] -Changed: $($paths.Count) doc-only changed file(s); nothing to run."
  } else {
    Write-Host "[INFO] -Changed: $($paths.Count) changed file(s) -> suites: $($res.Suites -join ', ')"
  }
  return $res.Suites
}

function Invoke-TestExecutable {
  param(
    [Parameter(Mandatory = $true)][string]$Platform,
    [Parameter(Mandatory = $true)][string]$ExeName,
    [string[]]$ExtraArgs = @()
  )
  $exePath = Join-Path $repoRoot "msbuild\Release\$Platform\$ExeName"
  if (-not (Test-Path -LiteralPath $exePath)) {
    throw "Missing test executable: $exePath"
  }
  $binDir = if ($Platform -eq 'Win32') { Join-Path $repoRoot 'output\Win32' } else { Join-Path $repoRoot 'output' }
  $prevPath = $env:PATH
  $env:PATH = "$binDir;$prevPath"
  try {
    & $exePath @ExtraArgs
    if ($LASTEXITCODE -ne 0) {
      throw "$ExeName ($Platform) failed with exit code $LASTEXITCODE"
    }
  } finally {
    $env:PATH = $prevPath
  }
}

function Invoke-MsBuildSolution {
  param(
    [Parameter(Mandatory = $true)][string]$Platform,
    [Parameter(Mandatory = $true)][string]$TargetsArg
  )
  $mpArgs = @("/m:$MsBuildProcs", '/p:CL_MP=true', "/p:CL_MPCount=$ClMpCount", "/p:TrackFileAccess=$($env:TrackFileAccess)")
  & msbuild.exe (Join-Path $repoRoot 'weasel.sln') $TargetsArg /p:Configuration=Release "/p:Platform=$Platform" @mpArgs /nr:false /nologo /verbosity:minimal
  if ($LASTEXITCODE -ne 0) {
    throw "msbuild.exe ($Platform, $TargetsArg) failed with exit code $LASTEXITCODE"
  }
}

# --- Parameter Validation ---
if ($Fast -and $Full) {
  throw 'Cannot specify both -Fast and -Full.'
}
if ($InstallerOnly -and ($Full -or $NoBuild -or $Changed -or $Suite.Count -gt 0 -or $Case -ne '')) {
  throw '-InstallerOnly cannot be combined with -Full, -NoBuild, -Changed, -Suite, or -Case.'
}
if ($MsBuildProcs -lt 1 -or $ClMpCount -lt 1) {
  throw '-MsBuildProcs and -ClMpCount must be >= 1.'
}

$validSuites = @('all', 'skins', 'import', 'symbols', 'stage9', 'cloud', 'slint', 'version', 'product', 'live')
$requestedSuites = New-Object System.Collections.Generic.List[string]
foreach ($entry in $Suite) {
  foreach ($part in ($entry -split ',')) {
    $s = $part.Trim().ToLowerInvariant()
    if ($s -eq '') { continue }
    if ($validSuites -notcontains $s) {
      throw "Invalid -Suite value '$s'. Valid values: $($validSuites -join ', ')"
    }
    if (-not $requestedSuites.Contains($s)) {
      $requestedSuites.Add($s)
    }
  }
}

$mode = if ($InstallerOnly) { 'installer-only' } elseif ($Full) { 'full' } else { 'fast' }
if ($mode -eq 'full') {
  if ($Arch -eq '') { $Arch = 'Both' }
  if ($Arch -ne 'Both' -and -not $NoInstaller) {
    throw '-Full with -Arch x64 or Win32 requires -NoInstaller (installer packaging needs both architectures).'
  }
} elseif ($mode -eq 'fast') {
  if ($Arch -eq '') { $Arch = 'x64' }
}

$arches = if ($Arch -eq 'Both') { @('x64', 'Win32') } else { @($Arch) }
$buildBatArch = if ($Arch -eq 'Both') { 'both' } else { $Arch }

$allTestSuites = @('skins', 'import', 'symbols', 'stage9', 'cloud', 'slint', 'version')
$resolvedSuites = New-Object System.Collections.Generic.List[string]

function Add-UniqueSuite([string]$Name) {
  if (-not $resolvedSuites.Contains($Name)) {
    $resolvedSuites.Add($Name)
  }
}

if ($mode -eq 'fast') {
  if ($requestedSuites.Count -eq 0 -and -not $Changed) {
    foreach ($s in $allTestSuites) { Add-UniqueSuite $s }
  } else {
    foreach ($s in $requestedSuites) {
      if ($s -eq 'all') {
        foreach ($ts in $allTestSuites) { Add-UniqueSuite $ts }
      } else {
        Add-UniqueSuite $s
      }
    }
    if ($Changed) {
      foreach ($s in (Get-SuitesFromGitStatus)) { Add-UniqueSuite $s }
    }
  }
}

if ($Case -ne '') {
  if ($mode -ne 'fast') {
    throw '-Case is only supported in -Fast mode with -Suite stage9 or -Suite symbols.'
  }
  $hasStage9 = $resolvedSuites.Contains('stage9')
  $hasSymbols = $resolvedSuites.Contains('symbols')
  if (($hasStage9 -and $hasSymbols) -or (-not $hasStage9 -and -not $hasSymbols)) {
    throw '-Case requires exactly one of stage9 or symbols to be selected.'
  }
}

Push-Location $repoRoot
try {
  Write-PowerStatusBanner
  Initialize-BaseEnvironment

  $needsCppSuites = ($mode -eq 'full') -or ($resolvedSuites | Where-Object { $_ -in @('skins', 'import', 'symbols', 'stage9', 'cloud', 'slint') })
  $needsProductBuild = ($mode -eq 'fast') -and ($resolvedSuites.Contains('product') -or $resolvedSuites.Contains('live')) -and (-not $NoBuild)
  $needsVs = (-not $NoBuild) -and ($needsProductBuild -or $needsCppSuites) -and ($mode -ne 'installer-only')

  if ($needsVs) {
    Invoke-TimedStep -Name 'VS environment init' -Action { Import-VsEnvironment }
  }

  if ($mode -eq 'installer-only') {
    Invoke-TimedStep -Name 'build.bat installer-only' -Action {
      & cmd.exe /d /c "call `"$repoRoot\build.bat`" installer-only"
      if ($LASTEXITCODE -ne 0) { throw "build.bat installer-only failed (exit $LASTEXITCODE)" }
    }
  } elseif ($mode -eq 'full') {
    Invoke-TimedStep -Name 'Stage Hare Lua assets' -Action {
      & cmd.exe /d /c "call `"$repoRoot\tools\stage-hare-data.bat`""
      if ($LASTEXITCODE -ne 0) { throw "stage-hare-data.bat failed (exit $LASTEXITCODE)" }
    }
    Invoke-TimedStep -Name 'Resolve version & render version files (build)' -Action {
      Resolve-VersionAndRenderProps -Mode 'build'
    }
    if (-not $NoBuild) {
      $serverExe = Join-Path $repoRoot 'output\HareServer.exe'
      if (Test-Path -LiteralPath $serverExe) {
        Invoke-TimedStep -Name 'Stop running HareServer' -Action {
          & $serverExe /q
          if ($LASTEXITCODE -ne 0) {
            Write-Host "[INFO] HareServer /q exited $LASTEXITCODE (likely not running)"
            $global:LASTEXITCODE = 0
          }
        }
      }
      foreach ($p in $arches) {
        Invoke-TimedStep -Name "MSBuild weasel.sln ($p Release)" -Action {
          Invoke-MsBuildSolution -Platform $p -TargetsArg '/t:Build'
        }
      }
    }
    $slintShotDir = Join-Path $repoRoot '.temp\settings-slint'
    $fullExes = @(
      'TestSkinCore.exe',
      'TestSkinRender.exe',
      'TestSettingsCore.exe',
      'TestUserDataImport.exe',
      'TestSymbolCandidates.exe',
      'TestStage9Core.exe',
      'TestCloudSyncCore.exe',
      'TestSettingsSlint.exe'
    )
    foreach ($p in $arches) {
      foreach ($exe in $fullExes) {
        $extra = @()
        if ($exe -eq 'TestSkinRender.exe' -and $Stress) { $extra = @('--stress') }
        if ($exe -eq 'TestSettingsSlint.exe') { $extra = @('--out', (Join-Path $slintShotDir $p)) }
        Invoke-TimedStep -Name "Run $exe ($p)" -Action {
          Invoke-TestExecutable -Platform $p -ExeName $exe -ExtraArgs $extra
        }
      }
    }
    Invoke-TimedStep -Name "PE isolation & manifest audit ($Arch)" -Action {
      & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'tools\test-settings-slint.ps1') -Arch $Arch -OutDir $slintShotDir
      if ($LASTEXITCODE -ne 0) { throw "test-settings-slint.ps1 failed (exit $LASTEXITCODE)" }
    }
    Invoke-TimedStep -Name 'TestHareVersion.ps1' -Action {
      & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'test\TestHareVersion.ps1')
      if ($LASTEXITCODE -ne 0) { throw "TestHareVersion.ps1 failed (exit $LASTEXITCODE)" }
    }
    Invoke-TimedStep -Name "Live post-build smoke ($Arch)" -Action {
      & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'tools\test-post-install.ps1') -Mode Build -Arch $Arch -Repetitions 3
      if ($LASTEXITCODE -ne 0) { throw "test-post-install.ps1 failed (exit $LASTEXITCODE)" }
    }
    if (-not $NoInstaller) {
      Invoke-TimedStep -Name 'build.bat installer-only' -Action {
        & cmd.exe /d /c "call `"$repoRoot\build.bat`" installer-only"
        if ($LASTEXITCODE -ne 0) { throw "build.bat installer-only failed (exit $LASTEXITCODE)" }
      }
    }
  } else {
    if ($resolvedSuites.Count -eq 0) {
      Write-Host '[INFO] No suites selected to run.'
    } else {
      if ($resolvedSuites.Contains('symbols') -or $resolvedSuites.Contains('stage9') -or $resolvedSuites.Contains('product') -or $resolvedSuites.Contains('live')) {
        Invoke-TimedStep -Name 'Stage Hare Lua assets' -Action {
          & cmd.exe /d /c "call `"$repoRoot\tools\stage-hare-data.bat`""
          if ($LASTEXITCODE -ne 0) { throw "stage-hare-data.bat failed (exit $LASTEXITCODE)" }
        }
      }

      if ($needsProductBuild) {
        Invoke-TimedStep -Name "build.bat product-only ($buildBatArch)" -Action {
          $prevArch = $env:HARE_ARCH
          $env:HARE_ARCH = $buildBatArch
          try {
            & cmd.exe /d /c "call `"$repoRoot\build.bat`""
            if ($LASTEXITCODE -ne 0) { throw "build.bat failed (exit $LASTEXITCODE)" }
          } finally {
            $restoreArch = if ($null -eq $prevArch) { [NullString]::Value } else { $prevArch }
            [Environment]::SetEnvironmentVariable('HARE_ARCH', $restoreArch, 'Process')
          }
        }
      }

      $cppSelected = @($resolvedSuites | Where-Object { $_ -in @('skins', 'import', 'symbols', 'stage9', 'cloud', 'slint') })
      if ($cppSelected.Count -gt 0) {
        if (-not $NoBuild) {
          $verMode = 'build'
          Invoke-TimedStep -Name "Resolve version & render version files ($verMode)" -Action {
            Resolve-VersionAndRenderProps -Mode $verMode
          }
          $targets = New-Object System.Collections.Generic.List[string]
          foreach ($s in $cppSelected) {
            switch ($s) {
              'skins'   { $targets.Add('TestSkinCore'); $targets.Add('TestSkinRender') }
              'import'  { $targets.Add('TestSettingsCore'); $targets.Add('TestUserDataImport') }
              'symbols' { $targets.Add('TestSymbolCandidates') }
              'stage9'  { $targets.Add('TestStage9Core') }
              'cloud'   { $targets.Add('TestCloudSyncCore') }
              'slint'   { $targets.Add('TestSettingsSlint') }
            }
          }
          $targetArg = '/t:' + ($targets -join ';')
          foreach ($p in $arches) {
            Invoke-TimedStep -Name "MSBuild $targetArg ($p Release)" -Action {
              Invoke-MsBuildSolution -Platform $p -TargetsArg $targetArg
            }
          }
        }

        $slintShotDir = Join-Path $repoRoot '.temp\settings-slint'
        foreach ($p in $arches) {
          foreach ($s in $cppSelected) {
            switch ($s) {
              'skins' {
                Invoke-TimedStep -Name "Run TestSkinCore.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestSkinCore.exe'
                }
                $extra = if ($Stress) { @('--stress') } else { @() }
                Invoke-TimedStep -Name "Run TestSkinRender.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestSkinRender.exe' -ExtraArgs $extra
                }
              }
              'import' {
                Invoke-TimedStep -Name "Run TestSettingsCore.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestSettingsCore.exe'
                }
                Invoke-TimedStep -Name "Run TestUserDataImport.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestUserDataImport.exe'
                }
              }
              'symbols' {
                $extra = if ($Case -ne '') { @('--subcase', $Case) } else { @() }
                Invoke-TimedStep -Name "Run TestSymbolCandidates.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestSymbolCandidates.exe' -ExtraArgs $extra
                }
              }
              'stage9' {
                $extra = if ($Case -ne '') { @('--case', $Case) } else { @() }
                Invoke-TimedStep -Name "Run TestStage9Core.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestStage9Core.exe' -ExtraArgs $extra
                }
              }
              'cloud' {
                Invoke-TimedStep -Name "Run TestCloudSyncCore.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestCloudSyncCore.exe'
                }
              }
              'slint' {
                Invoke-TimedStep -Name "Run TestSettingsSlint.exe ($p)" -Action {
                  Invoke-TestExecutable -Platform $p -ExeName 'TestSettingsSlint.exe' -ExtraArgs @('--out', (Join-Path $slintShotDir $p))
                }
              }
            }
          }
        }
      }

      if ($resolvedSuites.Contains('version')) {
        Invoke-TimedStep -Name 'TestHareVersion.ps1' -Action {
          & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'test\TestHareVersion.ps1')
          if ($LASTEXITCODE -ne 0) { throw "TestHareVersion.ps1 failed (exit $LASTEXITCODE)" }
        }
      }

      if ($resolvedSuites.Contains('live')) {
        Invoke-TimedStep -Name "Live post-build smoke ($Arch)" -Action {
          & pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repoRoot 'tools\test-post-install.ps1') -Mode Build -Arch $Arch -Repetitions 2
          if ($LASTEXITCODE -ne 0) { throw "test-post-install.ps1 failed (exit $LASTEXITCODE)" }
        }
      }
    }
  }
} catch {
  if ($_.Exception.Message -notlike '__HARE_STEP_FAILED__:*') {
    Write-Host "[ERROR] $($_.Exception.Message)" -ForegroundColor Red
    if ($exitCode -eq 0) { $exitCode = 1 }
  }
} finally {
  Pop-Location
  if ($timings.Count -gt 0) {
    Write-Host "`n=== Timing Summary ===" -ForegroundColor Cyan
    $total = 0.0
    foreach ($t in $timings) {
      $total += $t.Seconds
      $status = if ($t.ExitCode -eq 0) { 'PASS' } else { "FAIL($($t.ExitCode))" }
      Write-Host ("  {0,-52} {1,7:N2} s  {2}" -f $t.Step, $t.Seconds, $status)
    }
    Write-Host ("  {0,-52} {1,7:N2} s" -f 'TOTAL', $total)
  }
}

exit $exitCode

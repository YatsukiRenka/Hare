#!/usr/bin/env pwsh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka
# Isolated automated verification for Wave E:
# 1. tools/hare-version.bat (all modes, tag rules, overrides, invalid rejection)
# 2. update/bump-version.ps1 (numeric semver compare, non-destructive, opt-in commit/tag)
# 3. update/bump-version.sh (bash syntax check + isolated execution when bash available)
# 4. test/TestWeaselUpgrade.ps1 (AST parse, parameter contract, runner guard)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$tempRoot = Join-Path $repoRoot ('.temp\wave-e-test-' + $PID + '-' + [DateTime]::UtcNow.Ticks)
$recycleScript = Join-Path $HOME '.claude\hooks\recycle.ps1'
$passed = 0
$failed = 0

function Assert-True([bool]$Condition, [string]$Message) {
  if (-not $Condition) {
    throw "ASSERT FAILED: $Message"
  }
}

function Run-Check([string]$Name, [scriptblock]$Body) {
  try {
    & $Body
    Write-Output "[PASS] $Name"
    $script:passed++
  } catch {
    Write-Output "[FAIL] $Name -> $($_.Exception.Message)"
    $script:failed++
  }
}

function Invoke-HareVersion {
  param(
    [string]$WorkDir,
    [string]$Mode = '',
    [hashtable]$EnvVars = @{}
  )
  $psi = New-Object Diagnostics.ProcessStartInfo
  $psi.FileName = 'cmd.exe'
  $modeArg = if ($Mode -ne '') { " $Mode" } else { '' }
  $helper = Join-Path $repoRoot 'tools\hare-version.bat'
  $psi.Arguments = "/d /c call `"$helper`"$modeArg && echo OUT_MAJ=%VERSION_MAJOR% && echo OUT_MIN=%VERSION_MINOR% && echo OUT_PAT=%VERSION_PATCH% && echo OUT_WV=%WEASEL_VERSION% && echo OUT_WB=%WEASEL_BUILD% && echo OUT_FV=%FILE_VERSION% && echo OUT_PV=%PRODUCT_VERSION%"
  # Need delayed expansion off; cmd evaluates %VAR% at line parse time unless separate call.
  $wrapper = Join-Path $tempRoot ('hv-wrap-' + [guid]::NewGuid().ToString('N') + '.bat')
  $lines = @(
    '@echo off'
    'set "VERSION_MAJOR="'
    'set "VERSION_MINOR="'
    'set "VERSION_PATCH="'
    'set "WEASEL_VERSION="'
    'set "WEASEL_BUILD="'
    'set "FILE_VERSION="'
    'set "PRODUCT_VERSION="'
    'set "RELEASE_BUILD="'
    'set "WEASEL_ROOT="'
  )
  foreach ($kv in $EnvVars.GetEnumerator()) {
    $lines += ('set "' + $kv.Key + '=' + $kv.Value + '"')
  }
  $lines += ('call "' + $helper + '"' + $modeArg)
  $lines += 'if errorlevel 1 exit /b 1'
  $lines += 'echo OUT_MAJ=%VERSION_MAJOR%'
  $lines += 'echo OUT_MIN=%VERSION_MINOR%'
  $lines += 'echo OUT_PAT=%VERSION_PATCH%'
  $lines += 'echo OUT_WV=%WEASEL_VERSION%'
  $lines += 'echo OUT_WB=%WEASEL_BUILD%'
  $lines += 'echo OUT_FV=%FILE_VERSION%'
  $lines += 'echo OUT_PV=%PRODUCT_VERSION%'
  [IO.File]::WriteAllText($wrapper, ($lines -join "`r`n") + "`r`n", [Text.Encoding]::ASCII)

  $psi.Arguments = "/d /c `"$wrapper`""
  $psi.WorkingDirectory = $WorkDir
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $p = [Diagnostics.Process]::Start($psi)
  $stdout = $p.StandardOutput.ReadToEnd()
  $stderr = $p.StandardError.ReadToEnd()
  $p.WaitForExit()
  $map = @{}
  foreach ($line in ($stdout -split "`r?`n")) {
    if ($line -match '^(OUT_[A-Z]+)=(.*)$') {
      $map[$matches[1]] = $matches[2]
    }
  }
  return @{
    ExitCode = $p.ExitCode
    Stdout   = $stdout
    Stderr   = $stderr
    Vars     = $map
  }
}

function Init-TempGitRepo([string]$Dir, [string]$VersionText = "0.1.0`n") {
  New-Item -ItemType Directory -Path $Dir -Force | Out-Null
  [IO.File]::WriteAllText((Join-Path $Dir 'VERSION'), $VersionText, [Text.Encoding]::ASCII)
  [IO.File]::WriteAllText((Join-Path $Dir 'weasel.sln'), "stub`n", [Text.Encoding]::ASCII)
  $updDir = Join-Path $Dir 'update'
  New-Item -ItemType Directory -Path $updDir -Force | Out-Null
  [IO.File]::WriteAllText((Join-Path $updDir 'appcast.xml'), "<rss>upstream-0.18.0</rss>`n", [Text.Encoding]::ASCII)
  [IO.File]::WriteAllText((Join-Path $updDir 'testing-appcast.xml'), "<rss>testing-0.18.0</rss>`n", [Text.Encoding]::ASCII)
  Push-Location $Dir
  try {
    & git init -q | Out-Null
    & git config user.name 'Hare Test' | Out-Null
    & git config user.email 'test@example.invalid' | Out-Null
    & git add -A | Out-Null
    & git commit -q -m 'init' | Out-Null
    $hash = (& git rev-parse --short HEAD).Trim()
    return $hash
  } finally {
    Pop-Location
  }
}

function Add-TempCommit([string]$Dir, [string]$FileName, [string]$Content, [string]$Msg) {
  Push-Location $Dir
  try {
    [IO.File]::WriteAllText((Join-Path $Dir $FileName), $Content, [Text.Encoding]::ASCII)
    & git add -- $FileName | Out-Null
    & git commit -q -m $Msg | Out-Null
    return (& git rev-parse --short HEAD).Trim()
  } finally {
    Pop-Location
  }
}

New-Item -ItemType Directory -Path $tempRoot -Force | Out-Null
try {
  # 1. tools/hare-version.bat tests
  Run-Check 'hare-version: dev no-tag' {
    $d = Join-Path $tempRoot 'hv-notag'
    $h = Init-TempGitRepo $d
    $r = Invoke-HareVersion -WorkDir $d
    Assert-True ($r.ExitCode -eq 0) "exit=$($r.ExitCode) $($r.Stdout)$($r.Stderr)"
    Assert-True ($r.Vars.OUT_WV -eq '0.1.0') "WV=$($r.Vars.OUT_WV)"
    Assert-True ($r.Vars.OUT_WB -eq '0') "WB=$($r.Vars.OUT_WB)"
    Assert-True ($r.Vars.OUT_FV -eq '0.1.0.0') "FV=$($r.Vars.OUT_FV)"
    Assert-True ($r.Vars.OUT_PV -eq "0.1.0.0.$h") "PV=$($r.Vars.OUT_PV) expected 0.1.0.0.$h"
  }

  Run-Check 'hare-version: exact reachable tag + 3 commits + release mode + numeric mode' {
    $d = Join-Path $tempRoot 'hv-tag'
    $h0 = Init-TempGitRepo $d
    Push-Location $d
    try { & git tag -a '0.1.0' -m 'v0.1.0' | Out-Null } finally { Pop-Location }

    $rAtTag = Invoke-HareVersion -WorkDir $d
    Assert-True ($rAtTag.ExitCode -eq 0) "at-tag exit=$($rAtTag.ExitCode)"
    Assert-True ($rAtTag.Vars.OUT_WB -eq '0') "at-tag WB=$($rAtTag.Vars.OUT_WB)"
    Assert-True ($rAtTag.Vars.OUT_PV -eq "0.1.0.0.$h0") "at-tag PV=$($rAtTag.Vars.OUT_PV)"

    $rRelAtTag = Invoke-HareVersion -WorkDir $d -EnvVars @{ RELEASE_BUILD = '1' }
    Assert-True ($rRelAtTag.ExitCode -eq 0) "rel exit=$($rRelAtTag.ExitCode)"
    Assert-True ($rRelAtTag.Vars.OUT_FV -eq '0.1.0.0') "rel FV=$($rRelAtTag.Vars.OUT_FV)"
    Assert-True ($rRelAtTag.Vars.OUT_PV -eq '0.1.0.0') "rel PV=$($rRelAtTag.Vars.OUT_PV)"

    [void](Add-TempCommit $d 'a.txt' '1' 'c1')
    [void](Add-TempCommit $d 'b.txt' '2' 'c2')
    $h3 = Add-TempCommit $d 'c.txt' '3' 'c3'

    $r3 = Invoke-HareVersion -WorkDir $d
    Assert-True ($r3.ExitCode -eq 0) "c3 exit=$($r3.ExitCode)"
    Assert-True ($r3.Vars.OUT_WB -eq '3') "c3 WB=$($r3.Vars.OUT_WB)"
    Assert-True ($r3.Vars.OUT_FV -eq '0.1.0.3') "c3 FV=$($r3.Vars.OUT_FV)"
    Assert-True ($r3.Vars.OUT_PV -eq "0.1.0.3.$h3") "c3 PV=$($r3.Vars.OUT_PV)"

    $rRel3 = Invoke-HareVersion -WorkDir $d -EnvVars @{ RELEASE_BUILD = '1' }
    Assert-True ($rRel3.ExitCode -eq 0 -and $rRel3.Vars.OUT_PV -eq '0.1.0.3') "rel3 PV=$($rRel3.Vars.OUT_PV)"

    $rNum = Invoke-HareVersion -WorkDir $d -Mode 'numeric'
    Assert-True ($rNum.ExitCode -eq 0 -and $rNum.Vars.OUT_WB -eq '0' -and $rNum.Vars.OUT_FV -eq '0.1.0.0' -and $rNum.Vars.OUT_PV -eq '0.1.0.0') "num=$($rNum.Stdout)"

    $rExp = Invoke-HareVersion -WorkDir $d -EnvVars @{ WEASEL_BUILD = '42' }
    Assert-True ($rExp.ExitCode -eq 0 -and $rExp.Vars.OUT_WB -eq '42' -and $rExp.Vars.OUT_FV -eq '0.1.0.42' -and $rExp.Vars.OUT_PV -eq "0.1.0.42.$h3") "exp=$($rExp.Stdout)"

    $rPatch = Invoke-HareVersion -WorkDir $d -EnvVars @{ VERSION_PATCH = '9' }
    Assert-True ($rPatch.ExitCode -eq 0 -and $rPatch.Vars.OUT_WV -eq '0.1.9' -and $rPatch.Vars.OUT_WB -eq '0') "patch=$($rPatch.Stdout)"

    $rWv = Invoke-HareVersion -WorkDir $d -EnvVars @{ WEASEL_VERSION = '0.2.3' }
    Assert-True ($rWv.ExitCode -eq 0 -and $rWv.Vars.OUT_WV -eq '0.2.3' -and $rWv.Vars.OUT_MAJ -eq '0' -and $rWv.Vars.OUT_MIN -eq '2' -and $rWv.Vars.OUT_PAT -eq '3' -and $rWv.Vars.OUT_WB -eq '0') "wv=$($rWv.Stdout)"
  }

  Run-Check 'hare-version: unreachable & substring tags ignored' {
    $d = Join-Path $tempRoot 'hv-badtags'
    [void](Init-TempGitRepo $d)
    Push-Location $d
    try {
      & git tag '10.1.0' | Out-Null
      & git tag '0.1.0-rc1' | Out-Null
      & git tag 'v0.1.0' | Out-Null
      & git checkout -q -b side | Out-Null
      [IO.File]::WriteAllText((Join-Path $d 'side.txt'), 's', [Text.Encoding]::ASCII)
      & git add side.txt | Out-Null
      & git commit -q -m 'side' | Out-Null
      & git tag '0.1.0' | Out-Null
      & git checkout -q - | Out-Null
    } finally {
      Pop-Location
    }
    $h = (& git -C $d rev-parse --short HEAD).Trim()
    $r = Invoke-HareVersion -WorkDir $d
    Assert-True ($r.ExitCode -eq 0) "exit=$($r.ExitCode)"
    Assert-True ($r.Vars.OUT_WB -eq '0') "expected WB=0, got $($r.Vars.OUT_WB)"
    Assert-True ($r.Vars.OUT_PV -eq "0.1.0.0.$h") "PV=$($r.Vars.OUT_PV)"
  }

  Run-Check 'hare-version: non-git directory falls back cleanly' {
    $d = Join-Path $tempRoot 'hv-nogit'
    New-Item -ItemType Directory -Path $d -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $d 'VERSION'), "0.1.0`n", [Text.Encoding]::ASCII)
    $r = Invoke-HareVersion -WorkDir $d -EnvVars @{ GIT_CEILING_DIRECTORIES = $tempRoot }
    Assert-True ($r.ExitCode -eq 0) "exit=$($r.ExitCode)"
    Assert-True ($r.Vars.OUT_WV -eq '0.1.0' -and $r.Vars.OUT_WB -eq '0' -and $r.Vars.OUT_FV -eq '0.1.0.0' -and $r.Vars.OUT_PV -eq '0.1.0.0') "nogit=$($r.Stdout)"
  }

  Run-Check 'hare-version: invalid VERSION values and bad/conflicting env overrides rejected' {
    $badVersions = @('', '0.1', '0.1.0.0', 'v0.1.0', '0.1.65536', '0.-1.0', '0.01.0', '0.1.0-alpha', "0.1.0`n0.2.0")
    $idx = 0
    foreach ($bv in $badVersions) {
      $idx++
      $d = Join-Path $tempRoot "hv-invalid-$idx"
      New-Item -ItemType Directory -Path $d -Force | Out-Null
      [IO.File]::WriteAllText((Join-Path $d 'VERSION'), $bv, [Text.Encoding]::ASCII)
      $r = Invoke-HareVersion -WorkDir $d -Mode 'numeric'
      Assert-True ($r.ExitCode -ne 0) "expected failure for VERSION='$bv', got exit 0: $($r.Stdout)"
    }
    $dMiss = Join-Path $tempRoot 'hv-missing'
    New-Item -ItemType Directory -Path $dMiss -Force | Out-Null
    Assert-True ((Invoke-HareVersion -WorkDir $dMiss -Mode 'numeric' -EnvVars @{ WEASEL_ROOT = $dMiss }).ExitCode -ne 0) 'expected failure for missing VERSION'

    $dOk = Join-Path $tempRoot 'hv-ok-env'
    New-Item -ItemType Directory -Path $dOk -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $dOk 'VERSION'), "0.1.0`n", [Text.Encoding]::ASCII)
    foreach ($badEnv in @(
      @{ WEASEL_BUILD = '65536' },
      @{ WEASEL_BUILD = 'abc' },
      @{ VERSION_MAJOR = '-1' },
      @{ WEASEL_VERSION = '0.2.0'; VERSION_MINOR = '1' }
    )) {
      $r = Invoke-HareVersion -WorkDir $dOk -Mode 'numeric' -EnvVars $badEnv
      Assert-True ($r.ExitCode -ne 0) "expected failure for bad env override, got exit 0: $($r.Stdout)"
    }
  }

  # 2. update/bump-version.ps1 tests
  Run-Check 'bump-version.ps1: numeric compare, non-destructive, opt-in commit/tag' {
    $d = Join-Path $tempRoot 'bump-ps1'
    [void](Init-TempGitRepo $d "0.2.0`n")
    $bumpScript = Join-Path $repoRoot 'update\bump-version.ps1'
    $appcastHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $d 'update\appcast.xml')).Hash
    $testCastHash = (Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $d 'update\testing-appcast.xml')).Hash
    $dirtyFile = Join-Path $d 'weasel.sln'
    [IO.File]::WriteAllText($dirtyFile, "dirty-user-change`n", [Text.Encoding]::ASCII)

    Push-Location $d
    try {
      # Reject equal, downgrade, out-of-range, and -Tag without -Commit
      foreach ($argsList in @(
        @('-Version', '0.2.0'),
        @('-Version', '0.1.9'),
        @('-Version', '0.65536.0'),
        @('-Version', '0.10.0', '-Tag')
      )) {
        & pwsh -NoProfile -File $bumpScript @argsList *> $null
        Assert-True ($LASTEXITCODE -ne 0) "expected rejection for $($argsList -join ' ')"
      }
      Assert-True ([IO.File]::ReadAllText($dirtyFile, [Text.Encoding]::ASCII) -eq "dirty-user-change`n") 'dirty file was reverted!'
      Assert-True (([IO.File]::ReadAllText((Join-Path $d 'VERSION'), [Text.Encoding]::ASCII)).Trim() -eq '0.2.0') 'VERSION changed on rejected run'

      # Numeric compare 0.2.0 -> 0.10.0 succeeds without touching XML or creating commits/tags
      $commitsBefore = (& git rev-list --count HEAD).Trim()
      & pwsh -NoProfile -File $bumpScript -Version '0.10.0' | Out-Null
      Assert-True ($LASTEXITCODE -eq 0) '0.2.0 -> 0.10.0 should succeed'
      Assert-True (([IO.File]::ReadAllText((Join-Path $d 'VERSION'), [Text.Encoding]::ASCII)).Trim() -eq '0.10.0') 'VERSION not updated to 0.10.0'
      Assert-True ((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $d 'update\appcast.xml')).Hash -eq $appcastHash) 'appcast.xml changed!'
      Assert-True ((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $d 'update\testing-appcast.xml')).Hash -eq $testCastHash) 'testing-appcast.xml changed!'
      Assert-True ((& git rev-list --count HEAD).Trim() -eq $commitsBefore) 'unexpected auto-commit!'
      Assert-True (-not (& git tag)) 'unexpected auto-tag!'

      # Reject 0.10.0 -> 0.9.9 (numeric comparison)
      & pwsh -NoProfile -File $bumpScript -Version '0.9.9' *> $null
      Assert-True ($LASTEXITCODE -ne 0) '0.10.0 -> 0.9.9 should be rejected'

      # Explicit -Commit and -Commit -Tag
      & pwsh -NoProfile -File $bumpScript -Version '0.10.1' -Commit | Out-Null
      Assert-True ($LASTEXITCODE -eq 0) '-Commit failed'
      Assert-True ((& git rev-list --count HEAD).Trim() -eq ([int]$commitsBefore + 1).ToString()) 'expected +1 commit'
      Assert-True (-not (& git tag)) 'unexpected tag without -Tag'

      & pwsh -NoProfile -File $bumpScript -Version '0.11.0' -Commit -Tag | Out-Null
      Assert-True ($LASTEXITCODE -eq 0) '-Commit -Tag failed'
      Assert-True ((& git tag --list '0.11.0').Trim() -eq '0.11.0') 'missing tag 0.11.0'
      Assert-True ((& git cat-file -t 'refs/tags/0.11.0').Trim() -eq 'tag') 'expected annotated tag'
    } finally {
      Pop-Location
    }
  }

  # 3. update/bump-version.sh syntax and isolated test if bash exists
  Run-Check 'bump-version.sh: bash syntax and isolated check' {
    $gitBash = 'C:\Program Files\Git\bin\bash.exe'
    $bashExe = if (Test-Path -LiteralPath $gitBash) { $gitBash } else { $null }
    if ($null -eq $bashExe) {
      $bashCmd = Get-Command bash -ErrorAction SilentlyContinue
      if ($null -ne $bashCmd -and $bashCmd.Source -notlike '*\System32\bash.exe' -and $bashCmd.Source -notlike '*\WindowsApps\bash.exe') {
        $bashExe = $bashCmd.Source
      }
    }
    if ($null -eq $bashExe) {
      Write-Output '  (skipped: Git Bash not found)'
      return
    }
    $shPath = (Join-Path $repoRoot 'update\bump-version.sh') -replace '\\', '/'
    & $bashExe -n $shPath
    Assert-True ($LASTEXITCODE -eq 0) 'bash -n failed'
    $d = Join-Path $tempRoot 'bump-sh'
    [void](Init-TempGitRepo $d "0.2.0`n")
    Push-Location $d
    try {
      & $bashExe $shPath --version 0.10.0 | Out-Null
      Assert-True ($LASTEXITCODE -eq 0) 'bump-version.sh 0.2.0->0.10.0 failed'
      Assert-True (([IO.File]::ReadAllText((Join-Path $d 'VERSION'), [Text.Encoding]::ASCII)).Trim() -eq '0.10.0') 'VERSION mismatch after bash bump'
      Assert-True (-not (& git tag)) 'unexpected auto-tag from bash bump'
      & $bashExe $shPath --version 0.9.9 *> $null
      Assert-True ($LASTEXITCODE -ne 0) 'bash bump should reject 0.10.0->0.9.9'
    } finally {
      Pop-Location
    }
  }

  # 4. test/TestWeaselUpgrade.ps1 AST parse, parameter contract, and runner guard
  Run-Check 'TestWeaselUpgrade.ps1: AST parse, params, and disposable-runner guard' {
    $upgPath = Join-Path $repoRoot 'test\TestWeaselUpgrade.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($upgPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    $paramNames = @($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
    Assert-True ($paramNames -contains 'Installer') 'missing param -Installer'
    $upgText = [IO.File]::ReadAllText($upgPath, [Text.Encoding]::UTF8)
    Assert-True ($upgText.Contains('uninstall.exe') -and $upgText.Contains('_?=')) 'TestWeaselUpgrade.ps1 must invoke uninstall.exe synchronously with _?='
    $prevGa = $env:GITHUB_ACTIONS
    try {
      $env:GITHUB_ACTIONS = ''
      & pwsh -NoProfile -File $upgPath -Installer 'C:\nonexistent\hare-0.1.0.0-installer.exe' *> $null
      Assert-True ($LASTEXITCODE -ne 0) 'guard failed to reject non-CI runner'
    } finally {
      $env:GITHUB_ACTIONS = $prevGa
    }
  }

  # 5. output/install.nsi static safety audit (simplified clean install / uninstall)
  Run-Check 'install.nsi: static safety audit (no fragile jumps, no RMDir /r or CopyFiles, clean-install invariants)' {
    $nsiPath = Join-Path $repoRoot 'output\install.nsi'
    $nsi = [IO.File]::ReadAllText($nsiPath, [Text.Encoding]::UTF8)

    $relMatches = [regex]::Matches($nsi, '(?m)^\s*(IfErrors|IfSilent|StrCmp|IntCmp)\b.*\s[+-]\d+')
    Assert-True ($relMatches.Count -eq 0) ("found relative numeric jumps: " + (($relMatches | ForEach-Object { $_.Value.Trim() }) -join '; '))

    foreach ($forbidden in @('RMDir /r', 'CopyFiles', 'ValidateOldRoot', '${OrIf} $IsReinstall == "1"', 'Var IsReinstall')) {
      Assert-True (-not $nsi.Contains($forbidden)) "unexpected removed construct '$forbidden' in output/install.nsi"
    }

    foreach ($token in @(
      '!define WEASEL_VERSION 0.1.0',
      '!ifndef PRODUCT_VERSION',
      'VIProductVersion "${WEASEL_VERSION}.${WEASEL_BUILD}"',
      'LNKFORSETTING ${LANG_SIMPCHINESE} "【紫毫】紫毫设置"',
      'ExecWait ''"$INSTDIR\HareSetup.exe" $SetupMode'' $R0',
      'ExecWait ''"$INSTDIR\HareDeployer.exe" /deploy'' $R0',
      'File "slint_cpp.dll"',
      'File "VCRUNTIME140.dll"',
      'File "Win32\slint_cpp.dll"',
      'File "Win32\VCRUNTIME140.dll"',
      '${OrIfNot} ${FileExists} "$INSTDIR\slint_cpp.dll"',
      '${OrIfNot} ${FileExists} "$INSTDIR\VCRUNTIME140.dll"',
      'DeleteRegKey /ifempty HKLM SOFTWARE\Rime',
      'payload_failed:',
      'setup_failed:',
      'deploy_failed:',
      'UNINST_SETUP_FAILED',
      'ExecWait ''"$PLUGINSDIR\HareSetup.exe" /stop'' $R0',
      'ExecWait ''"$INSTDIR\HareSetup.exe" /stop'' $R0',
      'ExecWait ''"$INSTDIR\HareSetup.exe" /u'' $R0',
      'IfErrors uninst_setup_failed',
      'uninst_setup_failed:',
      'uninst_abort:',
      'uninst_setup_ok:',
      'Var SetupRebootRequired',
      '${If} $R0 == 3010',
      'SetErrorLevel 3010'
    )) {
      Assert-True ($nsi.Contains($token)) "missing required token '$token' in output/install.nsi"
    }

    $uninstStart = $nsi.IndexOf('Section "Uninstall"')
    Assert-True ($uninstStart -ge 0) 'missing Section "Uninstall"'
    $uninstSection = $nsi.Substring($uninstStart)
    $stopIdx = $uninstSection.IndexOf('ExecWait ''"$INSTDIR\HareSetup.exe" /stop'' $R0')
    $execIdx = $uninstSection.IndexOf('ExecWait ''"$INSTDIR\HareSetup.exe" /u'' $R0')
    $abortIdx = $uninstSection.IndexOf('Abort')
    $delRegIdx = $uninstSection.IndexOf('DeleteRegKey')
    Assert-True ($stopIdx -ge 0 -and $execIdx -gt $stopIdx) 'uninstaller must run HareSetup.exe /stop before HareSetup.exe /u'
    Assert-True ($execIdx -ge 0 -and $abortIdx -gt $execIdx -and $delRegIdx -gt $abortIdx) 'uninstaller must check HareSetup.exe /u exit code and Abort before DeleteRegKey'
    Assert-True ($uninstSection.IndexOf('SetErrorLevel 1') -gt $execIdx -and $uninstSection.IndexOf('SetErrorLevel 1') -lt $abortIdx) 'uninstaller must set errorlevel 1 before Abort'
  }

  # 6. render.js content-stable rewrite check
  Run-Check 'render.js: skips rewriting unchanged target and preserves mtime' {
    $d = Join-Path $tempRoot 'render-stable'
    New-Item -ItemType Directory -Path $d -Force | Out-Null
    $tpl = Join-Path $d 'weasel.props.template'
    $dst = Join-Path $d 'weasel.props'
    [IO.File]::WriteAllText($tpl, "<Props><PV>`$PRODUCT_VERSION</PV><FV>`$FILE_VERSION</FV></Props>`r`n", [Text.Encoding]::UTF8)

    $prevPv = $env:PRODUCT_VERSION
    $prevFv = $env:FILE_VERSION
    try {
      $renderScript = Join-Path $repoRoot 'render.js'
      $env:PRODUCT_VERSION = '0.1.0.0'
      $env:FILE_VERSION = '0.1.0.0'
      $out1 = (& cscript.exe //nologo $renderScript $dst PRODUCT_VERSION FILE_VERSION) -join "`n"
      Assert-True ($LASTEXITCODE -eq 0) "first render failed: $out1"
      Assert-True ($out1 -match 'Generated ') "expected Generated on first render, got: $out1"
      Assert-True (([IO.File]::ReadAllText($dst, [Text.Encoding]::UTF8)) -match '<PV>0\.1\.0\.0</PV>') 'first render content mismatch'

      $mtime1 = (Get-Item -LiteralPath $dst).LastWriteTimeUtc
      Start-Sleep -Milliseconds 1200

      $out2 = (& cscript.exe //nologo $renderScript $dst PRODUCT_VERSION FILE_VERSION) -join "`n"
      Assert-True ($LASTEXITCODE -eq 0) "second render failed: $out2"
      Assert-True ($out2 -match 'Unchanged ') "expected Unchanged on second render, got: $out2"
      $mtime2 = (Get-Item -LiteralPath $dst).LastWriteTimeUtc
      Assert-True ($mtime2 -eq $mtime1) "mtime changed on unchanged render: $mtime1 -> $mtime2"

      $env:PRODUCT_VERSION = '0.1.0.1'
      $out3 = (& cscript.exe //nologo $renderScript $dst PRODUCT_VERSION FILE_VERSION) -join "`n"
      Assert-True ($LASTEXITCODE -eq 0) "third render failed: $out3"
      Assert-True ($out3 -match 'Generated ') "expected Generated on changed render, got: $out3"
      Assert-True (([IO.File]::ReadAllText($dst, [Text.Encoding]::UTF8)) -match '<PV>0\.1\.0\.1</PV>') 'third render content mismatch'
    } finally {
      $env:PRODUCT_VERSION = $prevPv
      $env:FILE_VERSION = $prevFv
    }
  }

  # 7. verify-hare.ps1 -Changed mapping for skin/ssf, Slint UI, and live files
  Run-Check 'verify-hare.ps1: -Changed maps Skin/Ssf, Slint UI, and live deployer files properly' {
    $vhPath = Join-Path $repoRoot 'tools\verify-hare.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($vhPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("verify-hare.ps1 parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    $fnAst = $ast.Find({
      param($n)
      $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Resolve-SuitesForChangedPaths'
    }, $true)
    Assert-True ($null -ne $fnAst) 'missing Resolve-SuitesForChangedPaths in tools/verify-hare.ps1'
    . ([scriptblock]::Create($fnAst.Extent.Text))
    foreach ($p in @(
      'WeaselDeployer/SsfArchive.cpp',
      'WeaselDeployer/SkinImporter.cpp',
      'WeaselDeployer/SkinPanel.cpp'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True (-not $res.FallbackAll) "unexpected fallbackAll for $p"
      Assert-True (($res.Suites -contains 'skins') -and ($res.Suites -contains 'stage9')) "expected both skins and stage9 for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/slint/SettingsApp.slint',
      'test/TestSettingsSlint/TestSettingsSlint.cpp',
      'tools/test-settings-slint.ps1',
      'tools/build-slint.bat'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True (-not $res.FallbackAll) "unexpected fallbackAll for $p"
      Assert-True (($res.Suites -contains 'slint') -and ($res.Suites -contains 'stage9')) "expected slint+stage9 suite for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/SettingsSession.cpp',
      'WeaselDeployer/SettingsProduction.cpp',
      'WeaselDeployer/NativeSettingsWindow.cpp',
      'WeaselDeployer/SettingsBindings.cpp',
      'WeaselDeployer/SettingsDropTarget.cpp',
      'WeaselDeployer/PreviewImageAdapter.cpp'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ((-not $res.FallbackAll) -and ($res.Suites -contains 'import') -and ($res.Suites -contains 'slint') -and ($res.Suites -contains 'stage9') -and ($res.Suites -contains 'live')) "expected import+slint+stage9+live for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/CloudSettingsController.cpp'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ((-not $res.FallbackAll) -and ($res.Suites -contains 'cloud') -and ($res.Suites -contains 'import') -and ($res.Suites -contains 'slint')) "expected cloud+import+slint for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/DictionaryController.cpp',
      'WeaselDeployer/SchemasSettingsController.cpp',
      'WeaselDeployer/PluginsSettingsController.cpp',
      'WeaselDeployer/ShortcutKeys.cpp',
      'WeaselDeployer/ShortcutSettings.cpp',
      'WeaselDeployer/ShortcutsSettingsController.cpp',
      'WeaselDeployer/SettingsRoute.h',
      'WeaselDeployer/AppearanceSettingsController.cpp',
      'WeaselDeployer/GeneralSettingsController.cpp',
      'WeaselDeployer/ImportSettingsController.cpp'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ((-not $res.FallbackAll) -and ($res.Suites -contains 'import') -and ($res.Suites -contains 'slint') -and ($res.Suites -contains 'stage9')) "expected import+slint+stage9 for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/SkinsSettingsController.cpp'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ((-not $res.FallbackAll) -and ($res.Suites -contains 'skins') -and ($res.Suites -contains 'import') -and ($res.Suites -contains 'slint') -and ($res.Suites -contains 'stage9')) "expected skins+import+slint+stage9 for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/SettingsAppearance.cpp'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ((-not $res.FallbackAll) -and ($res.Suites -contains 'import') -and ($res.Suites -contains 'slint') -and ($res.Suites -contains 'live')) "expected import+slint+live for $p, got: $($res.Suites -join ',')"
    }

    $resShortcutsSlint = Resolve-SuitesForChangedPaths -Paths @('WeaselDeployer/slint/ShortcutsView.slint')
    Assert-True ((-not $resShortcutsSlint.FallbackAll) -and ($resShortcutsSlint.Suites -contains 'slint') -and ($resShortcutsSlint.Suites -contains 'stage9')) "expected slint+stage9 for WeaselDeployer/slint/ShortcutsView.slint, got: $($resShortcutsSlint.Suites -join ',')"

    $resSlintTargets = Resolve-SuitesForChangedPaths -Paths @('WeaselDeployer/Slint.targets')
    Assert-True ((-not $resSlintTargets.FallbackAll) -and ($resSlintTargets.Suites -contains 'slint') -and ($resSlintTargets.Suites -contains 'stage9') -and ($resSlintTargets.Suites -contains 'live')) "expected slint+stage9+live for WeaselDeployer/Slint.targets, got: $($resSlintTargets.Suites -join ',')"

    foreach ($p in @(
      'WeaselDeployer/WeaselDeployer.cpp',
      'WeaselDeployer/WeaselDeployer.vcxproj',
      'WeaselTSF/LanguageBar.cpp',
      'WeaselServer/WeaselServer.rc',
      'tools/test-post-install.ps1'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ($res.Suites -contains 'live') "expected live suite for $p, got: $($res.Suites -join ',')"
    }

    foreach ($multi in @(
      @('WeaselDeployer/WeaselDeployer.cpp', 'unknown.xyz'),
      @('unknown.xyz', 'WeaselTSF/LanguageBar.cpp'),
      @('unknown.xyz', 'tools/test-post-install.ps1')
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths $multi
      Assert-True ($res.FallbackAll -and ($res.Suites -contains 'live')) "multi-path fallback lost live for $($multi -join ', '): $($res.Suites -join ',')"
    }

    $resTp = Resolve-SuitesForChangedPaths -Paths @('third_party/HareThirdParty.vcxproj')
    Assert-True $resTp.FallbackAll 'expected fallbackAll for third_party/HareThirdParty.vcxproj'
    $resCore = Resolve-SuitesForChangedPaths -Paths @('WeaselDeployer/HareDeployerCore.vcxproj')
    Assert-True ($resCore.FallbackAll -and ($resCore.Suites -contains 'live')) 'expected fallbackAll+live for WeaselDeployer/HareDeployerCore.vcxproj'
    $resUd = Resolve-SuitesForChangedPaths -Paths @('WeaselDeployer/UserDictionaryService.cpp')
    Assert-True ((-not $resUd.FallbackAll) -and ($resUd.Suites -contains 'stage9')) 'expected stage9 (non-fallback) for WeaselDeployer/UserDictionaryService.cpp'
  }

  # 8. tools/test-post-install.ps1 AST parse check
  Run-Check 'test-post-install.ps1: AST parse' {
    $tpiPath = Join-Path $repoRoot 'tools\test-post-install.ps1'
    $tokens = $null
    $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile($tpiPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
  }

  # 9. tools/test-post-install.ps1 Gate C exit-code contract and VERSION derivation
  Run-Check 'test-post-install.ps1: exit-code contract and VERSION derivation' {
    $tpiPath = Join-Path $repoRoot 'tools\test-post-install.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($tpiPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    $paramNames = @($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath })
    Assert-True ($paramNames -contains 'AllowStaleHosts') 'missing param -AllowStaleHosts'
    Assert-True ($paramNames -notcontains 'SettingsUI') 'obsolete -SettingsUI param must be removed'
    $tpiText = [IO.File]::ReadAllText($tpiPath, [Text.Encoding]::UTF8)
    Assert-True (-not $tpiText.Contains('HareCloudSyncSettings')) 'obsolete HareCloudSyncSettings probe must be removed'

    foreach ($fnName in @('Get-ExpectedDisplayVersion', 'Resolve-GateCExitDecision', 'Select-HarePendingRenameEntries', 'Resolve-ExpectedInstalledDeployerArch', 'Evaluate-GateCSlintRuntime')) {
      $fnAst = $ast.Find({
        param($n)
        $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $fnName
      }, $true)
      Assert-True ($null -ne $fnAst) "missing function $fnName"
      . ([scriptblock]::Create($fnAst.Extent.Text))
    }

    Assert-True ((Resolve-ExpectedInstalledDeployerArch -IsNativeAmd64 $true -IsNativeArm64 $false -AtLeastWin11 $false) -eq 'x64') 'AMD64 must expect x64'
    Assert-True ((Resolve-ExpectedInstalledDeployerArch -IsNativeAmd64 $false -IsNativeArm64 $true -AtLeastWin11 $true) -eq 'x64') 'Win11 ARM64 must expect x64'
    Assert-True ((Resolve-ExpectedInstalledDeployerArch -IsNativeAmd64 $false -IsNativeArm64 $true -AtLeastWin11 $false) -eq 'Win32') 'Win10 ARM64 must expect Win32'
    Assert-True ((Resolve-ExpectedInstalledDeployerArch -IsNativeAmd64 $false -IsNativeArm64 $false -AtLeastWin11 $true) -eq 'Win32') 'x86 must expect Win32'

    $rtOk = Evaluate-GateCSlintRuntime -ExpectedArch 'x64' -FileChecks @(
      [PSCustomObject]@{ Name = 'HareDeployer.exe'; InstalledHash = 'AAA'; BuiltHash = 'AAA'; InstalledMachine = 0x8664 },
      [PSCustomObject]@{ Name = 'slint_cpp.dll'; InstalledHash = 'BBB'; BuiltHash = 'BBB'; InstalledMachine = 0x8664 },
      [PSCustomObject]@{ Name = 'VCRUNTIME140.dll'; InstalledHash = 'CCC'; BuiltHash = 'CCC'; InstalledMachine = 0x8664 }
    )
    Assert-True ($rtOk.Ok -and $rtOk.Errors.Count -eq 0) 'expected passing Slint runtime eval'
    $rtBadHash = Evaluate-GateCSlintRuntime -ExpectedArch 'x64' -FileChecks @(
      [PSCustomObject]@{ Name = 'slint_cpp.dll'; InstalledHash = 'BBB'; BuiltHash = 'DDD'; InstalledMachine = 0x8664 }
    )
    Assert-True ((-not $rtBadHash.Ok) -and ($rtBadHash.Errors -join '; ') -match 'SHA-256 mismatch') 'expected hash mismatch'
    $rtBadMach = Evaluate-GateCSlintRuntime -ExpectedArch 'Win32' -FileChecks @(
      [PSCustomObject]@{ Name = 'VCRUNTIME140.dll'; InstalledHash = 'CCC'; BuiltHash = 'CCC'; InstalledMachine = 0x8664 }
    )
    Assert-True ((-not $rtBadMach.Ok) -and ($rtBadMach.Errors -join '; ') -match 'PE machine mismatch') 'expected PE machine mismatch'

    $verFile = Join-Path $tempRoot 'VERSION-sample'
    [IO.File]::WriteAllText($verFile, "1.2.3`n", [Text.Encoding]::ASCII)
    Assert-True ((Get-ExpectedDisplayVersion -VersionFilePath $verFile) -eq '1.2.3.0') 'expected 1.2.3.0'

    $dPass = Resolve-GateCExitDecision -FailureCount 0 -StaleCount 0 -AllowStaleHosts $false -Mode 'Installed' -ElapsedSeconds 1.0
    Assert-True ($dPass.ExitCode -eq 0 -and $dPass.Verdict -eq 'PASS' -and $dPass.Banner -match 'PASSED') "unexpected PASS decision: $($dPass | ConvertTo-Json -Compress)"

    $dStale = Resolve-GateCExitDecision -FailureCount 0 -StaleCount 2 -AllowStaleHosts $false -Mode 'Installed' -ElapsedSeconds 1.0
    Assert-True ($dStale.ExitCode -eq 3 -and $dStale.Verdict -eq 'RELOGIN_REQUIRED' -and $dStale.Banner -notmatch 'PASSED') "unexpected stale exit decision: $($dStale | ConvertTo-Json -Compress)"

    $dAllowed = Resolve-GateCExitDecision -FailureCount 0 -StaleCount 2 -AllowStaleHosts $true -Mode 'Installed' -ElapsedSeconds 1.0
    Assert-True ($dAllowed.ExitCode -eq 0 -and $dAllowed.Verdict -eq 'RELOGIN_REQUIRED' -and $dAllowed.Banner -notmatch 'PASSED') "unexpected -AllowStaleHosts decision: $($dAllowed | ConvertTo-Json -Compress)"

    $dFail = Resolve-GateCExitDecision -FailureCount 1 -StaleCount 2 -AllowStaleHosts $false -Mode 'Installed' -ElapsedSeconds 1.0
    Assert-True ($dFail.ExitCode -eq 1 -and $dFail.Verdict -eq 'FAIL' -and $dFail.Banner -notmatch 'PASSED') "unexpected fail-over-stale decision: $($dFail | ConvertTo-Json -Compress)"

    $samplePending = @(
      '',
      $null,
      '*\??\C:\Users\Administrator\AppData\Local\Temp\foo\Microsoft.VisualStudio.LiveShare.dll',
      'C:\dir\myhare.dll',
      '\??\C:\Windows\System32\hare.dll',
      '\??\C:\Windows\SysWOW64\hare.dll.old.0',
      '\??\C:\Windows\System32\harex64.dll.old.12',
      'hare.dll'
    )
    $selectedPending = @(Select-HarePendingRenameEntries -Entries $samplePending)
    $expectedPending = @(
      '\??\C:\Windows\System32\hare.dll',
      '\??\C:\Windows\SysWOW64\hare.dll.old.0',
      '\??\C:\Windows\System32\harex64.dll.old.12',
      'hare.dll'
    )
    Assert-True ($selectedPending.Count -eq $expectedPending.Count) "expected $($expectedPending.Count) pending Hare entries, got $($selectedPending.Count): $($selectedPending -join '; ')"
    for ($i = 0; $i -lt $expectedPending.Count; $i++) {
      Assert-True ($selectedPending[$i] -eq $expectedPending[$i]) "pending entry[$i] mismatch: got '$($selectedPending[$i])', expected '$($expectedPending[$i])'"
    }
    $nonePending = @(Select-HarePendingRenameEntries -Entries @(
      '*\??\C:\Users\Administrator\AppData\Local\Temp\foo\Microsoft.VisualStudio.LiveShare.dll',
      'C:\dir\myhare.dll'
    ))
    Assert-True ($nonePending.Count -eq 0) "expected 0 matches for unrelated DLLs, got: $($nonePending -join '; ')"
  }

  # 10. build.bat README.txt refresh & installer-only provenance guard
  Run-Check 'build.bat: README.txt refresh and installer-only provenance guard' {
    $batPath = Join-Path $repoRoot 'build.bat'
    $bat = [IO.File]::ReadAllText($batPath, [Text.Encoding]::UTF8)
    Assert-True ($bat.Contains('HARE_ALLOW_VERSION_MISMATCH')) 'build.bat missing HARE_ALLOW_VERSION_MISMATCH override'
    Assert-True ($bat.Contains('ProductVersion')) 'build.bat missing ProductVersion provenance check'
    foreach ($tok in @('output\slint_cpp.dll', 'output\VCRUNTIME140.dll', 'output\Win32\slint_cpp.dll', 'output\Win32\VCRUNTIME140.dll', 'manifest.json', '0x8664', '0x014C')) {
      Assert-True ($bat.Contains($tok)) "build.bat missing required Slint payload/provenance token '$tok'"
    }
    $instIdx = $bat.IndexOf(':build_installer_step')
    Assert-True ($instIdx -ge 0) 'missing :build_installer_step'
    $instSlice = $bat.Substring($instIdx, [Math]::Min(1200, $bat.Length - $instIdx))
    Assert-True ($instSlice.Contains('README.md') -and $instSlice.Contains('output\README.txt')) ':build_installer_step must refresh output\README.txt from README.md'

    $outReadme = Join-Path $repoRoot 'output\README.txt'
    $srcReadme = Join-Path $repoRoot 'README.md'
    if (Test-Path -LiteralPath $outReadme) {
      $outText = [IO.File]::ReadAllText($outReadme, [Text.Encoding]::UTF8)
      $srcText = [IO.File]::ReadAllText($srcReadme, [Text.Encoding]::UTF8)
      Assert-True ($outText -eq $srcText) 'output\README.txt is stale relative to README.md'
      Assert-True (-not $outText.Contains('%AppData%\Rime')) 'output\README.txt still references upstream %AppData%\Rime'
      Assert-True (-not $outText.Contains('【小狼毫】輸入法')) 'output\README.txt still contains upstream Weasel header'
    }
  }

  # 11. tools/test-post-install.ps1 Gate C partial-read accounting (M4)
  Run-Check 'test-post-install.ps1: Gate C partial-read accounting (UNCHECKED vs STALE)' {
    $tpiPath = Join-Path $repoRoot 'tools\test-post-install.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($tpiPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    $fnAst = $ast.Find({
      param($n)
      $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Evaluate-GateCProcessScan'
    }, $true)
    Assert-True ($null -ne $fnAst) 'missing Evaluate-GateCProcessScan in tools/test-post-install.ps1'
    . ([scriptblock]::Create($fnAst.Extent.Text))

    $diskX64 = [PSCustomObject]@{ Magic = 0x20B; TimeDateStamp = 0x11111111; SizeOfImage = 0x10000 }
    $diskX86 = [PSCustomObject]@{ Magic = 0x10B; TimeDateStamp = 0x22222222; SizeOfImage = 0x20000 }

    # 1) Unreadable PE header (PeHeaderValid=false) on non-.old module -> UNCHECKED, NOT false STALE
    $rPeFail = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 1; AccessError = $null
      Modules = @([PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hare.dll'; Magic = 0; TimeDateStamp = 0; SizeOfImage = 0; PeHeaderValid = $false })
    }
    $ePeFail = Evaluate-GateCProcessScan -ScanResult $rPeFail -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($ePeFail.IsUnchecked -and -not $ePeFail.IsChecked -and $ePeFail.StaleModules.Count -eq 0 -and $ePeFail.Reason -match 'PeHeaderReadFailures=1') "unexpected PeHeaderValid=false result: $($ePeFail | ConvertTo-Json -Compress)"

    # 2) PathLookupFailures > 0 with no modules -> UNCHECKED, NOT silent checked
    $rPathFail = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 2; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @()
    }
    $ePathFail = Evaluate-GateCProcessScan -ScanResult $rPathFail -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($ePathFail.IsUnchecked -and -not $ePathFail.IsChecked -and $ePathFail.StaleModules.Count -eq 0 -and $ePathFail.Reason -match 'PathLookupFailures=2') "unexpected PathLookupFailures result: $($ePathFail | ConvertTo-Json -Compress)"

    # 3) PathLookupFailures > 0 alongside confirmed .old mapping -> BOTH UNCHECKED and STALE
    $rOldAndPartial = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 1; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @([PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hare.dll.old.0'; Magic = 0; TimeDateStamp = 0; SizeOfImage = 0; PeHeaderValid = $false })
    }
    $eOldAndPartial = Evaluate-GateCProcessScan -ScanResult $rOldAndPartial -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($eOldAndPartial.IsUnchecked -and $eOldAndPartial.StaleModules.Count -eq 1) "expected both UNCHECKED and STALE for .old + PathLookupFailures"

    # 4) ModuleEnumFailed -> UNCHECKED
    $rEnumFail = [PSCustomObject]@{
      ModuleEnumFailed = $true; PathLookupFailures = 0; PeHeaderReadFailures = 0; AccessError = 'OpenProcess failed win32=5'
      Modules = @()
    }
    $eEnumFail = Evaluate-GateCProcessScan -ScanResult $rEnumFail -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($eEnumFail.IsUnchecked -and $eEnumFail.StaleModules.Count -eq 0 -and $eEnumFail.Reason -match 'OpenProcess failed') "unexpected ModuleEnumFailed result"

    # 5) Valid PE header mismatch -> checked and STALE
    $rMismatch = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @([PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hare.dll'; Magic = 0x20B; TimeDateStamp = 0x99999999; SizeOfImage = 0x10000; PeHeaderValid = $true })
    }
    $eMismatch = Evaluate-GateCProcessScan -ScanResult $rMismatch -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($eMismatch.IsChecked -and -not $eMismatch.IsUnchecked -and $eMismatch.StaleModules.Count -eq 1) "expected checked+STALE for valid PE mismatch"

    # 6) Valid PE header match -> checked and current
    $rMatch = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @([PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hare.dll'; Magic = 0x20B; TimeDateStamp = 0x11111111; SizeOfImage = 0x10000; PeHeaderValid = $true })
    }
    $eMatch = Evaluate-GateCProcessScan -ScanResult $rMatch -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($eMatch.IsChecked -and $eMatch.StaleModules.Count -eq 0 -and $eMatch.CurrentModules.Count -eq 1) "expected checked+current for matching PE"

    # 7) Directory containing '.old' (D:\Hare.old\hare.dll): filename is NOT *.old.<digits>
    $rDirOldValid = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @([PSCustomObject]@{ MappedPath = 'D:\Hare.old\hare.dll'; Magic = 0x20B; TimeDateStamp = 0x11111111; SizeOfImage = 0x10000; PeHeaderValid = $true })
    }
    $eDirOldValid = Evaluate-GateCProcessScan -ScanResult $rDirOldValid -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($eDirOldValid.IsChecked -and $eDirOldValid.StaleModules.Count -eq 0 -and $eDirOldValid.CurrentModules.Count -eq 1) "D:\Hare.old\hare.dll with valid PE must NOT be stale"

    $rDirOldInvalid = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 1; AccessError = $null
      Modules = @([PSCustomObject]@{ MappedPath = 'D:\Hare.old\hare.dll'; Magic = 0; TimeDateStamp = 0; SizeOfImage = 0; PeHeaderValid = $false })
    }
    $eDirOldInvalid = Evaluate-GateCProcessScan -ScanResult $rDirOldInvalid -DiskPeX64 $diskX64 -DiskPeX86 $diskX86
    Assert-True ($eDirOldInvalid.IsUnchecked -and -not $eDirOldInvalid.IsChecked -and $eDirOldInvalid.StaleModules.Count -eq 0) "D:\Hare.old\hare.dll with invalid PE must be UNCHECKED, NOT stale"
  }

  # 12. include/HareBuildVersion.h.template content-stable render and macro isolation
  Run-Check 'HareBuildVersion.h.template: render.js content-stable rewrite and macro isolation' {
    $d = Join-Path $tempRoot 'hare-build-ver'
    New-Item -ItemType Directory -Path $d -Force | Out-Null
    $srcTpl = Join-Path $repoRoot 'include\HareBuildVersion.h.template'
    $tpl = Join-Path $d 'HareBuildVersion.h.template'
    $dst = Join-Path $d 'HareBuildVersion.h'
    Copy-Item -LiteralPath $srcTpl -Destination $tpl -Force

    $prevPv = $env:PRODUCT_VERSION
    try {
      $renderScript = Join-Path $repoRoot 'render.js'
      $env:PRODUCT_VERSION = '0.1.0.0.abc1234'
      $out1 = (& cscript.exe //nologo $renderScript $dst PRODUCT_VERSION) -join "`n"
      Assert-True ($LASTEXITCODE -eq 0) "first render failed: $out1"
      Assert-True ($out1 -match 'Generated ') "expected Generated on first render, got: $out1"
      $text1 = [IO.File]::ReadAllText($dst, [Text.Encoding]::UTF8)
      Assert-True ($text1 -match '#pragma once') 'missing #pragma once'
      Assert-True ($text1 -match '#ifndef PRODUCT_VERSION') 'missing #ifndef PRODUCT_VERSION'
      Assert-True ($text1 -match '#define PRODUCT_VERSION 0\.1\.0\.0\.abc1234') "unexpected PRODUCT_VERSION body: $text1"
      Assert-True ($text1 -match '#ifndef WEASEL_PRODUCT_VERSION') 'missing #ifndef WEASEL_PRODUCT_VERSION'
      Assert-True (-not $text1.Contains('$PRODUCT_VERSION')) 'unexpanded $PRODUCT_VERSION token'
      Assert-True (-not $text1.Contains('undefined')) 'unexpected undefined substitution'

      $mtime1 = (Get-Item -LiteralPath $dst).LastWriteTimeUtc
      Start-Sleep -Milliseconds 1200

      $out2 = (& cscript.exe //nologo $renderScript $dst PRODUCT_VERSION) -join "`n"
      Assert-True ($LASTEXITCODE -eq 0) "second render failed: $out2"
      Assert-True ($out2 -match 'Unchanged ') "expected Unchanged on second render, got: $out2"
      $mtime2 = (Get-Item -LiteralPath $dst).LastWriteTimeUtc
      Assert-True ($mtime2 -eq $mtime1) "mtime changed on unchanged render: $mtime1 -> $mtime2"

      $env:PRODUCT_VERSION = '0.1.0.99.abc1234'
      $out3 = (& cscript.exe //nologo $renderScript $dst PRODUCT_VERSION) -join "`n"
      Assert-True ($LASTEXITCODE -eq 0) "third render failed: $out3"
      Assert-True ($out3 -match 'Generated ') "expected Generated on changed render, got: $out3"
      $text3 = [IO.File]::ReadAllText($dst, [Text.Encoding]::UTF8)
      Assert-True ($text3 -match '#define PRODUCT_VERSION 0\.1\.0\.99\.abc1234') "expected bumped PRODUCT_VERSION: $text3"
    } finally {
      if ($null -eq $prevPv) {
        [Environment]::SetEnvironmentVariable('PRODUCT_VERSION', [NullString]::Value, 'Process')
      } else {
        $env:PRODUCT_VERSION = $prevPv
      }
    }

    $wcText = [IO.File]::ReadAllText((Join-Path $repoRoot 'include\WeaselConstants.h'), [Text.Encoding]::UTF8)
    Assert-True (-not $wcText.Contains('WEASEL_PRODUCT_VERSION')) 'include/WeaselConstants.h must not define WEASEL_PRODUCT_VERSION'
    $giLines = [IO.File]::ReadAllLines((Join-Path $repoRoot '.gitignore'), [Text.Encoding]::UTF8) | ForEach-Object { $_.Trim() }
    Assert-True ($giLines -contains 'include/HareBuildVersion.h') '.gitignore must list include/HareBuildVersion.h'
  }

  # 13. weasel.props.template isolates version macros to ResourceCompile only
  Run-Check 'weasel.props.template: version macros isolated to ResourceCompile only' {
    $propsPath = Join-Path $repoRoot 'weasel.props.template'
    [xml]$doc = [IO.File]::ReadAllText($propsPath, [Text.Encoding]::UTF8)
    $ns = New-Object Xml.XmlNamespaceManager($doc.NameTable)
    $ns.AddNamespace('msb', 'http://schemas.microsoft.com/developer/msbuild/2003')
    $clNode = $doc.SelectSingleNode('//msb:ItemDefinitionGroup/msb:ClCompile', $ns)
    $rcNode = $doc.SelectSingleNode('//msb:ItemDefinitionGroup/msb:ResourceCompile/msb:PreprocessorDefinitions', $ns)
    Assert-True ($null -ne $clNode) 'missing ClCompile node in weasel.props.template'
    Assert-True ($null -ne $rcNode) 'missing ResourceCompile/PreprocessorDefinitions node in weasel.props.template'
    $clText = $clNode.OuterXml
    $rcText = $rcNode.InnerText
    foreach ($macro in @('VERSION_MAJOR', 'VERSION_MINOR', 'VERSION_PATCH', 'WEASEL_BUILD', 'PRODUCT_VERSION', 'FILE_VERSION')) {
      Assert-True (-not $clText.Contains($macro)) "ClCompile must not contain $macro"
      Assert-True ($rcText.Contains($macro)) "ResourceCompile must retain $macro"
    }
  }

  # 14. TrackFileAccess=true default and HARE_TRACK_FILE_ACCESS override across scripts
  Run-Check 'TrackFileAccess=true default and HARE_TRACK_FILE_ACCESS override across build/test scripts' {
    $vhPath = Join-Path $repoRoot 'tools\verify-hare.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($vhPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("verify-hare.ps1 parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    $fnAst = $ast.Find({
      param($n)
      $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Resolve-TrackFileAccess'
    }, $true)
    Assert-True ($null -ne $fnAst) 'missing Resolve-TrackFileAccess in tools/verify-hare.ps1'
    . ([scriptblock]::Create($fnAst.Extent.Text))

    Assert-True ((Resolve-TrackFileAccess -Override $null) -eq 'true') 'null override must default to true'
    Assert-True ((Resolve-TrackFileAccess -Override '') -eq 'true') 'empty override must default to true'
    foreach ($t in @('true', 'TRUE', '1')) {
      Assert-True ((Resolve-TrackFileAccess -Override $t) -eq 'true') "expected true for '$t'"
    }
    foreach ($f in @('false', 'FALSE', '0')) {
      Assert-True ((Resolve-TrackFileAccess -Override $f) -eq 'false') "expected false for '$f'"
    }
    $threw = $false
    try { [void](Resolve-TrackFileAccess -Override 'bogus') } catch { $threw = $true }
    Assert-True $threw 'invalid HARE_TRACK_FILE_ACCESS must throw'

    $allScripts = @(
      'tools\verify-hare.ps1',
      'tools\build-hare.bat',
      'build.bat',
      'tools\test-cloud-sync.bat',
      'tools\test-settings-import.bat',
      'tools\test-skins.bat',
      'tools\test-stage9.bat',
      'tools\test-symbols.bat'
    )
    foreach ($rel in $allScripts) {
      $content = [IO.File]::ReadAllText((Join-Path $repoRoot $rel), [Text.Encoding]::UTF8)
      Assert-True (-not $content.Contains('TrackFileAccess=false')) "$rel must not hardcode TrackFileAccess=false"
      Assert-True (-not $content.Contains("TrackFileAccess = 'false'")) "$rel must not hardcode TrackFileAccess = 'false'"
      Assert-True ($content.Contains('HARE_TRACK_FILE_ACCESS')) "$rel must honor HARE_TRACK_FILE_ACCESS"
      Assert-True (-not $content.Contains('UseMultiToolTask')) "$rel must not use UseMultiToolTask"
    }

    $renderScripts = @(
      'tools\verify-hare.ps1',
      'build.bat',
      'tools\test-cloud-sync.bat',
      'tools\test-settings-import.bat',
      'tools\test-skins.bat',
      'tools\test-stage9.bat',
      'tools\test-symbols.bat'
    )
    foreach ($rel in $renderScripts) {
      $content = [IO.File]::ReadAllText((Join-Path $repoRoot $rel), [Text.Encoding]::UTF8)
      Assert-True ($content.Contains('HareBuildVersion.h')) "$rel must render include\HareBuildVersion.h"
    }

    $prevTfa = $env:HARE_TRACK_FILE_ACCESS
    try {
      $env:HARE_TRACK_FILE_ACCESS = 'bogus'
      foreach ($batRel in @('tools\build-hare.bat', 'tools\test-skins.bat')) {
        $batPath = Join-Path $repoRoot $batRel
        & cmd.exe /d /c "call `"$batPath`"" *> $null
        Assert-True ($LASTEXITCODE -ne 0) "$batRel must fail loudly on invalid HARE_TRACK_FILE_ACCESS=bogus"
      }
    } finally {
      if ($null -eq $prevTfa) {
        [Environment]::SetEnvironmentVariable('HARE_TRACK_FILE_ACCESS', [NullString]::Value, 'Process')
      } else {
        $env:HARE_TRACK_FILE_ACCESS = $prevTfa
      }
    }
  }

  # 15. build.bat & install-deps.ps1: default.yaml schema_list guard and quick5 bundling
  Run-Check 'build.bat & install-deps.ps1: default.yaml schema_list guard and quick5 bundling' {
    $batPath = Join-Path $repoRoot 'build.bat'
    $batBytes = [IO.File]::ReadAllBytes($batPath)
    $nonAscii = @($batBytes | Where-Object { $_ -gt 127 }).Count
    Assert-True ($nonAscii -eq 0) "build.bat must remain pure ASCII, found $nonAscii non-ASCII byte(s)"
    $bat = [IO.File]::ReadAllText($batPath, [Text.Encoding]::ASCII)

    $dataMatch = [regex]::Match($bat, '(?m)^:build_data\s*$')
    $openccMatch = [regex]::Match($bat, '(?m)^:build_opencc_data\s*$')
    Assert-True ($dataMatch.Success -and $openccMatch.Success -and $openccMatch.Index -gt $dataMatch.Index) 'missing :build_data or :build_opencc_data label in build.bat'
    $buildDataSlice = $bat.Substring($dataMatch.Index, $openccMatch.Index - $dataMatch.Index)
    Assert-True ($buildDataSlice.Contains(':preset quick') -and $buildDataSlice.Contains('WEASEL_BUNDLED_RECIPES')) ':build_data must default to :preset quick while honoring WEASEL_BUNDLED_RECIPES'

    $instMatch = [regex]::Match($bat, '(?m)^:build_installer_step\s*$')
    $boostMatch = [regex]::Match($bat, '(?m)^:build_boost\s*$')
    Assert-True ($instMatch.Success -and $boostMatch.Success -and $boostMatch.Index -gt $instMatch.Index) 'missing :build_installer_step or :build_boost label in build.bat'
    $instSlice = $bat.Substring($instMatch.Index, $boostMatch.Index - $instMatch.Index)
    $cmdMatch = [regex]::Match($instSlice, '(?m)^\s*powershell\.exe\s+-NoProfile\s+-Command\s+"([^"]*schema_list[^"]*)"')
    Assert-True $cmdMatch.Success ':build_installer_step missing default.yaml schema_list PowerShell integrity check'
    $checkCmd = $cmdMatch.Groups[1].Value
    Assert-True ($checkCmd.Contains('default.yaml') -and $checkCmd.Contains('.schema.yaml')) 'integrity check must validate default.yaml entries against .schema.yaml'

    function Invoke-SchemaCheck([string]$WorkDir) {
      Push-Location $WorkDir
      try {
        $out = (& powershell.exe -NoProfile -Command $checkCmd 2>&1) -join "`n"
        return [PSCustomObject]@{ ExitCode = $LASTEXITCODE; Output = $out }
      } finally {
        Pop-Location
      }
    }

    $dOk = Join-Path $tempRoot 'schema-ok'
    $dOkData = Join-Path $dOk 'output\data'
    New-Item -ItemType Directory -Path $dOkData -Force | Out-Null
    $validDefault = "# comment`r`n`r`nschema_list:`r`n  # inline`r`n  - schema: luna_pinyin`r`n  - schema: 'quick5'`r`n`r`nswitcher:`r`n  - schema: ignored_schema`r`n"
    [IO.File]::WriteAllText((Join-Path $dOkData 'default.yaml'), $validDefault, [Text.Encoding]::UTF8)
    [IO.File]::WriteAllText((Join-Path $dOkData 'luna_pinyin.schema.yaml'), "schema: luna_pinyin`n", [Text.Encoding]::UTF8)
    [IO.File]::WriteAllText((Join-Path $dOkData 'quick5.schema.yaml'), "schema: quick5`n", [Text.Encoding]::UTF8)
    $rOk = Invoke-SchemaCheck $dOk
    Assert-True ($rOk.ExitCode -eq 0) "expected exit 0 for valid default.yaml, got $($rOk.ExitCode): $($rOk.Output)"

    $dMissSchema = Join-Path $tempRoot 'schema-missing-file'
    $dMissData = Join-Path $dMissSchema 'output\data'
    New-Item -ItemType Directory -Path $dMissData -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $dMissData 'default.yaml'), $validDefault, [Text.Encoding]::UTF8)
    [IO.File]::WriteAllText((Join-Path $dMissData 'luna_pinyin.schema.yaml'), "schema: luna_pinyin`n", [Text.Encoding]::UTF8)
    $rMiss = Invoke-SchemaCheck $dMissSchema
    Assert-True ($rMiss.ExitCode -ne 0 -and $rMiss.Output.Contains('quick5.schema.yaml')) "expected failure mentioning quick5.schema.yaml, got exit=$($rMiss.ExitCode): $($rMiss.Output)"

    $dEmpty = Join-Path $tempRoot 'schema-empty'
    $dEmptyData = Join-Path $dEmpty 'output\data'
    New-Item -ItemType Directory -Path $dEmptyData -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $dEmptyData 'default.yaml'), "schema_list:`r`nswitcher:`r`n  - schema: ignored_schema`r`n", [Text.Encoding]::UTF8)
    $rEmpty = Invoke-SchemaCheck $dEmpty
    Assert-True ($rEmpty.ExitCode -ne 0) "expected failure for empty schema_list, got exit=$($rEmpty.ExitCode): $($rEmpty.Output)"

    $dNoDef = Join-Path $tempRoot 'schema-no-default'
    New-Item -ItemType Directory -Path (Join-Path $dNoDef 'output\data') -Force | Out-Null
    $rNoDef = Invoke-SchemaCheck $dNoDef
    Assert-True ($rNoDef.ExitCode -ne 0) "expected failure for missing default.yaml, got exit=$($rNoDef.ExitCode): $($rNoDef.Output)"

    $depsScriptPath = Join-Path $repoRoot 'tools\install-deps.ps1'
    $tokens = $null
    $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile($depsScriptPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("install-deps.ps1 parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    $depsText = [IO.File]::ReadAllText($depsScriptPath, [Text.Encoding]::UTF8)
    foreach ($tok in @('deps\rime-quick.zip', 'quick5.dict.yaml', 'quick5.schema.yaml', 'quick5.supplement.dict.yaml', 'build-slint.bat')) {
      Assert-True ($depsText.Contains($tok)) "tools\install-deps.ps1 missing required token '$tok'"
    }
    Assert-True ($depsText -notmatch '(?i)webview2') 'tools\install-deps.ps1 must not reference WebView2'
  }

  # 16. tools/test-settings-slint.ps1 AST parse check
  Run-Check 'test-settings-slint.ps1: AST parse' {
    $tssPath = Join-Path $repoRoot 'tools\test-settings-slint.ps1'
    $tokens = $null
    $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile($tssPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
  }

  # 17. xmake.lua & xbuild.bat shipping filename & installer payload parity (P1-1)
  Run-Check 'xmake.lua & xbuild.bat: Hare shipping filenames and installer parity' {
    $xmakeChecks = @(
      @{ Path = 'WeaselDeployer\xmake.lua'; Required = @('HareDeployer', 'slint_cpp.dll', '"redist", "*.dll"'); Forbidden = @('WeaselDeployer.exe', 'WebView2', 'webview2') },
      @{ Path = 'WeaselServer\xmake.lua'; Required = @('set_basename("HareServer")', 'HareServer.exe', 'HareServer.pdb'); Forbidden = @('WeaselServer.exe', 'WeaselServer.pdb') },
      @{ Path = 'WeaselSetup\xmake.lua'; Required = @('set_basename("HareSetup")', 'HareSetup.exe', 'HareSetup.pdb'); Forbidden = @('WeaselSetup.exe', 'WeaselSetup.pdb') },
      @{ Path = 'WeaselTSF\xmake.lua'; Required = @('hare.dll', 'harex64.dll', 'hareARM.dll', 'hareARM64.dll', 'hare*.dll', 'hare*.pdb'); Forbidden = @('weasel.dll', 'weaselx64.dll', 'weaselARM.dll', 'weaselARM64.dll', 'weasel*.dll', 'weasel*.pdb') }
    )
    foreach ($xc in $xmakeChecks) {
      $text = [IO.File]::ReadAllText((Join-Path $repoRoot $xc.Path), [Text.Encoding]::UTF8)
      foreach ($req in $xc.Required) {
        Assert-True ($text.Contains($req)) "$($xc.Path) missing required token '$req'"
      }
      foreach ($forb in $xc.Forbidden) {
        Assert-True (-not $text.Contains($forb)) "$($xc.Path) still contains forbidden token '$forb'"
      }
    }

    $xbuildPath = Join-Path $repoRoot 'xbuild.bat'
    $xbuildBytes = [IO.File]::ReadAllBytes($xbuildPath)
    $xbuildNonAscii = @($xbuildBytes | Where-Object { $_ -gt 127 }).Count
    Assert-True ($xbuildNonAscii -eq 0) "xbuild.bat must remain pure ASCII, found $xbuildNonAscii non-ASCII byte(s)"
    $xbuildText = [IO.File]::ReadAllText($xbuildPath, [Text.Encoding]::ASCII)
    Assert-True ($xbuildText.Contains('output\HareServer.exe /q')) 'xbuild.bat must stop output\HareServer.exe /q'
    Assert-True ($xbuildText.Contains('arm64x_wrapper\hareARM64X.dll')) 'xbuild.bat must copy arm64x_wrapper\hareARM64X.dll'
    Assert-True (-not $xbuildText.Contains('weaselARM64X.dll')) 'xbuild.bat must not reference weaselARM64X.dll'
    Assert-True (-not $xbuildText.Contains('output\weaselserver.exe')) 'xbuild.bat must not reference output\weaselserver.exe'
    Assert-True ($xbuildText.Contains('build.bat" installer-only')) 'xbuild.bat must delegate installer packaging to build.bat installer-only'
    Assert-True (-not $xbuildText.Contains('makensis.exe')) 'xbuild.bat must not invoke makensis.exe directly'
  }

  # 18. .github/workflows/ci.yml Rust targets & always-verify Slint SDK (P2-1)
  Run-Check 'ci.yml: Rust targets prepared and Slint SDK verified on cache hit' {
    $ciText = [IO.File]::ReadAllText((Join-Path $repoRoot '.github\workflows\ci.yml'), [Text.Encoding]::UTF8)
    Assert-True ($ciText.Contains('rustup target add x86_64-pc-windows-msvc i686-pc-windows-msvc')) 'ci.yml must install both Rust MSVC targets'
    Assert-True ($ciText.Contains("hashFiles('tools/build-slint.ps1', 'tools/build-slint.bat')")) 'ci.yml Slint cache key must hash both build-slint.ps1 and build-slint.bat'
    Assert-True ($ciText.Contains('${{ env.SDKVER }}')) 'ci.yml Slint cache key must include env.SDKVER'
    $slintIdx = $ciText.IndexOf('Verify or build Slint 1.19.1 SDK')
    Assert-True ($slintIdx -ge 0) 'ci.yml missing Verify or build Slint 1.19.1 SDK step'
    $slintSlice = $ciText.Substring($slintIdx, [Math]::Min(240, $ciText.Length - $slintIdx))
    Assert-True (-not $slintSlice.Contains("cache-hit != 'true'")) 'ci.yml must always run tools\build-slint.bat even on cache hit'
    Assert-True ($slintSlice.Contains('tools\build-slint.bat')) 'ci.yml must invoke tools\build-slint.bat'
  }

  # 19. tools/test-post-install.ps1 Gate C architecture-aware TSF mapping (P2-2)
  Run-Check 'test-post-install.ps1: Gate C ARM64/AMD64/x86 TSF mapping and stale checks' {
    $tpiPath = Join-Path $repoRoot 'tools\test-post-install.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($tpiPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    foreach ($fnName in @('Resolve-GateCTsfFilePairs', 'Evaluate-GateCProcessScan', 'Select-HarePendingRenameEntries')) {
      $fnAst = $ast.Find({
        param($n)
        $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $fnName
      }, $true)
      Assert-True ($null -ne $fnAst) "missing function $fnName"
      . ([scriptblock]::Create($fnAst.Extent.Text))
    }

    $armPairsNo32 = @(Resolve-GateCTsfFilePairs -OsArch 'ARM64' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare' -HasSysArm32 $false)
    Assert-True ($armPairsNo32.Count -eq 4) "ARM64 without SysArm32 must return 4 pairs, got $($armPairsNo32.Count)"
    Assert-True (($armPairsNo32 | Where-Object { $_.Name -eq 'System32\hare.dll' }).Built -eq 'R:\Hare\output\hareARM64X.dll') 'ARM64 System32\hare.dll must match hareARM64X.dll'
    Assert-True (($armPairsNo32 | Where-Object { $_.Name -eq 'System32\harex64.dll' }).Built -eq 'R:\Hare\output\harex64.dll') 'ARM64 System32\harex64.dll mismatch'
    Assert-True (($armPairsNo32 | Where-Object { $_.Name -eq 'System32\hareARM64.dll' }).Built -eq 'R:\Hare\output\hareARM64.dll') 'ARM64 System32\hareARM64.dll mismatch'
    Assert-True (($armPairsNo32 | Where-Object { $_.Name -eq 'SysWOW64\hare.dll' }).Built -eq 'R:\Hare\output\hare.dll') 'ARM64 SysWOW64\hare.dll mismatch'

    $armPairsWith32 = @(Resolve-GateCTsfFilePairs -OsArch 'ARM64' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare' -HasSysArm32 $true)
    Assert-True ($armPairsWith32.Count -eq 5) "ARM64 with SysArm32 must return 5 pairs, got $($armPairsWith32.Count)"
    Assert-True (($armPairsWith32 | Where-Object { $_.Name -eq 'SysArm32\hare.dll' }).Built -eq 'R:\Hare\output\hareARM.dll') 'ARM64 SysArm32\hare.dll mismatch'

    $amdPairs = @(Resolve-GateCTsfFilePairs -OsArch 'AMD64' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare')
    Assert-True ($amdPairs.Count -eq 2) 'AMD64 must return 2 pairs'
    Assert-True (($amdPairs | Where-Object { $_.Name -eq 'System32\hare.dll' }).Built -eq 'R:\Hare\output\harex64.dll') 'AMD64 System32\hare.dll mismatch'

    $x86Pairs = @(Resolve-GateCTsfFilePairs -OsArch 'x86' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare')
    Assert-True ($x86Pairs.Count -eq 1 -and $x86Pairs[0].Built -eq 'R:\Hare\output\hare.dll') 'x86 must return single hare.dll pair'

    $peX64 = [PSCustomObject]@{ Machine = 0x8664; Magic = 0x20B; TimeDateStamp = 0x1001; SizeOfImage = 0x10000 }
    $peX86 = [PSCustomObject]@{ Machine = 0x014C; Magic = 0x10B; TimeDateStamp = 0x1002; SizeOfImage = 0x20000 }
    $peArm64 = [PSCustomObject]@{ Machine = 0xAA64; Magic = 0x20B; TimeDateStamp = 0x1003; SizeOfImage = 0x30000 }
    $peArm64X = [PSCustomObject]@{ Machine = 0xAA64; Magic = 0x20B; TimeDateStamp = 0x1004; SizeOfImage = 0x40000 }
    $peArm32 = [PSCustomObject]@{ Machine = 0x01C4; Magic = 0x10B; TimeDateStamp = 0x1005; SizeOfImage = 0x50000 }

    $armScanCurrent = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @(
        [PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hare.dll'; Machine = 0xAA64; Magic = 0x20B; TimeDateStamp = 0x1004; SizeOfImage = 0x40000; PeHeaderValid = $true },
        [PSCustomObject]@{ MappedPath = 'C:\Windows\System32\harex64.dll'; Machine = 0x8664; Magic = 0x20B; TimeDateStamp = 0x1001; SizeOfImage = 0x10000; PeHeaderValid = $true },
        [PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hareARM64.dll'; Machine = 0xAA64; Magic = 0x20B; TimeDateStamp = 0x1003; SizeOfImage = 0x30000; PeHeaderValid = $true },
        [PSCustomObject]@{ MappedPath = 'C:\Windows\SysArm32\hare.dll'; Machine = 0x01C4; Magic = 0x10B; TimeDateStamp = 0x1005; SizeOfImage = 0x50000; PeHeaderValid = $true },
        [PSCustomObject]@{ MappedPath = 'C:\Windows\SysWOW64\hare.dll'; Machine = 0x014C; Magic = 0x10B; TimeDateStamp = 0x1002; SizeOfImage = 0x20000; PeHeaderValid = $true }
      )
    }
    $evalArmOk = Evaluate-GateCProcessScan -ScanResult $armScanCurrent -OsArch 'ARM64' -DiskPeX64 $peX64 -DiskPeX86 $peX86 -DiskPeArm64 $peArm64 -DiskPeArm64X $peArm64X -DiskPeArm32 $peArm32
    Assert-True ($evalArmOk.IsChecked -and $evalArmOk.StaleModules.Count -eq 0 -and $evalArmOk.CurrentModules.Count -eq 5) 'ARM64 current modules should all pass'

    $armScanStale = [PSCustomObject]@{
      ModuleEnumFailed = $false; PathLookupFailures = 0; PeHeaderReadFailures = 0; AccessError = $null
      Modules = @(
        [PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hare.dll'; Machine = 0x8664; Magic = 0x20B; TimeDateStamp = 0x1001; SizeOfImage = 0x10000; PeHeaderValid = $true },
        [PSCustomObject]@{ MappedPath = 'C:\Windows\System32\hareARM64.dll.old.2'; Machine = 0; Magic = 0; TimeDateStamp = 0; SizeOfImage = 0; PeHeaderValid = $false }
      )
    }
    $evalArmStale = Evaluate-GateCProcessScan -ScanResult $armScanStale -OsArch 'ARM64' -DiskPeX64 $peX64 -DiskPeX86 $peX86 -DiskPeArm64 $peArm64 -DiskPeArm64X $peArm64X -DiskPeArm32 $peArm32
    Assert-True ($evalArmStale.IsChecked -and $evalArmStale.StaleModules.Count -eq 2) 'ARM64 stale x64-in-System32 and .old ARM64 module must both be STALE'

    $armPending = @(Select-HarePendingRenameEntries -Entries @('\??\C:\Windows\System32\hareARM64.dll.old.1', '\??\C:\Windows\System32\hareARM64X.dll', '\??\C:\Windows\SysArm32\hareARM.dll'))
    Assert-True ($armPending.Count -eq 3) "expected 3 ARM pending rename matches, got $($armPending.Count)"
  }

  # 20. tools/test-post-install.ps1 Gate B ARM64X filter & native x86 registry paths (P2-1, P2-2)
  Run-Check 'test-post-install.ps1: Gate B skips ARM64X and registry paths support native x86' {
    $tpiPath = Join-Path $repoRoot 'tools\test-post-install.ps1'
    $tokens = $null
    $errors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($tpiPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
    foreach ($fnName in @('Resolve-GateCTsfFilePairs', 'Select-GateBInstalledTsfPairs', 'Resolve-HareInstallRegistryPaths')) {
      $fnAst = $ast.Find({
        param($n)
        $n -is [System.Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq $fnName
      }, $true)
      Assert-True ($null -ne $fnAst) "missing function $fnName"
      . ([scriptblock]::Create($fnAst.Extent.Text))
    }

    $gbArmNo32 = @(Select-GateBInstalledTsfPairs -OsArch 'ARM64' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare' -HasSysArm32 $false)
    Assert-True ($gbArmNo32.Count -eq 3) "ARM64 Gate B without SysArm32 must have 3 real TSF DLLs, got $($gbArmNo32.Count)"
    Assert-True (@($gbArmNo32 | Where-Object { $_.Role -eq 'ARM64X' -or $_.Name -eq 'System32\hare.dll' }).Count -eq 0) 'ARM64 Gate B must exclude ARM64X forwarding wrapper System32\hare.dll'
    Assert-True ((@($gbArmNo32.Role) -join ',') -eq 'x64,ARM64,x86') "unexpected ARM64 Gate B roles: $(@($gbArmNo32.Role) -join ',')"

    $gbArmWith32 = @(Select-GateBInstalledTsfPairs -OsArch 'ARM64' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare' -HasSysArm32 $true)
    Assert-True ($gbArmWith32.Count -eq 4) "ARM64 Gate B with SysArm32 must have 4 real TSF DLLs, got $($gbArmWith32.Count)"
    Assert-True (@($gbArmWith32 | Where-Object { $_.Role -eq 'ARM64X' }).Count -eq 0) 'ARM64 Gate B with SysArm32 must still exclude ARM64X'
    Assert-True ((@($gbArmWith32.Role) -join ',') -eq 'x64,ARM64,x86,ARM32') "unexpected ARM64+ARM32 Gate B roles: $(@($gbArmWith32.Role) -join ',')"

    $gbAmd = @(Select-GateBInstalledTsfPairs -OsArch 'AMD64' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare')
    Assert-True ($gbAmd.Count -eq 2 -and (@($gbAmd.Name) -join ',') -eq 'System32\hare.dll,SysWOW64\hare.dll') 'AMD64 Gate B must retain System32\hare.dll and SysWOW64\hare.dll'

    $gbX86 = @(Select-GateBInstalledTsfPairs -OsArch 'x86' -WinDir 'C:\Windows' -RepoRoot 'R:\Hare')
    Assert-True ($gbX86.Count -eq 1 -and $gbX86[0].Name -eq 'System32\hare.dll') 'x86 Gate B must retain System32\hare.dll'

    $regAmd = Resolve-HareInstallRegistryPaths -OsArch 'AMD64'
    Assert-True ($regAmd.HareKey -eq 'HKLM:\SOFTWARE\WOW6432Node\Rime\Hare') "AMD64 HareKey=$($regAmd.HareKey)"
    Assert-True ($regAmd.UninstallKey -eq 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Hare') "AMD64 UninstallKey=$($regAmd.UninstallKey)"

    $regArm = Resolve-HareInstallRegistryPaths -OsArch 'ARM64'
    Assert-True ($regArm.HareKey -eq 'HKLM:\SOFTWARE\WOW6432Node\Rime\Hare') "ARM64 HareKey=$($regArm.HareKey)"
    Assert-True ($regArm.UninstallKey -eq 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Hare') "ARM64 UninstallKey=$($regArm.UninstallKey)"

    $regX86 = Resolve-HareInstallRegistryPaths -OsArch 'x86'
    Assert-True ($regX86.HareKey -eq 'HKLM:\SOFTWARE\Rime\Hare') "x86 HareKey=$($regX86.HareKey)"
    Assert-True ($regX86.UninstallKey -eq 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Hare') "x86 UninstallKey=$($regX86.UninstallKey)"

    $tpiText = [IO.File]::ReadAllText($tpiPath, [Text.Encoding]::UTF8)
    Assert-True ($tpiText.Contains('$tsfPairsForMenu = Select-GateBInstalledTsfPairs')) 'Installed Gate B must call Select-GateBInstalledTsfPairs'
    Assert-True ($tpiText.Contains('$regPaths = Resolve-HareInstallRegistryPaths')) 'Installed mode must call Resolve-HareInstallRegistryPaths'
    Assert-True (-not $tpiText.Contains('HKLM:\SOFTWARE\WOW6432Node\Rime\Hare')) 'test-post-install.ps1 must not hardcode WOW6432Node Hare key'
    Assert-True (-not $tpiText.Contains('HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Hare')) 'test-post-install.ps1 must not hardcode WOW6432Node Uninstall key'
  }
} finally {
  if (Test-Path -LiteralPath $tempRoot) {
    & pwsh -NoProfile -File $recycleScript -Path $tempRoot
  }
}

Write-Output "=== TestHareVersion summary: passed=$passed failed=$failed ==="
if ($failed -ne 0) { exit 1 }
exit 0

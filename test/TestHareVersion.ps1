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

    foreach ($forbidden in @('RMDir /r', 'CopyFiles', 'ValidateOldRoot')) {
      Assert-True (-not $nsi.Contains($forbidden)) "unexpected removed migration construct '$forbidden' in output/install.nsi"
    }

    foreach ($token in @(
      '!define WEASEL_VERSION 0.1.0',
      '!ifndef PRODUCT_VERSION',
      'VIProductVersion "${WEASEL_VERSION}.${WEASEL_BUILD}"',
      'LNKFORSETTING ${LANG_SIMPCHINESE} "【紫毫】紫毫设置"',
      'ExecWait ''"$INSTDIR\HareSetup.exe" $SetupMode'' $R0',
      'ExecWait ''"$INSTDIR\HareDeployer.exe" /deploy'' $R0',
      'DeleteRegKey /ifempty HKLM SOFTWARE\Rime',
      'payload_failed:',
      'setup_failed:',
      'deploy_failed:',
      'UNINST_SETUP_FAILED',
      'ExecWait ''"$INSTDIR\HareSetup.exe" /u'' $R0',
      'IfErrors uninst_setup_failed',
      'uninst_setup_failed:',
      'uninst_abort:',
      'uninst_setup_ok:'
    )) {
      Assert-True ($nsi.Contains($token)) "missing required token '$token' in output/install.nsi"
    }

    $uninstStart = $nsi.IndexOf('Section "Uninstall"')
    Assert-True ($uninstStart -ge 0) 'missing Section "Uninstall"'
    $uninstSection = $nsi.Substring($uninstStart)
    $execIdx = $uninstSection.IndexOf('ExecWait ''"$INSTDIR\HareSetup.exe" /u'' $R0')
    $abortIdx = $uninstSection.IndexOf('Abort')
    $delRegIdx = $uninstSection.IndexOf('DeleteRegKey')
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

  # 7. verify-hare.ps1 -Changed mapping for skin/ssf/skin-panel deployer files
  Run-Check 'verify-hare.ps1: -Changed maps Skin/Ssf/skin-panel deployer files to both skins and stage9' {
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
      'WeaselDeployer/SkinPanel.cpp',
      'WeaselDeployer/skin-panel.js'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True (-not $res.FallbackAll) "unexpected fallbackAll for $p"
      Assert-True (($res.Suites -contains 'skins') -and ($res.Suites -contains 'stage9')) "expected both skins and stage9 for $p, got: $($res.Suites -join ',')"
    }

    foreach ($p in @(
      'WeaselDeployer/SettingsPanel.cpp',
      'WeaselDeployer/WeaselDeployer.vcxproj',
      'WeaselTSF/LanguageBar.cpp',
      'WeaselServer/WeaselServer.rc'
    )) {
      $res = Resolve-SuitesForChangedPaths -Paths @($p)
      Assert-True ($res.Suites -contains 'live') "expected live suite for $p, got: $($res.Suites -join ',')"
    }
  }

  # 8. tools/test-post-install.ps1 AST parse check
  Run-Check 'test-post-install.ps1: AST parse' {
    $tpiPath = Join-Path $repoRoot 'tools\test-post-install.ps1'
    $tokens = $null
    $errors = $null
    [void][System.Management.Automation.Language.Parser]::ParseFile($tpiPath, [ref]$tokens, [ref]$errors)
    Assert-True ($errors.Count -eq 0) ("parse errors: " + (($errors | ForEach-Object { $_.Message }) -join '; '))
  }
} finally {
  if (Test-Path -LiteralPath $tempRoot) {
    & pwsh -NoProfile -File $recycleScript -Path $tempRoot
  }
}

Write-Output "=== TestHareVersion summary: passed=$passed failed=$failed ==="
if ($failed -ne 0) { exit 1 }
exit 0

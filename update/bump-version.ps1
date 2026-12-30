#!/usr/bin/env pwsh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka
param(
  [Parameter(Position = 0)]
  [Alias('NewVersion')]
  [string]$Version,
  [string]$BaseTag,
  [switch]$UpdateLog,
  [switch]$Commit,
  [switch]$Tag,
  [Alias('h')]
  [switch]$Help
)

$ErrorActionPreference = 'Stop'

function Show-Help {
  @(
    "-Version <X.Y.Z> (alias -NewVersion, or positional)"
    "`tTarget semantic version matching ^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$ (0..65535 per part),"
    "`tstrictly greater than the current version in VERSION."
    "-BaseTag <tag>"
    "`tBase version tag for -UpdateLog changelog generation (defaults to current VERSION)."
    "-UpdateLog"
    "`tPrepend generated commit entries to CHANGELOG.md."
    "-Commit"
    "`tExplicitly stage and commit updated VERSION (and CHANGELOG.md when -UpdateLog is set)."
    "-Tag"
    "`tExplicitly create an annotated Git tag for the new version (requires -Commit)."
    "-Help (alias -h)"
    "`tShow this help text."
  ) -join "`n" | Write-Host
}

function Parse-SemVer3 {
  param([string]$Value)
  if ($null -eq $Value) { return $null }
  $trimmed = $Value.Trim()
  if ($trimmed -notmatch '^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$') {
    return $null
  }
  $maj = [int64]$matches[1]
  $min = [int64]$matches[2]
  $pat = [int64]$matches[3]
  if ($maj -gt 65535 -or $min -gt 65535 -or $pat -gt 65535) {
    return $null
  }
  return @{
    major = [int]$maj
    minor = [int]$min
    patch = [int]$pat
    str   = "$maj.$min.$pat"
  }
}

function Compare-SemVer3 {
  param([hashtable]$A, [hashtable]$B)
  if ($A.major -ne $B.major) { return $A.major.CompareTo($B.major) }
  if ($A.minor -ne $B.minor) { return $A.minor.CompareTo($B.minor) }
  return $A.patch.CompareTo($B.patch)
}

function Restore-ModifiedFiles {
  param([hashtable]$Backups)
  foreach ($entry in $Backups.GetEnumerator()) {
    if ($null -ne $entry.Value) {
      [IO.File]::WriteAllBytes($entry.Key, $entry.Value)
      Write-Host "Restored $($entry.Key)"
    }
  }
}

function Update-Changelog {
  param([string]$NewTag, [string]$OldTag)
  $commits = & git log "$OldTag..HEAD" --pretty=format:"%s (%h)"
  if ($LASTEXITCODE -ne 0) {
    throw "git log failed for range $OldTag..HEAD"
  }
  $groupedCommits = [ordered]@{
    feat     = @()
    fix      = @()
    build    = @()
    ci       = @()
    docs     = @()
    style    = @()
    refactor = @()
    test     = @()
    chore    = @()
    commit   = @()
  }
  $groupedTitle = @{
    build    = "Builds"
    ci       = "Continuous Integration"
    fix      = "Bug Fixes"
    feat     = "Features"
    docs     = "Documents"
    style    = "Code Style"
    refactor = "Code Refactor"
    test     = "Tests"
    chore    = "Chores"
    commit   = "Commits"
  }
  foreach ($commit in $commits) {
    if ($commit -match '^(?i)(build|ci|fix|feat|docs|style|refactor|test|chore)(\([^\)]+\))?:') {
      $prefix = $matches[1].ToLowerInvariant()
      $groupedCommits[$prefix] += $commit
    } else {
      $groupedCommits["commit"] += $commit
    }
  }
  $changelog = ""
  foreach ($group in $groupedCommits.Keys) {
    if ($groupedCommits[$group].Count -gt 0) {
      $changelog += "`n#### " + $groupedTitle[$group] + "`n"
      foreach ($commit in $groupedCommits[$group]) {
        $msg = $commit -replace ("^" + $group + ":"), ''
        $changelog += "* $msg`n"
      }
    }
  }
  $currentDateTime = Get-Date -Format "yyyy-MM-dd"
  $changelogPath = Join-Path (Get-Location) "CHANGELOG.md"
  $fileContent = [IO.File]::ReadAllText($changelogPath, (New-Object Text.UTF8Encoding($false)))
  $contentAdd = "<a name=`"$NewTag`"></a>`n"
  $contentAdd += "## [$NewTag]($OldTag...$NewTag)($currentDateTime)`n"
  $noteFile = "$NewTag.txt"
  if (Test-Path -LiteralPath $noteFile) {
    $noteContent = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $noteFile).Path, (New-Object Text.UTF8Encoding($false)))
    $contentAdd += "`n$noteContent`n"
  }
  $contentAdd += $changelog
  Write-Host "`n$contentAdd`n"
  [IO.File]::WriteAllText($changelogPath, "$contentAdd`n$fileContent", (New-Object Text.UTF8Encoding($false)))
}

if ($Help -or [string]::IsNullOrWhiteSpace($Version)) {
  Show-Help
  exit 0
}

if ($Tag -and -not $Commit) {
  Write-Error "ERROR: -Tag requires -Commit."
  exit 1
}

if (-not ((Test-Path -LiteralPath "VERSION") -and (Test-Path -LiteralPath "weasel.sln"))) {
  Write-Error "ERROR: Run update/bump-version.ps1 from the Hare repository root (requires VERSION and weasel.sln)."
  exit 1
}

if (($UpdateLog -or $Commit -or $Tag) -and -not (Test-Path -LiteralPath ".git")) {
  Write-Error "ERROR: -UpdateLog, -Commit, and -Tag require a Git repository."
  exit 1
}

$versionPath = (Resolve-Path -LiteralPath "VERSION").Path
$rawOld = [IO.File]::ReadAllText($versionPath, [Text.Encoding]::ASCII)
$oldLines = @($rawOld -split "`r?`n" | Where-Object { $_ -ne '' })
if ($oldLines.Count -ne 1) {
  Write-Error "ERROR: VERSION must contain exactly one non-empty line."
  exit 1
}
$oldVersion = Parse-SemVer3 -Value $oldLines[0]
if ($null -eq $oldVersion) {
  Write-Error "ERROR: Invalid current VERSION value: '$($oldLines[0])'."
  exit 1
}

$newVersion = Parse-SemVer3 -Value $Version
if ($null -eq $newVersion) {
  Write-Error "ERROR: Invalid target version '$Version'. Expected X.Y.Z with numeric parts 0..65535 and no leading zeros."
  exit 1
}

if ([string]::IsNullOrWhiteSpace($BaseTag)) {
  $BaseTag = $oldVersion.str
} else {
  $parsedBase = Parse-SemVer3 -Value $BaseTag
  if ($null -eq $parsedBase) {
    Write-Error "ERROR: Invalid -BaseTag value '$BaseTag'."
    exit 1
  }
  $BaseTag = $parsedBase.str
}

$cmp = Compare-SemVer3 -A $newVersion -B $oldVersion
if ($cmp -eq 0) {
  Write-Error "ERROR: Target version $($newVersion.str) is the same as current VERSION $($oldVersion.str)."
  exit 1
}
if ($cmp -lt 0) {
  Write-Error "ERROR: Target version $($newVersion.str) is older than current VERSION $($oldVersion.str)."
  exit 1
}

Write-Host "Bumping VERSION from $($oldVersion.str) to $($newVersion.str) ..."

$backups = @{}
$modified = @()
try {
  $backups[$versionPath] = [IO.File]::ReadAllBytes($versionPath)
  [IO.File]::WriteAllText($versionPath, "$($newVersion.str)`n", (New-Object Text.UTF8Encoding($false)))
  $modified += "VERSION"
  Write-Host "VERSION updated to $($newVersion.str)"

  if ($UpdateLog) {
    $changelogPath = (Resolve-Path -LiteralPath "CHANGELOG.md").Path
    $backups[$changelogPath] = [IO.File]::ReadAllBytes($changelogPath)
    Update-Changelog -NewTag $newVersion.str -OldTag $BaseTag
    $modified += "CHANGELOG.md"
    Write-Host "CHANGELOG.md updated"
  }

  if ($Commit) {
    $releaseMessage = "chore(release): $($newVersion.str)"
    & git add -- @modified
    if ($LASTEXITCODE -ne 0) { throw "git add failed" }
    & git commit --message $releaseMessage
    if ($LASTEXITCODE -ne 0) { throw "git commit failed" }
    if ($Tag) {
      & git tag --annotate $newVersion.str --message $releaseMessage
      if ($LASTEXITCODE -ne 0) { throw "git tag failed" }
    }
  } else {
    Write-Host "No git commit or tag created. Pass -Commit (and optionally -Tag) to perform release git actions."
  }
} catch {
  Write-Host "ERROR: bump-version.ps1 failed: $($_.Exception.Message)"
  Write-Host "Restoring only files modified by this run (leaving unrelated working-tree changes untouched)."
  Restore-ModifiedFiles -Backups $backups
  exit 1
}

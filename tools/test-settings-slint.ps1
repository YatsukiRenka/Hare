# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka
# Runs headless Slint visual/UI tests (TestSettingsSlint.exe) and audits PE
# imports, delay-load boundaries, machine types, and staged runtime hashes.

param(
  [ValidateSet('Both', 'x64', 'Win32')]
  [string]$Arch = 'Both',
  [string]$OutDir = '',
  [string]$BaselinesDir = '',
  [switch]$UpdateBaselines,
  [switch]$SkipPeAudit
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
  $OutDir = Join-Path $repoRoot '.temp\settings-slint'
}
if ([string]::IsNullOrWhiteSpace($BaselinesDir)) {
  $BaselinesDir = Join-Path $repoRoot 'test\TestSettingsSlint\baselines'
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$arches = if ($Arch -eq 'Both') { @('x64', 'Win32') } else { @($Arch) }

foreach ($p in $arches) {
  $exe = Join-Path $repoRoot "msbuild\Release\$p\TestSettingsSlint.exe"
  if (-not (Test-Path -LiteralPath $exe)) {
    throw "Missing TestSettingsSlint executable: $exe"
  }
  $archOutDir = Join-Path $OutDir $p
  New-Item -ItemType Directory -Force -Path $archOutDir | Out-Null
  $cliArgs = @('--out', $archOutDir, '--baselines', $BaselinesDir)
  if ($UpdateBaselines) {
    $cliArgs += '--update-baselines'
  }
  $binDir = if ($p -eq 'Win32') { Join-Path $repoRoot 'output\Win32' } else { Join-Path $repoRoot 'output' }
  $prevPath = $env:PATH
  $env:PATH = "$binDir;$prevPath"
  try {
    Write-Host "[RUN] $exe $($cliArgs -join ' ')" -ForegroundColor Cyan
    & $exe @cliArgs
    if ($LASTEXITCODE -ne 0) {
      throw "TestSettingsSlint.exe ($p) failed with exit code $LASTEXITCODE"
    }
    $manifestPath = Join-Path $BaselinesDir 'baseline-manifest.json'
    if (-not (Test-Path -LiteralPath $manifestPath)) {
      throw "Missing baseline manifest: $manifestPath"
    }
    $manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $expectedShots = @($manifest.shots)
    if ($expectedShots.Count -ne 54) {
      throw "Expected 54 shots in $manifestPath, found $($expectedShots.Count)"
    }
    $missingShots = @($expectedShots | Where-Object {
      -not (Test-Path -LiteralPath (Join-Path $archOutDir $_.name))
    } | ForEach-Object { $_.name })
    if ($missingShots.Count -gt 0) {
      throw "Missing $($missingShots.Count) screenshot(s) in ${archOutDir}: $($missingShots -join ', ')"
    }
  } finally {
    $env:PATH = $prevPath
  }
}

if ($SkipPeAudit) {
  Write-Host '[INFO] PE audit skipped (-SkipPeAudit).' -ForegroundColor Yellow
  exit 0
}

if (-not ('HareSlintAudit.PeReader' -as [type])) {
  Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace HareSlintAudit {
  public sealed class PeInfo {
    public ushort Machine { get; set; }
    public List<string> Imports { get; set; } = new List<string>();
    public List<string> DelayImports { get; set; } = new List<string>();
  }

  public static class PeReader {
    private struct Section {
      public uint VirtualAddress;
      public uint VirtualSize;
      public uint PointerToRawData;
      public uint SizeOfRawData;
    }

    private static int RvaToOffset(uint rva, List<Section> sections) {
      foreach (var s in sections) {
        uint span = Math.Max(s.VirtualSize, s.SizeOfRawData);
        if (rva >= s.VirtualAddress && rva < s.VirtualAddress + span) {
          uint off = rva - s.VirtualAddress + s.PointerToRawData;
          return (int)off;
        }
      }
      return -1;
    }

    private static string ReadAsciiZ(byte[] data, int off) {
      if (off < 0 || off >= data.Length) return "";
      int end = off;
      while (end < data.Length && data[end] != 0) end++;
      return Encoding.ASCII.GetString(data, off, end - off);
    }

    public static PeInfo Inspect(string path) {
      byte[] data = File.ReadAllBytes(path);
      if (data.Length < 0x40 || data[0] != (byte)'M' || data[1] != (byte)'Z') {
        throw new InvalidDataException("Not a valid MZ/PE file: " + path);
      }
      int lfanew = BitConverter.ToInt32(data, 0x3C);
      if (lfanew <= 0 || lfanew + 24 > data.Length ||
          data[lfanew] != (byte)'P' || data[lfanew + 1] != (byte)'E' ||
          data[lfanew + 2] != 0 || data[lfanew + 3] != 0) {
        throw new InvalidDataException("Invalid PE signature: " + path);
      }
      ushort machine = BitConverter.ToUInt16(data, lfanew + 4);
      ushort numSections = BitConverter.ToUInt16(data, lfanew + 6);
      ushort optSize = BitConverter.ToUInt16(data, lfanew + 20);
      int optOff = lfanew + 24;
      ushort magic = BitConverter.ToUInt16(data, optOff);
      int dataDirOff;
      uint numDirs;
      if (magic == 0x20B) {
        numDirs = BitConverter.ToUInt32(data, optOff + 108);
        dataDirOff = optOff + 112;
      } else if (magic == 0x10B) {
        numDirs = BitConverter.ToUInt32(data, optOff + 92);
        dataDirOff = optOff + 96;
      } else {
        throw new InvalidDataException("Unknown PE optional header magic: " + path);
      }

      var sections = new List<Section>(numSections);
      int secOff = optOff + optSize;
      for (int i = 0; i < numSections; i++) {
        int o = secOff + i * 40;
        sections.Add(new Section {
          VirtualSize = BitConverter.ToUInt32(data, o + 8),
          VirtualAddress = BitConverter.ToUInt32(data, o + 12),
          SizeOfRawData = BitConverter.ToUInt32(data, o + 16),
          PointerToRawData = BitConverter.ToUInt32(data, o + 20),
        });
      }

      var info = new PeInfo { Machine = machine };

      if (numDirs > 1) {
        uint impRva = BitConverter.ToUInt32(data, dataDirOff + 1 * 8);
        if (impRva != 0) {
          int off = RvaToOffset(impRva, sections);
          while (off >= 0 && off + 20 <= data.Length) {
            uint nameRva = BitConverter.ToUInt32(data, off + 12);
            if (nameRva == 0) break;
            int nOff = RvaToOffset(nameRva, sections);
            string dll = ReadAsciiZ(data, nOff);
            if (!string.IsNullOrEmpty(dll)) info.Imports.Add(dll);
            off += 20;
          }
        }
      }

      if (numDirs > 13) {
        uint dImpRva = BitConverter.ToUInt32(data, dataDirOff + 13 * 8);
        if (dImpRva != 0) {
          int off = RvaToOffset(dImpRva, sections);
          while (off >= 0 && off + 32 <= data.Length) {
            uint attrs = BitConverter.ToUInt32(data, off);
            uint nameRva = BitConverter.ToUInt32(data, off + 4);
            if (nameRva == 0) break;
            int nOff = RvaToOffset(nameRva, sections);
            if ((attrs & 1) != 0 && nOff >= 0) {
              string dll = ReadAsciiZ(data, nOff);
              if (!string.IsNullOrEmpty(dll)) info.DelayImports.Add(dll);
            }
            off += 32;
          }
        }
      }

      return info;
    }
  }
}
'@
}

function Assert-PeIsolation {
  param(
    [Parameter(Mandatory = $true)][string]$RelPath,
    [Parameter(Mandatory = $true)][uint16]$ExpectedMachine,
    [switch]$ExpectSlintDelayLoadOnly
  )
  $full = Join-Path $repoRoot $RelPath
  if (-not (Test-Path -LiteralPath $full)) {
    throw "PE audit FAIL: missing binary $RelPath"
  }
  $info = [HareSlintAudit.PeReader]::Inspect($full)
  if ($info.Machine -ne $ExpectedMachine) {
    throw ("PE audit FAIL: {0} machine mismatch (got 0x{1:X4}, expected 0x{2:X4})" -f $RelPath, $info.Machine, $ExpectedMachine)
  }
  $allImports = @($info.Imports + $info.DelayImports)
  $wv = @($allImports | Where-Object { $_ -match '(?i)webview2' })
  if ($wv.Count -gt 0) {
    throw "PE audit FAIL: $RelPath imports WebView2: $($wv -join ', ')"
  }
  $normalSlint = @($info.Imports | Where-Object { $_ -match '(?i)slint' })
  $delaySlint = @($info.DelayImports | Where-Object { $_ -match '(?i)slint' })
  if ($ExpectSlintDelayLoadOnly) {
    if ($normalSlint.Count -gt 0) {
      throw "PE audit FAIL: $RelPath has normal Slint import(s): $($normalSlint -join ', ')"
    }
    if ($delaySlint -notcontains 'slint_cpp.dll') {
      throw "PE audit FAIL: $RelPath missing delay-loaded slint_cpp.dll (got: $($delaySlint -join ', '))"
    }
    Write-Host ("  [PASS] PE {0} (0x{1:X4}): slint_cpp.dll delay-load only, 0 normal Slint, 0 WebView2" -f $RelPath, $info.Machine) -ForegroundColor Green
  } else {
    if ($normalSlint.Count -gt 0 -or $delaySlint.Count -gt 0) {
      throw "PE audit FAIL: $RelPath unexpectedly references Slint (normal=$($normalSlint -join ',') delay=$($delaySlint -join ','))"
    }
    Write-Host ("  [PASS] PE {0} (0x{1:X4}): 0 Slint, 0 WebView2" -f $RelPath, $info.Machine) -ForegroundColor Green
  }
}

function Assert-StagedSlintManifest {
  param(
    [Parameter(Mandatory = $true)][string]$Platform,
    [Parameter(Mandatory = $true)][string]$BinRelDir,
    [Parameter(Mandatory = $true)][uint16]$ExpectedMachine
  )
  $manifestPath = Join-Path $repoRoot "deps\slint\1.19.1\$Platform\manifest.json"
  if (-not (Test-Path -LiteralPath $manifestPath)) {
    throw "Manifest audit FAIL: missing $manifestPath"
  }
  $manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
  $entries = @(
    @{ File = 'slint_cpp.dll'; Rel = "$Platform/bin/slint_cpp.dll" },
    @{ File = 'VCRUNTIME140.dll'; Rel = "$Platform/redist/VCRUNTIME140.dll" }
  )
  foreach ($e in $entries) {
    $staged = Join-Path $repoRoot (Join-Path $BinRelDir $e.File)
    if (-not (Test-Path -LiteralPath $staged)) {
      throw "Manifest audit FAIL: missing staged $BinRelDir\$($e.File)"
    }
    $info = [HareSlintAudit.PeReader]::Inspect($staged)
    if ($info.Machine -ne $ExpectedMachine) {
      throw ("Manifest audit FAIL: {0}\{1} machine mismatch (got 0x{2:X4}, expected 0x{3:X4})" -f $BinRelDir, $e.File, $info.Machine, $ExpectedMachine)
    }
    $mEntry = $manifest.files | Where-Object { $_.relative_path -eq $e.Rel } | Select-Object -First 1
    if ($null -eq $mEntry) {
      throw "Manifest audit FAIL: missing entry '$($e.Rel)' in $manifestPath"
    }
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $staged).Hash.ToLowerInvariant()
    $expHash = ([string]$mEntry.sha256).ToLowerInvariant()
    if ($hash -ne $expHash) {
      throw "Manifest audit FAIL: SHA-256 mismatch for $BinRelDir\$($e.File) (got $hash, expected $expHash)"
    }
    Write-Host ("  [PASS] Runtime {0}\{1} (0x{2:X4}): SHA-256 matches manifest ({3}...)" -f $BinRelDir, $e.File, $info.Machine, $hash.Substring(0, 12)) -ForegroundColor Green
  }
}

Write-Host "`n--- PE Delay-Load, Isolation & Runtime Manifest Audit ---" -ForegroundColor Cyan
if ($arches -contains 'x64') {
  Assert-PeIsolation -RelPath 'output\HareDeployer.exe' -ExpectedMachine 0x8664 -ExpectSlintDelayLoadOnly
  Assert-PeIsolation -RelPath 'output\HareServer.exe' -ExpectedMachine 0x8664
  Assert-PeIsolation -RelPath 'output\harex64.dll' -ExpectedMachine 0x8664
  Assert-StagedSlintManifest -Platform 'x64' -BinRelDir 'output' -ExpectedMachine 0x8664
}
if ($arches -contains 'Win32') {
  Assert-PeIsolation -RelPath 'output\Win32\HareDeployer.exe' -ExpectedMachine 0x014C -ExpectSlintDelayLoadOnly
  Assert-PeIsolation -RelPath 'output\Win32\HareServer.exe' -ExpectedMachine 0x014C
  Assert-PeIsolation -RelPath 'output\hare.dll' -ExpectedMachine 0x014C
  Assert-PeIsolation -RelPath 'output\HareSetup.exe' -ExpectedMachine 0x014C
  Assert-StagedSlintManifest -Platform 'Win32' -BinRelDir 'output\Win32' -ExpectedMachine 0x014C
}

Write-Host "=== test-settings-slint.ps1 ($Arch) PASSED ===" -ForegroundColor Green
exit 0

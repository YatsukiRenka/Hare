# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka
#
# One-time bootstrap script that fetches pinned Slint v1.19.1 source, builds
# the minimal winit-software + accessibility C++ shared SDK for x64 and Win32
# (Release MSVC cdylib), stages required VC++ Redist CRT DLLs, verifies PE
# headers/dependents, and installs normalized SDK artifacts + manifest.json
# under deps\slint\1.19.1\.

[CmdletBinding()]
param(
    [switch]$Force,
    [string[]]$Arch = @('x64', 'Win32')
)

$ErrorActionPreference = 'Stop'

# --- Pinned provenance ------------------------------------------------------
$SlintVersion = '1.19.1'
$SlintCommit = '5d235f5fbf237c74d18c1c6af4dd1821fe46acd0'
$SlintArchiveUrl = "https://github.com/slint-ui/slint/archive/refs/tags/v$SlintVersion.tar.gz"
$SlintArchiveSha256 = '9c921f375de12fcf8647ddf076cf13af579b5cff61db5800e378cbedea9bff19'
$SlintStyle = 'fluent'

$FeatureProfile = [ordered]@{
    BUILD_SHARED_LIBS                            = 'ON'
    SLINT_FEATURE_COMPILER                       = 'ON'
    SLINT_BUILD_RUNTIME                          = 'ON'
    SLINT_FEATURE_FREESTANDING                   = 'OFF'
    SLINT_FEATURE_BACKEND_WINIT                  = 'ON'
    SLINT_FEATURE_RENDERER_SOFTWARE              = 'ON'
    SLINT_FEATURE_ACCESSIBILITY                  = 'ON'
    SLINT_FEATURE_BACKEND_QT                     = 'OFF'
    SLINT_FEATURE_BACKEND_LINUXKMS               = 'OFF'
    SLINT_FEATURE_RENDERER_FEMTOVG               = 'OFF'
    SLINT_FEATURE_RENDERER_FEMTOVG_WGPU          = 'OFF'
    SLINT_FEATURE_RENDERER_SKIA                  = 'OFF'
    SLINT_FEATURE_RENDERER_SKIA_OPENGL           = 'OFF'
    SLINT_FEATURE_RENDERER_SKIA_VULKAN           = 'OFF'
    SLINT_FEATURE_RENDERER_SKIA_SOFTWARE         = 'OFF'
    SLINT_FEATURE_RENDERER_VELLO                 = 'OFF'
    SLINT_FEATURE_INTERPRETER                    = 'OFF'
    SLINT_FEATURE_LIVE_PREVIEW                   = 'OFF'
    SLINT_FEATURE_SYSTEM_TRAY                    = 'OFF'
    SLINT_FEATURE_TESTING                        = 'OFF'
    SLINT_FEATURE_SYSTEM_TESTING                 = 'OFF'
    SLINT_FEATURE_MCP                            = 'OFF'
    SLINT_FEATURE_EXPERIMENTAL                   = 'OFF'
    SLINT_FEATURE_GETTEXT                        = 'OFF'
    SLINT_FEATURE_SDF_FONTS                      = 'OFF'
    SLINT_STYLE                                  = $SlintStyle
}

$ArchMap = @{
    'x64' = @{
        Name        = 'x64'
        RustTarget  = 'x86_64-pc-windows-msvc'
        VcVarsArch  = 'x64'
        RedistSub   = 'x64'
        PeMachine   = '8664'
        CMakeArch   = 'x64'
    }
    'Win32' = @{
        Name        = 'Win32'
        RustTarget  = 'i686-pc-windows-msvc'
        VcVarsArch  = 'x64_x86'
        RedistSub   = 'x86'
        PeMachine   = '14C'
        CMakeArch   = 'Win32'
    }
}

$NormalizedArches = @()
foreach ($a in $Arch) {
    if ($a -ieq 'x64') { $NormalizedArches += 'x64' }
    elseif ($a -ieq 'Win32' -or $a -ieq 'x86') { $NormalizedArches += 'Win32' }
    else { throw "Unsupported -Arch value '$a'. Expected x64 or Win32." }
}
$NormalizedArches = @($NormalizedArches | Select-Object -Unique)

# --- Workspace paths & temp containment -------------------------------------
$RepoRoot = Split-Path -Parent $PSScriptRoot
$DepsDir = Join-Path $RepoRoot 'deps\slint'
$SdkRoot = Join-Path $DepsDir $SlintVersion
$HostBinDir = Join-Path $SdkRoot 'host\x64\bin'
$BuildRoot = Join-Path $RepoRoot '.temp\slint-build'
$SrcParent = Join-Path $BuildRoot 'src'
$SrcDir = Join-Path $SrcParent "slint-$SlintVersion"
$TmpDir = Join-Path $BuildRoot 'tmp'
$CargoTargetDir = Join-Path $BuildRoot 'cargo-target'
$ArchivePath = Join-Path $DepsDir "slint-$SlintVersion.tar.gz"

foreach ($d in @($DepsDir, $BuildRoot, $SrcParent, $TmpDir, $CargoTargetDir)) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

$env:TEMP = $TmpDir
$env:TMP = $TmpDir
$env:TMPDIR = $TmpDir
$env:CARGO_TARGET_DIR = $CargoTargetDir
$env:NoDefaultCurrentDirectoryInExePath = ''

# --- Resolve Rust explicitly ------------------------------------------------
function Get-EnvFromScopes {
    param([Parameter(Mandatory = $true)][string]$Name)
    $val = [Environment]::GetEnvironmentVariable($Name, 'Process')
    if (-not [string]::IsNullOrWhiteSpace($val)) { return $val }
    $val = [Environment]::GetEnvironmentVariable($Name, 'User')
    if (-not [string]::IsNullOrWhiteSpace($val)) { return $val }
    return [Environment]::GetEnvironmentVariable($Name, 'Machine')
}

if ([string]::IsNullOrWhiteSpace($env:RUSTUP_HOME)) {
    $resolvedRustup = Get-EnvFromScopes -Name 'RUSTUP_HOME'
    if (-not [string]::IsNullOrWhiteSpace($resolvedRustup)) {
        $env:RUSTUP_HOME = $resolvedRustup
    }
}
if ([string]::IsNullOrWhiteSpace($env:CARGO_HOME)) {
    $resolvedCargo = Get-EnvFromScopes -Name 'CARGO_HOME'
    if (-not [string]::IsNullOrWhiteSpace($resolvedCargo)) {
        $env:CARGO_HOME = $resolvedCargo
    }
}

$rustBinCandidates = New-Object System.Collections.Generic.List[string]
if (-not [string]::IsNullOrWhiteSpace($env:CARGO_HOME)) {
    $rustBinCandidates.Add((Join-Path $env:CARGO_HOME 'bin'))
}
if (-not [string]::IsNullOrWhiteSpace($env:USERPROFILE)) {
    $rustBinCandidates.Add((Join-Path $env:USERPROFILE '.cargo\bin'))
}
foreach ($scope in @('User', 'Machine')) {
    $scopePath = [Environment]::GetEnvironmentVariable('Path', $scope)
    if (-not [string]::IsNullOrWhiteSpace($scopePath)) {
        foreach ($entry in ($scopePath -split ';')) {
            $trimmed = $entry.Trim()
            if ($trimmed -and (Test-Path -LiteralPath (Join-Path $trimmed 'cargo.exe'))) {
                $rustBinCandidates.Add($trimmed)
            }
        }
    }
}
$prependBins = @($rustBinCandidates | Select-Object -Unique | Where-Object { Test-Path -LiteralPath $_ })
if ($prependBins.Count -gt 0) {
    $env:Path = ($prependBins -join ';') + ';' + $env:Path
}

$rustcExe = (Get-Command rustc.exe -ErrorAction SilentlyContinue).Source
$cargoExe = (Get-Command cargo.exe -ErrorAction SilentlyContinue).Source
$rustupExe = (Get-Command rustup.exe -ErrorAction SilentlyContinue).Source
if (-not $rustcExe -or -not $cargoExe -or -not $rustupExe) {
    throw "Rust toolchain (rustc/cargo/rustup) not found. Set CARGO_HOME/RUSTUP_HOME or add cargo/bin to PATH. Checked: $($rustBinCandidates -join ', ')"
}

$rustcVersion = (& $rustcExe --version).Trim()
$cargoVersion = (& $cargoExe --version).Trim()
$installedTargets = @(& $rustupExe target list --installed | ForEach-Object { $_.Trim() })
foreach ($archName in $NormalizedArches) {
    $t = $ArchMap[$archName].RustTarget
    if ($installedTargets -notcontains $t) {
        throw "Rust target '$t' is not installed. Run: rustup target add $t"
    }
}

# --- Resolve Visual Studio, CMake, Ninja, Redist ----------------------------
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    $vswhereCmd = Get-Command vswhere.exe -ErrorAction SilentlyContinue
    if ($vswhereCmd) { $vswhere = $vswhereCmd.Source }
}
if (-not $vswhere -or -not (Test-Path -LiteralPath $vswhere)) {
    throw "vswhere.exe not found at $vswhere"
}
$vswhereDir = Split-Path -Parent $vswhere
if (($env:Path -split ';') -notcontains $vswhereDir) {
    $env:Path = "$vswhereDir;$env:Path"
}
$vsPaths = @(& $vswhere -all -prerelease -products * -sort -property installationPath)
$vsPath = $null
$msvcToolsetVer = $null
foreach ($candidate in $vsPaths) {
    $vcvars = Join-Path $candidate 'VC\Auxiliary\Build\vcvarsall.bat'
    if (-not (Test-Path -LiteralPath $vcvars)) { continue }
    $toolDirs = @(Get-ChildItem -LiteralPath (Join-Path $candidate 'VC\Tools\MSVC') -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending)
    foreach ($td in $toolDirs) {
        if (Test-Path -LiteralPath (Join-Path $td.FullName 'atlmfc\include\atlbase.h')) {
            $vsPath = $candidate
            $msvcToolsetVer = $td.Name
            break
        }
    }
    if ($vsPath) { break }
}
if (-not $vsPath) {
    throw 'No Visual Studio installation with C++ ATL headers and vcvarsall.bat was found.'
}

$vcVarsBat = Join-Path $vsPath 'VC\Auxiliary\Build\vcvarsall.bat'
$cmakeExe = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$ninjaExe = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
if (-not (Test-Path -LiteralPath $cmakeExe)) {
    $cmakeExe = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
}
if (-not (Test-Path -LiteralPath $ninjaExe)) {
    $ninjaExe = (Get-Command ninja.exe -ErrorAction SilentlyContinue).Source
}
if (-not $cmakeExe -or -not (Test-Path -LiteralPath $cmakeExe)) { throw 'cmake.exe not found.' }
if (-not $ninjaExe -or -not (Test-Path -LiteralPath $ninjaExe)) { throw 'ninja.exe not found.' }

$redistRoot = Join-Path $vsPath 'VC\Redist\MSVC'
$redistVerDir = Get-ChildItem -LiteralPath $redistRoot -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
    Sort-Object { [version]$_.Name } -Descending |
    Select-Object -First 1
if (-not $redistVerDir) {
    throw "No VC++ Redistributable version directory found under $redistRoot"
}

$cmakeVersion = ((& $cmakeExe --version) | Select-Object -First 1).Trim()
$ninjaVersion = (& $ninjaExe --version).Trim()

function Get-DumpbinOutput([string]$VcArch, [string]$ArgsText) {
    $tmpOut = Join-Path $TmpDir ("dumpbin-" + [guid]::NewGuid().ToString('N') + '.txt')
    Invoke-InVcEnv $VcArch "dumpbin.exe $ArgsText > `"$tmpOut`""
    return [IO.File]::ReadAllText($tmpOut, [Text.Encoding]::UTF8)
}

function Invoke-InVcEnv([string]$VcArch, [string]$CommandLine) {
    $wrapperCmd = "call `"$vcVarsBat`" $VcArch >nul && $CommandLine"
    & cmd.exe /d /s /c $wrapperCmd
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed in vcvars($VcArch) environment with exit code $LASTEXITCODE"
    }
}

function Invoke-CaptureInVcEnv([string]$VcArch, [string]$CommandLine) {
    $tmpOut = Join-Path $TmpDir ("vccap-" + [guid]::NewGuid().ToString('N') + '.txt')
    Invoke-InVcEnv $VcArch "$CommandLine > `"$tmpOut`""
    return ([IO.File]::ReadAllText($tmpOut, [Text.Encoding]::UTF8)).Trim()
}

$windowsSdkRaw = Invoke-CaptureInVcEnv 'x64' 'set WindowsSDKVersion'
$windowsSdkVer = ''
if ($windowsSdkRaw -match '(?m)^WindowsSDKVersion=(.+)$') {
    $windowsSdkVer = $Matches[1].Trim().TrimEnd('\', '/', ' ')
}
if ([string]::IsNullOrWhiteSpace($windowsSdkVer)) {
    throw "Could not determine WindowsSDKVersion inside vcvars(x64) (got '$windowsSdkRaw')."
}

Write-Host "Using VS:    $vsPath (MSVC $msvcToolsetVer, WinSDK $windowsSdkVer, Redist $($redistVerDir.Name))"
Write-Host "Using CMake: $cmakeExe ($cmakeVersion)"
Write-Host "Using Ninja: $ninjaExe ($ninjaVersion)"
Write-Host "Using Rust:  $rustcVersion / $cargoVersion"

# --- Helper functions -------------------------------------------------------
function Get-FileSha256Hex([string]$Path) {
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
}

function ConvertTo-CanonicalFeaturesJson([hashtable]$Features) {
    $sorted = [ordered]@{}
    foreach ($k in ($Features.Keys | Sort-Object)) {
        $sorted[$k] = [string]$Features[$k]
    }
    return ($sorted | ConvertTo-Json -Compress)
}

$CanonicalFeaturesJson = ConvertTo-CanonicalFeaturesJson $FeatureProfile
$ToolchainFingerprint = [ordered]@{
    version             = $SlintVersion
    commit              = $SlintCommit
    archive_sha256      = $SlintArchiveSha256
    rustc_version       = $rustcVersion
    cargo_version       = $cargoVersion
    cmake_version       = $cmakeVersion
    ninja_version       = $ninjaVersion
    msvc_toolset        = $msvcToolsetVer
    vc_redist_version   = $redistVerDir.Name
    windows_sdk_version = $windowsSdkVer
    features_canonical  = $CanonicalFeaturesJson
}
$ToolchainFingerprintJson = ($ToolchainFingerprint | ConvertTo-Json -Compress)

function Get-InstalledHeaderFiles([string]$ArchName) {
    $hdrDir = Join-Path $SdkRoot "$ArchName\include\slint"
    if (-not (Test-Path -LiteralPath $hdrDir)) { return @() }
    return @(Get-ChildItem -LiteralPath $hdrDir -Recurse -File | Sort-Object FullName)
}

function Test-HostCompilerValid {
    $compilerPath = Join-Path $HostBinDir 'slint-compiler.exe'
    $x64ManifestPath = Join-Path $SdkRoot 'x64\manifest.json'
    if (-not (Test-Path -LiteralPath $compilerPath)) { return $false }
    if (-not (Test-Path -LiteralPath $x64ManifestPath)) { return $false }
    try {
        $m = Get-Content -LiteralPath $x64ManifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($m.toolchain_fingerprint -ne $ToolchainFingerprintJson) {
            Write-Host '  Host compiler invalid: toolchain fingerprint mismatch'
            return $false
        }
        Verify-PeMachine 'x64' $compilerPath
        $entry = @($m.files | Where-Object { $_.relative_path -eq 'host/x64/bin/slint-compiler.exe' }) | Select-Object -First 1
        if (-not $entry) {
            Write-Host '  Host compiler invalid: missing manifest hash entry'
            return $false
        }
        $actual = Get-FileSha256Hex $compilerPath
        if ($actual -ne $entry.sha256) {
            Write-Host "  Host compiler invalid: SHA-256 mismatch (expected $($entry.sha256), got $actual)"
            return $false
        }
        return $true
    } catch {
        Write-Host "  Host compiler invalid: $($_.Exception.Message)"
        return $false
    }
}

function Test-SdkCacheHit([string]$ArchName) {
    $info = $ArchMap[$ArchName]
    $manifestPath = Join-Path $SdkRoot "$ArchName\manifest.json"
    if (-not (Test-Path -LiteralPath $manifestPath)) { return $false }
    if (-not (Test-HostCompilerValid)) { return $false }
    try {
        $m = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
    } catch {
        return $false
    }
    if ($m.version -ne $SlintVersion) { return $false }
    if ($m.commit -ne $SlintCommit) { return $false }
    if ($m.archive_sha256 -ne $SlintArchiveSha256) { return $false }
    if ($m.arch -ne $ArchName) { return $false }
    if ($m.rust_target -ne $info.RustTarget) { return $false }
    if ($m.rustc_version -ne $rustcVersion) { return $false }
    if ($m.cargo_version -ne $cargoVersion) { return $false }
    if ($m.cmake_version -ne $cmakeVersion) { return $false }
    if ($m.ninja_version -ne $ninjaVersion) { return $false }
    if ($m.msvc_toolset -ne $msvcToolsetVer) { return $false }
    if ($m.windows_sdk_version -ne $windowsSdkVer) { return $false }
    if ($m.features_canonical -ne $CanonicalFeaturesJson) { return $false }
    if ($m.toolchain_fingerprint -ne $ToolchainFingerprintJson) { return $false }
    if (-not $m.files -or $m.files.Count -eq 0) { return $false }

    $actualHeaders = Get-InstalledHeaderFiles $ArchName
    if ($null -eq $m.header_count -or [int]$m.header_count -le 0 -or $actualHeaders.Count -ne [int]$m.header_count) {
        Write-Host "  Cache miss ($ArchName): header count mismatch (manifest=$($m.header_count), disk=$($actualHeaders.Count))"
        return $false
    }

    foreach ($entry in $m.files) {
        $fullPath = Join-Path $SdkRoot $entry.relative_path
        if (-not (Test-Path -LiteralPath $fullPath)) {
            Write-Host "  Cache miss ($ArchName): missing $($entry.relative_path)"
            return $false
        }
        if ((Get-FileSha256Hex $fullPath) -ne $entry.sha256) {
            Write-Host "  Cache miss ($ArchName): hash mismatch for $($entry.relative_path)"
            return $false
        }
    }
    return $true
}

function Parse-DumpbinDependents([string]$DumpText) {
    $deps = @()
    $inSection = $false
    foreach ($line in ($DumpText -split "`r?`n")) {
        if ($line -match 'Image has the following dependencies:') {
            $inSection = $true
            continue
        }
        if ($inSection) {
            if ($line -match '^\s*(Summary|Image has the following delay load)') {
                break
            }
            $trimmed = $line.Trim()
            if ($trimmed -match '^[A-Za-z0-9_.\-+]+\.dll$') {
                $deps += $trimmed
            }
        }
    }
    return @($deps | Select-Object -Unique)
}

function Copy-TreeForce([string]$SourceDir, [string]$DestDir) {
    New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
    Copy-Item -Path (Join-Path $SourceDir '*') -Destination $DestDir -Recurse -Force
}

function Get-ArchRedistDir([string]$ArchName) {
    $redistSub = $ArchMap[$ArchName].RedistSub
    $crtDir = Get-ChildItem -LiteralPath (Join-Path $redistVerDir.FullName $redistSub) -Directory |
        Where-Object { $_.Name -like 'Microsoft.VC*.CRT' } |
        Select-Object -First 1
    if (-not $crtDir) {
        throw "Microsoft.VC*.CRT directory not found under $($redistVerDir.FullName)\$redistSub"
    }
    return $crtDir.FullName
}

function Copy-And-VerifyRedist([string]$ArchName, [string]$DllPath, [string]$RedistDest) {
    $info = $ArchMap[$ArchName]
    $crtSrcDir = Get-ArchRedistDir $ArchName
    $available = @{}
    foreach ($f in (Get-ChildItem -LiteralPath $crtSrcDir -Filter '*.dll')) {
        $available[$f.Name.ToLowerInvariant()] = $f.FullName
    }

    $directDeps = Parse-DumpbinDependents (Get-DumpbinOutput $info.VcVarsArch "/dependents `"$DllPath`"")
    $queue = New-Object 'System.Collections.Generic.Queue[string]'
    $selected = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)

    foreach ($dep in $directDeps) {
        $lower = $dep.ToLowerInvariant()
        if ($available.ContainsKey($lower) -and $selected.Add($dep)) {
            $queue.Enqueue($dep)
        }
    }
    while ($queue.Count -gt 0) {
        $curr = $queue.Dequeue()
        $currPath = $available[$curr.ToLowerInvariant()]
        $subDeps = Parse-DumpbinDependents (Get-DumpbinOutput $info.VcVarsArch "/dependents `"$currPath`"")
        foreach ($sd in $subDeps) {
            $slower = $sd.ToLowerInvariant()
            if ($available.ContainsKey($slower) -and $selected.Add($sd)) {
                $queue.Enqueue($sd)
            }
        }
    }

    New-Item -ItemType Directory -Force -Path $RedistDest | Out-Null
    $copiedNames = @()
    foreach ($name in ($selected | Sort-Object)) {
        $src = $available[$name.ToLowerInvariant()]
        $dst = Join-Path $RedistDest $name
        Copy-Item -LiteralPath $src -Destination $dst -Force
        $copiedNames += $name
    }
    return [pscustomobject]@{
        DirectDependents = $directDeps
        RedistFiles      = $copiedNames
        CrtSourceDir     = $crtSrcDir
    }
}

function Verify-PeMachine([string]$ArchName, [string]$BinaryPath) {
    $info = $ArchMap[$ArchName]
    $headerText = Get-DumpbinOutput $info.VcVarsArch "/headers `"$BinaryPath`""
    if ($headerText -notmatch "^\s*$([regex]::Escape($info.PeMachine))\s+machine\b" -and
        $headerText -notmatch "(?m)^\s*$([regex]::Escape($info.PeMachine))\s+machine\b") {
        throw "PE machine mismatch for $BinaryPath (expected $($info.PeMachine))."
    }
}

function Build-SlintArch([string]$ArchName, [bool]$BuildHostCompiler) {
    $info = $ArchMap[$ArchName]
    $buildDir = Join-Path $BuildRoot "cmake-$ArchName"
    $installDir = Join-Path $BuildRoot "install-$ArchName"
    New-Item -ItemType Directory -Force -Path $buildDir, $installDir | Out-Null

    $cmakeArgs = @(
        '-S', "`"$(Join-Path $SrcDir 'api\cpp')`"",
        '-B', "`"$buildDir`"",
        '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release',
        "-DCMAKE_INSTALL_PREFIX=`"$installDir`"",
        "-DCMAKE_MAKE_PROGRAM=`"$ninjaExe`"",
        "-DRust_CARGO_TARGET=$($info.RustTarget)"
    )

    foreach ($kv in $FeatureProfile.GetEnumerator()) {
        if ($kv.Key -eq 'SLINT_FEATURE_COMPILER') { continue }
        $cmakeArgs += "-D$($kv.Key)=$($kv.Value)"
    }

    $hostCompilerPath = Join-Path $HostBinDir 'slint-compiler.exe'
    if ($BuildHostCompiler) {
        $cmakeArgs += '-DSLINT_FEATURE_COMPILER=ON'
        $cmakeArgs += '-DSLINT_COMPILER='
    } else {
        if (-not (Test-Path -LiteralPath $hostCompilerPath)) {
            throw "Host slint-compiler.exe not found at $hostCompilerPath. Build x64 first."
        }
        $cmakeArgs += '-DSLINT_FEATURE_COMPILER=OFF'
        $cmakeArgs += "-DSLINT_COMPILER=`"$hostCompilerPath`""
    }

    $configureCmd = "`"$cmakeExe`" " + ($cmakeArgs -join ' ')
    $buildCmd = "`"$cmakeExe`" --build `"$buildDir`" --config Release"
    $installCmd = "`"$cmakeExe`" --install `"$buildDir`" --config Release"

    Write-Host ""
    Write-Host "=== Configuring Slint $SlintVersion for $ArchName ($($info.RustTarget)) ==="
    $sw = [Diagnostics.Stopwatch]::StartNew()
    Invoke-InVcEnv $info.VcVarsArch $configureCmd

    Write-Host "=== Building Slint $SlintVersion for $ArchName ==="
    Invoke-InVcEnv $info.VcVarsArch $buildCmd

    Write-Host "=== Installing Slint $SlintVersion for $ArchName ==="
    Invoke-InVcEnv $info.VcVarsArch $installCmd
    $sw.Stop()
    Write-Host ("Completed $ArchName CMake build+install in {0:N2}s" -f $sw.Elapsed.TotalSeconds)

    # Normalize into deps\slint\1.19.1\<arch>\
    $targetSdkDir = Join-Path $SdkRoot $ArchName
    $incDest = Join-Path $targetSdkDir 'include'
    $libDest = Join-Path $targetSdkDir 'lib'
    $binDest = Join-Path $targetSdkDir 'bin'
    $redistDest = Join-Path $targetSdkDir 'redist'
    foreach ($d in @($incDest, $libDest, $binDest, $redistDest)) {
        New-Item -ItemType Directory -Force -Path $d | Out-Null
    }

    if ($BuildHostCompiler) {
        $builtCompiler = Join-Path $installDir 'bin\slint-compiler.exe'
        if (-not (Test-Path -LiteralPath $builtCompiler)) {
            throw "Expected slint-compiler.exe at $builtCompiler"
        }
        New-Item -ItemType Directory -Force -Path $HostBinDir | Out-Null
        Copy-Item -LiteralPath $builtCompiler -Destination $hostCompilerPath -Force
        Verify-PeMachine 'x64' $hostCompilerPath
    }

    $installedInc = Join-Path $installDir 'include'
    if (-not (Test-Path -LiteralPath $installedInc)) {
        throw "Installed include directory missing: $installedInc"
    }
    Copy-TreeForce $installedInc $incDest

    $installedLibDir = Join-Path $installDir 'lib'
    $installedDll = Join-Path $installedLibDir 'slint_cpp.dll'
    if (-not (Test-Path -LiteralPath $installedDll)) {
        $installedDll = Join-Path $installDir 'bin\slint_cpp.dll'
    }
    if (-not (Test-Path -LiteralPath $installedDll)) {
        throw "Installed slint_cpp.dll not found under $installDir"
    }
    $targetDll = Join-Path $binDest 'slint_cpp.dll'
    Copy-Item -LiteralPath $installedDll -Destination $targetDll -Force

    foreach ($impName in @('slint_cpp.dll.lib', 'slint_cpp.lib')) {
        $impSrc = Join-Path $installedLibDir $impName
        if (Test-Path -LiteralPath $impSrc) {
            Copy-Item -LiteralPath $impSrc -Destination (Join-Path $libDest $impName) -Force
        }
    }
    if (-not (Test-Path -LiteralPath (Join-Path $libDest 'slint_cpp.dll.lib'))) {
        throw "Expected import library slint_cpp.dll.lib in $libDest"
    }

    Verify-PeMachine $ArchName $targetDll
    $redistInfo = Copy-And-VerifyRedist $ArchName $targetDll $redistDest

    # Record file hashes (host compiler + target bin/lib/redist)
    $trackedFiles = @()
    $addFileRecord = {
        param([string]$AbsPath)
        $rel = $AbsPath.Substring($SdkRoot.Length).TrimStart('\', '/') -replace '\\', '/'
        $trackedFiles += [ordered]@{
            relative_path = $rel
            size_bytes    = (Get-Item -LiteralPath $AbsPath).Length
            sha256        = Get-FileSha256Hex $AbsPath
        }
    }
    $fileList = @(
        $hostCompilerPath,
        $targetDll,
        (Join-Path $libDest 'slint_cpp.dll.lib')
    )
    if (Test-Path -LiteralPath (Join-Path $libDest 'slint_cpp.lib')) {
        $fileList += (Join-Path $libDest 'slint_cpp.lib')
    }
    foreach ($rf in $redistInfo.RedistFiles) {
        $fileList += (Join-Path $redistDest $rf)
    }
    $headerFiles = Get-InstalledHeaderFiles $ArchName
    foreach ($hf in $headerFiles) {
        $fileList += $hf.FullName
    }
    $filesManifest = @()
    foreach ($abs in $fileList) {
        $rel = $abs.Substring($SdkRoot.Length).TrimStart('\', '/') -replace '\\', '/'
        $filesManifest += [ordered]@{
            relative_path = $rel
            size_bytes    = (Get-Item -LiteralPath $abs).Length
            sha256        = Get-FileSha256Hex $abs
        }
    }

    $manifest = [ordered]@{
        version               = $SlintVersion
        commit                = $SlintCommit
        archive_sha256        = $SlintArchiveSha256
        arch                  = $ArchName
        rust_target           = $info.RustTarget
        rustc_version         = $rustcVersion
        cargo_version         = $cargoVersion
        msvc_toolset          = $msvcToolsetVer
        windows_sdk_version   = $windowsSdkVer
        vc_redist_version     = $redistVerDir.Name
        vc_redist_source      = $redistInfo.CrtSourceDir
        cmake_version         = $cmakeVersion
        ninja_version         = $ninjaVersion
        toolchain_fingerprint = $ToolchainFingerprintJson
        header_count          = $headerFiles.Count
        build_duration_sec    = [math]::Round($sw.Elapsed.TotalSeconds, 2)
        features              = $FeatureProfile
        features_canonical    = $CanonicalFeaturesJson
        direct_dependents     = $redistInfo.DirectDependents
        redist_files          = $redistInfo.RedistFiles
        files                 = $filesManifest
    }

    $manifestPath = Join-Path $targetSdkDir 'manifest.json'
    $manifest | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
    Write-Host "Wrote manifest: $manifestPath"
    Write-Host "  slint_cpp.dll size: $((Get-Item -LiteralPath $targetDll).Length) bytes"
    Write-Host "  Direct dependents:  $($redistInfo.DirectDependents -join ', ')"
    Write-Host "  Staged CRT redist:  $($redistInfo.RedistFiles -join ', ')"
}

# --- Main -------------------------------------------------------------------
$totalSw = [Diagnostics.Stopwatch]::StartNew()
$needBuild = @()
foreach ($a in $NormalizedArches) {
    if (-not $Force -and (Test-SdkCacheHit $a)) {
        Write-Host "Cache hit for Slint $SlintVersion ($a), skipping build."
    } else {
        $needBuild += $a
    }
}

if ($needBuild.Count -eq 0) {
    Write-Host "All requested Slint $SlintVersion SDK architectures are up to date."
    exit 0
}

# Ensure pinned source archive exists and matches SHA-256
if (-not (Test-Path -LiteralPath $ArchivePath)) {
    Write-Host "Downloading $SlintArchiveUrl ..."
    & curl.exe -fL --retry 3 -o $ArchivePath $SlintArchiveUrl
    if ($LASTEXITCODE -ne 0) { throw "Failed to download Slint $SlintVersion archive." }
}
$actualArchiveHash = Get-FileSha256Hex $ArchivePath
if ($actualArchiveHash -ne $SlintArchiveSha256) {
    throw "Archive SHA-256 mismatch for $ArchivePath (expected $SlintArchiveSha256, got $actualArchiveHash)."
}

if (-not (Test-Path -LiteralPath (Join-Path $SrcDir 'Cargo.toml'))) {
    Write-Host "Extracting $ArchivePath to $SrcParent ..."
    & tar.exe -xzf $ArchivePath -C $SrcParent
    if ($LASTEXITCODE -ne 0) { throw "Failed to extract $ArchivePath." }
}

$hostCompilerPath = Join-Path $HostBinDir 'slint-compiler.exe'
$needHostCompiler = $Force -or (-not (Test-HostCompilerValid))

# Always build x64 first when needed so host slint-compiler.exe is ready for Win32
$orderedBuild = @()
if ($needBuild -contains 'x64') { $orderedBuild += 'x64' }
elseif ($needHostCompiler) { $orderedBuild += 'x64' }
if ($needBuild -contains 'Win32') { $orderedBuild += 'Win32' }

foreach ($archName in $orderedBuild) {
    $isHost = ($archName -eq 'x64') -and $needHostCompiler
    Build-SlintArch -ArchName $archName -BuildHostCompiler $isHost
    if ($isHost) { $needHostCompiler = $false }
}

$totalSw.Stop()
Write-Host ""
Write-Host ("Slint $SlintVersion bootstrap finished in {0:N2}s" -f $totalSw.Elapsed.TotalSeconds)
exit 0

#!/usr/bin/env pwsh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Yatsuki Renka
# Post-build / post-install live smoke verification gate for Hare:
#   Gate A: Real HareDeployer.exe /settings launch (direct & SW_HIDE), visible
#           WebView2 window responsiveness, foreground/top-Z check on direct
#           launch, and clean WM_CLOSE exit code 0.
#   Gate B: Compiled PE menu resource parity across all 3 languages (TSF vs Server)
#           with explicit LANGID verification and zero removed command IDs.
#   Gate C (-Mode Installed): Disk SHA-256 parity, VERSION-derived DisplayVersion,
#           full-session in-memory host mapping (K32GetMappedFileNameW + PE header)
#           with UNCHECKED reporting, and PendingFileRenameOperations.

param(
  [ValidateSet('Build', 'Installed')]
  [string]$Mode = 'Build',
  [ValidateSet('Both', 'x64', 'Win32')]
  [string]$Arch = 'Both',
  [int]$Repetitions = 2,
  [int]$LaunchTimeoutSec = 15,
  [int]$CloseTimeoutSec = 10,
  [switch]$AllowStaleHosts
)

$ErrorActionPreference = 'Stop'

if ($Repetitions -lt 1) {
  throw '-Repetitions must be >= 1.'
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

function Get-ExpectedDisplayVersion {
  param([Parameter(Mandatory = $true)][string]$VersionFilePath)
  if (-not (Test-Path -LiteralPath $VersionFilePath)) {
    throw "Missing VERSION file: $VersionFilePath"
  }
  $raw = ([IO.File]::ReadAllText($VersionFilePath, [Text.Encoding]::ASCII)).Trim()
  if ($raw -notmatch '^\d+\.\d+\.\d+$') {
    throw "Invalid VERSION format in ${VersionFilePath}: '$raw'"
  }
  return "$raw.0"
}

function Resolve-GateCExitDecision {
  param(
    [Parameter(Mandatory = $true)][int]$FailureCount,
    [Parameter(Mandatory = $true)][int]$StaleCount,
    [Parameter(Mandatory = $true)][bool]$AllowStaleHosts,
    [Parameter(Mandatory = $true)][string]$Mode,
    [Parameter(Mandatory = $true)][double]$ElapsedSeconds
  )
  if ($FailureCount -gt 0) {
    return [PSCustomObject]@{
      ExitCode = 1
      Verdict  = 'FAIL'
      Banner   = ("=== test-post-install.ps1 ($Mode) FAILED in {0:N2} s (verdict=FAIL, failures=$FailureCount, stale=$StaleCount) ===" -f $ElapsedSeconds)
    }
  }
  if ($StaleCount -gt 0 -and -not $AllowStaleHosts) {
    return [PSCustomObject]@{
      ExitCode = 3
      Verdict  = 'RELOGIN_REQUIRED'
      Banner   = ("=== test-post-install.ps1 ($Mode) RELOGIN_REQUIRED in {0:N2} s (verdict=RELOGIN_REQUIRED, stale=$StaleCount) ===" -f $ElapsedSeconds)
    }
  }
  if ($StaleCount -gt 0 -and $AllowStaleHosts) {
    return [PSCustomObject]@{
      ExitCode = 0
      Verdict  = 'RELOGIN_REQUIRED'
      Banner   = ("=== test-post-install.ps1 ($Mode) COMPLETED WITH -AllowStaleHosts in {0:N2} s (verdict=RELOGIN_REQUIRED, stale=$StaleCount) ===" -f $ElapsedSeconds)
    }
  }
  return [PSCustomObject]@{
    ExitCode = 0
    Verdict  = 'PASS'
    Banner   = ("=== test-post-install.ps1 ($Mode) PASSED in {0:N2} s (verdict=PASS) ===" -f $ElapsedSeconds)
  }
}

function Evaluate-GateCProcessScan {
  param(
    [Parameter(Mandatory = $true)]$ScanResult,
    [Parameter(Mandatory = $true)]$DiskPeX64,
    [Parameter(Mandatory = $true)]$DiskPeX86
  )

  $staleModules = New-Object System.Collections.Generic.List[object]
  $currentModules = New-Object System.Collections.Generic.List[object]
  $reasons = New-Object System.Collections.Generic.List[string]

  if ($ScanResult.ModuleEnumFailed) {
    if ($ScanResult.AccessError) {
      $reasons.Add([string]$ScanResult.AccessError)
    } else {
      $reasons.Add('ModuleEnumFailed')
    }
  }
  if ([int]$ScanResult.PathLookupFailures -gt 0) {
    $reasons.Add("PathLookupFailures=$($ScanResult.PathLookupFailures)")
  }
  if ([int]$ScanResult.PeHeaderReadFailures -gt 0) {
    $reasons.Add("PeHeaderReadFailures=$($ScanResult.PeHeaderReadFailures)")
  }

  foreach ($m in @($ScanResult.Modules)) {
    $mappedFileName = [System.IO.Path]::GetFileName([string]$m.MappedPath)
    $isOldName = ($mappedFileName -match '^hare(x64)?\.dll\.old\.\d+$')
    if (-not $isOldName -and -not [bool]$m.PeHeaderValid) {
      # Unreadable PE header must stay UNCHECKED, never reported as false STALE.
      continue
    }
    $expectedPe = if ($m.Magic -eq 0x10B) {
      $DiskPeX86
    } elseif ($m.Magic -eq 0x20B) {
      $DiskPeX64
    } else {
      $null
    }
    $isStale = $isOldName -or
               ($null -eq $expectedPe) -or
               ($m.Magic -ne $expectedPe.Magic) -or
               ($m.TimeDateStamp -ne $expectedPe.TimeDateStamp) -or
               ($m.SizeOfImage -ne $expectedPe.SizeOfImage)
    if ($isStale) {
      $staleModules.Add([PSCustomObject]@{
        Module     = $m
        ExpectedPe = $expectedPe
      })
    } else {
      $currentModules.Add($m)
    }
  }

  $isUnchecked = ($reasons.Count -gt 0)
  return [PSCustomObject]@{
    IsUnchecked    = $isUnchecked
    IsChecked      = (-not $isUnchecked)
    Reason         = ($reasons -join '; ')
    StaleModules   = $staleModules.ToArray()
    CurrentModules = $currentModules.ToArray()
  }
}

function Select-HarePendingRenameEntries {
  param([string[]]$Entries = @())
  $matched = @($Entries | Where-Object {
    $_ -and ($_ -match '(?i)(?:^|[\\/])hare(?:x64)?\.dll(?:\.old\.\d+)?$')
  })
  return [string[]]$matched
}

if (-not ('HarePostInstall.Native' -as [type])) {
  Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

namespace HarePostInstall {
  public sealed class MenuEntryInfo {
    public int Index { get; set; }
    public bool IsSeparator { get; set; }
    public uint CommandId { get; set; }
    public string Caption { get; set; }
  }

  public sealed class WindowProbeResult {
    public IntPtr Hwnd { get; set; }
    public bool Visible { get; set; }
    public string Title { get; set; }
    public bool Responsive { get; set; }
    public bool IsForeground { get; set; }
    public bool IsTopNonTopmostVisible { get; set; }
    public string WebViewChildClass { get; set; }
  }

  public sealed class MappedModuleInfo {
    public int Pid { get; set; }
    public string ProcessName { get; set; }
    public string MappedPath { get; set; }
    public uint TimeDateStamp { get; set; }
    public uint SizeOfImage { get; set; }
    public ushort Magic { get; set; }
    public bool PeHeaderValid { get; set; }
  }

  public sealed class ProcessScanResult {
    public int Pid { get; set; }
    public string ProcessName { get; set; }
    public bool ModuleEnumFailed { get; set; }
    public int PathLookupFailures { get; set; }
    public int PeHeaderReadFailures { get; set; }
    public string AccessError { get; set; }
    public List<MappedModuleInfo> Modules { get; set; }

    public ProcessScanResult() {
      Modules = new List<MappedModuleInfo>();
    }
  }

  public sealed class PeHeaderInfo {
    public uint TimeDateStamp { get; set; }
    public uint SizeOfImage { get; set; }
    public ushort Magic { get; set; }
  }

  public static class Native {
    private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
    private delegate bool EnumResLangProc(IntPtr hModule, IntPtr lpszType, IntPtr lpszName, ushort wIDLanguage, IntPtr lParam);

    private const uint SEE_MASK_NOCLOSEPROCESS = 0x00000040;
    private const int SW_HIDE = 0;
    private const uint WM_NULL = 0x0000;
    private const uint WM_CLOSE = 0x0010;
    private const uint SMTO_ABORTIFHUNG = 0x0002;
    private const uint LOAD_LIBRARY_AS_DATAFILE = 0x00000002;
    private const uint LOAD_LIBRARY_AS_IMAGE_RESOURCE = 0x00000020;
    private const int RT_MENU = 4;
    private const uint MIIM_ID = 0x00000002;
    private const uint MIIM_STRING = 0x00000040;
    private const uint MIIM_FTYPE = 0x00000100;
    private const uint MFT_SEPARATOR = 0x00000800;
    private const uint PROCESS_QUERY_INFORMATION = 0x0400;
    private const uint PROCESS_VM_READ = 0x0010;
    private const uint LIST_MODULES_ALL = 0x03;
    private const uint WAIT_OBJECT_0 = 0x00000000;
    private const uint GW_HWNDPREV = 3;
    private const int GWL_EXSTYLE = -20;
    private const int WS_EX_TOPMOST = 0x00000008;
    private const int DWMWA_CLOAKED = 14;

    [StructLayout(LayoutKind.Sequential)]
    private struct RECT {
      public int Left;
      public int Top;
      public int Right;
      public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct SHELLEXECUTEINFOW {
      public int cbSize;
      public uint fMask;
      public IntPtr hwnd;
      [MarshalAs(UnmanagedType.LPWStr)] public string lpVerb;
      [MarshalAs(UnmanagedType.LPWStr)] public string lpFile;
      [MarshalAs(UnmanagedType.LPWStr)] public string lpParameters;
      [MarshalAs(UnmanagedType.LPWStr)] public string lpDirectory;
      public int nShow;
      public IntPtr hInstApp;
      public IntPtr lpIDList;
      [MarshalAs(UnmanagedType.LPWStr)] public string lpClass;
      public IntPtr hkeyClass;
      public uint dwHotKey;
      public IntPtr hIconOrMonitor;
      public IntPtr hProcess;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct MENUITEMINFOW {
      public uint cbSize;
      public uint fMask;
      public uint fType;
      public uint fState;
      public uint wID;
      public IntPtr hSubMenu;
      public IntPtr hbmpChecked;
      public IntPtr hbmpUnchecked;
      public UIntPtr dwItemData;
      public IntPtr dwTypeData;
      public uint cch;
      public IntPtr hbmpItem;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool ShellExecuteExW(ref SHELLEXECUTEINFOW lpExecInfo);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern uint GetProcessId(IntPtr hProcess);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool GetExitCodeProcess(IntPtr hProcess, out uint lpExitCode);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool TerminateProcess(IntPtr hProcess, uint uExitCode);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr hObject);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr LoadLibraryExW(string lpLibFileName, IntPtr hFile, uint dwFlags);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool FreeLibrary(IntPtr hModule);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool EnumResourceLanguagesW(IntPtr hModule, IntPtr lpType, IntPtr lpName, EnumResLangProc lpEnumFunc, IntPtr lParam);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr FindResourceExW(IntPtr hModule, IntPtr lpType, IntPtr lpName, ushort wLanguage);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LoadResource(IntPtr hModule, IntPtr hResInfo);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr LockResource(IntPtr hResData);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr OpenProcess(uint dwDesiredAccess, bool bInheritHandle, int dwProcessId);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool ReadProcessMemory(IntPtr hProcess, IntPtr lpBaseAddress, byte[] lpBuffer, IntPtr nSize, out IntPtr lpNumberOfBytesRead);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint K32GetMappedFileNameW(IntPtr hProcess, IntPtr lpv, StringBuilder lpFilename, uint nSize);

    [DllImport("psapi.dll", SetLastError = true)]
    private static extern bool EnumProcessModulesEx(IntPtr hProcess, [Out] IntPtr[] lphModule, uint cb, out uint lpcbNeeded, uint dwFilterFlag);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool EnumChildWindows(IntPtr hWndParent, EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowTextW(IntPtr hWnd, StringBuilder lpString, int nMaxCount);

    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool IsIconic(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll")]
    private static extern IntPtr GetWindow(IntPtr hWnd, uint uCmd);

    [DllImport("user32.dll")]
    private static extern int GetWindowLongW(IntPtr hWnd, int nIndex);

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("dwmapi.dll")]
    private static extern int DwmGetWindowAttribute(IntPtr hwnd, int dwAttribute, out int pvAttribute, int cbAttribute);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool PostMessageW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SendMessageTimeoutW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam, uint fuFlags, uint uTimeout, out IntPtr lpdwResult);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr LoadMenuIndirectW(IntPtr lpMenuTemplate);

    [DllImport("user32.dll")]
    private static extern IntPtr GetSubMenu(IntPtr hMenu, int nPos);

    [DllImport("user32.dll")]
    private static extern int GetMenuItemCount(IntPtr hMenu);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool GetMenuItemInfoW(IntPtr hmenu, uint item, bool fByPosition, ref MENUITEMINFOW lpmii);

    [DllImport("user32.dll")]
    private static extern bool DestroyMenu(IntPtr hMenu);

    private static bool IsCloaked(IntPtr hwnd) {
      int cloaked = 0;
      return DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, out cloaked, sizeof(int)) == 0 && cloaked != 0;
    }

    private static bool ComputeIsTopNonTopmostVisible(IntPtr targetHwnd, uint targetPid) {
      if (!IsWindowVisible(targetHwnd) || IsIconic(targetHwnd)) {
        return false;
      }
      IntPtr cur = GetWindow(targetHwnd, GW_HWNDPREV);
      while (cur != IntPtr.Zero) {
        if (IsWindowVisible(cur) && !IsIconic(cur) && !IsCloaked(cur)) {
          int exStyle = GetWindowLongW(cur, GWL_EXSTYLE);
          if ((exStyle & WS_EX_TOPMOST) == 0) {
            uint pid;
            GetWindowThreadProcessId(cur, out pid);
            if (pid != targetPid) {
              RECT rc;
              if (GetWindowRect(cur, out rc) && rc.Right > rc.Left && rc.Bottom > rc.Top) {
                return false;
              }
            }
          }
        }
        cur = GetWindow(cur, GW_HWNDPREV);
      }
      return true;
    }

    public static IntPtr LaunchShellExecuteHidden(string exePath, string args, string workDir, out uint pid) {
      SHELLEXECUTEINFOW sei = new SHELLEXECUTEINFOW();
      sei.cbSize = Marshal.SizeOf<SHELLEXECUTEINFOW>();
      sei.fMask = SEE_MASK_NOCLOSEPROCESS;
      sei.lpVerb = null;
      sei.lpFile = exePath;
      sei.lpParameters = args;
      sei.lpDirectory = workDir;
      sei.nShow = SW_HIDE;
      if (!ShellExecuteExW(ref sei)) {
        throw new Win32Exception(Marshal.GetLastWin32Error(), "ShellExecuteExW failed for " + exePath);
      }
      if (sei.hProcess == IntPtr.Zero) {
        throw new InvalidOperationException("ShellExecuteExW returned no process handle for " + exePath);
      }
      pid = GetProcessId(sei.hProcess);
      return sei.hProcess;
    }

    public static WindowProbeResult ProbeSettingsWindow(uint targetPid) {
      WindowProbeResult found = null;
      IntPtr fg = GetForegroundWindow();
      EnumWindows((hwnd, lParam) => {
        uint wndPid;
        GetWindowThreadProcessId(hwnd, out wndPid);
        if (wndPid != targetPid) return true;
        StringBuilder cls = new StringBuilder(256);
        GetClassNameW(hwnd, cls, cls.Capacity);
        if (cls.ToString() != "HareCloudSyncSettings") return true;

        StringBuilder title = new StringBuilder(512);
        GetWindowTextW(hwnd, title, title.Capacity);
        bool visible = IsWindowVisible(hwnd);
        IntPtr msgResult;
        bool responsive = SendMessageTimeoutW(hwnd, WM_NULL, IntPtr.Zero, IntPtr.Zero, SMTO_ABORTIFHUNG, 2000, out msgResult) != IntPtr.Zero;
        bool isFg = (fg == hwnd);
        bool isTop = visible && ComputeIsTopNonTopmostVisible(hwnd, targetPid);
        string webViewClass = "";
        EnumChildWindows(hwnd, (child, cp) => {
          StringBuilder ccls = new StringBuilder(256);
          GetClassNameW(child, ccls, ccls.Capacity);
          string name = ccls.ToString();
          if (name.StartsWith("Chrome_WidgetWin_", StringComparison.Ordinal) ||
              name.IndexOf("WebView2", StringComparison.OrdinalIgnoreCase) >= 0) {
            webViewClass = name;
            return false;
          }
          return true;
        }, IntPtr.Zero);

        found = new WindowProbeResult {
          Hwnd = hwnd,
          Visible = visible,
          Title = title.ToString(),
          Responsive = responsive,
          IsForeground = isFg,
          IsTopNonTopmostVisible = isTop,
          WebViewChildClass = webViewClass
        };
        return false;
      }, IntPtr.Zero);
      return found;
    }

    public static bool PostClose(IntPtr hwnd) {
      return PostMessageW(hwnd, WM_CLOSE, IntPtr.Zero, IntPtr.Zero);
    }

    public static List<ushort> GetMenuResourceLanguages(string pePath, int menuId) {
      IntPtr hMod = LoadLibraryExW(pePath, IntPtr.Zero, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
      if (hMod == IntPtr.Zero) {
        throw new Win32Exception(Marshal.GetLastWin32Error(), "LoadLibraryExW failed for " + pePath);
      }
      try {
        List<ushort> langs = new List<ushort>();
        EnumResourceLanguagesW(hMod, (IntPtr)RT_MENU, (IntPtr)menuId, (h, t, n, lang, l) => {
          langs.Add(lang);
          return true;
        }, IntPtr.Zero);
        return langs;
      } finally {
        FreeLibrary(hMod);
      }
    }

    public static List<MenuEntryInfo> ExtractPopupMenu(string pePath, int menuId, ushort langId) {
      IntPtr hMod = LoadLibraryExW(pePath, IntPtr.Zero, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
      if (hMod == IntPtr.Zero) {
        throw new Win32Exception(Marshal.GetLastWin32Error(), "LoadLibraryExW failed for " + pePath);
      }
      try {
        IntPtr hRes = FindResourceExW(hMod, (IntPtr)RT_MENU, (IntPtr)menuId, langId);
        if (hRes == IntPtr.Zero) {
          throw new Win32Exception(Marshal.GetLastWin32Error(),
            string.Format("FindResourceExW(RT_MENU, {0}, 0x{1:X4}) failed in {2}", menuId, langId, pePath));
        }
        IntPtr hMem = LoadResource(hMod, hRes);
        if (hMem == IntPtr.Zero) {
          throw new Win32Exception(Marshal.GetLastWin32Error(), "LoadResource failed in " + pePath);
        }
        IntPtr ptr = LockResource(hMem);
        if (ptr == IntPtr.Zero) {
          throw new InvalidOperationException("LockResource returned null in " + pePath);
        }
        IntPtr hMenu = LoadMenuIndirectW(ptr);
        if (hMenu == IntPtr.Zero) {
          throw new Win32Exception(Marshal.GetLastWin32Error(), "LoadMenuIndirectW failed in " + pePath);
        }
        try {
          IntPtr hSub = GetSubMenu(hMenu, 0);
          if (hSub == IntPtr.Zero) {
            throw new InvalidOperationException(string.Format("GetSubMenu(0) returned null for menu {0} (0x{1:X4}) in {2}", menuId, langId, pePath));
          }
          int count = GetMenuItemCount(hSub);
          List<MenuEntryInfo> entries = new List<MenuEntryInfo>(count);
          for (int i = 0; i < count; i++) {
            MENUITEMINFOW mii = new MENUITEMINFOW();
            mii.cbSize = (uint)Marshal.SizeOf<MENUITEMINFOW>();
            mii.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING;
            mii.dwTypeData = IntPtr.Zero;
            if (!GetMenuItemInfoW(hSub, (uint)i, true, ref mii)) {
              throw new Win32Exception(Marshal.GetLastWin32Error(), "GetMenuItemInfoW failed at index " + i);
            }
            bool isSep = (mii.fType & MFT_SEPARATOR) != 0;
            if (isSep) {
              entries.Add(new MenuEntryInfo { Index = i, IsSeparator = true, CommandId = 0, Caption = "" });
              continue;
            }
            string caption = "";
            if (mii.cch > 0) {
              IntPtr buf = Marshal.AllocHGlobal((int)(mii.cch + 1) * 2);
              try {
                mii.dwTypeData = buf;
                mii.cch = mii.cch + 1;
                if (!GetMenuItemInfoW(hSub, (uint)i, true, ref mii)) {
                  throw new Win32Exception(Marshal.GetLastWin32Error(), "GetMenuItemInfoW text failed at index " + i);
                }
                caption = Marshal.PtrToStringUni(buf) ?? "";
              } finally {
                Marshal.FreeHGlobal(buf);
              }
            }
            entries.Add(new MenuEntryInfo { Index = i, IsSeparator = false, CommandId = mii.wID, Caption = caption });
          }
          return entries;
        } finally {
          DestroyMenu(hMenu);
        }
      } finally {
        FreeLibrary(hMod);
      }
    }

    public static PeHeaderInfo ReadDiskPeHeader(string filePath) {
      byte[] data = System.IO.File.ReadAllBytes(filePath);
      if (data.Length < 0x40 || data[0] != (byte)'M' || data[1] != (byte)'Z') {
        throw new InvalidOperationException("Not a valid MZ/PE file: " + filePath);
      }
      int lfanew = BitConverter.ToInt32(data, 0x3C);
      if (lfanew <= 0 || lfanew + 24 + 60 > data.Length) {
        throw new InvalidOperationException("Invalid PE header offset: " + filePath);
      }
      if (data[lfanew] != (byte)'P' || data[lfanew + 1] != (byte)'E' || data[lfanew + 2] != 0 || data[lfanew + 3] != 0) {
        throw new InvalidOperationException("Invalid PE signature: " + filePath);
      }
      uint timestamp = BitConverter.ToUInt32(data, lfanew + 8);
      ushort magic = BitConverter.ToUInt16(data, lfanew + 24);
      uint sizeOfImage = BitConverter.ToUInt32(data, lfanew + 24 + 56);
      return new PeHeaderInfo { TimeDateStamp = timestamp, SizeOfImage = sizeOfImage, Magic = magic };
    }

    public static ProcessScanResult FindMappedHareModules(int pid, string processName) {
      ProcessScanResult scan = new ProcessScanResult {
        Pid = pid,
        ProcessName = processName
      };
      IntPtr hProc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, false, pid);
      if (hProc == IntPtr.Zero) {
        scan.ModuleEnumFailed = true;
        scan.AccessError = "OpenProcess failed win32=" + Marshal.GetLastWin32Error();
        return scan;
      }
      try {
        uint needed = 0;
        IntPtr[] mods = new IntPtr[1024];
        if (!EnumProcessModulesEx(hProc, mods, (uint)(mods.Length * IntPtr.Size), out needed, LIST_MODULES_ALL)) {
          scan.ModuleEnumFailed = true;
          scan.AccessError = "EnumProcessModulesEx failed win32=" + Marshal.GetLastWin32Error();
          return scan;
        }
        int count = (int)(needed / (uint)IntPtr.Size);
        if (count > mods.Length) {
          mods = new IntPtr[count];
          if (!EnumProcessModulesEx(hProc, mods, (uint)(mods.Length * IntPtr.Size), out needed, LIST_MODULES_ALL)) {
            scan.ModuleEnumFailed = true;
            scan.AccessError = "EnumProcessModulesEx retry failed win32=" + Marshal.GetLastWin32Error();
            return scan;
          }
          count = (int)(needed / (uint)IntPtr.Size);
        }
        StringBuilder sb = new StringBuilder(1024);
        for (int i = 0; i < count; i++) {
          sb.Clear();
          uint len = K32GetMappedFileNameW(hProc, mods[i], sb, (uint)sb.Capacity);
          if (len == 0) {
            scan.PathLookupFailures++;
            continue;
          }
          string mapped = sb.ToString();
          string fileName = System.IO.Path.GetFileName(mapped);
          bool isHareTsfDll = !string.IsNullOrEmpty(fileName) && (
              fileName.Equals("hare.dll", StringComparison.OrdinalIgnoreCase) ||
              fileName.Equals("harex64.dll", StringComparison.OrdinalIgnoreCase) ||
              System.Text.RegularExpressions.Regex.IsMatch(
                  fileName, @"^hare(x64)?\.dll\.old\.\d+$",
                  System.Text.RegularExpressions.RegexOptions.IgnoreCase));
          if (isHareTsfDll) {
            byte[] header = new byte[4096];
            IntPtr read;
            uint ts = 0;
            uint soi = 0;
            ushort magic = 0;
            bool peValid = false;
            if (ReadProcessMemory(hProc, mods[i], header, (IntPtr)header.Length, out read) &&
                read.ToInt64() >= 0x40 &&
                header[0] == (byte)'M' && header[1] == (byte)'Z') {
              int lfanew = BitConverter.ToInt32(header, 0x3C);
              if (lfanew > 0 && lfanew + 24 + 60 <= read.ToInt64() &&
                  header[lfanew] == (byte)'P' && header[lfanew + 1] == (byte)'E' &&
                  header[lfanew + 2] == 0 && header[lfanew + 3] == 0) {
                ts = BitConverter.ToUInt32(header, lfanew + 8);
                magic = BitConverter.ToUInt16(header, lfanew + 24);
                soi = BitConverter.ToUInt32(header, lfanew + 24 + 56);
                if (magic == 0x10B || magic == 0x20B) {
                  peValid = true;
                }
              }
            }
            if (!peValid) {
              scan.PeHeaderReadFailures++;
            }
            scan.Modules.Add(new MappedModuleInfo {
              Pid = pid,
              ProcessName = processName,
              MappedPath = mapped,
              TimeDateStamp = ts,
              SizeOfImage = soi,
              Magic = magic,
              PeHeaderValid = peValid
            });
          }
        }
        return scan;
      } finally {
        CloseHandle(hProc);
      }
    }

    public static bool WaitProcessExit(IntPtr hProcess, int timeoutMs, out uint exitCode) {
      exitCode = 0xFFFFFFFF;
      uint res = WaitForSingleObject(hProcess, (uint)timeoutMs);
      if (res != WAIT_OBJECT_0) return false;
      return GetExitCodeProcess(hProcess, out exitCode);
    }
  }
}
'@
}

function Assert-NoStaleDeployer {
  $running = @(Get-Process -Name 'HareDeployer' -ErrorAction SilentlyContinue)
  if ($running.Count -gt 0) {
    $ids = ($running | ForEach-Object { $_.Id }) -join ', '
    throw "Stale HareDeployer process already running (PID: $ids). Close it before running Gate A."
  }
}

function Invoke-SettingsLaunchCheck {
  param(
    [Parameter(Mandatory = $true)][string]$ExePath,
    [Parameter(Mandatory = $true)][string]$Label,
    [Parameter(Mandatory = $true)][ValidateSet('Direct', 'ShellExecuteHidden')][string]$LaunchKind,
    [Parameter(Mandatory = $true)][int]$Iteration
  )
  if (-not (Test-Path -LiteralPath $ExePath)) {
    throw "Missing HareDeployer binary: $ExePath"
  }
  $workDir = Split-Path -Parent $ExePath
  $validTitles = @('紫毫设置', '紫毫設定', 'Hare Settings')
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $hProc = [IntPtr]::Zero
  $directProc = $null
  $targetPid = [uint32]0
  $ownsHandle = $false

  try {
    if ($LaunchKind -eq 'Direct') {
      $psi = New-Object System.Diagnostics.ProcessStartInfo
      $psi.FileName = $ExePath
      $psi.Arguments = '/settings'
      $psi.WorkingDirectory = $workDir
      $psi.UseShellExecute = $false
      $directProc = [System.Diagnostics.Process]::Start($psi)
      $targetPid = [uint32]$directProc.Id
      $hProc = $directProc.Handle
    } else {
      $hProc = [HarePostInstall.Native]::LaunchShellExecuteHidden($ExePath, '/settings', $workDir, [ref]$targetPid)
      $ownsHandle = $true
    }

    $probe = $null
    $deadline = [DateTime]::UtcNow.AddSeconds($LaunchTimeoutSec)
    while ([DateTime]::UtcNow -lt $deadline) {
      [uint32]$prematureCode = 0
      if ([HarePostInstall.Native]::WaitProcessExit($hProc, 0, [ref]$prematureCode)) {
        throw ("Gate A FAIL [$Label $LaunchKind #$Iteration]: exited prematurely with code 0x{0:X8} (pid={1})" -f $prematureCode, $targetPid)
      }
      $candidate = [HarePostInstall.Native]::ProbeSettingsWindow($targetPid)
      $fgOk = ($LaunchKind -ne 'Direct') -or ($null -ne $candidate -and ($candidate.IsForeground -or $candidate.IsTopNonTopmostVisible))
      if ($null -ne $candidate -and $candidate.Visible -and $candidate.Responsive -and $fgOk -and
          ($validTitles -contains $candidate.Title) -and -not [string]::IsNullOrEmpty($candidate.WebViewChildClass)) {
        $probe = $candidate
        break
      }
      Start-Sleep -Milliseconds 100
    }

    if ($null -eq $probe) {
      $last = [HarePostInstall.Native]::ProbeSettingsWindow($targetPid)
      $detail = if ($null -eq $last) {
        'no HareCloudSyncSettings window created'
      } else {
        "visible=$($last.Visible) title='$($last.Title)' responsive=$($last.Responsive) fg=$($last.IsForeground) topZ=$($last.IsTopNonTopmostVisible) webview='$($last.WebViewChildClass)'"
      }
      throw "Gate A FAIL [$Label $LaunchKind #$Iteration]: timed out after ${LaunchTimeoutSec}s ($detail)"
    }

    if (-not [HarePostInstall.Native]::PostClose($probe.Hwnd)) {
      throw "Gate A FAIL [$Label $LaunchKind #$Iteration]: PostMessageW(WM_CLOSE) failed"
    }

    [uint32]$exitCode = 0
    if (-not [HarePostInstall.Native]::WaitProcessExit($hProc, ($CloseTimeoutSec * 1000), [ref]$exitCode)) {
      throw "Gate A FAIL [$Label $LaunchKind #$Iteration]: did not exit within ${CloseTimeoutSec}s after WM_CLOSE"
    }
    if ($exitCode -ne 0) {
      throw ("Gate A FAIL [$Label $LaunchKind #$Iteration]: exited with non-zero code 0x{0:X8} after WM_CLOSE" -f $exitCode)
    }

    $sw.Stop()
    Write-Host ("  [PASS] Gate A {0} {1} #{2}: pid={3} title='{4}' fg={5} topZ={6} webview={7} exit=0x00000000 ({8:N2}s)" -f $Label, $LaunchKind, $Iteration, $targetPid, $probe.Title, $probe.IsForeground, $probe.IsTopNonTopmostVisible, $probe.WebViewChildClass, $sw.Elapsed.TotalSeconds) -ForegroundColor Green
  } finally {
    if ($hProc -ne [IntPtr]::Zero) {
      [uint32]$checkCode = 0
      if (-not [HarePostInstall.Native]::WaitProcessExit($hProc, 0, [ref]$checkCode)) {
        [void][HarePostInstall.Native]::TerminateProcess($hProc, 1)
        [void][HarePostInstall.Native]::WaitProcessExit($hProc, 3000, [ref]$checkCode)
      }
      if ($ownsHandle) {
        [void][HarePostInstall.Native]::CloseHandle($hProc)
      }
    }
    if ($null -ne $directProc) {
      $directProc.Dispose()
    }
  }
}

function Assert-MenuParity {
  param(
    [Parameter(Mandatory = $true)][string]$Label,
    [Parameter(Mandatory = $true)][string]$TsfDllPath,
    [Parameter(Mandatory = $true)][string]$ServerExePath
  )
  foreach ($path in @($TsfDllPath, $ServerExePath)) {
    if (-not (Test-Path -LiteralPath $path)) {
      throw "Gate B FAIL [$Label]: missing PE binary $path"
    }
  }

  $expectedServerLangs = @([uint16]0x0404, [uint16]0x0409, [uint16]0x0804)
  $serverLangs = @([HarePostInstall.Native]::GetMenuResourceLanguages($ServerExePath, 105) | Sort-Object)
  if (($serverLangs.Count -ne $expectedServerLangs.Count) -or
      (($serverLangs -join ',') -ne ($expectedServerLangs -join ','))) {
    $actualFmt = ($serverLangs | ForEach-Object { "0x{0:X4}" -f $_ }) -join ', '
    throw "Gate B FAIL [$Label]: Server menu 105 languages mismatch (expected 0x0404, 0x0409, 0x0804; got '$actualFmt')"
  }

  $specs = @(
    @{
      Name = 'zh-CN'
      TsfMenuId = 109
      LangId = [uint16]0x0804
      Items = @(
        @{ Sep = $false; Id = [uint32]40008; Caption = '紫毫设置 (&S)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40009; Caption = '帮助文档 (&H)' },
        @{ Sep = $false; Id = [uint32]40004; Caption = '参加讨论 (&J)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40003; Caption = '检查新版本 (&U)' },
        @{ Sep = $false; Id = [uint32]40002; Caption = '重新部署 (&R)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40015; Caption = '重启算法服务 (&E)' },
        @{ Sep = $false; Id = [uint32]40001; Caption = '退出算法服务 (&Q)' }
      )
    },
    @{
      Name = 'zh-TW'
      TsfMenuId = 108
      LangId = [uint16]0x0404
      Items = @(
        @{ Sep = $false; Id = [uint32]40008; Caption = '紫毫設定 (&S)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40009; Caption = '幫助文檔 (&H)' },
        @{ Sep = $false; Id = [uint32]40004; Caption = '參加討論 (&J)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40003; Caption = '檢查新版本 (&U)' },
        @{ Sep = $false; Id = [uint32]40002; Caption = '重新部署 (&R)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40015; Caption = '重啓算法服務 (&E)' },
        @{ Sep = $false; Id = [uint32]40001; Caption = '退出算法服務 (&Q)' }
      )
    },
    @{
      Name = 'en-US'
      TsfMenuId = 105
      LangId = [uint16]0x0409
      Items = @(
        @{ Sep = $false; Id = [uint32]40008; Caption = 'Hare Settings (&S)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40009; Caption = 'Help (&H)' },
        @{ Sep = $false; Id = [uint32]40004; Caption = 'Forum (&J)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40003; Caption = 'Check for updates (&U)' },
        @{ Sep = $false; Id = [uint32]40002; Caption = 'Deploy (&R)' },
        @{ Sep = $true;  Id = [uint32]0;     Caption = '' },
        @{ Sep = $false; Id = [uint32]40015; Caption = 'Restart (&E)' },
        @{ Sep = $false; Id = [uint32]40001; Caption = 'Exit (&Q)' }
      )
    }
  )

  $removedIds = @([uint32]40010, [uint32]40012, [uint32]40007, [uint32]40006, [uint32]40016, [uint32]40017)

  foreach ($spec in $specs) {
    $tsfLangs = @([HarePostInstall.Native]::GetMenuResourceLanguages($TsfDllPath, $spec.TsfMenuId))
    if ($tsfLangs.Count -ne 1 -or [uint16]$tsfLangs[0] -ne $spec.LangId) {
      $actualTsfLangs = ($tsfLangs | ForEach-Object { "0x{0:X4}" -f $_ }) -join ', '
      throw ("Gate B FAIL [{0} {1}]: TSF menu {2} LANGID mismatch (expected exactly 0x{3:X4}; got '{4}')" -f $Label, $spec.Name, $spec.TsfMenuId, $spec.LangId, $actualTsfLangs)
    }

    $tsfItems = [HarePostInstall.Native]::ExtractPopupMenu($TsfDllPath, $spec.TsfMenuId, $spec.LangId)
    $srvItems = [HarePostInstall.Native]::ExtractPopupMenu($ServerExePath, 105, $spec.LangId)

    if ($tsfItems.Count -ne 10 -or $srvItems.Count -ne 10) {
      throw "Gate B FAIL [$Label $($spec.Name)]: expected 10 entries, got TSF=$($tsfItems.Count) Server=$($srvItems.Count)"
    }

    for ($i = 0; $i -lt 10; $i++) {
      $t = $tsfItems[$i]
      $s = $srvItems[$i]
      $e = $spec.Items[$i]
      if ($t.IsSeparator -ne $s.IsSeparator -or $t.CommandId -ne $s.CommandId -or $t.Caption -cne $s.Caption) {
        throw ("Gate B FAIL [{0} {1}] parity mismatch at index {2}: TSF(sep={3},id={4},'{5}') vs Server(sep={6},id={7},'{8}')" -f $Label, $spec.Name, $i, $t.IsSeparator, $t.CommandId, $t.Caption, $s.IsSeparator, $s.CommandId, $s.Caption)
      }
      if ($t.IsSeparator -ne $e.Sep -or $t.CommandId -ne $e.Id -or $t.Caption -cne $e.Caption) {
        throw ("Gate B FAIL [{0} {1}] contract mismatch at index {2}: got (sep={3},id={4},'{5}'), expected (sep={6},id={7},'{8}')" -f $Label, $spec.Name, $i, $t.IsSeparator, $t.CommandId, $t.Caption, $e.Sep, $e.Id, $e.Caption)
      }
    }

    foreach ($remId in $removedIds) {
      $tCount = @($tsfItems | Where-Object { -not $_.IsSeparator -and $_.CommandId -eq $remId }).Count
      $sCount = @($srvItems | Where-Object { -not $_.IsSeparator -and $_.CommandId -eq $remId }).Count
      if ($tCount -ne 0 -or $sCount -ne 0) {
        throw "Gate B FAIL [$Label $($spec.Name)]: removed command ID $remId still present (TSF=$tCount, Server=$sCount)"
      }
    }

    Write-Host ("  [PASS] Gate B {0} {1}: 10/10 exact parity (TSF menu {2}/0x{3:X4} == Server menu 105/0x{3:X4}, 0 removed IDs)" -f $Label, $spec.Name, $spec.TsfMenuId, $spec.LangId) -ForegroundColor Green
  }
}

$overallSw = [Diagnostics.Stopwatch]::StartNew()
Write-Host "=== Hare Post-Install / Post-Build Verification (Mode=$Mode, Arch=$Arch, Repetitions=$Repetitions) ===" -ForegroundColor Cyan

$gateFailures = New-Object System.Collections.Generic.List[string]
$staleHosts = @()

$weaselRoot = $null
if ($Mode -eq 'Installed') {
  $regHare = 'HKLM:\SOFTWARE\WOW6432Node\Rime\Hare'
  if (-not (Test-Path -LiteralPath $regHare)) {
    throw "Missing Hare registry key: $regHare"
  }
  $weaselRoot = (Get-ItemProperty -LiteralPath $regHare -Name 'WeaselRoot').WeaselRoot
  if ([string]::IsNullOrWhiteSpace($weaselRoot) -or -not (Test-Path -LiteralPath $weaselRoot)) {
    throw "Invalid WeaselRoot in registry: '$weaselRoot'"
  }
  Write-Host "[INFO] Installed WeaselRoot: $weaselRoot"
}

# --- Gate A: Live HareDeployer.exe /settings ---
Write-Host "`n--- Gate A: Live HareDeployer.exe /settings ---" -ForegroundColor Cyan
try {
  Assert-NoStaleDeployer
  $deployerTargets = @()
  if ($Mode -eq 'Installed') {
    $deployerTargets += @{ Label = 'Installed'; Path = (Join-Path $weaselRoot 'HareDeployer.exe') }
  } else {
    if ($Arch -in @('Both', 'x64')) {
      $deployerTargets += @{ Label = 'x64'; Path = (Join-Path $repoRoot 'output\HareDeployer.exe') }
    }
    if ($Arch -in @('Both', 'Win32')) {
      $deployerTargets += @{ Label = 'Win32'; Path = (Join-Path $repoRoot 'output\Win32\HareDeployer.exe') }
    }
  }
  foreach ($target in $deployerTargets) {
    for ($iter = 1; $iter -le $Repetitions; $iter++) {
      Invoke-SettingsLaunchCheck -ExePath $target.Path -Label $target.Label -LaunchKind 'Direct' -Iteration $iter
      Invoke-SettingsLaunchCheck -ExePath $target.Path -Label $target.Label -LaunchKind 'ShellExecuteHidden' -Iteration $iter
    }
  }
} catch {
  $msg = $_.Exception.Message
  $gateFailures.Add($msg)
  Write-Host "  [FAIL] $msg" -ForegroundColor Red
}

# --- Gate B: Compiled PE Menu Resource Parity ---
Write-Host "`n--- Gate B: Compiled PE Menu Resource Parity ---" -ForegroundColor Cyan
if ($Mode -eq 'Installed') {
  foreach ($pair in @(
    @{ Label = 'Installed-x64'; Tsf = "$env:WINDIR\System32\hare.dll"; Srv = (Join-Path $weaselRoot 'HareServer.exe') },
    @{ Label = 'Installed-Win32'; Tsf = "$env:WINDIR\SysWOW64\hare.dll"; Srv = (Join-Path $weaselRoot 'HareServer.exe') }
  )) {
    try {
      Assert-MenuParity -Label $pair.Label -TsfDllPath $pair.Tsf -ServerExePath $pair.Srv
    } catch {
      $msg = $_.Exception.Message
      $gateFailures.Add($msg)
      Write-Host "  [FAIL] $msg" -ForegroundColor Red
    }
  }
} else {
  if ($Arch -in @('Both', 'x64')) {
    try {
      Assert-MenuParity -Label 'Build-x64' -TsfDllPath (Join-Path $repoRoot 'output\harex64.dll') -ServerExePath (Join-Path $repoRoot 'output\HareServer.exe')
    } catch {
      $msg = $_.Exception.Message
      $gateFailures.Add($msg)
      Write-Host "  [FAIL] $msg" -ForegroundColor Red
    }
  }
  if ($Arch -in @('Both', 'Win32')) {
    try {
      Assert-MenuParity -Label 'Build-Win32' -TsfDllPath (Join-Path $repoRoot 'output\hare.dll') -ServerExePath (Join-Path $repoRoot 'output\Win32\HareServer.exe')
    } catch {
      $msg = $_.Exception.Message
      $gateFailures.Add($msg)
      Write-Host "  [FAIL] $msg" -ForegroundColor Red
    }
  }
}

# --- Gate C: Installed Disk + Full-Session Host Mapping Check ---
if ($Mode -eq 'Installed') {
  Write-Host "`n--- Gate C: Installed Disk & Host Mapping Check ---" -ForegroundColor Cyan
  $expectedDisplayVersion = Get-ExpectedDisplayVersion -VersionFilePath (Join-Path $repoRoot 'VERSION')
  $uninstKey = 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\Hare'
  $displayVersion = (Get-ItemProperty -LiteralPath $uninstKey -Name 'DisplayVersion').DisplayVersion
  if ($displayVersion -ne $expectedDisplayVersion) {
    $msg = "Gate C FAIL: expected DisplayVersion=$expectedDisplayVersion, got '$displayVersion'"
    $gateFailures.Add($msg)
    Write-Host "  [FAIL] $msg" -ForegroundColor Red
  } else {
    Write-Host "  [PASS] DisplayVersion=$displayVersion" -ForegroundColor Green
  }

  $hashPairs = @(
    @{ Name = 'System32\hare.dll'; Installed = "$env:WINDIR\System32\hare.dll"; Built = (Join-Path $repoRoot 'output\harex64.dll') },
    @{ Name = 'SysWOW64\hare.dll'; Installed = "$env:WINDIR\SysWOW64\hare.dll"; Built = (Join-Path $repoRoot 'output\hare.dll') },
    @{ Name = 'HareServer.exe'; Installed = (Join-Path $weaselRoot 'HareServer.exe'); Built = (Join-Path $repoRoot 'output\HareServer.exe') },
    @{ Name = 'HareDeployer.exe'; Installed = (Join-Path $weaselRoot 'HareDeployer.exe'); Built = (Join-Path $repoRoot 'output\HareDeployer.exe') }
  )
  foreach ($hp in $hashPairs) {
    $hInst = (Get-FileHash -Algorithm SHA256 -LiteralPath $hp.Installed).Hash
    $hBuilt = (Get-FileHash -Algorithm SHA256 -LiteralPath $hp.Built).Hash
    if ($hInst -ne $hBuilt) {
      $msg = "Gate C FAIL: SHA-256 mismatch for $($hp.Name): installed=$hInst built=$hBuilt"
      $gateFailures.Add($msg)
      Write-Host "  [FAIL] $msg" -ForegroundColor Red
    } else {
      Write-Host "  [PASS] SHA-256 match: $($hp.Name) ($($hInst.Substring(0, 12))...)" -ForegroundColor Green
    }
  }

  $diskPeX64 = [HarePostInstall.Native]::ReadDiskPeHeader("$env:WINDIR\System32\hare.dll")
  $diskPeX86 = [HarePostInstall.Native]::ReadDiskPeHeader("$env:WINDIR\SysWOW64\hare.dll")
  $currentSessionId = (Get-Process -Id $PID).SessionId
  $sessionProcs = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -eq $currentSessionId -and $_.Id -ne 0 -and $_.Id -ne 4 } | Sort-Object ProcessName, Id)
  $checkedCount = 0
  $uncheckedProcs = New-Object System.Collections.Generic.List[string]
  $staleList = New-Object System.Collections.Generic.List[HarePostInstall.MappedModuleInfo]

  foreach ($proc in $sessionProcs) {
    $scan = [HarePostInstall.Native]::FindMappedHareModules($proc.Id, $proc.ProcessName)
    $eval = Evaluate-GateCProcessScan -ScanResult $scan -DiskPeX64 $diskPeX64 -DiskPeX86 $diskPeX86
    if ($eval.IsChecked) {
      $checkedCount++
    } else {
      $uncheckedProcs.Add("$($proc.ProcessName)(PID=$($proc.Id)): $($eval.Reason)")
    }
    foreach ($sm in $eval.StaleModules) {
      $m = $sm.Module
      $expectedPe = $sm.ExpectedPe
      $staleList.Add($m)
      $expTs = if ($null -ne $expectedPe) { "0x{0:X8}" -f $expectedPe.TimeDateStamp } else { 'unknown' }
      $expSoi = if ($null -ne $expectedPe) { "0x{0:X}" -f $expectedPe.SizeOfImage } else { 'unknown' }
      $expMagic = if ($null -ne $expectedPe) { "0x{0:X3}" -f $expectedPe.Magic } else { 'unknown' }
      Write-Host ("  [WARN] STALE HOST MAPPING: {0} (PID={1}) maps '{2}' (magic=0x{3:X3} vs {4}, ts=0x{5:X8} vs {6}, size=0x{7:X} vs {8})" -f $m.ProcessName, $m.Pid, $m.MappedPath, $m.Magic, $expMagic, $m.TimeDateStamp, $expTs, $m.SizeOfImage, $expSoi) -ForegroundColor Yellow
    }
    foreach ($m in $eval.CurrentModules) {
      Write-Host ("  [PASS] Host mapping current: {0} (PID={1}) -> '{2}'" -f $m.ProcessName, $m.Pid, $m.MappedPath) -ForegroundColor Green
    }
  }

  $staleHosts = $staleList.ToArray()
  Write-Host ("  [INFO] Session {0} scan complete: checked={1}, unchecked={2}, stale_mappings={3}" -f $currentSessionId, $checkedCount, $uncheckedProcs.Count, $staleHosts.Count) -ForegroundColor Cyan
  if ($uncheckedProcs.Count -gt 0) {
    Write-Host ("  [UNCHECKED] {0} inaccessible process(es) in session {1}:" -f $uncheckedProcs.Count, $currentSessionId) -ForegroundColor DarkYellow
    foreach ($entry in $uncheckedProcs) {
      Write-Host "              $entry" -ForegroundColor DarkYellow
    }
  }

  $smKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'
  $pendingOps = @((Get-ItemProperty -LiteralPath $smKey -Name 'PendingFileRenameOperations' -ErrorAction SilentlyContinue).PendingFileRenameOperations)
  $harePending = @(Select-HarePendingRenameEntries -Entries $pendingOps)
  if ($harePending.Count -gt 0) {
    Write-Host "  [WARN] PendingFileRenameOperations contains hare.dll entries:" -ForegroundColor Yellow
    foreach ($entry in $harePending) {
      Write-Host "         $entry" -ForegroundColor Yellow
    }
  }

  if ($staleHosts.Count -gt 0) {
    Write-Host "`nINSTALLED_STATUS=RELOGIN_REQUIRED (sign out/in or restart affected hosts so stale hare*.dll mappings are dropped)" -ForegroundColor Yellow
  } elseif ($gateFailures.Count -eq 0) {
    Write-Host "`nINSTALLED_STATUS=PASS" -ForegroundColor Green
  } else {
    Write-Host "`nINSTALLED_STATUS=FAIL" -ForegroundColor Red
  }
}

$overallSw.Stop()
$decision = Resolve-GateCExitDecision -FailureCount $gateFailures.Count -StaleCount $staleHosts.Count -AllowStaleHosts ([bool]$AllowStaleHosts) -Mode $Mode -ElapsedSeconds $overallSw.Elapsed.TotalSeconds
$color = if ($decision.ExitCode -eq 0) { 'Green' } elseif ($decision.ExitCode -eq 3) { 'Yellow' } else { 'Red' }
Write-Host "`n$($decision.Banner)" -ForegroundColor $color
exit $decision.ExitCode

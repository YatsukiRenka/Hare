; hare installation script
; SPDX-License-Identifier: AGPL-3.0-or-later
; Copyright (C) 2026 Yatsuki Renka
!include FileFunc.nsh
!include LogicLib.nsh
!include MUI2.nsh
!include x64.nsh
!include winVer.nsh

Unicode true

;--------------------------------
; General

!ifndef WEASEL_VERSION
!define WEASEL_VERSION 0.1.0
!endif

!ifndef WEASEL_BUILD
!define WEASEL_BUILD 0
!endif

!ifndef PRODUCT_VERSION
!define PRODUCT_VERSION "${WEASEL_VERSION}.${WEASEL_BUILD}"
!endif

!define REG_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Hare"
!define REG_HARE_KEY "Software\Rime\Hare"
!define REG_RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"
!define REG_UPDATES_KEY "Software\Rime\Hare\Updates"

; The name of the installer
Name "紫毫 ${WEASEL_VERSION}"

; The file to write
OutFile "archives\hare-${PRODUCT_VERSION}-installer.exe"

VIProductVersion "${WEASEL_VERSION}.${WEASEL_BUILD}"
VIAddVersionKey /LANG=2052 "ProductName" "紫毫"
VIAddVersionKey /LANG=2052 "Comments" "Powered by RIME | 中州韻輸入法引擎"
VIAddVersionKey /LANG=2052 "CompanyName" "式恕堂"
VIAddVersionKey /LANG=2052 "LegalCopyright" "Copyleft RIME Developers"
VIAddVersionKey /LANG=2052 "FileDescription" "紫毫輸入法"
VIAddVersionKey /LANG=2052 "FileVersion" "${WEASEL_VERSION}.${WEASEL_BUILD}"
VIAddVersionKey /LANG=2052 "ProductVersion" "${PRODUCT_VERSION}"

!define MUI_ICON ..\resource\weasel.ico
SetCompressor /SOLID lzma

; Request application privileges for Windows Vista
RequestExecutionLevel admin

;--------------------------------
; State variables

Var BaseDir
Var SetupMode
Var SetupRebootRequired

;--------------------------------
; Pages

!insertmacro MUI_PAGE_LICENSE "LICENSE.txt"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_UNPAGE_FINISH

;--------------------------------
; Languages

!insertmacro MUI_LANGUAGE "TradChinese"
LangString DISPLAYNAME ${LANG_TRADCHINESE} "紫毫輸入法"
LangString LNKFORMANUAL ${LANG_TRADCHINESE} "【紫毫】說明書"
LangString LNKFORSETTING ${LANG_TRADCHINESE} "【紫毫】紫毫設定"
LangString LNKFORDICT ${LANG_TRADCHINESE} "【紫毫】用戶詞典管理"
LangString LNKFORSYNC ${LANG_TRADCHINESE} "【紫毫】用戶資料同步"
LangString LNKFORDEPLOY ${LANG_TRADCHINESE} "【紫毫】重新部署"
LangString LNKFORSERVER ${LANG_TRADCHINESE} "紫毫算法服務"
LangString LNKFORUSERFOLDER ${LANG_TRADCHINESE} "【紫毫】用戶文件夾"
LangString LNKFORAPPFOLDER ${LANG_TRADCHINESE} "【紫毫】程序文件夾"
LangString LNKFORUPDATER ${LANG_TRADCHINESE} "【紫毫】檢查新版本"
LangString LNKFORSETUP ${LANG_TRADCHINESE} "【紫毫】安裝選項"
LangString LNKFORUNINSTALL ${LANG_TRADCHINESE} "卸載紫毫"
LangString CONFIRMATION ${LANG_TRADCHINESE} "偵測到已安裝的紫毫版本，建議先卸載舊版本再全新安裝。$\n$\n按下「確定」繼續安裝 ${WEASEL_VERSION}，按下「取消」放棄本次安裝。"
LangString SYSTEMVERSIONNOTOK ${LANG_TRADCHINESE} "您的系統不被支持，最低系統要求:Windows 8.1!"
LangString AUTOCHKUPDATE ${LANG_TRADCHINESE} "自動檢查版本更新？"
LangString PAYLOAD_FAILED ${LANG_TRADCHINESE} "安裝或覆蓋核心程式檔案失敗，安裝已中止。"
LangString SETUP_FAILED ${LANG_TRADCHINESE} "HareSetup.exe 執行失敗，安裝已中止。"
LangString DEPLOY_FAILED ${LANG_TRADCHINESE} "HareDeployer.exe 部署失敗，安裝已中止。"
LangString UNINST_SETUP_FAILED ${LANG_TRADCHINESE} "HareSetup.exe 卸載失敗，卸載已中止。"

!insertmacro MUI_LANGUAGE "SimpChinese"
LangString DISPLAYNAME ${LANG_SIMPCHINESE} "紫毫输入法"
LangString LNKFORMANUAL ${LANG_SIMPCHINESE} "【紫毫】说明书"
LangString LNKFORSETTING ${LANG_SIMPCHINESE} "【紫毫】紫毫设置"
LangString LNKFORDICT ${LANG_SIMPCHINESE} "【紫毫】用户词典管理"
LangString LNKFORSYNC ${LANG_SIMPCHINESE} "【紫毫】用户资料同步"
LangString LNKFORDEPLOY ${LANG_SIMPCHINESE} "【紫毫】重新部署"
LangString LNKFORSERVER ${LANG_SIMPCHINESE} "紫毫算法服务"
LangString LNKFORUSERFOLDER ${LANG_SIMPCHINESE} "【紫毫】用户文件夹"
LangString LNKFORAPPFOLDER ${LANG_SIMPCHINESE} "【紫毫】程序文件夹"
LangString LNKFORUPDATER ${LANG_SIMPCHINESE} "【紫毫】检查新版本"
LangString LNKFORSETUP ${LANG_SIMPCHINESE} "【紫毫】安装选项"
LangString LNKFORUNINSTALL ${LANG_SIMPCHINESE} "卸载紫毫"
LangString CONFIRMATION ${LANG_SIMPCHINESE} "检测到已安装的紫毫版本，建议先卸载旧版本再全新安装。$\n$\n点击“确定”继续安装 ${WEASEL_VERSION}，或点击“取消”放弃本次安装。"
LangString SYSTEMVERSIONNOTOK ${LANG_SIMPCHINESE} "您的系统不被支持，最低系统要求:Windows 8.1!"
LangString AUTOCHKUPDATE ${LANG_SIMPCHINESE} "自动检查版本更新？"
LangString PAYLOAD_FAILED ${LANG_SIMPCHINESE} "安装或覆盖核心程序文件失败，安装已中止。"
LangString SETUP_FAILED ${LANG_SIMPCHINESE} "HareSetup.exe 执行失败，安装已中止。"
LangString DEPLOY_FAILED ${LANG_SIMPCHINESE} "HareDeployer.exe 部署失败，安装已中止。"
LangString UNINST_SETUP_FAILED ${LANG_SIMPCHINESE} "HareSetup.exe 卸载失败，卸载已中止。"

!insertmacro MUI_LANGUAGE "English"
LangString DISPLAYNAME ${LANG_ENGLISH} "Hare"
LangString LNKFORMANUAL ${LANG_ENGLISH} "Hare Manual"
LangString LNKFORSETTING ${LANG_ENGLISH} "Hare Settings"
LangString LNKFORDICT ${LANG_ENGLISH} "Hare Dictionary Manager"
LangString LNKFORSYNC ${LANG_ENGLISH} "Hare Sync User Profile"
LangString LNKFORDEPLOY ${LANG_ENGLISH} "Hare Deploy"
LangString LNKFORSERVER ${LANG_ENGLISH} "Hare Server"
LangString LNKFORUSERFOLDER ${LANG_ENGLISH} "Hare User Folder"
LangString LNKFORAPPFOLDER ${LANG_ENGLISH} "Hare App Folder"
LangString LNKFORUPDATER ${LANG_ENGLISH} "Hare Check for Updates"
LangString LNKFORSETUP ${LANG_ENGLISH} "Hare Installation Preference"
LangString LNKFORUNINSTALL ${LANG_ENGLISH} "Uninstall Hare"
LangString CONFIRMATION ${LANG_ENGLISH} "An existing Hare installation was detected. Uninstalling the previous version first is recommended.$\n$\nPress 'OK' to continue installing ${WEASEL_VERSION}, or 'Cancel' to abort."
LangString SYSTEMVERSIONNOTOK ${LANG_ENGLISH} "Your system not supported, minimium system required: Windows 8.1!"
LangString AUTOCHKUPDATE ${LANG_ENGLISH} "Automatically check for updates?"
LangString PAYLOAD_FAILED ${LANG_ENGLISH} "Failed to install or overwrite required Hare program files. Installation aborted."
LangString SETUP_FAILED ${LANG_ENGLISH} "HareSetup.exe failed. Installation aborted."
LangString DEPLOY_FAILED ${LANG_ENGLISH} "HareDeployer.exe failed. Installation aborted."
LangString UNINST_SETUP_FAILED ${LANG_ENGLISH} "HareSetup.exe uninstall failed. Uninstall aborted."

;--------------------------------
; Helpers

Function TrimTrailingSlash
  Exch $R0
  Push $R1
  Push $R2
  StrLen $R2 $R0
  ${While} $R2 > 3
    StrCpy $R1 $R0 1 -1
    ${If} $R1 == "\"
      StrCpy $R0 $R0 -1
      IntOp $R2 $R2 - 1
    ${Else}
      ${Break}
    ${EndIf}
  ${EndWhile}
  Pop $R2
  Pop $R1
  Exch $R0
FunctionEnd

;--------------------------------

Function .onInit
  ${IfNot} ${AtLeastWin8.1}
    IfSilent toquit
    MessageBox MB_OK '$(SYSTEMVERSIONNOTOK)'
toquit:
    SetErrorLevel 1
    Quit
  ${EndIf}

  StrCpy $SetupRebootRequired "0"

  SetRegView 32
  ReadRegStr $R0 HKLM "${REG_HARE_KEY}" "InstallDir"
  ${If} $INSTDIR == ""
    ${If} $R0 != ""
      StrCpy $INSTDIR $R0
    ${ElseIf} ${AtLeastWin11}
      ${If} ${IsNativeARM64}
        StrCpy $INSTDIR "$PROGRAMFILES64\Rime"
      ${ElseIf} ${IsNativeAMD64}
        StrCpy $INSTDIR "$PROGRAMFILES64\Rime"
      ${Else}
        StrCpy $INSTDIR "$PROGRAMFILES\Rime"
      ${EndIf}
    ${Else}
      ${If} ${IsNativeAMD64}
        StrCpy $INSTDIR "$PROGRAMFILES64\Rime"
      ${Else}
        StrCpy $INSTDIR "$PROGRAMFILES\Rime"
      ${EndIf}
    ${EndIf}
  ${EndIf}

  ReadRegStr $R0 HKLM "${REG_UNINST_KEY}" "UninstallString"
  ${If} $R0 == ""
    Goto init_done
  ${EndIf}

  IfSilent init_done
  MessageBox MB_OKCANCEL|MB_ICONINFORMATION "$(CONFIRMATION)" IDOK init_done
  SetErrorLevel 2
  Abort

init_done:
FunctionEnd

InstallDirRegKey HKLM "Software\Rime\Hare" "InstallDir"

;--------------------------------

Section "Hare"
  SectionIn RO

  Push $INSTDIR
  Call TrimTrailingSlash
  Pop $BaseDir
  ${If} $BaseDir == ""
    Goto payload_failed
  ${EndIf}

  ; Guard against appending hare-${WEASEL_VERSION} twice
  ${GetFileName} "$BaseDir" $R0
  ${If} $R0 == "hare-${WEASEL_VERSION}"
    ${GetParent} "$BaseDir" $BaseDir
    Push $BaseDir
    Call TrimTrailingSlash
    Pop $BaseDir
  ${EndIf}
  ${If} $BaseDir == ""
    Goto payload_failed
  ${EndIf}
  StrCpy $INSTDIR "$BaseDir\hare-${WEASEL_VERSION}"

  SetRegView 32
  ReadRegStr $R1 HKLM "${REG_HARE_KEY}" "WeaselRoot"
  ${If} $R1 != ""
    Push $R1
    Call TrimTrailingSlash
    Pop $R1
    ${If} $R1 != ""
    ${AndIf} $R1 != "$INSTDIR"
    ${AndIf} ${FileExists} "$R1\HareServer.exe"
      ExecWait '"$R1\HareServer.exe" /quit'
    ${EndIf}
  ${EndIf}

  ${If} ${FileExists} "$INSTDIR\HareServer.exe"
    ExecWait '"$INSTDIR\HareServer.exe" /quit'
  ${EndIf}

  InitPluginsDir
  SetOutPath "$PLUGINSDIR"
  SetOverwrite on
  ClearErrors
  File "HareSetup.exe"
  IfErrors payload_failed
  ClearErrors
  ExecWait '"$PLUGINSDIR\HareSetup.exe" /stop' $R0
  IfErrors payload_failed
  ${If} $R0 != 0
    Goto payload_failed
  ${EndIf}

  SetOutPath "$INSTDIR"
  SetOverwrite try

  File "LICENSE.txt"
  File "README.txt"
  File "7-zip-license.txt"
  File "7z.dll"
  File "7z.exe"
  File "COPYING-curl.txt"
  File "curl.exe"
  File "curl-ca-bundle.crt"
  File "rime-install.bat"
  File "rime-install-config.bat"
  File "start_service.bat"
  File "stop_service.bat"

  ; Required core IME modules
  SetOverwrite on
  ClearErrors
  File "hare.dll"
  IfErrors payload_failed
  ${If} ${RunningX64}
    ClearErrors
    File "harex64.dll"
    IfErrors payload_failed
  ${EndIf}
  SetOverwrite try
  ${If} ${IsNativeARM64}
    File /nonfatal "hareARM.dll"
    File /nonfatal "hareARM64.dll"
    File /nonfatal "hareARM64X.dll"
  ${EndIf}

  ; Required core executables and runtime DLLs
  SetOverwrite on
  ClearErrors
  ${If} ${AtLeastWin11}
    ${If} ${IsNativeARM64}
      File "HareDeployer.exe"
      File "HareServer.exe"
      File "rime.dll"
      File "slint_cpp.dll"
      File "VCRUNTIME140.dll"
      File "WinSparkle.dll"
    ${ElseIf} ${IsNativeAMD64}
      File "HareDeployer.exe"
      File "HareServer.exe"
      File "rime.dll"
      File "slint_cpp.dll"
      File "VCRUNTIME140.dll"
      File "WinSparkle.dll"
    ${Else}
      File "Win32\HareDeployer.exe"
      File "Win32\HareServer.exe"
      File "Win32\rime.dll"
      File "Win32\slint_cpp.dll"
      File "Win32\VCRUNTIME140.dll"
      File "Win32\WinSparkle.dll"
    ${EndIf}
  ${Else}
    ${If} ${IsNativeAMD64}
      File "HareDeployer.exe"
      File "HareServer.exe"
      File "rime.dll"
      File "slint_cpp.dll"
      File "VCRUNTIME140.dll"
      File "WinSparkle.dll"
    ${Else}
      File "Win32\HareDeployer.exe"
      File "Win32\HareServer.exe"
      File "Win32\rime.dll"
      File "Win32\slint_cpp.dll"
      File "Win32\VCRUNTIME140.dll"
      File "Win32\WinSparkle.dll"
    ${EndIf}
  ${EndIf}
  IfErrors payload_failed

  ClearErrors
  File "HareSetup.exe"
  File "WeaselLanguageProfile.ps1"
  IfErrors payload_failed
  SetOverwrite try

  ; shared data files
  SetOutPath "$INSTDIR\data"
  SetOverwrite on
  ClearErrors
  File "data\*.yaml"
  IfErrors payload_failed
  SetOverwrite try
  File /nonfatal "data\*.txt"
  File /nonfatal "data\*.gram"

  ; opencc data files
  SetOutPath "$INSTDIR\data\opencc"
  SetOverwrite on
  ClearErrors
  File "data\opencc\*.json"
  File "data\opencc\*.ocd*"
  IfErrors payload_failed
  SetOverwrite try

  ; Hare built-in Lua modules (mandatory)
  SetOutPath "$INSTDIR\data\lua\hare"
  SetOverwrite on
  ClearErrors
  File "data\lua\hare\symbols.lua"
  File "data\lua\hare\symbols_data.lua"
  IfErrors payload_failed
  SetOverwrite try

  ${IfNot} ${FileExists} "$INSTDIR\HareServer.exe"
  ${OrIfNot} ${FileExists} "$INSTDIR\HareDeployer.exe"
  ${OrIfNot} ${FileExists} "$INSTDIR\HareSetup.exe"
  ${OrIfNot} ${FileExists} "$INSTDIR\rime.dll"
  ${OrIfNot} ${FileExists} "$INSTDIR\slint_cpp.dll"
  ${OrIfNot} ${FileExists} "$INSTDIR\VCRUNTIME140.dll"
  ${OrIfNot} ${FileExists} "$INSTDIR\WinSparkle.dll"
  ${OrIfNot} ${FileExists} "$INSTDIR\hare.dll"
  ${OrIfNot} ${FileExists} "$INSTDIR\data\lua\hare\symbols.lua"
  ${OrIfNot} ${FileExists} "$INSTDIR\data\lua\hare\symbols_data.lua"
    Goto payload_failed
  ${EndIf}
  ${If} ${RunningX64}
    ${IfNot} ${FileExists} "$INSTDIR\harex64.dll"
      Goto payload_failed
    ${EndIf}
  ${EndIf}
  Goto payload_ok

payload_failed:
  IfSilent payload_abort
  MessageBox MB_OK|MB_ICONSTOP "$(PAYLOAD_FAILED)"
payload_abort:
  SetErrorLevel 1
  Abort

payload_ok:
  SetOutPath "$INSTDIR"

  ; Register install base directory (32-bit view matches HareSetup.exe)
  SetRegView 32
  WriteRegStr HKLM "${REG_HARE_KEY}" "InstallDir" "$BaseDir"

  ; Resolve HareSetup.exe mode (/i, /s when silent, /t when /T passed)
  StrCpy $SetupMode "/i"
  IfSilent mode_silent
  Goto mode_check_t
mode_silent:
  StrCpy $SetupMode "/s"
mode_check_t:
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/T" $R1
  IfErrors mode_done
  StrCpy $SetupMode "/t"
mode_done:

  ClearErrors
  ExecWait '"$INSTDIR\HareSetup.exe" $SetupMode' $R0
  IfErrors setup_failed
  ${If} $R0 == 3010
    StrCpy $SetupRebootRequired "1"
  ${ElseIf} $R0 != 0
    Goto setup_failed
  ${EndIf}
  Goto setup_ok

setup_failed:
  IfSilent setup_abort
  MessageBox MB_OK|MB_ICONSTOP "$(SETUP_FAILED)"
setup_abort:
  SetErrorLevel 1
  Abort

setup_ok:
  ; Write the uninstall keys for Windows
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayName" "$(DISPLAYNAME)"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayIcon" '"$INSTDIR\HareServer.exe"'
  WriteRegStr HKLM "${REG_UNINST_KEY}" "DisplayVersion" "${WEASEL_VERSION}.${WEASEL_BUILD}"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKLM "${REG_UNINST_KEY}" "Publisher" "式恕堂"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "URLInfoAbout" "https://rime.im/"
  WriteRegStr HKLM "${REG_UNINST_KEY}" "HelpLink" "https://rime.im/docs/"
  WriteRegDWORD HKLM "${REG_UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${REG_UNINST_KEY}" "NoRepair" 1
  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; Deploy configuration (never touches RimeUserDir)
  ClearErrors
  IfSilent deploy_silently
  ExecWait '"$INSTDIR\HareDeployer.exe" /install' $R0
  Goto deploy_check

deploy_silently:
  ExecWait '"$INSTDIR\HareDeployer.exe" /deploy' $R0

deploy_check:
  IfErrors deploy_failed
  ${If} $R0 != 0
    Goto deploy_failed
  ${EndIf}
  Goto deploy_ok

deploy_failed:
  IfSilent deploy_abort
  MessageBox MB_OK|MB_ICONSTOP "$(DEPLOY_FAILED)"
deploy_abort:
  SetErrorLevel 1
  Abort

deploy_ok:
  ; don't redirect on 64 bit system for auto run setting
  ${If} ${IsNativeARM64}
    SetRegView 64
  ${ElseIf} ${IsNativeAMD64}
    SetRegView 64
  ${EndIf}
  WriteRegStr HKLM "${REG_RUN_KEY}" "HareServer" "$INSTDIR\HareServer.exe"
  SetRegView 32

  ; option CheckForUpdates
  IfSilent DisableAutoCheckUpdate
  MessageBox MB_YESNO|MB_ICONINFORMATION "$(AUTOCHKUPDATE)" IDYES EnableAutoCheckUpdate
DisableAutoCheckUpdate:
  WriteRegStr HKCU "${REG_UPDATES_KEY}" "CheckForUpdates" "0"
  Goto auto_check_done
EnableAutoCheckUpdate:
  WriteRegStr HKCU "${REG_UPDATES_KEY}" "CheckForUpdates" "1"
auto_check_done:

  Exec '"$INSTDIR\HareServer.exe"'

  ${If} $SetupRebootRequired == "1"
    SetRebootFlag true
    ${If} ${Silent}
      SetErrorLevel 3010
    ${EndIf}
  ${EndIf}

SectionEnd

; Optional section (can be disabled by the user)
Section "Start Menu Shortcuts"
  SetShellVarContext all
  CreateDirectory "$SMPROGRAMS\$(DISPLAYNAME)"
  Delete "$SMPROGRAMS\$(DISPLAYNAME)\*.lnk"
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORMANUAL).lnk" "$INSTDIR\README.txt"
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORSETTING).lnk" "$INSTDIR\HareDeployer.exe" "/settings" "$SYSDIR\shell32.dll" 21
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORDICT).lnk" "$INSTDIR\HareDeployer.exe" "/dict" "$SYSDIR\shell32.dll" 6
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORSYNC).lnk" "$INSTDIR\HareDeployer.exe" "/sync" "$SYSDIR\shell32.dll" 26
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORDEPLOY).lnk" "$INSTDIR\HareDeployer.exe" "/deploy" "$SYSDIR\shell32.dll" 144
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORSERVER).lnk" "$INSTDIR\HareServer.exe" "" "$INSTDIR\HareServer.exe" 0
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORUSERFOLDER).lnk" "$INSTDIR\HareServer.exe" "/userdir" "$SYSDIR\shell32.dll" 126
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORAPPFOLDER).lnk" "$INSTDIR\HareServer.exe" "/weaseldir" "$SYSDIR\shell32.dll" 19
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORUPDATER).lnk" "$INSTDIR\HareServer.exe" "/update" "$SYSDIR\shell32.dll" 13
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORSETUP).lnk" "$INSTDIR\HareSetup.exe" "" "$SYSDIR\shell32.dll" 162
  CreateShortCut "$SMPROGRAMS\$(DISPLAYNAME)\$(LNKFORUNINSTALL).lnk" "$INSTDIR\uninstall.exe" "" "$INSTDIR\uninstall.exe" 0
SectionEnd

;--------------------------------
; Uninstaller

Section "Uninstall"

  StrCpy $SetupRebootRequired "0"
  ExecWait '"$INSTDIR\HareServer.exe" /quit'
  ${If} ${FileExists} "$INSTDIR\HareSetup.exe"
    ExecWait '"$INSTDIR\HareSetup.exe" /stop' $R0
  ${EndIf}

  ClearErrors
  ExecWait '"$INSTDIR\HareSetup.exe" /u' $R0
  IfErrors uninst_setup_failed
  ${If} $R0 == 3010
    StrCpy $SetupRebootRequired "1"
  ${ElseIf} $R0 != 0
    Goto uninst_setup_failed
  ${EndIf}
  Goto uninst_setup_ok

uninst_setup_failed:
  IfSilent uninst_abort
  MessageBox MB_OK|MB_ICONSTOP "$(UNINST_SETUP_FAILED)"
uninst_abort:
  SetErrorLevel 1
  Abort

uninst_setup_ok:

  ; Remove only this product's branch. NSIS deletes recursively, so removing
  ; the shared SOFTWARE\Rime parent would take the official Weasel keys with
  ; it; /ifempty leaves the parent alone while any other Rime distribution
  ; still lives there.
  SetRegView 32
  DeleteRegKey HKLM SOFTWARE\Rime\Hare
  DeleteRegKey /ifempty HKLM SOFTWARE\Rime
  DeleteRegKey HKLM "${REG_UNINST_KEY}"
  ; don't redirect on 64 bit system for auto run setting
  ${If} ${IsNativeARM64}
    SetRegView 64
  ${ElseIf} ${IsNativeAMD64}
    SetRegView 64
  ${EndIf}
  DeleteRegValue HKLM "${REG_RUN_KEY}" "HareServer"
  SetRegView 32

  ; Remove files and uninstaller
  SetOutPath $TEMP
  Delete  "$INSTDIR\data\lua\hare\symbols.lua"
  Delete  "$INSTDIR\data\lua\hare\symbols_data.lua"
  Delete  "$INSTDIR\data\opencc\*.*"
  Delete  "$INSTDIR\data\preview\*.*"
  Delete  "$INSTDIR\data\*.*"
  Delete  "$INSTDIR\*.*"
  RMDir   "$INSTDIR\data\lua\hare"
  RMDir   "$INSTDIR\data\lua"
  RMDir   "$INSTDIR\data\opencc"
  RMDir   "$INSTDIR\data\preview"
  RMDir   "$INSTDIR\data"
  RMDir   "$INSTDIR"
  SetShellVarContext all
  Delete  "$SMPROGRAMS\$(DISPLAYNAME)\*.*"
  RMDir   "$SMPROGRAMS\$(DISPLAYNAME)"

  ; Prompt reboot
  SetRebootFlag true
  ${If} $SetupRebootRequired == "1"
    ${If} ${Silent}
      SetErrorLevel 3010
    ${EndIf}
  ${EndIf}

SectionEnd

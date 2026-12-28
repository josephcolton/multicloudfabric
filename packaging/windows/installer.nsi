; SPDX-License-Identifier: GPL-3.0-or-later
; The Windows installer. package.cmake runs this with VERSION, STAGE (the folder
; of files to install), SOURCE, LISTS and OUTPUT defined.
; It installs for one user, so it needs no administrator rights.

Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!include LogicLib.nsh
!include MUI2.nsh
!include WinVer.nsh
!include x64.nsh

; tests/package/test_installer.py replaces these.
!ifndef UNINSTALL_KEY
  !define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\MCFabric"
  !define MENU "$SMPROGRAMS"
  !define DESKTOP_FOLDER "$DESKTOP"
  !define TOPOLOGIES "$DOCUMENTS\MCFabric"
!endif

Name "MCFabric"
OutFile "${OUTPUT}"
InstallDir "$LOCALAPPDATA\Programs\MCFabric"
InstallDirRegKey HKCU "${UNINSTALL_KEY}" "InstallLocation"
BrandingText "MCFabric ${VERSION}"
VIProductVersion "${VERSION}.0"
VIAddVersionKey ProductName "MCFabric"
VIAddVersionKey ProductVersion "${VERSION}"
VIAddVersionKey FileVersion "${VERSION}"
VIAddVersionKey FileDescription "MCFabric installer"
VIAddVersionKey LegalCopyright "GNU GPL, version 3 or later"

Var FinishText
Var FinishChoice
Var HaveQemu
Var Upgrade    ; "1" if there was an earlier version
Var HadDesktop ; "1" if that had an icon on the desktop

!define MUI_ICON "${SOURCE}\packaging\windows\mcfabric.ico"
!define MUI_UNICON "${SOURCE}\packaging\windows\mcfabric.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "${SOURCE}\packaging\windows\side.bmp"
!define MUI_WELCOMEPAGE_TEXT "MCFabric runs virtual machines on this computer and connects them through a network described in a file.$\r$\n$\r$\nIt also needs QEMU, a free program that runs the virtual machines. If QEMU is missing, the last page helps you get it.$\r$\n$\r$\nClick Next to continue."
!insertmacro MUI_PAGE_WELCOME
; The GPL gives the right to use the program without accepting anything (section 9),
; so this page informs, and does not ask for agreement.
!define MUI_PAGE_HEADER_TEXT "License"
!define MUI_PAGE_HEADER_SUBTEXT "MCFabric is free software under the GNU GPL, version 3 or later."
!define MUI_LICENSEPAGE_TEXT_TOP "You may use, study, share and change MCFabric. It comes without any warranty."
!define MUI_LICENSEPAGE_TEXT_BOTTOM "You do not have to accept this license to use MCFabric, only to share or change it."
!define MUI_LICENSEPAGE_BUTTON "&Next >"
!insertmacro MUI_PAGE_LICENSE "${SOURCE}\LICENSE"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!define MUI_PAGE_CUSTOMFUNCTION_PRE chooseFinish
!define MUI_PAGE_CUSTOMFUNCTION_SHOW showFinish
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE leaveFinish
!define MUI_FINISHPAGE_TITLE "MCFabric is installed"
!define MUI_FINISHPAGE_TEXT_LARGE
!define MUI_FINISHPAGE_TEXT "$FinishText"
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "$FinishChoice"
!define MUI_FINISHPAGE_RUN_FUNCTION finish
!define MUI_FINISHPAGE_SHOWREADME "" ; the second box, used for the desktop
!define MUI_FINISHPAGE_SHOWREADME_TEXT "Put an icon on the desktop"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION addDesktop
!insertmacro MUI_PAGE_FINISH

!define MUI_UNCONFIRMPAGE_TEXT_TOP "MCFabric will be removed. Your virtual machines and topology files stay on this computer."
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; Windows does not let a running program's file be opened for writing.
!macro checkFree folder program
  ${If} ${FileExists} "${folder}\${program}"
    ClearErrors
    FileOpen $1 "${folder}\${program}" a
    ${If} ${Errors}
      StrCpy $0 "1"
    ${Else}
      FileClose $1
    ${EndIf}
  ${EndIf}
!macroend

!macro waitUntilClosed folder
  ${Do}
    StrCpy $0 ""
    !insertmacro checkFree "${folder}" mcfabric.exe
    !insertmacro checkFree "${folder}" mcfabricd.exe
    !insertmacro checkFree "${folder}" mcfabric-cli.exe
    ${If} $0 == ""
      ${ExitDo}
    ${EndIf}
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "MCFabric is in use.$\r$\n$\r$\nIn MCFabric, stop every network on the Networks tab, then close the program and click Retry." /SD IDCANCEL IDRETRY +3
    SetErrorLevel 2
    Quit
  ${Loop}
!macroend

Function .onInit
  ${IfNot} ${IsNativeAMD64}
    MessageBox MB_OK|MB_ICONSTOP "MCFabric needs a 64-bit computer with an Intel or AMD processor." /SD IDOK
    SetErrorLevel 3
    Quit
  ${EndIf}
  ${IfNot} ${AtLeastBuild} 17763
    MessageBox MB_OK|MB_ICONSTOP "MCFabric needs Windows 11, or Windows 10 version 1809 or later." /SD IDOK
    SetErrorLevel 3
    Quit
  ${EndIf}
FunctionEnd

Section
  ; Take out an earlier version first, so that none of its files are left behind.
  ReadRegStr $R0 HKCU "${UNINSTALL_KEY}" "InstallLocation"
  ${If} $R0 != ""
  ${AndIf} ${FileExists} "$R0\uninstall.exe"
    StrCpy $Upgrade "1"
    ${If} ${FileExists} "${DESKTOP_FOLDER}\MCFabric.lnk" ; the uninstaller deletes it
      StrCpy $HadDesktop "1"
    ${EndIf}
    !insertmacro waitUntilClosed "$R0"
    DetailPrint "Removing the earlier version"
    ExecWait '"$R0\uninstall.exe" /S _?=$R0' $R1
    ${If} $R1 != 0
      MessageBox MB_OK|MB_ICONSTOP "The earlier version could not be removed. Restart the computer and try again." /SD IDOK
      SetErrorLevel 2
      Quit
    ${EndIf}
    Delete "$R0\uninstall.exe"
    RMDir "$R0"
  ${EndIf}
  !insertmacro waitUntilClosed "$INSTDIR"

  SetOutPath "$INSTDIR"
  File /r "${STAGE}\*"
  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; Topologies are for editing, so they go with the user's documents. Files that
  ; are already there may have been edited, so they are left alone.
  SetOutPath "${TOPOLOGIES}"
  SetOverwrite off
  File "${SOURCE}\docs\examples\small-lan.topology"
  File "${SOURCE}\docs\examples\small-network.topology"
  File "${SOURCE}\docs\examples\three-routers.topology"
  File "${SOURCE}\docs\examples\cross-traffic.topology"
  File "${SOURCE}\docs\examples\egress-costs.topology"
  File "${SOURCE}\docs\examples\failures.topology"
  File "${SOURCE}\docs\examples\firewall.topology"
  File "${SOURCE}\docs\examples\vlans.topology"
  File "${SOURCE}\docs\examples\missing-route.topology"
  File "${SOURCE}\docs\examples\relay.topology"
  File "${SOURCE}\docs\examples\three-clouds.topology"
  File "${SOURCE}\docs\examples\link_sweep.py"
  File /r "${SOURCE}\docs\examples\made-up-day"
  SetOverwrite on

  SetOutPath "$INSTDIR" ; the shortcut starts the program in this folder
  CreateShortcut "${MENU}\MCFabric.lnk" "$INSTDIR\mcfabric.exe"
  ${If} $HadDesktop != ""
    Call addDesktop
  ${EndIf}

  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "MCFabric"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\mcfabric.exe"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "MCFabric"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
  SectionGetSize 0 $0
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" $0
SectionEnd

; The same places where MCFabric looks.
Function chooseFinish
  StrCpy $HaveQemu ""
  ${If} ${FileExists} "$PROGRAMFILES64\qemu\qemu-system-x86_64.exe"
    StrCpy $HaveQemu "1"
  ${Else}
    SearchPath $0 "qemu-system-x86_64.exe"
    ${If} $0 != ""
      StrCpy $HaveQemu "1"
    ${EndIf}
  ${EndIf}
  ${If} $HaveQemu != ""
    StrCpy $FinishText "MCFabric is in the Start menu. Example networks are in the MCFabric folder in your documents.$\r$\n$\r$\nTo keep it on the taskbar, start it, right-click its icon there, and choose Pin to taskbar."
    StrCpy $FinishChoice "Start MCFabric"
  ${Else}
    StrCpy $FinishText "One more step: this computer needs QEMU.$\r$\n$\r$\n1. On the page that opens, under Windows, follow the link for 64-bit and download the newest installer.$\r$\n2. Run it, and keep the folder it suggests.$\r$\n3. Start MCFabric from the Start menu."
    StrCpy $FinishChoice "Open the QEMU download page"
  ${EndIf}
FunctionEnd

; A first installation offers the icon. A newer version keeps what was chosen.
Function showFinish
  ${If} $Upgrade != ""
  ${AndIf} $HadDesktop == ""
    SendMessage $mui.FinishPage.ShowReadme ${BM_SETCHECK} ${BST_UNCHECKED} 0
  ${EndIf}
FunctionEnd

Function leaveFinish
  SendMessage $mui.FinishPage.ShowReadme ${BM_GETCHECK} 0 0 $0
  ${If} $0 = ${BST_UNCHECKED}
    Delete "${DESKTOP_FOLDER}\MCFabric.lnk"
  ${EndIf}
FunctionEnd

Function addDesktop
  SetOutPath "$INSTDIR" ; the shortcut starts the program in this folder
  CreateShortcut "${DESKTOP_FOLDER}\MCFabric.lnk" "$INSTDIR\mcfabric.exe"
FunctionEnd

Function finish
  ${If} $HaveQemu != ""
    Exec '"$INSTDIR\mcfabric.exe"'
  ${Else}
    ExecShell "open" "https://www.qemu.org/download/#windows"
  ${EndIf}
FunctionEnd

; Deletes only what was installed. Virtual machines, networks, settings and
; topology files stay.
Section "Uninstall"
  !insertmacro waitUntilClosed "$INSTDIR"
  !include "${LISTS}\uninstall.nsh"
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"
  Delete "${MENU}\MCFabric.lnk"
  Delete "${DESKTOP_FOLDER}\MCFabric.lnk"
  DeleteRegKey HKCU "${UNINSTALL_KEY}"
SectionEnd

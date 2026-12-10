Unicode true
ManifestDPIAware true
ManifestDPIAwareness PerMonitorV2

!if "{{compression}}" == "none"
  SetCompress off
!else
  ; Set the compression algorithm. We default to LZMA.
  SetCompressor /SOLID "{{compression}}"
!endif

; Keep above !include to stay ahead of any plugin command
{{#if signed_plugins_path}}
!addplugindir "{{signed_plugins_path}}"
{{/if}}

!include MUI2.nsh
!include LogicLib.nsh
!include nsDialogs.nsh
!include FileFunc.nsh
!include x64.nsh
!include WordFunc.nsh
!include "utils.nsh"
!include "FileAssociation.nsh"
!include "Win\COM.nsh"
!include "Win\Propkey.nsh"
!include "Win\RestartManager.nsh"
!include "StrFunc.nsh"
${StrCase}
${StrLoc}

{{#if installer_hooks}}
!include "{{installer_hooks}}"
{{/if}}

!define WEBVIEW2APPGUID "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"

!define MANUFACTURER "{{manufacturer}}"
!define PRODUCTNAME "{{product_name}}"
!define VERSION "{{version}}"
!define VERSIONWITHBUILD "{{version_with_build}}"
!define HOMEPAGE "{{homepage}}"
!define INSTALLMODE "{{install_mode}}"
!define LICENSE "{{license}}"
!define INSTALLERICON "{{installer_icon}}"
!define SIDEBARIMAGE "{{sidebar_image}}"
!define HEADERIMAGE "{{header_image}}"
!define UNINSTALLERICON "{{uninstaller_icon}}"
!define UNINSTALLERHEADERIMAGE "{{uninstaller_header_image}}"
!define MAINBINARYNAME "{{main_binary_name}}"
!define MAINBINARYSRCPATH "{{main_binary_path}}"
!define BUNDLEID "{{bundle_id}}"
!define COPYRIGHT "{{copyright}}"
!define OUTFILE "{{out_file}}"
!define ARCH "{{arch}}"
!define ADDITIONALPLUGINSPATH "{{additional_plugins_path}}"
!define ALLOWDOWNGRADES "{{allow_downgrades}}"
!define DISPLAYLANGUAGESELECTOR "{{display_language_selector}}"
!define INSTALLWEBVIEW2MODE "{{install_webview2_mode}}"
!define WEBVIEW2INSTALLERARGS "{{webview2_installer_args}}"
!define WEBVIEW2BOOTSTRAPPERPATH "{{webview2_bootstrapper_path}}"
!define WEBVIEW2INSTALLERPATH "{{webview2_installer_path}}"
!define MINIMUMWEBVIEW2VERSION "{{minimum_webview2_version}}"
!define UNINSTKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PRODUCTNAME}"
!define MANUKEY "Software\${MANUFACTURER}"
!define MANUPRODUCTKEY "${MANUKEY}\${PRODUCTNAME}"
!define UNINSTALLERSIGNCOMMAND "{{uninstaller_sign_cmd}}"
!define ESTIMATEDSIZE "{{estimated_size}}"
!define STARTMENUFOLDER "{{start_menu_folder}}"

Var PassiveMode
Var UpdateMode
Var NoShortcutMode
Var WixMode
Var OldMainBinaryName
Var InstalledVersion
Var InPlaceUpdate
Var LegacyInstallDir
Var UninstallDataMode
Var UninstRadioKeep
Var UninstRadioDataOnly
Var UninstRadioFullWipe
Var UninstFinishSummary

Name "${PRODUCTNAME}"
!if "${COPYRIGHT}" != ""
  BrandingText "${COPYRIGHT}"
!else
  BrandingText "${PRODUCTNAME} v${VERSION}"
!endif
OutFile "${OUTFILE}"

!define PLACEHOLDER_INSTALL_DIR "placeholder\${PRODUCTNAME}"
InstallDir "${PLACEHOLDER_INSTALL_DIR}"

VIProductVersion "${VERSIONWITHBUILD}"
VIAddVersionKey "ProductName" "${PRODUCTNAME}"
VIAddVersionKey "FileDescription" "${PRODUCTNAME} Setup"
VIAddVersionKey "LegalCopyright" "${COPYRIGHT}"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"

# additional plugins
!addplugindir "${ADDITIONALPLUGINSPATH}"

; Uninstaller signing command
!if "${UNINSTALLERSIGNCOMMAND}" != ""
  !uninstfinalize '${UNINSTALLERSIGNCOMMAND}'
!endif

; Per-user execution level (no UAC elevation required)
!if "${INSTALLMODE}" == "perMachine"
  RequestExecutionLevel admin
!endif

!if "${INSTALLMODE}" == "currentUser"
  RequestExecutionLevel user
!endif

!if "${INSTALLMODE}" == "both"
  !define MULTIUSER_MUI
  !define MULTIUSER_INSTALLMODE_INSTDIR "${PRODUCTNAME}"
  !define MULTIUSER_INSTALLMODE_COMMANDLINE
  !if "${ARCH}" == "x64"
    !define MULTIUSER_USE_PROGRAMFILES64
  !else if "${ARCH}" == "arm64"
    !define MULTIUSER_USE_PROGRAMFILES64
  !endif
  !define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_KEY "${UNINSTKEY}"
  !define MULTIUSER_INSTALLMODE_DEFAULT_REGISTRY_VALUENAME "CurrentUser"
  !define MULTIUSER_INSTALLMODEPAGE_SHOWUSERNAME
  !define MULTIUSER_INSTALLMODE_FUNCTION RestorePreviousInstallLocation
  !define MULTIUSER_EXECUTIONLEVEL Highest
  !include MultiUser.nsh
!endif

; ---------------------------------------------------------
; BRANDING & MODERN UI2 STYLING (INSTALLER + UNINSTALLER)
; ---------------------------------------------------------
!define MUI_ABORTWARNING
!define MUI_UNABORTWARNING

!if "${INSTALLERICON}" != ""
  !define MUI_ICON "${INSTALLERICON}"
!endif

!if "${UNINSTALLERICON}" != ""
  !define MUI_UNICON "${UNINSTALLERICON}"
!else if "${INSTALLERICON}" != ""
  !define MUI_UNICON "${INSTALLERICON}"
!endif

; Sidebar image for BOTH Installer & Uninstaller Welcome/Finish pages
!if "${SIDEBARIMAGE}" != ""
  !define MUI_WELCOMEFINISHPAGE_BITMAP "${SIDEBARIMAGE}"
  !define MUI_UNWELCOMEFINISHPAGE_BITMAP "${SIDEBARIMAGE}"
!endif

; Right-aligned header logo on clean white header strip
!if "${HEADERIMAGE}" != ""
  !define MUI_HEADERIMAGE
  !define MUI_HEADERIMAGE_RIGHT
  !define MUI_HEADERIMAGE_BITMAP "${HEADERIMAGE}"
!else if "${UNINSTALLERHEADERIMAGE}" != ""
  !define MUI_HEADERIMAGE
  !define MUI_HEADERIMAGE_RIGHT
!endif

!if "${UNINSTALLERHEADERIMAGE}" != ""
  !define MUI_HEADERIMAGE_UNBITMAP "${UNINSTALLERHEADERIMAGE}"
!else if "${HEADERIMAGE}" != ""
  !define MUI_HEADERIMAGE_UNBITMAP "${HEADERIMAGE}"
!endif

; Registry key for installer language
!define MUI_LANGDLL_REGISTRY_ROOT "HKCU"
!define MUI_LANGDLL_REGISTRY_KEY "${MANUPRODUCTKEY}"
!define MUI_LANGDLL_REGISTRY_VALUENAME "Installer Language"

; ---------------------------------------------------------
; SHARED PROCESS DETECTION & CLEAN TERMINATION MACRO
; Stops AIDEN Assistant.exe, aiden-engine.exe, and legacy frontend.exe
; ---------------------------------------------------------
!macro DefineStopAidenHelper UN_PREFIX
Function ${UN_PREFIX}EnsureAidenStopped
  Push $0
  Push $1
  Push $2
  Push $R1
  Push $R2
  Push $R3

  StrCpy $2 0 ; 1 if legacy frontend.exe exists in install dir
  ${If} ${FileExists} "$INSTDIR\frontend.exe"
    StrCpy $2 1
  ${EndIf}
  ${If} $LegacyInstallDir != ""
  ${AndIf} ${FileExists} "$LegacyInstallDir\frontend.exe"
    StrCpy $2 1
  ${EndIf}

  ; Check whether AIDEN Assistant.exe or aiden-engine.exe (or legacy frontend.exe) is running
  ${If} $2 = 1
    nsExec::ExecToStack 'cmd.exe /C tasklist /FI "IMAGENAME eq ${MAINBINARYNAME}.exe" /NH | find /I "${MAINBINARYNAME}.exe" >nul || tasklist /FI "IMAGENAME eq aiden-engine.exe" /NH | find /I "aiden-engine.exe" >nul || tasklist /FI "IMAGENAME eq frontend.exe" /NH | find /I "frontend.exe" >nul'
  ${Else}
    nsExec::ExecToStack 'cmd.exe /C tasklist /FI "IMAGENAME eq ${MAINBINARYNAME}.exe" /NH | find /I "${MAINBINARYNAME}.exe" >nul || tasklist /FI "IMAGENAME eq aiden-engine.exe" /NH | find /I "aiden-engine.exe" >nul'
  ${EndIf}
  Pop $0 ; exit code: 0 = running, 1 = not running
  Pop $1 ; stdout (discard)

  ${If} $0 = 0
    StrCpy $R1 "$(appRunning)"
    StrCpy $R2 "$(appRunningOkKill)"
    StrCpy $R3 "$(failedToKillApp)"

    ${IfNot} ${Silent}
    ${AndIf} $PassiveMode != 1
      MessageBox MB_ICONINFORMATION|MB_OKCANCEL "$R2" IDOK stop_aiden_ok_${UN_PREFIX}
      Abort "$R1"
    ${EndIf}
    stop_aiden_ok_${UN_PREFIX}:

    DetailPrint "Closing running ${PRODUCTNAME} processes..."
    ; 1. Try graceful close first
    nsExec::ExecToLog 'taskkill /IM "${MAINBINARYNAME}.exe"'
    Pop $0
    Sleep 500

    ; 2. Terminate process trees cleanly (native HUD + sidecar engine + main app + legacy binary)
    nsExec::ExecToLog 'taskkill /F /T /IM "aiden-hud.exe"'
    Pop $0
    nsExec::ExecToLog 'taskkill /F /T /IM "aiden-engine.exe"'
    Pop $0
    nsExec::ExecToLog 'taskkill /F /T /IM "${MAINBINARYNAME}.exe"'
    Pop $0
    ${If} $2 = 1
      nsExec::ExecToLog 'taskkill /F /T /IM "frontend.exe"'
      Pop $0
    ${EndIf}
    Sleep 800

    ; 3. Verify processes exited; retry once if still shutting down
    nsExec::ExecToStack 'cmd.exe /C tasklist /FI "IMAGENAME eq ${MAINBINARYNAME}.exe" /NH | find /I "${MAINBINARYNAME}.exe" >nul || tasklist /FI "IMAGENAME eq aiden-engine.exe" /NH | find /I "aiden-engine.exe" >nul'
    Pop $0
    Pop $1
    ${If} $0 = 0
      DetailPrint "Retrying shutdown of lingering ${PRODUCTNAME} processes..."
      nsExec::ExecToLog 'taskkill /F /T /IM "aiden-hud.exe"'
      Pop $0
      nsExec::ExecToLog 'taskkill /F /T /IM "aiden-engine.exe"'
      Pop $0
      nsExec::ExecToLog 'taskkill /F /T /IM "${MAINBINARYNAME}.exe"'
      Pop $0
      ${If} $2 = 1
        nsExec::ExecToLog 'taskkill /F /T /IM "frontend.exe"'
        Pop $0
      ${EndIf}
      Sleep 900

      nsExec::ExecToStack 'cmd.exe /C tasklist /FI "IMAGENAME eq ${MAINBINARYNAME}.exe" /NH | find /I "${MAINBINARYNAME}.exe" >nul || tasklist /FI "IMAGENAME eq aiden-engine.exe" /NH | find /I "aiden-engine.exe" >nul'
      Pop $0
      Pop $1
      ${If} $0 = 0
        ${IfNot} ${Silent}
          MessageBox MB_ICONSTOP "$R3"
        ${EndIf}
        Abort "$R3"
      ${EndIf}
    ${EndIf}

    DetailPrint "All ${PRODUCTNAME} processes closed cleanly."
  ${EndIf}

  Pop $R3
  Pop $R2
  Pop $R1
  Pop $2
  Pop $1
  Pop $0
FunctionEnd
!macroend

!insertmacro DefineStopAidenHelper ""
!insertmacro DefineStopAidenHelper "un."

; ---------------------------------------------------------
; INSTALLER PAGES
; ---------------------------------------------------------
; 1. Welcome Page
!define MUI_WELCOMEPAGE_TITLE "Welcome to ${PRODUCTNAME} Setup"
!define MUI_WELCOMEPAGE_TEXT "Setup will guide you through installing or updating ${PRODUCTNAME} v${VERSION} on your computer.$\r$\n$\r$\nYour existing memories, preferences, and saved API keys are preserved automatically during updates.$\r$\n$\r$\nClick Next to continue."
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfPassive
!insertmacro MUI_PAGE_WELCOME

; 2. License Page (if defined)
!if "${LICENSE}" != ""
  !define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfPassive
  !insertmacro MUI_PAGE_LICENSE "${LICENSE}"
!endif

; 3. Install mode (if it is set to `both`)
!if "${INSTALLMODE}" == "both"
  !define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfPassive
  !insertmacro MULTIUSER_PAGE_INSTALLMODE
!endif

; 4. Smart Update / Repair / Uninstall Page (when already installed)
Var ReinstallPageCheck
Page custom PageReinstall PageLeaveReinstall
Function PageReinstall
  StrCpy $InPlaceUpdate 0
  StrCpy $InstalledVersion ""

  ; Check for previous WiX/MSI installation
  StrCpy $0 0
  wix_loop:
    EnumRegKey $1 HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall" $0
    StrCmp $1 "" wix_loop_done
    IntOp $0 $0 + 1
    ReadRegStr $R0 HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\$1" "DisplayName"
    ReadRegStr $R1 HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\$1" "Publisher"
    StrCmp "$R0$R1" "${PRODUCTNAME}${MANUFACTURER}" 0 wix_loop
    ReadRegStr $R0 HKLM "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\$1" "UninstallString"
    ${StrCase} $R1 $R0 "L"
    ${StrLoc} $R0 $R1 "msiexec" ">"
    StrCmp $R0 0 0 wix_loop_done
    StrCpy $WixMode 1
    StrCpy $R6 "SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\$1"
    Goto compare_version
  wix_loop_done:

  ; Check for existing per-user NSIS installation
  ReadRegStr $R0 SHCTX "${UNINSTKEY}" ""
  ReadRegStr $R1 SHCTX "${UNINSTKEY}" "UninstallString"
  ${IfThen} "$R0$R1" == "" ${|} Abort ${|}

  compare_version:
  StrCpy $R4 "$(older)"
  ${If} $WixMode = 1
    ReadRegStr $R0 HKLM "$R6" "DisplayVersion"
  ${Else}
    ReadRegStr $R0 SHCTX "${UNINSTKEY}" "DisplayVersion"
  ${EndIf}
  ${If} $R0 == ""
    StrCpy $R4 "$(unknown)"
    StrCpy $InstalledVersion "unknown"
  ${Else}
    StrCpy $InstalledVersion "$R0"
  ${EndIf}

  nsis_tauri_utils::SemverCompare "${VERSION}" $R0
  Pop $R0
  ; Same version -> Repair/Reinstall or Uninstall
  ${If} $R0 = 0
    StrCpy $R1 "$(alreadyInstalledLong)"
    StrCpy $R2 "$(addOrReinstall)"
    StrCpy $R3 "$(uninstallApp)"
    !insertmacro MUI_HEADER_TEXT "$(alreadyInstalled)" "$(chooseMaintenanceOption)"
  ; Upgrading -> Update in-place (Recommended) or Clean Uninstall + Reinstall
  ${ElseIf} $R0 = 1
    StrCpy $R1 "$(olderOrUnknownVersionInstalled)"
    StrCpy $R2 "$(dontUninstall)"
    StrCpy $R3 "$(uninstallBeforeInstalling)"
    !insertmacro MUI_HEADER_TEXT "Update ${PRODUCTNAME}" "Version $InstalledVersion is currently installed."
  ; Downgrading
  ${ElseIf} $R0 = -1
    StrCpy $R1 "$(newerVersionInstalled)"
    StrCpy $R2 "$(uninstallBeforeInstalling)"
    !if "${ALLOWDOWNGRADES}" == "true"
      StrCpy $R3 "$(dontUninstall)"
    !else
      StrCpy $R3 "$(dontUninstallDowngrade)"
    !endif
    !insertmacro MUI_HEADER_TEXT "$(alreadyInstalled)" "$(choowHowToInstall)"
  ${Else}
    Abort
  ${EndIf}

  ${If} $PassiveMode = 1
    Call PageLeaveReinstall
  ${Else}
    nsDialogs::Create 1018
    Pop $R4
    ${IfThen} $(^RTL) = 1 ${|} nsDialogs::SetRTL $(^RTL) ${|}

    ${NSD_CreateLabel} 0 0 100% 34u $R1
    Pop $R1

    ${NSD_CreateRadioButton} 16u 46u -16u 14u $R2
    Pop $R2
    ${NSD_OnClick} $R2 PageReinstallUpdateSelection

    ${NSD_CreateRadioButton} 16u 68u -16u 14u $R3
    Pop $R3
    !if "${ALLOWDOWNGRADES}" == "false"
      ${IfThen} $R0 = -1 ${|} EnableWindow $R3 0 ${|}
    !endif
    ${NSD_OnClick} $R3 PageReinstallUpdateSelection

    ${If} $ReinstallPageCheck <> 2
      SendMessage $R2 ${BM_SETCHECK} ${BST_CHECKED} 0
    ${Else}
      SendMessage $R3 ${BM_SETCHECK} ${BST_CHECKED} 0
    ${EndIf}

    ${NSD_SetFocus} $R2
    nsDialogs::Show
  ${EndIf}
FunctionEnd

Function PageReinstallUpdateSelection
  ${NSD_GetState} $R2 $R1
  ${If} $R1 == ${BST_CHECKED}
    StrCpy $ReinstallPageCheck 1
  ${Else}
    StrCpy $ReinstallPageCheck 2
  ${EndIf}
FunctionEnd

Function PageLeaveReinstall
  ${NSD_GetState} $R2 $R1

  ; Migrating from old MSI/WiX -> always uninstall MSI first
  ${If} $WixMode = 1
    Goto reinst_uninstall
  ${EndIf}

  ; In CLI /UPDATE mode, update cleanly in-place
  ${If} $UpdateMode = 1
    StrCpy $InPlaceUpdate 1
    Goto reinst_done
  ${EndIf}

  ; $R0: 0 = same version, 1 = upgrading, -1 = downgrading
  ; $R1: 1 = first radio selected, 0 = second radio selected
  ${If} $R0 = 0
    ${If} $R1 = 1
      StrCpy $InPlaceUpdate 1
      Goto reinst_done
    ${Else}
      ; User chose "Uninstall AIDEN Assistant" -> run uninstaller and exit Setup cleanly
      Goto reinst_uninstall_and_exit
    ${EndIf}
  ${ElseIf} $R0 = 1
    ${If} $R1 = 1
      ; First radio on upgrade is "Update in place (Recommended)"
      StrCpy $InPlaceUpdate 1
      Goto reinst_done
    ${Else}
      Goto reinst_uninstall
    ${EndIf}
  ${ElseIf} $R0 = -1
    ${If} $R1 = 1
      Goto reinst_uninstall
    ${Else}
      StrCpy $InPlaceUpdate 1
      Goto reinst_done
    ${EndIf}
  ${EndIf}

  reinst_uninstall:
    Call EnsureAidenStopped
    HideWindow
    ClearErrors

    ${If} $WixMode = 1
      ReadRegStr $R1 HKLM "$R6" "UninstallString"
      ExecWait '$R1' $0
    ${Else}
      ReadRegStr $4 SHCTX "${MANUPRODUCTKEY}" ""
      ReadRegStr $R1 SHCTX "${UNINSTKEY}" "UninstallString"
      ${IfThen} $UpdateMode = 1 ${|} StrCpy $R1 "$R1 /UPDATE" ${|}
      ${IfThen} $PassiveMode = 1 ${|} StrCpy $R1 "$R1 /P" ${|}
      StrCpy $R1 "$R1 _?=$4"
      ExecWait '$R1' $0
    ${EndIf}

    BringToFront
    ${IfThen} ${Errors} ${|} StrCpy $0 2 ${|}

    ${If} $0 <> 0
    ${OrIf} ${FileExists} "$INSTDIR\${MAINBINARYNAME}.exe"
      ${If} $WixMode = 1
      ${AndIf} $0 = 1602
        Abort
      ${EndIf}
      ${If} $0 = 1
        Abort
      ${EndIf}
      MessageBox MB_ICONEXCLAMATION "$(unableToUninstall)"
      Abort
    ${EndIf}

    ${If} $WixMode = 0
    ${AndIf} $4 != ""
      Delete "$4\uninstall.exe"
      RMDir "$4"
    ${EndIf}
    Goto reinst_done

  reinst_uninstall_and_exit:
    Call EnsureAidenStopped
    HideWindow
    ClearErrors
    ReadRegStr $4 SHCTX "${MANUPRODUCTKEY}" ""
    ReadRegStr $R1 SHCTX "${UNINSTKEY}" "UninstallString"
    StrCpy $R1 "$R1 _?=$4"
    ExecWait '$R1' $0
    BringToFront
    ${If} $0 = 0
      ${If} $4 != ""
        Delete "$4\uninstall.exe"
        RMDir "$4"
      ${EndIf}
      Quit
    ${Else}
      ${If} $0 <> 1
        MessageBox MB_ICONEXCLAMATION "$(unableToUninstall)"
      ${EndIf}
      Abort
    ${EndIf}

  reinst_done:
FunctionEnd

; 5. Choose install directory page (skipped automatically on 1-click Update/Repair)
Function DirectoryPagePre
  ${If} $PassiveMode = 1
  ${OrIf} $InPlaceUpdate = 1
    Abort
  ${EndIf}
FunctionEnd
!define MUI_PAGE_CUSTOMFUNCTION_PRE DirectoryPagePre
!insertmacro MUI_PAGE_DIRECTORY

; 6. Start menu shortcut page
Var AppStartMenuFolder
!if "${STARTMENUFOLDER}" != ""
  !define MUI_PAGE_CUSTOMFUNCTION_PRE DirectoryPagePre
  !define MUI_STARTMENUPAGE_DEFAULTFOLDER "${STARTMENUFOLDER}"
!else
  !define MUI_PAGE_CUSTOMFUNCTION_PRE Skip
!endif
!insertmacro MUI_PAGE_STARTMENU Application $AppStartMenuFolder

; 7. Installation progress page
!insertmacro MUI_PAGE_INSTFILES

; 8. Finish page
!define MUI_FINISHPAGE_NOAUTOCLOSE
!define MUI_FINISHPAGE_TITLE "Completing ${PRODUCTNAME} Setup"
!define MUI_FINISHPAGE_TEXT "${PRODUCTNAME} v${VERSION} is ready on your computer.$\r$\n$\r$\nClick Finish to close Setup."
!define MUI_FINISHPAGE_SHOWREADME
!define MUI_FINISHPAGE_SHOWREADME_TEXT "$(createDesktop)"
!define MUI_FINISHPAGE_SHOWREADME_FUNCTION CreateOrUpdateDesktopShortcut
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${PRODUCTNAME}"
!define MUI_FINISHPAGE_RUN_FUNCTION RunMainBinary
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfPassive
!insertmacro MUI_PAGE_FINISH

Function RunMainBinary
  nsis_tauri_utils::RunAsUser "$INSTDIR\${MAINBINARYNAME}.exe" ""
FunctionEnd

; ---------------------------------------------------------
; BRANDED UNINSTALLER PAGES (WITH 3 GRANULAR DATA MODES)
; ---------------------------------------------------------
; 1. Uninstaller Welcome Page
!define MUI_WELCOMEPAGE_TITLE "Welcome to ${PRODUCTNAME} Uninstall"
!define MUI_WELCOMEPAGE_TEXT "This wizard will remove ${PRODUCTNAME} from your computer.$\r$\n$\r$\nAny running AIDEN processes (including its background engine) will be closed automatically before uninstalling.$\r$\n$\r$\nClick Next to choose what to remove."
!define MUI_PAGE_CUSTOMFUNCTION_PRE un.SkipIfPassiveOrUpdate
!insertmacro MUI_UNPAGE_WELCOME

; 2. Custom Uninstall Options Page (Keep / Delete Data Only / Delete Data + API Keys)
UninstPage custom un.PageUninstallOptions un.PageUninstallOptionsLeave

Function un.PageUninstallOptions
  ${If} $PassiveMode = 1
  ${OrIf} $UpdateMode = 1
    Abort
  ${EndIf}

  !insertmacro MUI_HEADER_TEXT "Uninstall Options" "Choose what to remove along with ${PRODUCTNAME}."

  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}
  ${IfThen} $(^RTL) = 1 ${|} nsDialogs::SetRTL $(^RTL) ${|}

  ${NSD_CreateLabel} 0 0 100% 18u "Select how you want to handle your user data and saved API keys:"
  Pop $0

  ; Option 0: Keep user data & saved API keys (Default)
  ${NSD_CreateRadioButton} 10u 22u -10u 12u "Keep user data and saved API keys (App only)"
  Pop $UninstRadioKeep
  ${NSD_CreateLabel} 22u 35u -10u 18u "Removes the program and shortcuts. Keeps memories, preferences, and saved API keys."
  Pop $0

  ; Option 1: Delete user data, keep saved API keys
  ${NSD_CreateRadioButton} 10u 58u -10u 12u "Delete user data, keep saved API keys"
  Pop $UninstRadioDataOnly
  ${NSD_CreateLabel} 22u 71u -10u 18u "Deletes your memories, preferences, and local cache, while keeping saved API keys intact."
  Pop $0

  ; Option 2: Delete user data + saved API keys
  ${NSD_CreateRadioButton} 10u 94u -10u 12u "Delete user data and saved API keys (Complete wipe)"
  Pop $UninstRadioFullWipe
  ${NSD_CreateLabel} 22u 107u -10u 18u "Deletes all memories, preferences, local cache, AND saved API keys / connected accounts."
  Pop $0

  ${If} $UninstallDataMode = 1
    SendMessage $UninstRadioDataOnly ${BM_SETCHECK} ${BST_CHECKED} 0
  ${ElseIf} $UninstallDataMode = 2
    SendMessage $UninstRadioFullWipe ${BM_SETCHECK} ${BST_CHECKED} 0
  ${Else}
    StrCpy $UninstallDataMode 0
    SendMessage $UninstRadioKeep ${BM_SETCHECK} ${BST_CHECKED} 0
  ${EndIf}

  nsDialogs::Show
FunctionEnd

Function un.PageUninstallOptionsLeave
  ${NSD_GetState} $UninstRadioDataOnly $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $UninstallDataMode 1
    Return
  ${EndIf}

  ${NSD_GetState} $UninstRadioFullWipe $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $UninstallDataMode 2
    Return
  ${EndIf}

  StrCpy $UninstallDataMode 0
FunctionEnd

; 3. Uninstalling Progress Page
!insertmacro MUI_UNPAGE_INSTFILES

; 4. Uninstaller Finish Page
!define MUI_FINISHPAGE_TITLE "${PRODUCTNAME} Uninstalled"
!define MUI_FINISHPAGE_TEXT "$UninstFinishSummary"
!define MUI_PAGE_CUSTOMFUNCTION_PRE un.SkipIfPassiveOrUpdate
!insertmacro MUI_UNPAGE_FINISH

; Languages
{{#each languages}}
!insertmacro MUI_LANGUAGE "{{this}}"
{{/each}}
!insertmacro MUI_RESERVEFILE_LANGDLL
{{#each language_files}}
  !include "{{this}}"
{{/each}}

; ---------------------------------------------------------
; INITIALIZATION
; ---------------------------------------------------------
Function .onInit
  StrCpy $InPlaceUpdate 0
  StrCpy $LegacyInstallDir ""
  StrCpy $InstalledVersion ""

  ${GetOptions} $CMDLINE "/P" $PassiveMode
  ${IfNot} ${Errors}
    StrCpy $PassiveMode 1
  ${EndIf}

  ${GetOptions} $CMDLINE "/NS" $NoShortcutMode
  ${IfNot} ${Errors}
    StrCpy $NoShortcutMode 1
  ${EndIf}

  ${GetOptions} $CMDLINE "/UPDATE" $UpdateMode
  ${IfNot} ${Errors}
    StrCpy $UpdateMode 1
  ${EndIf}

  !if "${DISPLAYLANGUAGESELECTOR}" == "true"
    !insertmacro MUI_LANGDLL_DISPLAY
  !endif

  !insertmacro SetContext

  ${If} $INSTDIR == "${PLACEHOLDER_INSTALL_DIR}"
    ; Clean default per-user install location: %LOCALAPPDATA%\Programs\AIDEN Assistant
    !if "${INSTALLMODE}" == "perMachine"
      ${If} ${RunningX64}
        !if "${ARCH}" == "x64"
          StrCpy $INSTDIR "$PROGRAMFILES64\${PRODUCTNAME}"
        !else if "${ARCH}" == "arm64"
          StrCpy $INSTDIR "$PROGRAMFILES64\${PRODUCTNAME}"
        !else
          StrCpy $INSTDIR "$PROGRAMFILES\${PRODUCTNAME}"
        !endif
      ${Else}
        StrCpy $INSTDIR "$PROGRAMFILES\${PRODUCTNAME}"
      ${EndIf}
    !else if "${INSTALLMODE}" == "currentUser"
      StrCpy $INSTDIR "$LOCALAPPDATA\Programs\${PRODUCTNAME}"
    !endif

    Call RestorePreviousInstallLocation
  ${EndIf}

  !if "${INSTALLMODE}" == "both"
    !insertmacro MULTIUSER_INIT
  !endif

  ; Abort downgrades if disabled in non-interactive modes
  !if "${ALLOWDOWNGRADES}" == "false"
  ${If} ${Silent}
  ${OrIf} $PassiveMode = 1
  ${OrIf} $UpdateMode = 1
    ReadRegStr $R0 SHCTX "${UNINSTKEY}" "DisplayVersion"
    nsis_tauri_utils::SemverCompare "${VERSION}" $R0
    Pop $R0
    ${If} $R0 = -1
      ${If} ${Silent}
        System::Call 'kernel32::AttachConsole(i -1)i.r0'
        ${If} $0 <> 0
          System::Call 'kernel32::GetStdHandle(i -11)i.r0'
          System::call 'kernel32::SetConsoleTextAttribute(i r0, i 0x0004)'
          FileWrite $0 "$(silentDowngrades)"
        ${EndIf}
      ${Else}
        MessageBox MB_ICONSTOP "$(silentDowngrades)"
      ${EndIf}
      Abort
    ${EndIf}
  ${EndIf}
  !endif
FunctionEnd

Section WebView2
  ; Check if WebView2 is already installed and skip this section
  ${If} ${RunningX64}
    ReadRegStr $4 HKLM "SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\${WEBVIEW2APPGUID}" "pv"
  ${Else}
    ReadRegStr $4 HKLM "SOFTWARE\Microsoft\EdgeUpdate\Clients\${WEBVIEW2APPGUID}" "pv"
  ${EndIf}
  ${If} $4 == ""
    ReadRegStr $4 HKCU "SOFTWARE\Microsoft\EdgeUpdate\Clients\${WEBVIEW2APPGUID}" "pv"
  ${EndIf}

  ${If} $4 == ""
    ${If} $UpdateMode <> 1
      !if "${INSTALLWEBVIEW2MODE}" == "downloadBootstrapper"
        Delete "$TEMP\MicrosoftEdgeWebview2Setup.exe"
        DetailPrint "$(webview2Downloading)"
        NSISdl::download "https://go.microsoft.com/fwlink/p/?LinkId=2124703" "$TEMP\MicrosoftEdgeWebview2Setup.exe"
        Pop $0
        ${If} $0 == "success"
          DetailPrint "$(webview2DownloadSuccess)"
        ${Else}
          DetailPrint "$(webview2DownloadError)"
          Abort "$(webview2AbortError)"
        ${EndIf}
        StrCpy $6 "$TEMP\MicrosoftEdgeWebview2Setup.exe"
        Goto install_webview2
      !endif

      !if "${INSTALLWEBVIEW2MODE}" == "embedBootstrapper"
        Delete "$TEMP\MicrosoftEdgeWebview2Setup.exe"
        File "/oname=$TEMP\MicrosoftEdgeWebview2Setup.exe" "${WEBVIEW2BOOTSTRAPPERPATH}"
        DetailPrint "$(installingWebview2)"
        StrCpy $6 "$TEMP\MicrosoftEdgeWebview2Setup.exe"
        Goto install_webview2
      !endif

      !if "${INSTALLWEBVIEW2MODE}" == "offlineInstaller"
        Delete "$TEMP\MicrosoftEdgeWebView2RuntimeInstaller.exe"
        File "/oname=$TEMP\MicrosoftEdgeWebView2RuntimeInstaller.exe" "${WEBVIEW2INSTALLERPATH}"
        DetailPrint "$(installingWebview2)"
        StrCpy $6 "$TEMP\MicrosoftEdgeWebView2RuntimeInstaller.exe"
        Goto install_webview2
      !endif

      Goto webview2_done

      install_webview2:
        DetailPrint "$(installingWebview2)"
        ExecWait "$6 ${WEBVIEW2INSTALLERARGS} /install" $1
        ${If} $1 = 0
          DetailPrint "$(webview2InstallSuccess)"
        ${Else}
          DetailPrint "$(webview2InstallError)"
          Abort "$(webview2AbortError)"
        ${EndIf}
      webview2_done:
    ${EndIf}
  ${Else}
    !if "${MINIMUMWEBVIEW2VERSION}" != ""
      ${VersionCompare} "${MINIMUMWEBVIEW2VERSION}" "$4" $R0
      ${If} $R0 = 1
        update_webview:
          DetailPrint "$(installingWebview2)"
          ${If} ${RunningX64}
            ReadRegStr $R1 HKLM "SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate" "path"
          ${Else}
            ReadRegStr $R1 HKLM "SOFTWARE\Microsoft\EdgeUpdate" "path"
          ${EndIf}
          ${If} $R1 == ""
            ReadRegStr $R1 HKCU "SOFTWARE\Microsoft\EdgeUpdate" "path"
          ${EndIf}
          ${If} $R1 != ""
            ExecWait `"$R1" /install appguid=${WEBVIEW2APPGUID}&needsadmin=true` $1
            ${If} $1 = 0
              DetailPrint "$(webview2InstallSuccess)"
            ${Else}
              MessageBox MB_ICONEXCLAMATION|MB_ABORTRETRYIGNORE "$(webview2InstallError)" IDIGNORE ignore IDRETRY update_webview
              Quit
              ignore:
            ${EndIf}
          ${EndIf}
      ${EndIf}
    !endif
  ${EndIf}
SectionEnd

; ---------------------------------------------------------
; INSTALL / UPDATE SECTION
; ---------------------------------------------------------
Section Install
  SetOutPath $INSTDIR

  !ifmacrodef NSIS_HOOK_PREINSTALL
    !insertmacro NSIS_HOOK_PREINSTALL
  !endif

  ; Stop any running AIDEN Assistant / aiden-engine / legacy frontend processes first
  Call EnsureAidenStopped
  !insertmacro CheckIfAppIsRunning "$INSTDIR\${MAINBINARYNAME}.exe" "${PRODUCTNAME}"

  ; Clean stale engine files & legacy binary so updates never leave orphaned DLLs
  ${If} ${FileExists} "$INSTDIR\aiden-engine\*.*"
    DetailPrint "Cleaning previous engine files before updating..."
    RMDir /r "$INSTDIR\aiden-engine"
  ${EndIf}
  Delete "$INSTDIR\frontend.exe"

  ; Migrate away from legacy %LOCALAPPDATA%\AIDEN Assistant folder cleanly
  ${If} $LegacyInstallDir != ""
  ${AndIf} $LegacyInstallDir != $INSTDIR
    DetailPrint "Cleaning up previous installation files..."
    Delete "$LegacyInstallDir\frontend.exe"
    Delete "$LegacyInstallDir\${MAINBINARYNAME}.exe"
    Delete "$LegacyInstallDir\uninstall.exe"
    RMDir /r "$LegacyInstallDir\aiden-engine"
    RMDir "$LegacyInstallDir"
  ${EndIf}

  ; Copy main executable
  File "${MAINBINARYSRCPATH}"

  ; Copy resources
  {{#each resources_dirs}}
    CreateDirectory "$INSTDIR\\{{this}}"
  {{/each}}
  {{#each resources}}
    File /a "/oname={{this.[1]}}" "{{no-escape @key}}"
  {{/each}}

  ; Copy external binaries
  {{#each binaries}}
    File /a "/oname={{this}}" "{{no-escape @key}}"
  {{/each}}

  ; Create file associations
  {{#each file_associations as |association| ~}}
    {{#each association.ext as |ext| ~}}
       !insertmacro APP_ASSOCIATE "{{ext}}" "{{or association.name ext}}" "{{association-description association.description ext}}" "$INSTDIR\${MAINBINARYNAME}.exe,0" "Open with ${PRODUCTNAME}" "$INSTDIR\${MAINBINARYNAME}.exe $\"%1$\""
    {{/each}}
  {{/each}}

  ; Register deep links
  {{#each deep_link_protocols as |protocol| ~}}
    WriteRegStr SHCTX "Software\Classes\\{{protocol}}" "URL Protocol" ""
    WriteRegStr SHCTX "Software\Classes\\{{protocol}}" "" "URL:${BUNDLEID} protocol"
    WriteRegStr SHCTX "Software\Classes\\{{protocol}}\DefaultIcon" "" "$\"$INSTDIR\${MAINBINARYNAME}.exe$\",0"
    WriteRegStr SHCTX "Software\Classes\\{{protocol}}\shell\open\command" "" "$\"$INSTDIR\${MAINBINARYNAME}.exe$\" $\"%1$\""
  {{/each}}

  ; Create uninstaller
  WriteUninstaller "$INSTDIR\uninstall.exe"

  ; Save $INSTDIR in registry for future updates
  WriteRegStr SHCTX "${MANUPRODUCTKEY}" "" $INSTDIR

  !if "${INSTALLMODE}" == "both"
    WriteRegStr SHCTX "${UNINSTKEY}" $MultiUser.InstallMode 1
  !endif

  ; Remove old main binary if renamed
  ReadRegStr $OldMainBinaryName SHCTX "${UNINSTKEY}" "MainBinaryName"
  ${If} $OldMainBinaryName != ""
  ${AndIf} $OldMainBinaryName != "${MAINBINARYNAME}.exe"
    Delete "$INSTDIR\$OldMainBinaryName"
  ${EndIf}

  WriteRegStr SHCTX "${UNINSTKEY}" "MainBinaryName" "${MAINBINARYNAME}.exe"

  ; Registry information for Windows Add or Remove Programs
  WriteRegStr SHCTX "${UNINSTKEY}" "DisplayName" "${PRODUCTNAME}"
  WriteRegStr SHCTX "${UNINSTKEY}" "DisplayIcon" "$\"$INSTDIR\${MAINBINARYNAME}.exe$\""
  WriteRegStr SHCTX "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr SHCTX "${UNINSTKEY}" "Publisher" "${MANUFACTURER}"
  WriteRegStr SHCTX "${UNINSTKEY}" "InstallLocation" "$\"$INSTDIR$\""
  WriteRegStr SHCTX "${UNINSTKEY}" "UninstallString" "$\"$INSTDIR\uninstall.exe$\""
  WriteRegDWORD SHCTX "${UNINSTKEY}" "NoModify" "1"
  WriteRegDWORD SHCTX "${UNINSTKEY}" "NoRepair" "1"

  ${GetSize} "$INSTDIR" "/M=uninstall.exe /S=0K /G=0" $0 $1 $2
  IntOp $0 $0 + ${ESTIMATEDSIZE}
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD SHCTX "${UNINSTKEY}" "EstimatedSize" "$0"

  !if "${HOMEPAGE}" != ""
    WriteRegStr SHCTX "${UNINSTKEY}" "URLInfoAbout" "${HOMEPAGE}"
    WriteRegStr SHCTX "${UNINSTKEY}" "URLUpdateInfo" "${HOMEPAGE}"
    WriteRegStr SHCTX "${UNINSTKEY}" "HelpLink" "${HOMEPAGE}"
  !endif

  ; Create or update Start Menu shortcut
  !insertmacro MUI_STARTMENU_WRITE_BEGIN Application
    Call CreateOrUpdateStartMenuShortcut
  !insertmacro MUI_STARTMENU_WRITE_END

  ; Refresh existing Desktop shortcut if migrating from legacy path or binary name
  ${If} ${FileExists} "$DESKTOP\${PRODUCTNAME}.lnk"
    Delete "$DESKTOP\${PRODUCTNAME}.lnk"
    CreateShortcut "$DESKTOP\${PRODUCTNAME}.lnk" "$INSTDIR\${MAINBINARYNAME}.exe"
  ${EndIf}

  ; Create desktop shortcut for silent and passive installers
  ${If} $PassiveMode = 1
  ${OrIf} ${Silent}
    Call CreateOrUpdateDesktopShortcut
  ${EndIf}

  !ifmacrodef NSIS_HOOK_POSTINSTALL
    !insertmacro NSIS_HOOK_POSTINSTALL
  !endif

  ${If} $PassiveMode = 1
    SetAutoClose true
  ${EndIf}
SectionEnd

Function .onInstSuccess
  ${If} $PassiveMode = 1
  ${OrIf} ${Silent}
    ${GetOptions} $CMDLINE "/R" $R0
    ${IfNot} ${Errors}
      ${GetOptions} $CMDLINE "/ARGS" $R0
      nsis_tauri_utils::RunAsUser "$INSTDIR\${MAINBINARYNAME}.exe" "$R0"
    ${EndIf}
  ${EndIf}
FunctionEnd

; ---------------------------------------------------------
; UNINSTALLER INITIALIZATION & CREDENTIAL CLEANUP HELPER
; ---------------------------------------------------------
Function un.onInit
  StrCpy $UninstallDataMode 0
  StrCpy $LegacyInstallDir ""
  StrCpy $UninstFinishSummary "${PRODUCTNAME} has been uninstalled from your computer."

  !insertmacro SetContext

  !if "${INSTALLMODE}" == "both"
    !insertmacro MULTIUSER_UNINIT
  !endif

  !insertmacro MUI_UNGETLANGUAGE

  ${GetOptions} $CMDLINE "/P" $PassiveMode
  ${IfNot} ${Errors}
    StrCpy $PassiveMode 1
  ${EndIf}

  ${GetOptions} $CMDLINE "/UPDATE" $UpdateMode
  ${IfNot} ${Errors}
    StrCpy $UpdateMode 1
  ${EndIf}
FunctionEnd

; Removes all saved AidenAssistant_* API keys & OAuth tokens from Windows Credential Manager
; using Win32 advapi32.dll (CredEnumerateW + CredDeleteW), 100% locale-independent & silent.
Function un.WipeSavedApiKeys
  DetailPrint "Removing saved API keys and OAuth tokens from Windows Credential Manager..."
  InitPluginsDir
  StrCpy $0 "$PLUGINSDIR\wipe_aiden_creds.ps1"
  FileOpen $1 "$0" w
  FileWrite $1 "$$code = @'$\r$\n"
  FileWrite $1 "using System;$\r$\n"
  FileWrite $1 "using System.Runtime.InteropServices;$\r$\n"
  FileWrite $1 "public class AidenCredCleaner {$\r$\n"
  FileWrite $1 "  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]$\r$\n"
  FileWrite $1 "  public struct CREDENTIAL {$\r$\n"
  FileWrite $1 "    public uint Flags; public uint Type; public string TargetName; public string Comment;$\r$\n"
  FileWrite $1 "    public System.Runtime.InteropServices.ComTypes.FILETIME LastWritten;$\r$\n"
  FileWrite $1 "    public uint CredentialBlobSize; public IntPtr CredentialBlob; public uint Persist;$\r$\n"
  FileWrite $1 "    public uint AttributeCount; public IntPtr Attributes; public string TargetAlias; public string UserName;$\r$\n"
  FileWrite $1 "  }$\r$\n"
  FileWrite $1 '  [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]$\r$\n'
  FileWrite $1 "  public static extern bool CredEnumerateW(IntPtr filter, uint flags, out uint count, out IntPtr pCredentials);$\r$\n"
  FileWrite $1 '  [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]$\r$\n'
  FileWrite $1 "  public static extern bool CredDeleteW(string target, uint type, uint flags);$\r$\n"
  FileWrite $1 '  [DllImport("advapi32.dll")]$\r$\n'
  FileWrite $1 "  public static extern void CredFree(IntPtr buffer);$\r$\n"
  FileWrite $1 "}$\r$\n"
  FileWrite $1 "'@$\r$\n"
  FileWrite $1 "Add-Type -TypeDefinition $$code$\r$\n"
  FileWrite $1 "[uint32]$$cnt = 0; $$ptr = [IntPtr]::Zero$\r$\n"
  FileWrite $1 "if ([AidenCredCleaner]::CredEnumerateW([IntPtr]::Zero, 0, [ref]$$cnt, [ref]$$ptr)) {$\r$\n"
  FileWrite $1 "  try {$\r$\n"
  FileWrite $1 "    for ($$i = 0; $$i -lt $$cnt; $$i++) {$\r$\n"
  FileWrite $1 "      $$cPtr = [Runtime.InteropServices.Marshal]::ReadIntPtr($$ptr, $$i * [IntPtr]::Size)$\r$\n"
  FileWrite $1 "      $$cred = [Runtime.InteropServices.Marshal]::PtrToStructure($$cPtr, [type][AidenCredCleaner+CREDENTIAL])$\r$\n"
  FileWrite $1 "      if ($$cred.TargetName -like '*AidenAssistant_*') {$\r$\n"
  FileWrite $1 "        [void][AidenCredCleaner]::CredDeleteW($$cred.TargetName, $$cred.Type, 0)$\r$\n"
  FileWrite $1 "      }$\r$\n"
  FileWrite $1 "    }$\r$\n"
  FileWrite $1 "  } finally { [AidenCredCleaner]::CredFree($$ptr) }$\r$\n"
  FileWrite $1 "}$\r$\n"
  FileClose $1

  nsExec::ExecToLog 'powershell.exe -NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File "$0"'
  Pop $2
  Delete "$0"
FunctionEnd

; ---------------------------------------------------------
; UNINSTALL SECTION
; ---------------------------------------------------------
Section Uninstall
  !ifmacrodef NSIS_HOOK_PREUNINSTALL
    !insertmacro NSIS_HOOK_PREUNINSTALL
  !endif

  ; 1. Detect & cleanly stop ALL running AIDEN processes before removing any files
  Call un.EnsureAidenStopped
  !insertmacro CheckIfAppIsRunning "$INSTDIR\${MAINBINARYNAME}.exe" "${PRODUCTNAME}"

  ; 2. Delete application binaries and resources
  DetailPrint "Removing ${PRODUCTNAME} files..."
  Delete "$INSTDIR\${MAINBINARYNAME}.exe"
  Delete "$INSTDIR\frontend.exe"

  {{#each resources}}
    Delete "$INSTDIR\\{{this.[1]}}"
  {{/each}}

  {{#each binaries}}
    Delete "$INSTDIR\\{{this}}"
  {{/each}}

  ; Remove entire sidecar directory cleanly (including any runtime __pycache__ files)
  RMDir /r "$INSTDIR\aiden-engine"

  ; Delete app associations
  {{#each file_associations as |association| ~}}
    {{#each association.ext as |ext| ~}}
      !insertmacro APP_UNASSOCIATE "{{ext}}" "{{or association.name ext}}"
    {{/each}}
  {{/each}}

  ; Delete deep links
  {{#each deep_link_protocols as |protocol| ~}}
    ReadRegStr $R7 SHCTX "Software\Classes\\{{protocol}}\shell\open\command" ""
    ${If} $R7 == "$\"$INSTDIR\${MAINBINARYNAME}.exe$\" $\"%1$\""
      DeleteRegKey SHCTX "Software\Classes\\{{protocol}}"
    ${EndIf}
  {{/each}}

  ; Delete uninstaller & program directory
  Delete "$INSTDIR\uninstall.exe"
  {{#each resources_ancestors}}
  RMDir /REBOOTOK "$INSTDIR\\{{this}}"
  {{/each}}
  RMDir "$INSTDIR"

  ; 3. Remove shortcuts and autostart if not updating
  ${If} $UpdateMode <> 1
    !insertmacro DeleteAppUserModelId

    !insertmacro MUI_STARTMENU_GETFOLDER Application $AppStartMenuFolder
    ${If} ${FileExists} "$SMPROGRAMS\$AppStartMenuFolder\${PRODUCTNAME}.lnk"
      !insertmacro UnpinShortcut "$SMPROGRAMS\$AppStartMenuFolder\${PRODUCTNAME}.lnk"
      Delete "$SMPROGRAMS\$AppStartMenuFolder\${PRODUCTNAME}.lnk"
      RMDir "$SMPROGRAMS\$AppStartMenuFolder"
    ${EndIf}
    ${If} ${FileExists} "$SMPROGRAMS\${PRODUCTNAME}.lnk"
      !insertmacro UnpinShortcut "$SMPROGRAMS\${PRODUCTNAME}.lnk"
      Delete "$SMPROGRAMS\${PRODUCTNAME}.lnk"
    ${EndIf}

    ${If} ${FileExists} "$DESKTOP\${PRODUCTNAME}.lnk"
      !insertmacro UnpinShortcut "$DESKTOP\${PRODUCTNAME}.lnk"
      Delete "$DESKTOP\${PRODUCTNAME}.lnk"
    ${EndIf}

    DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "${PRODUCTNAME}"
  ${EndIf}

  ; 4. Remove Add/Remove Programs registry entry
  !if "${INSTALLMODE}" == "both"
    DeleteRegKey SHCTX "${UNINSTKEY}"
  !else if "${INSTALLMODE}" == "perMachine"
    DeleteRegKey HKLM "${UNINSTKEY}"
  !else
    DeleteRegKey HKCU "${UNINSTKEY}"
  !endif

  ; 5. Handle user data & API keys according to the user's selected mode
  ${If} $UpdateMode <> 1
    ${If} $UninstallDataMode = 1
    ${OrIf} $UninstallDataMode = 2
      DetailPrint "Removing user data and legacy cache folders..."
      DeleteRegKey SHCTX "${MANUPRODUCTKEY}"
      DeleteRegKey /ifempty SHCTX "${MANUKEY}"
      DeleteRegValue HKCU "${MANUPRODUCTKEY}" "Installer Language"
      DeleteRegKey /ifempty HKCU "${MANUPRODUCTKEY}"
      DeleteRegKey /ifempty HKCU "${MANUKEY}"

      SetShellVarContext current
      ; Unified AIDEN data root (memories, preferences, search index, icon cache, webview/browser profile)
      RMDir /r "$LOCALAPPDATA\AIDEN"
      ; Clean up any legacy folders from older versions
      RMDir /r "$LOCALAPPDATA\AidenAssistant"
      RMDir /r "$LOCALAPPDATA\${BUNDLEID}"
      RMDir /r "$APPDATA\${BUNDLEID}"
      RMDir /r "$APPDATA\AidenAssistant"

      ${If} $UninstallDataMode = 2
        Call un.WipeSavedApiKeys
        StrCpy $UninstFinishSummary "${PRODUCTNAME}, all user data, and all saved API keys / OAuth tokens have been completely removed from your computer."
      ${Else}
        StrCpy $UninstFinishSummary "${PRODUCTNAME} and all user data have been removed from your computer.$\r$\n$\r$\nYour saved API keys and connected accounts were kept."
      ${EndIf}
    ${Else}
      StrCpy $UninstFinishSummary "${PRODUCTNAME} has been removed from your computer.$\r$\n$\r$\nYour memories, preferences, and saved API keys were kept so you can reinstall anytime."
    ${EndIf}
  ${EndIf}

  !ifmacrodef NSIS_HOOK_POSTUNINSTALL
    !insertmacro NSIS_HOOK_POSTUNINSTALL
  !endif

  ${If} $PassiveMode = 1
  ${OrIf} $UpdateMode = 1
    SetAutoClose true
  ${EndIf}
SectionEnd

; ---------------------------------------------------------
; UTILITY FUNCTIONS
; ---------------------------------------------------------
Function RestorePreviousInstallLocation
  ReadRegStr $4 SHCTX "${MANUPRODUCTKEY}" ""
  ${If} $4 != ""
    ; If previously installed in the legacy %LOCALAPPDATA%\AIDEN Assistant root,
    ; migrate cleanly to %LOCALAPPDATA%\Programs\AIDEN Assistant and clean up the old path.
    ${If} $4 == "$LOCALAPPDATA\${PRODUCTNAME}"
      StrCpy $LegacyInstallDir "$4"
    ${Else}
      StrCpy $INSTDIR "$4"
    ${EndIf}
  ${EndIf}
FunctionEnd

Function Skip
  Abort
FunctionEnd

Function SkipIfPassive
  ${IfThen} $PassiveMode = 1 ${|} Abort ${|}
FunctionEnd

Function un.SkipIfPassiveOrUpdate
  ${If} $PassiveMode = 1
  ${OrIf} $UpdateMode = 1
    Abort
  ${EndIf}
FunctionEnd

Function CreateOrUpdateStartMenuShortcut
  ${If} $WixMode = 0
    ${If} $NoShortcutMode = 1
      Return
    ${EndIf}
  ${EndIf}

  !if "${STARTMENUFOLDER}" != ""
    CreateDirectory "$SMPROGRAMS\$AppStartMenuFolder"
    Delete "$SMPROGRAMS\$AppStartMenuFolder\${PRODUCTNAME}.lnk"
    CreateShortcut "$SMPROGRAMS\$AppStartMenuFolder\${PRODUCTNAME}.lnk" "$INSTDIR\${MAINBINARYNAME}.exe"
    !insertmacro SetLnkAppUserModelId "$SMPROGRAMS\$AppStartMenuFolder\${PRODUCTNAME}.lnk"
  !else
    Delete "$SMPROGRAMS\${PRODUCTNAME}.lnk"
    CreateShortcut "$SMPROGRAMS\${PRODUCTNAME}.lnk" "$INSTDIR\${MAINBINARYNAME}.exe"
    !insertmacro SetLnkAppUserModelId "$SMPROGRAMS\${PRODUCTNAME}.lnk"
  !endif
FunctionEnd

Function CreateOrUpdateDesktopShortcut
  ${If} $WixMode = 0
    ${If} $NoShortcutMode = 1
      Return
    ${EndIf}
  ${EndIf}

  Delete "$DESKTOP\${PRODUCTNAME}.lnk"
  CreateShortcut "$DESKTOP\${PRODUCTNAME}.lnk" "$INSTDIR\${MAINBINARYNAME}.exe"
FunctionEnd

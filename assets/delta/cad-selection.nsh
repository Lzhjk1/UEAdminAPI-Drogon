; 共享 CAD 选择逻辑：主安装器与 tests/installer 共用，避免两套实现漂移。
; 调用方需先声明 13 个 SEC_CAD_* Section 与 CADForceMode 变量；
; 支持包目录缺失时，用 HAVE_CAD_* 控制对应 Section 声明与宏调用。

Var /GLOBAL CADSelCount
Var /GLOBAL CADFindRest
Var /GLOBAL CADFindToken
Var /GLOBAL CADFindPos
Var /GLOBAL CADFindChar
!ifndef CAD_TEST_LOGIC
Var /GLOBAL CADNoneConfirm
!endif

!macro CAD_SECTION_FLAGS SEC VAR
  ${If} ${VAR} == "1"
    SectionSetFlags ${SEC} ${SF_SELECTED}
  ${Else}
    SectionSetFlags ${SEC} 0
  ${EndIf}
!macroend

!macro CAD_SECTION_READ SEC VAR
  SectionGetFlags ${SEC} $0
  IntOp $0 $0 & ${SF_SELECTED}
  ${If} $0 != 0
    StrCpy ${VAR} "1"
    IntOp $CADSelCount $CADSelCount + 1
  ${Else}
    StrCpy ${VAR} "0"
  ${EndIf}
!macroend

!macro CAD_MARK_DETECTED SEC VAR LABEL
  ${If} ${VAR} == "1"
    SectionSetText ${SEC} "${LABEL}  [已检测到]"
  ${EndIf}
!macroend


; 逐包列表参数：/CAD=acad2020x64,zrx2026x64（逗号分隔，忽略大小写不处理）
!macro CAD_LIST_TOKEN TOKEN VAR
  ${If} $CADFindToken == "${TOKEN}"
    StrCpy ${VAR} "1"
  ${EndIf}
!macroend

Function ApplyCadList
  StrCpy $CADPKG_AUTOCAD_2007_WIN32 "0"
  StrCpy $CADPKG_AUTOCAD_2010_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2013_WIN32 "0"
  StrCpy $CADPKG_AUTOCAD_2013_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2015_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2019_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2021_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2026_X64 "0"
  StrCpy $CADPKG_ZWCAD_2019_WIN32 "0"
  StrCpy $CADPKG_ZWCAD_2020_WIN32 "0"
  StrCpy $CADPKG_ZWCAD_2026_X64 "0"
  StrCpy $CADPKG_GSTARCAD_2019_WIN32 "0"
  StrCpy $CADPKG_GSTARCAD_2020_WIN32 "0"
  StrCpy $CADPKG_GSTARCAD_2026_X64 "0"
  StrCpy $CADFindRest $CADForceMode
  CadListLoop:
    StrCmp $CADFindRest "" CadListDone
    StrCpy $CADFindPos 0
    CadListScan:
      StrCpy $CADFindChar $CADFindRest 1 $CADFindPos
      ${If} $CADFindChar == ""
      ${OrIf} $CADFindChar == ","
        Goto CadListExtract
      ${EndIf}
      IntOp $CADFindPos $CADFindPos + 1
      Goto CadListScan
    CadListExtract:
    StrCpy $CADFindToken $CADFindRest $CADFindPos
  !insertmacro CAD_LIST_TOKEN "acad2007x86" $CADPKG_AUTOCAD_2007_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2008x86" $CADPKG_AUTOCAD_2007_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2009x86" $CADPKG_AUTOCAD_2007_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2007" $CADPKG_AUTOCAD_2007_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2008" $CADPKG_AUTOCAD_2007_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2009" $CADPKG_AUTOCAD_2007_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2010x64" $CADPKG_AUTOCAD_2010_X64

  !insertmacro CAD_LIST_TOKEN "acad2011x64" $CADPKG_AUTOCAD_2010_X64

  !insertmacro CAD_LIST_TOKEN "acad2012x64" $CADPKG_AUTOCAD_2010_X64

  !insertmacro CAD_LIST_TOKEN "acad2010" $CADPKG_AUTOCAD_2010_X64

  !insertmacro CAD_LIST_TOKEN "acad2011" $CADPKG_AUTOCAD_2010_X64

  !insertmacro CAD_LIST_TOKEN "acad2012" $CADPKG_AUTOCAD_2010_X64

  !insertmacro CAD_LIST_TOKEN "acad2013x86" $CADPKG_AUTOCAD_2013_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2014x86" $CADPKG_AUTOCAD_2013_WIN32

  !insertmacro CAD_LIST_TOKEN "acad2013x64" $CADPKG_AUTOCAD_2013_X64

  !insertmacro CAD_LIST_TOKEN "acad2014x64" $CADPKG_AUTOCAD_2013_X64

  !insertmacro CAD_LIST_TOKEN "acad2013" $CADPKG_AUTOCAD_2013_X64

  !insertmacro CAD_LIST_TOKEN "acad2014" $CADPKG_AUTOCAD_2013_X64

  !insertmacro CAD_LIST_TOKEN "acad2015x64" $CADPKG_AUTOCAD_2015_X64

  !insertmacro CAD_LIST_TOKEN "acad2016x64" $CADPKG_AUTOCAD_2015_X64

  !insertmacro CAD_LIST_TOKEN "acad2015" $CADPKG_AUTOCAD_2015_X64

  !insertmacro CAD_LIST_TOKEN "acad2016" $CADPKG_AUTOCAD_2015_X64

  !insertmacro CAD_LIST_TOKEN "acad2019x64" $CADPKG_AUTOCAD_2019_X64

  !insertmacro CAD_LIST_TOKEN "acad2020x64" $CADPKG_AUTOCAD_2019_X64

  !insertmacro CAD_LIST_TOKEN "acad2019" $CADPKG_AUTOCAD_2019_X64

  !insertmacro CAD_LIST_TOKEN "acad2020" $CADPKG_AUTOCAD_2019_X64

  !insertmacro CAD_LIST_TOKEN "acad2021x64" $CADPKG_AUTOCAD_2021_X64

  !insertmacro CAD_LIST_TOKEN "acad2021" $CADPKG_AUTOCAD_2021_X64





  !insertmacro CAD_LIST_TOKEN "zwcad2019" $CADPKG_ZWCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "zrx2019" $CADPKG_ZWCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "zwcad2019x86" $CADPKG_ZWCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "zrx2019x86" $CADPKG_ZWCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "zwcad2020" $CADPKG_ZWCAD_2020_WIN32

  !insertmacro CAD_LIST_TOKEN "zrx2020" $CADPKG_ZWCAD_2020_WIN32

  !insertmacro CAD_LIST_TOKEN "zwcad2020x86" $CADPKG_ZWCAD_2020_WIN32

  !insertmacro CAD_LIST_TOKEN "zrx2020x86" $CADPKG_ZWCAD_2020_WIN32





  !insertmacro CAD_LIST_TOKEN "gstar2019" $CADPKG_GSTARCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "grx2019" $CADPKG_GSTARCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "gstar2019x86" $CADPKG_GSTARCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "grx2019x86" $CADPKG_GSTARCAD_2019_WIN32

  !insertmacro CAD_LIST_TOKEN "gstar2020" $CADPKG_GSTARCAD_2020_WIN32

  !insertmacro CAD_LIST_TOKEN "grx2020" $CADPKG_GSTARCAD_2020_WIN32

  !insertmacro CAD_LIST_TOKEN "gstar2020x86" $CADPKG_GSTARCAD_2020_WIN32

  !insertmacro CAD_LIST_TOKEN "grx2020x86" $CADPKG_GSTARCAD_2020_WIN32




    IntOp $CADFindPos $CADFindPos + 1
    StrCpy $CADFindRest $CADFindRest 4096 $CADFindPos
    Goto CadListLoop
  CadListDone:
FunctionEnd


; 方案 B：组件页前的“选择方式”页（仅已检测/全部/暂不安装/手动）
Var /GLOBAL CADModeChoice
Var /GLOBAL CADSkipComponents
!ifndef CAD_TEST_LOGIC
Var /GLOBAL CADModeFoundRadio
Var /GLOBAL CADModeAllRadio
Var /GLOBAL CADModeNoneRadio
Var /GLOBAL CADModeManualRadio
!endif

Function ApplyCadModeChoice
  StrCpy $CADSkipComponents "1"
  ${If} $CADModeChoice == "all"
    StrCpy $CADForceMode "all"
    Call ApplyCadDefaults
  ${ElseIf} $CADModeChoice == "none"
    StrCpy $CADForceMode "none"
    Call ApplyCadDefaults
  ${Else}
    ; found / manual：回到本机检测结果
    Call DetectCadPlatforms
    StrCpy $CADForceMode "auto"
    Call ApplyCadDefaults
    ${If} $CADModeChoice == "manual"
      StrCpy $CADSkipComponents "0"
    ${EndIf}
  ${EndIf}
FunctionEnd

!ifndef CAD_TEST_LOGIC
!include "nsDialogs.nsh"

Function CadModePageCreate
  ; 在线更新模式跳过本页，只保留安装进度页
  ${If} $UpdateMode == "1"
    Abort
  ${EndIf}
  !insertmacro MUI_HEADER_TEXT "选择 CAD 支持库" "选择安装方式；手动选择将进入组件页"
  nsDialogs::Create 1018
  ${If} $0 == error
    Abort
  ${EndIf}
  ${NSD_CreateLabel} 0 0 100% 20u "安装程序已检测本机 CAD 环境。请选择安装哪些支持库；之后可重跑安装程序补装。"
  Pop $0
  StrCpy $0 $CADDetectedList 4096 2
  ${NSD_CreateLabel} 0 20u 100% 30u "已检测到：$0"
  Pop $0
  ${NSD_CreateRadioButton} 0 52u 100% 20u "仅安装已检测到的（推荐）"
  Pop $CADModeFoundRadio
  ${NSD_CreateRadioButton} 0 72u 100% 20u "安装全部 CAD 支持库"
  Pop $CADModeAllRadio
  ${NSD_CreateRadioButton} 0 92u 100% 20u "暂不安装（只装启动器与非 CAD 功能）"
  Pop $CADModeNoneRadio
  ${NSD_CreateRadioButton} 0 112u 100% 20u "手动逐个选择…（进入组件页）"
  Pop $CADModeManualRadio
  ${If} $CADUnsupportedList != ""
    ${NSD_CreateLabel} 0 134u 100% 18u "不支持：$CADUnsupportedList"
    Pop $0
  ${EndIf}
  ${NSD_SetState} $CADModeFoundRadio ${BST_CHECKED}
  nsDialogs::Show
FunctionEnd

Function CadModePageLeave
  ${NSD_GetState} $CADModeAllRadio $0
  ${If} $0 == ${BST_CHECKED}
    StrCpy $CADModeChoice "all"
  ${Else}
    ${NSD_GetState} $CADModeNoneRadio $0
    ${If} $0 == ${BST_CHECKED}
      StrCpy $CADModeChoice "none"
    ${Else}
      ${NSD_GetState} $CADModeManualRadio $0
      ${If} $0 == ${BST_CHECKED}
        StrCpy $CADModeChoice "manual"
      ${Else}
        StrCpy $CADModeChoice "found"
      ${EndIf}
    ${EndIf}
  ${EndIf}
  Call ApplyCadModeChoice
FunctionEnd

Function CadComponentsPagePre
  ; 在线更新模式跳过本页，只保留安装进度页
  ${If} $UpdateMode == "1"
    Abort
  ${EndIf}
  ${If} $CADSkipComponents == "1"
    Abort
  ${EndIf}
FunctionEnd
!endif

; 按检测结果/强制模式设置组件页默认勾选
Function ApplyCadDefaults
  ${If} $CADForceMode == "none"
    StrCpy $CADPKG_AUTOCAD_2007_WIN32 "0"
    StrCpy $CADPKG_AUTOCAD_2010_X64 "0"
    StrCpy $CADPKG_AUTOCAD_2013_WIN32 "0"
    StrCpy $CADPKG_AUTOCAD_2013_X64 "0"
    StrCpy $CADPKG_AUTOCAD_2015_X64 "0"
    StrCpy $CADPKG_AUTOCAD_2019_X64 "0"
    StrCpy $CADPKG_AUTOCAD_2021_X64 "0"
    StrCpy $CADPKG_AUTOCAD_2026_X64 "0"
    StrCpy $CADPKG_ZWCAD_2019_WIN32 "0"
    StrCpy $CADPKG_ZWCAD_2020_WIN32 "0"
    StrCpy $CADPKG_ZWCAD_2026_X64 "0"
    StrCpy $CADPKG_GSTARCAD_2019_WIN32 "0"
    StrCpy $CADPKG_GSTARCAD_2020_WIN32 "0"
    StrCpy $CADPKG_GSTARCAD_2026_X64 "0"
  ${ElseIf} $CADForceMode == "all"
    StrCpy $CADPKG_AUTOCAD_2007_WIN32 "1"
    StrCpy $CADPKG_AUTOCAD_2010_X64 "1"
    StrCpy $CADPKG_AUTOCAD_2013_WIN32 "1"
    StrCpy $CADPKG_AUTOCAD_2013_X64 "1"
    StrCpy $CADPKG_AUTOCAD_2015_X64 "1"
    StrCpy $CADPKG_AUTOCAD_2019_X64 "1"
    StrCpy $CADPKG_AUTOCAD_2021_X64 "1"
    StrCpy $CADPKG_AUTOCAD_2026_X64 "1"
    StrCpy $CADPKG_ZWCAD_2019_WIN32 "1"
    StrCpy $CADPKG_ZWCAD_2020_WIN32 "1"
    StrCpy $CADPKG_ZWCAD_2026_X64 "1"
    StrCpy $CADPKG_GSTARCAD_2019_WIN32 "1"
    StrCpy $CADPKG_GSTARCAD_2020_WIN32 "1"
    StrCpy $CADPKG_GSTARCAD_2026_X64 "1"
  ${EndIf}
  ${If} $CADForceMode != "none"
  ${AndIf} $CADForceMode != "all"
  ${AndIf} $CADForceMode != "auto"
    Call ApplyCadList
  ${EndIf}
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2007X86} $CADPKG_AUTOCAD_2007_WIN32
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2010X64} $CADPKG_AUTOCAD_2010_X64
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2013X86} $CADPKG_AUTOCAD_2013_WIN32
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2013X64} $CADPKG_AUTOCAD_2013_X64
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2015X64} $CADPKG_AUTOCAD_2015_X64
  !ifdef HAVE_CAD_ACAD2019
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2019X64} $CADPKG_AUTOCAD_2019_X64
  !endif
  !ifdef HAVE_CAD_ACAD2021
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2021X64} $CADPKG_AUTOCAD_2021_X64
  !endif
  !ifdef HAVE_CAD_ACAD2026
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ACAD2026X64} $CADPKG_AUTOCAD_2026_X64
  !endif
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ZW2019X86} $CADPKG_ZWCAD_2019_WIN32
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ZW2020X86} $CADPKG_ZWCAD_2020_WIN32
  !ifdef HAVE_CAD_ZW2026
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_ZW2026X64} $CADPKG_ZWCAD_2026_X64
  !endif
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_GS2019X86} $CADPKG_GSTARCAD_2019_WIN32
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_GS2020X86} $CADPKG_GSTARCAD_2020_WIN32
  !ifdef HAVE_CAD_GS2026
  !insertmacro CAD_SECTION_FLAGS ${SEC_CAD_GS2026X64} $CADPKG_GSTARCAD_2026_X64
  !endif
FunctionEnd

; 组件页勾选结果回写为运行时开关（MainSection 按这些变量复制文件）
Function ComponentsPageLeave
  StrCpy $CADSelCount 0
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2007X86} $CADPKG_AUTOCAD_2007_WIN32
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2010X64} $CADPKG_AUTOCAD_2010_X64
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2013X86} $CADPKG_AUTOCAD_2013_WIN32
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2013X64} $CADPKG_AUTOCAD_2013_X64
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2015X64} $CADPKG_AUTOCAD_2015_X64
  !ifdef HAVE_CAD_ACAD2019
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2019X64} $CADPKG_AUTOCAD_2019_X64
  !endif
  !ifdef HAVE_CAD_ACAD2021
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2021X64} $CADPKG_AUTOCAD_2021_X64
  !endif
  !ifdef HAVE_CAD_ACAD2026
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ACAD2026X64} $CADPKG_AUTOCAD_2026_X64
  !endif
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ZW2019X86} $CADPKG_ZWCAD_2019_WIN32
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ZW2020X86} $CADPKG_ZWCAD_2020_WIN32
  !ifdef HAVE_CAD_ZW2026
  !insertmacro CAD_SECTION_READ ${SEC_CAD_ZW2026X64} $CADPKG_ZWCAD_2026_X64
  !endif
  !insertmacro CAD_SECTION_READ ${SEC_CAD_GS2019X86} $CADPKG_GSTARCAD_2019_WIN32
  !insertmacro CAD_SECTION_READ ${SEC_CAD_GS2020X86} $CADPKG_GSTARCAD_2020_WIN32
  !ifdef HAVE_CAD_GS2026
  !insertmacro CAD_SECTION_READ ${SEC_CAD_GS2026X64} $CADPKG_GSTARCAD_2026_X64
  !endif
  ; 允许全部不勾选（仅启动器/非 CAD 功能），首次离开组件页时确认一次
  !ifndef CAD_TEST_LOGIC
  ${If} $CADSelCount == 0
  ${AndIf} $CADForceMode == "auto"
  ${AndIf} $CADNoneConfirm != "1"
    StrCpy $CADNoneConfirm "1"
    MessageBox MB_YESNO|MB_ICONEXCLAMATION "未勾选任何 CAD 支持库，将只安装启动器与非 CAD 功能。$\r$\n装好 CAD 后重跑安装程序即可补装。$\r$\n$\r$\n确定继续吗？" IDYES CadNoneContinue
    Abort
    CadNoneContinue:
  ${EndIf}
  !endif
FunctionEnd

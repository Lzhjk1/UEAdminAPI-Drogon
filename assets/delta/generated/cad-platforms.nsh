; AUTO-GENERATED from AutoBuildPRX/cad-platforms.csv -- DO NOT EDIT.
; Regenerate: python AutoBuildPRX/gen_cad_platforms.py
; Used by AutoPDMS-project-setup.nsi: detection selects the CAD support packs
; that match the CAD hosts installed on this machine.

Var /GLOBAL CADDetectedList
Var /GLOBAL CADUnsupportedList

Var /GLOBAL CADPKG_AUTOCAD_2007_WIN32
Var /GLOBAL CADPKG_AUTOCAD_2010_X64
Var /GLOBAL CADPKG_AUTOCAD_2013_WIN32
Var /GLOBAL CADPKG_AUTOCAD_2013_X64
Var /GLOBAL CADPKG_AUTOCAD_2015_X64
Var /GLOBAL CADPKG_AUTOCAD_2019_X64
Var /GLOBAL CADPKG_AUTOCAD_2020_X64
Var /GLOBAL CADPKG_AUTOCAD_2021_X64
Var /GLOBAL CADPKG_AUTOCAD_2026_X64
Var /GLOBAL CADPKG_GSTARCAD_2019_WIN32
Var /GLOBAL CADPKG_GSTARCAD_2020_WIN32
Var /GLOBAL CADPKG_GSTARCAD_2026_X64
Var /GLOBAL CADPKG_ZWCAD_2019_WIN32
Var /GLOBAL CADPKG_ZWCAD_2020_WIN32
Var /GLOBAL CADPKG_ZWCAD_2026_X64

Function DetectCadPlatforms
  StrCpy $CADDetectedList ""
  StrCpy $CADUnsupportedList ""
  StrCpy $CADPKG_AUTOCAD_2007_WIN32 "0"
  StrCpy $CADPKG_AUTOCAD_2010_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2013_WIN32 "0"
  StrCpy $CADPKG_AUTOCAD_2013_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2015_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2019_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2020_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2021_X64 "0"
  StrCpy $CADPKG_AUTOCAD_2026_X64 "0"
  StrCpy $CADPKG_GSTARCAD_2019_WIN32 "0"
  StrCpy $CADPKG_GSTARCAD_2020_WIN32 "0"
  StrCpy $CADPKG_GSTARCAD_2026_X64 "0"
  StrCpy $CADPKG_ZWCAD_2019_WIN32 "0"
  StrCpy $CADPKG_ZWCAD_2020_WIN32 "0"
  StrCpy $CADPKG_ZWCAD_2026_X64 "0"

  ${If} ${RunningX64}
  ; acad2007 (AutoCAD 2007) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.0\ACAD-5001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.0\ACAD-5001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2007（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; acad2007 (AutoCAD 2007) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.0\ACAD-5001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.0\ACAD-5001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2007_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2007"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2008 (AutoCAD 2008) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.1\ACAD-6001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.1\ACAD-6001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2008（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; acad2008 (AutoCAD 2008) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.1\ACAD-6001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.1\ACAD-6001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2007_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2008"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2009 (AutoCAD 2009) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.2\ACAD-7001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.2\ACAD-7001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2009（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; acad2009 (AutoCAD 2009) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.2\ACAD-7001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R17.2\ACAD-7001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2007_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2009"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2010 (AutoCAD 2010) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.0\ACAD-8001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.0\ACAD-8001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2010_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2010"
  ${EndIf}
  ${EndIf}

  ; acad2010 (AutoCAD 2010) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.0\ACAD-8001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.0\ACAD-8001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2010（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2011 (AutoCAD 2011) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.1\ACAD-9001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.1\ACAD-9001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2010_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2011"
  ${EndIf}
  ${EndIf}

  ; acad2011 (AutoCAD 2011) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.1\ACAD-9001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.1\ACAD-9001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2011（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2012 (AutoCAD 2012) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.2\ACAD-A001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.2\ACAD-A001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2010_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2012"
  ${EndIf}
  ${EndIf}

  ; acad2012 (AutoCAD 2012) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.2\ACAD-A001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R18.2\ACAD-A001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2012（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2013 (AutoCAD 2013) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.0\ACAD-B001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.0\ACAD-B001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2013_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2013"
  ${EndIf}
  ${EndIf}

  ; acad2013 (AutoCAD 2013) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.0\ACAD-B001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.0\ACAD-B001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2013_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2013"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2014 (AutoCAD 2014) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.1\ACAD-D001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.1\ACAD-D001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2013_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2014"
  ${EndIf}
  ${EndIf}

  ; acad2014 (AutoCAD 2014) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.1\ACAD-D001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R19.1\ACAD-D001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2013_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2014"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2015 (AutoCAD 2015) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.0\ACAD-E001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.0\ACAD-E001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2015_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2015"
  ${EndIf}
  ${EndIf}

  ; acad2015 (AutoCAD 2015) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.0\ACAD-E001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.0\ACAD-E001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2015（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2016 (AutoCAD 2016) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.1\ACAD-F001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.1\ACAD-F001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2015_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2016"
  ${EndIf}
  ${EndIf}

  ; acad2016 (AutoCAD 2016) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.1\ACAD-F001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R20.1\ACAD-F001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2016（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2017 (AutoCAD 2017) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R21.0\ACAD-0001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R21.0\ACAD-0001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2017（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; acad2017 (AutoCAD 2017) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R21.0\ACAD-0001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R21.0\ACAD-0001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2017（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2018 (AutoCAD 2018) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R22.0\ACAD-1001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R22.0\ACAD-1001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2018（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; acad2018 (AutoCAD 2018) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R22.0\ACAD-1001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R22.0\ACAD-1001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2018（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2019 (AutoCAD 2019) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.0\ACAD-2001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.0\ACAD-2001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2019_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2019"
  ${EndIf}
  ${EndIf}

  ; acad2019 (AutoCAD 2019) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.0\ACAD-2001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.0\ACAD-2001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2019（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2020 (AutoCAD 2020) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.1\ACAD-3001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.1\ACAD-3001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2020_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2020"
  ${EndIf}
  ${EndIf}

  ; acad2020 (AutoCAD 2020) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.1\ACAD-3001:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R23.1\ACAD-3001:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2020（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2021 (AutoCAD 2021) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.0\ACAD-4101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.0\ACAD-4101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2021_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2021"
  ${EndIf}
  ${EndIf}

  ; acad2021 (AutoCAD 2021) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.0\ACAD-4101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.0\ACAD-4101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2021（位数不匹配）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2022 (AutoCAD 2022) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.1\ACAD-5101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.1\ACAD-5101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2022（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; acad2022 (AutoCAD 2022) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.1\ACAD-5101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.1\ACAD-5101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2022（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2023 (AutoCAD 2023) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.2\ACAD-6101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.2\ACAD-6101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2023（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; acad2023 (AutoCAD 2023) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.2\ACAD-6101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.2\ACAD-6101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2023（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2024 (AutoCAD 2024) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.3\ACAD-7101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.3\ACAD-7101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2024（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; acad2024 (AutoCAD 2024) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.3\ACAD-7101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R24.3\ACAD-7101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2024（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2025 (AutoCAD 2025) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.0\ACAD-8101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.0\ACAD-8101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2026_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2025"
  ${EndIf}
  ${EndIf}

  ; acad2025 (AutoCAD 2025) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.0\ACAD-8101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.0\ACAD-8101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2025（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; acad2026 (AutoCAD 2026) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.1\ACAD-9101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.1\ACAD-9101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADPKG_AUTOCAD_2026_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nAutoCAD 2026"
  ${EndIf}
  ${EndIf}

  ; acad2026 (AutoCAD 2026) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.1\ACAD-9101:804" "AcadLocation"
  ${If} $0 == ""
  ReadRegStr $0 HKLM "SOFTWARE\Autodesk\AutoCAD\R25.1\ACAD-9101:409" "AcadLocation"
  ${EndIf}
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nAutoCAD 2026（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2019 (ZWCAD 2019) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2019\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2019（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; zwcad2019 (ZWCAD 2019) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2019\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADPKG_ZWCAD_2019_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nZWCAD 2019"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2020 (ZWCAD 2020) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2020\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2020（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; zwcad2020 (ZWCAD 2020) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2020\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADPKG_ZWCAD_2020_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nZWCAD 2020"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2021 (ZWCAD 2021) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2021\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2021（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; zwcad2021 (ZWCAD 2021) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2021\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2021（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2022 (ZWCAD 2022) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2022\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2022（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; zwcad2022 (ZWCAD 2022) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2022\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2022（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2023 (ZWCAD 2023) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2023\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2023（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; zwcad2023 (ZWCAD 2023) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2023\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2023（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2024 (ZWCAD 2024) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2024\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2024（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; zwcad2024 (ZWCAD 2024) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2024\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2024（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2025 (ZWCAD 2025) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2025\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2025（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; zwcad2025 (ZWCAD 2025) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2025\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2025（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; zwcad2026 (ZWCAD 2026) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2026\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADPKG_ZWCAD_2026_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nZWCAD 2026"
  ${EndIf}
  ${EndIf}

  ; zwcad2026 (ZWCAD 2026) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\ZWSOFT\ZWCAD\2026\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nZWCAD 2026（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2019 (GstarCAD 2019) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R19\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2019（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; gstar2019 (GstarCAD 2019) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R19\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADPKG_GSTARCAD_2019_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nGstarCAD 2019"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2020 (GstarCAD 2020) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R20\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2020（位数不匹配）"
  ${EndIf}
  ${EndIf}

  ; gstar2020 (GstarCAD 2020) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R20\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADPKG_GSTARCAD_2020_WIN32 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nGstarCAD 2020"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2021 (GstarCAD 2021) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R21\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2021（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; gstar2021 (GstarCAD 2021) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R21\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2021（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2022 (GstarCAD 2022) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R22\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2022（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; gstar2022 (GstarCAD 2022) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R22\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2022（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2023 (GstarCAD 2023) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R23\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2023（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; gstar2023 (GstarCAD 2023) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R23\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2023（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2024 (GstarCAD 2024) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R24\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2024（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; gstar2024 (GstarCAD 2024) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R24\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2024（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2025 (GstarCAD 2025) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R25\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2025（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; gstar2025 (GstarCAD 2025) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R25\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2025（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2026 (GstarCAD 2026) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R26\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADPKG_GSTARCAD_2026_X64 "1"
    StrCpy $CADDetectedList "$CADDetectedList$\r$\nGstarCAD 2026"
  ${EndIf}
  ${EndIf}

  ; gstar2026 (GstarCAD 2026) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R26\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2026（暂不支持）"
  ${EndIf}

  ${If} ${RunningX64}
  ; gstar2027 (GstarCAD 2027) view=64
  StrCpy $0 ""
  SetRegView 64
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R27\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2027（暂不支持）"
  ${EndIf}
  ${EndIf}

  ; gstar2027 (GstarCAD 2027) view=32
  StrCpy $0 ""
  SetRegView 32
  ReadRegStr $0 HKLM "SOFTWARE\Gstarsoft\GStarCAD\R27\zh-CN" "LOCATION"
  ${If} $0 != ""
    StrCpy $CADUnsupportedList "$CADUnsupportedList$\r$\nGstarCAD 2027（暂不支持）"
  ${EndIf}

  SetRegView 32
FunctionEnd

AutoPDMS CAD 支持库说明

1. 已安装的 CAD 支持库位于安装目录下的 AutoCAD-*、ZWCAD-*、GstarCAD-* 子目录。
2. 如果之后安装了新的 CAD，重跑 AutoPDMS 安装程序即可补装匹配的支持库；已安装组件会保留。
3. 安装程序会自动检测本机 CAD，只预选匹配的支持库；也可以手动选择或全部不装。
4. 批量部署可静默运行：
   AutoPDMS 安装包.exe /S /CAD=auto
   AutoPDMS 安装包.exe /S /CAD=all
   AutoPDMS 安装包.exe /S /CAD=none
   AutoPDMS 安装包.exe /S /CAD=acad2020x64,zrx2026x64
5. 本次 CAD 检测与勾选结果记录在安装目录的 install_cad.log。

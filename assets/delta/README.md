# 差量自动生成资产

服务端在收到新的全量安装包后，用这些文件在本机解包比对并编译差量安装器。

## 文件清单

编译期必须全部存在，缺任何一个都会让 `makensis` 直接失败：

| 文件 | 用途 |
|---|---|
| `AutoPDMS-project-setup.nsi` | 主 NSIS 脚本（含 `DELTA_MODE` 分支） |
| `UESoftMYRMAgreement.txt` | 安装向导许可协议 |
| `cad-selection.nsh` | CAD 支持包选择页（被主脚本 `!include`） |
| `CAD-support-readme.txt` | 安装到目标目录的说明文件（被主脚本 `File` 引用） |
| `generated/cad-platforms.nsh` | CAD 平台检测代码（被主脚本 `!include`，由 `cad-platforms.csv` 生成） |

来源：与 ObjectPRX 打包侧 `AutoBuildPRX/` 下同名文件保持同步。修改打包侧 NSI 后必须同步到这里，
否则线上生成的差量安装器与全量包的安装段（注册表、快捷方式、-Post 重启、WorkPrj 初始化等）会不一致。

## 同步命令

在仓库同级目录执行：

```powershell
$src  = '..\ObjectPRX\AutoBuildPRX'
$dest = '.\assets\delta'

Copy-Item "$src\AutoPDMS-project-setup.nsi" $dest -Force
Copy-Item "$src\UESoftMYRMAgreement.txt"    $dest -Force
Copy-Item "$src\cad-selection.nsh"          $dest -Force
Copy-Item "$src\CAD-support-readme.txt"     $dest -Force

New-Item -ItemType Directory -Force -Path "$dest\generated" | Out-Null
Copy-Item "$src\generated\cad-platforms.nsh" "$dest\generated\" -Force
```

同步后校验生成物是否与 CSV 一致（在 ObjectPRX 目录执行，退出码 0 表示最新）：

```powershell
python AutoBuildPRX\gen_cad_platforms.py --check
```

## 路径分隔符约定

主脚本被 Linux 容器里的 `makensis` 编译，**所有引用本目录文件的路径必须用正斜杠**：

```nsis
!include "${__FILEDIR__}/generated/cad-platforms.nsh"   ; 正确
!include "${__FILEDIR__}\generated\cad-platforms.nsh"   ; 错误：Linux 下会当成文件名的一部分
```

反斜杠写法在 Windows 本机打包时能通过，但在服务端编译会报
`!include: could not find: "/opt/ueadmin/assets/\generated\cad-platforms.nsh"`。

## 运行时依赖

见 `build_docker/Dockerfile.run`：官方 `7-Zip 26.x`（`/usr/local/bin/7z`，解包 NSIS 安装器）、
`nsis`（`makensis` 编译 Windows 安装器）。Ubuntu 22.04 自带的 p7zip 16.02 无法正确解出
NSIS-3 中文文件名，不要换回去。

工具路径与资产目录可在 `config.yaml` 的 `Installer.DeltaAssetsDir / SevenZipPath / MakensisPath` 覆盖。

## 编码

- `AutoPDMS-project-setup.nsi`：**UTF-16 LE with BOM**（`FF FE`）。改成 UTF-8 会让 `makensis` 在第 5 行报错。
- 其余 `.nsh` / `.txt`：UTF-8 with BOM。

## 自动差量配置要点

上传新全量包时，后台会按 `Installer.DeltaAuto` 自动排队生成“上一发布版本 → 新版本”的差量包，全量发布会带动差量一起生效。部署时检查：

- `Installer.DeltaAuto: true`，且 `Installer.DeltaAssetsDir` 指向包含本目录文件的容器内路径。
- `Installer.DeltaTempDir` 必须配置为**绝对路径**（如 `/mnt/project/ueadmin-api-drogon/uploads/delta-tmp`）。相对路径会让 `!include "${DELTA_INCLUDE}"` 按 NSI 脚本所在目录解析而找不到 `delta_files.nsh`；服务端应保持可写且与 `/srv/ue-installers` 同一块大盘。
- `Installer.MakensisPath` 指向容器内真实可执行的 `makensis`（如 `/usr/bin/makensis`），可用 `GET /api/admin/update/delta/health` 检查 `ok: true`。
- `Installer.DeltaForceGroups` 为整组强制随全量替换的目录前缀（逗号分隔），命中这些前缀的改动不进入差量；默认值见 `services/DeltaBuilder.cc` 的 `ForceGroups`。

#include "DeltaBuilder.h"

#include <drogon/drogon.h>

#include "utils/ApiErrorCodes.h"

#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#else
#include <windows.h>
#endif

using namespace drogon;
using namespace UEAdminAPI;
using namespace UEAdminAPI::utils;

namespace UEAdminAPI {
namespace Services {

namespace {

namespace fs = std::filesystem;

struct FileEntry
{
    std::string path;      // 安装相对路径，反斜杠
    int64_t size = 0;
    std::string sha256;
};

struct JobResult
{
    enum Status { Done = 2, Failed = 3, Skipped = 4 };
};

// ---------- 配置 ----------

bool AutoEnabled()
{
    const auto &cfg = drogon::app().getCustomConfig();
    if (cfg.isMember("Installer") && cfg["Installer"].isObject())
    {
        const auto &node = cfg["Installer"]["DeltaAuto"];
        if (node.isBool())
        {
            return node.asBool();
        }
    }
    return true;
}

std::string ConfigString(const char *key, const std::string &fallback)
{
    const auto &cfg = drogon::app().getCustomConfig();
    if (cfg.isMember("Installer") && cfg["Installer"].isObject())
    {
        const auto &node = cfg["Installer"][key];
        if (node.isString() && !node.asString().empty())
        {
            return node.asString();
        }
    }
    return fallback;
}

std::string StoreDir()
{
    return ConfigString("StoreDir", "./installers");
}

std::string AssetsDir()
{
    const std::string configured = ConfigString("DeltaAssetsDir", "");
    if (!configured.empty())
    {
        return configured;
    }
    std::error_code ec;
    if (fs::exists("./assets/delta/AutoPDMS-project-setup.nsi", ec))
    {
        return "./assets/delta";
    }
    return "/opt/ueadmin/assets";
}

std::string SevenZipPath() { return ConfigString("SevenZipPath", "7z"); }
std::string MakensisPath() { return ConfigString("MakensisPath", "makensis"); }

std::vector<std::string> ForceGroups(const std::string &product)
{
    const std::string configured = ConfigString(
        product == "ueaicad" ? "DeltaForceGroupsUeAiCad" : "DeltaForceGroups",
        product == "ueaicad"
            ? "resources\\python"
            : "project\\UHS\\UHS000,PHSPrjDB,AI\\MCP\\python");
    std::vector<std::string> groups;
    std::stringstream ss(configured);
    std::string item;
    while (std::getline(ss, item, ','))
    {
        if (!item.empty())
        {
            groups.push_back(item);
        }
    }
    return groups;
}

fs::path DeltaTempBase()
{
    std::string tempBase = ConfigString("DeltaTempDir", "");
    if (tempBase.empty())
    {
        if (const char *env = std::getenv("UEADMIN_DELTA_TEMP_DIR"))
        {
            tempBase = env;
        }
    }
    return tempBase.empty() ? fs::temp_directory_path() : fs::path(tempBase);
}

// 清理崩溃/重启遗留的解包目录（每份约 8GB，只清 24 小时前的）
void CleanupStaleWorkDirs()
{
    std::error_code ec;
    const fs::path base = DeltaTempBase();
    if (!fs::is_directory(base, ec))
    {
        return;
    }
    const auto now = fs::file_time_type::clock::now();
    for (auto it = fs::directory_iterator(base, ec); it != fs::directory_iterator();
         it.increment(ec))
    {
        if (ec)
        {
            ec.clear();
            continue;
        }
        const std::string name = it->path().filename().string();
        if (name.rfind("ueap-delta-", 0) != 0)
        {
            continue;
        }
        std::error_code timeEc;
        const auto written = fs::last_write_time(it->path(), timeEc);
        if (timeEc)
        {
            continue;
        }
        if (now - written > std::chrono::hours(24))
        {
            std::error_code rmEc;
            fs::remove_all(it->path(), rmEc);
            LOG_INFO << "清理遗留差量解包目录: " << it->path().string();
        }
    }
}

// ---------- 通用工具 ----------

std::string Quote(const std::string &text)
{
#ifdef _WIN32
    return "\"" + text + "\"";
#else
    std::string out = "'";
    for (char ch : text)
    {
        if (ch == '\'')
        {
            out += "'\\''";
        }
        else
        {
            out += ch;
        }
    }
    out += "'";
    return out;
#endif
}

std::string NicePrefix()
{
#ifdef _WIN32
    return std::string();
#else
    return "nice -n 10 ";   // 解包/编译不要和 API 抢满 CPU
#endif
}

#ifdef _WIN32
// Windows 下不能用 _popen 跑带空格的工具路径：
// _popen 会把整条命令再包一层引号交给 cmd /c，cmd 剥掉最外层引号后
// 路径从第一个空格处断开（'C:\Program' is not recognized），
// 且 _popen 只接 stdout，cmd 的错误在 stderr，导致报错信息全空。
// 这里直接 CreateProcess + 合并 stdout/stderr。
int RunCommandWin(const std::string &command, std::string &output)
{
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;

    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
    {
        output = "创建管道失败";
        return -1;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    std::string cmdline = command;
    const BOOL started = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writePipe);
    if (!started)
    {
        CloseHandle(readPipe);
        output = "启动进程失败: " + std::to_string(GetLastError());
        return -1;
    }

    char buffer[4096];
    DWORD readBytes = 0;
    while (ReadFile(readPipe, buffer, sizeof(buffer), &readBytes, nullptr) && readBytes > 0)
    {
        if (output.size() < 32 * 1024)
        {
            output.append(buffer, readBytes);
        }
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(readPipe);
    return static_cast<int>(exitCode);
}
#endif

int RunCommand(const std::string &command, std::string &output)
{
#ifdef _WIN32
    return RunCommandWin(command, output);
#else
    FILE *pipe = popen(command.c_str(), "r");
    if (pipe == nullptr)
    {
        output = "启动进程失败";
        return -1;
    }
    char buffer[4096];
    size_t total = 0;
    while (true)
    {
        const size_t readBytes = fread(buffer, 1, sizeof(buffer), pipe);
        if (readBytes == 0)
        {
            break;
        }
        total += readBytes;
        if (output.size() < 32 * 1024)
        {
            output.append(buffer, readBytes);
        }
    }
    const int rc = pclose(pipe);
    return (WIFEXITED(rc) ? WEXITSTATUS(rc) : -1);
#endif
}

std::string Sha256FileHex(const fs::path &path, int64_t &outSize)
{
    std::ifstream in(path, std::ios::binary);
    outSize = 0;
    if (!in)
    {
        return std::string();
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == nullptr)
    {
        return std::string();
    }
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1)
    {
        EVP_MD_CTX_free(ctx);
        return std::string();
    }
    std::vector<char> buffer(1024 * 1024);
    while (in)
    {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize readBytes = in.gcount();
        if (readBytes > 0)
        {
            EVP_DigestUpdate(ctx, buffer.data(), static_cast<size_t>(readBytes));
            outSize += readBytes;
        }
    }
    unsigned char digest[EVP_MAX_MD_SIZE] = {0};
    unsigned int digestLen = 0;
    const bool ok = EVP_DigestFinal_ex(ctx, digest, &digestLen) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok)
    {
        return std::string();
    }
    static const char *kHex = "0123456789abcdef";
    std::string out;
    out.reserve(digestLen * 2);
    for (unsigned int i = 0; i < digestLen; ++i)
    {
        out.push_back(kHex[digest[i] >> 4]);
        out.push_back(kHex[digest[i] & 0x0F]);
    }
    return out;
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string ToBackslash(std::string text)
{
    std::replace(text.begin(), text.end(), '/', '\\');
    return text;
}

// NSIS 字符串转义：$ -> $$，路径分隔符转反斜杠
std::string NsisText(std::string text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (char ch : text)
    {
        if (ch == '$')
        {
            out += "$$";
        }
        else if (ch == '/')
        {
            out += '\\';
        }
        else
        {
            out += ch;
        }
    }
    return out;
}

std::string ParentDir(const std::string &rel)
{
    const auto pos = rel.find_last_of('\\');
    return (pos == std::string::npos) ? std::string() : rel.substr(0, pos);
}

std::string LeafName(const std::string &rel)
{
    const auto pos = rel.find_last_of('\\');
    return (pos == std::string::npos) ? rel : rel.substr(pos + 1);
}

// 取相对路径里的第一层目录名（"AutoCAD-2013-Win32\APMenu10.arx" -> "AutoCAD-2013-Win32"）。
// 没有目录分隔符时返回空串（即根目录文件）。
std::string DirPart(const std::string &rel)
{
    const auto pos = rel.find_last_of('\\');
    return (pos == std::string::npos) ? std::string() : rel.substr(0, pos);
}

std::string NowText()
{
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[32] = {0};
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
    return text;
}

// ---------- 清单 ----------

// electron-builder 的全量安装器外层是 NSIS 壳，应用文件在 $PLUGINSDIR\app-*.7z；
// 差量比对必须针对应用树，不能把壳文件当成安装内容。
bool ExtractElectronPayload(const std::string &sevenZip, const fs::path &root, std::string &err)
{
    std::error_code ec;
    fs::path archive;
    const fs::path plugins = root / "$PLUGINSDIR";
    const fs::path direct[] = {
        plugins / "app-64.7z",
        plugins / "app-32.7z",
        plugins / "app.7z"
    };
    for (const auto &candidate : direct)
    {
        if (fs::is_regular_file(candidate, ec))
        {
            archive = candidate;
            break;
        }
    }
    if (archive.empty() && fs::is_directory(plugins, ec))
    {
        for (const auto &entry : fs::directory_iterator(plugins, ec))
        {
            if (ec || !entry.is_regular_file(ec))
            {
                ec.clear();
                continue;
            }
            const std::string name = Lower(entry.path().filename().string());
            if (name.rfind("app-", 0) == 0 && name.size() > 4 &&
                name.compare(name.size() - 4, 4, ".7z") == 0)
            {
                archive = entry.path();
                break;
            }
        }
    }
    LOG_INFO << "Delta payload: root=" << root.string()
             << " archive=" << (archive.empty() ? "(none)" : archive.string());
    if (archive.empty())
    {
        return true; // PDMS 安装器没有内层应用包
    }
    std::string output;
    const int rc = RunCommand(NicePrefix() + Quote(sevenZip) + " x -y -o" +
                              Quote(root.string()) + " " + Quote(archive.string()), output);
    LOG_INFO << "Delta payload extract rc=" << rc << " output=" << output.substr(0, 200);
    if (rc != 0)
    {
        err = "解包 Electron 应用层失败: " + output.substr(0, 500);
        return false;
    }
    return true;
}

bool CollectManifest(const fs::path &root, std::vector<FileEntry> &out, std::string &err)
{
    std::error_code ec;
    if (!fs::is_directory(root, ec))
    {
        err = "安装树目录不存在: " + root.string();
        return false;
    }
    out.clear();
    for (auto it = fs::recursive_directory_iterator(
             root, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (ec)
        {
            ec.clear();
            continue;
        }
        if (!it->is_regular_file(ec) || ec)
        {
            ec.clear();
            continue;
        }
        std::string rel = ToBackslash(fs::relative(it->path(), root, ec).generic_string());
        if (ec)
        {
            ec.clear();
            continue;
        }
        if (rel.rfind("$PLUGINSDIR\\", 0) == 0 || rel == "$PLUGINSDIR")
        {
            continue;
        }
        if (rel == "uninst.exe")
        {
            continue;
        }
        if (rel.rfind("$R0\\", 0) == 0 || rel == "$R0")
        {
            continue;
        }
        const std::string lowerLeaf = Lower(LeafName(rel));
        if (lowerLeaf.size() > 4 && lowerLeaf.rfind("uninstall", 0) == 0 &&
            lowerLeaf.compare(lowerLeaf.size() - 4, 4, ".exe") == 0)
        {
            continue;
        }
        if (lowerLeaf.size() >= 4 &&
            (lowerLeaf.compare(lowerLeaf.size() - 4, 4, ".ldb") == 0 ||
             lowerLeaf.compare(lowerLeaf.size() - 4, 4, ".dwl") == 0))
        {
            continue;
        }
        if (lowerLeaf.find(".bak") != std::string::npos)
        {
            continue;
        }
        int64_t size = 0;
        const std::string sha = Sha256FileHex(it->path(), size);
        if (sha.empty())
        {
            err = "计算文件 sha256 失败: " + it->path().string();
            return false;
        }
        out.push_back(FileEntry{rel, size, sha});
    }
    std::sort(out.begin(), out.end(), [](const FileEntry &lhs, const FileEntry &rhs) {
        return Lower(lhs.path) < Lower(rhs.path);
    });
    return true;
}

bool InForceGroup(const std::string &rel, const std::vector<std::string> &groups)
{
    const std::string key = Lower(rel);
    for (const auto &group : groups)
    {
        const std::string prefix = Lower(group);
        if (key == prefix || key.rfind(prefix + "\\", 0) == 0)
        {
            return true;
        }
    }
    return false;
}

// 基线校验样本的选择规则。
//
// 背景：客户端 DeltaPrecheck 会逐个校验这些文件，只要有一个"缺失"就判定本地
// 不是干净基线，直接回落全量包（UpdateChecker.cpp 的 GetFileAttributes 分支）。
// 而客户是分平台安装的 —— 只装 AutoCAD 2007 的客户，硬盘上根本没有
// AutoCAD-2013-Win32\APHSCommand10.arx。
//
// 旧实现只按文件名匹配、不限目录，于是 20 个样本里 19 个落在平台专属目录
// （2007/2010/2013/2015 各一份），只装部分平台的客户必然预检失败，
// 永远拿不到差量包。这里改为按目录分层取样：
//   1、根目录：APPDMSLogin10.exe 等，所有安装都有
//   2、CPP-2005-Win32：核心程序目录，所有安装必带，269 个文件
//   3、最后才用平台专属目录兜底，且每个文件名只取一份
std::vector<FileEntry> PickBaseFiles(const std::vector<FileEntry> &base)
{
    static const char *kCandidates[] = {
        "DllLogin10.dll", "APPDMSLogin10.exe", "APAdminUI10.exe", "APAIKernel10.dll",
        "ThirdPartyLoginReturn10.exe", "APHSCommand10.arx", "APMenu10.arx",
        "APHSCalBridge10.dll", "APDomainFrame10.dll", "APDataBaseDriver10.dll",
        "UEAI Studio.exe", "app.asar", "icudtl.dat", "ffmpeg.dll"};

    // 目录是否属于平台专属（AutoCAD-xxxx / ZWCAD-xxxx / GstarCAD-xxxx ...）。
    // 这类目录客户可能整个没装，不能作为基线样本来源。
    auto isPlatformDir = [](const std::string &dir) -> bool
    {
        const std::string lower = Lower(dir);
        return lower.rfind("autocad-", 0) == 0 || lower.rfind("zwcad-", 0) == 0 ||
               lower.rfind("gstarcad-", 0) == 0 || lower.rfind("gcad-", 0) == 0;
    };

    auto candidateName = [&](const std::string &leaf) -> bool
    {
        const std::string lowerLeaf = Lower(leaf);
        for (const char *candidate : kCandidates)
        {
            if (lowerLeaf == Lower(candidate))
            {
                return true;
            }
        }
        return false;
    };

    std::vector<FileEntry> roots;     // 根目录
    std::vector<FileEntry> core;      // CPP-2005-Win32 等核心目录
    std::vector<FileEntry> platform;  // 平台专属目录（兜底）
    std::set<std::string> platformSeen;  // 平台目录里同名文件只取一份

    // 核心目录里的自有模块（AP*/DllLogin*/UE*）同样是所有安装必带的，
    // 在候选名单凑不满 20 个时用它们补足，避免退回去用平台专属文件。
    auto coreModuleLike = [](const std::string &leaf) -> bool
    {
        if (leaf.size() < 3)
        {
            return false;
        }
        std::string lower = Lower(leaf);
        if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".dll") != 0)
        {
            return false;
        }
        return lower.rfind("ap", 0) == 0 || lower.rfind("dlllogin", 0) == 0 ||
               lower.rfind("ue", 0) == 0;
    };

    for (const auto &entry : base)
    {
        const std::string leaf = LeafName(entry.path);
        const std::string dir = DirPart(entry.path);
        const bool isCandidate = candidateName(leaf);
        if (!isCandidate && !(dir.empty() ? false : !isPlatformDir(dir) && coreModuleLike(leaf)))
        {
            continue;
        }
        if (dir.empty())
        {
            roots.push_back(entry);
            continue;
        }
        if (isPlatformDir(dir))
        {
            if (isCandidate)
            {
                const std::string key = Lower(leaf);
                if (platformSeen.insert(key).second)
                {
                    platform.push_back(entry);
                }
            }
            continue;
        }
        core.push_back(entry);
    }

    std::vector<FileEntry> picked;
    // 先根目录，再核心目录，最后平台目录兜底
    for (const auto *bucket : {&roots, &core, &platform})
    {
        for (const auto &entry : *bucket)
        {
            if (picked.size() >= 20)
            {
                return picked;
            }
            picked.push_back(entry);
        }
    }
    return picked;
}

// ---------- 差值包 NSH ----------

std::string GenerateDeltaNsh(const std::string &fromVersion,
                             const std::string &toVersion,
                             const fs::path &targetRoot,
                             const std::vector<FileEntry> &changed,
                             const std::vector<std::string> &deletes,
                             const std::map<std::string, FileEntry> &baseMap)
{
    std::ostringstream nsh;
    nsh << "; 由服务端 DeltaBuilder 自动生成：" << fromVersion << " -> " << toVersion << "\n";
    nsh << "; 备份策略：覆盖前把被替换/删除的文件复制到 $INSTDIR\\update_backup\\"
        << fromVersion << "\n\n";

    nsh << "!macro DELTA_ABORT reason\n"
           "  StrCpy $R9 \"${reason}\"\n"
           "  Call DeltaWriteFallback\n"
           "  SetErrorLevel 3\n"
           "  Quit\n"
           "!macroend\n\n";

    nsh << "!macro DELTA_TRIM_TAIL var\n"
           "  StrCpy $4 \"\"\n"
           "  StrLen $5 ${var}\n"
           "  StrCpy $6 0\n"
           "  ${Do}\n"
           "    ${If} $6 >= $5\n"
           "      ${ExitDo}\n"
           "    ${EndIf}\n"
           "    StrCpy $3 ${var} 1 $6\n"
           "    ${If} $3 != \" \"\n"
           "    ${AndIf} $3 != \"$\\r\"\n"
           "    ${AndIf} $3 != \"$\\n\"\n"
           "      StrCpy $4 $4$3\n"
           "    ${EndIf}\n"
           "    IntOp $6 $6 + 1\n"
           "  ${Loop}\n"
           "  StrCpy ${var} $4\n"
           "!macroend\n\n";

    nsh << "  SetOutPath \"$INSTDIR\"\n";
    nsh << "  SetOverwrite on\n";
    nsh << "  DetailPrint \"开始增量更新：" << fromVersion << " -> " << toVersion << "\"\n";
    nsh << "  Delete \"$INSTDIR\\AutoCAD-2007-WIN32\\APHSCommand10d.arx\"\n";
    nsh << "  Delete \"$INSTDIR\\AutoCAD-2007-WIN32\\APHSCalBridge10d.dll\"\n";
    nsh << "  Delete \"$INSTDIR\\AutoCAD-2007-WIN32\\APPipeCommand10d.arx\"\n";
    nsh << "  Delete \"$INSTDIR\\AutoCAD-2007-WIN32\\APMenu10d.arx\"\n";
    nsh << "  Delete \"$INSTDIR\\CPP-2005-Win32\\APHSCalBridged.dll\"\n";
    nsh << "  Delete \"$INSTDIR\\CPP-2005-Win32\\APHSCalBridge10d.dll\"\n";
    nsh << "  Delete \"$INSTDIR\\CPP-2005-Win32\\APHSOrgUI10d.dll\"\n\n";

    nsh << "  ; 覆盖前备份（只保留最近一份）\n";
    nsh << "  RMDir /r \"$INSTDIR\\update_backup\"\n";
    std::vector<std::string> backupPaths;
    for (const auto &entry : changed)
    {
        if (baseMap.count(Lower(entry.path)) > 0)
        {
            backupPaths.push_back(entry.path);
        }
    }
    for (const auto &rel : deletes)
    {
        backupPaths.push_back(rel);
    }
    for (const auto &rel : backupPaths)
    {
        const std::string dir = ParentDir(rel);
        nsh << "  ${If} ${FileExists} \"$INSTDIR\\" << rel << "\"\n";
        if (!dir.empty())
        {
            nsh << "    CreateDirectory \"$INSTDIR\\update_backup\\" << fromVersion << "\\"
                << dir << "\"\n";
            nsh << "    CopyFiles /SILENT \"$INSTDIR\\" << rel << "\" \"$INSTDIR\\update_backup\\"
                << fromVersion << "\\" << dir << "\\\"\n";
        }
        else
        {
            nsh << "    CreateDirectory \"$INSTDIR\\update_backup\\" << fromVersion << "\"\n";
            nsh << "    CopyFiles /SILENT \"$INSTDIR\\" << rel << "\" \"$INSTDIR\\update_backup\\"
                << fromVersion << "\\\"\n";
        }
        nsh << "  ${EndIf}\n";
    }
    nsh << "\n";

    // 按目标目录分组写文件
    std::map<std::string, std::vector<FileEntry>> byDir;
    for (const auto &entry : changed)
    {
        byDir[ParentDir(entry.path)].push_back(entry);
    }
    int verifyIndex = 0;
    for (const auto &kv : byDir)
    {
        nsh << "  SetOutPath \"$INSTDIR";
        if (!kv.first.empty())
        {
            nsh << "\\" << kv.first;
        }
        nsh << "\"\n";
        for (const auto &entry : kv.second)
        {
            const fs::path source = targetRoot / ToBackslash(entry.path);
            nsh << "  File \"" << NsisText(source.string()) << "\"\n";
            ++verifyIndex;
            nsh << "  nsExec::ExecToStack 'cmd /c certutil -hashfile \"$INSTDIR\\"
                << entry.path << "\" SHA256 | findstr /v \":\"'\n";
            nsh << "  Pop $0\n";
            nsh << "  Pop $1\n";
            nsh << "  !insertmacro DELTA_TRIM_TAIL $1\n";
            nsh << "  StrCmp $1 \"" << entry.sha256 << "\" delta_hash_ok_"
                << verifyIndex << "\n";
            nsh << "    !insertmacro DELTA_ABORT \"sha256: " << entry.path << "\"\n";
            nsh << "  delta_hash_ok_" << verifyIndex << ":\n";
        }
    }
    nsh << "\n";

    if (!deletes.empty())
    {
        nsh << "  ; 删除新版已不存在的文件\n";
        for (const auto &rel : deletes)
        {
            nsh << "  Delete \"$INSTDIR\\" << rel << "\"\n";
        }
        nsh << "\n";
    }
    nsh << "  SetOverwrite ifnewer\n";
    nsh << "  DetailPrint \"增量更新完成：" << fromVersion << " -> " << toVersion << "\"\n";
    return nsh.str();
}

// ---------- 版本比较 ----------

std::vector<int> ParseVersion(const std::string &version)
{
    std::vector<int> parts;
    std::string cur;
    for (char ch : version)
    {
        if (ch == '.')
        {
            parts.push_back(cur.empty() ? 0 : std::atoi(cur.c_str()));
            cur.clear();
        }
        else if (std::isdigit(static_cast<unsigned char>(ch)))
        {
            cur.push_back(ch);
        }
        else if (!cur.empty())
        {
            break;
        }
    }
    if (!cur.empty())
    {
        parts.push_back(std::atoi(cur.c_str()));
    }
    while (parts.size() < 3)
    {
        parts.push_back(0);
    }
    return parts;
}

bool VersionLess(const std::string &lhs, const std::string &rhs)
{
    return ParseVersion(lhs) < ParseVersion(rhs);
}

// ---------- 任务 ----------

int CreateJob(const std::shared_ptr<drogon::orm::DbClient> &db, const std::string &fromVersion,
              const std::string &toVersion,
              const std::string &product)
{
    auto rows = db->execSqlSync(
        "insert into update_delta_job (from_version, to_version, status, message, product) "
        "values ($1, $2, 0, '', $3) returning id",
        fromVersion, toVersion, product);
    return rows.empty() ? 0 : rows[0]["id"].as<int>();
}

void UpdateJob(const std::shared_ptr<drogon::orm::DbClient> &db, int jobId, int status,
               const std::string &message)
{
    db->execSqlSync(
        "update update_delta_job set status = $2::int, message = $3, updated_at = now() where id = $1",
        jobId, status, message);
}

void FailJob(const std::shared_ptr<drogon::orm::DbClient> &db, int jobId, const std::string &message)
{
    try
    {
        UpdateJob(db, jobId, JobResult::Failed, message);
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "更新差量任务状态失败: " << e.what();
    }
}

struct InstallerRow
{
    int id = 0;
    std::string version;
    std::string filePath;
    int status = 0;
    int64_t buildNo = 0;
    std::string product = "pdms";
};

bool LoadInstaller(const std::shared_ptr<drogon::orm::DbClient> &db, int installerId,
                   InstallerRow &out)
{
    auto rows = db->execSqlSync(
        "select id, version, coalesce(file_path, '') as file_path, status, "
        "       coalesce(build_no, 0) as build_no, coalesce(product, 'pdms') as product "
        "from installer_version where id = $1",
        installerId);
    if (rows.empty())
    {
        return false;
    }
    out.id = rows[0]["id"].as<int>();
    out.version = rows[0]["version"].as<std::string>();
    out.filePath = rows[0]["file_path"].as<std::string>();
    out.status = rows[0]["status"].as<int>();
    out.buildNo = rows[0]["build_no"].as<int64_t>();
    out.product = rows[0]["product"].as<std::string>();
    return !out.filePath.empty();
}

bool PickBaseInstaller(const std::shared_ptr<drogon::orm::DbClient> &db,
                       const InstallerRow &target, InstallerRow &base)
{
    auto rows = db->execSqlSync(
        "select id, version, coalesce(file_path, '') as file_path, status, "
        "       coalesce(build_no, 0) as build_no "
        "from installer_version "
        "where product = $2 and id <> $1 and coalesce(file_path, '') <> '' "
        "order by (status = 1) desc, id desc limit 20",
        target.id, target.product);
    bool found = false;
    for (const auto &row : rows)
    {
        InstallerRow candidate;
        candidate.id = row["id"].as<int>();
        candidate.version = row["version"].as<std::string>();
        candidate.filePath = row["file_path"].as<std::string>();
        candidate.status = row["status"].as<int>();
        candidate.buildNo = row["build_no"].as<int64_t>();
        candidate.product = target.product;
        if (candidate.version == target.version)
        {
            continue;
        }
        if (!VersionLess(candidate.version, target.version))
        {
            continue;
        }
        base = candidate;
        found = true;
        break;
    }
    return found;
}

bool DeltaExists(const std::shared_ptr<drogon::orm::DbClient> &db, const std::string &fromVersion,
                 const std::string &toVersion, const std::string &product)
{
    // 只有"记录存在且文件确实在盘上"才算已生成。
    // 旧实现只看记录是否存在，导致一条失败残留的草稿记录会永久挡住重试，
    // 表现为"差量包一直生不出来，但任务提示已存在"。
    auto rows = db->execSqlSync(
        "select coalesce(file_path, '') as file_path from update_delta "
        "where product = $3 and from_version = $1 and to_version = $2 "
        "order by id desc limit 1",
        fromVersion, toVersion, product);
    if (rows.empty())
    {
        return false;
    }
    const std::string filePath = rows[0]["file_path"].as<std::string>();
    if (filePath.empty())
    {
        return false;
    }
    std::error_code ec;
    if (!fs::exists(filePath, ec) || ec)
    {
        return false;
    }
    return true;
}

std::string ResolveToolPath(const std::string &configured)
{
    // 配置成绝对路径就直接用
    std::error_code ec;
    if (fs::path(configured).is_absolute() && fs::exists(configured, ec) && !ec)
    {
        return configured;
    }

    // 否则在 PATH 里找出绝对路径。
    // 必须返回绝对路径：调用方会给工具名加引号，而 Windows 的 cmd /c 不认
    // "\"7z\" x ..." 这种带引号的短名（报「不是内部或外部命令」），
    // 且 _popen 只读 stdout，错误会全部丢失，表现为「解包失败: 」后面空白。
    const char *pathEnv = std::getenv("PATH");
    if (pathEnv == nullptr)
    {
        return configured;
    }

    std::vector<std::string> candidates;
#ifdef _WIN32
    candidates.push_back(configured);
    candidates.push_back(configured + ".exe");
    candidates.push_back(configured + ".bat");
    candidates.push_back(configured + ".cmd");
#else
    candidates.push_back(configured);
#endif

    std::string paths(pathEnv);
    size_t start = 0;
    while (start <= paths.size())
    {
#ifdef _WIN32
        const size_t end = paths.find(';', start);
#else
        const size_t end = paths.find(':', start);
#endif
        std::string dir =
            paths.substr(start, end == std::string::npos ? std::string::npos : end - start);
        // Windows 的 PATH 里常见带引号的条目（"C:\Program Files\X"），要剥掉
        while (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"')
        {
            dir = dir.substr(1, dir.size() - 2);
        }
        if (!dir.empty())
        {
            for (const auto &candidate : candidates)
            {
                const fs::path full = fs::path(dir) / candidate;
                ec.clear();
                if (fs::exists(full, ec) && !ec && !fs::is_directory(full, ec))
                {
                    return full.string();
                }
            }
        }
        if (end == std::string::npos)
        {
            break;
        }
        start = end + 1;
    }

    return configured;
}

void RunJob(int installerId)
{
    CleanupStaleWorkDirs();
    auto db = drogon::app().getDbClient();
    InstallerRow target;
    if (!LoadInstaller(db, installerId, target))
    {
        LOG_WARN << "差量自动生成: 全量包不存在或文件缺失, id=" << installerId;
        return;
    }

    InstallerRow base;
    if (!PickBaseInstaller(db, target, base))
    {
        const int jobId = CreateJob(db, "", target.version, target.product);
        if (jobId > 0)
        {
            UpdateJob(db, jobId, JobResult::Skipped, "没有可用的基线全量版本，跳过差量生成");
        }
        return;
    }

    if (DeltaExists(db, base.version, target.version, target.product))
    {
        const int jobId = CreateJob(db, base.version, target.version, target.product);
        if (jobId > 0)
        {
            UpdateJob(db, jobId, JobResult::Skipped, "该基线-目标版本的差量包已存在");
        }
        return;
    }

    const int jobId = CreateJob(db, base.version, target.version, target.product);
    if (jobId <= 0)
    {
        return;
    }

    try
    {
        UpdateJob(db, jobId, 1, "解包新旧安装器");

        const std::string uuid = drogon::utils::getUuid();
        // DeltaTempDir 允许配置成相对路径（默认 ./uploads/delta-tmp），而 makensis
        // 解析 !include 时以 NSI 脚本所在目录为基准，导致新生成的 delta_files.nsh
        // 找不到。这里把工作目录固定为绝对路径，后续所有派生路径（base/target/
        // delta_files.nsh）都随之绝对化。
        const fs::path work = fs::absolute(DeltaTempBase()) / ("ueap-delta-" + uuid);
        struct TempGuard
        {
            fs::path path;
            ~TempGuard()
            {
                std::error_code ec;
                fs::remove_all(path, ec);
            }
        } guard{work};

        const fs::path baseRoot = work / "base";
        const fs::path targetRoot = work / "target";
        std::error_code ec;
        fs::create_directories(work, ec);
        const auto spaceInfo = fs::space(work, ec);
        if (!ec && spaceInfo.available < 10ULL * 1024 * 1024 * 1024)
        {
            FailJob(db, jobId, "临时目录可用空间不足 10GB，无法解包两份安装树");
            return;
        }
        ec.clear();
        fs::create_directories(baseRoot, ec);
        fs::create_directories(targetRoot, ec);

        const std::string sevenZip = ResolveToolPath(SevenZipPath());
        std::string output;
        const fs::path baseExe = fs::absolute(base.filePath, ec);
        const fs::path targetExe = fs::absolute(target.filePath, ec);
        if (ec || !fs::exists(baseExe) || !fs::exists(targetExe))
        {
            FailJob(db, jobId, "安装器文件不存在，无法解包");
            return;
        }

        int rc = RunCommand(NicePrefix() + Quote(sevenZip) + " x -y -o" + Quote(baseRoot.string()) + " " +
                                Quote(baseExe.string()),
                            output);
        if (rc != 0)
        {
            // 带上退出码与命令行：_popen 只收 stdout，cmd 找不到命令时错误在 stderr，
            // 不打出命令就会出现「解包失败: 」后面空白的不可诊断状态。
            LOG_ERROR << "解包基线安装器失败 rc=" << rc << " cmd=" << sevenZip << " exe=" << baseExe.string()
                      << " out=" << output.substr(0, 500);
            FailJob(db, jobId, "解包基线安装器失败: rc=" + std::to_string(rc) + " " + output.substr(0, 400));
            return;
        }
        rc = RunCommand(NicePrefix() + Quote(sevenZip) + " x -y -o" + Quote(targetRoot.string()) + " " +
                            Quote(targetExe.string()),
                        output);
        if (rc != 0)
        {
            LOG_ERROR << "解包目标安装器失败 rc=" << rc << " cmd=" << sevenZip << " exe=" << targetExe.string()
                      << " out=" << output.substr(0, 500);
            FailJob(db, jobId, "解包目标安装器失败: rc=" + std::to_string(rc) + " " + output.substr(0, 400));
            return;
        }

        UpdateJob(db, jobId, 1, "解包 Electron 应用层");
        std::string payloadErr;
        if (!ExtractElectronPayload(sevenZip, baseRoot, payloadErr) ||
            !ExtractElectronPayload(sevenZip, targetRoot, payloadErr))
        {
            FailJob(db, jobId, payloadErr);
            return;
        }

        UpdateJob(db, jobId, 1, "比对文件树");
        std::vector<FileEntry> baseFiles;
        std::vector<FileEntry> targetFiles;
        std::string err;
        if (!CollectManifest(baseRoot, baseFiles, err) ||
            !CollectManifest(targetRoot, targetFiles, err))
        {
            FailJob(db, jobId, err);
            return;
        }

        std::map<std::string, FileEntry> baseMap;
        for (const auto &entry : baseFiles)
        {
            baseMap[Lower(entry.path)] = entry;
        }
        std::map<std::string, FileEntry> targetMap;
        for (const auto &entry : targetFiles)
        {
            targetMap[Lower(entry.path)] = entry;
        }

        const std::vector<std::string> groups = ForceGroups(target.product);
        std::vector<FileEntry> changed;
        std::vector<std::string> deletes;
        std::vector<std::string> forceTouched;
        int64_t changedBytes = 0;

        for (const auto &entry : targetFiles)
        {
            const auto it = baseMap.find(Lower(entry.path));
            const bool isChanged = (it == baseMap.end()) || it->second.sha256 != entry.sha256 ||
                                   it->second.size != entry.size;
            if (!isChanged)
            {
                continue;
            }
            changed.push_back(entry);
            changedBytes += entry.size;
            for (const auto &g : groups)
            {
                const std::string key = Lower(entry.path);
                const std::string prefix = Lower(g);
                if ((key == prefix || key.rfind(prefix + "\\", 0) == 0) &&
                    std::find(forceTouched.begin(), forceTouched.end(), g) == forceTouched.end())
                {
                    forceTouched.push_back(g);
                }
            }
        }
        for (const auto &entry : baseFiles)
        {
            if (targetMap.find(Lower(entry.path)) == targetMap.end())
            {
                deletes.push_back(entry.path);
                for (const auto &g : groups)
                {
                    const std::string key = Lower(entry.path);
                    const std::string prefix = Lower(g);
                    if (key == prefix || key.rfind(prefix + "\\", 0) == 0)
                    {
                        if (std::find(forceTouched.begin(), forceTouched.end(), g) ==
                            forceTouched.end())
                        {
                            forceTouched.push_back(g);
                        }
                    }
                }
            }
        }

        if (changed.empty() && deletes.empty())
        {
            UpdateJob(db, jobId, JobResult::Skipped, "两个版本安装树完全一致，无需差量包");
            return;
        }
        if (!forceTouched.empty())
        {
            std::string text = "强制整组替换目录有变化（";
            for (size_t i = 0; i < forceTouched.size(); ++i)
            {
                if (i > 0)
                {
                    text += "、";
                }
                text += forceTouched[i];
            }
            text += "），按策略只发全量包";
            UpdateJob(db, jobId, JobResult::Skipped, text);
            return;
        }

        UpdateJob(db, jobId, 1, "生成差量安装器");
        const fs::path nshPath = work / "delta_files.nsh";
        {
            std::ofstream nsh(nshPath, std::ios::binary | std::ios::trunc);
            if (!nsh)
            {
                FailJob(db, jobId, "写入 delta_files.nsh 失败");
                return;
            }
            nsh.write("\xEF\xBB\xBF", 3);   // NSIS 3 需要 BOM 才按 UTF-8 解析
            const std::string content =
                GenerateDeltaNsh(base.version, target.version, targetRoot, changed, deletes, baseMap);
            nsh.write(content.data(), static_cast<std::streamsize>(content.size()));
        }

        const std::string assets = AssetsDir();
        const fs::path nsiPath = fs::path(assets) /
            (target.product == "ueaicad" ? "UEAIStudio-setup.nsi"
                                             : "AutoPDMS-project-setup.nsi");
        const fs::path licensePath = fs::path(assets) / "UESoftMYRMAgreement.txt";
        if (!fs::exists(nsiPath) ||
            (target.product != "ueaicad" && !fs::exists(licensePath)))
        {
            FailJob(db, jobId, "服务端缺失 NSIS 模板或许可证文件: " + assets);
            return;
        }

        const fs::path deltaDir = fs::path(StoreDir()) / "delta" /
                                  (target.version + "_from_" + base.version);
        fs::create_directories(deltaDir, ec);
        if (ec)
        {
            FailJob(db, jobId, "创建差量存储目录失败: " + ec.message());
            return;
        }
        const fs::path deltaExe = deltaDir /
            (target.product == "ueaicad"
                 ? ("UEAIStudio_" + target.version + "_Delta_from_" + base.version + ".exe")
                 : ("UEAP_PRJ_" + target.version + "_Delta_from_" + base.version + "_Win32.exe"));
        fs::remove(deltaExe, ec);

        const std::vector<int> toParts = ParseVersion(target.version);
        std::string makensis;
        makensis += NicePrefix();
        // 安装树里有 155 个中文文件名（如"CAD支持库说明.txt"、"优易设计.arx"）。
        // 容器默认 LANG 为空、locale 为 POSIX 时，makensis 处理这些路径会直接段错误
        // （实测 RC=139，且报错为空，表现为"编译差量安装器失败:"后面什么都没有）。
        // 强制切到 UTF-8 locale 后可正常编译；C.utf8 在精简镜像里通常自带。
#ifndef _WIN32
        makensis += "env LANG=C.utf8 LC_ALL=C.utf8 ";
#endif
        makensis += Quote(ResolveToolPath(MakensisPath()));
        makensis += " -V2";
        makensis += " " + Quote("-DSETUP_DIR=" + fs::absolute(deltaDir, ec).string());
        makensis += " -DDELTA_MODE";
        // 让 NSI 走正斜杠路径分支：容器里 makensis 在 Linux 下不认反斜杠。
        // Windows 上必须不传，否则 NSI 会走正斜杠分支去拼 generated\cad-platforms.nsh，
        // 在 Windows 上 __FILEDIR__ 是反斜杠，正斜杠拼出的路径找不到文件。
#ifndef _WIN32
        makensis += " -DLINUX_BUILD";
#endif
        makensis += " " + Quote("-DDELTA_FROM_VERSION=" + base.version);
        makensis += " " + Quote("-DDELTA_INCLUDE=" + nshPath.string());
        makensis += " " + Quote("-DPRODUCT_SOURCE_DIR_ROOT=" + targetRoot.string());
        makensis += " " + Quote("-DMYRM_LICENSE=" + fs::absolute(licensePath, ec).string());
        makensis += " " + Quote("-DPRODUCT_MAJOR_VERSION=" + std::to_string(toParts[0]));
        makensis += " " + Quote("-DPRODUCT_MINOR_VERSION=" + std::to_string(toParts[1]));
        makensis += " " + Quote("-DPRODUCT_PATCH_VERSION=" + std::to_string(toParts[2]));
        makensis += " " + Quote(fs::absolute(nsiPath, ec).string());

        output.clear();
        rc = RunCommand(makensis, output);
        if (rc != 0 || !fs::exists(deltaExe))
        {
            FailJob(db, jobId, "编译差量安装器失败: " + output.substr(0, 800));
            return;
        }

        int64_t deltaSize = 0;
        const std::string deltaSha = Sha256FileHex(deltaExe, deltaSize);

        Json::Value manifest(Json::objectValue);
        manifest["schemaVersion"] = 1;
        manifest["fromVersion"] = base.version;
        manifest["toVersion"] = target.version;
        manifest["buildNo"] = static_cast<Json::Int64>(target.buildNo);
        manifest["generatedAt"] = NowText();
        manifest["origin"] = "auto";
        manifest["totalInstallBytes"] = static_cast<Json::Int64>(changedBytes);
        Json::Value files(Json::arrayValue);
        for (const auto &entry : changed)
        {
            Json::Value item;
            item["path"] = entry.path;
            item["size"] = static_cast<Json::Int64>(entry.size);
            item["sha256"] = entry.sha256;
            item["forceGroup"] = false;
            files.append(item);
        }
        manifest["files"] = files;
        Json::Value deleteArray(Json::arrayValue);
        for (const auto &rel : deletes)
        {
            deleteArray.append(rel);
        }
        manifest["deletes"] = deleteArray;
        manifest["forceGroups"] = Json::Value(Json::arrayValue);
        Json::Value baseSample(Json::arrayValue);
        for (const auto &entry : PickBaseFiles(baseFiles))
        {
            Json::Value item;
            item["path"] = entry.path;
            item["sha256"] = entry.sha256;
            baseSample.append(item);
        }
        manifest["baseFiles"] = baseSample;

        Json::StreamWriterBuilder builder;
        builder["indentation"] = "";
        const std::string manifestText = Json::writeString(builder, manifest);

        const std::string deltaFileName = deltaExe.filename().string();
        const std::string deltaPathText = deltaExe.string();
        auto rows = db->execSqlSync(
            "insert into update_delta "
            "(from_version, to_version, build_no, file_name, file_path, size_bytes, sha256, "
            " manifest, status, origin, published_at, product) "
            "values ($1, $2, $3::bigint, $4, $5, $6::bigint, $7, $8::jsonb, 0, 'auto', null, $9) "
            "returning id",
            base.version, target.version, target.buildNo, deltaFileName,
            deltaPathText, deltaSize, deltaSha, manifestText, target.product);

        if (rows.empty())
        {
            std::error_code removeEc;
            fs::remove(deltaExe, removeEc);
            FailJob(db, jobId, "写入差量记录失败");
            return;
        }

        // 全量可能在上传后、任务完成前被发布：统一走一次"随全量发布"
        DeltaBuilder::PublishAutoDelta(target.version, target.product);

        std::ostringstream done;
        done << "差量包已生成（" << (deltaSize / 1048576.0) << " MB，"
             << changed.size() << " 个变更文件，"
             << deletes.size() << " 个删除）";
        UpdateJob(db, jobId, JobResult::Done, done.str());
        LOG_INFO << "差量包自动生成完成: " << base.version << " -> " << target.version
                 << ", size=" << deltaSize;
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "差量自动生成异常: " << e.what();
        FailJob(db, jobId, e.what());
    }
}

std::mutex g_queueMutex;
std::condition_variable g_queueCv;
std::deque<int> g_queue;
std::once_flag g_workerOnce;

void ResetInterruptedJobs()
{
    try
    {
        auto db = drogon::app().getDbClient();
        db->execSqlSync(
            "update update_delta_job set status = 3, "
            "message = '服务重启，任务中断，可在管理页点「重新生成」', updated_at = now() "
            "where status in (0, 1)");
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "重置中断差量任务失败: " << e.what();
    }
}

// 服务启动后的补偿：已发布的全量版本如果还没有可用的差量包，自动排队补生成。
// 这样即使上传时入队失败、任务被重启打断、或人工只发了全量包，
// 差量链路也能自己补齐，不依赖管理页点按钮。
// 失败重试上限：同一 基线→目标 组合失败 3 次后不再自动重试，
// 避免坏包（例如基线文件缺失）把队列刷爆；此时仍需人工介入。
void RequeueMissingDeltas()
{
    try
    {
        auto db = drogon::app().getDbClient();
        auto rows = db->execSqlSync(
            "select v.id, v.version, coalesce(v.product, 'pdms') as product, "
            "       (select count(*) from update_delta_job j "
            "         where j.product = v.product and j.to_version = v.version "
            "           and j.status = 3 "
            "           and j.updated_at > now() - interval '24 hours') as failed_count "
            "from installer_version v "
            "where v.status = 1 "
            "  and coalesce(v.file_path, '') <> '' "
            "  and not exists ("
            "    select 1 from update_delta d "
            "     where d.product = v.product and d.to_version = v.version "
            "       and d.origin = 'auto' and d.status = 1) "
            "  and not exists ("
            "    select 1 from update_delta_job j "
            "     where j.product = v.product and j.to_version = v.version "
            "       and j.status in (0, 1)) "
            "order by v.id desc limit 10");

        for (const auto &row : rows)
        {
            const int installerId = row["id"].as<int>();
            const std::string version = row["version"].as<std::string>();
            const std::string product = row["product"].as<std::string>();
            const int failedCount = row["failed_count"].as<int>();
            if (failedCount >= 3)
            {
                LOG_WARN << "启动补偿：版本 " << version << " 的差量生成已失败 "
                         << failedCount << " 次，跳过自动重试（需人工排查） product=" << product;
                continue;
            }
            LOG_INFO << "启动补偿：已发布版本缺少可用差量包，自动排队生成 "
                     << version << " product=" << product
                     << " 历史失败次数=" << failedCount;
            // 直接入队：此刻 worker 线程正在启动补偿阶段，
            // 不能走 EnqueueAutoBuild 里的 call_once 再拉起一个 worker。
            {
                std::lock_guard<std::mutex> lock(g_queueMutex);
                g_queue.push_back(installerId);
            }
            g_queueCv.notify_one();
        }
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "启动补偿差量任务失败: " << e.what();
    }
}

void WorkerLoop()
{
    ResetInterruptedJobs();
    CleanupStaleWorkDirs();
    // 启动补偿必须在重置中断任务之后：先把卡住的任务标记失败，
    // 再判断"哪些已发布版本还缺差量"，避免把刚被打断的任务又当成进行中而跳过。
    RequeueMissingDeltas();
    while (true)
    {
        int installerId = 0;
        {
            std::unique_lock<std::mutex> lock(g_queueMutex);
            g_queueCv.wait(lock, [] { return !g_queue.empty(); });
            installerId = g_queue.front();
            g_queue.pop_front();
        }
        try
        {
            RunJob(installerId);
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "差量任务线程异常: " << e.what();
        }
    }
}

} // namespace

// ---------- 对外接口 ----------

void DeltaBuilder::StartWorker()
{
    if (!AutoEnabled())
    {
        LOG_INFO << "差量自动生成已关闭（Installer.DeltaAuto=false），不启动工作线程";
        return;
    }
    // call_once 保证只起一个线程；重复调用安全。
    std::call_once(g_workerOnce, [] { std::thread(WorkerLoop).detach(); });
    LOG_INFO << "差量工作线程已启动（含启动补偿与重启自愈）";
}

void DeltaBuilder::EnqueueAutoBuild(int installerId, const std::string &product)
{
    (void)product;  // 队列只存 installerId，产品由 RunJob 从全量包记录读取
    if (!AutoEnabled())
    {
        LOG_INFO << "差量自动生成已关闭（Installer.DeltaAuto=false），跳过 id=" << installerId;
        return;
    }
    std::call_once(g_workerOnce, [] { std::thread(WorkerLoop).detach(); });
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        g_queue.push_back(installerId);
    }
    g_queueCv.notify_one();
}

void DeltaBuilder::PublishAutoDelta(const std::string &toVersion, const std::string &product)
{
    try
    {
        auto db = drogon::app().getDbClient();

        // 30 分钟没有更新的任务视为卡住，标记失败，避免"有活跃任务"永久阻止重新生成
        db->execSqlSync(
            "update update_delta_job set status = 3, "
            "message = '任务超过 30 分钟未更新，已标记失败', updated_at = now() "
            "where status in (0, 1) and updated_at < now() - interval '30 minutes'");

        // 先看有没有正在跑的任务，避免发布时重复排队
        auto activeRows = db->execSqlSync(
            "select 1 from update_delta_job where product = $2 and to_version = $1\n"
            "  and status in (0, 1) limit 1",
            toVersion, product);
        const bool hasActive = !activeRows.empty();

        db->execSqlSync(
            "update update_delta set status = 1, published_at = now() "
            "where product = $2 and to_version = $1 and status = 0 and origin = 'auto'",
            toVersion, product);

        auto existRows = db->execSqlSync(
            "select 1 from update_delta where product = $2 and to_version = $1 and origin = 'auto' "
            "and status = 1 limit 1",
            toVersion, product);
        if (existRows.empty() && !hasActive)
        {
            // 没有已发布差量且没有在跑的任务：重新排队生成。
            // 若上次任务失败（如临时盘不足、工具缺失），这里给一次自动重试机会，
            // 不必等人去管理页点「重新生成」。
            auto idRows = db->execSqlSync(
                "select id from installer_version where product = $2 and version = $1 "
                "order by id desc limit 1",
                toVersion, product);
            if (!idRows.empty())
            {
                LOG_INFO << "发布时缺少可用差量包，自动排队生成: " << toVersion
                         << " product=" << product;
                EnqueueAutoBuild(idRows[0]["id"].as<int>(), product);
            }
        }
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "发布自动差量失败: " << e.what();
    }
}

void DeltaBuilder::RemoveAutoDeltasForVersion(const std::string &version, const std::string &product)
{
    try
    {
        auto db = drogon::app().getDbClient();
        auto rows = db->execSqlSync(
            "select id, from_version, to_version, coalesce(file_path, '') as file_path "
            "from update_delta where product = $2 and origin = 'auto' "
            "  and (from_version = $1 or to_version = $1)",
            version, product);
        for (const auto &row : rows)
        {
            const std::string fromVersion = row["from_version"].as<std::string>();
            const std::string toVersion = row["to_version"].as<std::string>();
            const std::string filePath = row["file_path"].as<std::string>();
            db->execSqlSync("delete from update_delta where id = $1", row["id"].as<int>());
            std::error_code ec;
            if (!filePath.empty())
            {
                fs::remove(filePath, ec);
            }
            fs::remove_all(fs::path(StoreDir()) / "delta" /
                               (toVersion + "_from_" + fromVersion), ec);
        }
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "清理自动差量失败: " << e.what();
    }
}

HttpResult DeltaBuilder::AdminListJobs(int limit, const std::string &product)
{
    HttpResult result;
    if (limit <= 0 || limit > 200)
    {
        limit = 50;
    }
    try
    {
        auto db = drogon::app().getDbClient();
        auto rows = db->execSqlSync(
            "select id, from_version, to_version, status, message, "
            "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
            "       to_char(updated_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as updated_at "
            "from update_delta_job where product = $2 order by id desc limit $1::int",
            limit, product);
        Json::Value items(Json::arrayValue);
        for (const auto &row : rows)
        {
            Json::Value item;
            item["id"] = row["id"].as<int>();
            item["fromVersion"] = row["from_version"].as<std::string>();
            item["toVersion"] = row["to_version"].as<std::string>();
            item["status"] = row["status"].as<int>();
            item["message"] = row["message"].as<std::string>();
            item["createdAt"] = row["created_at"].isNull() ? "" : row["created_at"].as<std::string>();
            item["updatedAt"] = row["updated_at"].isNull() ? "" : row["updated_at"].as<std::string>();
            items.append(item);
        }
        result.jsondata["jobs"] = items;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "AdminListJobs 失败: " << e.what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult DeltaBuilder::AdminHealth()
{
    HttpResult result;
    Json::Value data;
    data["autoEnabled"] = AutoEnabled();

    const std::string assets = AssetsDir();
    const fs::path nsiPath = fs::path(assets) / "AutoPDMS-project-setup.nsi";
    const fs::path licensePath = fs::path(assets) / "UESoftMYRMAgreement.txt";
    Json::Value missing(Json::arrayValue);
    if (!fs::exists(nsiPath))
    {
        missing.append("AutoPDMS-project-setup.nsi");
    }
    if (!fs::exists(fs::path(assets) / "UEAIStudio-setup.nsi"))
    {
        missing.append("UEAIStudio-setup.nsi");
    }
    if (!fs::exists(licensePath))
    {
        missing.append("UESoftMYRMAgreement.txt");
    }
    data["assetsDir"] = assets;
    data["assetsOk"] = missing.empty();
    data["assetsMissing"] = missing;

    auto checkTool = [](const std::string &configured, const std::string &versionArg,
                        Json::Value &out) {
        // 与真正执行时一致：先解析成绝对路径再调用，否则这里会因为
        // cmd /c 不认带引号的短名而误报 ok
        const std::string name = ResolveToolPath(configured);
        std::string output;
        const int rc = RunCommand(Quote(name) + " " + versionArg, output);
        out["path"] = name;
        out["ok"] = (rc == 0);
        std::string first;
        std::istringstream stream(output);
        std::string line;
        while (std::getline(stream, line))
        {
            if (!line.empty() && line != "\r")
            {
                first = line;
                break;
            }
        }
        if (first.size() > 200)
        {
            first = first.substr(0, 200);
        }
        out["version"] = first;
    };
    Json::Value sevenZip;
    checkTool(SevenZipPath(), "i", sevenZip);
    Json::Value makensis;
    checkTool(MakensisPath(), "-VERSION", makensis);
    data["sevenZip"] = sevenZip;
    data["makensis"] = makensis;

    std::string tempBase = ConfigString("DeltaTempDir", "");
    if (tempBase.empty())
    {
        if (const char *env = std::getenv("UEADMIN_DELTA_TEMP_DIR"))
        {
            tempBase = env;
        }
    }
    const fs::path tempDir = tempBase.empty() ? fs::temp_directory_path() : fs::path(tempBase);
    std::error_code ec;
    fs::create_directories(tempDir, ec);
    const auto spaceInfo = fs::space(tempDir, ec);
    data["tempDir"] = tempDir.string();
    const bool spaceOk = !ec && spaceInfo.available >= 10ULL * 1024 * 1024 * 1024;
    if (!ec)
    {
        data["tempFreeBytes"] = static_cast<Json::Int64>(spaceInfo.available);
    }
    data["tempSpaceOk"] = spaceOk;

    Json::Value groups(Json::arrayValue);
    for (const auto &group : ForceGroups("pdms"))
    {
        groups.append(group);
    }
    data["forceGroups"] = groups;

    const bool ok = AutoEnabled() && missing.empty() && sevenZip["ok"].asBool() &&
                    makensis["ok"].asBool() && spaceOk;
    data["ok"] = ok;
    result.jsondata = data;
    result.setResult(ApiErrorCode::ApiError_Success, ok ? "delta runtime ready" : "delta runtime not ready");
    return result;
}

HttpResult DeltaBuilder::AdminRebuild(const std::string &fromVersion, const std::string &toVersion,
                                            const std::string &product)
{
    HttpResult result;
    if (!AutoEnabled())
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "差量自动生成已关闭");
        return result;
    }
    if (toVersion.empty())
    {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "缺少 toVersion");
        return result;
    }
    try
    {
        auto db = drogon::app().getDbClient();
        auto rows = db->execSqlSync(
            "select id from installer_version where product = $2 and version = $1 "
                "order by id desc limit 1",
            toVersion, product);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }

        // 指定基线时先删除已有记录（含文件），便于重跑
        if (!fromVersion.empty())
        {
            auto oldRows = db->execSqlSync(
                "select id, coalesce(file_path, '') as file_path from update_delta "
                "where product = $3 and from_version = $1 and to_version = $2 and origin = 'auto'",
                fromVersion, toVersion, product);
            for (const auto &row : oldRows)
            {
                db->execSqlSync("delete from update_delta where id = $1", row["id"].as<int>());
                std::error_code ec;
                fs::remove(row["file_path"].as<std::string>(), ec);
            }
        }

        EnqueueAutoBuild(rows[0]["id"].as<int>(), product);
        result.jsondata["queued"] = true;
        result.jsondata["toVersion"] = toVersion;
        result.setResult(ApiErrorCode::ApiError_Success, "已加入差量生成队列");
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "AdminRebuild 失败: " << e.what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

} // namespace Services
} // namespace UEAdminAPI

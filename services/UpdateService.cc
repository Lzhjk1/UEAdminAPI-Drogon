#include "UpdateService.h"

#include <drogon/drogon.h>

#include "utils/ApiErrorCodes.h"

#include "DeltaBuilder.h"

#include "DownloadBase.h"

#include <openssl/sha.h>
#include <openssl/evp.h>

#include <drogon/utils/Utilities.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <mutex>
#include <fstream>
#include <sstream>
#include <vector>

using namespace drogon;
using namespace UEAdminAPI;
using namespace UEAdminAPI::utils;

namespace UEAdminAPI {
namespace Services {

namespace {

// 按 UTF-8 码点计数：与客户端「更新说明最多 2000 字」的口径一致
// （一个汉字 / emoji 都算 1 字）。数据库 notes 列是 text，存 2000 字没问题。
// 以前这里按字节判 2000，中文实际只能写约 666 字，12.0 的更新说明被截断就是它。
size_t Utf8CharCount(const std::string &text)
{
    size_t count = 0;
    for (size_t i = 0; i < text.size();)
    {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        size_t step = 1;
        if ((c & 0x80) == 0x00)      step = 1;
        else if ((c & 0xE0) == 0xC0) step = 2;
        else if ((c & 0xF0) == 0xE0) step = 3;
        else if ((c & 0xF8) == 0xF0) step = 4;
        i += step;
        ++count;
    }
    return count;
}

// 官网与客户端只应看到「对外」部分：更新说明里单独一行「对外发布时不用公开」
// 之后是研发/测试/厂商内部条目，公开接口返回前按这一行截断。
// 数据库里保留原文，管理端编辑、列表仍读完整内容，不丢内部说明。
std::string PublicNotesText(const std::string &notes)
{
    size_t start = 0;
    while (start < notes.size())
    {
        size_t end = notes.find('\n', start);
        if (end == std::string::npos) end = notes.size();
        size_t a = start;
        // UTF-8 BOM 行首保护：首个说明可能带 BOM
        if (a == 0 && end - a >= 3 &&
            static_cast<unsigned char>(notes[a]) == 0xEF &&
            static_cast<unsigned char>(notes[a + 1]) == 0xBB &&
            static_cast<unsigned char>(notes[a + 2]) == 0xBF)
            a += 3;
        while (a < end && (notes[a] == ' ' || notes[a] == '\t'))
            ++a;
        std::string line = notes.substr(a, end - a);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (line.find("对外发布时不用公开") != std::string::npos)
        {
            std::string head = notes.substr(0, start);
            while (!head.empty() && (head.back() == '\r' || head.back() == '\n' ||
                                     head.back() == ' ' || head.back() == '\t'))
                head.pop_back();
            return head;
        }
        start = end + 1;
    }
    return notes;
}

// 把 "11.7.120" 解析成数值数组；非数字段按 0 处理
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
            // 遇到非数字后缀（如 -beta）就结束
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

bool VersionGreater(const std::string &lhs, const std::string &rhs)
{
    return ParseVersion(lhs) > ParseVersion(rhs);
}

// patch 段是 8 位日期（YYYYMMDD）的版本，形如 11.7.20261020
bool ParseDatePatch(const std::string &version, int &dateValue)
{
    const std::vector<int> parts = ParseVersion(version);
    if (parts.size() < 3)
    {
        return false;
    }
    const int patch = parts[2];
    if (patch < 19700101 || patch > 21001231)
    {
        return false;
    }
    const int month = (patch / 100) % 100;
    const int day = patch % 100;
    if (month < 1 || month > 12 || day < 1 || day > 31)
    {
        return false;
    }
    dateValue = patch;
    return true;
}

// 发包日期（YYYYMMDD）：优先用发布时间，取不到再用 buildNo 前 8 位
int PackageDateValue(const std::string &publishedAt, long long buildNo)
{
    int year = 0, month = 0, day = 0;
    if (publishedAt.size() >= 10 &&
        std::sscanf(publishedAt.c_str(), "%d-%d-%d", &year, &month, &day) == 3 &&
        year > 1970 && month >= 1 && month <= 12 && day >= 1 && day <= 31)
    {
        return year * 10000 + month * 100 + day;
    }
    if (buildNo >= 197001010000LL)
    {
        return static_cast<int>(buildNo / 10000);
    }
    return 0;
}

// 兼容旧编号：老安装的 patch 是构建日期（11.7.20261020），新包改用递增序号（11.7.122），
// 数字段比较会认为"日期 > 序号"。这种情况下改按"安装日期 vs 发包日期"判断。
bool VersionNewerByBuildDate(const std::string &latestVersion, const std::string &currentVersion,
                             const std::string &latestPublishedAt, long long latestBuildNo)
{
    int currentDate = 0;
    int latestDate = 0;
    if (!ParseDatePatch(currentVersion, currentDate))
    {
        return false;
    }
    if (ParseDatePatch(latestVersion, latestDate))
    {
        return false; // 两边都是日期式，交给普通比较
    }
    const int packageDate = PackageDateValue(latestPublishedAt, latestBuildNo);
    return packageDate > currentDate;
}

std::string Sha256Hex(std::string_view data)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(data.data()), data.size(), digest);

    static const char *kHex = "0123456789abcdef";
    std::string out;
    out.reserve(SHA256_DIGEST_LENGTH * 2);
    for (unsigned char byte : digest)
    {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 0x0F]);
    }
    return out;
}

std::string StoreDir()
{
    const auto &cfg = drogon::app().getCustomConfig();
    std::string dir = "./installers";
    if (cfg.isMember("Installer") && cfg["Installer"].isObject())
    {
        const auto &node = cfg["Installer"]["StoreDir"];
        if (node.isString() && !node.asString().empty())
        {
            dir = node.asString();
        }
    }
    return dir;
}

std::string ServerHost()
{
    const auto &cfg = drogon::app().getCustomConfig();
    return cfg.get("ServerHost", "").asString();
}

// 安装包全量下载基址：custom_config.DownloadCdn 非空则走 CDN 公共下载接口
// （CDN 边缘回源本服务 /api/update/public/download/...），留空则与历史行为完全一致
std::string DownloadBase()
{
    const auto &cfg = drogon::app().getCustomConfig();
    return UEAdminAPI::Services::BuildDownloadBase(cfg.get("ServerHost", "").asString(),
                                                cfg.get("DownloadCdn", "").asString());
}

// 团队付费/授权/是否存在过付费记录
struct AccessState
{
    bool hasTeam = false;
    bool teamActive = false;
    bool paid = false;
    bool everSubscribed = false;
    bool updateAuth = false;
};

AccessState QueryAccess(const std::shared_ptr<drogon::orm::DbClient> &db, int userId)
{
    AccessState state;
    auto rows = db->execSqlSync(
        "select t.id as team_id, t.status as team_status, "
        "       coalesce(t.is_vendor, false) as is_vendor, "
        "       (s.end_date is not null and s.end_date >= (now() at time zone 'Asia/Shanghai')::date) as paid, "
        "       (s.end_date is not null) as ever_subscribed, "
        "       coalesce(uf.enabled, tf.enabled, false) as update_auth "
        "from team_member tm "
        "join team t on t.id = tm.team_id "
        "left join lateral (select start_date, end_date from team_subscription ts "
        "                   where ts.team_id = t.id and ts.status = 1 "
        "                   order by ts.end_date desc limit 1) s on true "
        "left join team_feature_auth tf on tf.team_id = t.id and tf.feature_code = 'online_update' "
        "left join user_feature_auth uf on uf.user_id = tm.user_id and uf.feature_code = 'online_update' "
        "where tm.user_id = $1 and tm.status = 1",
        userId);
    if (rows.empty())
    {
        return state;
    }
    state.hasTeam = true;
    state.teamActive = !rows[0]["team_status"].isNull() && rows[0]["team_status"].as<int>() == 1;
    state.paid = !rows[0]["paid"].isNull() && rows[0]["paid"].as<bool>();
    state.everSubscribed = !rows[0]["ever_subscribed"].isNull() && rows[0]["ever_subscribed"].as<bool>();
    state.updateAuth = !rows[0]["update_auth"].isNull() && rows[0]["update_auth"].as<bool>();
    // 厂商团队的所有有效成员自动享最高权益与在线更新授权（付费期视为无限期），
    // 与 TeamService 的 vendorMax 同口径，避免厂商团队被判成「团队未付费」。
    if (!rows[0]["is_vendor"].isNull() && rows[0]["is_vendor"].as<bool>())
    {
        state.paid = true;
        state.everSubscribed = true;
        state.updateAuth = true;
    }
    return state;
}

// 分片写入/完成落盘串行化：避免同一会话被并发请求写乱，也防止完成时还有分片在写
std::mutex g_uploadFileMutex;

constexpr int64_t kUploadChunkSize = 4 * 1024 * 1024;
constexpr size_t kMaxChunkBytes = 8 * 1024 * 1024;
constexpr int64_t kMaxUploadFileSize = 8LL * 1024 * 1024 * 1024;

std::string UploadTempDir()
{
    const auto &cfg = drogon::app().getCustomConfig();
    std::string dir = "./uploads/installer-tmp";
    if (cfg.isMember("Installer") && cfg["Installer"].isObject())
    {
        const auto &node = cfg["Installer"]["UploadTempDir"];
        if (node.isString() && !node.asString().empty())
        {
            dir = node.asString();
        }
    }
    return dir;
}

bool IsSha256Hex(const std::string &text)
{
    if (text.size() != 64)
    {
        return false;
    }
    for (char ch : text)
    {
        if (!std::isxdigit(static_cast<unsigned char>(ch)))
        {
            return false;
        }
    }
    return true;
}

bool HexEqualIgnoreCase(const std::string &lhs, const std::string &rhs)
{
    if (lhs.size() != rhs.size())
    {
        return false;
    }
    for (size_t i = 0; i < lhs.size(); ++i)
    {
        if (std::tolower(static_cast<unsigned char>(lhs[i])) !=
            std::tolower(static_cast<unsigned char>(rhs[i])))
        {
            return false;
        }
    }
    return true;
}

// 流式计算文件 sha256，避免把安装包整体读进内存
bool Sha256FileHex(const std::filesystem::path &path, std::string &outHex)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        return false;
    }

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == nullptr)
    {
        return false;
    }
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1)
    {
        EVP_MD_CTX_free(ctx);
        return false;
    }

    std::vector<char> buffer(1024 * 1024);
    while (in)
    {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize readBytes = in.gcount();
        if (readBytes > 0 && EVP_DigestUpdate(ctx, buffer.data(), static_cast<size_t>(readBytes)) != 1)
        {
            EVP_MD_CTX_free(ctx);
            return false;
        }
    }

    unsigned char digest[EVP_MAX_MD_SIZE] = {0};
    unsigned int digestLen = 0;
    const bool ok = EVP_DigestFinal_ex(ctx, digest, &digestLen) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok)
    {
        return false;
    }

    static const char *kHex = "0123456789abcdef";
    outHex.clear();
    outHex.reserve(digestLen * 2);
    for (unsigned int i = 0; i < digestLen; ++i)
    {
        outHex.push_back(kHex[digest[i] >> 4]);
        outHex.push_back(kHex[digest[i] & 0x0F]);
    }
    return true;
}

// 清理 7 天没有更新的会话与临时文件（含已完成会话）
void CleanupStaleUploadSessions(const std::shared_ptr<drogon::orm::DbClient> &db)
{
    try
    {
        auto rows = db->execSqlSync(
            "select id, coalesce(temp_name, '') as temp_name "
            "from installer_upload_session where updated_at < now() - interval '7 days'");
        for (const auto &row : rows)
        {
            const std::string tempName = row["temp_name"].as<std::string>();
            if (!tempName.empty())
            {
                std::error_code ec;
                std::filesystem::remove(
                    std::filesystem::path(UploadTempDir()) / std::filesystem::path(tempName).filename(), ec);
            }
            db->execSqlSync("delete from installer_upload_session where id = $1",
                            row["id"].as<std::string>());
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_WARN << "CleanupStaleUploadSessions 失败: " << e.base().what();
    }
}

bool IsSafeVersion(const std::string &version)
{
    if (version.empty() || version.size() > 64 || version.find("..") != std::string::npos)
    {
        return false;
    }
    for (char ch : version)
    {
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '_' || ch == '-'))
        {
            return false;
        }
    }
    return true;
}

bool IsExeFileName(const std::string &fileName)
{
    std::string lower = fileName;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".exe") == 0;
}

std::string BaseName(const std::string &fileName)
{
    std::string name = fileName;
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string::npos)
    {
        name = name.substr(slash + 1);
    }
    return name;
}

int64_t FileSizeOrZero(const std::filesystem::path &path)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec)
    {
        return 0;
    }
    return static_cast<int64_t>(size);
}

void FillInstallerJson(Json::Value &data, int id, const std::string &version, int64_t buildNo,
                       const std::string &fileName, int64_t sizeBytes, const std::string &sha256,
                       const std::string &minVersion, int status)
{
    data["id"] = id;
    data["version"] = version;
    data["buildNo"] = static_cast<Json::Int64>(buildNo);
    data["fileName"] = fileName;
    data["sizeBytes"] = static_cast<Json::Int64>(sizeBytes);
    data["sha256"] = sha256;
    data["minVersion"] = minVersion;
    data["status"] = status;
}

void FillDeltaJson(Json::Value &data, int id, const std::string &fromVersion,
                   const std::string &toVersion, int64_t buildNo, const std::string &fileName,
                   int64_t sizeBytes, const std::string &sha256, int status)
{
    data["id"] = id;
    data["fromVersion"] = fromVersion;
    data["toVersion"] = toVersion;
    data["version"] = toVersion;
    data["buildNo"] = static_cast<Json::Int64>(buildNo);
    data["fileName"] = fileName;
    data["sizeBytes"] = static_cast<Json::Int64>(sizeBytes);
    data["sha256"] = sha256;
    data["status"] = status;
}

std::string NormalizeKind(std::string kind)
{
    std::transform(kind.begin(), kind.end(), kind.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return kind;
}

bool ParseManifest(const std::string &text, Json::Value &out)
{
    if (text.empty())
    {
        return false;
    }
    Json::CharReaderBuilder builder;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string errors;
    return reader->parse(text.data(), text.data() + text.size(), &out, &errors) &&
           out.isObject();
}

std::string ManifestToText(const Json::Value &manifest)
{
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, manifest);
}

bool IsValidManifest(const Json::Value &manifest)
{
    if (!manifest.isObject())
    {
        return false;
    }
    if (manifest.isMember("files") && !manifest["files"].isArray())
    {
        return false;
    }
    if (manifest.isMember("deletes") && !manifest["deletes"].isArray())
    {
        return false;
    }
    return manifest.isMember("files") || manifest.isMember("deletes") || manifest.size() > 0;
}

// 差量包解压后需要落盘的字节数：优先 totalInstallBytes，否则累加 files[].size
int64_t ManifestInstallBytes(const Json::Value &manifest)
{
    if (manifest.isMember("totalInstallBytes") && manifest["totalInstallBytes"].isInt64())
    {
        return manifest["totalInstallBytes"].asInt64();
    }
    int64_t total = 0;
    if (manifest.isMember("files") && manifest["files"].isArray())
    {
        for (const auto &file : manifest["files"])
        {
            if (file.isMember("size") && file["size"].isInt64())
            {
                total += file["size"].asInt64();
            }
        }
    }
    return total;
}

} // namespace

HttpResult UpdateService::CheckUpdate(int userId,
                                      const std::string &currentVersion,
                                      const std::string &platform,
                                      const std::string &product)
{
    (void)platform; // 目前只有 Win32 一个平台
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        const AccessState access = QueryAccess(db, userId);

        auto latestRows = db->execSqlSync(
            "select id, version, build_no, file_name, size_bytes, sha256, notes, "
            "       coalesce(min_version, '') as min_version, "
            "       to_char(published_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as published_at "
            "from installer_version where product = $1 and status = 1 order by id desc limit 1",
            product);

        std::string latestVersion;
        if (!latestRows.empty())
        {
            latestVersion = latestRows[0]["version"].as<std::string>();
        }

        result.jsondata["currentVersion"] = currentVersion;
        result.jsondata["product"] = product;
        result.jsondata["latestVersion"] = latestVersion;
        result.jsondata["hasUpdate"] = false;
        result.jsondata["reason"] = "no_update";

        if (!access.hasTeam)
        {
            result.jsondata["reason"] = "not_paid";
            result.setResult(ApiErrorCode::ApiError_Success, "not in a team");
            return result;
        }
        if (!access.teamActive)
        {
            result.jsondata["reason"] = "team_disabled";
            result.setResult(ApiErrorCode::ApiError_Success, "team disabled");
            return result;
        }
        // UEAI Studio 通道：在线更新不绑定付费订阅与 online_update 授权
        const bool ueaiProduct = (product == "ueaicad");
        if (!access.paid && !ueaiProduct)
        {
            result.jsondata["reason"] = "not_paid";
            result.setResult(ApiErrorCode::ApiError_Success, "no active subscription");
            return result;
        }
        if (!access.updateAuth && !ueaiProduct)
        {
            result.jsondata["reason"] = "no_auth";
            result.setResult(ApiErrorCode::ApiError_Success, "online_update not authorized");
            return result;
        }
        if (latestRows.empty())
        {
            result.jsondata["reason"] = "no_package";
            result.setResult(ApiErrorCode::ApiError_Success, "no installer released");
            return result;
        }
        const long long latestBuildNo =
            latestRows[0]["build_no"].isNull() ? 0 : latestRows[0]["build_no"].as<int64_t>();
        const std::string latestPublishedAt =
            latestRows[0]["published_at"].isNull() ? "" : latestRows[0]["published_at"].as<std::string>();
        if (!VersionGreater(latestVersion, currentVersion) &&
            !VersionNewerByBuildDate(latestVersion, currentVersion, latestPublishedAt, latestBuildNo))
        {
            result.setResult(ApiErrorCode::ApiError_Success, "already latest");
            return result;
        }

        const auto &row = latestRows[0];
        // 最低版本：客户端太旧就不给这一版，必须先升到中间版本再继续
        const std::string minVersion = row["min_version"].as<std::string>();
        if (!minVersion.empty() && VersionGreater(minVersion, currentVersion))
        {
            result.jsondata["reason"] = "below_min_version";
            result.jsondata["minVersion"] = minVersion;
            result.setResult(ApiErrorCode::ApiError_Success, "current version is below minVersion");
            return result;
        }
        result.jsondata["hasUpdate"] = true;
        result.jsondata["reason"] = "ok";
        result.jsondata["version"] = latestVersion;
        result.jsondata["buildNo"] = static_cast<Json::Int64>(row["build_no"].isNull() ? 0 : row["build_no"].as<int64_t>());
        result.jsondata["fileName"] = row["file_name"].as<std::string>();
        result.jsondata["sizeBytes"] =
            row["size_bytes"].isNull() ? 0 : static_cast<Json::Int64>(row["size_bytes"].as<int64_t>());
        result.jsondata["sha256"] = row["sha256"].as<std::string>();
        result.jsondata["notes"] = row["notes"].isNull() ? "" : PublicNotesText(row["notes"].as<std::string>());
        result.jsondata["publishedAt"] = row["published_at"].isNull() ? "" : row["published_at"].as<std::string>();
        // 全量包：配置了 DownloadCdn 则走 CDN（公共下载接口无需鉴权、可缓存）
        // 公共下载接口按 product 参数定位安装包（缺省会落到 pdms），必须显式带上
        result.jsondata["downloadUrl"] = DownloadBase() + latestVersion + "?product=" + product;

        // 差量包：基线精确匹配且已发布才下发；downloadUrl 始终是全量包，老客户端行为不变
        result.jsondata["packageKind"] = "full";
        try
        {
            const std::string encodedFrom = drogon::utils::urlEncodeComponent(currentVersion);
            auto deltaRows = db->execSqlSync(
                "select id, from_version, file_name, size_bytes, sha256, manifest "
                "from update_delta where product = $3 and from_version = $1 and to_version = $2 "
                "and status = 1 order by id desc limit 1",
                currentVersion, latestVersion, product);
            if (!deltaRows.empty())
            {
                const auto &dr = deltaRows[0];
                const std::string manifestText =
                    dr["manifest"].isNull() ? "" : dr["manifest"].as<std::string>();
                Json::Value manifest;
                const int64_t installBytes = ParseManifest(manifestText, manifest)
                    ? ManifestInstallBytes(manifest) : 0;
                result.jsondata["packageKind"] = "delta";
                result.jsondata["deltaFromVersion"] = dr["from_version"].as<std::string>();
                result.jsondata["deltaFileName"] = dr["file_name"].as<std::string>();
                result.jsondata["deltaSizeBytes"] = dr["size_bytes"].isNull()
                    ? 0 : static_cast<Json::Int64>(dr["size_bytes"].as<int64_t>());
                result.jsondata["deltaSha256"] = dr["sha256"].as<std::string>();
                result.jsondata["deltaInstallBytes"] = static_cast<Json::Int64>(installBytes);
                result.jsondata["deltaDownloadUrl"] = ServerHost() + "/api/update/download/" +
                    latestVersion + "?kind=delta&fromVersion=" + encodedFrom;
                result.jsondata["deltaManifestUrl"] = ServerHost() + "/api/update/delta/" +
                    latestVersion + "/manifest?fromVersion=" + encodedFrom;
            }
        }
        catch (const drogon::orm::DrogonDbException &e)
        {
            // 差量查询失败不影响全量更新
            LOG_WARN << "查询差量包失败: " << e.base().what();
        }
        result.setResult(ApiErrorCode::ApiError_Success, "update available");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "CheckUpdate 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminInitUpload(int userId,
                                          const std::string &version,
                                          int64_t buildNo,
                                          const std::string &notes,
                                          const std::string &minVersion,
                                          const std::string &fileName,
                                          int64_t fileSize,
                                          const std::string &fileSha256,
                                          const std::string &kind,
                                          const std::string &fromVersion,
                                          const Json::Value &manifest,
                                          const std::string &product)
{
    HttpResult result;
    if (version.empty() || fileName.empty())
    {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "version / fileName 不能为空");
        return result;
    }
    const std::string normalizedKind = kind.empty() ? std::string("full") : NormalizeKind(kind);
    const bool isDelta = normalizedKind == "delta";
    // 三元表达式会产生临时 std::string，Drogon 的参数绑定模板匹配不到 string 重载
    const std::string fromValue = isDelta ? fromVersion : std::string();
    const std::string manifestText = isDelta ? ManifestToText(manifest) : std::string("{}");
    if (normalizedKind != "full" && !isDelta)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "kind 只能是 full 或 delta");
        return result;
    }
    if (isDelta)
    {
        if (!IsSafeVersion(fromVersion))
        {
            result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs,
                             "差量包必须提供合法的基线版本 fromVersion");
            return result;
        }
        if (fromVersion == version)
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "基线版本不能等于目标版本");
            return result;
        }
        if (!IsValidManifest(manifest))
        {
            result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs,
                             "差量包必须提供 manifest（files/deletes 清单）");
            return result;
        }
    }
    if (version.size() > 64 || minVersion.size() > 64)
    {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "版本号/最低版本长度不能超过 64");
        return result;
    }
    if (buildNo < 0)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "构建号不能为负数");
        return result;
    }
    if (fileSize <= 0 || fileSize > kMaxUploadFileSize)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "安装包大小不合法");
        return result;
    }
    if (!IsSafeVersion(version))
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "版本号包含非法字符");
        return result;
    }
    if (Utf8CharCount(notes) > 2000 || BaseName(fileName).size() > 255)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "备注或文件名过长");
        return result;
    }
    if (!IsExeFileName(fileName))
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "只接受 .exe 安装包");
        return result;
    }
    if (!IsSha256Hex(fileSha256))
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "缺少有效的文件 sha256");
        return result;
    }
    const std::string safeName = BaseName(fileName);
    std::string sha = fileSha256;
    std::transform(sha.begin(), sha.end(), sha.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    auto db = drogon::app().getDbClient();
    try
    {
        if (isDelta)
        {
            // 同一基线-目标版本只保留一条；sha 相同直接当成功，避免客户端重传
            auto deltaRows = db->execSqlSync(
                "select id, from_version, to_version, build_no, file_name, size_bytes, "
                "       coalesce(sha256, '') as sha256, status "
                "from update_delta where product = $3 and from_version = $1 and to_version = $2",
                fromVersion, version, product);
            if (!deltaRows.empty())
            {
                const auto &row = deltaRows[0];
                const std::string existingSha = row["sha256"].as<std::string>();
                if (HexEqualIgnoreCase(existingSha, sha))
                {
                    result.jsondata["alreadyUploaded"] = true;
                    FillDeltaJson(result.jsondata,
                                  row["id"].as<int>(),
                                  row["from_version"].as<std::string>(),
                                  row["to_version"].as<std::string>(),
                                  row["build_no"].isNull() ? 0 : row["build_no"].as<int64_t>(),
                                  row["file_name"].as<std::string>(),
                                  row["size_bytes"].isNull() ? 0 : row["size_bytes"].as<int64_t>(),
                                  existingSha,
                                  row["status"].as<int>());
                    result.setResult(ApiErrorCode::ApiError_Success, "该基线的差量包已上传");
                    return result;
                }
                result.setResult(ApiErrorCode::ApiError_CodeAlreadyExists, "该基线的差量包已存在");
                return result;
            }
        }
        else
        {
            // 同一版本已经传过：sha 相同直接当成功，避免客户端重传
            auto versionRows = db->execSqlSync(
                "select id, version, build_no, file_name, size_bytes, coalesce(sha256, '') as sha256, "
                "       coalesce(min_version, '') as min_version, status "
                "from installer_version where product = $2 and version = $1",
                version, product);
            if (!versionRows.empty())
            {
                const auto &row = versionRows[0];
                const std::string existingSha = row["sha256"].as<std::string>();
                if (HexEqualIgnoreCase(existingSha, sha))
                {
                    result.jsondata["alreadyUploaded"] = true;
                    FillInstallerJson(result.jsondata,
                                      row["id"].as<int>(),
                                      row["version"].as<std::string>(),
                                      row["build_no"].isNull() ? 0 : row["build_no"].as<int64_t>(),
                                      row["file_name"].as<std::string>(),
                                      row["size_bytes"].isNull() ? 0 : row["size_bytes"].as<int64_t>(),
                                      existingSha,
                                      row["min_version"].as<std::string>(),
                                      row["status"].as<int>());
                    result.setResult(ApiErrorCode::ApiError_Success, "该版本已上传");
                    return result;
                }
                result.setResult(ApiErrorCode::ApiError_CodeAlreadyExists, "该版本号已存在");
                return result;
            }
        }

        // 同一个管理员、同一个文件（sha256+大小）找回未完成会话；全量与差量互不混淆
        auto sessionRows = db->execSqlSync(
            "select id, temp_name, uploaded_bytes from installer_upload_session "
            "where user_id = $1 and file_sha256 = $2 and file_size = $3 and status = 0 "
            "  and kind = $4 and coalesce(from_version, '') = $5 "
            "order by updated_at desc limit 1",
            userId, sha, fileSize, normalizedKind, fromValue);
        if (!sessionRows.empty())
        {
            const std::string uploadId = sessionRows[0]["id"].as<std::string>();
            const std::string tempName = sessionRows[0]["temp_name"].as<std::string>();
            const auto tempPath = std::filesystem::path(UploadTempDir()) /
                                  std::filesystem::path(tempName).filename();

            int64_t actual = FileSizeOrZero(tempPath);
            if (actual < 0 || actual > fileSize)
            {
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                actual = 0;
            }

            db->execSqlSync(
                "update installer_upload_session "
                "set version = $2, build_no = $3, notes = $4, min_version = $5, "
                "    uploaded_bytes = $6, file_name = $7, updated_at = now(), "
                "    kind = $8, from_version = $9, manifest = $10::jsonb where id = $1",
                uploadId, version, buildNo, notes, minVersion, actual, safeName,
                normalizedKind, fromValue, manifestText);

            result.jsondata["uploadId"] = uploadId;
            result.jsondata["offset"] = static_cast<Json::Int64>(actual);
            result.jsondata["chunkSize"] = static_cast<Json::Int64>(kUploadChunkSize);
            result.jsondata["resumed"] = actual > 0;
            result.jsondata["kind"] = normalizedKind;
            if (isDelta)
            {
                result.jsondata["fromVersion"] = fromVersion;
            }
            result.setResult(ApiErrorCode::ApiError_Success, "resume upload");
            return result;
        }

        CleanupStaleUploadSessions(db);

        const std::string uploadId = drogon::utils::getUuid();
        const std::string tempName = uploadId + ".part";
        const std::filesystem::path tempDir = UploadTempDir();
        const std::filesystem::path tempPath = tempDir / tempName;

        std::error_code ec;
        std::filesystem::create_directories(tempDir, ec);
        if (ec)
        {
            LOG_ERROR << "创建安装包临时目录失败: " << tempDir << " " << ec.message();
            result.setResult(ApiErrorCode::ApiError_InternalError, "创建临时目录失败");
            return result;
        }
        {
            std::ofstream ofs(tempPath, std::ios::binary | std::ios::trunc);
            if (!ofs)
            {
                result.setResult(ApiErrorCode::ApiError_InternalError, "创建临时文件失败");
                return result;
            }
        }

        try
        {
            db->execSqlSync(
                "insert into installer_upload_session "
                "(id, user_id, version, build_no, notes, min_version, file_name, file_size, "
                " file_sha256, temp_name, uploaded_bytes, status, kind, from_version, manifest, product) "
                "values ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, 0, 0, $11, $12, $13::jsonb, $14)",
                uploadId, userId, version, buildNo, notes, minVersion, safeName, fileSize,
                sha, tempName, normalizedKind, fromValue, manifestText, product);
        }
        catch (...)
        {
            std::error_code removeEc;
            std::filesystem::remove(tempPath, removeEc);
            throw;
        }

        result.jsondata["uploadId"] = uploadId;
        result.jsondata["offset"] = static_cast<Json::Int64>(0);
        result.jsondata["chunkSize"] = static_cast<Json::Int64>(kUploadChunkSize);
        result.jsondata["resumed"] = false;
        result.jsondata["kind"] = normalizedKind;
        if (isDelta)
        {
            result.jsondata["fromVersion"] = fromVersion;
        }
        result.setResult(ApiErrorCode::ApiError_Success, "upload session created");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminInitUpload 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminUploadChunk(int userId,
                                           const std::string &uploadId,
                                           int64_t offset,
                                           std::string_view data)
{
    HttpResult result;
    if (uploadId.empty() || uploadId.size() > 64 || offset < 0)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "上传会话参数不合法");
        return result;
    }
    if (data.size() > kMaxChunkBytes)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "分片过大");
        return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        std::lock_guard<std::mutex> fileLock(g_uploadFileMutex);
        auto rows = db->execSqlSync(
            "select temp_name, file_size, status from installer_upload_session "
            "where id = $1 and user_id = $2",
            uploadId, userId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "上传会话不存在");
            return result;
        }
        if (rows[0]["status"].as<int>() != 0)
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "上传会话已完成");
            return result;
        }

        const int64_t fileSize = rows[0]["file_size"].as<int64_t>();
        const std::string tempName = rows[0]["temp_name"].as<std::string>();
        const auto tempPath = std::filesystem::path(UploadTempDir()) /
                              std::filesystem::path(tempName).filename();
        const int64_t actual = FileSizeOrZero(tempPath);

        // 上次响应丢失时客户端会拿旧 offset 重发：直接返回真实偏移让客户端重同步
        if (offset != actual)
        {
            result.jsondata["offset"] = static_cast<Json::Int64>(actual);
            result.setResult(ApiErrorCode::ApiError_Success, "offset resync");
            return result;
        }
        if (actual + static_cast<int64_t>(data.size()) > fileSize)
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "分片超出安装包大小");
            return result;
        }
        if (!data.empty())
        {
            std::ofstream ofs(tempPath, std::ios::binary | std::ios::app);
            if (!ofs)
            {
                result.setResult(ApiErrorCode::ApiError_InternalError, "写入临时文件失败");
                return result;
            }
            ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
            ofs.flush();
            if (!ofs)
            {
                result.setResult(ApiErrorCode::ApiError_InternalError, "写入临时文件失败");
                return result;
            }
        }

        const int64_t newOffset = actual + static_cast<int64_t>(data.size());
        db->execSqlSync(
            "update installer_upload_session set uploaded_bytes = $2, updated_at = now() "
            "where id = $1",
            uploadId, newOffset);

        result.jsondata["offset"] = static_cast<Json::Int64>(newOffset);
        result.setResult(ApiErrorCode::ApiError_Success, "chunk stored");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminUploadChunk 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminCompleteUpload(int userId, const std::string &uploadId)
{
    HttpResult result;
    if (uploadId.empty() || uploadId.size() > 64)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "上传会话参数不合法");
        return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        std::lock_guard<std::mutex> fileLock(g_uploadFileMutex);
        auto rows = db->execSqlSync(
            "select version, build_no, notes, min_version, file_name, file_size, file_sha256, "
            "       temp_name, status, installer_id, delta_id, coalesce(kind, 'full') as kind, "
            "       coalesce(from_version, '') as from_version, manifest, "
            "       coalesce(product, 'pdms') as product "
            "from installer_upload_session where id = $1 and user_id = $2",
            uploadId, userId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "上传会话不存在");
            return result;
        }

        const auto &session = rows[0];
        const int status = session["status"].as<int>();
        const int installerId = session["installer_id"].isNull() ? 0 : session["installer_id"].as<int>();
        const int deltaId = session["delta_id"].isNull() ? 0 : session["delta_id"].as<int>();
        const bool isDelta = session["kind"].as<std::string>() == "delta";
        const std::string product = session["product"].as<std::string>();

        // 重复 complete（上次响应丢失）直接返回已有记录
        if (status == 1 && isDelta && deltaId > 0)
        {
            auto deltaRows = db->execSqlSync(
                "select id, from_version, to_version, build_no, file_name, size_bytes, "
                "       coalesce(sha256, '') as sha256, status "
                "from update_delta where id = $1",
                deltaId);
            if (deltaRows.empty())
            {
                result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
                return result;
            }
            const auto &row = deltaRows[0];
            FillDeltaJson(result.jsondata,
                          row["id"].as<int>(),
                          row["from_version"].as<std::string>(),
                          row["to_version"].as<std::string>(),
                          row["build_no"].isNull() ? 0 : row["build_no"].as<int64_t>(),
                          row["file_name"].as<std::string>(),
                          row["size_bytes"].isNull() ? 0 : row["size_bytes"].as<int64_t>(),
                          row["sha256"].as<std::string>(),
                          row["status"].as<int>());
            result.setResult(ApiErrorCode::ApiError_Success, "上传已完成");
            return result;
        }
        if (status == 1 && !isDelta && installerId > 0)
        {
            auto instRows = db->execSqlSync(
                "select id, version, build_no, file_name, size_bytes, coalesce(sha256, '') as sha256, "
                "       coalesce(min_version, '') as min_version, status "
                "from installer_version where id = $1",
                installerId);
            if (instRows.empty())
            {
                result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
                return result;
            }
            const auto &inst = instRows[0];
            FillInstallerJson(result.jsondata,
                              inst["id"].as<int>(),
                              inst["version"].as<std::string>(),
                              inst["build_no"].isNull() ? 0 : inst["build_no"].as<int64_t>(),
                              inst["file_name"].as<std::string>(),
                              inst["size_bytes"].isNull() ? 0 : inst["size_bytes"].as<int64_t>(),
                              inst["sha256"].as<std::string>(),
                              inst["min_version"].as<std::string>(),
                              inst["status"].as<int>());
            result.setResult(ApiErrorCode::ApiError_Success, "上传已完成");
            return result;
        }

        const std::string version = session["version"].as<std::string>();
        const std::string safeName = session["file_name"].as<std::string>();
        const std::string fromVersion = session["from_version"].as<std::string>();
        if (!IsSafeVersion(version) || safeName.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "上传会话中的版本号或文件名不合法");
            return result;
        }
        if (isDelta && !IsSafeVersion(fromVersion))
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "差量包基线版本不合法");
            return result;
        }
        const int64_t fileSize = session["file_size"].as<int64_t>();
        const std::string expectedSha = session["file_sha256"].as<std::string>();
        const std::string tempName = session["temp_name"].as<std::string>();
        const auto tempPath = std::filesystem::path(UploadTempDir()) /
                              std::filesystem::path(tempName).filename();

        const int64_t actual = FileSizeOrZero(tempPath);
        if (actual != fileSize)
        {
            result.jsondata["offset"] = static_cast<Json::Int64>(actual);
            result.setResult(ApiErrorCode::ApiError_InvalidOperation,
                             "安装包尚未上传完整，请继续续传");
            return result;
        }

        std::string actualSha;
        if (!Sha256FileHex(tempPath, actualSha))
        {
            result.setResult(ApiErrorCode::ApiError_InternalError, "计算文件 sha256 失败");
            return result;
        }
        if (!HexEqualIgnoreCase(actualSha, expectedSha))
        {
            std::error_code ec;
            std::filesystem::remove(tempPath, ec);
            db->execSqlSync("delete from installer_upload_session where id = $1", uploadId);
            result.setResult(ApiErrorCode::ApiError_InvalidOperation,
                             "文件校验失败（sha256 不一致），已清除临时文件，请重新上传");
            return result;
        }

        if (isDelta)
        {
            const std::string manifestText =
                session["manifest"].isNull() ? "" : session["manifest"].as<std::string>();
            Json::Value manifest;
            if (!ParseManifest(manifestText, manifest) || !IsValidManifest(manifest))
            {
                result.setResult(ApiErrorCode::ApiError_InvalidOperation,
                                 "差量清单缺失或不合法，请重新上传");
                return result;
            }

            auto deltaDupRows = db->execSqlSync(
                "select id, from_version, to_version, build_no, file_name, size_bytes, "
                "       coalesce(sha256, '') as sha256, status "
                "from update_delta where product = $3 and from_version = $1 and to_version = $2",
                fromVersion, version, product);
            if (!deltaDupRows.empty())
            {
                const auto &row = deltaDupRows[0];
                if (!HexEqualIgnoreCase(row["sha256"].as<std::string>(), actualSha))
                {
                    result.setResult(ApiErrorCode::ApiError_CodeAlreadyExists, "该基线的差量包已存在");
                    return result;
                }
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                db->execSqlSync(
                    "update installer_upload_session set status = 1, delta_id = $2, "
                    "temp_name = '', uploaded_bytes = file_size, updated_at = now() where id = $1",
                    uploadId, row["id"].as<int>());
                FillDeltaJson(result.jsondata,
                              row["id"].as<int>(),
                              row["from_version"].as<std::string>(),
                              row["to_version"].as<std::string>(),
                              row["build_no"].isNull() ? 0 : row["build_no"].as<int64_t>(),
                              row["file_name"].as<std::string>(),
                              row["size_bytes"].isNull() ? 0 : row["size_bytes"].as<int64_t>(),
                              row["sha256"].as<std::string>(),
                              row["status"].as<int>());
                result.setResult(ApiErrorCode::ApiError_Success, "该基线的差量包已上传");
                return result;
            }

            const std::filesystem::path deltaDir = std::filesystem::path(StoreDir()) / "delta" /
                                                   (version + "_from_" + fromVersion);
            std::error_code ec;
            std::filesystem::create_directories(deltaDir, ec);
            if (ec)
            {
                LOG_ERROR << "创建差量包目录失败: " << deltaDir << " " << ec.message();
                result.setResult(ApiErrorCode::ApiError_InternalError, "创建存储目录失败");
                return result;
            }
            const std::filesystem::path deltaTarget = deltaDir / safeName;
            std::filesystem::remove(deltaTarget, ec);
            std::filesystem::rename(tempPath, deltaTarget, ec);
            if (ec)
            {
                std::error_code copyEc;
                std::filesystem::copy_file(tempPath, deltaTarget,
                                           std::filesystem::copy_options::overwrite_existing, copyEc);
                if (copyEc)
                {
                    LOG_ERROR << "移动差量包失败: " << tempPath << " -> " << deltaTarget
                              << " " << copyEc.message();
                    result.setResult(ApiErrorCode::ApiError_InternalError, "保存差量包失败");
                    return result;
                }
                std::error_code removeEc;
                std::filesystem::remove(tempPath, removeEc);
            }

            const int64_t deltaBuildNo =
                session["build_no"].isNull() ? 0 : session["build_no"].as<int64_t>();
            int newDeltaId = 0;
            try
            {
                auto insertRows = db->execSqlSync(
                    "insert into update_delta "
                    "(from_version, to_version, build_no, file_name, file_path, size_bytes, "
                    " sha256, manifest, status, product) "
                    "values ($1, $2, $3::bigint, $4, $5, $6::bigint, $7, $8::jsonb, 0, $9) "
                    "returning id",
                    fromVersion, version, deltaBuildNo, safeName, deltaTarget.string(),
                    fileSize, actualSha, manifestText, product);
                if (insertRows.empty())
                {
                    result.setResult(ApiErrorCode::ApiError_DatabaseError);
                    std::filesystem::remove(deltaTarget, ec);
                    return result;
                }
                newDeltaId = insertRows[0]["id"].as<int>();
            }
            catch (...)
            {
                std::filesystem::remove(deltaTarget, ec);
                throw;
            }

            db->execSqlSync(
                "update installer_upload_session set status = 1, delta_id = $2, "
                "temp_name = '', uploaded_bytes = file_size, updated_at = now() where id = $1",
                uploadId, newDeltaId);

            FillDeltaJson(result.jsondata, newDeltaId, fromVersion, version, deltaBuildNo,
                          safeName, fileSize, actualSha, 0);
            result.setResult(ApiErrorCode::ApiError_Success, "差量包上传完成，待发布");
            return result;
        }

        // 版本号可能在上传期间被另一个请求占用
        auto dupRows = db->execSqlSync(
            "select id, version, build_no, file_name, size_bytes, coalesce(sha256, '') as sha256, "
            "       coalesce(min_version, '') as min_version, status "
            "from installer_version where product = $2 and version = $1",
            version, product);
        if (!dupRows.empty())
        {
            const auto &dup = dupRows[0];
            if (HexEqualIgnoreCase(dup["sha256"].as<std::string>(), actualSha))
            {
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                db->execSqlSync(
                    "update installer_upload_session set status = 1, installer_id = $2, "
                    "temp_name = '', uploaded_bytes = file_size, updated_at = now() where id = $1",
                    uploadId, dup["id"].as<int>());
                FillInstallerJson(result.jsondata,
                                  dup["id"].as<int>(),
                                  dup["version"].as<std::string>(),
                                  dup["build_no"].isNull() ? 0 : dup["build_no"].as<int64_t>(),
                                  dup["file_name"].as<std::string>(),
                                  dup["size_bytes"].isNull() ? 0 : dup["size_bytes"].as<int64_t>(),
                                  dup["sha256"].as<std::string>(),
                                  dup["min_version"].as<std::string>(),
                                  dup["status"].as<int>());
                result.setResult(ApiErrorCode::ApiError_Success, "该版本已上传");
                return result;
            }
            result.setResult(ApiErrorCode::ApiError_CodeAlreadyExists, "该版本号已存在");
            return result;
        }

        const std::filesystem::path dir = std::filesystem::path(StoreDir()) / version;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec)
        {
            LOG_ERROR << "创建安装包目录失败: " << dir << " " << ec.message();
            result.setResult(ApiErrorCode::ApiError_InternalError, "创建存储目录失败");
            return result;
        }
        const std::filesystem::path target = dir / safeName;
        std::filesystem::remove(target, ec);
        std::filesystem::rename(tempPath, target, ec);
        if (ec)
        {
            std::error_code copyEc;
            std::filesystem::copy_file(tempPath, target,
                                       std::filesystem::copy_options::overwrite_existing, copyEc);
            if (copyEc)
            {
                LOG_ERROR << "移动安装包失败: " << tempPath << " -> " << target
                          << " " << copyEc.message();
                result.setResult(ApiErrorCode::ApiError_InternalError, "保存安装包失败");
                return result;
            }
            std::error_code removeEc;
            std::filesystem::remove(tempPath, removeEc);
        }

        const int64_t buildNo = session["build_no"].isNull() ? 0 : session["build_no"].as<int64_t>();
        const std::string notes = session["notes"].isNull() ? "" : session["notes"].as<std::string>();
        const std::string minVersion = session["min_version"].isNull()
            ? "" : session["min_version"].as<std::string>();

        int newId = 0;
        try
        {
            auto insertRows = db->execSqlSync(
                "insert into installer_version "
                "(version, build_no, file_name, file_path, size_bytes, sha256, notes, min_version, status, product) "
                "values ($1, $2::bigint, $3, $4, $5::bigint, $6, $7, $8, 0, $9) returning id",
                version, buildNo, safeName, target.string(), fileSize, actualSha, notes, minVersion,
                product);
            if (insertRows.empty())
            {
                result.setResult(ApiErrorCode::ApiError_DatabaseError);
                std::filesystem::remove(target, ec);
                return result;
            }
            newId = insertRows[0]["id"].as<int>();
        }
        catch (...)
        {
            std::filesystem::remove(target, ec);
            throw;
        }

        db->execSqlSync(
            "update installer_upload_session set status = 1, installer_id = $2, "
            "temp_name = '', uploaded_bytes = file_size, updated_at = now() where id = $1",
            uploadId, newId);

        // 全量包落库后自动生成与上一版本的文件级差量（后台任务，失败不影响上传结果）
        DeltaBuilder::EnqueueAutoBuild(newId, product);

        FillInstallerJson(result.jsondata, newId, version, buildNo, safeName, fileSize,
                          actualSha, minVersion, 0);
        result.setResult(ApiErrorCode::ApiError_Success, "上传完成，待发布");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminCompleteUpload 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminUploadInstaller(const std::string &version,
                                               const std::string &notes,
                                               int64_t buildNo,
                                               const std::string &minVersion,
                                               const std::string &fileName,
                                               std::string_view content,
                                               const std::string &product)
{
    HttpResult result;
    if (version.empty() || fileName.empty() || content.empty())
    {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "version / file 不能为空");
        return result;
    }
    // 只接受安装包后缀，避免把任意文件放到下载目录
    const std::string lower = [&fileName]() {
        std::string s = fileName;
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }();
    if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".exe") != 0)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "只接受 .exe 安装包");
        return result;
    }
    // 文件名只取 basename，避免路径穿越
    std::string safeName = fileName;
    const auto slash = safeName.find_last_of("/\\");
    if (slash != std::string::npos)
    {
        safeName = safeName.substr(slash + 1);
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto existRows = db->execSqlSync(
            "select 1 from installer_version where product = $2 and version = $1",
            version, product);
        if (!existRows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_CodeAlreadyExists, "该版本号已存在");
            return result;
        }

        const std::filesystem::path dir = std::filesystem::path(StoreDir()) / version;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec)
        {
            LOG_ERROR << "创建安装包目录失败: " << dir << " " << ec.message();
            result.setResult(ApiErrorCode::ApiError_InternalError, "创建存储目录失败");
            return result;
        }

        const std::filesystem::path target = dir / safeName;
        {
            std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
            if (!ofs)
            {
                result.setResult(ApiErrorCode::ApiError_InternalError, "写入安装包失败");
                return result;
            }
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        }

        const std::string sha = Sha256Hex(content);
        auto rows = db->execSqlSync(
            "insert into installer_version "
            "(version, build_no, file_name, file_path, size_bytes, sha256, notes, min_version, status, product) "
            "values ($1, $2::bigint, $3, $4, $5::bigint, $6, $7, $8, 0, $9) "
            "returning id",
            version, buildNo, safeName, target.string(),
            static_cast<int64_t>(content.size()), sha, notes, minVersion, product);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_DatabaseError);
            return result;
        }

        const int uploadedId = rows[0]["id"].as<int>();
        // 一次性上传（管理页）同样触发自动差量生成
        DeltaBuilder::EnqueueAutoBuild(uploadedId, product);

        result.jsondata["id"] = uploadedId;
        result.jsondata["version"] = version;
        result.jsondata["buildNo"] = static_cast<Json::Int64>(buildNo);
        result.jsondata["fileName"] = safeName;
        result.jsondata["sizeBytes"] = static_cast<Json::Int64>(content.size());
        result.jsondata["sha256"] = sha;
        result.jsondata["minVersion"] = minVersion;
        result.jsondata["status"] = 0;
        result.setResult(ApiErrorCode::ApiError_Success, "上传成功，待发布");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminUploadInstaller 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminPublishInstaller(int installerId)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, version, coalesce(product, 'pdms') as product "
            "from installer_version where id = $1", installerId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }

        const std::string publishedVersion = rows[0]["version"].as<std::string>();
        const std::string product = rows[0]["product"].as<std::string>();

        // 同一时刻只保留一个已发布版本，其余置为下线（记录仍保留）
        db->execSqlSync(
            "with unpublish as (update installer_version set status = 2 "
            " where product = $2 and status = 1) "
            "update installer_version set status = 1, published_at = now() where id = $1",
            installerId, product);

        // 自动生成的差量包随全量一起生效；还没生成完则在任务完成时按发布状态落库
        DeltaBuilder::PublishAutoDelta(publishedVersion, product);

        result.jsondata["id"] = installerId;
        result.jsondata["version"] = publishedVersion;
        result.jsondata["status"] = 1;
        result.setResult(ApiErrorCode::ApiError_Success, "已发布");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminPublishInstaller 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminUpdateInstaller(int installerId,
                                               const std::string &version,
                                               int64_t buildNo,
                                               const std::string &notes,
                                               const std::string &minVersion)
{
    HttpResult result;
    if (version.empty())
    {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "版本号不能为空");
        return result;
    }
    if (version.size() > 64 || minVersion.size() > 64)
    {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "版本号/最低版本长度不能超过 64");
        return result;
    }
    if (buildNo < 0)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "构建号不能为负数");
        return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, version, status, coalesce(product, 'pdms') as product "
            "from installer_version where id = $1", installerId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }
        const std::string product = rows[0]["product"].as<std::string>();

        if (version != rows[0]["version"].as<std::string>())
        {
            auto dupRows = db->execSqlSync(
                "select 1 from installer_version where product = $3 and version = $1 and id <> $2",
                version, installerId, product);
            if (!dupRows.empty())
            {
                result.setResult(ApiErrorCode::ApiError_CodeAlreadyExists, "该版本号已存在");
                return result;
            }
        }

        // 只改元数据：磁盘文件与 file_path 保持不动，下载时仍按这条记录取文件
        const std::string oldVersion = rows[0]["version"].as<std::string>();
        const int oldStatus = rows[0]["status"].as<int>();
        db->execSqlSync(
            "update installer_version set version = $2, build_no = $3::bigint, "
            "       notes = $4, min_version = $5 where id = $1",
            installerId, version, buildNo, notes, minVersion);
        if (version != oldVersion)
        {
            // 版本号变了，按旧版本自动生成的差量已无意义
            DeltaBuilder::RemoveAutoDeltasForVersion(oldVersion, product);
            if (oldStatus == 1)
            {
                // 正在发布的版本改了号，按新号重新生成差量
                DeltaBuilder::EnqueueAutoBuild(installerId, product);
            }
        }

        result.jsondata["id"] = installerId;
        result.jsondata["version"] = version;
        result.jsondata["buildNo"] = static_cast<Json::Int64>(buildNo);
        result.jsondata["notes"] = notes;
        result.jsondata["minVersion"] = minVersion;
        result.setResult(ApiErrorCode::ApiError_Success, "安装包信息已更新");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminUpdateInstaller 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminOfflineInstaller(int installerId)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, version, status from installer_version where id = $1", installerId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }

        db->execSqlSync(
            "update installer_version set status = 2 where id = $1", installerId);

        result.jsondata["id"] = installerId;
        result.jsondata["version"] = rows[0]["version"].as<std::string>();
        result.jsondata["status"] = 2;
        result.setResult(ApiErrorCode::ApiError_Success, "已下线");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminOfflineInstaller 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminDeleteInstaller(int installerId)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    std::string filePath;
    std::string version;
    std::string product;
    try
    {
        auto rows = db->execSqlSync(
            "select version, status, coalesce(file_path, '') as file_path, "
            "       coalesce(product, 'pdms') as product "
            "from installer_version where id = $1",
            installerId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }
        version = rows[0]["version"].as<std::string>();
        filePath = rows[0]["file_path"].as<std::string>();
        product = rows[0]["product"].as<std::string>();

        // 已发布的版本先下线再删，避免正在检查更新的客户端拿到一个不存在的下载
        if (rows[0]["status"].as<int>() == 1)
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "已发布的版本请先下线再删除");
            return result;
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminDeleteInstaller 查询失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
        return result;
    }

    try
    {
        // 先删库记录：删不掉就保留文件，避免出现"文件没了记录还在"
        db->execSqlSync("delete from installer_version where id = $1", installerId);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminDeleteInstaller 删除记录失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
        return result;
    }

    std::error_code ec;
    if (!filePath.empty())
    {
        std::filesystem::remove(filePath, ec);
    }
    const std::filesystem::path dir = std::filesystem::path(StoreDir()) / version;
    std::filesystem::remove_all(dir, ec);

    DeltaBuilder::RemoveAutoDeltasForVersion(version, product);

    result.jsondata["id"] = installerId;
    result.jsondata["version"] = version;
    result.setResult(ApiErrorCode::ApiError_Success, "安装包已删除");
    return result;
}

HttpResult UpdateService::AdminListInstallers(const std::string &product)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, version, build_no, file_name, size_bytes, sha256, notes, min_version, status, "
            "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
            "       to_char(published_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as published_at "
            "from installer_version where product = $1 order by id desc", product);

        Json::Value items(Json::arrayValue);
        for (const auto &r : rows)
        {
            Json::Value item;
            item["id"] = r["id"].as<int>();
            item["version"] = r["version"].as<std::string>();
            item["buildNo"] = static_cast<Json::Int64>(r["build_no"].isNull() ? 0 : r["build_no"].as<int64_t>());
            item["fileName"] = r["file_name"].as<std::string>();
            item["sizeBytes"] =
                r["size_bytes"].isNull() ? 0 : static_cast<Json::Int64>(r["size_bytes"].as<int64_t>());
            item["sha256"] = r["sha256"].as<std::string>();
            item["notes"] = r["notes"].isNull() ? "" : r["notes"].as<std::string>();
            item["minVersion"] = r["min_version"].isNull() ? "" : r["min_version"].as<std::string>();
            item["status"] = r["status"].as<int>();
            item["createdAt"] = r["created_at"].isNull() ? "" : r["created_at"].as<std::string>();
            item["publishedAt"] = r["published_at"].isNull() ? "" : r["published_at"].as<std::string>();
            items.append(item);
        }
        result.jsondata["installers"] = items;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminListInstallers 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminPublishDelta(int deltaId)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, from_version, to_version from update_delta where id = $1", deltaId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }

        // 不同基线可以同时发布（各自服务对应版本的老客户端），不下线其它差量
        db->execSqlSync(
            "update update_delta set status = 1, published_at = now() where id = $1", deltaId);

        result.jsondata["id"] = deltaId;
        result.jsondata["fromVersion"] = rows[0]["from_version"].as<std::string>();
        result.jsondata["toVersion"] = rows[0]["to_version"].as<std::string>();
        result.jsondata["status"] = 1;
        result.setResult(ApiErrorCode::ApiError_Success, "差量包已发布");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminPublishDelta 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminOfflineDelta(int deltaId)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, from_version, to_version from update_delta where id = $1", deltaId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }

        db->execSqlSync("update update_delta set status = 2 where id = $1", deltaId);

        result.jsondata["id"] = deltaId;
        result.jsondata["fromVersion"] = rows[0]["from_version"].as<std::string>();
        result.jsondata["toVersion"] = rows[0]["to_version"].as<std::string>();
        result.jsondata["status"] = 2;
        result.setResult(ApiErrorCode::ApiError_Success, "差量包已下线");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminOfflineDelta 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::AdminDeleteDelta(int deltaId)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    std::string fromVersion;
    std::string toVersion;
    std::string filePath;
    try
    {
        auto rows = db->execSqlSync(
            "select from_version, to_version, coalesce(file_path, '') as file_path, status "
            "from update_delta where id = $1",
            deltaId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }
        fromVersion = rows[0]["from_version"].as<std::string>();
        toVersion = rows[0]["to_version"].as<std::string>();
        filePath = rows[0]["file_path"].as<std::string>();
        if (rows[0]["status"].as<int>() == 1)
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "已发布的差量包请先下线再删除");
            return result;
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminDeleteDelta 查询失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
        return result;
    }

    try
    {
        db->execSqlSync("delete from update_delta where id = $1", deltaId);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminDeleteDelta 删除记录失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
        return result;
    }

    std::error_code ec;
    if (!filePath.empty())
    {
        std::filesystem::remove(filePath, ec);
    }
    std::filesystem::remove_all(
        std::filesystem::path(StoreDir()) / "delta" / (toVersion + "_from_" + fromVersion), ec);

    result.jsondata["id"] = deltaId;
    result.jsondata["fromVersion"] = fromVersion;
    result.jsondata["toVersion"] = toVersion;
    result.setResult(ApiErrorCode::ApiError_Success, "差量包已删除");
    return result;
}

HttpResult UpdateService::AdminListDeltas(const std::string &product)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, from_version, to_version, build_no, file_name, size_bytes, sha256, status, "
            "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
            "       to_char(published_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as published_at "
            "from update_delta where product = $1 order by id desc", product);

        Json::Value items(Json::arrayValue);
        for (const auto &r : rows)
        {
            Json::Value item;
            FillDeltaJson(item,
                          r["id"].as<int>(),
                          r["from_version"].as<std::string>(),
                          r["to_version"].as<std::string>(),
                          r["build_no"].isNull() ? 0 : r["build_no"].as<int64_t>(),
                          r["file_name"].as<std::string>(),
                          r["size_bytes"].isNull() ? 0 : r["size_bytes"].as<int64_t>(),
                          r["sha256"].isNull() ? "" : r["sha256"].as<std::string>(),
                          r["status"].as<int>());
            item["createdAt"] = r["created_at"].isNull() ? "" : r["created_at"].as<std::string>();
            item["publishedAt"] = r["published_at"].isNull() ? "" : r["published_at"].as<std::string>();
            items.append(item);
        }
        result.jsondata["deltas"] = items;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AdminListDeltas 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::PublicReleases(int limit, const std::string &product)
{
    HttpResult result;
    if (limit < 1 || limit > 2)
    {
        limit = 2;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select id, version, build_no, file_name, file_path, size_bytes, "
            "       coalesce(sha256, '') as sha256, coalesce(notes, '') as notes, "
            "       to_char(published_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as published_at "
            "from installer_version "
            "where product = $2 and status in (1, 2) "
            "  and file_name is not null and file_name <> '' "
            "order by id desc limit $1::int",
            limit, product);

        Json::Value items(Json::arrayValue);
        for (const auto &row : rows)
        {
            const std::string fileName = row["file_name"].as<std::string>();
            const std::string filePath = row["file_path"].as<std::string>();
            std::error_code ec;
            if (!std::filesystem::exists(filePath, ec))
            {
                LOG_WARN << "公开安装包文件缺失，已跳过: " << filePath;
                continue;
            }

            const int64_t buildNo = row["build_no"].isNull() ? 0 : row["build_no"].as<int64_t>();
            std::string buildAt;
            const std::string buildText = std::to_string(buildNo);
            if (buildText.size() == 12)
            {
                buildAt = buildText.substr(0, 4) + "-" + buildText.substr(4, 2) + "-" +
                          buildText.substr(6, 2) + " " + buildText.substr(8, 2) + ":" +
                          buildText.substr(10, 2);
            }

            Json::Value item;
            item["version"] = row["version"].as<std::string>();
            item["buildNo"] = static_cast<Json::Int64>(buildNo);
            item["buildAt"] = buildAt;
            item["fileName"] = fileName;
            item["sizeBytes"] = row["size_bytes"].isNull()
                ? 0 : static_cast<Json::Int64>(row["size_bytes"].as<int64_t>());
            item["sha256"] = row["sha256"].as<std::string>();
            item["notes"] = PublicNotesText(row["notes"].as<std::string>());
            item["publishedAt"] = row["published_at"].isNull()
                ? std::string() : row["published_at"].as<std::string>();
            item["downloadUrl"] =
                DownloadBase() + row["version"].as<std::string>() +
                "?product=" + product;
            items.append(item);
        }

        result.jsondata["items"] = items;
        result.jsondata["count"] = static_cast<int>(items.size());
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "PublicReleases 查询失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult UpdateService::PublicDownloadInfo(const std::string &version,
                                             std::string &outFileName,
                                             const std::string &product)
{
    HttpResult result;
    if (!IsSafeVersion(version))
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "版本号不合法");
        return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select i.file_name, i.file_path from installer_version i "
            "join (select id from installer_version where product = $2 "
            "      and status in (1, 2) order by id desc limit 2) latest on latest.id = i.id "
            "where i.version = $1 order by i.id desc limit 1",
            version, product);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return result;
        }

        const std::string fileName = rows[0]["file_name"].as<std::string>();
        const std::string filePath = rows[0]["file_path"].as<std::string>();
        if (fileName.empty() || fileName.find('/') != std::string::npos ||
            fileName.find('\\') != std::string::npos || fileName.find("..") != std::string::npos)
        {
            result.setResult(ApiErrorCode::ApiError_InternalError, "安装包文件名不合法");
            return result;
        }
        std::error_code ec;
        if (!std::filesystem::exists(filePath, ec))
        {
            LOG_ERROR << "公开安装包文件缺失: " << filePath;
            result.setResult(ApiErrorCode::ApiError_InternalError, "安装包文件缺失");
            return result;
        }

        outFileName = fileName;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "PublicDownloadInfo 查询失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

bool UpdateService::ResolveDownload(int userId, const std::string &version,
                                    std::string &outPath, std::string &outFileName,
                                    HttpResult &errorResult,
                                    const std::string &kind,
                                    const std::string &fromVersion,
                                    const std::string &product)
{
    auto db = drogon::app().getDbClient();
    try
    {
        const AccessState access = QueryAccess(db, userId);
        if (!access.hasTeam)
        {
            errorResult.setResult(ApiErrorCode::ApiError_UserNotFound);
            return false;
        }
        if (!access.updateAuth && product != "ueaicad")
        {
            errorResult.setResult(ApiErrorCode::ApiError_FeatureNotAuthorized);
            return false;
        }

        const bool isDelta = NormalizeKind(kind) == "delta";
        if (isDelta)
        {
            if (!IsSafeVersion(fromVersion) || fromVersion.empty())
            {
                errorResult.setResult(ApiErrorCode::ApiError_MissingRequiredArgs,
                                      "下载差量包必须提供 fromVersion");
                return false;
            }
            auto rows = db->execSqlSync(
                "select file_path, file_name from update_delta "
                "where product = $3 and to_version = $1 and from_version = $2 "
                "  and status = 1 order by id desc limit 1",
                version, fromVersion, product);
            if (rows.empty())
            {
                errorResult.setResult(ApiErrorCode::ApiError_InstallerNotFound);
                return false;
            }
            outPath = rows[0]["file_path"].as<std::string>();
            outFileName = rows[0]["file_name"].as<std::string>();
        }
        else
        {
            auto rows = db->execSqlSync(
                "select file_path, file_name from installer_version "
                "where product = $2 and version = $1 and status = 1 "
                "order by id desc limit 1",
                version, product);
            if (rows.empty())
            {
                errorResult.setResult(ApiErrorCode::ApiError_InstallerNotFound);
                return false;
            }
            outPath = rows[0]["file_path"].as<std::string>();
            outFileName = rows[0]["file_name"].as<std::string>();
        }

        std::error_code ec;
        if (!std::filesystem::exists(outPath, ec))
        {
            LOG_ERROR << "安装包文件缺失: " << outPath;
            errorResult.setResult(ApiErrorCode::ApiError_InternalError, "安装包文件缺失");
            return false;
        }
        return true;
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "ResolveDownload 失败: " << e.base().what();
        errorResult.setResult(ApiErrorCode::ApiError_DatabaseError);
        return false;
    }
}

bool UpdateService::ResolveDeltaManifest(int userId, const std::string &toVersion,
                                         const std::string &fromVersion,
                                         Json::Value &outManifest,
                                         HttpResult &errorResult,
                                         const std::string &product)
{
    if (!IsSafeVersion(toVersion) || !IsSafeVersion(fromVersion))
    {
        errorResult.setResult(ApiErrorCode::ApiError_MissingRequiredArgs,
                              "版本号不合法");
        return false;
    }
    auto db = drogon::app().getDbClient();
    try
    {
        const AccessState access = QueryAccess(db, userId);
        if (!access.hasTeam)
        {
            errorResult.setResult(ApiErrorCode::ApiError_UserNotFound);
            return false;
        }
        if (!access.updateAuth && product != "ueaicad")
        {
            errorResult.setResult(ApiErrorCode::ApiError_FeatureNotAuthorized);
            return false;
        }

        auto rows = db->execSqlSync(
            "select manifest from update_delta "
            "where product = $3 and to_version = $1 and from_version = $2 "
            "  and status = 1 order by id desc limit 1",
            toVersion, fromVersion, product);
        if (rows.empty())
        {
            errorResult.setResult(ApiErrorCode::ApiError_InstallerNotFound);
            return false;
        }

        const std::string text = rows[0]["manifest"].isNull() ? "" : rows[0]["manifest"].as<std::string>();
        if (!ParseManifest(text, outManifest))
        {
            LOG_ERROR << "差量清单解析失败: " << toVersion << " from " << fromVersion;
            errorResult.setResult(ApiErrorCode::ApiError_InternalError, "差量清单损坏");
            return false;
        }
        return true;
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "ResolveDeltaManifest 失败: " << e.base().what();
        errorResult.setResult(ApiErrorCode::ApiError_DatabaseError);
        return false;
    }
}

} // namespace Services
} // namespace UEAdminAPI

/**
 * @file GitlabService.cpp
 * @brief GitLab API服务类实现文件
 * @details 该文件实现了与GitLab服务器进行交互的服务类，包括用户创建、删除、项目邀请及注册补偿恢复等功能
 * @version 1.1
 * @author UEAdminAPI团队
 * @date 2023-08-28
 */

#include "GitlabService.h"
#include "models/GitlabSyncTask.h"
#include "models/User.h"
#include "models/UserGitlabInfo.h"
#include "utils/AiCrypto.h"
#include "utils/ApiErrorCodes.h"
#include "utils/RandomGenerator.h"

#include <drogon/HttpClient.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/drogon.h>
#include <drogon/orm/Mapper.h>
#include <drogon/utils/Utilities.h>
#include <openssl/sha.h>
#include <trantor/utils/Date.h>
#include <trantor/utils/Logger.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <sstream>

using namespace drogon;
using namespace drogon::orm;
using namespace drogon_model::UEAdminAPI;
using namespace trantor;
using namespace UEAdminAPI::utils;

namespace UEAdminAPI {

namespace {

constexpr int kMaxErrorLength = 1024;
constexpr int kDefaultSyncLimit = 50;
constexpr int kMaxSyncLimit = 200;

std::string TrimString(const std::string &value) {
    size_t begin = 0;
    while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) {
        ++begin;
    }

    size_t end = value.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) {
        --end;
    }

    return value.substr(begin, end - begin);
}

std::string TruncateError(const std::string &err) {
    if (err.size() <= static_cast<size_t>(kMaxErrorLength)) {
        return err;
    }
    return err.substr(0, kMaxErrorLength);
}

std::string FormatJsonValue(const Json::Value &val) {
    if (val.isNull()) {
        return "";
    }
    if (val.isString()) {
        return val.asString();
    }
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, val);
}

std::string BuildHttpError(const char *action, int statusCode, const std::string_view &body) {
    std::ostringstream oss;
    oss << action << "，状态码: " << statusCode;
    if (!body.empty()) {
        oss << "，响应: " << body;
    }
    return TruncateError(oss.str());
}

std::string BuildNetworkError(const char *action, ReqResult result) {
    std::ostringstream oss;
    oss << action << "请求失败，ReqResult=" << static_cast<int>(result);
    return oss.str();
}

std::string DynamicTokenExpireDate() {
    std::time_t target = std::time(nullptr) + static_cast<std::time_t>(364) * 86400;
    std::tm tmBuf{};
#ifdef _WIN32
    gmtime_s(&tmBuf, &target);
#else
    gmtime_r(&target, &tmBuf);
#endif
    char dateBuf[16] = {0};
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &tmBuf);
    return std::string(dateBuf);
}

std::string Sha256RawKey(const std::string &rawSecret) {
    if (rawSecret.empty()) {
        return "";
    }
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char *>(rawSecret.data()), rawSecret.size(), digest);
    return std::string(reinterpret_cast<const char *>(digest), SHA256_DIGEST_LENGTH);
}

std::string ResolveSyncSecret(const Json::Value &config) {
    const char *envSecret = std::getenv("UE_GITLAB_SYNC_SECRET");
    if (envSecret && envSecret[0] != '\0') {
        return Sha256RawKey(envSecret);
    }

    if (config.isMember("GitLab") && config["GitLab"].isObject() &&
        config["GitLab"].isMember("SyncSecret") && config["GitLab"]["SyncSecret"].isString()) {
        const auto s = TrimString(config["GitLab"]["SyncSecret"].asString());
        if (!s.empty()) {
            return Sha256RawKey(s);
        }
    }

    if (config.isMember("AI") && config["AI"].isObject() &&
        config["AI"].isMember("Secret") && config["AI"]["Secret"].isString()) {
        const auto s = TrimString(config["AI"]["Secret"].asString());
        if (!s.empty()) {
            return Sha256RawKey(s);
        }
    }

    if (config.isMember("UserManage") && config["UserManage"].isObject() &&
        config["UserManage"].isMember("jwt_secret") && config["UserManage"]["jwt_secret"].isString()) {
        const auto s = TrimString(config["UserManage"]["jwt_secret"].asString());
        if (!s.empty()) {
            return Sha256RawKey(s);
        }
    }

    return "";
}

struct RecoverGuard {
    std::atomic<bool> &flag;
    explicit RecoverGuard(std::atomic<bool> &f) : flag(f) {}
    ~RecoverGuard() { flag.store(false, std::memory_order_release); }
};

bool ParseCreateUserResponse(const HttpResponsePtr &response, int32_t &gitId, std::string &errorOut) {
    if (!response) {
        errorOut = "创建GitLab用户响应为空";
        return false;
    }

    if (response->getStatusCode() != k201Created) {
        errorOut = BuildHttpError("创建GitLab用户失败", response->getStatusCode(), response->getBody());
        return false;
    }

    Json::Value responseJson;
    Json::Reader reader;
    if (!reader.parse(std::string(response->getBody()), responseJson)) {
        errorOut = TruncateError("解析GitLab创建用户响应失败: " + std::string(response->getBody()));
        return false;
    }

    if (!responseJson.isMember("id") || !responseJson["id"].isInt()) {
        errorOut = "GitLab创建用户响应中未找到用户ID";
        return false;
    }

    gitId = responseJson["id"].asInt();
    return true;
}

bool ParseInviteResponse(const HttpResponsePtr &response, std::string &errorOut) {
    if (!response) {
        errorOut = "邀请用户加入GitLab项目响应为空";
        return false;
    }

    if (static_cast<int>(response->getStatusCode()) >= 400) {
        errorOut = BuildHttpError("邀请用户加入GitLab项目失败", response->getStatusCode(), response->getBody());
        return false;
    }

    Json::Value responseJson;
    Json::Reader reader;
    if (!reader.parse(std::string(response->getBody()), responseJson)) {
        errorOut = TruncateError("解析GitLab邀请响应失败: " + std::string(response->getBody()));
        return false;
    }

    if (!responseJson.isMember("status") || !responseJson["status"].isString()) {
        errorOut = TruncateError("GitLab邀请响应中未找到status字段: " + std::string(response->getBody()));
        return false;
    }

    if (responseJson["status"].asString() != "success") {
        std::string message = responseJson.isMember("message")
            ? FormatJsonValue(responseJson["message"])
            : "未知错误";
        errorOut = TruncateError("邀请用户加入GitLab项目失败: " + message);
        return false;
    }

    return true;
}

bool ParseImpersonationTokenResponse(const HttpResponsePtr &response,
                                     std::string &impersonationToken,
                                     uint32_t &impersonationTokenId,
                                     std::string &errorOut) {
    if (!response) {
        errorOut = "创建GitLab模拟令牌响应为空";
        return false;
    }

    if (response->getStatusCode() != k201Created) {
        errorOut = BuildHttpError("创建GitLab模拟令牌失败", response->getStatusCode(), response->getBody());
        return false;
    }

    Json::Value responseJson;
    Json::Reader reader;
    if (!reader.parse(std::string(response->getBody()), responseJson)) {
        errorOut = TruncateError("解析GitLab模拟令牌响应失败: " + std::string(response->getBody()));
        return false;
    }

    if (!responseJson.isMember("token") || !responseJson["token"].isString()) {
        errorOut = "GitLab模拟令牌响应中未找到token字段";
        return false;
    }

    if (!responseJson.isMember("id") || !responseJson["id"].isInt()) {
        errorOut = "GitLab模拟令牌响应中未找到id字段";
        return false;
    }

    impersonationToken = responseJson["token"].asString();
    impersonationTokenId = responseJson["id"].asUInt();
    return true;
}

Json::Value BuildTaskJson(const GitlabSyncTask &task) {
    Json::Value item(Json::objectValue);
    item["id"] = task.getValueOfId();
    item["userId"] = task.getValueOfUserId();
    item["username"] = task.getValueOfUsername();
    item["email"] = task.getValueOfEmail();
    item["projectId"] = task.getValueOfProjectId();
    item["accessLevel"] = task.getValueOfAccessLevel();
    item["gitlabUserId"] = task.getGitlabUserId() ? Json::Value(task.getValueOfGitlabUserId()) : Json::nullValue;
    item["failedStep"] = task.getValueOfFailedStep();
    item["status"] = task.getValueOfStatus();
    item["retryCount"] = task.getValueOfRetryCount();
    item["lastError"] = task.getLastError() ? Json::Value(task.getValueOfLastError()) : Json::nullValue;
    item["lastAttemptAt"] = task.getLastAttemptAt()
        ? Json::Value(task.getValueOfLastAttemptAt().toFormattedStringLocal(false))
        : Json::nullValue;
    item["createdAt"] = task.getCreatedAt()
        ? Json::Value(task.getValueOfCreatedAt().toFormattedStringLocal(false))
        : Json::nullValue;
    item["updatedAt"] = task.getUpdatedAt()
        ? Json::Value(task.getValueOfUpdatedAt().toFormattedStringLocal(false))
        : Json::nullValue;
    return item;
}

} // namespace

GitlabService::GitlabService(const Json::Value &config) {
    _syncKey = ResolveSyncSecret(config);

    if (!config.isMember("GitLab") || !config["GitLab"].isObject()) {
        LOG_WARN << "GitLab配置缺失，GitLab同步功能将处于降级模式（注册失败将写入补偿表）";
        return;
    }

    const auto &gitlabConfig = config["GitLab"];

    if (gitlabConfig.isMember("AdminToken") && gitlabConfig["AdminToken"].isString()) {
        _gitlabAdminToken = TrimString(gitlabConfig["AdminToken"].asString());
    }
    if (_gitlabAdminToken.empty()) {
        LOG_WARN << "GitLab管理员令牌未配置或为空，GitLab同步将记录到补偿表";
    }

    std::string rawHost;
    if (gitlabConfig.isMember("ApiHost") && gitlabConfig["ApiHost"].isString()) {
        rawHost = TrimString(gitlabConfig["ApiHost"].asString());
    }

    if (gitlabConfig.isMember("TimeoutSec") && gitlabConfig["TimeoutSec"].isNumeric()) {
        double t = gitlabConfig["TimeoutSec"].asDouble();
        if (t > 0.0) {
            _timeoutSec = t;
        }
    }

    if (gitlabConfig.isMember("DefaultProjectId") && gitlabConfig["DefaultProjectId"].isInt()) {
        int pid = gitlabConfig["DefaultProjectId"].asInt();
        if (pid > 0) {
            _defaultProjectId = pid;
        }
    }

    if (gitlabConfig.isMember("SyncRetryIntervalSec") && gitlabConfig["SyncRetryIntervalSec"].isInt()) {
        int interval = gitlabConfig["SyncRetryIntervalSec"].asInt();
        if (interval >= 0) {
            _syncRetryIntervalSec = interval;
        }
    }

    if (rawHost.empty()) {
        LOG_WARN << "GitLab ApiHost 未配置或为空，GitLab同步将记录到补偿表";
        return;
    }

    if (rawHost.rfind("http://", 0) == 0) {
        _gitlabApiScheme = "http";
        _gitlabApiHost = rawHost.substr(7);
    } else if (rawHost.rfind("https://", 0) == 0) {
        _gitlabApiScheme = "https";
        _gitlabApiHost = rawHost.substr(8);
    } else {
        _gitlabApiScheme = "https";
        _gitlabApiHost = rawHost;
    }

    while (!_gitlabApiHost.empty() && _gitlabApiHost.back() == '/') {
        _gitlabApiHost.pop_back();
    }

    if (_gitlabApiHost.empty()) {
        LOG_WARN << "GitLab ApiHost 解析为空，GitLab同步将记录到补偿表";
        return;
    }

    _httpClient = HttpClient::newHttpClient(_gitlabApiScheme + "://" + _gitlabApiHost);
    _httpClient->setUserAgent("UEAdminAPI/1.0");

    LOG_INFO << "GitLabService 初始化完成，API地址: " << _gitlabApiScheme << "://" << _gitlabApiHost
             << "，超时: " << _timeoutSec << "s，默认项目: " << _defaultProjectId
             << "，后台补偿间隔: " << _syncRetryIntervalSec << "s";
}

bool GitlabService::checkAdminConfig() {
    if (_gitlabAdminToken.empty()) {
        LOG_WARN << "GitLab管理员令牌未配置";
        return false;
    }

    if (!_httpClient || _gitlabApiHost.empty()) {
        LOG_WARN << "GitLab HTTP客户端未初始化";
        return false;
    }

    return true;
}

std::string GitlabService::generateFakeEmail(const std::string &userName) {
    if (userName.empty()) {
        LOG_ERROR << "生成虚拟邮箱失败：用户名为空";
        return "";
    }

    std::string code = RandomGenerator::getRandNumberStr(6);
    return userName + "_" + code + "@email.uesoft.com";
}

bool GitlabService::createUser(const std::string &userName, const std::string &password,
                               const std::string &email, int32_t &git_id) {
    if (!checkAdminConfig()) {
        return false;
    }

    if (userName.empty() || password.empty()) {
        LOG_ERROR << "创建GitLab用户失败：用户名或密码为空";
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);
    req->setPath("/api/v4/users");
    setGitlabApiHeaders(req);

    Json::Value root;
    root["username"] = userName;
    root["name"] = userName;
    root["password"] = password;

    std::string emailFinal = email.empty() ? generateFakeEmail(userName) : email;
    root["email"] = emailFinal;
    root["skip_confirmation"] = true;

    req->setBody(root.toStyledString());

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("创建GitLab用户", result);
        return false;
    }

    std::string errorOut;
    if (!ParseCreateUserResponse(response, git_id, errorOut)) {
        LOG_ERROR << errorOut;
        return false;
    }

    LOG_INFO << "成功创建GitLab用户，用户名: " << userName
             << "，邮箱: " << emailFinal << "，GitLab ID: " << git_id;

    return true;
}

bool GitlabService::adminInvitationProject(int32_t projectId, AccessLevels access_level, int32_t git_id) {
    if (!checkAdminConfig()) {
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);

    std::stringstream ss;
    ss << "/api/v4/projects/" << projectId << "/invitations";
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    Json::Value root;
    root["user_id"] = std::to_string(git_id);
    root["access_level"] = access_level;

    req->setBody(root.toStyledString());

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("邀请用户加入GitLab项目", result);
        return false;
    }

    std::string errorOut;
    if (!ParseInviteResponse(response, errorOut)) {
        LOG_ERROR << errorOut;
        return false;
    }

    LOG_INFO << "成功邀请GitLab用户(ID: " << git_id << ")加入项目(ID: "
             << projectId << ")，权限级别: " << access_level;

    return true;
}

bool GitlabService::deleteUser(uint32_t id) {
    if (!checkAdminConfig()) {
        return false;
    }

    if (id < 10) {
        LOG_ERROR << "拒绝删除GitLab用户，ID过小: " << id;
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Delete);

    std::stringstream ss;
    ss << "/api/v4/users/" << id;
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("删除GitLab用户", result);
        return false;
    }

    if (response->getStatusCode() != k204NoContent) {
        LOG_ERROR << BuildHttpError("删除GitLab用户失败", response->getStatusCode(), response->getBody());
        return false;
    }

    LOG_INFO << "成功删除GitLab用户，ID: " << id;
    return true;
}

bool GitlabService::isExitedUser(uint32_t id) {
    if (!checkAdminConfig()) {
        return false;
    }

    if (id < 10) {
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Get);

    std::stringstream ss;
    ss << "/api/v4/users/" << id;
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("检查GitLab用户存在性", result);
        return false;
    }

    if (response->getStatusCode() != k200OK) {
        LOG_INFO << "GitLab用户不存在，ID: " << id;
        return false;
    }

    LOG_INFO << "GitLab用户存在，ID: " << id;
    return true;
}

bool GitlabService::modifyUserInfo(uint32_t id, std::unordered_map<std::string, std::string> &datas) {
    if (!checkAdminConfig()) {
        return false;
    }

    if (id < 10) {
        LOG_ERROR << "拒绝修改GitLab用户信息，ID过小: " << id;
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Put);

    std::stringstream ss;
    ss << "/api/v4/users/" << id;
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    Json::Value root;
    for (const auto &element : datas) {
        root[element.first] = element.second;
    }

    req->setBody(root.toStyledString());

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("修改GitLab用户信息", result);
        return false;
    }

    if (response->getStatusCode() != k200OK) {
        LOG_ERROR << BuildHttpError("修改GitLab用户信息失败", response->getStatusCode(), response->getBody());
        return false;
    }

    LOG_INFO << "成功修改GitLab用户信息，ID: " << id;
    return true;
}

bool GitlabService::modifyUserPassword(uint32_t id, const std::string &password) {
    std::unordered_map<std::string, std::string> datas;
    datas["password"] = password;
    return modifyUserInfo(id, datas);
}

bool GitlabService::createImpersonationToken(uint32_t id, std::string &impersonationToken, uint32_t &impersonationTokenId) {
    impersonationToken = "";

    if (!checkAdminConfig()) {
        return false;
    }

    if (id < 10) {
        LOG_ERROR << "拒绝为GitLab用户创建模拟令牌，ID过小: " << id;
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);

    std::stringstream ss;
    ss << "/api/v4/users/" << id << "/impersonation_tokens";
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    Json::Value root;
    root["user_id"] = id;
    root["name"] = "autopdms";
    root["expires_at"] = DynamicTokenExpireDate();
    root["scopes"].append("api");

    req->setBody(root.toStyledString());

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("创建GitLab模拟令牌", result);
        return false;
    }

    std::string errorOut;
    if (!ParseImpersonationTokenResponse(response, impersonationToken, impersonationTokenId, errorOut)) {
        LOG_ERROR << errorOut;
        return false;
    }

    LOG_INFO << "成功创建GitLab模拟令牌，用户ID: " << id << "，令牌ID: " << impersonationTokenId;
    return true;
}

bool GitlabService::deleteImpersonationToken(uint32_t id, uint32_t impersonationTokenId) {
    if (!checkAdminConfig()) {
        return false;
    }

    if (id < 10) {
        LOG_ERROR << "拒绝删除GitLab模拟令牌，用户ID过小: " << id;
        return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Delete);

    std::stringstream ss;
    ss << "/api/v4/users/" << id << "/impersonation_tokens/" << impersonationTokenId;
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    auto [result, response] = _httpClient->sendRequest(req, _timeoutSec);
    if (result != ReqResult::Ok) {
        LOG_ERROR << BuildNetworkError("删除GitLab模拟令牌", result);
        return false;
    }

    if (response->getStatusCode() != k204NoContent) {
        LOG_ERROR << BuildHttpError("删除GitLab模拟令牌失败", response->getStatusCode(), response->getBody());
        return false;
    }

    LOG_INFO << "成功删除GitLab模拟令牌，用户ID: " << id << "，令牌ID: " << impersonationTokenId;
    return true;
}

drogon::Task<bool> GitlabService::isGitlabAvailableCoro(std::string &errorOut) {
    if (!checkAdminConfig()) {
        errorOut = "GitLab配置未完成或未启用";
        co_return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Get);
    req->setPath("/api/v4/version");
    setGitlabApiHeaders(req);

    try {
        auto resp = co_await _httpClient->sendRequestCoro(req, _timeoutSec);
        if (!resp) {
            errorOut = "GitLab版本检查响应为空";
            co_return false;
        }
        if (resp->getStatusCode() != k200OK) {
            errorOut = BuildHttpError("GitLab服务不可用", resp->getStatusCode(), resp->getBody());
            co_return false;
        }
        co_return true;
    } catch (const std::exception &e) {
        errorOut = TruncateError(std::string("GitLab版本检查请求异常: ") + e.what());
        co_return false;
    }
}

drogon::Task<bool> GitlabService::createUserCoro(const std::string &userName,
                                                 const std::string &password,
                                                 const std::string &email,
                                                 int32_t &gitId,
                                                 std::string &errorOut) {
    if (!checkAdminConfig()) {
        errorOut = "GitLab配置未完成或未启用";
        co_return false;
    }

    if (userName.empty() || password.empty()) {
        errorOut = "创建GitLab用户失败：用户名或密码为空";
        co_return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);
    req->setPath("/api/v4/users");
    setGitlabApiHeaders(req);

    Json::Value root;
    root["username"] = userName;
    root["name"] = userName;
    root["password"] = password;

    std::string emailFinal = email.empty() ? generateFakeEmail(userName) : email;
    root["email"] = emailFinal;
    root["skip_confirmation"] = true;

    req->setBody(root.toStyledString());

    try {
        auto response = co_await _httpClient->sendRequestCoro(req, _timeoutSec);
        if (!ParseCreateUserResponse(response, gitId, errorOut)) {
            LOG_ERROR << errorOut;
            co_return false;
        }

        LOG_INFO << "成功创建GitLab用户，用户名: " << userName
                 << "，邮箱: " << emailFinal << "，GitLab ID: " << gitId;
        co_return true;
    } catch (const std::exception &e) {
        errorOut = TruncateError(std::string("创建GitLab用户请求异常: ") + e.what());
        LOG_ERROR << errorOut;
        co_return false;
    }
}

drogon::Task<bool> GitlabService::findUserIdByUsernameCoro(const std::string &userName,
                                                           const std::string &expectedEmail,
                                                           int32_t &gitId) {
    if (!checkAdminConfig() || userName.empty()) {
        co_return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Get);
    req->setPath("/api/v4/users?username=" + drogon::utils::urlEncode(userName));
    setGitlabApiHeaders(req);

    try {
        auto response = co_await _httpClient->sendRequestCoro(req, _timeoutSec);
        if (!response || response->getStatusCode() != k200OK) {
            co_return false;
        }

        Json::Value arr;
        Json::Reader reader;
        if (!reader.parse(std::string(response->getBody()), arr) || !arr.isArray()) {
            co_return false;
        }

        int32_t fallbackId = 0;
        for (const auto &item : arr) {
            if (!item.isObject() || !item.isMember("id") || !item["id"].isInt()) {
                continue;
            }
            if (!item.isMember("username") || !item["username"].isString()) {
                continue;
            }
            if (item["username"].asString() != userName) {
                continue;
            }

            const int32_t candidateId = item["id"].asInt();
            if (candidateId <= 0) {
                continue;
            }

            if (!expectedEmail.empty() && item.isMember("email") && item["email"].isString() &&
                item["email"].asString() == expectedEmail) {
                gitId = candidateId;
                co_return true;
            }

            if (fallbackId == 0) {
                fallbackId = candidateId;
            }
        }

        if (fallbackId > 0) {
            gitId = fallbackId;
            co_return true;
        }
        co_return false;
    } catch (const std::exception &e) {
        LOG_WARN << "按用户名查询GitLab用户异常: " << e.what();
        co_return false;
    }
}

drogon::Task<bool> GitlabService::isProjectMemberCoro(int32_t projectId, int32_t gitId) {
    if (!checkAdminConfig() || projectId <= 0 || gitId <= 0) {
        co_return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Get);
    std::stringstream ss;
    ss << "/api/v4/projects/" << projectId << "/members/" << gitId;
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    try {
        auto response = co_await _httpClient->sendRequestCoro(req, _timeoutSec);
        if (response && response->getStatusCode() == k200OK) {
            co_return true;
        }
        co_return false;
    } catch (const std::exception &e) {
        LOG_WARN << "查询GitLab项目成员异常: " << e.what();
        co_return false;
    }
}

drogon::Task<bool> GitlabService::adminInvitationProjectCoro(int32_t projectId,
                                                             AccessLevels accessLevel,
                                                             int32_t gitId,
                                                             std::string &errorOut) {
    if (!checkAdminConfig()) {
        errorOut = "GitLab配置未完成或未启用";
        co_return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);

    std::stringstream ss;
    ss << "/api/v4/projects/" << projectId << "/invitations";
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    Json::Value root;
    root["user_id"] = std::to_string(gitId);
    root["access_level"] = accessLevel;

    req->setBody(root.toStyledString());

    try {
        auto response = co_await _httpClient->sendRequestCoro(req, _timeoutSec);
        if (!ParseInviteResponse(response, errorOut)) {
            LOG_ERROR << errorOut;
            co_return false;
        }

        LOG_INFO << "成功邀请GitLab用户(ID: " << gitId << ")加入项目(ID: "
                 << projectId << ")，权限级别: " << accessLevel;
        co_return true;
    } catch (const std::exception &e) {
        errorOut = TruncateError(std::string("邀请用户加入GitLab项目请求异常: ") + e.what());
        LOG_ERROR << errorOut;
        co_return false;
    }
}

drogon::Task<bool> GitlabService::createImpersonationTokenCoro(int32_t gitId,
                                                               std::string &impersonationToken,
                                                               uint32_t &impersonationTokenId,
                                                               std::string &errorOut) {
    impersonationToken.clear();
    impersonationTokenId = 0;

    if (!checkAdminConfig()) {
        errorOut = "GitLab配置未完成或未启用";
        co_return false;
    }

    if (gitId < 10) {
        errorOut = "拒绝为GitLab用户创建模拟令牌，ID过小: " + std::to_string(gitId);
        LOG_ERROR << errorOut;
        co_return false;
    }

    auto req = HttpRequest::newHttpRequest();
    req->setMethod(Post);

    std::stringstream ss;
    ss << "/api/v4/users/" << gitId << "/impersonation_tokens";
    req->setPath(ss.str());
    setGitlabApiHeaders(req);

    Json::Value root;
    root["user_id"] = gitId;
    root["name"] = "autopdms";
    root["expires_at"] = DynamicTokenExpireDate();
    root["scopes"].append("api");

    req->setBody(root.toStyledString());

    try {
        auto response = co_await _httpClient->sendRequestCoro(req, _timeoutSec);
        if (!ParseImpersonationTokenResponse(response, impersonationToken, impersonationTokenId, errorOut)) {
            LOG_ERROR << errorOut;
            co_return false;
        }

        LOG_INFO << "成功创建GitLab模拟令牌，用户ID: " << gitId << "，令牌ID: " << impersonationTokenId;
        co_return true;
    } catch (const std::exception &e) {
        errorOut = TruncateError(std::string("创建GitLab模拟令牌请求异常: ") + e.what());
        LOG_ERROR << errorOut;
        co_return false;
    }
}

drogon::Task<GitlabService::RegistrationSyncResult> GitlabService::provisionUserForRegistration(
    int32_t userId,
    const std::string &userName,
    const std::string &rawPassword,
    const std::string &email) {
    RegistrationSyncResult syncResult;
    const std::string effectiveEmail = email.empty() ? generateFakeEmail(userName) : email;
    const int32_t projectId = _defaultProjectId;
    const int32_t accessLevel = static_cast<int32_t>(AccessLevels::Developer);

    int32_t gitlabUserId = 0;
    std::string stepError;

    // 步骤 1：在 GitLab 中创建用户
    if (!(co_await createUserCoro(userName, rawPassword, effectiveEmail, gitlabUserId, stepError))) {
        syncResult.synced = false;
        syncResult.failedStep = "create_user";
        syncResult.error = stepError;

        upsertSyncFailureTask(userId, userName, effectiveEmail,
                              encryptSyncPassword(rawPassword),
                              projectId, accessLevel, 0,
                              "create_user", stepError);
        co_return syncResult;
    }

    syncResult.gitlabUserId = gitlabUserId;

    // 步骤 2：邀请用户加入默认项目
    if (!(co_await adminInvitationProjectCoro(projectId, AccessLevels::Developer, gitlabUserId, stepError))) {
        syncResult.synced = false;
        syncResult.failedStep = "invite_project";
        syncResult.error = stepError;

        upsertSyncFailureTask(userId, userName, effectiveEmail,
                              "",
                              projectId, accessLevel, gitlabUserId,
                              "invite_project", stepError);
        co_return syncResult;
    }

    // 步骤 3：创建 GitLab Impersonation Token
    std::string impToken;
    uint32_t impTokenId = 0;
    if (!(co_await createImpersonationTokenCoro(gitlabUserId, impToken, impTokenId, stepError))) {
        syncResult.synced = false;
        syncResult.failedStep = "create_token";
        syncResult.error = stepError;

        upsertSyncFailureTask(userId, userName, effectiveEmail,
                              "",
                              projectId, accessLevel, gitlabUserId,
                              "create_token", stepError);
        co_return syncResult;
    }

    // 步骤 4：写入本地 user_gitlab_info 表
    if (!upsertUserGitlabInfo(userId, gitlabUserId, impTokenId, impToken, stepError)) {
        syncResult.synced = false;
        syncResult.failedStep = "create_token";
        syncResult.error = stepError;

        upsertSyncFailureTask(userId, userName, effectiveEmail,
                              "",
                              projectId, accessLevel, gitlabUserId,
                              "create_token", stepError);
        co_return syncResult;
    }

    syncResult.synced = true;
    co_return syncResult;
}

drogon::Task<HttpResult> GitlabService::listSyncTasks(const std::string &status, int limit, int offset) {
    HttpResult result;

    if (limit <= 0) {
        limit = kDefaultSyncLimit;
    }
    if (limit > kMaxSyncLimit) {
        limit = kMaxSyncLimit;
    }
    if (offset < 0) {
        offset = 0;
    }

    const std::string normalizedStatus = TrimString(status);
    const bool filterByStatus = !normalizedStatus.empty() && normalizedStatus != "all";
    if (filterByStatus &&
        normalizedStatus != "pending" &&
        normalizedStatus != "succeeded" &&
        normalizedStatus != "abandoned") {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "无效的任务状态过滤条件");
        co_return result;
    }

    auto dbClientPtr = drogon::app().getDbClient();

    try {
        Mapper<GitlabSyncTask> countMapper(dbClientPtr);
        Mapper<GitlabSyncTask> listMapper(dbClientPtr);

        size_t total = 0;
        std::vector<GitlabSyncTask> rows;

        if (filterByStatus) {
            Criteria crit(GitlabSyncTask::Cols::_status, CompareOperator::EQ, normalizedStatus);
            total = countMapper.count(crit);
            rows = listMapper
                       .orderBy(GitlabSyncTask::Cols::_id, SortOrder::DESC)
                       .limit(static_cast<size_t>(limit))
                       .offset(static_cast<size_t>(offset))
                       .findBy(crit);
        } else {
            total = countMapper.count();
            rows = listMapper
                       .orderBy(GitlabSyncTask::Cols::_id, SortOrder::DESC)
                       .limit(static_cast<size_t>(limit))
                       .offset(static_cast<size_t>(offset))
                       .findAll();
        }

        Json::Value taskArray(Json::arrayValue);
        for (const auto &row : rows) {
            taskArray.append(BuildTaskJson(row));
        }

        result.jsondata["tasks"] = taskArray;
        result.jsondata["total"] = static_cast<Json::UInt64>(total);
        result.jsondata["limit"] = limit;
        result.jsondata["offset"] = offset;
        result.setResult(ApiErrorCode::ApiError_Success, "查询成功");
        co_return result;
    } catch (const DrogonDbException &e) {
        LOG_ERROR << "查询 GitLab 同步任务失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError, "查询同步任务失败");
        co_return result;
    }
}

drogon::Task<HttpResult> GitlabService::recoverSyncTasks(int32_t taskId,
                                                         int32_t userId,
                                                         int limit,
                                                         bool skipIfOffline) {
    HttpResult result;

    bool expected = false;
    if (!_recoverInProgress.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        result.jsondata["skipped"] = true;
        result.jsondata["reason"] = "恢复任务正在执行中";
        result.jsondata["processed"] = 0;
        result.setResult(ApiErrorCode::ApiError_Success, "恢复任务已在执行中");
        co_return result;
    }
    RecoverGuard guard(_recoverInProgress);

    if (limit <= 0) {
        limit = kDefaultSyncLimit;
    }
    if (limit > kMaxSyncLimit) {
        limit = kMaxSyncLimit;
    }

    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<GitlabSyncTask> mapperTask(dbClientPtr);
    Mapper<User> mapperUser(dbClientPtr);

    Criteria crit(GitlabSyncTask::Cols::_status, CompareOperator::EQ, std::string("pending"));
    if (taskId > 0) {
        crit = crit && Criteria(GitlabSyncTask::Cols::_id, CompareOperator::EQ, taskId);
    }
    if (userId > 0) {
        crit = crit && Criteria(GitlabSyncTask::Cols::_user_id, CompareOperator::EQ, userId);
    }

    std::vector<GitlabSyncTask> tasks;
    try {
        tasks = mapperTask
                    .orderBy(GitlabSyncTask::Cols::_id, SortOrder::ASC)
                    .limit(static_cast<size_t>(limit))
                    .findBy(crit);
    } catch (const DrogonDbException &e) {
        LOG_ERROR << "查询待恢复 GitLab 任务失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError, "查询待恢复任务失败");
        co_return result;
    }

    if (tasks.empty()) {
        result.jsondata["processed"] = 0;
        result.jsondata["succeeded"] = 0;
        result.jsondata["failed"] = 0;
        result.jsondata["abandoned"] = 0;
        result.jsondata["skipped"] = false;
        result.jsondata["results"] = Json::Value(Json::arrayValue);
        result.setResult(ApiErrorCode::ApiError_Success, "暂无待恢复任务");
        co_return result;
    }

    if (skipIfOffline) {
        std::string availErr;
        if (!(co_await isGitlabAvailableCoro(availErr))) {
            LOG_WARN << "GitLab 服务暂不可用，跳过本次定时恢复: " << availErr;
            result.jsondata["processed"] = 0;
            result.jsondata["succeeded"] = 0;
            result.jsondata["failed"] = 0;
            result.jsondata["abandoned"] = 0;
            result.jsondata["skipped"] = true;
            result.jsondata["reason"] = availErr;
            result.jsondata["results"] = Json::Value(Json::arrayValue);
            result.setResult(ApiErrorCode::ApiError_Success, "GitLab 暂不可用，已跳过本次恢复");
            co_return result;
        }
    }

    int processed = 0;
    int succeeded = 0;
    int failed = 0;
    int abandoned = 0;
    Json::Value detailArray(Json::arrayValue);

    for (auto &task : tasks) {
        ++processed;

        const int32_t currentTaskId = task.getValueOfId();
        const int32_t targetUserId = task.getValueOfUserId();
        Json::Value itemResult(Json::objectValue);
        itemResult["taskId"] = currentTaskId;
        itemResult["userId"] = targetUserId;

        // 1. 确认本地用户仍然存在
        User localUser;
        try {
            localUser = mapperUser.findByPrimaryKey(targetUserId);
        } catch (const UnexpectedRows &) {
            task.setStatus("abandoned");
            task.setPasswordEncToNull();
            task.setLastError("本地用户已不存在");
            task.setUpdatedAt(trantor::Date::now());
            try {
                mapperTask.update(task);
            } catch (const DrogonDbException &e) {
                LOG_ERROR << "标记废弃 GitLab 同步任务失败: " << e.base().what();
            }

            ++abandoned;
            itemResult["status"] = "abandoned";
            itemResult["failedStep"] = task.getValueOfFailedStep();
            itemResult["error"] = "本地用户已不存在";
            detailArray.append(itemResult);
            continue;
        } catch (const DrogonDbException &e) {
            LOG_ERROR << "恢复任务查询本地用户失败: " << e.base().what();
            ++failed;
            itemResult["status"] = "failed";
            itemResult["failedStep"] = task.getValueOfFailedStep();
            itemResult["error"] = "查询本地用户异常";
            detailArray.append(itemResult);
            continue;
        }

        const auto now = trantor::Date::now();
        task.setRetryCount(task.getValueOfRetryCount() + 1);
        task.setLastAttemptAt(now);
        task.setUpdatedAt(now);

        std::string currentStep = task.getValueOfFailedStep();
        std::string stepErr;
        bool stepFailed = false;

        // 2. 断点阶段：create_user
        if (currentStep == "create_user") {
            std::string rawPwd;
            if (!task.getPasswordEnc() || !decryptSyncPassword(task.getValueOfPasswordEnc(), rawPwd) || rawPwd.empty()) {
                rawPwd = RandomGenerator::generateRandomPassword();
            }

            const std::string effectiveName = localUser.getValueOfName();
            const std::string effectiveEmail =
                (localUser.getEmail() && !localUser.getValueOfEmail().empty())
                    ? localUser.getValueOfEmail()
                    : task.getValueOfEmail();

            int32_t gitlabUserId = 0;
            bool userReady = co_await createUserCoro(effectiveName, rawPwd, effectiveEmail, gitlabUserId, stepErr);
            if (!userReady) {
                // 处理上次超时但远端已建号的幂等场景
                if (co_await findUserIdByUsernameCoro(effectiveName, effectiveEmail, gitlabUserId)) {
                    LOG_INFO << "通过用户名幂等认领已存在的 GitLab 用户: " << effectiveName
                             << " (gitlabUserId=" << gitlabUserId << ")";
                    userReady = true;
                    stepErr.clear();
                }
            }

            if (!userReady) {
                task.setLastError(TruncateError(stepErr));
                task.setUpdatedAt(trantor::Date::now());
                try {
                    mapperTask.update(task);
                } catch (const DrogonDbException &e) {
                    LOG_ERROR << "更新 GitLab 同步任务失败状态出错: " << e.base().what();
                }

                ++failed;
                itemResult["status"] = "pending";
                itemResult["failedStep"] = "create_user";
                itemResult["error"] = stepErr;
                detailArray.append(itemResult);
                continue;
            }

            task.setGitlabUserId(gitlabUserId);
            task.setPasswordEncToNull();
            task.setUsername(effectiveName);
            task.setEmail(effectiveEmail);
            task.setFailedStep("invite_project");
            task.setUpdatedAt(trantor::Date::now());
            try {
                mapperTask.update(task);
            } catch (const DrogonDbException &e) {
                LOG_ERROR << "推进 GitLab 同步任务到 invite_project 失败: " << e.base().what();
            }
            currentStep = "invite_project";
        }

        // 3. 断点阶段：invite_project
        if (currentStep == "invite_project") {
            const int32_t gitlabUserId = task.getGitlabUserId() ? task.getValueOfGitlabUserId() : 0;
            if (gitlabUserId <= 0) {
                stepErr = "缺少有效的 gitlab_user_id，回退到 create_user";
                task.setFailedStep("create_user");
                task.setLastError(stepErr);
                task.setUpdatedAt(trantor::Date::now());
                try {
                    mapperTask.update(task);
                } catch (...) {}

                ++failed;
                itemResult["status"] = "pending";
                itemResult["failedStep"] = "create_user";
                itemResult["error"] = stepErr;
                detailArray.append(itemResult);
                continue;
            }

            const int32_t projectId = task.getValueOfProjectId() > 0 ? task.getValueOfProjectId() : _defaultProjectId;
            const auto accessLevel = static_cast<AccessLevels>(
                task.getValueOfAccessLevel() > 0 ? task.getValueOfAccessLevel() : static_cast<int32_t>(AccessLevels::Developer));

            bool memberReady = co_await isProjectMemberCoro(projectId, gitlabUserId);
            if (!memberReady) {
                memberReady = co_await adminInvitationProjectCoro(projectId, accessLevel, gitlabUserId, stepErr);
            }

            if (!memberReady) {
                task.setLastError(TruncateError(stepErr));
                task.setUpdatedAt(trantor::Date::now());
                try {
                    mapperTask.update(task);
                } catch (const DrogonDbException &e) {
                    LOG_ERROR << "更新 GitLab 同步任务 invite_project 失败状态出错: " << e.base().what();
                }

                ++failed;
                itemResult["status"] = "pending";
                itemResult["failedStep"] = "invite_project";
                itemResult["gitlabUserId"] = gitlabUserId;
                itemResult["error"] = stepErr;
                detailArray.append(itemResult);
                continue;
            }

            task.setFailedStep("create_token");
            task.setUpdatedAt(trantor::Date::now());
            try {
                mapperTask.update(task);
            } catch (const DrogonDbException &e) {
                LOG_ERROR << "推进 GitLab 同步任务到 create_token 失败: " << e.base().what();
            }
            currentStep = "create_token";
        }

        // 4. 断点阶段：create_token
        if (currentStep == "create_token") {
            const int32_t gitlabUserId = task.getGitlabUserId() ? task.getValueOfGitlabUserId() : 0;
            if (gitlabUserId <= 0) {
                stepErr = "缺少有效的 gitlab_user_id，回退到 create_user";
                task.setFailedStep("create_user");
                task.setLastError(stepErr);
                task.setUpdatedAt(trantor::Date::now());
                try {
                    mapperTask.update(task);
                } catch (...) {}

                ++failed;
                itemResult["status"] = "pending";
                itemResult["failedStep"] = "create_user";
                itemResult["error"] = stepErr;
                detailArray.append(itemResult);
                continue;
            }

            std::string impToken;
            uint32_t impTokenId = 0;
            if (!(co_await createImpersonationTokenCoro(gitlabUserId, impToken, impTokenId, stepErr))) {
                stepFailed = true;
            } else if (!upsertUserGitlabInfo(targetUserId, gitlabUserId, impTokenId, impToken, stepErr)) {
                stepFailed = true;
            }

            if (stepFailed) {
                task.setLastError(TruncateError(stepErr));
                task.setUpdatedAt(trantor::Date::now());
                try {
                    mapperTask.update(task);
                } catch (const DrogonDbException &e) {
                    LOG_ERROR << "更新 GitLab 同步任务 create_token 失败状态出错: " << e.base().what();
                }

                ++failed;
                itemResult["status"] = "pending";
                itemResult["failedStep"] = "create_token";
                itemResult["gitlabUserId"] = gitlabUserId;
                itemResult["error"] = stepErr;
                detailArray.append(itemResult);
                continue;
            }
        }

        // 5. 全部完成，标记 succeeded
        task.setStatus("succeeded");
        task.setFailedStep("done");
        task.setLastErrorToNull();
        task.setPasswordEncToNull();
        task.setUpdatedAt(trantor::Date::now());
        try {
            mapperTask.update(task);
        } catch (const DrogonDbException &e) {
            LOG_ERROR << "更新 GitLab 同步任务完成状态出错: " << e.base().what();
        }

        ++succeeded;
        itemResult["status"] = "succeeded";
        itemResult["failedStep"] = "done";
        if (task.getGitlabUserId()) {
            itemResult["gitlabUserId"] = task.getValueOfGitlabUserId();
        }
        detailArray.append(itemResult);
    }

    result.jsondata["processed"] = processed;
    result.jsondata["succeeded"] = succeeded;
    result.jsondata["failed"] = failed;
    result.jsondata["abandoned"] = abandoned;
    result.jsondata["skipped"] = false;
    result.jsondata["results"] = detailArray;
    result.setResult(ApiErrorCode::ApiError_Success, "补偿恢复执行完成");
    co_return result;
}

void GitlabService::setGitlabApiHeaders(HttpRequestPtr req) {
    if (!req) {
        return;
    }
    req->setContentTypeCode(ContentType::CT_APPLICATION_JSON);
    req->addHeader("PRIVATE-TOKEN", _gitlabAdminToken);
    req->addHeader("Host", _gitlabApiHost);
}

std::string GitlabService::encryptSyncPassword(const std::string &rawPassword) const {
    if (rawPassword.empty() || _syncKey.size() != 32) {
        return "";
    }
    return EncryptAiKey(rawPassword, _syncKey);
}

bool GitlabService::decryptSyncPassword(const std::string &stored, std::string &rawPassword) const {
    if (stored.empty() || _syncKey.size() != 32) {
        return false;
    }
    return DecryptAiKey(stored, _syncKey, rawPassword);
}

void GitlabService::upsertSyncFailureTask(int32_t userId,
                                          const std::string &userName,
                                          const std::string &email,
                                          const std::string &passwordEnc,
                                          int32_t projectId,
                                          int32_t accessLevel,
                                          int32_t gitlabUserId,
                                          const std::string &failedStep,
                                          const std::string &lastError) {
    try {
        auto dbClientPtr = drogon::app().getDbClient();
        Mapper<GitlabSyncTask> mapperTask(dbClientPtr);
        const auto now = trantor::Date::now();

        try {
            auto existing = mapperTask.findOne(Criteria(GitlabSyncTask::Cols::_user_id, CompareOperator::EQ, userId));
            existing.setUsername(userName);
            existing.setEmail(email);
            if (!passwordEnc.empty()) {
                existing.setPasswordEnc(passwordEnc);
            } else {
                existing.setPasswordEncToNull();
            }
            existing.setProjectId(projectId);
            existing.setAccessLevel(accessLevel);
            if (gitlabUserId > 0) {
                existing.setGitlabUserId(gitlabUserId);
            } else {
                existing.setGitlabUserIdToNull();
            }
            existing.setFailedStep(failedStep);
            existing.setStatus("pending");
            existing.setLastError(TruncateError(lastError));
            existing.setLastAttemptAt(now);
            existing.setUpdatedAt(now);
            mapperTask.update(existing);
        } catch (const UnexpectedRows &) {
            GitlabSyncTask task;
            task.setUserId(userId);
            task.setUsername(userName);
            task.setEmail(email);
            if (!passwordEnc.empty()) {
                task.setPasswordEnc(passwordEnc);
            }
            task.setProjectId(projectId);
            task.setAccessLevel(accessLevel);
            if (gitlabUserId > 0) {
                task.setGitlabUserId(gitlabUserId);
            }
            task.setFailedStep(failedStep);
            task.setStatus("pending");
            task.setRetryCount(0);
            task.setLastError(TruncateError(lastError));
            task.setLastAttemptAt(now);
            task.setCreatedAt(now);
            task.setUpdatedAt(now);
            mapperTask.insert(task);
        }
    } catch (const DrogonDbException &e) {
        LOG_ERROR << "记录 GitLab 失败补偿任务到数据库出错(userId=" << userId
                  << ", step=" << failedStep << "): " << e.base().what();
    } catch (const std::exception &e) {
        LOG_ERROR << "记录 GitLab 失败补偿任务异常(userId=" << userId
                  << ", step=" << failedStep << "): " << e.what();
    }
}

bool GitlabService::upsertUserGitlabInfo(int32_t userId,
                                         int32_t gitlabUserId,
                                         uint32_t tokenId,
                                         const std::string &token,
                                         std::string &errorOut) {
    try {
        auto dbClientPtr = drogon::app().getDbClient();
        Mapper<UserGitlabInfo> mapperGitlabInfo(dbClientPtr);

        try {
            auto info = mapperGitlabInfo.findByPrimaryKey(userId);
            info.setGitId(gitlabUserId);
            info.setGitlabImpersonationTokenId(static_cast<int32_t>(tokenId));
            info.setGitlabImpersonationToken(token);
            mapperGitlabInfo.update(info);
        } catch (const UnexpectedRows &) {
            UserGitlabInfo info;
            info.setUserId(userId);
            info.setGitId(gitlabUserId);
            info.setGitlabImpersonationTokenId(static_cast<int32_t>(tokenId));
            info.setGitlabImpersonationToken(token);
            mapperGitlabInfo.insert(info);
        }
        return true;
    } catch (const DrogonDbException &e) {
        errorOut = TruncateError(std::string("保存 user_gitlab_info 失败: ") + e.base().what());
        LOG_ERROR << errorOut;
        return false;
    }
}

} // namespace UEAdminAPI

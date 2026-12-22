#include "DeviceLoginSessionService.h"
#include "utils/RedisStore.h"

#include <drogon/utils/Utilities.h>
#include <json/json.h>
#include <openssl/rand.h>
#include <algorithm>
#include <cctype>
#include <random>
#include <sstream>
#include <trantor/utils/Logger.h>

namespace UEAdminAPI {
namespace Services {

namespace {

constexpr const char *kUserCodeAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

std::string GenerateDeviceCode() {
    std::string code = drogon::utils::getUuid();
    code.erase(std::remove(code.begin(), code.end(), '-'), code.end());
    return code;
}

std::string GenerateUserCode() {
    unsigned char bytes[8] = {0};
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
        for (auto &b : bytes) {
            b = static_cast<unsigned char>(std::random_device{}());
        }
    }
    std::string code;
    code.reserve(8);
    for (unsigned char b : bytes) {
        code.push_back(kUserCodeAlphabet[b % (sizeof(kUserCodeAlphabet) - 1)]);
    }
    return code;
}

std::string FormatUserCode(const std::string &raw) {
    if (raw.size() != 8) {
        return raw;
    }
    return raw.substr(0, 4) + "-" + raw.substr(4);
}

UEAdminAPI::utils::RedisStore *ActiveRedis() {
    auto *r = UEAdminAPI::utils::RedisStore::Instance();
    return (r && r->IsEnabled()) ? r : nullptr;
}

std::string SessRedisKey(const std::string &deviceCode) {
    return "dev_login:sess:" + deviceCode;
}

std::string UCodeRedisKey(const std::string &normalizedUserCode) {
    return "dev_login:ucode:" + normalizedUserCode;
}

int64_t NowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t TimePointToEpochMs(std::chrono::system_clock::time_point tp) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}

std::string SerializeSessionJson(const DeviceLoginSessionInfo &info, int64_t lastPollMs) {
    Json::Value root;
    root["userCode"] = info.userCode;
    root["redirectUri"] = info.redirectUri;
    root["userId"] = info.userId;
    root["intervalSec"] = info.intervalSec;
    root["lastPollMs"] = static_cast<Json::Int64>(lastPollMs);
    root["expiresAtMs"] = static_cast<Json::Int64>(TimePointToEpochMs(info.expiresAt));
    Json::StreamWriterBuilder wb;
    wb["indentation"] = "";
    return Json::writeString(wb, root);
}

bool DeserializeSessionJson(const std::string &raw, DeviceLoginSessionInfo &out) {
    Json::Value root;
    Json::CharReaderBuilder rb;
    std::string errs;
    std::istringstream iss(raw);
    if (!Json::parseFromStream(rb, iss, &root, &errs) || !root.isObject()) {
        return false;
    }
    out.userCode = root["userCode"].asString();
    out.redirectUri = root["redirectUri"].asString();
    out.userId = root["userId"].asInt();
    out.intervalSec = root["intervalSec"].asInt();
    if (out.intervalSec <= 0) out.intervalSec = 5;
    out.expiresAt = std::chrono::system_clock::time_point(
        std::chrono::milliseconds(root["expiresAtMs"].asInt64()));
    out.lastPoll = std::chrono::steady_clock::time_point{};
    return true;
}

} // namespace

DeviceLoginSessionService::DeviceLoginSessionService(const Json::Value &config) {
    if (config.isMember("UserManage")) {
        const auto &userManage = config["UserManage"];
        if (userManage.isMember("DeviceLoginSec") && userManage["DeviceLoginSec"].isInt()) {
            _expireSeconds = userManage["DeviceLoginSec"].asInt();
            if (_expireSeconds <= 0) {
                _expireSeconds = 600;
            }
        }
        if (userManage.isMember("DeviceLoginIntervalSec") &&
            userManage["DeviceLoginIntervalSec"].isInt()) {
            _intervalSeconds = userManage["DeviceLoginIntervalSec"].asInt();
            if (_intervalSeconds <= 0) {
                _intervalSeconds = 5;
            }
        }
    }

    _sessionCache = std::make_unique<drogon::CacheMap<std::string, DeviceLoginSessionInfo>>(
        drogon::app().getLoop(), 1.0);
    _userCodeIndex = std::make_unique<drogon::CacheMap<std::string, std::string>>(
        drogon::app().getLoop(), 1.0);

    LOG_INFO << "DeviceLoginSessionService 初始化完成, TTL=" << _expireSeconds
             << "s, interval=" << _intervalSeconds << "s";
}

std::string DeviceLoginSessionService::NormalizeUserCode(const std::string &userCode) {
    std::string normalized;
    normalized.reserve(userCode.size());
    for (unsigned char ch : userCode) {
        if (std::isalnum(ch)) {
            normalized.push_back(static_cast<char>(std::toupper(ch)));
        }
    }
    if (normalized.size() > 16) {
        normalized.resize(16);
    }
    return normalized;
}

bool DeviceLoginSessionService::IsExpired(const DeviceLoginSessionInfo &info) const {
    return info.expiresAt <= std::chrono::system_clock::now();
}

void DeviceLoginSessionService::SaveSessionLocked(const std::string &deviceCode,
                                                  const DeviceLoginSessionInfo &info) {
    _sessionCache->erase(deviceCode);
    _sessionCache->insert(deviceCode, info, _expireSeconds);
}

void DeviceLoginSessionService::EraseSessionLocked(const std::string &deviceCode,
                                                   const std::string &userCode) {
    _sessionCache->erase(deviceCode);
    if (!userCode.empty()) {
        _userCodeIndex->erase(userCode);
    }
}

DeviceAuthorization DeviceLoginSessionService::CreateSession(const std::string &redirectUri) {
    if (auto *redis = ActiveRedis()) {
        DeviceAuthorization authorization;
        authorization.deviceCode = GenerateDeviceCode();
        authorization.expiresIn = _expireSeconds;
        authorization.interval = _intervalSeconds;

        std::string normalized;
        for (int attempt = 0; attempt < 20; ++attempt) {
            std::string candidate = GenerateUserCode();
            if (redis->SetNxEx(UCodeRedisKey(candidate), authorization.deviceCode, _expireSeconds)) {
                normalized = candidate;
                break;
            }
        }
        if (normalized.empty()) {
            LOG_ERROR << "DeviceLoginSessionService: 无法生成唯一 user_code";
            authorization.deviceCode.clear();
            return authorization;
        }

        DeviceLoginSessionInfo info;
        info.userCode = normalized;
        info.redirectUri = redirectUri;
        info.userId = -1;
        info.intervalSec = _intervalSeconds;
        info.expiresAt = std::chrono::system_clock::now() + std::chrono::seconds(_expireSeconds);

        if (!redis->SetEx(SessRedisKey(authorization.deviceCode),
                          SerializeSessionJson(info, 0),
                          _expireSeconds)) {
            redis->Del(UCodeRedisKey(normalized));
            authorization.deviceCode.clear();
            return authorization;
        }

        authorization.userCode = FormatUserCode(normalized);
        return authorization;
    }

    std::lock_guard<std::mutex> lock(_mutex);

    DeviceAuthorization authorization;
    authorization.deviceCode = GenerateDeviceCode();
    authorization.expiresIn = _expireSeconds;
    authorization.interval = _intervalSeconds;

    // user_code 不是秘密，但必须唯一，避免两个设备覆盖同一个浏览器会话。
    std::string normalized;
    for (int attempt = 0; attempt < 20; ++attempt) {
        normalized = GenerateUserCode();
        std::string existing;
        if (!_userCodeIndex->findAndFetch(normalized, existing)) {
            break;
        }
        normalized.clear();
    }
    if (normalized.empty()) {
        LOG_ERROR << "DeviceLoginSessionService: 无法生成唯一 user_code";
        return authorization;
    }

    DeviceLoginSessionInfo info;
    info.userCode = normalized;
    info.redirectUri = redirectUri;
    info.userId = -1;
    info.intervalSec = _intervalSeconds;
    info.expiresAt = std::chrono::system_clock::now() + std::chrono::seconds(_expireSeconds);

    SaveSessionLocked(authorization.deviceCode, info);
    _userCodeIndex->insert(normalized, authorization.deviceCode, _expireSeconds);

    authorization.userCode = FormatUserCode(normalized);
    return authorization;
}

std::optional<DeviceLoginSessionInfo> DeviceLoginSessionService::FindByUserCode(
    const std::string &userCode) const {
    const std::string normalized = NormalizeUserCode(userCode);
    if (normalized.empty()) {
        return std::nullopt;
    }

    if (auto *redis = ActiveRedis()) {
        auto deviceCode = redis->Get(UCodeRedisKey(normalized));
        if (!deviceCode || deviceCode->empty()) {
            return std::nullopt;
        }
        auto raw = redis->Get(SessRedisKey(*deviceCode));
        if (!raw) {
            redis->Del(UCodeRedisKey(normalized));
            return std::nullopt;
        }
        DeviceLoginSessionInfo info;
        if (!DeserializeSessionJson(*raw, info) || IsExpired(info)) {
            redis->Del(SessRedisKey(*deviceCode));
            redis->Del(UCodeRedisKey(normalized));
            return std::nullopt;
        }
        return info;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    std::string deviceCode;
    if (!_userCodeIndex->findAndFetch(normalized, deviceCode)) {
        return std::nullopt;
    }

    DeviceLoginSessionInfo info;
    if (!_sessionCache->findAndFetch(deviceCode, info) || IsExpired(info)) {
        _sessionCache->erase(deviceCode);
        _userCodeIndex->erase(normalized);
        return std::nullopt;
    }
    return info;
}

bool DeviceLoginSessionService::MarkLoggedInByUserCode(const std::string &userCode, int userId) {
    if (userId <= 0) {
        return false;
    }
    const std::string normalized = NormalizeUserCode(userCode);
    if (normalized.empty()) {
        return false;
    }

    if (auto *redis = ActiveRedis()) {
        auto deviceCode = redis->Get(UCodeRedisKey(normalized));
        if (!deviceCode || deviceCode->empty()) {
            return false;
        }
        static const char *kMarkLua =
            "local raw = redis.call('GET', KEYS[1]) "
            "if not raw then redis.call('DEL', KEYS[2]) return '0' end "
            "local ok, s = pcall(cjson.decode, raw) "
            "if not ok or type(s) ~= 'table' then "
            "  redis.call('DEL', KEYS[1], KEYS[2]) return '0' "
            "end "
            "local nowMs = tonumber(ARGV[1]) "
            "if (tonumber(s.expiresAtMs) or 0) <= nowMs then "
            "  redis.call('DEL', KEYS[1], KEYS[2]) return '0' "
            "end "
            "if (tonumber(s.userId) or -1) > 0 then return '0' end "
            "s.userId = tonumber(ARGV[2]) "
            "s.lastPollMs = 0 "
            "local ttl = math.max(1, math.ceil((tonumber(s.expiresAtMs) - nowMs) / 1000)) "
            "redis.call('SET', KEYS[1], cjson.encode(s), 'EX', ttl) "
            "return '1'";
        auto res = redis->EvalString(
            kMarkLua,
            {SessRedisKey(*deviceCode), UCodeRedisKey(normalized)},
            {std::to_string(NowEpochMs()), std::to_string(userId)});
        return res.has_value() && *res == "1";
    }

    std::lock_guard<std::mutex> lock(_mutex);
    std::string deviceCode;
    if (!_userCodeIndex->findAndFetch(normalized, deviceCode)) {
        return false;
    }

    DeviceLoginSessionInfo info;
    if (!_sessionCache->findAndFetch(deviceCode, info) || IsExpired(info)) {
        EraseSessionLocked(deviceCode, normalized);
        return false;
    }
    if (info.userId > 0) {
        return false;
    }

    info.userId = userId;
    // 清零轮询时间戳, 放行紧接的客户端请求, 避免触发 slow_down
    info.lastPoll = std::chrono::steady_clock::time_point{};
    SaveSessionLocked(deviceCode, info);
    return true;
}

DeviceLoginSessionService::PollStatus DeviceLoginSessionService::PollAndConsume(
    const std::string &deviceCode, DeviceLoginSessionInfo &out) {
    if (deviceCode.empty()) {
        return PollStatus::NotFound;
    }

    if (auto *redis = ActiveRedis()) {
        static const char *kPollLua =
            "local raw = redis.call('GET', KEYS[1]) "
            "if not raw then return 'NOT_FOUND' end "
            "local ok, s = pcall(cjson.decode, raw) "
            "if not ok or type(s) ~= 'table' then "
            "  redis.call('DEL', KEYS[1]) return 'NOT_FOUND' "
            "end "
            "local nowMs = tonumber(ARGV[1]) "
            "local prefix = ARGV[2] "
            "local ucodeKey = (s.userCode and s.userCode ~= '') and (prefix .. 'dev_login:ucode:' .. s.userCode) or nil "
            "if (tonumber(s.expiresAtMs) or 0) <= nowMs then "
            "  redis.call('DEL', KEYS[1]) "
            "  if ucodeKey then redis.call('DEL', ucodeKey) end "
            "  return 'NOT_FOUND' "
            "end "
            "local lastPollMs = tonumber(s.lastPollMs) or 0 "
            "local intervalSec = tonumber(s.intervalSec) or 5 "
            "if lastPollMs > 0 and (nowMs - lastPollMs) < (intervalSec * 1000) then "
            "  intervalSec = math.min(intervalSec + 5, 60) "
            "  s.intervalSec = intervalSec "
            "  local ttl = math.max(1, math.ceil((tonumber(s.expiresAtMs) - nowMs) / 1000)) "
            "  redis.call('SET', KEYS[1], cjson.encode(s), 'EX', ttl) "
            "  return 'SLOW_DOWN|' .. cjson.encode(s) "
            "end "
            "s.lastPollMs = nowMs "
            "if (tonumber(s.userId) or -1) > 0 then "
            "  redis.call('DEL', KEYS[1]) "
            "  if ucodeKey then redis.call('DEL', ucodeKey) end "
            "  return 'AUTHORIZED|' .. cjson.encode(s) "
            "end "
            "local ttl = math.max(1, math.ceil((tonumber(s.expiresAtMs) - nowMs) / 1000)) "
            "redis.call('SET', KEYS[1], cjson.encode(s), 'EX', ttl) "
            "return 'PENDING|' .. cjson.encode(s)";

        auto res = redis->EvalString(
            kPollLua,
            {SessRedisKey(deviceCode)},
            {std::to_string(NowEpochMs()), redis->KeyPrefix()});
        if (!res || *res == "NOT_FOUND") {
            return PollStatus::NotFound;
        }
        auto sep = res->find('|');
        if (sep == std::string::npos) {
            return PollStatus::NotFound;
        }
        const std::string tag = res->substr(0, sep);
        const std::string jsonStr = res->substr(sep + 1);
        if (!DeserializeSessionJson(jsonStr, out)) {
            return PollStatus::NotFound;
        }
        if (tag == "SLOW_DOWN") return PollStatus::SlowDown;
        if (tag == "AUTHORIZED") return PollStatus::Authorized;
        if (tag == "PENDING") return PollStatus::Pending;
        return PollStatus::NotFound;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    DeviceLoginSessionInfo info;
    if (!_sessionCache->findAndFetch(deviceCode, info) || IsExpired(info)) {
        EraseSessionLocked(deviceCode, info.userCode);
        return PollStatus::NotFound;
    }

    const auto now = std::chrono::steady_clock::now();
    if (info.lastPoll != std::chrono::steady_clock::time_point{} &&
        now - info.lastPoll < std::chrono::seconds(info.intervalSec)) {
        // RFC 8628: slow_down 后客户端应把间隔增加 5 秒。
        // (std::min) 的括号避开 windows.h 的 min 宏
        info.intervalSec = (std::min)(info.intervalSec + 5, 60);
        SaveSessionLocked(deviceCode, info);
        out = info;
        return PollStatus::SlowDown;
    }
    info.lastPoll = now;
    SaveSessionLocked(deviceCode, info);

    out = info;
    if (info.userId > 0) {
        EraseSessionLocked(deviceCode, info.userCode);
        return PollStatus::Authorized;
    }
    return PollStatus::Pending;
}

} // namespace Services
} // namespace UEAdminAPI

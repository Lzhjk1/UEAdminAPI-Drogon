#include "MFA_Channels.h"
#include "utils/RedisStore.h"
#include <drogon/drogon.h>
#include <json/json.h>

#include <algorithm>
#include <cstdint>
#include <sstream>

#define LOG_TAG "[MFAChannels]"

namespace {

constexpr int kMaxVerifyFailures = 5;

bool ConstantTimeEquals(const std::string &a, const std::string &b) {
    if (a.size() != b.size()) {
        return false;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

UEAdminAPI::utils::RedisStore *ActiveRedis() {
    auto *r = UEAdminAPI::utils::RedisStore::Instance();
    return (r && r->IsEnabled()) ? r : nullptr;
}

std::string MfaRedisKey(eChannelType ch, const std::string &baseInfo) {
    const char *tag = (ch == eChannelType::SMS) ? "sms" : (ch == eChannelType::Email ? "email" : "other");
    return std::string("mfa:") + tag + ":" + baseInfo;
}

int64_t NowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int64_t TimePointToEpochMs(std::chrono::system_clock::time_point tp) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
}

} // namespace

// ========== MFAChannelBase ==========

MFAChannelBase::MFAChannelBase(eChannelType channelType)
    : _channelType(channelType) {}

eChannelType MFAChannelBase::ChannelType() const {
    return _channelType;
}

std::optional<std::shared_ptr<ICodePair>> MFAChannelBase::GetCodePair(const std::string &key, const eMFAType& type) {
    if (type == eMFAType::Error) return std::nullopt;
    if (auto *redis = ActiveRedis()) {
        auto raw = redis->Get(MfaRedisKey(_channelType, key));
        if (!raw) return std::nullopt;
        Json::Value arr;
        Json::CharReaderBuilder rb;
        std::string errs;
        std::istringstream iss(*raw);
        if (!Json::parseFromStream(rb, iss, &arr, &errs) || !arr.isArray()) {
            return std::nullopt;
        }
        const int64_t nowMs = NowEpochMs();
        for (const auto &it : arr) {
            if (!it.isObject()) continue;
            const int64_t expMs = it["expireAtMs"].asInt64();
            if (expMs <= nowMs) continue;
            const eMFAType itemType = static_cast<eMFAType>(it["mfaType"].asUInt());
            if (!(itemType & type)) continue;
            const std::string code = it["code"].asString();
            const auto expTp = std::chrono::system_clock::time_point(std::chrono::milliseconds(expMs));
            if (_channelType == eChannelType::SMS) {
                return std::make_shared<CodePairBase::SMSCodePair>(key, code, itemType, expTp);
            }
            if (_channelType == eChannelType::Email) {
                return std::make_shared<CodePairBase::EmailCodePair>(key, code, itemType, expTp);
            }
        }
        return std::nullopt;
    }
    std::lock_guard lock(_mutex);
    for (const auto &p : _listCodePairs) {
        if (p->BaseInfo() == key && (p->MFAType() & type))
            return p;
    }
    return std::nullopt;
}

bool MFAChannelBase::VerifyTheCode(const std::string &baseInfo, const std::string &code, eMFAType type, std::string &errorMsg, bool isConsume) {
    if (type == eMFAType::Error) {
        errorMsg = "验证码不存在或已过期";
        return false;
    }
    if (auto *redis = ActiveRedis()) {
        static const char *kVerifyLua =
            "local raw = redis.call('GET', KEYS[1]) "
            "if not raw then return 'NOT_FOUND' end "
            "local ok, arr = pcall(cjson.decode, raw) "
            "if not ok or type(arr) ~= 'table' then "
            "  redis.call('DEL', KEYS[1]) return 'NOT_FOUND' "
            "end "
            "local nowMs = tonumber(ARGV[1]) "
            "local qType = tonumber(ARGV[2]) "
            "local inputCode = ARGV[3] "
            "local isConsume = (ARGV[4] == '1') "
            "local maxFail = tonumber(ARGV[5]) "
            "local kept = {} "
            "local matchIdx = nil "
            "for _, it in ipairs(arr) do "
            "  if it.expireAtMs and tonumber(it.expireAtMs) > nowMs then "
            "    kept[#kept + 1] = it "
            "    if not matchIdx and it.mfaType and bit.band(tonumber(it.mfaType), qType) ~= 0 then "
            "      matchIdx = #kept "
            "    end "
            "  end "
            "end "
            "local function saveKept() "
            "  if #kept == 0 then redis.call('DEL', KEYS[1]) return end "
            "  local maxExp = nowMs + 1000 "
            "  for _, it in ipairs(kept) do "
            "    if tonumber(it.expireAtMs) > maxExp then maxExp = tonumber(it.expireAtMs) end "
            "  end "
            "  local ttl = math.max(1, math.ceil((maxExp - nowMs) / 1000)) "
            "  redis.call('SET', KEYS[1], cjson.encode(kept), 'EX', ttl) "
            "end "
            "if not matchIdx then saveKept() return 'NOT_FOUND' end "
            "local target = kept[matchIdx] "
            "if target.code == inputCode then "
            "  if isConsume then table.remove(kept, matchIdx) saveKept() end "
            "  return 'OK' "
            "end "
            "local fails = (tonumber(target.failureCount) or 0) + 1 "
            "if fails >= maxFail then "
            "  table.remove(kept, matchIdx) saveKept() return 'TOO_MANY' "
            "end "
            "target.failureCount = fails "
            "saveKept() "
            "return 'WRONG'";

        auto res = redis->EvalString(
            kVerifyLua,
            {MfaRedisKey(_channelType, baseInfo)},
            {
                std::to_string(NowEpochMs()),
                std::to_string(static_cast<uint32_t>(type)),
                code,
                isConsume ? "1" : "0",
                std::to_string(kMaxVerifyFailures)
            });
        if (!res || *res == "NOT_FOUND") {
            errorMsg = "验证码不存在或已过期";
            return false;
        }
        if (*res == "OK") {
            errorMsg.clear();
            return true;
        }
        if (*res == "TOO_MANY") {
            errorMsg = "验证码错误次数过多，请重新获取";
            return false;
        }
        errorMsg = "验证码错误";
        return false;
    }

    ClearExpired();
    auto target = GetCodePair(baseInfo, type);
    if (!target) {
        errorMsg = "验证码不存在或已过期";
        return false;
    }
    bool result = ConstantTimeEquals(target.value()->Code(), code) &&
                  ((target.value()->MFAType() & type));
    if (result) {
        if (isConsume) {
            std::lock_guard lock(_mutex);
            _listCodePairs.erase(std::remove(_listCodePairs.begin(), _listCodePairs.end(), target.value()), _listCodePairs.end());
        }
        errorMsg.clear();
        return true;
    }

    // 同一个验证码只允许有限次失败，防止 6 位数字被在线穷举。
    bool invalidated = false;
    {
        std::lock_guard lock(_mutex);
        invalidated = target.value()->RecordFailure(kMaxVerifyFailures);
        if (invalidated) {
            _listCodePairs.erase(std::remove(_listCodePairs.begin(), _listCodePairs.end(), target.value()), _listCodePairs.end());
        }
    }
    errorMsg = invalidated ? "验证码错误次数过多，请重新获取" : "验证码错误";
    return false;
}

void MFAChannelBase::ClearExpired() {
    std::lock_guard lock(_mutex);
    _listCodePairs.erase(
        std::remove_if(_listCodePairs.begin(), _listCodePairs.end(),
                       [](const std::shared_ptr<ICodePair> &p) { return p->IsExpired(); }),
        _listCodePairs.end());
}

bool MFAChannelBase::AddCodePairToList(std::shared_ptr<ICodePair> codePair) {
    if (auto *redis = ActiveRedis()) {
        if (!codePair || !codePair->IsEverythingAllSet())
            return false;
        static const char *kAddLua =
            "local nowMs = tonumber(ARGV[1]) "
            "local newType = tonumber(ARGV[2]) "
            "local newCode = ARGV[3] "
            "local newExp = tonumber(ARGV[4]) "
            "local raw = redis.call('GET', KEYS[1]) "
            "local kept = {} "
            "if raw then "
            "  local ok, arr = pcall(cjson.decode, raw) "
            "  if ok and type(arr) == 'table' then "
            "    for _, it in ipairs(arr) do "
            "      if it.expireAtMs and tonumber(it.expireAtMs) > nowMs and tonumber(it.mfaType) ~= newType then "
            "        kept[#kept + 1] = it "
            "      end "
            "    end "
            "  end "
            "end "
            "kept[#kept + 1] = {mfaType=newType, code=newCode, expireAtMs=newExp, failureCount=0} "
            "local maxExp = newExp "
            "for _, it in ipairs(kept) do "
            "  if tonumber(it.expireAtMs) > maxExp then maxExp = tonumber(it.expireAtMs) end "
            "end "
            "local ttl = math.max(1, math.ceil((maxExp - nowMs) / 1000)) "
            "redis.call('SET', KEYS[1], cjson.encode(kept), 'EX', ttl) "
            "return '1'";

        auto res = redis->EvalString(
            kAddLua,
            {MfaRedisKey(_channelType, codePair->BaseInfo())},
            {
                std::to_string(NowEpochMs()),
                std::to_string(static_cast<uint32_t>(codePair->MFAType())),
                codePair->Code(),
                std::to_string(TimePointToEpochMs(codePair->ExpireTime()))
            });
        return res.has_value() && *res == "1";
    }

    ClearExpired();
    if (!codePair->IsEverythingAllSet())
        return false;
    std::lock_guard lock(_mutex);
    auto it = std::find_if(_listCodePairs.begin(), _listCodePairs.end(),
                           [&](const std::shared_ptr<ICodePair> &p) {
                               return p->BaseInfo() == codePair->BaseInfo() && p->MFAType() == codePair->MFAType();
                           });
    if (it != _listCodePairs.end())
        _listCodePairs.erase(it);
    _listCodePairs.push_back(codePair);
    return true;
}

eChannelType MFAChannelBase::DetermineChannelType(const std::string &target) {
    if (target.empty())
        throw std::invalid_argument("target不能传入空值!");
    static std::regex phoneRegex(R"(^1\d{10}$)");
    static std::regex emailRegex(R"(^[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}$)");
    if (std::regex_match(target, phoneRegex))
        return eChannelType::SMS;
    if (std::regex_match(target, emailRegex))
        return eChannelType::Email;
    return eChannelType::None;
}

bool MFAChannelBase::StoreCodePair(std::shared_ptr<ICodePair> codePair) {
    // 测试模式专用: 跳过真实发送, 直接将验证码对存入内存列表
    return AddCodePairToList(codePair);
}

// ========== MFA_EmailChannel ==========

MFA_EmailChannel::MFA_EmailChannel(IEmailService *emailService)
    : MFAChannelBase(eChannelType::Email) 
{
    _emailService = emailService;
    
    auto config = drogon::app().getCustomConfig();
    _emailErrorMap.clear();
    for (const auto& key : config["Email"]["ErrorPatterns"].getMemberNames()) {
        _emailErrorMap[key] = config["Email"]["ErrorPatterns"][key].asString();
    }
}

drogon::Task<std::pair<bool, std::string>> MFA_EmailChannel::SendCode(std::shared_ptr<ICodePair> codePair) {
    if (!codePair) {
        LOG_ERROR << LOG_TAG << ("验证码发送失败, 给出的验证码为空");
        co_return {false, "验证码发送失败, 给出的验证码为空"};
    }
    if (!codePair->IsEverythingAllSet()) {
        LOG_ERROR << LOG_TAG << ("验证码发送失败, 给出的验证码信息不完整");
        co_return {false, "验证码发送失败, 给出的验证码信息不完整"};
    }
    std::string subject = "优易软件验证码";
    std::string content = "您的验证码为: " + codePair->Code();

    std::string ret = co_await _emailService->SendEmailCoro(codePair->BaseInfo(), subject, content);
    // 检查返回的字符串, 如果其中有fail字样则表示发送失败
    // 这种检测方法不稳定, 以后应该会更换emailService
    if (ret.find("EMail sent") == std::string::npos) {
       LOG_ERROR << LOG_TAG << ("验证码发送失败, 邮件发送失败: " + ret);
       std::string errMsg;
       for (const auto &kv : _emailErrorMap) {
           if (ret.find(kv.first) != std::string::npos) { errMsg = kv.second; break; }
       }
       co_return {false, std::string("验证码邮件发送失败: ") + errMsg};
    }
    AddCodePairToList(codePair);
    LOG_INFO << LOG_TAG << ("验证码发送成功, 目标邮箱: " + codePair->BaseInfo() + ", 验证码: " + codePair->Code() + ", 邮件ID: " + ret);
    co_return {true, "验证码发送成功."};
}

// ========== MFA_SMSChannel ==========

MFA_SMSChannel::MFA_SMSChannel(ISmsService *smsService)
    : MFAChannelBase(eChannelType::SMS) 
{
    _smsService = smsService;
}

drogon::Task<std::pair<bool, std::string>> MFA_SMSChannel::SendCode(std::shared_ptr<ICodePair> codePair) {
    if (!codePair) {
        LOG_ERROR << LOG_TAG << ("短信验证码发送失败, 给出的验证码为空");
        co_return {false, "短信验证码发送失败, 给出的验证码为空"};
    }
    if (!codePair->IsEverythingAllSet()) {
        LOG_ERROR << LOG_TAG << ("短信验证码发送失败, 给出的验证码信息不完整");
        co_return {false, "短信验证码发送失败, 给出的验证码信息不完整"};
    }

    bool isSuccess = co_await _smsService->SendSms(codePair->BaseInfo(), codePair->MFAType(), {codePair->Code()});

    if (!isSuccess) {
        co_return {false, "短信验证码发送失败"};
    }
    AddCodePairToList(codePair);
    co_return {true, "短信验证码发送成功"};
}

bool MFA_SMSChannel::VerifyTheCode(const string &baseInfo, const string &code, eMFAType type, string &errorMsg, bool isConsume) {
    auto [countryCode, phoneNumber] = CodePairBase::SMSCodePair::ParsePhoneNumber(baseInfo);
    return MFAChannelBase::VerifyTheCode(countryCode + phoneNumber, code, type, errorMsg, isConsume);
}

optional<shared_ptr<ICodePair>> MFA_SMSChannel::GetCodePair(const std::string &key, const eMFAType& type) {
    // 与 VerifyTheCode 同样的区号归一化逻辑
    auto [countryCode, phoneNumber] = CodePairBase::SMSCodePair::ParsePhoneNumber(key);
    return MFAChannelBase::GetCodePair(countryCode + phoneNumber, type);
}

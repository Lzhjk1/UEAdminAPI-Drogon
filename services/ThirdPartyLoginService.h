#pragma once
#include "utils/SingletonWithInit.h"
#include "json/json.h"
#include <string>
#include <memory>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <chrono>
#include <drogon/HttpClient.h>
#include <drogon/HttpAppFramework.h>
#include <shared_mutex>
#include "utils/HttpResult.h"
#include "utils/EnumThirdPartyPlatform.h"

namespace UEAdminAPI {
namespace Services {

// 第三方登录值
class ThirdPartyLoginValue {
public:
    ThirdPartyLoginValue(const std::string& code, const std::string& verifyCode, 
                        const std::chrono::system_clock::time_point& expireTime);

    ThirdPartyLoginValue(const std::string& code, const std::string& verifyCode);


    std::string code;
    std::string verifyCode;
    std::string authorizationCode;  // 回调时获得的code, 用于获取accessToken
    std::string accessToken;        // QQ官方给出60天有效期, 用于获取OpenID等信息
    std::string refreshToken;
    std::string openId;
    std::string nickName;
    std::string avatarImgUrl;
    // 发起本次第三方登录的设备 user_code（公开短码，可为空；旧 ueclient 流程不传）。
    // 第三方平台只会回传 code/state，附加参数会丢失，所以 user_code 必须存服务端，
    // 回调时按第三方 code 反查；它只用于定位设备会话，不能换 token。
    std::string userCode;
    std::chrono::system_clock::time_point expireTime;
    bool consumed = false;
    bool ready = false; // 表示第三方登录流程是否完全结束(包括获取Token, OpenId等)
    
    // 互斥锁, 用于保护内部数据的读写安全
    mutable std::recursive_mutex mutex;

    bool isExpired() const {
        return expireTime <= std::chrono::system_clock::now();
    }
};

// 第三方登录平台接口
class IThirdPartyLoginPlatform {
public:
    virtual ~IThirdPartyLoginPlatform() = default;

    // 获取code对应的登录值
    virtual drogon::Task<std::shared_ptr<ThirdPartyLoginValue>> getLoginValue(const std::string& code) = 0;
    // 验证code与verifyCode是否匹配, 并且验证是否已经经过callback获取了authorizationCode
    virtual drogon::Task<bool> verifyTheCode(const std::string& code, const std::string& verifyCode) = 0;
    virtual drogon::Task<std::shared_ptr<ThirdPartyLoginValue>> createNewThirdLoginValue() = 0;
    virtual drogon::Task<void> clearExpired() = 0;
    virtual drogon::Task<bool> fetchTokens(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<std::string> getAccessToken(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<bool> fetchOpenId(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<std::string> getOpenId(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<std::string> getAuthorizationUrl(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<bool> fetchThirdPartyUserInfo(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<std::string> getThirdPartyUserNickName(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<bool> callBack(const std::string& code, const std::string& state) = 0;
    virtual drogon::Task<std::string> saveInfoToDB(std::shared_ptr<ThirdPartyLoginValue> value) = 0;
    virtual drogon::Task<void> consumeLoginValue(const std::string& code) = 0;
    virtual drogon::Task<void> saveLoginValue(const std::shared_ptr<ThirdPartyLoginValue>& value) = 0;

    virtual UEAdminAPI::utils::EnumThirdPartyPlatform getPlatform() const = 0;
    virtual std::string getRedirectUrl() const = 0;
    // appid: 公开值, 供登录页在页内渲染二维码 (微信 wxLogin.js) 使用。
    // 注意: clientSecret 属于机密, 任何情况下都不得经接口暴露。
    virtual std::string getClientId() const = 0;
};

// 第三方登录平台基类
class ThirdPartyLoginPlatformBase : public IThirdPartyLoginPlatform {
public:
    ThirdPartyLoginPlatformBase(const Json::Value& config, const UEAdminAPI::utils::EnumThirdPartyPlatform& platform);
    virtual ~ThirdPartyLoginPlatformBase() = default;

    drogon::Task<std::shared_ptr<ThirdPartyLoginValue>> getLoginValue(const std::string& code) override;
    drogon::Task<bool> verifyTheCode(const std::string& code, const std::string& verifyCode) override;
    drogon::Task<std::shared_ptr<ThirdPartyLoginValue>> createNewThirdLoginValue() override;
    drogon::Task<void> clearExpired() override;
    drogon::Task<void> consumeLoginValue(const std::string& code) override;
    drogon::Task<void> saveLoginValue(const std::shared_ptr<ThirdPartyLoginValue>& value) override;

    UEAdminAPI::utils::EnumThirdPartyPlatform getPlatform() const override {
        return platform;
    }

    std::string getRedirectUrl() const override {
        return redirectUrl;
    }

    std::string getClientId() const override {
        return clientId;
    }

protected:
    std::string serverHost;
    std::string clientId;
    std::string clientSecret;
    UEAdminAPI::utils::EnumThirdPartyPlatform platform;
    std::string redirectUrl;

    std::shared_mutex mutex;
    std::vector<std::shared_ptr<ThirdPartyLoginValue>> loginValues;

    drogon::HttpClientPtr httpClient;

    std::tuple<std::string, std::string, std::string> checkAndGetPlatformConfig(const UEAdminAPI::utils::EnumThirdPartyPlatform& platform, const Json::Value& config);
};

// QQ第三方登录平台实现
class ThirdPartyLoginPlatform_QQ : public ThirdPartyLoginPlatformBase {
public:
    ThirdPartyLoginPlatform_QQ(const Json::Value& config);

    drogon::Task<bool> fetchTokens(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getAccessToken(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<bool> fetchOpenId(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getOpenId(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getAuthorizationUrl(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<bool> fetchThirdPartyUserInfo(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getThirdPartyUserNickName(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<bool> callBack(const std::string& code, const std::string& state) override;
    drogon::Task<std::string> saveInfoToDB(std::shared_ptr<ThirdPartyLoginValue> value) override;
};

// 微信第三方登录平台实现
class ThirdPartyLoginPlatform_WeChat : public ThirdPartyLoginPlatformBase {
public:
    ThirdPartyLoginPlatform_WeChat(const Json::Value& config);

    drogon::Task<bool> fetchTokens(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getAccessToken(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<bool> fetchOpenId(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getOpenId(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getAuthorizationUrl(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<bool> fetchThirdPartyUserInfo(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<std::string> getThirdPartyUserNickName(std::shared_ptr<ThirdPartyLoginValue> value) override;
    drogon::Task<bool> callBack(const std::string& code, const std::string& state) override;
    drogon::Task<std::string> saveInfoToDB(std::shared_ptr<ThirdPartyLoginValue> value) override;
};

// 第三方登录管理器
class ThirdPartyLoginService : public SingletonWithInit<ThirdPartyLoginService> {
public:
    ThirdPartyLoginService(const Json::Value& config);

    drogon::Task<IThirdPartyLoginPlatform*> getPlatform(UEAdminAPI::utils::EnumThirdPartyPlatform platform);
    drogon::Task<IThirdPartyLoginPlatform*> getPlatform(const std::string& platform);
    
    // 不要使用!
    // 因为会在多个platform里搜索code, 而code是由各个platform自己生成, 所以存在重复可能.
    // 请使用platform自己的方法
    drogon::Task<std::tuple<UEAdminAPI::utils::EnumThirdPartyPlatform, std::shared_ptr<ThirdPartyLoginValue>>> getCodeAndItsPlatform(const std::string& code);
    drogon::Task<void> deletePlatform(UEAdminAPI::utils::EnumThirdPartyPlatform platform);
    drogon::Task<void> clearExpired();

    drogon::Task<UEAdminAPI::utils::HttpResult> GetLoginUrl(const std::string &platform, const std::string &userCode = "");
    drogon::Task<UEAdminAPI::utils::HttpResult> Callback(const std::string &platform, const std::string &code, const std::string &state);
    drogon::Task<drogon::HttpResponsePtr> CallbackRedirect(const std::string &platform, const std::string &code, const std::string &state);
    drogon::Task<UEAdminAPI::utils::HttpResult> BindAccount(int userId, const std::string &platform, const std::string &code, const std::string &verifyCode);
    drogon::Task<UEAdminAPI::utils::HttpResult> VerifyLogin(const std::string &platform, const std::string &code, const std::string &verifyCode, bool onlyCheck = true);
    drogon::Task<UEAdminAPI::utils::HttpResult> CreateUserFromThirdParty(const std::string &platform, const std::string &code, const std::string &verifyCode);
    
    // 直接通过第三方平台登录
    drogon::Task<UEAdminAPI::utils::HttpResult> LoginWithThirdParty(const std::string &platform, const std::string &code, const std::string &verifyCode);

    drogon::Task<UEAdminAPI::utils::HttpResult> UnbindAccount(int userId, const std::string &platform);

private:
    std::mutex mutex;
    std::unordered_map<UEAdminAPI::utils::EnumThirdPartyPlatform, std::unique_ptr<IThirdPartyLoginPlatform>> platforms;
};

} // namespace Services
} // namespace UEAdminAPI

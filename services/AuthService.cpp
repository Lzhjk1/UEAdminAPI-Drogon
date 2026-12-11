#include "AuthService.h"

#include <jwt-cpp/jwt.h>
#include <jwt-cpp/traits/open-source-parsers-jsoncpp/defaults.h>
#include <jwt-cpp/traits/open-source-parsers-jsoncpp/traits.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <numeric>
#include <fstream>

#include "services/AuthService.h"
#include "services/MFAService.h"
#include "services/GitlabService.h"
#include "services/ThirdPartyLoginService.h"
#include "services/TeamService.h"

#include "models/UserFlashtoken.h"
#include "models/User.h"
#include "models/UserGitlabInfo.h"
#include "models/UserThirdPartyInfo.h"
#include "models/ThirdPartyPlatforms.h"
#include "models/UserDeleted.h"

#include "utils/EnumUserPrivileges.h"
#include "utils/RandomGenerator.h"
#include "utils/DataFormatUtils.h"
#include "utils/MFA/MFA_Channels.h"
#include "utils/MFA/MFACodePair.h"
#include "utils/PostParamMap.h"

using namespace drogon_model::UEAdminAPI;
using namespace drogon::orm;
using namespace UEAdminAPI;
using namespace UEAdminAPI::Services;
using namespace UEAdminAPI::utils;

// =====================================================================
// RSA 密钥初始化
// =====================================================================

/**
 * @brief 初始化 RSA 密钥对
 * 优先级：1. 从 PEM 文件加载  2. 从配置内嵌 PEM 字符串加载  3. 自动生成 2048 位密钥对
 * @param config JSON 配置对象，从 custom_config.UserManage 读取
 */
void AuthService::initRsaKeys(const Json::Value &config) {
    // 优先从配置文件加载 PEM 文件路径
    auto &jwtCfg = config["UserManage"];
    std::string privKeyPath = jwtCfg.get("rsa_private_key", "").asString();
    std::string pubKeyPath  = jwtCfg.get("rsa_public_key", "").asString();

    if (!privKeyPath.empty() && !pubKeyPath.empty()) {
        // 从文件加载
        std::ifstream privFile(privKeyPath);
        std::ifstream pubFile(pubKeyPath);
        if (privFile && pubFile) {
            _privateKeyPem.assign(
                (std::istreambuf_iterator<char>(privFile)),
                std::istreambuf_iterator<char>());
            _publicKeyPem.assign(
                (std::istreambuf_iterator<char>(pubFile)),
                std::istreambuf_iterator<char>());
            LOG_INFO << "AuthService: RSA keys loaded from files";
            return;
        }
    }

    // 尝试从配置读取 PEM 字符串（方便内嵌配置）
    std::string privKeyStr = jwtCfg.get("rsa_private_key_pem", "").asString();
    std::string pubKeyStr  = jwtCfg.get("rsa_public_key_pem", "").asString();
    if (!privKeyStr.empty() && !pubKeyStr.empty()) {
        _privateKeyPem = privKeyStr;
        _publicKeyPem  = pubKeyStr;
        LOG_INFO << "AuthService: RSA keys loaded from config";
        return;
    }

    // 都不存在则自动生成
    LOG_INFO << "AuthService: No RSA keys found, generating new key pair...";
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
    if (!ctx) {
        LOG_ERROR << "AuthService: Failed to create EVP_PKEY_CTX";
        throw std::runtime_error("RSA key generation failed");
    }

    EVP_PKEY_keygen_init(ctx);
    EVP_PKEY_CTX_set_rsa_keygen_bits(ctx, 2048);

    EVP_PKEY *pkey = nullptr;
    if (EVP_PKEY_keygen(ctx, &pkey) != 1) {
        EVP_PKEY_CTX_free(ctx);
        LOG_ERROR << "AuthService: RSA key generation failed";
        throw std::runtime_error("RSA key generation failed");
    }
    EVP_PKEY_CTX_free(ctx);

    // 提取 PEM
    BIO *privBio = BIO_new(BIO_s_mem());
    BIO *pubBio  = BIO_new(BIO_s_mem());
    if (!privBio || !pubBio) {
        EVP_PKEY_free(pkey);
        BIO_free(privBio);
        BIO_free(pubBio);
        throw std::runtime_error("BIO creation failed");
    }

    PEM_write_bio_PrivateKey(privBio, pkey, nullptr, nullptr, 0, nullptr, nullptr);
    PEM_write_bio_PUBKEY(pubBio, pkey);

    size_t privLen = BIO_pending(privBio);
    size_t pubLen  = BIO_pending(pubBio);
    _privateKeyPem.resize(privLen);
    _publicKeyPem.resize(pubLen);
    BIO_read(privBio, _privateKeyPem.data(), (int)privLen);
    BIO_read(pubBio,  _publicKeyPem.data(),  (int)pubLen);

    BIO_free(privBio);
    BIO_free(pubBio);
    EVP_PKEY_free(pkey);

    LOG_INFO << "AuthService: RSA key pair generated successfully";
}

// =====================================================================

AuthService::AuthService(const Json::Value &config) {
    _secret = config["UserManage"]["jwt_secret"].asString();
    _jwtIssuer = config["UserManage"]["jwt_issuer"].asString();

    if (config["UserManage"].isMember("tokenExpeirSec") && config["UserManage"]["tokenExpeirSec"].isInt()) {
        _tokenExpireSec = config["UserManage"]["tokenExpeirSec"].asInt();
    } else if (config["UserManage"].isMember("tokenExpireSec") && config["UserManage"]["tokenExpireSec"].isInt()) {
        _tokenExpireSec = config["UserManage"]["tokenExpireSec"].asInt();
    }
    
    if (config["UserManage"].isMember("tokenFlashTokenSec") && config["UserManage"]["tokenFlashTokenSec"].isInt()) {
        _flashTokenExpireSec = config["UserManage"]["tokenFlashTokenSec"].asInt();
    }

    // 检查
    if (_secret.empty() || _jwtIssuer.empty()) {
        LOG_ERROR << "UserManage:jwt_secert or jwt_issuer unset";
        throw std::runtime_error("UserManage:jwt_secert or jwt_issuer unset");
    }

    // 初始化 RSA 密钥对（用于 RS256 签名）
    initRsaKeys(config);
    
    LOG_INFO << "AuthService 初始化完成";
}

std::vector<unsigned char> AuthService::stringToVector(const std::string &str) {
    return std::vector<unsigned char>(str.begin(), str.end());
}
std::string AuthService::vectorToString(const std::vector<unsigned char> &vec) {
    return std::string(vec.begin(), vec.end());
}
std::string AuthService::vectorToString(const std::vector<char> &vec) {
    return std::string(vec.begin(), vec.end());
}

std::tuple<std::vector<unsigned char>, std::vector<unsigned char>> AuthService::CreatePasswordHash(const std::string &password) {
    // 生成随机 salt
    std::vector<unsigned char> salt(64);
    RAND_bytes(salt.data(), salt.size());

    // 计算 HMACSHA512
    unsigned int len = SHA512_DIGEST_LENGTH;
    std::vector<unsigned char> hash(len);
    HMAC(EVP_sha512(), salt.data(), salt.size(),
         reinterpret_cast<const unsigned char *>(password.data()), password.size(),
         hash.data(), &len);

    return std::make_tuple(hash, salt);
}

std::tuple<std::string, std::string> AuthService::CreateStrPasswordHash(const std::string &password) {
    auto [hash, salt] = CreatePasswordHash(password);
    return std::make_tuple(vectorToString(hash), vectorToString(salt));
}
bool AuthService::VerifyPasswordHash(const std::string &password,
                                        const std::vector<unsigned char> &hash,
                                        const std::vector<unsigned char> &salt) {
    unsigned int len = SHA512_DIGEST_LENGTH;
    std::vector<unsigned char> computedHash(len);
    HMAC(EVP_sha512(), salt.data(), salt.size(),
         reinterpret_cast<const unsigned char *>(password.data()), password.size(),
         computedHash.data(), &len);
    return computedHash == hash;
}

bool AuthService::VerifyPasswordHash(const std::string &password,
                                        const std::shared_ptr<std::vector<char>> &hashPtr,
                                        const std::shared_ptr<std::vector<char>> &saltPtr) {
    // 创建不拥有数据的vector视图，避免复制
    std::vector<unsigned char> hashView(
        reinterpret_cast<unsigned char *>(hashPtr->data()),
        reinterpret_cast<unsigned char *>(hashPtr->data() + hashPtr->size()));
    std::vector<unsigned char> saltView(
        reinterpret_cast<unsigned char *>(saltPtr->data()),
        reinterpret_cast<unsigned char *>(saltPtr->data() + saltPtr->size()));

    // 调用原始函数
    return VerifyPasswordHash(password, hashView, saltView);
}

std::string AuthService::CreateToken(int id, int status, uint64_t durationSeconds,
                                     const std::string &username,
                                     const std::string &nickname) {
    if (durationSeconds == 0) {
        durationSeconds = _tokenExpireSec;
    }
    auto builder = jwt::create()
                     .set_issuer(_jwtIssuer)
                     .set_type("JWS")
                     .set_payload_claim("id", jwt::claim(std::to_string(id)))
                     .set_payload_claim(std::string("tokenType"), jwt::claim(std::string("token")))
                     // status是附加验证信息
                     .set_payload_claim(std::string("status"), jwt::claim(std::to_string(status)))
                     .set_payload_claim(std::string("username"), jwt::claim(username.empty() ? std::to_string(id) : username))
                     .set_payload_claim(std::string("nickname"), jwt::claim(nickname.empty() ? (username.empty() ? std::to_string(id) : username) : nickname))
                     .set_expires_in(std::chrono::seconds{durationSeconds});

    // 仅使用 RS256 非对称签名。不再回退到 HS512, 否则签出的 Token 无法通过仅 RS256 的验证。
    if (_privateKeyPem.empty() || _publicKeyPem.empty()) {
        LOG_ERROR << "AuthService: RSA key pair not configured, cannot sign token";
        throw std::runtime_error("RSA key pair not configured");
    }

    return builder.sign(jwt::algorithm::rs256(_publicKeyPem, _privateKeyPem, "", ""));
}
std::string AuthService::CreateFlashToken(int id, int status, uint64_t durationSeconds,
                                          const std::string &username,
                                          const std::string &nickname) {
    if (durationSeconds == 0) {
        durationSeconds = _flashTokenExpireSec;
    }
    auto builder = jwt::create()
                     .set_issuer(_jwtIssuer)
                     .set_type("JWS")
                     .set_payload_claim("id", jwt::claim(std::to_string(id)))
                     .set_payload_claim(std::string("tokenType"), jwt::claim(std::string("flashToken")))
                     // status是附加验证信息
                     .set_payload_claim(std::string("status"), jwt::claim(std::to_string(status)))
                     .set_payload_claim(std::string("username"), jwt::claim(username.empty() ? std::to_string(id) : username))
                     .set_payload_claim(std::string("nickname"), jwt::claim(nickname.empty() ? (username.empty() ? std::to_string(id) : username) : nickname))
                     .set_expires_in(std::chrono::seconds{durationSeconds});

    // 仅使用 RS256 非对称签名。不再回退到 HS512, 否则签出的 Token 无法通过仅 RS256 的验证。
    if (_privateKeyPem.empty() || _publicKeyPem.empty()) {
        LOG_ERROR << "AuthService: RSA key pair not configured, cannot sign flashToken";
        throw std::runtime_error("RSA key pair not configured");
    }

    return builder.sign(jwt::algorithm::rs256(_publicKeyPem, _privateKeyPem, "", ""));
}

drogon::Task<std::tuple<std::string, std::string, int>> AuthService::NewTokenPair(int userId) {
    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<UserFlashtoken> mapper(dbClientPtr);

    int status = RandomGenerator::getInt(1, INT_MAX);

    UserFlashtoken row;
    bool needInsert = false;
    try {
        row = mapper.findByPrimaryKey(userId);
    } catch (const UnexpectedRows &e) {
        needInsert = true;
    }

    std::string flashToken, token;
    try {
        Mapper<User> userMapper(dbClientPtr);
        User user = userMapper.findByPrimaryKey(userId);
        std::string username = user.getValueOfName();
        std::string nickname = user.getNickName() ? user.getValueOfNickName() : username;
        flashToken = CreateFlashToken(userId, status, 0, username, nickname);
        token = CreateToken(userId, status, 0, username, nickname);
    } catch (const std::exception &e) {
        LOG_ERROR << "NewTokenPair: failed to load user " << userId << ": " << e.what();
        flashToken = CreateFlashToken(userId, status);
        token = CreateToken(userId, status);
    }

    if (needInsert) {
        UserFlashtoken newRow;
        newRow.setUserId(userId);
        newRow.setStatus(status);
        newRow.setStatusForToken(status);
        mapper.insert(newRow);
    } else {
        row.setStatus(status);
        row.setStatusForToken(status);
        auto ret = mapper.update(row);
        if (ret != 1) {
            co_return std::make_tuple(std::string(), std::string(), -1);
        }
    }

    co_return std::make_tuple(token, flashToken, status);
}

drogon::Task<std::tuple<std::string, int>> AuthService::NewToken(int userId, int status) {
    if(status == -1){
        status = RandomGenerator::getInt(1, INT_MAX);
    }

    //auto dbClientPtr = drogon::app().getDbClient();
    //Mapper<UserFlashtoken> mapper(dbClientPtr);

    //UserFlashtoken row;
    //bool needInsert = false;
    //try {
    //    row = mapper.findByPrimaryKey(userId);
    //} catch (const UnexpectedRows &e) {
    //    needInsert = true;
    //}

    //if (needInsert) {
    //    UserFlashtoken newRow;
    //    newRow.setUserId(userId);
    //    newRow.setStatusForToken(status);
    //    mapper.insert(newRow);
    //} else {
    //    row.setStatusForToken(status);
    //    (void)mapper.update(row);
    //}

    std::string token;
    try {
        auto dbClientPtr = drogon::app().getDbClient();
        Mapper<User> mapperUsers(dbClientPtr);
        User user = mapperUsers.findByPrimaryKey(userId);
        std::string username = user.getValueOfName();
        std::string nickname = user.getNickName() ? user.getValueOfNickName() : username;
        token = CreateToken(userId, status, 0, username, nickname);
    } catch (const std::exception &e) {
        LOG_ERROR << "NewToken: failed to load user " << userId << ": " << e.what();
        token = CreateToken(userId, status);
    }
    co_return std::make_tuple(token, status);
}

std::tuple<bool, int, int, int> AuthService::CheckTokenAndParseUserId(const std::string &token) {
    std::string tokenType;
    int32_t userId = -1;
    int status = -1;
    int isFlashToken = -1;
    try{
        // 解码并验证token
        auto decoded = jwt::decode(token);

        // 仅接受 RS256 非对称签名验证。
        // 注意: 不允许回退到 HS512 (静态共享密钥), 否则拿到 config 中 jwt_secret 的攻击者可伪造任意用户 Token。
        if (_publicKeyPem.empty()) {
            LOG_ERROR << "AuthService: RSA public key not configured, cannot verify token";
            return std::make_tuple(false, -1, -1, -1);
        }

        // 强制要求 exp 声明, 防止缺失 exp 的永久有效 Token
        if (!decoded.has_payload_claim("exp")) {
            LOG_ERROR << std::format("对于Token: {}, 缺失 exp 声明", token);
            return std::make_tuple(false, -1, -1, -1);
        }

        auto verifier = jwt::verify()
            .allow_algorithm(jwt::algorithm::rs256(_publicKeyPem, "", "", ""))
            .with_issuer(_jwtIssuer);
        verifier.verify(decoded);

        tokenType = decoded.get_payload_claim("tokenType").as_string();
        if(tokenType != "token" && tokenType != "flashToken"){
            LOG_ERROR << std::format("对于Token: {}, tokenType 既不是 token, 也不是 flashToken", token);
            return std::make_tuple(false, -1, -1, -1);
        }
        isFlashToken = tokenType == "flashToken";
        status = std::stoi(decoded.get_payload_claim("status").as_string());
        userId = std::stoi(decoded.get_payload_claim("id").as_string());
        return std::make_tuple(true, userId, status, isFlashToken);
    }
    catch (const jwt::error::token_verification_exception &e) {
        LOG_ERROR << std::format("对于Token: {}, 验证失败: {}", token, e.what());
        return std::make_tuple(false, userId, status, isFlashToken);
    }
    catch (const jwt::error::signature_verification_exception& e) {
        LOG_ERROR << std::format("对于Token: {}, 签名无效: {}", token, e.what());
        return std::make_tuple(false, userId, status, isFlashToken);
    }
    catch (const std::out_of_range &e) {
        LOG_ERROR << std::format("对于Token: {}, 缺失的Claim: {}", token, e.what());
        return std::make_tuple(false, userId, status, isFlashToken);
    }
    catch (const std::invalid_argument &e) {
        LOG_ERROR << std::format("对于Token: {}, Claim解析错误: {}", token, e.what());
        return std::make_tuple(false, userId, status, isFlashToken);
    }
    catch (const std::exception &e) {
        LOG_ERROR << std::format("对于Token: {}, 未知错误: {}", token, e.what());
        return std::make_tuple(false, userId, status, isFlashToken);
    }
}

Task<HttpResult> AuthService::VerifyToken(const std::string &token) {
    HttpResult result;
    if (!DataFormatUtil::isJwtString(token)) {
        result.setResult(ApiErrorCode::ApiError_InvalidJsonFormat, "invalid token");
        co_return result;
    }

    auto [isSuccess, userId, status, isFlashToken] = CheckTokenAndParseUserId(token);
    bool valid = true;
    // 目前只有FlashToken才检查状态
    if(isFlashToken == 1){
        valid = co_await CheckTokenStatus(userId, status, isFlashToken);
        result.jsondata["valid"] = valid;
    }

    result.jsondata["userId"] = userId;
    result.jsondata["status"] = status;

    result.jsondata["tokenType"] = isFlashToken == -1 ? "undefined" : isFlashToken == 1 ? "flashToken" : "token";

    if (!isSuccess) {
        result.setResult(ApiErrorCode::ApiError_TokenInvalidOrExpired, "Token验证失败");
        co_return result;
    }
    if(!valid){
        result.setResult(ApiErrorCode::ApiError_AuthenticationFailed, "FlashToken已失效");
        co_return result;
    }

    result.setResult(ApiErrorCode::ApiError_Success, isFlashToken == 1 ? "FlashToken验证成功" : "Token验证成功");
    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::Logout(int userId) {
    HttpResult result;
    
    if (userId <= 0) {
        result.setResult(ApiErrorCode::ApiError_InvalidTokenType, "无效的 Token");
        co_return result;
    }

    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<UserFlashtoken> mapper(dbClientPtr);
    
    try {
        auto row = mapper.findByPrimaryKey(userId);
        
        // 2. 使 Token 失效
        // 根据 token 类型更新对应的状态字段
        // 由于我们现在不区分是哪种Token触发的注销，统一将两者都置为失效
        row.setStatus(-1); 
        row.setStatusForToken(-1);
        
        auto ret = mapper.update(row);
        if (ret != 1) {
            result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "注销失败: 数据库更新错误");
            co_return result;
        }
    } catch (const UnexpectedRows &e) {
        // 用户没有登录记录, 也算注销成功
    } catch (const std::exception &e) {
        LOG_ERROR << "Logout error: " << e.what();
        result.setResult(ApiErrorCode::ApiError_InternalError, "内部错误");
        co_return result;
    }

    result.setResult(ApiErrorCode::ApiError_Success, "注销成功");
    co_return result;
}

drogon::Task<bool> AuthService::CheckUserExist(const std::string &email, const std::string &phone) {
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapper(dbClientPtr);

    if (!email.empty()) {
        try {
            mapper.findOne(Criteria(User::Cols::_email, CompareOperator::EQ, email));
            co_return true;
        } catch (...) {}
    }

    if (!phone.empty()) {
        try {
            mapper.findOne(Criteria(User::Cols::_telephone_number, CompareOperator::EQ, phone));
            co_return true;
        } catch (...) {}
    }

    co_return false;
}

drogon::Task<bool> AuthService::CheckUserExist(const std::string &target) {
    if (DataFormatUtil::isEmail(target)) {
        co_return co_await CheckUserExist(target, "");
    } else if (DataFormatUtil::isPhoneNumber(target)) {
        co_return co_await CheckUserExist("", target);
    }
    co_return false;
}

Task<HttpResult> AuthService::RegisterByEmail(
    const std::string &username, 
    const std::string &password, 
    const std::string &email, 
    const UserPrivileges &privilege, 
    const bool &isMale, 
    const std::string &nickname) {
    HttpResult result;

    // 自助注册只能创建普通用户，管理员必须走后台/团队授权链路。
    if ((static_cast<int>(privilege) & static_cast<int>(UserPrivileges::Admin)) != 0) {
        result.setResult(ApiErrorCode::ApiError_AdminPrivilegeRequired, "自助注册不能创建管理员");
        co_return result;
    }
    
    // 2. 数据库查重
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);
    // 使用同步辅助函数
    // 用户名一经使用不得复用：现存账号与已注销台账都要查
    if (co_await IsUserNameTaken(username)) {
        result.setResult(ApiErrorCode::ApiError_UsernameAlreadyExists);
        co_return result;
    }
    if (co_await CheckIfExist(mapperUsers, Criteria(User::Cols::_email, CompareOperator::EQ, email))) {
        result.setResult(ApiErrorCode::ApiError_EmailAlreadyExists);
        co_return result;
    }
    // 3. 组装对象
    auto newUser = User();
    newUser.setName(username);
    auto [passwordHash, passwordSalt] = CreateStrPasswordHash(password);
    newUser.setPasswordHash(passwordHash);
    newUser.setPasswordSalt(passwordSalt);
    newUser.setPrivilege(int(privilege));
    newUser.setNickName(nickname.empty() ? username : nickname);
    newUser.setIsMale(isMale);
    newUser.setCreateAt(trantor::Date::now());
    newUser.setEmail(email);
    // 4. 执行
    co_return co_await ExecuteRegistrationTransaction(newUser, password, email);
}


Task<HttpResult> AuthService::RegisterByPhone(
        const std::string &username, 
        const std::string &password, 
        const std::string &phoneNumber, 
        const UserPrivileges &privilege, 
        const bool &isMale, 
        const std::string &nickname) {
    
    HttpResult result;

    // 自助注册只能创建普通用户，管理员必须走后台/团队授权链路。
    if ((static_cast<int>(privilege) & static_cast<int>(UserPrivileges::Admin)) != 0) {
        result.setResult(ApiErrorCode::ApiError_AdminPrivilegeRequired, "自助注册不能创建管理员");
        co_return result;
    }

    // 数据库初始化
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);
    // 查重
    // 用户名一经使用不得复用：现存账号与已注销台账都要查
    if (co_await IsUserNameTaken(username)) {
        result.setResult(ApiErrorCode::ApiError_UsernameAlreadyExists);
        co_return result;
    }
    if (co_await CheckIfExist(mapperUsers, Criteria(User::Cols::_telephone_number, CompareOperator::EQ, phoneNumber))) {
        result.setResult(ApiErrorCode::ApiError_PhoneAlreadyExists);
        co_return result;
    }
    // 构建用户
    auto newUser = User();
    newUser.setName(username);
    auto [passwordHash, passwordSalt] = CreateStrPasswordHash(password);
    newUser.setPasswordHash(passwordHash);
    newUser.setPasswordSalt(passwordSalt);
    newUser.setPrivilege(int(privilege));
    newUser.setNickName(nickname.empty() ? username : nickname);
    newUser.setIsMale(isMale);
    newUser.setCreateAt(trantor::Date::now());
    newUser.setTelephoneNumber(phoneNumber);
    std::string fakeEmail = std::format("{}@fake.com", username);
    // 执行
    co_return co_await ExecuteRegistrationTransaction(newUser, password, fakeEmail);
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::RegisterWithThirdPartyByEmail(
    const std::string &username, 
    const std::string &password, 
    const std::string &email, 
    const std::string &third_platform_name, 
    const std::string &third_code, 
    const std::string &third_verifyCode, 
    const UserPrivileges &privilege, 
    const bool &isMale, 
    const std::string &nickname) 
{
    // 依赖
    auto _thirdPartyLoginService = ThirdPartyLoginService::Instance();

    HttpResult result;

    // 自助注册只能创建普通用户，管理员必须走后台/团队授权链路。
    if ((static_cast<int>(privilege) & static_cast<int>(UserPrivileges::Admin)) != 0) {
        result.setResult(ApiErrorCode::ApiError_AdminPrivilegeRequired, "自助注册不能创建管理员");
        co_return result;
    }
    
    // 2. 数据库查重
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);
    // 使用同步辅助函数
    // 用户名一经使用不得复用：现存账号与已注销台账都要查
    if (co_await IsUserNameTaken(username)) {
        result.setResult(ApiErrorCode::ApiError_UsernameAlreadyExists);
        co_return result;
    }
    if (co_await CheckIfExist(mapperUsers, Criteria(User::Cols::_email, CompareOperator::EQ, email))) {
        result.setResult(ApiErrorCode::ApiError_EmailAlreadyExists);
        co_return result;
    }
    // 3. 检查第三方平台验证码
    result = co_await _thirdPartyLoginService->VerifyLogin(third_platform_name, third_code, third_verifyCode);
    if(result.code != 0) {
        co_return result;
    }
    // 4. 检查是否已绑定
    if(result.jsondata["allready_bind"].asBool()) {
        result.setResult(ApiErrorCode::ApiError_EmailAlreadyBound);
        co_return result;
    }
    // 4. 组装对象
    auto newUser = User();
    newUser.setName(username);
    auto [passwordHash, passwordSalt] = CreateStrPasswordHash(password);
    newUser.setPasswordHash(passwordHash);
    newUser.setPasswordSalt(passwordSalt);
    newUser.setPrivilege(int(privilege));
    newUser.setNickName(nickname.empty() ? username : nickname);
    newUser.setIsMale(isMale);
    newUser.setCreateAt(trantor::Date::now());
    newUser.setEmail(email);
    // 5. 执行
    result = co_await ExecuteRegistrationTransaction(newUser, password, email);
    if(result.code != 0) {
        co_return result;
    }
    // 6. 构造第三方账号
    auto newThirdPartyInfo = UserThirdPartyInfo();
    auto [platform, loginValue] = co_await _thirdPartyLoginService->getCodeAndItsPlatform(third_code);
    newThirdPartyInfo.setUserId(newUser.getValueOfId());
    newThirdPartyInfo.setPlatformId(int(platform));
    newThirdPartyInfo.setOpenId(loginValue->openId);
    newThirdPartyInfo.setAccessToken(loginValue->accessToken);
    newThirdPartyInfo.setNickName(loginValue->nickName);
    newThirdPartyInfo.setAvatarImgUrl(loginValue->avatarImgUrl);
    // 7. 插入
    auto mapperThirdPartyInfo = drogon::orm::Mapper<UserThirdPartyInfo>(dbClientPtr);
    try{
        mapperThirdPartyInfo.insert(newThirdPartyInfo);
    }catch (const drogon::orm::UnexpectedRows &e) {
        result.setResult(ApiErrorCode::ApiError_ThirdPartyInfoCreationFailure, "插入第三方账号失败, 但账号已创建, 可之后再绑定");
        result.jsondata["userCreatedButThirdPartyNotBind"] = true;
        co_return result;
    }
    
    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::RegisterWithThirdPartyByPhone(
    const std::string &username, 
    const std::string &password, 
    const std::string &phoneNumber, 
    const std::string &third_platform_name, 
    const std::string &third_code, 
    const std::string &third_verifyCode, 
    const UserPrivileges &privilege, 
    const bool &isMale, 
    const std::string &nickname) 
{
    // 依赖
    auto _thirdPartyLoginService = ThirdPartyLoginService::Instance();

    HttpResult result;

    // 自助注册只能创建普通用户，管理员必须走后台/团队授权链路。
    if ((static_cast<int>(privilege) & static_cast<int>(UserPrivileges::Admin)) != 0) {
        result.setResult(ApiErrorCode::ApiError_AdminPrivilegeRequired, "自助注册不能创建管理员");
        co_return result;
    }
    
    // 2. 数据库查重
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);
    // 查重
    // 用户名一经使用不得复用：现存账号与已注销台账都要查
    if (co_await IsUserNameTaken(username)) {
        result.setResult(ApiErrorCode::ApiError_UsernameAlreadyExists);
        co_return result;
    }
    if (co_await CheckIfExist(mapperUsers, Criteria(User::Cols::_telephone_number, CompareOperator::EQ, phoneNumber))) {
        result.setResult(ApiErrorCode::ApiError_PhoneAlreadyExists);
        co_return result;
    }
    // 3. 检查第三方平台验证码
    result = co_await _thirdPartyLoginService->VerifyLogin(third_platform_name, third_code, third_verifyCode);
    if(result.code != 0) {
        co_return result;
    }
    // 4. 检查是否已绑定
    if(result.jsondata["allready_bind"].asBool()) {
        result.setResult(ApiErrorCode::ApiError_PlatformAlreadyBound);
        co_return result;
    }
    // 5. 组装对象
    auto newUser = User();
    newUser.setName(username);
    auto [passwordHash, passwordSalt] = CreateStrPasswordHash(password);
    newUser.setPasswordHash(passwordHash);
    newUser.setPasswordSalt(passwordSalt);
    newUser.setPrivilege(int(privilege));
    newUser.setNickName(nickname.empty() ? username : nickname);
    newUser.setIsMale(isMale);
    newUser.setCreateAt(trantor::Date::now());
    newUser.setTelephoneNumber(phoneNumber);
    std::string fakeEmail = std::format("{}@fake.com", username);

    // 5. 执行
    result = co_await ExecuteRegistrationTransaction(newUser, password, fakeEmail);
    if(result.code != 0) {
        co_return result;
    }
    // 6. 构造第三方账号
    auto newThirdPartyInfo = UserThirdPartyInfo();
    auto [platform, loginValue] = co_await _thirdPartyLoginService->getCodeAndItsPlatform(third_code);
    newThirdPartyInfo.setUserId(newUser.getValueOfId());
    newThirdPartyInfo.setPlatformId(int(platform));
    newThirdPartyInfo.setOpenId(loginValue->openId);
    newThirdPartyInfo.setAccessToken(loginValue->accessToken);
    newThirdPartyInfo.setNickName(loginValue->nickName);
    newThirdPartyInfo.setAvatarImgUrl(loginValue->avatarImgUrl);
    // 7. 插入
    auto mapperThirdPartyInfo = drogon::orm::Mapper<UserThirdPartyInfo>(dbClientPtr);
    try{
        mapperThirdPartyInfo.insert(newThirdPartyInfo);
    }catch (const drogon::orm::UnexpectedRows &e) {
        result.setResult(ApiErrorCode::ApiError_ThirdPartyInfoCreationFailure, "插入第三方账号失败, 但账号已创建, 可之后再绑定");
        result.jsondata["userCreatedButThirdPartyNotBind"] = true;
        co_return result;
    }
    
    co_return result;
}

drogon::Task<bool> AuthService::CheckTokenStatus(const int &userId, const int &status, const bool &isFlashToken) {
    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<UserFlashtoken> mapperTokens(dbClientPtr);

    bool hasException = false;
    UserFlashtoken token;
    try{
        token = mapperTokens.findByPrimaryKey(userId);
    }catch (const UnexpectedRows &e) {
        LOG_ERROR << "查询用户token失败:" <<e.what();
        hasException = true;
    }

    if(hasException)
        co_return false;

    if (isFlashToken) {
        if (token.getValueOfStatus() != status)
        co_return false;
    }
    else {
        if (token.getValueOfStatusForToken() != status)
            co_return false;
    }

    co_return true;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::LoginByPwd(const std::string &userName, const std::string &pwd)
{
    HttpResult result;

    if (userName.empty() || pwd.empty()) {
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, "缺少用户名或密码");
        co_return result;
    }

    auto dbClientPtr = drogon::app().getDbClient();

    Mapper<User> mapperUsers(dbClientPtr);

    User targetUser;
    try{
        targetUser = mapperUsers.findFutureOne(Criteria(User::Cols::_name, CompareOperator::EQ, userName)).get();
    }catch (const UnexpectedRows &e) {
        LOG_ERROR << "查询用户失败:" << e.what();
        result.setResult(ApiErrorCode::ApiError_InvalidCredentials);
        co_return result;
    }

    auto hash = targetUser.getPasswordHash();
    auto salt = targetUser.getPasswordSalt();
    if(!hash || !salt){
        result.setResult(ApiErrorCode::ApiError_PasswordNotSet);
        co_return result;
    }

    if(!VerifyPasswordHash(pwd, hash, salt)){
        result.setResult(ApiErrorCode::ApiError_InvalidCredentials);
        co_return result;
    }

    auto [token, flashToken, status] = co_await NewTokenPair(targetUser.getValueOfId());
    if (status == -1) {
        result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "更新状态失败");
        co_return result;
    }

    result.jsondata["flashToken"] = flashToken;
    result.jsondata["token"] = token;
    result.jsondata["id"] = targetUser.getValueOfId();
    result.setResult(ApiErrorCode::ApiError_Success, "登录成功");

    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::LoginByOther(const std::string &target, const std::string &targetDBColName) {
    auto _mfaService = MFAService::Instance();
    HttpResult result;

    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);

    // 查找用户
    User targetUser;
    bool userFound = false;
    try{
        targetUser = mapperUsers.findFutureOne(Criteria(targetDBColName, CompareOperator::EQ, target)).get();
        userFound = true;
    }
    // 没找到会抛出异常, 但是不立刻返回, 还需要检查验证码
    catch (UnexpectedRows& e){
        LOG_ERROR << "邮箱验证码登录查询用户时出错! 用户不存在!";
        result.setResult(ApiErrorCode::ApiError_UserNotFound, "用户不存在!");
        result.jsondata["isUserNotExist"] = true;
    }
    if (!userFound) {
        co_return result;
    }

    auto [token2, flashToken2, status2] = co_await NewTokenPair(targetUser.getValueOfId());
    if (status2 == -1) {
        result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "更新状态失败");
        co_return result;
    }

    result.jsondata["flashToken"] = flashToken2;
    result.jsondata["token"] = token2;
    result.jsondata["id"] = targetUser.getValueOfId();
    result.setResult(ApiErrorCode::ApiError_Success, "登录成功");

    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::LoginByEmail(const std::string &email) {
    co_return co_await LoginByOther(email, User::Cols::_email);
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::LoginByPhone(const std::string &phone) {
    co_return co_await LoginByOther(phone, User::Cols::_telephone_number);
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::LoginByUserId(int userId) {
    HttpResult result;
    
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);
    drogon::orm::Mapper<UserFlashtoken> mapperFlashToken(dbClientPtr);

    bool isUserExist = false;
    User targetUser;
    try {
        targetUser = mapperUsers.findByPrimaryKey(userId);
        isUserExist = true;
    } catch (const UnexpectedRows& e) {
        result.setResult(ApiErrorCode::ApiError_UserNotFound, "用户不存在");
    }
    if(!isUserExist){
        co_return result;
    }

    auto [token, flashToken, status] = co_await NewTokenPair(targetUser.getValueOfId());
    if (status == -1) {
        result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "更新状态失败");
        co_return result;
    }

    result.jsondata["flashToken"] = flashToken;
    result.jsondata["token"] = token;
    result.jsondata["id"] = targetUser.getValueOfId();
    result.setResult(ApiErrorCode::ApiError_Success, "登录成功");

    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::LoginByFlashToken(const std::string &flashToken) {
    HttpResult result;

    auto [isSuccess, userId, status, isFlashToken] = CheckTokenAndParseUserId(flashToken);
    if(isFlashToken != 1){
        result.setResult(ApiErrorCode::ApiError_FlashTokenInvalidType);
        co_return result;
    }
    if(!isSuccess || userId == -1){
        result.setResult(ApiErrorCode::ApiError_FlashTokenVerificationFailed);
        co_return result;
    }

    bool valid = co_await CheckTokenStatus(userId, status, true);
    if(!valid){
        result.setResult(ApiErrorCode::ApiError_FlashTokenExpired);
        co_return result;
    }

    auto [token, _] = co_await NewToken(userId);
    result.jsondata["token"] = token;
    result.jsondata["flashToken"] = flashToken;
    result.jsondata["id"] = userId;
    result.setResult(ApiErrorCode::ApiError_Success, "刷新成功");
    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::GetSelfInfo(int userId) {
    HttpResult result;

    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<User> mapperUser(dbClientPtr);

    User user;
    bool found = false;
    try {
        user = mapperUser.findByPrimaryKey(userId);
        found = true;
    } catch (const UnexpectedRows &e) {
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    if (!found) {
        co_return result;
    }

    result.jsondata["id"] = user.getValueOfId();
    result.jsondata["userName"] = user.getValueOfName();
    result.jsondata["userNick"] = user.getValueOfNickName();
    if(user.getTelephoneNumber()){
        result.jsondata["tel"] = user.getValueOfTelephoneNumber();
    } else {
        result.jsondata["tel"] = "";
    }
    result.jsondata["created_at"] = user.getValueOfCreateAt().toFormattedStringLocal(false);
    if(user.getIsMale()){
        result.jsondata["sex"] = user.getValueOfIsMale() ? "man" : "woman";
    } else {
        result.jsondata["sex"] = Json::nullValue;
    }

    result.jsondata["configured_third_platform_name"] = Json::Value(Json::arrayValue);
    try {
        auto pairs = user.getThird_party_platforms(dbClientPtr);
        for(const auto &p : pairs){
            const auto &platform = p.first;
            const auto &info = p.second;
            Json::Value temp(Json::objectValue);
            temp["third_platform_name"] = platform.getValueOfPlatformName();
            temp["nickName"] = info.getValueOfNickName();
            temp["headImageUrl"] = info.getValueOfAvatarImgUrl();
            result.jsondata["configured_third_platform_name"].append(temp);
        }
    } catch (...) {
    }

    std::string gitlabToken = "";
    try {
        auto gitInfo = user.getUser_gitlab_info(dbClientPtr);
        gitlabToken = gitInfo.getValueOfGitlabImpersonationToken();
    } catch (...) {
    }
    result.jsondata["gitlab_token"] = gitlabToken;

    result.jsondata["email"] = user.getValueOfEmail();

    result.setResult(ApiErrorCode::ApiError_Success, "success");
    co_return result;
}

Task<HttpResult> AuthService::ExecuteRegistrationTransaction(
    User &preparedUser, 
    const std::string &rawPassword, 
    const std::string &gitlabEmail) {
    
    auto _gitlabService = GitlabService::Instance();
    HttpResult result;

    // 1. 数据库插入本地用户
    auto dbClientPtr = drogon::app().getDbClient();
    drogon::orm::Mapper<User> mapperUsers(dbClientPtr);

    try {
        mapperUsers.insert(preparedUser);
    } catch (const drogon::orm::DrogonDbException &e) {
        LOG_ERROR << "插入用户失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_UserCreationFailure);
        co_return result;
    }

    // 2. 开通个人团队（注册者即团队管理员，余额 0，付费期由厂商后台开通）
    if (!Services::TeamService::ProvisionPersonalTeam(preparedUser.getValueOfId(),
                                                      preparedUser.getValueOfName())) {
        LOG_ERROR << "开通个人团队失败, 回滚先前插入的用户数据";
        try {
            mapperUsers.deleteOne(preparedUser);
        } catch (...) {
            LOG_ERROR << "回滚时删除先前插入的用户数据失败";
        }
        result.setResult(ApiErrorCode::ApiError_UserCreationFailure);
        co_return result;
    }

    // 3. 联动 GitLab（建号 + 入项目 + 创建令牌）；失败仅记录到 gitlab_sync_task，不阻塞注册
    auto syncRes = co_await _gitlabService->provisionUserForRegistration(
        preparedUser.getValueOfId(),
        preparedUser.getValueOfName(),
        rawPassword,
        gitlabEmail);
    if (!syncRes.synced) {
        LOG_WARN << "用户注册成功但 GitLab 同步未完成(userId=" << preparedUser.getValueOfId()
                 << ", failedStep=" << syncRes.failedStep << "): " << syncRes.error;
    }

    // 成功
    result.setResult(ApiErrorCode::ApiError_Success, "创建用户成功");
    result.jsondata["userId"] = preparedUser.getValueOfId();
    result.jsondata["gitlabSynced"] = syncRes.synced;
    co_return result;
}

Task<bool> AuthService::CheckIfExist(drogon::orm::Mapper<User> &mapper, const drogon::orm::Criteria &criteria) {
    bool found = false;
    try {
        // 阻塞式调用
        mapper.findOne(criteria);
        found = true;
    } catch (...) {
        found = false;
    }
    co_return found;
}

Task<bool> AuthService::IsUserNameTaken(const std::string &userName, int excludeUserId) {
    if (userName.empty()) {
        co_return false;
    }

    auto dbClientPtr = drogon::app().getDbClient();
    if (!dbClientPtr) {
        co_return false;
    }

    // 1. 现存账号。改名时排除自己，否则「不改用户名只改昵称」会被自己挡住。
    try {
        auto rows = dbClientPtr->execSqlSync(
            "select 1 from \"user\" where name = $1 and ($2::int = 0 or id <> $2::int) limit 1",
            userName, excludeUserId);
        if (!rows.empty()) {
            co_return true;
        }
    } catch (const drogon::orm::DrogonDbException &e) {
        LOG_ERROR << "IsUserNameTaken 查询 user 失败 name=" << userName << ": " << e.base().what();
        // 查不动时按「已占用」处理：宁可让用户换个名字，也不能放行重名。
        co_return true;
    }

    // 2. 已注销账号的台账。用户名一经使用不再释放，这里命中即视为占用。
    try {
        auto rows = dbClientPtr->execSqlSync(
            "select 1 from user_deleted where name = $1 limit 1", userName);
        co_return !rows.empty();
    } catch (const drogon::orm::DrogonDbException &e) {
        LOG_ERROR << "IsUserNameTaken 查询 user_deleted 失败 name=" << userName << ": " << e.base().what();
        co_return true;
    }
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::UpdateNickname(
    int userId,
    const std::string &nickname)
{
    UEAdminAPI::utils::HttpResult result;
    if (userId <= 0)
    {
        result.setResult(ApiErrorCode::ApiError_AuthenticationFailed, "未登录");
        co_return result;
    }
    if (nickname.empty() || nickname.size() > 64)
    {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "昵称长度需在 1-64 字符之间");
        co_return result;
    }
    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<User> mapperUser(dbClientPtr);
    User user;
    try
    {
        user = mapperUser.findByPrimaryKey(userId);
    }
    catch (const UnexpectedRows &)
    {
        result.setResult(ApiErrorCode::ApiError_UserNotFound);
        co_return result;
    }
    user.setNickName(nickname);
    try
    {
        if (mapperUser.update(user) != 1)
        {
            result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "更新失败");
            co_return result;
        }
    }
    catch (...)
    {
        result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "更新失败");
        co_return result;
    }
    result.jsondata["nickname"] = nickname;
    result.setResult(ApiErrorCode::ApiError_Success, "昵称已更新");
    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::UpdateUserInfo(
    int userId,
    const UEAdminAPI::PostParamMap &pm)
{
    auto _mfaService = MFAService::Instance();
    UEAdminAPI::utils::HttpResult result;

    bool isModified = false;
    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<User> mapperUser(dbClientPtr);
    Mapper<UserFlashtoken> mapperUserFlashtoken(dbClientPtr);
    User user;
    
    // 2. 获取当前用户信息
    bool isError = false;
    try {
        user = mapperUser.findByPrimaryKey(userId);
    } catch (const UnexpectedRows &) {
        result.setResult(ApiErrorCode::ApiError_UserNotFound);
        isError = true;
    }
    if (isError) {
        co_return result;
    }

    // 4. 处理邮箱或电话修改/解绑
    bool unbindEmail = pm.hasParam("unbindEmail") && pm.getParam("unbindEmail") == "true";
    bool unbindPhone = pm.hasParam("unbindPhone") && pm.getParam("unbindPhone") == "true";

    if (pm.hasParam("email") && pm.hasParam("tel")) {
        // 不允许同时修改邮箱和电话
        isModified = true;
        result.setResult(ApiErrorCode::ApiError_ConcurrentModificationError);
        co_return result;
    }

    if (unbindEmail) {
        isModified = true;
        // 解绑邮箱需要验证码
        auto [mfaOk, mfaErr] = co_await _mfaService->VerifyTheCode(user.getValueOfEmail(), pm.getParam("newMfaCode"), eMFAType::Unbind);
        if (!mfaOk) {
            result.setResult(ApiErrorCode::ApiError_InvalidVerifyCode, mfaErr.empty() ? std::string("解绑邮箱验证码错误") : mfaErr);
            co_return result;
        }
        user.setEmailToNull();
    } else if (pm.hasParam("email")) {
        isModified = true;
        // 验证新邮箱验证码
        auto [mfaOk, mfaErr] = co_await _mfaService->VerifyTheCode(pm.getParam("email"), pm.getParam("newMfaCode"), eMFAType::EmailBind);
        if (!mfaOk) {
            result.setResult(ApiErrorCode::ApiError_InvalidVerifyCode, mfaErr.empty() ? std::string("新邮箱验证码错误") : mfaErr);
            co_return result;
        }
        const auto newEmail = pm.getParam("email");
        try {
            // 检查邮箱唯一性 (排除自己)
            mapperUser.findOne(Criteria(User::Cols::_email, CompareOperator::EQ, newEmail) &&
                               Criteria(User::Cols::_id, CompareOperator::NE, userId));
            result.setResult(ApiErrorCode::ApiError_EmailAlreadyExists);
            co_return result;
        } catch (...) {}
        user.setEmail(newEmail);
    }

    if (unbindPhone) {
        isModified = true;
        // 解绑电话需要验证码
        auto [mfaOk, mfaErr] = co_await _mfaService->VerifyTheCode(user.getValueOfTelephoneNumber(), pm.getParam("newMfaCode"), eMFAType::Unbind);
        if (!mfaOk) {
            result.setResult(ApiErrorCode::ApiError_InvalidVerifyCode, mfaErr.empty() ? std::string("解绑电话验证码错误") : mfaErr);
            co_return result;
        }
        user.setTelephoneNumberToNull();
    } else if (pm.hasParam("tel")) {
        isModified = true;
        // 验证新电话验证码
        auto [mfaOk, mfaErr] = co_await _mfaService->VerifyTheCode(pm.getParam("tel"), pm.getParam("newMfaCode"), eMFAType::PhoneChange);
        if (!mfaOk) {
            result.setResult(ApiErrorCode::ApiError_InvalidVerifyCode, mfaErr.empty() ? std::string("新电话验证码错误") : mfaErr);
            co_return result;
        }
        const auto newTel = pm.getParam("tel");
        try {
            // 检查电话唯一性 (排除自己)
            mapperUser.findOne(Criteria(User::Cols::_telephone_number, CompareOperator::EQ, newTel) &&
                               Criteria(User::Cols::_id, CompareOperator::NE, userId));
            result.setResult(ApiErrorCode::ApiError_PhoneAlreadyExists);
            co_return result;
        } catch (...) {}
        user.setTelephoneNumber(newTel);
    }

    // 5. 处理用户名修改
    if (pm.hasParam("username")) {
        isModified = true;
        const auto newName = pm.getParam("username");
        if (!DataFormatUtil::checkUserName(newName)) {
            result.setResult(ApiErrorCode::ApiError_InvalidUsernameFormat);
            co_return result;
        }
        // 用户名一经使用不得复用（含已注销台账），排除自己
        if (co_await IsUserNameTaken(newName, userId)) {
            result.setResult(ApiErrorCode::ApiError_UsernameAlreadyExists);
            co_return result;
        }
        user.setName(newName);
    }

    // 6. 处理昵称修改
    if (pm.hasParam("nickname")) {
        isModified = true;
        user.setNickName(pm.getParam("nickname"));
    }

    // 7. 处理性别修改
    if (pm.hasParam("isMale")) {
        isModified = true;
        const auto v = pm.getParam("isMale");
        bool male = (DataFormatUtil::toLowerCase(v) == std::string("true"));
        user.setIsMale(male);
    }

    // 8. 处理密码修改
    if (pm.hasParam("user_password")) {
        isModified = true;
        auto [hash, salt] = CreateStrPasswordHash(pm.getParam("user_password"));
        user.setPasswordHash(hash);
        user.setPasswordSalt(salt);
        // 密码更改后, 使当前所有登录 Token 失效
        try{
            auto tokenRow = mapperUserFlashtoken.findOne(Criteria(UserFlashtoken::Cols::_user_id, CompareOperator::EQ, userId));
            tokenRow.setStatus(-1);
            tokenRow.setStatusForToken(-1);
            mapperUserFlashtoken.update(tokenRow);
        }catch(const UnexpectedRows &){
            result.setResult(ApiErrorCode::ApiError_InternalError);
            co_return result;
        }
    }

    // 9. 检查是否有修改项
    if (!isModified) {
        result.setResult(ApiErrorCode::ApiError_InvalidOperation, "没有修改项");
        co_return result;
    }

    // 10. 执行数据库更新
    auto ret = mapperUser.update(user);
    if (ret != 1) {
        result.setResult(ApiErrorCode::ApiError_UserUpdateFailed, "更新失败");
        co_return result;
    }

    result.setResult(ApiErrorCode::ApiError_Success, "更新成功");
    co_return result;
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::DeleteUser(
    int userId,
    const std::string &target,
    const std::string &mfaCode) {
    auto _mfaService = MFAService::Instance();
    UEAdminAPI::utils::HttpResult result;

    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<User> mapperUser(dbClientPtr);
    User user;
    try {
        user = mapperUser.findByPrimaryKey(userId);
    } catch (...) {
        result.setResult(ApiErrorCode::ApiError_UserNotFound);
    }
    if(result.code != ApiErrorCode::ApiError_Success){
        co_return result;
    }

    // 检查是否绑定了邮箱或手机号
    bool hasEmail = user.getEmail() && !user.getValueOfEmail().empty();
    bool hasPhone = user.getTelephoneNumber() && !user.getValueOfTelephoneNumber().empty();

    if (!hasEmail && !hasPhone) {
        // 未绑定邮箱或手机号，直接删除
        co_return co_await DeleteUserForce(userId);
    }

    std::vector<std::string> missing;
    if (target.empty()) missing.push_back("target");
    if (mfaCode.empty()) missing.push_back("mfaCode");
    if (!missing.empty()) {
        std::string msg = "缺少必填项: " + std::accumulate(missing.begin(), missing.end(), std::string(), [](const std::string& a, const std::string& b){ return a.empty() ? b : a + ", " + b; });
        result.setResult(ApiErrorCode::ApiError_MissingRequiredArgs, msg);
        co_return result;
    }

    auto chType2 = MFAChannelBase::DetermineChannelType(target);
    if (chType2 == eChannelType::Email) {
        if (!user.getEmail() || user.getValueOfEmail() != target) {
            result.setResult(ApiErrorCode::ApiError_TargetNotBoundToUser, "目标未绑定到当前用户");
            co_return result;
        }
    } else if (chType2 == eChannelType::SMS) {
        auto [cc, pn] = CodePairBase::SMSCodePair::ParsePhoneNumber(target);
        if (!user.getTelephoneNumber() || user.getValueOfTelephoneNumber() != pn) {
            result.setResult(ApiErrorCode::ApiError_TargetNotBoundToUser, "目标未绑定到当前用户");
            co_return result;
        }
    } else {
        result.setResult(ApiErrorCode::ApiError_UnknownChannelType, "无法判断渠道类型");
        co_return result;
    }

    auto [mfaOk, mfaErr] = co_await _mfaService->VerifyTheCode(target, mfaCode, eMFAType::DeleteUser);
    if (!mfaOk) {
        result.setResult(ApiErrorCode::ApiError_InvalidVerifyCode, mfaErr.empty() ? std::string("验证码错误") : mfaErr);
        co_return result;
    }

    co_return co_await DeleteUserForce(userId);
}

drogon::Task<UEAdminAPI::utils::HttpResult> AuthService::DeleteUserForce(int userId) {
    auto _gitlabService = UEAdminAPI::GitlabService::Instance();
    UEAdminAPI::utils::HttpResult result;
    auto dbClientPtr = drogon::app().getDbClient();
    
    Mapper<UserThirdPartyInfo> mapperThird(dbClientPtr);
    Mapper<UserGitlabInfo> mapperGit(dbClientPtr);
    Mapper<UserFlashtoken> mapperToken(dbClientPtr);
    Mapper<User> mapperUser(dbClientPtr);

    // 同步删除 GitLab 用户
    try {
        auto gitInfo = mapperGit.findOne(Criteria(UserGitlabInfo::Cols::_user_id, CompareOperator::EQ, userId));
        auto gitlabId = gitInfo.getValueOfGitId();
        if (gitlabId > 0) {
            // 先尝试删除模拟令牌（若存在）
            if (gitInfo.getGitlabImpersonationTokenId()) {
                (void)_gitlabService->deleteImpersonationToken(static_cast<uint32_t>(gitlabId), static_cast<uint32_t>(gitInfo.getValueOfGitlabImpersonationTokenId()));
            }
            if (!_gitlabService->deleteUser(static_cast<uint32_t>(gitlabId))) {
                result.setResult(ApiErrorCode::ApiError_GitLabAccountDeletionFailure);
                co_return result;
            }
        }
        // 远端删除成功后，删除本地 GitLab 关联信息
        try {
            mapperGit.deleteOne(gitInfo);
        } catch (...) {}
    } catch (...) {
        // 未绑定 GitLab 或查询失败，忽略远端删除
    }

    try {
        mapperThird.deleteBy(Criteria(UserThirdPartyInfo::Cols::_user_id, CompareOperator::EQ, userId));
    } catch (...) {
    }
    try {
        mapperToken.deleteBy(Criteria(UserFlashtoken::Cols::_user_id, CompareOperator::EQ, userId));
    } catch (...) {
    }

    // 注销前先解开「用户 → 团队」这组关联。
    // 注册时会自动开个人团队（ProvisionPersonalTeam 写 team / team_member / user_balance），
    // 这三张表对 user 的外键都是 NO ACTION，不清掉就会把 delete from "user" 挡回去，
    // 表现为注销返回 -310 删除失败。财务凭证（payment_order / invoice_request /
    // payment_refund / balance_txn）不在这里清：那是账目，删了就对不上账，
    // 有交易记录的账号应当拒绝注销而不是悄悄抹掉流水。
    {
        // 有财务流水的账号不允许注销，避免把账目挂空。
        // review_by 也算：审核过退款的人一旦删掉，退款单上「谁审的」就断了。
        bool hasBilling = false;
        try {
            auto rows = dbClientPtr->execSqlSync(
                "select 1 from payment_order where user_id = $1 "
                "union all select 1 from invoice_request where user_id = $1 "
                "union all select 1 from payment_refund where user_id = $1 or review_by = $1 "
                "union all select 1 from balance_txn where user_id = $1 limit 1",
                userId);
            hasBilling = !rows.empty();
        } catch (const drogon::orm::DrogonDbException &e) {
            LOG_ERROR << "注销前检查财务流水失败 userId=" << userId << ": " << e.base().what();
            result.setResult(ApiErrorCode::ApiError_UserDeletionFailure, "检查账号账目失败，请稍后重试");
            co_return result;
        }
        if (hasBilling) {
            result.setResult(ApiErrorCode::ApiError_UserDeletionFailure,
                             "该账号存在订单、发票或退款记录，不能直接注销");
            co_return result;
        }

        try {
            // 先把所有校验跑完：命中任何一条就直接返回，不留任何半截删除。
            // 自己是所有者的团队：个人团队整条拆掉（含成员、订阅、功能授权、增值包）；
            // 非个人团队不能删（别人的团队还在用），转交所有者也不该由注销流程决定，
            // 这种情况直接拒绝，让人先在团队里处理完再来注销。
            auto ownedTeams = dbClientPtr->execSqlSync(
                "select id, is_personal from team where owner_user_id = $1", userId);

            std::vector<int> personalTeamIds;
            for (const auto &row : ownedTeams) {
                const int teamId = row["id"].as<int>();
                if (!row["is_personal"].as<bool>()) {
                    result.setResult(ApiErrorCode::ApiError_UserDeletionFailure,
                                     "该账号是团队所有者，请先转让团队或解散团队后再注销");
                    co_return result;
                }
                // 团队上的订单/发票同样属于账目，前面按 user_id 查过一遍，
                // 这里再按 team_id 兜一次，避免别人代付的单子被顺手删掉。
                auto teamBilling = dbClientPtr->execSqlSync(
                    "select 1 from payment_order where team_id = $1 "
                    "union all select 1 from invoice_request where team_id = $1 limit 1", teamId);
                if (!teamBilling.empty()) {
                    result.setResult(ApiErrorCode::ApiError_UserDeletionFailure,
                                     "该账号的个人团队存在订单或发票记录，不能直接注销");
                    co_return result;
                }
                personalTeamIds.push_back(teamId);
            }

            // 删除按「子表 → 主表」顺序执行；校验已在上面全部做完，
            // 这里不会再中途返回，因此不需要事务包裹。
            // （不用 drogon::orm::Transaction：它的 SQL 排在事件循环上，
            //  而本函数跑在同一个循环里，execSqlSync 会等自己，直接死锁。）
            for (const int teamId : personalTeamIds) {
                dbClientPtr->execSqlSync(
                    "delete from team_member_role where team_member_id in "
                    "(select id from team_member where team_id = $1)", teamId);
                dbClientPtr->execSqlSync("delete from team_member where team_id = $1", teamId);
                dbClientPtr->execSqlSync("delete from team_subscription where team_id = $1", teamId);
                dbClientPtr->execSqlSync("delete from team_feature_auth where team_id = $1", teamId);
                dbClientPtr->execSqlSync("delete from team_addon where team_id = $1", teamId);
                dbClientPtr->execSqlSync("delete from team_ai_provider where team_id = $1", teamId);
                dbClientPtr->execSqlSync("delete from team where id = $1", teamId);
            }

            // 残留的成员关系（被别人的团队邀请过）
            dbClientPtr->execSqlSync(
                "delete from team_member_role where team_member_id in "
                "(select id from team_member where user_id = $1)", userId);
            dbClientPtr->execSqlSync("delete from team_member where user_id = $1", userId);
            dbClientPtr->execSqlSync("delete from user_balance where user_id = $1", userId);
            dbClientPtr->execSqlSync("delete from user_feature_auth where user_id = $1", userId);
            dbClientPtr->execSqlSync("delete from user_system_role where user_id = $1", userId);
        } catch (const drogon::orm::DrogonDbException &e) {
            LOG_ERROR << "注销前清理团队/权限关联失败 userId=" << userId << ": " << e.base().what();
            result.setResult(ApiErrorCode::ApiError_UserDeletionFailure);
            co_return result;
        }
    }

    bool deleted = false;
    try {
        auto user = mapperUser.findByPrimaryKey(userId);
        
        // 备份数据到 user_deleted 表
        Mapper<UserDeleted> mapperUserDeleted(dbClientPtr);
        UserDeleted deletedUser;
        deletedUser.setId(user.getValueOfId());
        deletedUser.setName(user.getValueOfName());
        if (user.getPasswordSalt()) deletedUser.setPasswordSalt(user.getValueOfPasswordSalt());
        if (user.getPasswordHash()) deletedUser.setPasswordHash(user.getValueOfPasswordHash());
        if (user.getPrivilege()) deletedUser.setPrivilege(user.getValueOfPrivilege());
        if (user.getNickName()) deletedUser.setNickname(user.getValueOfNickName());
        if (user.getTelephoneNumber()) deletedUser.setTelephoneNumber(user.getValueOfTelephoneNumber());
        if (user.getEmail()) deletedUser.setEmail(user.getValueOfEmail());
        if (user.getIsMale()) deletedUser.setIsMale(user.getValueOfIsMale());
        if (user.getCreateAt()) deletedUser.setCreateAt(user.getValueOfCreateAt());
        deletedUser.setDeleteAt(trantor::Date::now());
        
        try {
            mapperUserDeleted.insert(deletedUser);
        } catch (const drogon::orm::DrogonDbException& e) {
            LOG_ERROR << "备份删除用户到 user_deleted 表失败: " << e.base().what();
        }

        mapperUser.deleteOne(user);
        deleted = true;
    } catch (...) {
        deleted = false;
    }

    if (!deleted) {
        result.setResult(ApiErrorCode::ApiError_UserDeletionFailure);
        co_return result;
    }

    result.setResult(ApiErrorCode::ApiError_Success, "删除成功");
    co_return result;
}

drogon::Task<std::tuple<bool, std::string>> AuthService::VerifyUserTargetMFA(
    const std::string &target,
    const std::string &mfaCode,
    int userId,
    eMFAType type) 
{
    auto dbClientPtr = drogon::app().getDbClient();
    Mapper<User> mapperUser(dbClientPtr);
    User user;
    bool isUserFound = true;
    try {
        user = mapperUser.findByPrimaryKey(userId);
    } catch (const UnexpectedRows &) {
        isUserFound = false;
    }
    
    if (!isUserFound) {
        co_return std::make_tuple(false, std::string("用户不存在"));
    }

    co_return co_await VerifyUserTargetMFA(target, mfaCode, user, type);
}

drogon::Task<std::tuple<bool, std::string>> AuthService::VerifyUserTargetMFA(const std::string &target, const std::string &mfaCode, const drogon_model::UEAdminAPI::User &user, eMFAType type) {
    auto _mfaService = MFAService::Instance();

    std::vector<std::string> missing;
    if (target.empty()) missing.push_back("target");
    if (mfaCode.empty()) missing.push_back("mfaCode");
    if (user.getValueOfId() <= 0) missing.push_back("user");

    if (!missing.empty()) {
        std::string msg = "缺少必要参数: " + std::accumulate(missing.begin(), missing.end(), std::string(), [](const std::string& a, const std::string& b){ return a.empty() ? b : a + ", " + b; });
        co_return std::make_tuple(false, msg);
    }

    auto chType = MFAChannelBase::DetermineChannelType(target);
    if (chType == eChannelType::Email) {
        if (!user.getEmail() || user.getValueOfEmail() != target) {
            co_return std::make_tuple(false, std::string("目标未绑定到当前用户"));
        }
    } else if (chType == eChannelType::SMS) {
        auto [cc, pn] = CodePairBase::SMSCodePair::ParsePhoneNumber(target);
        if (!user.getTelephoneNumber() || user.getValueOfTelephoneNumber() != pn) {
            co_return std::make_tuple(false, std::string("目标未绑定到当前用户"));
        }
    } else {
        co_return std::make_tuple(false, std::string("无法判断渠道类型"));
    }

    auto [ok, msg] = co_await _mfaService->VerifyTheCode(target, mfaCode, type);
    if (!ok) {
        co_return std::make_tuple(false, msg.empty() ? std::string("验证码错误") : msg);
    }

    co_return std::make_tuple(true, std::string());
}

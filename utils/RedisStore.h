#pragma once

#include <cstdint>
#include <json/json.h>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "utils/SingletonWithInit.h"

namespace UEAdminAPI {
namespace utils {

/**
 * @brief 轻量级跨平台 RESP2 Redis 客户端（零外部依赖）
 *
 * 用于多实例/蓝绿发布时外置存储验证码、ActionToken、设备登录会话与第三方登录态。
 * 默认从 config.yaml 的 custom_config.Redis 读取配置，并允许 UE_REDIS_* 环境变量覆盖。
 */
class RedisStore : public SingletonWithInit<RedisStore> {
public:
    explicit RedisStore(const Json::Value &config);
    ~RedisStore() override;

    bool IsEnabled() const { return _enabled; }
    const std::string &KeyPrefix() const { return _keyPrefix; }

    bool Ping();
    std::optional<std::string> Get(const std::string &key);
    bool SetEx(const std::string &key, const std::string &value, int ttlSec);
    bool SetNxEx(const std::string &key, const std::string &value, int ttlSec);
    std::optional<std::string> GetDel(const std::string &key);
    bool Del(const std::string &key);
    std::optional<int64_t> Ttl(const std::string &key);

    /**
     * @brief 执行 Lua 脚本并期望返回字符串（nil 时返回 std::nullopt）
     * @param keys 未加前缀的业务键列表，内部会自动拼接 KeyPrefix()
     * @param args 传递给 Lua ARGV 的参数列表
     */
    std::optional<std::string> EvalString(const std::string &script,
                                          const std::vector<std::string> &keys,
                                          const std::vector<std::string> &args);

    /**
     * @brief 供服务层判断是否为“Redis 未启用”与“Redis 命令失败”做区分
     */
    std::string PrefixedKey(const std::string &key) const;

private:
#ifdef _WIN32
    using SocketHandle = uintptr_t;
    static constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(~uintptr_t(0));
#else
    using SocketHandle = int;
    static constexpr SocketHandle kInvalidSocket = -1;
#endif

    struct RespValue {
        enum class Type { Nil, SimpleString, Error, Integer, BulkString, Array };
        Type type = Type::Nil;
        std::string str;
        int64_t integer = 0;
        std::vector<RespValue> array;
    };

    bool Execute(const std::vector<std::string> &args, RespValue &outResp);
    bool ExecuteOnce(SocketHandle sock, const std::vector<std::string> &args,
                     RespValue &outResp, bool &transportError);
    SocketHandle AcquireConnection(bool &reusedFromPool);
    void ReleaseConnection(SocketHandle sock, bool healthy);
    SocketHandle OpenAndAuthConnection();
    void CloseSocket(SocketHandle sock);

    bool _enabled = false;
    std::string _host = "127.0.0.1";
    int _port = 6379;
    std::string _username;
    std::string _password;
    int _db = 0;
    std::string _keyPrefix = "ueadmin:";
    int _timeoutMs = 2000;
    size_t _poolSize = 8;

    std::mutex _poolMutex;
    std::vector<SocketHandle> _idlePool;
};

} // namespace utils
} // namespace UEAdminAPI

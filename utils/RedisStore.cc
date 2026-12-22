#include "utils/RedisStore.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <trantor/utils/Logger.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace UEAdminAPI {
namespace utils {

namespace {

bool ParseBoolEnv(const char *val, bool fallback) {
    if (!val || !*val) return fallback;
    std::string s(val);
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (s == "1" || s == "true" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "no" || s == "off") return false;
    return fallback;
}

std::string EncodeRespCommand(const std::vector<std::string> &args) {
    std::string out;
    out.reserve(64);
    out += '*';
    out += std::to_string(args.size());
    out += "\r\n";
    for (const auto &arg : args) {
        out += '$';
        out += std::to_string(arg.size());
        out += "\r\n";
        out.append(arg);
        out += "\r\n";
    }
    return out;
}

class SocketReader {
public:
#ifdef _WIN32
    using SockType = SOCKET;
#else
    using SockType = int;
#endif
    explicit SocketReader(SockType sock) : _sock(sock) {}

    bool ReadLine(std::string &line) {
        line.clear();
        while (true) {
            auto crlf = _buf.find("\r\n", _pos);
            if (crlf != std::string::npos) {
                line.assign(_buf, _pos, crlf - _pos);
                _pos = crlf + 2;
                Compact();
                return true;
            }
            if (!Fill()) {
                return false;
            }
        }
    }

    bool ReadExact(size_t n, std::string &data) {
        while (_buf.size() - _pos < n + 2) {
            if (!Fill()) {
                return false;
            }
        }
        data.assign(_buf, _pos, n);
        if (_buf[_pos + n] != '\r' || _buf[_pos + n + 1] != '\n') {
            return false;
        }
        _pos += n + 2;
        Compact();
        return true;
    }

private:
    bool Fill() {
        char tmp[4096];
#ifdef _WIN32
        int r = ::recv(_sock, tmp, sizeof(tmp), 0);
        if (r <= 0) return false;
#else
        ssize_t r = 0;
        do {
            r = ::recv(_sock, tmp, sizeof(tmp), 0);
        } while (r < 0 && errno == EINTR);
        if (r <= 0) return false;
#endif
        _buf.append(tmp, static_cast<size_t>(r));
        return true;
    }

    void Compact() {
        if (_pos > 4096 && _pos * 2 >= _buf.size()) {
            _buf.erase(0, _pos);
            _pos = 0;
        }
    }

    SockType _sock;
    std::string _buf;
    size_t _pos = 0;
};

bool ParseRespValue(SocketReader &reader,
                    std::string &prefixOut,
                    int64_t &intOut,
                    int &typeOut,
                    std::vector<std::pair<int, std::string>> *arrFlat,
                    int depth = 0) {
    (void)arrFlat;
    if (depth > 8) return false;
    std::string line;
    if (!reader.ReadLine(line) || line.empty()) {
        return false;
    }
    const char tag = line[0];
    const std::string body = line.substr(1);
    switch (tag) {
        case '+':
            typeOut = 1;
            prefixOut = body;
            return true;
        case '-':
            typeOut = 2;
            prefixOut = body;
            return true;
        case ':':
            typeOut = 3;
            try {
                intOut = std::stoll(body);
            } catch (...) {
                return false;
            }
            return true;
        case '$': {
            int64_t len = -1;
            try {
                len = std::stoll(body);
            } catch (...) {
                return false;
            }
            if (len < 0) {
                typeOut = 0; // Nil
                prefixOut.clear();
                return true;
            }
            if (len > 16 * 1024 * 1024) {
                return false;
            }
            typeOut = 4;
            return reader.ReadExact(static_cast<size_t>(len), prefixOut);
        }
        default:
            return false;
    }
}

#ifdef _WIN32
struct WsaInitGuard {
    WsaInitGuard() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }
};
#endif

} // namespace

RedisStore::RedisStore(const Json::Value &config) {
#ifdef _WIN32
    static WsaInitGuard wsaGuard;
#endif
    if (config.isObject() && config.isMember("Redis") && config["Redis"].isObject()) {
        const auto &rc = config["Redis"];
        if (rc.isMember("Enable") && rc["Enable"].isBool()) _enabled = rc["Enable"].asBool();
        if (rc.isMember("Host") && rc["Host"].isString() && !rc["Host"].asString().empty())
            _host = rc["Host"].asString();
        if (rc.isMember("Port") && rc["Port"].isInt()) _port = rc["Port"].asInt();
        if (rc.isMember("Username") && rc["Username"].isString())
            _username = rc["Username"].asString();
        if (rc.isMember("Password") && rc["Password"].isString())
            _password = rc["Password"].asString();
        if (rc.isMember("Db") && rc["Db"].isInt()) _db = rc["Db"].asInt();
        if (rc.isMember("KeyPrefix") && rc["KeyPrefix"].isString() && !rc["KeyPrefix"].asString().empty())
            _keyPrefix = rc["KeyPrefix"].asString();
        if (rc.isMember("TimeoutMs") && rc["TimeoutMs"].isInt())
            _timeoutMs = rc["TimeoutMs"].asInt();
        if (rc.isMember("PoolSize") && rc["PoolSize"].isInt() && rc["PoolSize"].asInt() > 0)
            _poolSize = static_cast<size_t>(rc["PoolSize"].asInt());
    }

    if (const char *envEn = std::getenv("UE_REDIS_ENABLE")) {
        _enabled = ParseBoolEnv(envEn, _enabled);
    }
    if (const char *envHost = std::getenv("UE_REDIS_HOST"); envHost && *envHost) {
        _host = envHost;
    }
    if (const char *envPort = std::getenv("UE_REDIS_PORT"); envPort && *envPort) {
        try {
            int p = std::stoi(envPort);
            if (p > 0 && p <= 65535) _port = p;
        } catch (...) {}
    }
    if (const char *envUser = std::getenv("UE_REDIS_USERNAME"); envUser && *envUser) {
        _username = envUser;
    }
    if (const char *envPass = std::getenv("UE_REDIS_PASSWORD"); envPass && *envPass) {
        _password = envPass;
    }
    if (const char *envDb = std::getenv("UE_REDIS_DB"); envDb && *envDb) {
        try {
            int d = std::stoi(envDb);
            if (d >= 0) _db = d;
        } catch (...) {}
    }
    if (const char *envPrefix = std::getenv("UE_REDIS_PREFIX"); envPrefix && *envPrefix) {
        _keyPrefix = envPrefix;
    }
    if (const char *envTimeout = std::getenv("UE_REDIS_TIMEOUT_MS"); envTimeout && *envTimeout) {
        try {
            int t = std::stoi(envTimeout);
            if (t >= 100) _timeoutMs = t;
        } catch (...) {}
    }

    _timeoutMs = std::clamp(_timeoutMs, 100, 30000);
    _poolSize = std::clamp<size_t>(_poolSize, 1, 32);

    if (_enabled) {
        if (Ping()) {
            LOG_INFO << "RedisStore 已启用并连接成功: " << _host << ":" << _port
                     << " db=" << _db << " prefix=" << _keyPrefix;
        } else {
            LOG_WARN << "RedisStore 已启用但初始 PING 失败: " << _host << ":" << _port
                     << " db=" << _db << "（将在后续请求自动重连）";
        }
    } else {
        LOG_INFO << "RedisStore 未启用，MFA/ActionToken/DeviceLogin/ThirdParty 使用进程内存储";
    }
}

RedisStore::~RedisStore() {
    std::lock_guard<std::mutex> lock(_poolMutex);
    for (auto sock : _idlePool) {
        CloseSocket(sock);
    }
    _idlePool.clear();
}

std::string RedisStore::PrefixedKey(const std::string &key) const {
    return _keyPrefix + key;
}

void RedisStore::CloseSocket(SocketHandle sock) {
    if (sock == kInvalidSocket) return;
#ifdef _WIN32
    ::closesocket(static_cast<SOCKET>(sock));
#else
    ::close(sock);
#endif
}

RedisStore::SocketHandle RedisStore::OpenAndAuthConnection() {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = nullptr;
    const std::string portStr = std::to_string(_port);
    if (::getaddrinfo(_host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return kInvalidSocket;
    }

    SocketHandle sock = kInvalidSocket;
    for (struct addrinfo *p = res; p != nullptr; p = p->ai_next) {
#ifdef _WIN32
        SOCKET s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        DWORD tv = static_cast<DWORD>(_timeoutMs);
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&tv), sizeof(tv));
        ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&tv), sizeof(tv));
        int one = 1;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&one), sizeof(one));
        if (::connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
            sock = static_cast<SocketHandle>(s);
            break;
        }
        ::closesocket(s);
#else
        int s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s < 0) continue;
        struct timeval tv {};
        tv.tv_sec = _timeoutMs / 1000;
        tv.tv_usec = (_timeoutMs % 1000) * 1000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int one = 1;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (::connect(s, p->ai_addr, p->ai_addrlen) == 0) {
            sock = s;
            break;
        }
        ::close(s);
#endif
    }
    ::freeaddrinfo(res);
    if (sock == kInvalidSocket) {
        return kInvalidSocket;
    }

    RespValue resp;
    bool ioErr = false;
    if (!_password.empty()) {
        std::vector<std::string> authCmd = _username.empty()
            ? std::vector<std::string>{"AUTH", _password}
            : std::vector<std::string>{"AUTH", _username, _password};
        if (!ExecuteOnce(sock, authCmd, resp, ioErr) || resp.type == RespValue::Type::Error) {
            LOG_ERROR << "Redis AUTH 失败: " << (ioErr ? "网络错误" : resp.str);
            CloseSocket(sock);
            return kInvalidSocket;
        }
    }
    if (_db != 0) {
        if (!ExecuteOnce(sock, {"SELECT", std::to_string(_db)}, resp, ioErr) ||
            resp.type == RespValue::Type::Error) {
            LOG_ERROR << "Redis SELECT db=" << _db << " 失败: " << (ioErr ? "网络错误" : resp.str);
            CloseSocket(sock);
            return kInvalidSocket;
        }
    }
    return sock;
}

RedisStore::SocketHandle RedisStore::AcquireConnection(bool &reusedFromPool) {
    reusedFromPool = false;
    {
        std::lock_guard<std::mutex> lock(_poolMutex);
        if (!_idlePool.empty()) {
            SocketHandle sock = _idlePool.back();
            _idlePool.pop_back();
            reusedFromPool = true;
            return sock;
        }
    }
    return OpenAndAuthConnection();
}

void RedisStore::ReleaseConnection(SocketHandle sock, bool healthy) {
    if (sock == kInvalidSocket) return;
    if (healthy) {
        std::lock_guard<std::mutex> lock(_poolMutex);
        if (_idlePool.size() < _poolSize) {
            _idlePool.push_back(sock);
            return;
        }
    }
    CloseSocket(sock);
}

bool RedisStore::ExecuteOnce(SocketHandle sock, const std::vector<std::string> &args,
                             RespValue &outResp, bool &transportError) {
    transportError = false;
    const std::string wire = EncodeRespCommand(args);
    size_t sent = 0;
    while (sent < wire.size()) {
#ifdef _WIN32
        int n = ::send(static_cast<SOCKET>(sock), wire.data() + sent,
                       static_cast<int>(wire.size() - sent), 0);
        if (n <= 0) {
            transportError = true;
            return false;
        }
#else
        ssize_t n = ::send(sock, wire.data() + sent, wire.size() - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            transportError = true;
            return false;
        }
#endif
        sent += static_cast<size_t>(n);
    }

#ifdef _WIN32
    SocketReader reader(static_cast<SOCKET>(sock));
#else
    SocketReader reader(sock);
#endif
    std::string strVal;
    int64_t intVal = 0;
    int kind = 0;
    if (!ParseRespValue(reader, strVal, intVal, kind, nullptr)) {
        transportError = true;
        return false;
    }
    outResp = RespValue{};
    switch (kind) {
        case 0: outResp.type = RespValue::Type::Nil; break;
        case 1: outResp.type = RespValue::Type::SimpleString; outResp.str = std::move(strVal); break;
        case 2: outResp.type = RespValue::Type::Error; outResp.str = std::move(strVal); break;
        case 3: outResp.type = RespValue::Type::Integer; outResp.integer = intVal; break;
        case 4: outResp.type = RespValue::Type::BulkString; outResp.str = std::move(strVal); break;
        default: transportError = true; return false;
    }
    return true;
}

bool RedisStore::Execute(const std::vector<std::string> &args, RespValue &outResp) {
    if (!_enabled) return false;

    bool reused = false;
    SocketHandle sock = AcquireConnection(reused);
    if (sock == kInvalidSocket) {
        return false;
    }

    bool ioErr = false;
    if (ExecuteOnce(sock, args, outResp, ioErr)) {
        ReleaseConnection(sock, true);
        if (outResp.type == RespValue::Type::Error) {
            LOG_ERROR << "Redis 命令返回错误 (" << (args.empty() ? "" : args[0]) << "): " << outResp.str;
            return false;
        }
        return true;
    }

    CloseSocket(sock);
    if (!reused) {
        return false;
    }

    // 复用空闲连接时若恰好被服务端关闭，建一条新连接重试一次
    sock = OpenAndAuthConnection();
    if (sock == kInvalidSocket) {
        return false;
    }
    if (ExecuteOnce(sock, args, outResp, ioErr)) {
        ReleaseConnection(sock, true);
        if (outResp.type == RespValue::Type::Error) {
            LOG_ERROR << "Redis 命令返回错误 (" << (args.empty() ? "" : args[0]) << "): " << outResp.str;
            return false;
        }
        return true;
    }
    CloseSocket(sock);
    return false;
}

bool RedisStore::Ping() {
    RespValue resp;
    if (!Execute({"PING"}, resp)) return false;
    return (resp.type == RespValue::Type::SimpleString || resp.type == RespValue::Type::BulkString) &&
           resp.str == "PONG";
}

std::optional<std::string> RedisStore::Get(const std::string &key) {
    RespValue resp;
    if (!Execute({"GET", PrefixedKey(key)}, resp)) {
        return std::nullopt;
    }
    if (resp.type == RespValue::Type::BulkString) {
        return resp.str;
    }
    return std::nullopt;
}

bool RedisStore::SetEx(const std::string &key, const std::string &value, int ttlSec) {
    const int safeTtl = std::max(1, ttlSec);
    RespValue resp;
    if (!Execute({"SET", PrefixedKey(key), value, "EX", std::to_string(safeTtl)}, resp)) {
        return false;
    }
    return resp.type == RespValue::Type::SimpleString && resp.str == "OK";
}

bool RedisStore::SetNxEx(const std::string &key, const std::string &value, int ttlSec) {
    const int safeTtl = std::max(1, ttlSec);
    RespValue resp;
    if (!Execute({"SET", PrefixedKey(key), value, "EX", std::to_string(safeTtl), "NX"}, resp)) {
        return false;
    }
    return resp.type == RespValue::Type::SimpleString && resp.str == "OK";
}

std::optional<std::string> RedisStore::GetDel(const std::string &key) {
    static const char *kGetDelScript =
        "local v = redis.call('GET', KEYS[1]); "
        "if v then redis.call('DEL', KEYS[1]); end; "
        "return v";
    return EvalString(kGetDelScript, {key}, {});
}

bool RedisStore::Del(const std::string &key) {
    RespValue resp;
    return Execute({"DEL", PrefixedKey(key)}, resp);
}

std::optional<int64_t> RedisStore::Ttl(const std::string &key) {
    RespValue resp;
    if (!Execute({"TTL", PrefixedKey(key)}, resp)) {
        return std::nullopt;
    }
    if (resp.type == RespValue::Type::Integer) {
        return resp.integer;
    }
    return std::nullopt;
}

std::optional<std::string> RedisStore::EvalString(const std::string &script,
                                                  const std::vector<std::string> &keys,
                                                  const std::vector<std::string> &args) {
    std::vector<std::string> cmd;
    cmd.reserve(3 + keys.size() + args.size());
    cmd.emplace_back("EVAL");
    cmd.emplace_back(script);
    cmd.emplace_back(std::to_string(keys.size()));
    for (const auto &k : keys) {
        cmd.emplace_back(PrefixedKey(k));
    }
    for (const auto &a : args) {
        cmd.emplace_back(a);
    }

    RespValue resp;
    if (!Execute(cmd, resp)) {
        return std::nullopt;
    }
    if (resp.type == RespValue::Type::BulkString || resp.type == RespValue::Type::SimpleString) {
        return resp.str;
    }
    return std::nullopt;
}

} // namespace utils
} // namespace UEAdminAPI

#include "AiController.h"

#include "services/TeamService.h"
#include "utils/AiCrypto.h"
#include "utils/ApiErrorCodes.h"
#include "utils/EnumUserPrivileges.h"
#include "utils/HttpResult.h"

#include <drogon/HttpClient.h>
#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <drogon/utils/coroutine.h>
#include <trantor/utils/Logger.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace drogon;
using namespace UEAdminAPI;
using namespace UEAdminAPI::Services;
using namespace UEAdminAPI::utils;

namespace
{

int CurrentUserId(const HttpRequestPtr &req)
{
    int userId = -1;
    auto attributes = req->getAttributes();
    if (attributes->find("userId"))
    {
        userId = attributes->get<int>("userId");
    }
    return userId;
}

HttpResponsePtr JsonResponse(const HttpResult &result)
{
    auto resp = HttpResponse::newHttpJsonResponse(result.toJson());
    resp->setStatusCode(k200OK);
    return resp;
}

// 配置里声明的一个可选用模型。Id 是真正发给上游的模型名，Name 给用户看，
// Multiplier 是积分倍率（1.0 = 标准），Note 是一句话说明。
struct AiModelDef
{
    std::string id;
    std::string name;
    std::string note;
    double multiplier = 1.0;
};

struct AiConfig
{
    bool enabled = true;
    std::string baseUrl;
    std::string apiKey;
    std::string model;
    double timeoutSec = 180.0;
    int maxTokens = 0;
    // 客户端可选的模型清单，来自配置文件 AI.Models；空表示没配，按两档回落。
    std::vector<AiModelDef> models;
};

std::string EnvString(const char *name)
{
    const char *value = std::getenv(name);
    return value ? std::string(value) : std::string();
}

AiConfig LoadAiConfig()
{
    AiConfig config;
    const auto custom = drogon::app().getCustomConfig();
    if (custom.isMember("AI") && custom["AI"].isObject())
    {
        const auto &ai = custom["AI"];
        config.enabled = ai.get("Enabled", true).asBool();
        config.baseUrl = ai.get("BaseUrl", "").asString();
        config.apiKey = ai.get("ApiKey", "").asString();
        config.model = ai.get("Model", "").asString();
        config.timeoutSec = ai.get("TimeoutSec", 180).asDouble();
        config.maxTokens = ai.get("MaxTokens", 0).asInt();
        // 模型清单只在配置文件里维护：加一个模型改这里就够了，不用动数据库。
        if (ai.isMember("Models") && ai["Models"].isArray())
        {
            for (const auto &item : ai["Models"])
            {
                if (!item.isObject()) continue;
                AiModelDef def;
                def.id = item.get("Id", "").asString();
                if (def.id.empty()) continue;
                def.name = item.get("Name", def.id).asString();
                def.note = item.get("Note", "").asString();
                // Multiplier 可以省：省了就去 ModelMultipliers 里按 id 查，
                // 两边都配才用显式值，避免清单和倍率表各写一份对不上。
                if (item.isMember("Multiplier") && item["Multiplier"].isNumeric())
                {
                    def.multiplier = item["Multiplier"].asDouble();
                }
                else if (ai.isMember("ModelMultipliers") &&
                         ai["ModelMultipliers"].isObject() &&
                         ai["ModelMultipliers"].isMember(def.id) &&
                         ai["ModelMultipliers"][def.id].isNumeric())
                {
                    def.multiplier = ai["ModelMultipliers"][def.id].asDouble();
                }
                if (def.multiplier <= 0.0) def.multiplier = 1.0;
                config.models.push_back(def);
            }
        }
    }

    // 部署侧可用环境变量覆盖，密钥不必写进配置文件；测试也用同一入口。
    const std::string enabledEnv = EnvString("UE_AI_ENABLED");
    if (!enabledEnv.empty())
    {
        config.enabled = (enabledEnv == "1" || enabledEnv == "true" ||
                          enabledEnv == "yes" || enabledEnv == "on");
    }
    const std::string baseEnv = EnvString("UE_AI_BASE_URL");
    if (!baseEnv.empty()) config.baseUrl = baseEnv;
    const std::string keyEnv = EnvString("UE_AI_KEY");
    if (!keyEnv.empty()) config.apiKey = keyEnv;
    const std::string modelEnv = EnvString("UE_AI_MODEL");
    if (!modelEnv.empty()) config.model = modelEnv;
    const std::string timeoutEnv = EnvString("UE_AI_TIMEOUT_SEC");
    if (!timeoutEnv.empty()) config.timeoutSec = std::atof(timeoutEnv.c_str());
    const std::string maxTokensEnv = EnvString("UE_AI_MAX_TOKENS");
    if (!maxTokensEnv.empty()) config.maxTokens = std::atoi(maxTokensEnv.c_str());

    if (config.timeoutSec < 10.0)
    {
        config.timeoutSec = 10.0;
    }
    return config;
}

std::shared_ptr<HttpClient> ClientFor(const std::string &baseUrl, std::string &pathPrefix)
{
    static std::mutex mutex;
    static std::string cachedHost;
    static std::shared_ptr<HttpClient> cachedClient;

    const auto schemeEnd = baseUrl.find("://");
    const size_t hostStart = schemeEnd == std::string::npos ? 0 : schemeEnd + 3;
    const auto pathStart = baseUrl.find('/', hostStart);
    const std::string host =
        baseUrl.substr(0, pathStart == std::string::npos ? baseUrl.size() : pathStart);
    std::string prefix = pathStart == std::string::npos ? "" : baseUrl.substr(pathStart);
    while (!prefix.empty() && prefix.back() == '/')
    {
        prefix.pop_back();
    }
    pathPrefix = prefix + "/chat/completions";

    std::lock_guard<std::mutex> lock(mutex);
    if (!cachedClient || cachedHost != host)
    {
        cachedClient = HttpClient::newHttpClient(host);
        cachedHost = host;
    }
    return cachedClient;
}

bool ParseJson(std::string_view text, Json::Value &out)
{
    Json::CharReaderBuilder builder;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string errors;
    return reader->parse(text.data(), text.data() + text.size(), &out, &errors);
}

std::string ProviderMessage(const Json::Value &payload)
{
    if (payload.isMember("error") && payload["error"].isObject())
    {
        const auto &error = payload["error"];
        if (error.isMember("message") && error["message"].isString())
        {
            return error["message"].asString();
        }
    }
    if (payload.isMember("message") && payload["message"].isString())
    {
        return payload["message"].asString();
    }
    return "";
}

// ---------------------------------------------------------------- AI 服务设置

// 老数据兼容壳：只在解析历史 ai_setting.data 时读一次 model 字段，
// 档位（标准/旗舰）这个概念已经不对外存在了。
struct AiTier
{
    std::string model;
};

struct AiModelEntry
{
    std::string id;
    std::string name;
    std::string note;
    // price 是上游结算的综合单价（元 / 百万 tokens），倍率由它折算，
    // 不再让人手填倍率——手填的倍率和上游实际扣费对不上，月底对账才发现。
    double price = 0.0;
    double multiplier = 1.0;
    bool enabled = true;
};

struct AiSettings
{
    // 老数据兼容：只在解析历史 tiers.standard.model 时用到，读完即转成
    // defaultModel。新逻辑一律走 defaultModel —— 模型不再分档。
    AiTier standard;
    // 客户端没指定模型时用哪一个；空则由调用方回落到配置文件的 model。
    std::string defaultModel;
    std::vector<AiModelEntry> models;
    int globalConcurrency = 32;
    std::map<std::string, int> teamConcurrency;
    int tpm = 200000;
    int queueSeconds = 20;
    std::vector<int> alertThresholds{70, 85, 95};
};

// 积分基准单价：1 积分 = 10 万 tokens，基准模型 1.10 元 / 百万 tokens，
// 所以 1.10 元 / M 正好是 1 倍积分。上游单价除以它得到倍率。
// 取 1.10 而非 2.00：对齐 hy4-flash 真实加权采购价（约 0.875 元/M）加薄利，
// 后台"填单价反推倍率"才不会把 1.0 倍错算成 2 元/百万。
constexpr double kAiBasePricePerMillion = 1.10;

double AiMultiplierFromPrice(double price)
{
    if (price <= 0.0)
    {
        return 1.0;
    }
    // 保留一位小数，避免 4.8 / 2 = 2.3999999 这种值显示成 2.3999999。
    const double raw = price / kAiBasePricePerMillion;
    return std::round(raw * 10.0) / 10.0;
}

AiSettings DefaultAiSettings()
{
    AiSettings settings;
    const auto config = LoadAiConfig();
    settings.defaultModel = config.model;
    settings.teamConcurrency = {{"free", 1}, {"trial", 4}, {"plus", 4},
                                {"pro", 8}, {"max", 16}};
    return settings;
}

std::vector<std::string> StringArray(const Json::Value &node,
                                     const std::vector<std::string> &fallback)
{
    if (!node.isArray())
    {
        return fallback;
    }
    std::vector<std::string> out;
    for (const auto &item : node)
    {
        if (item.isString() && !item.asString().empty())
        {
            out.push_back(item.asString());
        }
    }
    return out.empty() ? fallback : out;
}

std::vector<AiModelEntry> ParseModelEntries(const Json::Value &array)
{
    std::vector<AiModelEntry> entries;
    if (!array.isArray())
    {
        return entries;
    }
    for (const auto &item : array)
    {
        if (!item.isObject())
        {
            continue;
        }
        AiModelEntry entry;
        if (item.isMember("id") && item["id"].isString())
        {
            entry.id = item["id"].asString();
        }
        if (entry.id.empty())
        {
            continue;
        }
        if (item.isMember("name") && item["name"].isString())
        {
            entry.name = item["name"].asString();
        }
        if (item.isMember("note") && item["note"].isString())
        {
            entry.note = item["note"].asString();
        }
        // price 优先：给了单价就按单价折算倍率，忽略手填的 multiplier。
        if (item.isMember("price") && item["price"].isNumeric())
        {
            const double price =
                std::clamp(item["price"].asDouble(), 0.0, 200.0);
            if (price > 0.0)
            {
                entry.price = price;
                entry.multiplier = AiMultiplierFromPrice(price);
            }
        }
        // 倍率不接受外部指定：它只是「单价 ÷ 基准价」的折算结果。
        // 计费口径必须由单价唯一决定，否则调用方把 multiplier 改成 0.1 就能按
        // 1/10 扣积分。老客户端只传 multiplier 时，仅用它反推单价，再按单价
        // 重新折算，保证倍率与单价永远一致、且倍率不可被独立篡改。
        if (item.isMember("multiplier") && item["multiplier"].isNumeric() &&
            entry.price <= 0.0)
        {
            const double legacy =
                std::clamp(item["multiplier"].asDouble(), 0.1, 100.0);
            entry.price = legacy * kAiBasePricePerMillion;
            entry.multiplier = AiMultiplierFromPrice(entry.price);
        }
        if (item.isMember("enabled") && item["enabled"].isBool())
        {
            entry.enabled = item["enabled"].asBool();
        }
        entries.push_back(entry);
    }
    return entries;
}

AiSettings ParseAiSettings(const Json::Value &data)
{
    AiSettings settings = DefaultAiSettings();
    if (!data.isObject())
    {
        return settings;
    }
    if (data.isMember("defaultModel") && data["defaultModel"].isString())
    {
        settings.defaultModel = data["defaultModel"].asString();
    }
    if (data.isMember("tiers") && data["tiers"].isObject())
    {
        // 只做兼容读：老版本存的是两档模型名，档位本身已废弃，
        // 这里把 standard.model 当成默认模型接过来，倍率/套餐清单一律忽略。
        const auto &tiers = data["tiers"];
        if (tiers.isMember("standard") && tiers["standard"].isObject())
        {
            const auto &tier = tiers["standard"];
            if (tier.isMember("model") && tier["model"].isString())
            {
                if (settings.defaultModel.empty())
                {
                    settings.defaultModel = tier["model"].asString();
                }
            }
        }
    }
    if (data.isMember("models") && data["models"].isArray())
    {
        settings.models = ParseModelEntries(data["models"]);
    }
    if (data.isMember("concurrency") && data["concurrency"].isObject())
    {
        const auto &concurrency = data["concurrency"];
        if (concurrency.isMember("global") && concurrency["global"].isInt())
        {
            settings.globalConcurrency =
                std::clamp(concurrency["global"].asInt(), 1, 1024);
        }
        if (concurrency.isMember("teamDefault") &&
            concurrency["teamDefault"].isObject())
        {
            for (const auto &name : concurrency["teamDefault"].getMemberNames())
            {
                const auto &value = concurrency["teamDefault"][name];
                if (value.isInt())
                {
                    settings.teamConcurrency[name] =
                        std::clamp(value.asInt(), 0, 256);
                }
            }
        }
        if (concurrency.isMember("tpm") && concurrency["tpm"].isInt())
        {
            settings.tpm = std::clamp(concurrency["tpm"].asInt(), 0, 100000000);
        }
        if (concurrency.isMember("queueSeconds") &&
            concurrency["queueSeconds"].isInt())
        {
            settings.queueSeconds =
                std::clamp(concurrency["queueSeconds"].asInt(), 0, 120);
        }
    }
    if (data.isMember("alerts") && data["alerts"].isObject() &&
        data["alerts"].isMember("thresholds") &&
        data["alerts"]["thresholds"].isArray())
    {
        std::vector<int> thresholds;
        for (const auto &item : data["alerts"]["thresholds"])
        {
            if (item.isInt())
            {
                thresholds.push_back(std::clamp(item.asInt(), 1, 100));
            }
        }
        if (!thresholds.empty())
        {
            settings.alertThresholds = thresholds;
        }
    }
    return settings;
}

Json::Value AiSettingsToJson(const AiSettings &settings)
{
    // 不再下发 tiers：模型不分档，客户端只认 defaultModel + models 清单。
    Json::Value data;
    data["defaultModel"] = settings.defaultModel;
    data["concurrency"]["global"] = settings.globalConcurrency;
    for (const auto &[plan, limit] : settings.teamConcurrency)
    {
        data["concurrency"]["teamDefault"][plan] = limit;
    }
    data["concurrency"]["tpm"] = settings.tpm;
    data["concurrency"]["queueSeconds"] = settings.queueSeconds;
    Json::Value thresholds(Json::arrayValue);
    for (const int value : settings.alertThresholds)
    {
        thresholds.append(value);
    }
    data["alerts"]["thresholds"] = thresholds;
    Json::Value modelArray(Json::arrayValue);
    for (const auto &entry : settings.models)
    {
        Json::Value item;
        item["id"] = entry.id;
        item["name"] = entry.name;
        item["note"] = entry.note;
        item["price"] = entry.price;
        item["multiplier"] = entry.multiplier;
        item["enabled"] = entry.enabled;
        modelArray.append(item);
    }
    data["models"] = modelArray;
    data["basePricePerMillion"] = kAiBasePricePerMillion;
    return data;
}

std::mutex g_settingsMutex;
AiSettings g_settingsCache;
std::chrono::steady_clock::time_point g_settingsAt;
bool g_settingsLoaded = false;

AiSettings LoadAiSettings()
{
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    const auto now = std::chrono::steady_clock::now();
    if (g_settingsLoaded &&
        now - g_settingsAt < std::chrono::seconds(5))
    {
        return g_settingsCache;
    }
    AiSettings settings = DefaultAiSettings();
    try
    {
        auto db = drogon::app().getDbClient();
        if (db)
        {
            auto rows = db->execSqlSync("select data from ai_setting where id = 1");
            if (!rows.empty() && !rows[0]["data"].isNull())
            {
                Json::Value data;
                if (ParseJson(rows[0]["data"].as<std::string>(), data))
                {
                    settings = ParseAiSettings(data);
                }
            }
        }
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "读取 AI 设置失败，使用默认值: " << e.what();
    }
    g_settingsCache = settings;
    g_settingsAt = now;
    g_settingsLoaded = true;
    return settings;
}

void InvalidateAiSettings()
{
    std::lock_guard<std::mutex> lock(g_settingsMutex);
    g_settingsLoaded = false;
}

// ---------------------------------------------------------------- 上游与并发

struct AiUpstream
{
    long long id = 0;
    std::string name;
    std::string kind = "plan";
    std::string baseUrl;
    std::string apiKey;
    std::string keyHint;
    std::string modelStandard;
    std::string modelFlagship;
    int priority = 100;
    bool enabled = true;
    long long monthlyBudget = 0;
    bool byok = false;
    // 该上游能承载的 model id；空表示沿用 modelStandard / modelFlagship。
    std::vector<std::string> supportedModels;

    bool supports(const std::string &model) const
    {
        if (supportedModels.empty())
        {
            return true;
        }
        return std::find(supportedModels.begin(), supportedModels.end(), model) !=
               supportedModels.end();
    }
};

std::string AiDefaultModelFor(const AiUpstream &upstream,
                              const AiSettings &settings,
                              const std::string &fallback)
{
    // 客户端没指定模型时的落点：库里的默认模型 > 上游自带的 model_standard
    // （老字段，仍可能存着值）> 配置文件 model。
    std::string model = settings.defaultModel;
    if (model.empty())
    {
        model = upstream.modelStandard;
    }
    if (model.empty())
    {
        model = fallback;
    }
    // 上游声明了自己能承载的模型时，只有该模型在清单里才走它；
    // 否则退到这个上游声明列表的第一个，避免把不支持的模型名发过去。
    if (!upstream.supportedModels.empty() &&
        std::find(upstream.supportedModels.begin(), upstream.supportedModels.end(),
                  model) == upstream.supportedModels.end())
    {
        model = upstream.supportedModels.front();
    }
    return model;
}

std::vector<std::string> ParseModelIds(const std::string &text)
{
    std::vector<std::string> out;
    Json::Value data;
    if (text.empty() || !ParseJson(text, data) || !data.isArray())
    {
        return out;
    }
    for (const auto &item : data)
    {
        if (!item.isString())
        {
            continue;
        }
        const std::string id = item.asString();
        if (id.empty())
        {
            continue;
        }
        if (std::find(out.begin(), out.end(), id) == out.end())
        {
            out.push_back(id);
        }
    }
    return out;
}

std::string ModelIdsToJson(const std::vector<std::string> &ids)
{
    Json::Value array(Json::arrayValue);
    for (const auto &id : ids)
    {
        if (!id.empty())
        {
            array.append(id);
        }
    }
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, array);
}

std::vector<AiUpstream> PlatformUpstreamsFromDb(std::string &error)
{
    std::vector<AiUpstream> upstreams;
    std::string secret;
    std::string secretError;
    const bool hasSecret = LoadAiSecret(secret, secretError);
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        return upstreams;
    }
    try
    {
        auto rows = db->execSqlSync(
            "select id, name, kind, base_url, api_key_enc, key_hint, "
            "       model_standard, model_flagship, priority, enabled, monthly_budget, "
            "       supported_models::text as supported_models "
            "from ai_upstream where enabled = true order by priority, id");
        for (const auto &row : rows)
        {
            AiUpstream upstream;
            upstream.id = row["id"].as<long long>();
            upstream.name = row["name"].as<std::string>();
            upstream.kind = row["kind"].isNull() ? "plan" : row["kind"].as<std::string>();
            upstream.baseUrl = row["base_url"].as<std::string>();
            upstream.keyHint = row["key_hint"].isNull() ? "" : row["key_hint"].as<std::string>();
            upstream.modelStandard = row["model_standard"].isNull()
                                         ? "" : row["model_standard"].as<std::string>();
            upstream.modelFlagship = row["model_flagship"].isNull()
                                         ? "" : row["model_flagship"].as<std::string>();
            upstream.supportedModels = ParseModelIds(
                row["supported_models"].isNull()
                    ? "" : row["supported_models"].as<std::string>());
            upstream.priority = row["priority"].as<int>();
            upstream.enabled = row["enabled"].as<bool>();
            upstream.monthlyBudget = row["monthly_budget"].as<long long>();
            const std::string stored = row["api_key_enc"].as<std::string>();
            if (IsEncryptedAiKey(stored))
            {
                if (!hasSecret || !DecryptAiKey(stored, secret, upstream.apiKey))
                {
                    LOG_WARN << "AI 上游 Key 解密失败，已跳过: " << upstream.name;
                    continue;
                }
            }
            else
            {
                upstream.apiKey = stored;
            }
            if (upstream.baseUrl.empty() || upstream.apiKey.empty())
            {
                continue;
            }
            upstreams.push_back(std::move(upstream));
        }
    }
    catch (const std::exception &e)
    {
        LOG_WARN << "读取 AI 上游失败，回退服务端配置: " << e.what();
        upstreams.clear();
    }
    if (upstreams.empty() && !hasSecret)
    {
        error = secretError;
    }
    return upstreams;
}

std::vector<AiUpstream> LoadAiUpstreams(int teamId, std::string &error)
{
    error.clear();
    if (teamId > 0)
    {
        try
        {
            auto db = drogon::app().getDbClient();
            if (db)
            {
                auto rows = db->execSqlSync(
                    "select team_id, name, base_url, api_key_enc, key_hint, "
                    "       model_standard, model_flagship, enabled, "
                    "       supported_models::text as supported_models "
                    "from team_ai_provider where team_id = $1 and enabled = true",
                    teamId);
                if (!rows.empty())
                {
                    std::string secret;
                    std::string secretError;
                    if (!LoadAiSecret(secret, secretError))
                    {
                        error = secretError;
                        return {};
                    }
                    AiUpstream upstream;
                    upstream.id = -static_cast<long long>(teamId);
                    upstream.name = rows[0]["name"].isNull()
                                        ? "企业自带 Key"
                                        : rows[0]["name"].as<std::string>();
                    upstream.kind = "byok";
                    upstream.byok = true;
                    upstream.baseUrl = rows[0]["base_url"].as<std::string>();
                    upstream.keyHint = rows[0]["key_hint"].isNull()
                                           ? "" : rows[0]["key_hint"].as<std::string>();
                    upstream.modelStandard = rows[0]["model_standard"].isNull()
                                                 ? "" : rows[0]["model_standard"].as<std::string>();
                    upstream.modelFlagship = rows[0]["model_flagship"].isNull()
                                                 ? "" : rows[0]["model_flagship"].as<std::string>();
                    upstream.supportedModels = ParseModelIds(
                        rows[0]["supported_models"].isNull()
                            ? "" : rows[0]["supported_models"].as<std::string>());
                    upstream.enabled = rows[0]["enabled"].as<bool>();
                    const std::string stored = rows[0]["api_key_enc"].as<std::string>();
                    if (!DecryptAiKey(stored, secret, upstream.apiKey) ||
                        upstream.apiKey.empty())
                    {
                        error = "企业 AI Key 无法解密，请联系管理员重新绑定";
                        return {};
                    }
                    return {upstream};
                }
            }
        }
        catch (const std::exception &e)
        {
            LOG_WARN << "读取企业 AI Key 失败: " << e.what();
        }
    }
    auto upstreams = PlatformUpstreamsFromDb(error);
    if (!upstreams.empty())
    {
        return upstreams;
    }
    const auto config = LoadAiConfig();
    if (!config.baseUrl.empty() && !config.apiKey.empty() && !config.model.empty())
    {
        AiUpstream upstream;
        upstream.name = "服务端配置";
        upstream.kind = "plan";
        upstream.baseUrl = config.baseUrl;
        upstream.apiKey = config.apiKey;
        upstream.modelStandard = config.model;
        upstream.modelFlagship = config.model;
        upstream.priority = 1;
        upstream.enabled = true;
        upstreams.push_back(std::move(upstream));
    }
    return upstreams;
}

struct AiGateState
{
    std::mutex mutex;
    int globalActive = 0;
    std::map<int, int> teamActive;
    std::map<int, std::deque<std::pair<std::chrono::steady_clock::time_point, int>>> tpm;
};

AiGateState g_aiGate;

int AiGateKey(int teamId, int userId)
{
    return teamId > 0 ? teamId : -userId;
}

bool AiTpmExceeded(int gateKey, int limit)
{
    if (limit <= 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_aiGate.mutex);
    auto &window = g_aiGate.tpm[gateKey];
    const auto cutoff = std::chrono::steady_clock::now() - std::chrono::seconds(60);
    long long used = 0;
    while (!window.empty() && window.front().first < cutoff)
    {
        window.pop_front();
    }
    for (const auto &item : window)
    {
        used += item.second;
    }
    return used >= limit;
}

void AiRecordTpm(int gateKey, int tokens)
{
    if (tokens <= 0)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(g_aiGate.mutex);
    auto &window = g_aiGate.tpm[gateKey];
    window.emplace_back(std::chrono::steady_clock::now(), tokens);
}

bool AiTryAcquire(int gateKey, int teamLimit, int globalLimit)
{
    std::lock_guard<std::mutex> lock(g_aiGate.mutex);
    if (g_aiGate.globalActive >= globalLimit)
    {
        return false;
    }
    if (teamLimit > 0 && g_aiGate.teamActive[gateKey] >= teamLimit)
    {
        return false;
    }
    ++g_aiGate.globalActive;
    ++g_aiGate.teamActive[gateKey];
    return true;
}

void AiRelease(int gateKey)
{
    std::lock_guard<std::mutex> lock(g_aiGate.mutex);
    if (g_aiGate.globalActive > 0)
    {
        --g_aiGate.globalActive;
    }
    auto it = g_aiGate.teamActive.find(gateKey);
    if (it != g_aiGate.teamActive.end())
    {
        if (it->second > 0)
        {
            --it->second;
        }
        if (it->second == 0)
        {
            g_aiGate.teamActive.erase(it);
        }
    }
}

struct AiSlot
{
    int key = 0;
    bool held = false;

    ~AiSlot()
    {
        if (held)
        {
            AiRelease(key);
        }
    }
};

// ---------------------------------------------------------------- 用量记账

struct TokenUsage
{
    std::string model;
    int promptTokens = 0;
    int completionTokens = 0;
    int totalTokens = 0;
    int cacheHitTokens = 0;
    int cacheMissTokens = 0;
};

bool ExtractUsage(const Json::Value &payload, TokenUsage &usage)
{
    if (!payload.isMember("usage") || !payload["usage"].isObject())
    {
        return false;
    }
    const auto &u = payload["usage"];
    usage.promptTokens = u.get("prompt_tokens", 0).asInt();
    usage.completionTokens = u.get("completion_tokens", 0).asInt();
    usage.totalTokens = u.get("total_tokens", usage.promptTokens + usage.completionTokens).asInt();
    // DeepSeek 直接给出命中/未命中；其它 OpenAI 兼容厂商只给 cached_tokens。
    usage.cacheHitTokens = u.get("prompt_cache_hit_tokens", 0).asInt();
    usage.cacheMissTokens = u.get("prompt_cache_miss_tokens", 0).asInt();
    if (usage.cacheHitTokens == 0 && u.isMember("prompt_tokens_details") &&
        u["prompt_tokens_details"].isObject())
    {
        usage.cacheHitTokens = u["prompt_tokens_details"].get("cached_tokens", 0).asInt();
    }
    if (usage.cacheMissTokens == 0 && usage.promptTokens > usage.cacheHitTokens)
    {
        usage.cacheMissTokens = usage.promptTokens - usage.cacheHitTokens;
    }
    if (payload.isMember("model") && payload["model"].isString())
    {
        usage.model = payload["model"].asString();
    }
    return true;
}

void RecordUsage(int userId, const TokenUsage &usage, const AiUpstream &upstream,
                 const std::string &tier)
{
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        return;
    }
    try
    {
        // 记账失败不影响模型响应；团队取记账时用户所在团队。
        db->execSqlAsync(
            "insert into ai_usage_log "
            "(user_id, team_id, model, prompt_tokens, completion_tokens, total_tokens, "
            " cache_hit_tokens, cache_miss_tokens, upstream_id, upstream_name, "
            " provider_kind, model_tier) "
            "values ($1, (select tm.team_id from team_member tm "
            "             where tm.user_id = $2 and tm.status = 1 "
            "             order by tm.team_id limit 1), "
            "        $3, $4, $5, $6, $7, $8, $9, $10, $11, $12)",
            [](const drogon::orm::Result &) {},
            [](const drogon::orm::DrogonDbException &e) {
                LOG_ERROR << "AI 用量记账失败: " << e.base().what();
            },
            userId,
            userId,
            usage.model,
            usage.promptTokens,
            usage.completionTokens,
            usage.totalTokens,
            usage.cacheHitTokens,
            usage.cacheMissTokens,
            upstream.id,
            upstream.name,
            upstream.kind,
            tier);
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "AI 用量记账异常: " << e.what();
    }
}

long long TokenQuotaForPlan(const std::string &plan, bool trial)
{
    Json::Value quota;
    const auto custom = drogon::app().getCustomConfig();
    if (custom.isMember("Subscription") && custom["Subscription"].isObject() &&
        custom["Subscription"].isMember("TokenQuota") &&
        custom["Subscription"]["TokenQuota"].isObject())
    {
        quota = custom["Subscription"]["TokenQuota"];
    }

    std::string key = trial ? "trial" : plan;
    if (key == "standard" || key == "legacy")
    {
        key = "pro";
    }
    if (key.empty())
    {
        key = "free";
    }
    if (quota.isMember(key) && quota[key].isInt())
    {
        return std::max(0, quota[key].asInt());
    }
    if (key == "free")
    {
        return 10000000;
    }
    if (key == "trial")
    {
        return 50000000;
    }
    if (key == "plus")
    {
        // 5,000 积分/月 = 500M tokens。加量包 500 积分卖 59 元（0.118/积分），
        // 必须高于套餐单价（6800/60000 = 0.1133/积分），否则加购比升级便宜，
        // 会让用户只买包不升套餐（WorkBuddy 的溢价是 2.86 倍）。
        return 500000000;
    }
    if (key == "pro")
    {
        // 10,000 → 12,500 积分/月（1.25G tokens）。
        // 16800/150000 = 0.1120 元/积分，必须低于 plus 的 0.1133，
        // 否则就是「买大套餐反而更贵」。
        return 1250000000;
    }
    if (key == "max")
    {
        // 20,000 → 30,000 积分/月（3G tokens）。
        // 39800/360000 = 0.1106 元/积分，最低，梯度单调递减。
        // 3e9 已超出 int32，必须带 LL 后缀。
        return 3000000000LL;
    }
    return 0;
}

// 模型清单谁能改：与保存接口 VendorConsoleFilter 同口径 —— 平台超管，或厂商团队的
// 团队管理员。厂商团队里的普通成员和企业自己的管理员都只能看。
// 清单决定平台上卖哪些模型，倍率又直接关系到扣多少积分，所以只有能真正落库的人
// 才给编辑态。判定口径必须和保存接口完全一致，否则会出现「界面给编辑框、点保存 403」
// 这种前后不一。
//
// 与 filters/VendorConsoleFilter.cc 同序：
//   1) user.privilege 的 Admin 位，或系统角色 super_admin（AdminFilter 的兜底口径）
//   2) 厂商团队（team.is_vendor）的团队管理员
static bool CanEditModels(int userId)
{
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        return false;
    }
    try
    {
        auto rows = db->execSqlSync(
            "select (((coalesce(u.privilege, 0) & $2::int) <> 0) "
            "        or exists(select 1 from user_system_role usr "
            "                   join role sr on sr.id = usr.role_id "
            "                   where usr.user_id = u.id and sr.code = 'super_admin')) "
            "       as is_admin "
            "from \"user\" u where u.id = $1",
            userId, static_cast<int>(UserPrivileges::Admin));
        if (!rows.empty() && rows[0]["is_admin"].as<bool>())
        {
            return true;
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "CanEditModels 查询管理员位失败: " << e.base().what();
        return false;
    }
    // 厂商团队的团队管理员（非管理员成员不放行，与保存接口一致）
    return TeamService::IsVendorTeamAdmin(userId);
}

// 官方价目表：键是上游 model id，值是「输入:输出 = 3:1 折算的综合单价」
// （元 / 百万 tokens）。只用于管理端「添加模型」时的默认单价，落库仍以
// 管理员填的 price 为准；config 的 AI.PriceTable 非空时整表覆盖。
// 来源：腾讯云 TokenHub 模型价格（广州，目录价，2026-12-31 版）
//   https://cloud.tencent.com/document/product/1823/130055
// 综合单价 = 输入 × 75% + 输出 × 25%，四舍五入到分。
// 保守取价：DeepSeek 峰谷计费取高峰价；MiniMax-M3 取最大上下文档（512k+）。
// Hy4 限时五折不参与折算，按目录价计（与此前口径一致）。
// 图像/视频/3D/语音/向量等非语言模型不在此表，按各自计费方式手填。
Json::Value AiPriceTable()
{
    const auto custom = drogon::app().getCustomConfig();
    if (custom.isMember("AI") && custom["AI"].isObject() &&
        custom["AI"].isMember("PriceTable") && custom["AI"]["PriceTable"].isObject() &&
        !custom["AI"]["PriceTable"].empty())
    {
        return custom["AI"]["PriceTable"];
    }
    Json::Value table(Json::objectValue);
    // 混元
    table["hy4-flash"] = 0.88;
    table["hy4"] = 9.00;
    table["hy-mt3-pro"] = 0.88;
    table["hy-mt2-pro"] = 0.88;
    table["hy-mt3-plus"] = 0.88;
    table["hy-mt2-plus"] = 0.88;
    table["hy-mt3-lite"] = 0.53;
    table["hy-mt2-lite"] = 0.53;
    // DeepSeek（高峰价）
    table["deepseek-v4.1-flash-1017"] = 3.50;
    table["deepseek-v4.1-flash-1214"] = 3.50;
    table["deepseek-v4.1-flash"] = 3.50;
    table["deepseek/deepseek-flash"] = 3.50;
    table["deepseek-v4.1-flash-economy"] = 2.80;
    table["deepseek-v4-pro-202606"] = 13.50;
    table["deepseek-v4-pro-0813"] = 13.50;
    table["deepseek/deepseek-v4-pro-0813"] = 13.50;
    table["deepseek/deepseek-v4-pro"] = 13.50;
    table["deepseek-v4-pro"] = 15.00;
    // GLM
    table["glm-5.4"] = 13.00;
    table["glm-5.3"] = 13.00;
    table["glm-5.2"] = 13.00;
    table["glm-5.3-flashx"] = 3.25;
    table["glm-5.3-flash"] = 1.30;
    // Kimi
    table["kimi-k3.2-flash"] = 3.50;
    table["kimi-k3.1-pro"] = 26.75;
    table["kimi-k3.1-pro-highspeed"] = 53.50;
    table["kimi-k3"] = 40.00;
    table["kimi-k2.8-preview"] = 11.63;
    table["kimi-k2.7-code-highspeed"] = 23.25;
    table["kimi-k2.7-code"] = 11.63;
    table["kimi-k2.6"] = 11.63;
    // MiniMax
    table["minimax-m4"] = 8.75;
    table["minimax-m4-highspeed"] = 17.50;
    table["minimax-m3.1-flash"] = 1.75;
    table["minimax-m3"] = 7.35;
    // MiMo / Step
    table["mimo-v2.6-pro"] = 3.75;
    table["mimo-v2.6-flash"] = 1.25;
    table["step-5"] = 10.25;
    table["step-5-preview"] = 10.25;
    return table;
}

// 管理端设置响应附带价目表：管理页「从上游目录添加模型」靠它预填单价，
// 落库单价仍以管理员在清单里填的为准；价目表不写入 ai_setting.data。
Json::Value AiAdminSettingsJson(const AiSettings &settings)
{
    Json::Value data = AiSettingsToJson(settings);
    data["priceTable"] = AiPriceTable();
    return data;
}

// 内置模型的推理档位声明：键是发给上游的 model id。
// 前半部分来自 TokenHub 官方文档《深度思考》推理深度配置表（2026-12）；
// DeepSeek V4.1 Flash / Kimi K3.1 Pro / MiniMax M4、M3.1 Flash 官方表未列，
// 但 2026-12-16 对生产 TokenHub 按量端点实测通过 reasoning_effort，一并补上：
// 取值和默认档各模型不同，所以按模型声明，前端只展示模型真正支持的档位；
// MiniMax（thinking.type 自适应）等其他模型不下发 reasoning 字段，请求里也不带，
// 避免把不认识的 reasoning_effort 发给上游导致报错。
struct AiReasoningLevel
{
    const char *name;
    const char *value;
};

struct AiReasoningSpec
{
    const char *defaultName = "";
    std::vector<AiReasoningLevel> levels;
};

AiReasoningSpec AiReasoningSpecOf(const std::string &modelId)
{
    AiReasoningSpec spec;
    if (modelId == "hy4-flash" || modelId == "hy4" ||
        modelId == "hy4-preview")
    {
        spec.defaultName = "高";
        spec.levels = {{"高", "high"}, {"不思考", "no_think"}};
    }
    else if (modelId == "hy3")
    {
        spec.defaultName = "高";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"不思考", "no_think"}};
    }
    else if (modelId == "deepseek-v4-pro")
    {
        spec.defaultName = "高";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"最大", "max"},
                       {"关闭思考", "none"}};
    }
    else if (modelId == "glm-5.4" || modelId == "glm-5.3" ||
             modelId == "glm-5.3-flash" || modelId == "glm-5.3-flashx")
    {
        spec.defaultName = "最大";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"最大", "max"}};
    }
    else if (modelId == "glm-5.2")
    {
        spec.defaultName = "最大";
        spec.levels = {{"最小", "minimal"}, {"低", "low"}, {"中", "medium"},
                       {"高", "high"}, {"超高", "xhigh"}, {"最大", "max"},
                       {"关闭思考", "none"}};
    }
    else if (modelId == "kimi-k3")
    {
        spec.defaultName = "最大";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"最大", "max"}};
    }
    // 以下模型官方《深度思考》的 reasoning_effort 表未列，2026-12-16 实测生产
    // TokenHub 按量端点（/v1/chat/completions）确认：DeepSeek V4.1 Flash 支持
    // low/high/max/none，Kimi K3.1 Pro 支持 low/high/max/none；MiniMax M4 与
    // MiniMax M3.1 Flash 只支持 low/high/max（传 none 上游返回 400），
    // 所以这两个不给「关闭思考」档，避免前端把非法值发给上游。
    else if (modelId == "deepseek-v4.1-flash-1214" ||
             modelId == "deepseek-v4.1-flash-1017")
    {
        spec.defaultName = "高";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"最大", "max"},
                       {"关闭思考", "none"}};
    }
    else if (modelId == "kimi-k3.1-pro")
    {
        spec.defaultName = "最大";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"最大", "max"},
                       {"关闭思考", "none"}};
    }
    else if (modelId == "minimax-m4" || modelId == "minimax-m3.1-flash")
    {
        spec.defaultName = "高";
        spec.levels = {{"低", "low"}, {"高", "high"}, {"最大", "max"}};
    }
    return spec;
}

Json::Value AiReasoningJson(const AiReasoningSpec &spec)
{
    Json::Value obj(Json::objectValue);
    obj["enabled"] = true;
    obj["default"] = spec.defaultName;
    Json::Value levels(Json::arrayValue);
    for (const auto &lv : spec.levels)
    {
        Json::Value item(Json::objectValue);
        item["name"] = lv.name;
        item["value"] = lv.value;
        levels.append(item);
    }
    obj["levels"] = levels;
    return obj;
}

// 给目录里的模型附上 reasoning 字段（前端按 {enabled, default, levels:[{name,value}]} 渲染档位）。
void AiAttachReasoning(Json::Value &item, const std::string &modelId)
{
    const AiReasoningSpec spec = AiReasoningSpecOf(modelId);
    if (!spec.levels.empty())
    {
        item["reasoning"] = AiReasoningJson(spec);
    }
}

// 把客户端传的档位名（如「高」）或直接值（如 high）映射成该模型上游接受的
// reasoning_effort；不支持的模型或档位返回空串，此时请求不带该字段，走上游默认。
std::string AiResolveReasoningEffort(const std::string &modelId,
                                     const std::string &requested)
{
    if (requested.empty())
    {
        return "";
    }
    const AiReasoningSpec spec = AiReasoningSpecOf(modelId);
    if (spec.levels.empty())
    {
        return "";
    }
    std::string lower;
    lower.reserve(requested.size());
    for (const char c : requested)
    {
        lower.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    for (const auto &lv : spec.levels)
    {
        if (requested == lv.name || lower == lv.value)
        {
            return lv.value;
        }
    }
    return "";
}

Json::Value AiModelCatalog()
{
    Json::Value list(Json::arrayValue);
    const auto settings = LoadAiSettings();
    // 厂商维护的开放清单优先；停用的不下发。
    if (!settings.models.empty())
    {
        for (const auto &entry : settings.models)
        {
            if (!entry.enabled)
            {
                continue;
            }
            Json::Value item;
            item["id"] = entry.id;
            item["name"] = entry.name.empty() ? entry.id : entry.name;
            item["note"] = entry.note;
            item["price"] = entry.price;
            item["multiplier"] = std::max(0.1, entry.multiplier);
            AiAttachReasoning(item, entry.id);
            list.append(item);
        }
        return list;
    }
    const auto config = LoadAiConfig();
    if (!config.models.empty())
    {
        for (const auto &def : config.models)
        {
            Json::Value item;
            item["id"] = def.id;
            item["name"] = def.name.empty() ? def.id : def.name;
            item["note"] = def.note;
            item["price"] = def.multiplier * kAiBasePricePerMillion;
            item["multiplier"] = def.multiplier;
            AiAttachReasoning(item, def.id);
            list.append(item);
        }
        return list;
    }
    std::vector<std::string> seen;
    const auto push = [&list, &seen](const std::string &id,
                                     const std::string &label,
                                     double multiplier)
    {
        if (id.empty()) return;
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) return;
        seen.push_back(id);
        Json::Value item;
        item["id"] = id;
        item["name"] = label.empty() ? id : label;
        item["note"] = "";
        item["price"] = std::max(0.1, multiplier) * kAiBasePricePerMillion;
        item["multiplier"] = std::max(0.1, multiplier);
        AiAttachReasoning(item, id);
        list.append(item);
    };
    // 兜底：既没开放清单也没配置模型清单的老部署，只给一个默认模型。
    const std::string defaultId =
        settings.defaultModel.empty() ? config.model : settings.defaultModel;
    push(defaultId, "默认模型", 1.0);
    return list;
}

// 用户端视角的清单：上游采购单价是厂商成本，只发给能改清单的人（管理员 / 厂商
// 团队管理员），普通用户只该知道倍率。清单本身照发，价格字段剥掉，免得界面上
// 不显示、直接请求接口却还拿得到。价格表与基准单价同理，只给管理员。
static Json::Value AiCatalogForUser(const Json::Value &catalog, bool canEdit)
{
    if (canEdit || !catalog.isArray())
    {
        return catalog;
    }
    Json::Value out(Json::arrayValue);
    for (const auto &item : catalog)
    {
        if (!item.isObject())
        {
            out.append(item);
            continue;
        }
        Json::Value row = item;
        row.removeMember("price");
        out.append(row);
    }
    return out;
}

double ModelMultiplierFor(const std::string &model)
{
    // 优先级：客户端设置页维护的清单 > 配置文件清单 > 库里两档配置。
    const auto settings = LoadAiSettings();
    if (!model.empty())
    {
        for (const auto &entry : settings.models)
        {
            if (model == entry.id)
            {
                return std::max(0.1, entry.multiplier);
            }
        }
    }
    if (!model.empty())
    {
        const auto catalog = LoadAiConfig();
        for (const auto &def : catalog.models)
        {
            if (model == def.id)
            {
                return std::max(0.1, def.multiplier);
            }
        }
    }
    // 老部署可能只在两档字段里存过默认模型，这里只做兼容，倍率不再按档取。
    const auto custom = drogon::app().getCustomConfig();
    if (custom.isMember("AI") && custom["AI"].isObject())
    {
        const auto &ai = custom["AI"];
        if (ai.isMember("ModelMultipliers") && ai["ModelMultipliers"].isObject())
        {
            const auto &multipliers = ai["ModelMultipliers"];
            if (multipliers.isMember(model) && multipliers[model].isNumeric())
            {
                return std::max(0.1, multipliers[model].asDouble());
            }
        }
        if (ai.isMember("DefaultModelMultiplier") && ai["DefaultModelMultiplier"].isNumeric())
        {
            return std::max(0.1, ai["DefaultModelMultiplier"].asDouble());
        }
    }
    return 1.0;
}

// 1 积分 = 10 万 tokens；与 Studio 前端 credits.js 的 UNIT 必须一致。
constexpr double kCreditsUnit = 100000.0;

long long MonthlyTeamTokens(int userId)
{
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        return 0;
    }
    auto rows = db->execSqlSync(
        "select u.model, coalesce(sum(u.total_tokens), 0) as used "
        "from ai_usage_log u "
        "where u.team_id = (select tm.team_id from team_member tm "
        "                    where tm.user_id = $1 and tm.status = 1 limit 1) "
        "  and u.created_at >= (date_trunc('month', now() at time zone 'Asia/Shanghai') "
        "                       at time zone 'Asia/Shanghai') "
        "  and u.created_at < ((date_trunc('month', now() at time zone 'Asia/Shanghai') "
        "                       + interval '1 month') at time zone 'Asia/Shanghai') "
        "  and (u.provider_kind is null or u.provider_kind <> 'byok') "
        "group by u.model",
        userId);
    long long weighted = 0;
    for (const auto &row : rows)
    {
        const std::string model =
            row["model"].isNull() ? "" : row["model"].as<std::string>();
        const long long used = row["used"].as<long long>();
        weighted += static_cast<long long>(used * ModelMultiplierFor(model) + 0.5);
    }
    return weighted;
}

int TeamIdForUser(int userId)
{
    try
    {
        auto db = drogon::app().getDbClient();
        if (!db)
        {
            return 0;
        }
        auto rows = db->execSqlSync(
            "select tm.team_id from team_member tm "
            "join team t on t.id = tm.team_id "
            "where tm.user_id = $1 and tm.status = 1 and t.status = 1 "
            "order by tm.team_id limit 1",
            userId);
        return rows.empty() ? 0 : rows[0]["team_id"].as<int>();
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_WARN << "读取用户团队失败: " << e.base().what();
        return 0;
    }
}

long long AddonCreditTokens(int teamId)
{
    if (teamId <= 0)
    {
        return 0;
    }
    try
    {
        auto db = drogon::app().getDbClient();
        if (!db)
        {
            return 0;
        }
        auto rows = db->execSqlSync(
            "select coalesce(sum(amount), 0) as credits from team_addon "
            "where team_id = $1 and kind = 'credits' and status = 1 and end_at > now()",
            teamId);
        return rows.empty() ? 0 : rows[0]["credits"].as<long long>() * 100000;
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_WARN << "读取加购积分失败: " << e.base().what();
        return 0;
    }
}

Json::Value QuotaJson(const std::string &plan, bool trial, long long monthly, long long used)
{
    Json::Value quota;
    quota["plan"] = plan;
    quota["trial"] = trial;
    quota["monthlyTokens"] = static_cast<Json::Int64>(monthly);
    quota["usedTokens"] = static_cast<Json::Int64>(used);
    quota["remainingTokens"] = static_cast<Json::Int64>(std::max<long long>(0, monthly - used));
    quota["monthlyCredits"] = static_cast<Json::Int64>(monthly / 100000);
    quota["usedCredits"] = static_cast<Json::Int64>(used / 100000);
    quota["remainingCredits"] =
        static_cast<Json::Int64>(std::max<long long>(0, monthly - used) / 100000);
    return quota;
}

bool ValidMonth(const std::string &month)
{
    if (month.size() != 7 || month[4] != '-')
    {
        return false;
    }
    for (const int i : {0, 1, 2, 3, 5, 6})
    {
        if (!std::isdigit(static_cast<unsigned char>(month[i])))
        {
            return false;
        }
    }
    const int m = (month[5] - '0') * 10 + (month[6] - '0');
    return m >= 1 && m <= 12;
}

Json::Value UsageSummaryJson(const drogon::orm::Row &row)
{
    Json::Value summary;
    summary["requests"] = static_cast<Json::Int64>(row["requests"].as<long long>());
    summary["promptTokens"] = static_cast<Json::Int64>(row["prompt_tokens"].as<long long>());
    summary["completionTokens"] =
        static_cast<Json::Int64>(row["completion_tokens"].as<long long>());
    summary["totalTokens"] = static_cast<Json::Int64>(row["total_tokens"].as<long long>());
    summary["cacheHitTokens"] =
        static_cast<Json::Int64>(row["cache_hit_tokens"].as<long long>());
    summary["cacheMissTokens"] =
        static_cast<Json::Int64>(row["cache_miss_tokens"].as<long long>());
    return summary;
}

const char *kSummaryColumns =
    "count(*) as requests, "
    "coalesce(sum(prompt_tokens), 0) as prompt_tokens, "
    "coalesce(sum(completion_tokens), 0) as completion_tokens, "
    "coalesce(sum(total_tokens), 0) as total_tokens, "
    "coalesce(sum(cache_hit_tokens), 0) as cache_hit_tokens, "
    "coalesce(sum(cache_miss_tokens), 0) as cache_miss_tokens ";

} // namespace

Task<HttpResponsePtr> AiController::chat(HttpRequestPtr req)
{
    HttpResult result;
    const int userId = CurrentUserId(req);
    if (userId < 0)
    {
        result.setResult(ApiError_TokenInvalidOrExpired);
        co_return JsonResponse(result);
    }

    auto access = TeamService::CheckSubscriptionAccess(userId);
    if (!access.allowed)
    {
        result.setResult(ApiError_UserNotPaid, access.denyMessage);
        co_return JsonResponse(result);
    }

    if (access.hasSubscription && !access.isVendorOrAdmin)
    {
        const int teamId = TeamIdForUser(userId);
        const long long quotaTokens =
            static_cast<long long>(TokenQuotaForPlan(access.plan, access.isTrial)) +
            AddonCreditTokens(teamId);
        const long long usedTokens = MonthlyTeamTokens(userId);
        if (usedTokens >= quotaTokens)
        {
            result.setResult(ApiError_AiQuotaExceeded,
                             "本月 AI 额度已用完（已用 " + std::to_string(usedTokens / 100000) +
                                 " / " + std::to_string(quotaTokens / 100000) +
                                 " 积分），请升级套餐或购买积分包");
            result.jsondata["quota"] =
                QuotaJson(access.plan, access.isTrial, quotaTokens, usedTokens);
            co_return JsonResponse(result);
        }
    }

    const auto config = LoadAiConfig();
    if (!config.enabled)
    {
        result.setResult(ApiError_AiNotConfigured);
        co_return JsonResponse(result);
    }

    auto body = req->getJsonObject();
    if (!body)
    {
        result.setResult(ApiError_InvalidJsonFormat);
        co_return JsonResponse(result);
    }
    const auto &messages = (*body)["messages"];
    if (!messages.isArray() || messages.empty())
    {
        result.setResult(ApiError_MissingRequiredArgs, "缺少 messages");
        co_return JsonResponse(result);
    }
    if (messages.size() > 200)
    {
        result.setResult(ApiError_InvalidOperation, "对话轮次过多，请新建对话");
        co_return JsonResponse(result);
    }

    // OpenCode Go 等上游要求稳定的会话标识；按用户 + 首条用户消息生成，
    // 同一对话跨轮次保持不变，便于上游路由与提示缓存。
    std::string providerSession = "ueai-";
    {
        auto hashText = [](const std::string &text, std::size_t seed) {
            for (const unsigned char value : text)
            {
                seed ^= value;
                seed *= 1099511628211ULL;
            }
            return seed;
        };
        std::size_t seed = hashText(std::to_string(userId), 1469598103934665603ULL);
        for (const auto &message : messages)
        {
            if (!message.isObject() ||
                message.get("role", "").asString() != "user")
            {
                continue;
            }
            const auto &content = message["content"];
            seed = hashText(content.isString() ? content.asString() : std::string(), seed);
            break;
        }
        providerSession += std::to_string(seed);
    }

    const auto settings = LoadAiSettings();
    const int teamId = TeamIdForUser(userId);
    const int gateKey = AiGateKey(teamId, userId);
    const std::string plan = access.plan.empty() ? "free" : access.plan;
    // 模型不再分档：客户端要么直接点一个具体模型（来自 /api/ai/models 的
    // 开放清单），要么什么都不传走 defaultModel。modelTier 是老客户端的字段，
    // 留着接收只是为了不报错，值已经没人看了。
    // 给了具体模型就用它，但只认清单里已开放的，防止客户端塞任意模型名绕过
    // 计费。清单来源与 AiModelCatalog() 完全一致，避免「菜单里能点但请求被
    // 静默忽略」这种两头不一致。
    std::string preferredModel;
    if ((*body).isMember("model") && (*body)["model"].isString())
    {
        const std::string requested = (*body)["model"].asString();
        if (!requested.empty())
        {
            const bool openToClients =
                std::any_of(settings.models.begin(), settings.models.end(),
                            [&requested](const AiModelEntry &entry)
                            {
                                return entry.enabled && entry.id == requested;
                            });
            const bool inConfig =
                std::any_of(config.models.begin(), config.models.end(),
                            [&requested](const AiModelDef &def)
                            { return def.id == requested; });
            // 老部署没有开放清单也没配模型清单时，按默认模型名放行。
            const bool isLegacyDefault = requested == settings.defaultModel;
            const bool noCatalog = settings.models.empty() && config.models.empty();
            if (openToClients || inConfig || (noCatalog && isLegacyDefault))
            {
                preferredModel = requested;
            }
        }
    }
    // 思考档位：客户端传档位名（如「高」）或直接值（如 high），按实际发给上游的
    // model 在循环里映射成顶层 reasoning_effort；模型不支持时忽略。
    std::string requestedReasoning;
    if ((*body).isMember("reasoning") && (*body)["reasoning"].isString())
    {
        requestedReasoning = (*body)["reasoning"].asString();
    }
    // 用量日志的 model_tier 列还在，新数据统一写 model——不再有档位。
    const std::string tier = "model";
    int teamLimit = settings.teamConcurrency.count(plan)
                        ? settings.teamConcurrency.at(plan)
                        : 4;
    if (access.isTrial && settings.teamConcurrency.count("trial"))
    {
        teamLimit = settings.teamConcurrency.at("trial");
    }
    if (AiTpmExceeded(gateKey, settings.tpm))
    {
        result.setResult(ApiError_TooManyRequests,
                         "团队 AI 调用频率超限，请稍后再试");
        co_return JsonResponse(result);
    }
    AiSlot slot;
    slot.key = gateKey;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(std::max(0, settings.queueSeconds));
    while (!AiTryAcquire(gateKey, teamLimit, settings.globalConcurrency))
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            result.setResult(ApiError_TooManyRequests, "AI 服务繁忙，请稍后再试");
            co_return JsonResponse(result);
        }
        co_await drogon::sleepCoro(drogon::app().getLoop(), 0.2);
    }
    slot.held = true;

    std::string upstreamError;
    auto upstreams = LoadAiUpstreams(teamId, upstreamError);
    if (upstreams.empty())
    {
        result.setResult(ApiError_AiNotConfigured,
                         upstreamError.empty() ? "AI 服务未配置" : upstreamError);
        co_return JsonResponse(result);
    }

    Json::Value base;
    base["messages"] = messages;
    base["stream"] = false;
    base["temperature"] = 0.2;
    if ((*body).isMember("tools") && (*body)["tools"].isArray())
    {
        base["tools"] = (*body)["tools"];
    }
    if ((*body).isMember("tool_choice"))
    {
        base["tool_choice"] = (*body)["tool_choice"];
    }
    if ((*body).isMember("temperature") && (*body)["temperature"].isNumeric())
    {
        const double temperature = (*body)["temperature"].asDouble();
        if (temperature >= 0.0 && temperature <= 2.0)
        {
            base["temperature"] = temperature;
        }
    }
    if (config.maxTokens > 0)
    {
        base["max_tokens"] = config.maxTokens;
    }

    std::string lastMessage;
    for (const auto &upstreamConfig : upstreams)
    {
        // 指定了模型：只发给声明能承载它的上游；同一模型多上游时按 priority
        // 顺序取第一个能用的，前面的失败（限流/额度）自动落到下一个。
        if (!preferredModel.empty() && !upstreamConfig.supports(preferredModel))
        {
            if (lastMessage.empty())
            {
                lastMessage = "没有上游能承载模型 " + preferredModel;
            }
            continue;
        }
        const std::string model =
            preferredModel.empty()
                ? AiDefaultModelFor(upstreamConfig, settings, config.model)
                : preferredModel;
        if (model.empty())
        {
            lastMessage = "上游未配置模型";
            continue;
        }
        Json::Value upstream = base;
        upstream["model"] = model;
        if (!requestedReasoning.empty())
        {
            const std::string effort =
                AiResolveReasoningEffort(model, requestedReasoning);
            if (!effort.empty())
            {
                upstream["reasoning_effort"] = effort;
            }
        }

        std::string path;
        auto client = ClientFor(upstreamConfig.baseUrl, path);
        auto upstreamReq = HttpRequest::newHttpJsonRequest(upstream);
        upstreamReq->setMethod(Post);
        upstreamReq->setPath(path);
        upstreamReq->addHeader("Authorization", "Bearer " + upstreamConfig.apiKey);
        upstreamReq->addHeader("Accept", "application/json");
        upstreamReq->addHeader("User-Agent", "UEAI-Studio/0.2.0");
        upstreamReq->addHeader("x-opencode-session", providerSession);

        HttpResponsePtr response;
        try
        {
            response = co_await client->sendRequestCoro(upstreamReq, config.timeoutSec);
        }
        catch (const std::exception &e)
        {
            LOG_ERROR << "AI 模型请求异常 [" << upstreamConfig.name << "]: " << e.what();
            lastMessage = "AI 模型请求失败：" + std::string(e.what());
            continue;
        }
        if (!response)
        {
            lastMessage = "AI 模型没有返回结果";
            continue;
        }

        Json::Value payload;
        if (!ParseJson(response->body(), payload))
        {
            LOG_WARN << "AI 上游返回非 JSON [" << upstreamConfig.name << "] HTTP "
                     << response->statusCode() << " body="
                     << response->body().substr(0, 500);
            lastMessage = "AI 模型返回了非 JSON 数据（HTTP " +
                          std::to_string(response->statusCode()) + "）";
            continue;
        }
        if (response->statusCode() < 200 || response->statusCode() >= 300 ||
            !payload.isMember("choices"))
        {
            const std::string message = ProviderMessage(payload);
            lastMessage = message.empty()
                              ? "AI 模型调用失败（HTTP " +
                                    std::to_string(response->statusCode()) + "）"
                              : message;
            LOG_WARN << "AI 上游失败，尝试下一个 [" << upstreamConfig.name
                     << "]: " << lastMessage;
            continue;
        }

        TokenUsage usage;
        if (ExtractUsage(payload, usage))
        {
            if (usage.model.empty())
            {
                usage.model = model;
            }
            RecordUsage(userId, usage, upstreamConfig, tier);
            AiRecordTpm(gateKey, usage.totalTokens);
        }

        result.jsondata = payload;
        result.setResult(ApiError_Success);
        co_return JsonResponse(result);
    }

    result.setResult(ApiError_AiProviderError,
                     lastMessage.empty() ? "AI 模型调用失败" : lastMessage);
    co_return JsonResponse(result);
}

// 客户端拉可选模型清单：不按套餐过滤，用户想用哪个自己选，倍率照实扣。
Task<HttpResponsePtr> AiController::models(HttpRequestPtr req)
{
    HttpResult result;
    const int userId = CurrentUserId(req);
    if (userId < 0)
    {
        result.setResult(ApiError_TokenInvalidOrExpired);
        co_return JsonResponse(result);
    }
    const bool canEdit = CanEditModels(userId);
    result.jsondata["canEdit"] = canEdit;
    result.jsondata["models"] = AiCatalogForUser(AiModelCatalog(), canEdit);
    if (canEdit)
    {
        // 价目表与基准单价只服务于管理端的「上游目录」预填与「单价 → 倍率」折算，
        // 普通用户不需要，也就不下发。
        result.jsondata["priceTable"] = AiPriceTable();
        // 基准单价（元 / 百万 tokens）：前端用它把「单价 → 倍率」即时折算给管理员看，
        // 落库仍由服务端算，避免前后端口径漂移。
        result.jsondata["basePricePerMillion"] = kAiBasePricePerMillion;
    }
    result.setResult(ApiError_Success);
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::modelsSave(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    if (!body)
    {
        result.setResult(ApiError_InvalidJsonFormat);
        co_return JsonResponse(result);
    }
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        AiSettings settings = LoadAiSettings();
        if (body->isMember("models"))
        {
            settings.models = ParseModelEntries((*body)["models"]);
        }
        else
        {
            settings.models.clear();
        }
        Json::StreamWriterBuilder builder;
        builder["indentation"] = "";
        const std::string text = Json::writeString(builder, AiSettingsToJson(settings));
        db->execSqlSync(
            "insert into ai_setting (id, data, updated_at) values (1, $1::jsonb, now()) "
            "on conflict (id) do update set data = excluded.data, updated_at = now()",
            text);
        InvalidateAiSettings();
        const bool canEdit = CanEditModels(CurrentUserId(req));
        result.jsondata["canEdit"] = canEdit;
        result.jsondata["models"] = AiCatalogForUser(AiModelCatalog(), canEdit);
        if (canEdit)
        {
            result.jsondata["priceTable"] = AiPriceTable();
            result.jsondata["basePricePerMillion"] = kAiBasePricePerMillion;
        }
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "保存模型清单失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::usage(HttpRequestPtr req)
{
    HttpResult result;
    const int userId = CurrentUserId(req);
    if (userId < 0)
    {
        result.setResult(ApiError_TokenInvalidOrExpired);
        co_return JsonResponse(result);
    }

    std::string month = req->getParameter("month");
    if (!month.empty() && !ValidMonth(month))
    {
        result.setResult(ApiError_MissingRequiredArgs, "month 格式应为 YYYY-MM");
        co_return JsonResponse(result);
    }

    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }

    try
    {
        auto nowRows = db->execSqlSync(
            "select to_char(now() at time zone 'Asia/Shanghai', 'YYYY-MM') as month");
        const std::string currentMonth =
            nowRows.empty() ? "" : nowRows[0]["month"].as<std::string>();
        if (month.empty())
        {
            month = currentMonth;
        }

        const std::string bounds =
            " and created_at >= (to_date($2 || '-01', 'YYYY-MM-DD')::timestamp "
            "                    at time zone 'Asia/Shanghai')"
            " and created_at < ((to_date($2 || '-01', 'YYYY-MM-DD') + interval '1 month')::timestamp "
            "                   at time zone 'Asia/Shanghai')";

        auto selfRows = db->execSqlSync(
            std::string("select ") + kSummaryColumns +
                "from ai_usage_log where user_id = $1" + bounds,
            userId, month);
        result.jsondata["month"] = month;
        result.jsondata["self"] =
            selfRows.empty() ? Json::Value(Json::objectValue) : UsageSummaryJson(selfRows[0]);

        auto memberRows = db->execSqlSync(
            "select tm.team_id, r.code as role_code, "
            "       exists(select 1 from user_system_role usr "
            "              join role sr on sr.id = usr.role_id "
            "              where usr.user_id = $1 and sr.code = 'super_admin') as is_super_admin "
            "from team_member tm "
            "join role r on r.id = tm.role_id "
            "where tm.user_id = $1 and tm.status = 1 "
            "order by tm.team_id limit 1",
            userId);
        if (memberRows.empty())
        {
            result.jsondata["teamId"] = Json::Value(Json::nullValue);
            result.setResult(ApiError_Success);
            co_return JsonResponse(result);
        }

        const int teamId = memberRows[0]["team_id"].as<int>();
        const std::string roleCode = memberRows[0]["role_code"].as<std::string>();
        const bool isSuperAdmin = memberRows[0]["is_super_admin"].as<bool>();
        result.jsondata["teamId"] = teamId;

        if (month == currentMonth)
        {
            // 已用积分必须按模型倍率加权，否则客户端只能拿裸 tokens 折算，
            // 混用高倍率模型时会明显偏低（倍率 4 的模型差 4 倍）。
            // 这条路对所有账号都算一遍：厂商/管理员没有 quota，但「已用」照样要准。
            const long long usedTokens = MonthlyTeamTokens(userId);
            result.jsondata["usedTokens"] = static_cast<Json::Int64>(usedTokens);
            result.jsondata["usedCredits"] =
                static_cast<double>(usedTokens) / kCreditsUnit;

            auto access = TeamService::CheckSubscriptionAccess(userId);
            if (access.hasSubscription && !access.isVendorOrAdmin)
            {
                const long long quotaTokens =
                    static_cast<long long>(TokenQuotaForPlan(access.plan, access.isTrial)) +
                    AddonCreditTokens(teamId);
                Json::Value quota =
                    QuotaJson(access.plan, access.isTrial, quotaTokens, usedTokens);
                // QuotaJson 里是整数除法，1 积分以内的小数会丢；这里给精度版，
                // 让前端用量数字与 usedCredits 完全一致。
                quota["usedCredits"] = static_cast<double>(usedTokens) / kCreditsUnit;
                quota["remainingCredits"] =
                    static_cast<double>(std::max<long long>(0, quotaTokens - usedTokens)) /
                    kCreditsUnit;
                result.jsondata["quota"] = quota;
            }
        }

        if (roleCode != "team_admin" && !isSuperAdmin)
        {
            result.setResult(ApiError_Success);
            co_return JsonResponse(result);
        }

        auto teamRows = db->execSqlSync(
            std::string("select ") + kSummaryColumns +
                "from ai_usage_log where team_id = $1" + bounds,
            teamId, month);
        result.jsondata["team"] =
            teamRows.empty() ? Json::Value(Json::objectValue) : UsageSummaryJson(teamRows[0]);

        auto rows = db->execSqlSync(
            std::string("select l.user_id, u.name, u.nick_name, ") + kSummaryColumns +
                "from ai_usage_log l "
                "join \"user\" u on u.id = l.user_id "
                "where l.team_id = $1"
                "  and l.created_at >= (to_date($2 || '-01', 'YYYY-MM-DD')::timestamp "
                "                       at time zone 'Asia/Shanghai')"
                "  and l.created_at < ((to_date($2 || '-01', 'YYYY-MM-DD') + interval '1 month')::timestamp "
                "                      at time zone 'Asia/Shanghai') "
                "group by l.user_id, u.name, u.nick_name "
                "order by total_tokens desc",
            teamId, month);

        Json::Value members(Json::arrayValue);
        for (const auto &row : rows)
        {
            auto item = UsageSummaryJson(row);
            item["userId"] = row["user_id"].as<int>();
            item["name"] = row["name"].as<std::string>();
            item["nickName"] = row["nick_name"].isNull() ? "" : row["nick_name"].as<std::string>();
            members.append(item);
        }
        result.jsondata["members"] = members;

        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AI 用量查询失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

// ---------------------------------------------------------------- AI 服务管理

namespace
{
const char *kMonthStartSql =
    "(date_trunc('month', now() at time zone 'Asia/Shanghai') "
    " at time zone 'Asia/Shanghai')";
const char *kMonthEndSql =
    "((date_trunc('month', now() at time zone 'Asia/Shanghai') "
    "  + interval '1 month') at time zone 'Asia/Shanghai')";

Json::Value UpstreamAdminJson(const drogon::orm::Row &row)
{
    Json::Value item;
    item["id"] = static_cast<Json::Int64>(row["id"].as<long long>());
    item["name"] = row["name"].as<std::string>();
    item["kind"] = row["kind"].isNull() ? "plan" : row["kind"].as<std::string>();
    item["baseUrl"] = row["base_url"].as<std::string>();
    item["keyHint"] = row["key_hint"].isNull() ? "" : row["key_hint"].as<std::string>();
    item["modelStandard"] = row["model_standard"].isNull()
                                ? "" : row["model_standard"].as<std::string>();
    item["modelFlagship"] = row["model_flagship"].isNull()
                                ? "" : row["model_flagship"].as<std::string>();
    item["priority"] = row["priority"].as<int>();
    item["enabled"] = row["enabled"].as<bool>();
    item["monthlyBudget"] =
        static_cast<Json::Int64>(row["monthly_budget"].as<long long>());
    const auto ids = ParseModelIds(
        row["supported_models"].isNull()
            ? "" : row["supported_models"].as<std::string>());
    Json::Value models(Json::arrayValue);
    for (const auto &id : ids)
    {
        models.append(id);
    }
    item["supportedModels"] = models;
    return item;
}

bool ValidBaseUrl(const std::string &url)
{
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}
} // namespace

Task<HttpResponsePtr> AiController::adminOverview(HttpRequestPtr req)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        const auto settings = LoadAiSettings();
        auto totals = db->execSqlSync(
            std::string("select count(*) as requests, "
                        "coalesce(sum(prompt_tokens),0) as prompt_tokens, "
                        "coalesce(sum(completion_tokens),0) as completion_tokens, "
                        "coalesce(sum(total_tokens),0) as total_tokens, "
                        "coalesce(sum(cache_hit_tokens),0) as cache_hit_tokens "
                        "from ai_usage_log where created_at >= ") +
            kMonthStartSql + " and created_at < " + kMonthEndSql +
            " and (provider_kind is null or provider_kind <> 'byok')");
        Json::Value summary(Json::objectValue);
        if (!totals.empty())
        {
            summary["requests"] =
                static_cast<Json::Int64>(totals[0]["requests"].as<long long>());
            summary["promptTokens"] =
                static_cast<Json::Int64>(totals[0]["prompt_tokens"].as<long long>());
            summary["completionTokens"] =
                static_cast<Json::Int64>(totals[0]["completion_tokens"].as<long long>());
            summary["totalTokens"] =
                static_cast<Json::Int64>(totals[0]["total_tokens"].as<long long>());
            summary["cacheHitTokens"] =
                static_cast<Json::Int64>(totals[0]["cache_hit_tokens"].as<long long>());
        }

        auto models = db->execSqlSync(
            std::string("select model, coalesce(sum(total_tokens),0) as used "
                        "from ai_usage_log where created_at >= ") +
            kMonthStartSql + " and created_at < " + kMonthEndSql +
            " and (provider_kind is null or provider_kind <> 'byok') "
            " group by model");
        long long weighted = 0;
        for (const auto &row : models)
        {
            const std::string model =
                row["model"].isNull() ? "" : row["model"].as<std::string>();
            weighted += static_cast<long long>(
                row["used"].as<long long>() * ModelMultiplierFor(model) + 0.5);
        }
        summary["usedCredits"] = static_cast<Json::Int64>(weighted / 100000);

        Json::Value upstreams(Json::arrayValue);
        auto rows = db->execSqlSync(
            "select id, name, kind, base_url, key_hint, model_standard, "
            "       model_flagship, priority, enabled, monthly_budget, "
            "       supported_models::text as supported_models "
            "from ai_upstream order by priority, id");
        for (const auto &row : rows)
        {
            upstreams.append(UpstreamAdminJson(row));
        }

        int active = 0;
        {
            std::lock_guard<std::mutex> lock(g_aiGate.mutex);
            active = g_aiGate.globalActive;
        }
        result.jsondata["totals"] = summary;
        result.jsondata["upstreams"] = upstreams;
        result.jsondata["settings"] = AiAdminSettingsJson(settings);
        result.jsondata["concurrency"]["active"] = active;
        result.jsondata["concurrency"]["limit"] = settings.globalConcurrency;
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "AI 管理概览查询失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminSettings(HttpRequestPtr req)
{
    HttpResult result;
    result.jsondata = AiAdminSettingsJson(LoadAiSettings());
    result.setResult(ApiError_Success);
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminSaveSettings(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    if (!body)
    {
        result.setResult(ApiError_InvalidJsonFormat);
        co_return JsonResponse(result);
    }
    const AiSettings settings = ParseAiSettings(*body);
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        Json::StreamWriterBuilder builder;
        builder["indentation"] = "";
        const std::string text = Json::writeString(builder, AiSettingsToJson(settings));
        db->execSqlSync(
            "insert into ai_setting (id, data, updated_at) values (1, $1::jsonb, now()) "
            "on conflict (id) do update set data = excluded.data, updated_at = now()",
            text);
        InvalidateAiSettings();
        result.jsondata = AiAdminSettingsJson(settings);
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "保存 AI 设置失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminUpstreams(HttpRequestPtr req)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        Json::Value items(Json::arrayValue);
        auto rows = db->execSqlSync(
            "select id, name, kind, base_url, key_hint, model_standard, "
            "       model_flagship, priority, enabled, monthly_budget, "
            "       supported_models::text as supported_models "
            "from ai_upstream order by priority, id");
        for (const auto &row : rows)
        {
            items.append(UpstreamAdminJson(row));
        }
        result.jsondata["items"] = items;
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "读取 AI 上游失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminSaveUpstream(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    if (!body)
    {
        result.setResult(ApiError_InvalidJsonFormat);
        co_return JsonResponse(result);
    }
    const int id = body->get("id", 0).asInt();
    const std::string name = body->get("name", "").asString();
    const std::string kind = body->get("kind", "plan").asString();
    const std::string baseUrl = body->get("baseUrl", "").asString();
    const std::string apiKey = body->get("apiKey", "").asString();
    const std::string modelStandard = body->get("modelStandard", "").asString();
    const std::string modelFlagship = body->get("modelFlagship", "").asString();
    const int priority = std::clamp(body->get("priority", 100).asInt(), 1, 999);
    const bool enabled = body->get("enabled", true).asBool();
    const long long monthlyBudget =
        std::max<long long>(0, body->get("monthlyBudget", 0).asInt64());
    // supportedModels：该上游能承载哪些模型。前端传数组；老客户端不传时
    // 保持原值不动（传空数组才表示「清空，回落到两档模型」）。
    bool hasSupported = false;
    std::vector<std::string> supportedModels;
    if (body->isMember("supportedModels") && (*body)["supportedModels"].isArray())
    {
        hasSupported = true;
        for (const auto &item : (*body)["supportedModels"])
        {
            if (!item.isString())
            {
                continue;
            }
            const std::string id = item.asString();
            if (id.empty() ||
                std::find(supportedModels.begin(), supportedModels.end(), id) !=
                    supportedModels.end())
            {
                continue;
            }
            supportedModels.push_back(id);
        }
        if (supportedModels.size() > 200)
        {
            result.setResult(ApiError_InvalidOperation,
                             "单个上游最多承载 200 个模型");
            co_return JsonResponse(result);
        }
    }
    if (name.empty() || !ValidBaseUrl(baseUrl))
    {
        result.setResult(ApiError_MissingRequiredArgs, "名称和 http(s) 地址必填");
        co_return JsonResponse(result);
    }
    if (kind != "plan" && kind != "payg")
    {
        result.setResult(ApiError_InvalidOperation, "上游类型只能是 plan 或 payg");
        co_return JsonResponse(result);
    }
    if (id <= 0 && apiKey.empty())
    {
        result.setResult(ApiError_MissingRequiredArgs, "新增上游必须填写 API Key");
        co_return JsonResponse(result);
    }
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    std::string keyEnc;
    std::string keyHint;
    if (!apiKey.empty())
    {
        std::string secret;
        std::string error;
        if (!LoadAiSecret(secret, error))
        {
            result.setResult(ApiError_InvalidOperation, error);
            co_return JsonResponse(result);
        }
        keyEnc = EncryptAiKey(apiKey, secret);
        if (keyEnc.empty())
        {
            result.setResult(ApiError_InternalError, "加密 API Key 失败");
            co_return JsonResponse(result);
        }
        keyHint = MaskAiKey(apiKey);
    }
    try
    {
        long long savedId = id;
        if (id > 0)
        {
            // 没传 supportedModels 时保持库里原值（空字符串走 case 分支），
            // 避免老客户端只改预算就把承载清单清空了。
            const std::string supportedText =
                hasSupported ? ModelIdsToJson(supportedModels) : std::string();
            if (keyEnc.empty())
            {
                db->execSqlSync(
                    "update ai_upstream set name=$1, kind=$2, base_url=$3, "
                    " model_standard=$4, model_flagship=$5, priority=$6, "
                    " enabled=$7, monthly_budget=$8, "
                    " supported_models = case when $9::text = '' then supported_models "
                    "                         else $9::jsonb end, "
                    " updated_at=now() where id=$10::bigint",
                    name, kind, baseUrl, modelStandard, modelFlagship, priority,
                    enabled, monthlyBudget, supportedText,
                    static_cast<long long>(id));
            }
            else
            {
                db->execSqlSync(
                    "update ai_upstream set name=$1, kind=$2, base_url=$3, "
                    " model_standard=$4, model_flagship=$5, priority=$6, "
                    " enabled=$7, monthly_budget=$8, "
                    " supported_models = case when $9::text = '' then supported_models "
                    "                         else $9::jsonb end, "
                    " api_key_enc=$10, key_hint=$11, "
                    " updated_at=now() where id=$12::bigint",
                    name, kind, baseUrl, modelStandard, modelFlagship, priority,
                    enabled, monthlyBudget, supportedText, keyEnc, keyHint,
                    static_cast<long long>(id));
            }
        }
        else
        {
            const std::string supportedText = ModelIdsToJson(supportedModels);
            auto rows = db->execSqlSync(
                "insert into ai_upstream (name, kind, base_url, api_key_enc, key_hint, "
                " model_standard, model_flagship, priority, enabled, monthly_budget, "
                " supported_models) "
                "values ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11::jsonb) returning id",
                name, kind, baseUrl, keyEnc, keyHint, modelStandard, modelFlagship,
                priority, enabled, monthlyBudget, supportedText);
            if (!rows.empty())
            {
                savedId = rows[0]["id"].as<long long>();
            }
        }
        result.jsondata["id"] = static_cast<Json::Int64>(savedId);
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "保存 AI 上游失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminDeleteUpstream(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    const int id = body ? body->get("id", 0).asInt() : 0;
    if (id <= 0)
    {
        result.setResult(ApiError_MissingRequiredArgs, "缺少上游 id");
        co_return JsonResponse(result);
    }
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        db->execSqlSync("delete from ai_upstream where id = $1::bigint",
                        static_cast<long long>(id));
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "删除 AI 上游失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

// 读取上游模型广场的 model id 列表，供管理端下拉选用。
// 上游若不是 OpenAI 兼容的 /models（例如 TokenHub 只读控制台），
// 这里返回明确的失败原因，管理端仍可手填，不回退成沉默的空列表。
Task<HttpResponsePtr> AiController::adminUpstreamModels(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    if (!body)
    {
        result.setResult(ApiError_InvalidJsonFormat);
        co_return JsonResponse(result);
    }

    // 三种来源：临时填写的地址 + Key（先试后存），或库里已保存的上游 id，
    // 或企业自带 Key 的 teamId（复用同一条读取逻辑，省得让管理员再抄一遍 Key）。
    std::string baseUrl = body->get("baseUrl", "").asString();
    std::string apiKey = body->get("apiKey", "").asString();
    const int upstreamId = body->get("id", 0).asInt();
    const int byokTeamId = body->get("teamId", 0).asInt();

    auto db = drogon::app().getDbClient();
    if (db && upstreamId > 0 && (apiKey.empty() || baseUrl.empty()))
    {
        try
        {
            auto rows = db->execSqlSync(
                "select base_url, api_key_enc from ai_upstream where id = $1::bigint",
                static_cast<long long>(upstreamId));
            if (!rows.empty())
            {
                if (baseUrl.empty())
                {
                    baseUrl = rows[0]["base_url"].as<std::string>();
                }
                if (apiKey.empty())
                {
                    const std::string stored = rows[0]["api_key_enc"].as<std::string>();
                    std::string secret;
                    std::string secretError;
                    if (IsEncryptedAiKey(stored))
                    {
                        if (!LoadAiSecret(secret, secretError) ||
                            !DecryptAiKey(stored, secret, apiKey))
                        {
                            result.setResult(ApiError_InvalidOperation,
                                             "上游 Key 无法解密，请重新填写");
                            co_return JsonResponse(result);
                        }
                    }
                    else
                    {
                        apiKey = stored;
                    }
                }
            }
        }
        catch (const drogon::orm::DrogonDbException &e)
        {
            LOG_ERROR << "读取上游配置失败: " << e.base().what();
            result.setResult(ApiError_DatabaseError);
            co_return JsonResponse(result);
        }
    }

    if (db && upstreamId <= 0 && byokTeamId > 0 && (apiKey.empty() || baseUrl.empty()))
    {
        try
        {
            auto rows = db->execSqlSync(
                "select base_url, api_key_enc from team_ai_provider where team_id = $1",
                byokTeamId);
            if (!rows.empty())
            {
                if (baseUrl.empty())
                {
                    baseUrl = rows[0]["base_url"].as<std::string>();
                }
                if (apiKey.empty())
                {
                    const std::string stored = rows[0]["api_key_enc"].as<std::string>();
                    std::string secret;
                    std::string secretError;
                    if (IsEncryptedAiKey(stored))
                    {
                        if (!LoadAiSecret(secret, secretError) ||
                            !DecryptAiKey(stored, secret, apiKey))
                        {
                            result.setResult(ApiError_InvalidOperation,
                                             "企业 Key 无法解密，请重新填写");
                            co_return JsonResponse(result);
                        }
                    }
                    else
                    {
                        apiKey = stored;
                    }
                }
            }
        }
        catch (const drogon::orm::DrogonDbException &e)
        {
            LOG_ERROR << "读取企业 AI 配置失败: " << e.base().what();
            result.setResult(ApiError_DatabaseError);
            co_return JsonResponse(result);
        }
    }

    if (baseUrl.empty() || !ValidBaseUrl(baseUrl))
    {
        result.setResult(ApiError_MissingRequiredArgs, "请先填写 http(s) 地址");
        co_return JsonResponse(result);
    }
    if (apiKey.empty())
    {
        result.setResult(ApiError_MissingRequiredArgs, "请先填写 API Key");
        co_return JsonResponse(result);
    }

    // /chat/completions 的兄弟端点就是 /models：去掉尾部路径拼回去。
    std::string path;
    auto client = ClientFor(baseUrl, path);
    std::string modelsPath = path;
    const std::string suffix = "/chat/completions";
    if (modelsPath.size() >= suffix.size() &&
        modelsPath.compare(modelsPath.size() - suffix.size(), suffix.size(), suffix) == 0)
    {
        modelsPath.erase(modelsPath.size() - suffix.size());
    }
    modelsPath += "/models";

    auto upstreamReq = HttpRequest::newHttpRequest();
    upstreamReq->setMethod(Get);
    upstreamReq->setPath(modelsPath);
    upstreamReq->addHeader("Authorization", "Bearer " + apiKey);
    upstreamReq->addHeader("Accept", "application/json");

    // 展示给管理端的完整地址：host 部分 + 刚才请求的 path（modelsPath 已含版本前缀）。
    std::string endpoint;
    {
        const auto schemeEnd = baseUrl.find("://");
        const size_t hostStart = schemeEnd == std::string::npos ? 0 : schemeEnd + 3;
        const auto slashAfterHost = baseUrl.find('/', hostStart);
        endpoint = (slashAfterHost == std::string::npos
                        ? baseUrl
                        : baseUrl.substr(0, slashAfterHost)) +
                   modelsPath;
    }

    HttpResponsePtr response;
    try
    {
        response = co_await client->sendRequestCoro(upstreamReq, 20.0);
    }
    catch (const std::exception &e)
    {
        result.setResult(ApiError_AiProviderError,
                         "读取模型列表失败：" + std::string(e.what()));
        co_return JsonResponse(result);
    }
    if (!response)
    {
        result.setResult(ApiError_AiProviderError, "读取模型列表失败：上游没有返回结果");
        co_return JsonResponse(result);
    }

    const int status = response->statusCode();
    Json::Value payload;
    if (!ParseJson(response->body(), payload))
    {
        // 上游不提供 /models 是常见情况，如实说明而不是返回空列表。
        result.setResult(ApiError_AiProviderError,
                         "该上游没有可读的模型列表（HTTP " + std::to_string(status) +
                             "），请按控制台模型广场手填模型 ID");
        co_return JsonResponse(result);
    }
    if (status == 401 || status == 403)
    {
        result.setResult(ApiError_AiProviderError,
                         "API Key 无效或无权限读取模型列表（HTTP " +
                             std::to_string(status) + "）");
        co_return JsonResponse(result);
    }
    if (status == 404 || status == 405 || status == 501)
    {
        // 不少厂商只开放 /chat/completions，不开放 /models。
        // 这里必须是可执行提示，不能只把上游的 "not found" 原样透传给用户。
        result.setResult(ApiError_AiProviderError,
                         "该上游没有可读的模型列表（HTTP " + std::to_string(status) +
                             "），请按控制台模型广场手填模型 ID");
        co_return JsonResponse(result);
    }
    if (status < 200 || status >= 300)
    {
        const std::string message = ProviderMessage(payload);
        result.setResult(ApiError_AiProviderError,
                         message.empty()
                             ? "读取模型列表失败（HTTP " + std::to_string(status) + "）"
                             : message);
        co_return JsonResponse(result);
    }

    // OpenAI 兼容：{data:[{id:...}]}；也兼容直接给数组或 {models:[...]}。
    const Json::Value *list = nullptr;
    if (payload.isArray())
    {
        list = &payload;
    }
    else if (payload.isMember("data") && payload["data"].isArray())
    {
        list = &payload["data"];
    }
    else if (payload.isMember("models") && payload["models"].isArray())
    {
        list = &payload["models"];
    }

    Json::Value items(Json::arrayValue);
    if (list)
    {
        for (const auto &entry : *list)
        {
            std::string id;
            if (entry.isString())
            {
                id = entry.asString();
            }
            else if (entry.isObject())
            {
                if (entry.isMember("id") && entry["id"].isString())
                {
                    id = entry["id"].asString();
                }
                else if (entry.isMember("name") && entry["name"].isString())
                {
                    id = entry["name"].asString();
                }
            }
            if (id.empty())
            {
                continue;
            }
            Json::Value item;
            item["id"] = id;
            if (entry.isObject())
            {
                if (entry.isMember("owned_by") && entry["owned_by"].isString())
                {
                    item["ownedBy"] = entry["owned_by"].asString();
                }
                if (entry.isMember("display_name") && entry["display_name"].isString())
                {
                    item["displayName"] = entry["display_name"].asString();
                }
            }
            items.append(item);
        }
    }
    if (items.empty())
    {
        result.setResult(ApiError_AiProviderError,
                         "上游返回的模型列表为空，请在控制台确认该 Key 可访问的模型");
        co_return JsonResponse(result);
    }

    result.jsondata["items"] = items;
    result.jsondata["endpoint"] = endpoint;
    result.setResult(ApiError_Success);
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminTeams(HttpRequestPtr req)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        auto rows = db->execSqlSync(
            std::string(
                "select t.id, t.name, coalesce(t.is_vendor, false) as is_vendor, "
                "  (select count(*) from team_member tm where tm.team_id=t.id and tm.status=1) as members, "
                "  s.plan, coalesce(s.is_trial,false) as is_trial, "
                "  to_char(s.end_date,'YYYY-MM-DD') as end_date, "
                "  (select coalesce(sum(u.total_tokens),0) from ai_usage_log u "
                "    where u.team_id=t.id and u.created_at >= ") + kMonthStartSql +
                " and u.created_at < " + kMonthEndSql + ") as used_tokens, "
                "  exists(select 1 from team_ai_provider p where p.team_id=t.id and p.enabled) as byok, "
                "  coalesce((select p.key_hint from team_ai_provider p where p.team_id=t.id),'') as key_hint, "
                "  coalesce((select p.name from team_ai_provider p where p.team_id=t.id),'') as byok_name, "
                "  coalesce((select p.supported_models::text from team_ai_provider p where p.team_id=t.id),'[]') as byok_models "
                "from team t "
                "left join lateral (select plan,is_trial,end_date from team_subscription ts "
                "  where ts.team_id=t.id and ts.status=1 and ts.product='ueaicad' "
                "  order by ts.end_date desc limit 1) s on true "
                "where t.status=1 order by used_tokens desc, t.id limit 200");
        Json::Value items(Json::arrayValue);
        for (const auto &row : rows)
        {
            const bool isVendor = row["is_vendor"].as<bool>();
            // 厂商团队没有 team_subscription 记录，但全体成员自动享最高权益
            // （见 TeamService::CheckSubscriptionAccess），套餐按旗舰版展示、无限期。
            const std::string plan =
                isVendor ? "max" : (row["plan"].isNull() ? "free" : row["plan"].as<std::string>());
            const bool trial = isVendor ? false : row["is_trial"].as<bool>();
            const long long used = row["used_tokens"].as<long long>();
            // 厂商团队不参与月度额度闸门，不展示额度与「额度用完」状态。
            const long long quota = isVendor ? 0 : TokenQuotaForPlan(plan, trial);
            Json::Value item;
            item["teamId"] = row["id"].as<int>();
            item["name"] = row["name"].as<std::string>();
            item["members"] = row["members"].as<int>();
            item["plan"] = plan;
            item["trial"] = trial;
            item["endDate"] = isVendor ? "无限期"
                                       : (row["end_date"].isNull() ? "" : row["end_date"].as<std::string>());
            item["usedTokens"] = static_cast<Json::Int64>(used);
            item["monthlyTokens"] = static_cast<Json::Int64>(quota);
            item["usedCredits"] = static_cast<Json::Int64>(used / 100000);
            item["monthlyCredits"] = static_cast<Json::Int64>(quota / 100000);
            item["byok"] = row["byok"].as<bool>();
            item["keyHint"] = row["key_hint"].as<std::string>();
            item["byokName"] = row["byok_name"].as<std::string>();
            Json::Value byokModels(Json::arrayValue);
            for (const auto &id : ParseModelIds(row["byok_models"].as<std::string>()))
            {
                byokModels.append(id);
            }
            item["supportedModels"] = byokModels;
            item["source"] = row["byok"].as<bool>() ? "byok" : "platform";
            item["status"] = (quota > 0 && used >= quota) ? "exhausted" : "ok";
            items.append(item);
        }
        result.jsondata["items"] = items;
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "读取企业 AI 列表失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminBindByok(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    if (!body)
    {
        result.setResult(ApiError_InvalidJsonFormat);
        co_return JsonResponse(result);
    }
    const int teamId = body->get("teamId", 0).asInt();
    const std::string name = body->get("name", "").asString();
    const std::string baseUrl = body->get("baseUrl", "").asString();
    const std::string apiKey = body->get("apiKey", "").asString();
    const std::string modelStandard = body->get("modelStandard", "").asString();
    const std::string modelFlagship = body->get("modelFlagship", "").asString();
    // 企业自带的 Key 也一样按「承载模型清单」走，不再分标准/旗舰两档。
    std::vector<std::string> supportedModels;
    bool hasSupported = false;
    if (body->isMember("supportedModels") && (*body)["supportedModels"].isArray())
    {
        hasSupported = true;
        for (const auto &item : (*body)["supportedModels"])
        {
            if (!item.isString()) continue;
            const std::string id = item.asString();
            if (id.empty()) continue;
            if (std::find(supportedModels.begin(), supportedModels.end(), id) !=
                supportedModels.end())
            {
                continue;
            }
            supportedModels.push_back(id);
        }
        if (supportedModels.size() > 200)
        {
            result.setResult(ApiError_InvalidOperation, "单个上游最多承载 200 个模型");
            co_return JsonResponse(result);
        }
    }
    const std::string supportedText =
        hasSupported ? ModelIdsToJson(supportedModels) : std::string();
    // 新建行不能把空串塞给 jsonb（''::jsonb 会直接抛 22P02），空串在这里转成 '[]'。
    const std::string supportedInsert =
        supportedText.empty() ? std::string("[]") : supportedText;
    const bool enabled = body->get("enabled", true).asBool();
    if (teamId <= 0 || !ValidBaseUrl(baseUrl))
    {
        result.setResult(ApiError_MissingRequiredArgs, "企业团队和 http(s) 地址必填");
        co_return JsonResponse(result);
    }
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        auto team = db->execSqlSync("select 1 from team where id = $1 and status = 1", teamId);
        if (team.empty())
        {
            result.setResult(ApiError_TeamNotFound);
            co_return JsonResponse(result);
        }
        auto existing = db->execSqlSync(
            "select 1 from team_ai_provider where team_id = $1", teamId);
        if (existing.empty() && apiKey.empty())
        {
            result.setResult(ApiError_MissingRequiredArgs, "首次绑定必须填写 API Key");
            co_return JsonResponse(result);
        }
        std::string keyEnc;
        std::string keyHint;
        if (!apiKey.empty())
        {
            std::string secret;
            std::string error;
            if (!LoadAiSecret(secret, error))
            {
                result.setResult(ApiError_InvalidOperation, error);
                co_return JsonResponse(result);
            }
            keyEnc = EncryptAiKey(apiKey, secret);
            if (keyEnc.empty())
            {
                result.setResult(ApiError_InternalError, "加密 API Key 失败");
                co_return JsonResponse(result);
            }
            keyHint = MaskAiKey(apiKey);
        }
        if (existing.empty())
        {
            db->execSqlSync(
                "insert into team_ai_provider (team_id, name, base_url, api_key_enc, "
                " key_hint, model_standard, model_flagship, supported_models, enabled) "
                "values ($1,$2,$3,$4,$5,$6,$7,$8::jsonb,$9)",
                teamId, name, baseUrl, keyEnc, keyHint, modelStandard, modelFlagship,
                supportedInsert, enabled);
        }
        else if (keyEnc.empty())
        {
            db->execSqlSync(
                "update team_ai_provider set name=$1, base_url=$2, "
                " model_standard=$3, model_flagship=$4, "
                " supported_models = case when $5::text = '' then supported_models "
                "                         else $5::jsonb end, "
                " enabled=$6, updated_at=now() "
                "where team_id=$7",
                name, baseUrl, modelStandard, modelFlagship, supportedText, enabled, teamId);
        }
        else
        {
            db->execSqlSync(
                "update team_ai_provider set name=$1, base_url=$2, api_key_enc=$3, "
                " key_hint=$4, model_standard=$5, model_flagship=$6, "
                " supported_models = case when $7::text = '' then supported_models "
                "                         else $7::jsonb end, "
                " enabled=$8, updated_at=now() where team_id=$9",
                name, baseUrl, keyEnc, keyHint, modelStandard, modelFlagship,
                supportedText, enabled, teamId);
        }
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "绑定企业 AI Key 失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

Task<HttpResponsePtr> AiController::adminRemoveByok(HttpRequestPtr req)
{
    HttpResult result;
    auto body = req->getJsonObject();
    const int teamId = body ? body->get("teamId", 0).asInt() : 0;
    if (teamId <= 0)
    {
        result.setResult(ApiError_MissingRequiredArgs, "缺少企业团队");
        co_return JsonResponse(result);
    }
    auto db = drogon::app().getDbClient();
    if (!db)
    {
        result.setResult(ApiError_DatabaseError);
        co_return JsonResponse(result);
    }
    try
    {
        db->execSqlSync("delete from team_ai_provider where team_id = $1", teamId);
        result.setResult(ApiError_Success);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "解绑企业 AI Key 失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError);
    }
    co_return JsonResponse(result);
}

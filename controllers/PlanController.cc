#include "PlanController.h"

#include <drogon/drogon.h>

#include <memory>
#include <string>

#include "utils/ApiErrorCodes.h"
#include "utils/HttpResult.h"

using namespace UEAdminAPI;
using namespace UEAdminAPI::utils;

namespace {

// 月付 / 季付：后台填了具体数值就用后台的，留空则按年付价反推。
// 打折的是年付——月付 / 季付按原价，承诺一整年才给 9 折，因此
//   年付 = 月付年化 × 0.9  →  月付 = 年付 ÷ 0.9 ÷ 12
// 整数运算并四舍五入到元：月付 = (年付 × 10 + 54) ÷ 108；季付取月付的三倍，
// 保证季付年化与月付年化一致。
// 例：标准版年付 6800 → 月付 630、季付 1890，年化 7560，约为年付的 9 折（6804）。
int DerivePeriodPrice(int yearPrice, int months)
{
    if (yearPrice <= 0 || months <= 0)
    {
        return 0;
    }
    if (months % 12 == 0)
    {
        return yearPrice * (months / 12);
    }
    const int monthly = (yearPrice * 10 + 54) / 108;
    if (months == 3)
    {
        return monthly * 3;
    }
    return monthly * months;
}

// jsonb 列按文本取出后重新解析；解析失败给空数组，不让一个坏字段拖垮整页。
Json::Value ParseJsonArray(const drogon::orm::Field &field)
{
    Json::Value empty(Json::arrayValue);
    if (field.isNull())
    {
        return empty;
    }
    std::string text;
    try
    {
        text = field.as<std::string>();
    }
    catch (const std::exception &)
    {
        return empty;
    }
    Json::CharReaderBuilder builder;
    std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
    std::string errs;
    Json::Value parsed;
    if (reader->parse(text.c_str(), text.c_str() + text.size(), &parsed, &errs) &&
        parsed.isArray())
    {
        return parsed;
    }
    return empty;
}

// 可能为 NULL 的整型字段：留空就返回 fallback，交给调用方决定是否折算。
bool ReadNullableInt(const drogon::orm::Field &field, int &out)
{
    if (field.isNull())
    {
        return false;
    }
    try
    {
        out = field.as<int>();
        return true;
    }
    catch (const std::exception &)
    {
        return false;
    }
}

}  // namespace

Task<HttpResponsePtr> PlanController::listPlans(HttpRequestPtr req)
{
    HttpResult result;
    Json::Value plans(Json::arrayValue);

    try
    {
        auto db = drogon::app().getDbClient();
        auto rows = db->execSqlSync(
            "select code, name, tag, price_year, price_month, price_quarter,"
            "       seats, extra_seat, cloud_gb, credits, support, quote_only,"
            "       descr, highlights"
            "  from plan_config"
            " where status = 1"
            " order by sort_order, code");

        for (const auto &row : rows)
        {
            const int yearPrice = row["price_year"].as<int>();
            int monthPrice = 0;
            int quarterPrice = 0;
            const bool hasMonth = ReadNullableInt(row["price_month"], monthPrice);
            const bool hasQuarter = ReadNullableInt(row["price_quarter"], quarterPrice);

            Json::Value item;
            item["code"] = row["code"].as<std::string>();
            item["name"] = row["name"].as<std::string>();
            item["tag"] = row["tag"].as<std::string>();
            item["price"] = yearPrice;
            item["priceMonthly"] =
                hasMonth ? monthPrice : DerivePeriodPrice(yearPrice, 1);
            item["priceQuarterly"] =
                hasQuarter ? quarterPrice : DerivePeriodPrice(yearPrice, 3);
            // derivedPeriod 让客户端能说明「这是自动折算价」，运维覆盖后即为 false
            item["derivedPeriod"] = (!hasMonth && !hasQuarter);
            item["seats"] = row["seats"].as<int>();
            item["extraSeat"] = row["extra_seat"].as<int>();
            item["cloudGb"] = row["cloud_gb"].as<int>();
            item["credits"] = row["credits"].as<int>();
            item["support"] = row["support"].as<std::string>();
            item["quoteOnly"] = row["quote_only"].as<bool>();
            item["desc"] = row["descr"].as<std::string>();
            item["highlights"] = ParseJsonArray(row["highlights"]);
            plans.append(item);
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "PlanController::listPlans 查询失败: " << e.base().what();
        result.setResult(ApiError_DatabaseError, "套餐配置读取失败");
        auto resp = HttpResponse::newHttpJsonResponse(result.toJson());
        resp->setStatusCode(k200OK);
        co_return resp;
    }

    if (plans.empty())
    {
        // 表没初始化时不要让客户端拿到空套餐列表（会把订阅页渲染成空白）
        LOG_WARN << "PlanController::listPlans 未查到任何套餐，请检查 plan_config 是否已初始化";
    }

    result.jsondata["plans"] = plans;
    result.setResult(ApiError_Success);

    auto resp = HttpResponse::newHttpJsonResponse(result.toJson());
    resp->setStatusCode(k200OK);
    co_return resp;
}

#include "BillService.h"

#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>

#include "AlipayProvider.h"
#include "PaymentTypes.h"
#include "RefundService.h"
#include "WechatPayProvider.h"
#include "utils/ApiErrorCodes.h"
#include "utils/PaymentConfig.h"
#include "utils/PlanPricing.h"
#include "utils/QrPng.h"
#include "utils/PaymentUtils.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <unordered_map>
#include <vector>

using namespace drogon;
using namespace UEAdminAPI;
using namespace UEAdminAPI::utils;

namespace UEAdminAPI {
namespace Services {

namespace {

constexpr int64_t kMaxAmountCents = 10000000;  // 单笔上限 10 万元
constexpr int kOrderExpireMinutes = 30;
constexpr int kQueryThrottleSeconds = 4;

bool IsTestMode()
{
    const auto &cfg = drogon::app().getCustomConfig();
    if (!cfg.isMember("TestMode") || !cfg["TestMode"].isObject())
    {
        return false;
    }
    return cfg["TestMode"].get("Enable", false).asBool();
}

std::string GenerateOrderNo()
{
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[32] = {0};
    std::strftime(buf, sizeof(buf), "BO%Y%m%d%H%M%S", &tmv);

    static std::mt19937 rng(static_cast<unsigned>(std::random_device{}()));
    std::uniform_int_distribution<int> dist(100000, 999999);
    return std::string(buf) + std::to_string(dist(rng));
}

std::string GenerateGroupNo()
{
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[32] = {0};
    std::strftime(buf, sizeof(buf), "BG%Y%m%d%H%M%S", &tmv);

    static std::mt19937 rng(static_cast<unsigned>(std::random_device{}()));
    std::uniform_int_distribution<int> dist(100000, 999999);
    return std::string(buf) + std::to_string(dist(rng));
}

std::string GenerateRefundNo()
{
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[32] = {0};
    std::strftime(buf, sizeof(buf), "RF%Y%m%d%H%M%S", &tmv);

    static std::mt19937 rng(static_cast<unsigned>(std::random_device{}()));
    std::uniform_int_distribution<int> dist(100000, 999999);
    return std::string(buf) + std::to_string(dist(rng));
}

std::string BuildQrUrl(const std::string &orderNo)
{
    const auto &cfg = drogon::app().getCustomConfig();
    std::string host = cfg.get("ServerHost", "").asString();
    // 去掉末尾斜杠，避免出现 //
    while (!host.empty() && host.back() == '/')
    {
        host.pop_back();
    }
    return host + "/api/bill/qr/" + orderNo;
}

// 二维码图片直接随订单下发，客户端无需再下载 PNG
std::string QrBase64For(const std::string &qrContent, int channel)
{
    if (qrContent.empty() || (channel != 1 && channel != 2))
    {
        return "";
    }

    // 客户端每 1.5 秒轮询一次，同一订单的二维码内容不变，缓存编码结果避免重复生成 PNG
    static std::mutex cacheMutex;
    static std::unordered_map<std::string, std::string> cache;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        const auto it = cache.find(qrContent);
        if (it != cache.end())
        {
            return it->second;
        }
    }

    const std::string png = RenderQrPng(qrContent);
    const std::string encoded = png.empty() ? "" : drogon::utils::base64Encode(png);
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (cache.size() > 500)
        {
            cache.clear();
        }
        cache[qrContent] = encoded;
    }
    return encoded;
}

Json::Value BuildOrderJson(const drogon::orm::Row &r)
{
    const std::string orderNo = r["order_no"].as<std::string>();
    const int channel = r["channel"].as<int>();
    const int status = r["status"].as<int>();
    const std::string qrContent = r["qr_content"].isNull() ? "" : r["qr_content"].as<std::string>();

    // 已支付/已关闭的订单不再下发支付入口，避免客户端继续打开收银台
    const bool payable = (status == 0) && !r["expired"].as<bool>();

    Json::Value order;
    order["orderNo"] = orderNo;
    order["amountCents"] = static_cast<Json::Int64>(r["amount_cents"].as<int64_t>());
    order["channel"] = channel;
    order["status"] = status;
    order["paid"] = (status == 1);
    order["qrContent"] = qrContent;
    order["payUrl"] = payable && !r["pay_url"].isNull() ? r["pay_url"].as<std::string>() : "";
    order["qrPngUrl"] = BuildQrUrl(orderNo);
    order["qrPngBase64"] = payable ? QrBase64For(qrContent, channel) : "";
    order["expired"] = r["expired"].as<bool>();
    order["expireAt"] = r["expire_at"].isNull() ? "" : r["expire_at"].as<std::string>();
    order["createdAt"] = r["created_at"].isNull() ? "" : r["created_at"].as<std::string>();
    order["paidAt"] = r["paid_at"].isNull() ? "" : r["paid_at"].as<std::string>();
    return order;
}

// 关单后的补偿查单节流：比待支付订单更稀疏，避免长期空转
bool ShouldQueryClosed(const std::string &orderNo)
{
    static std::mutex mutex;
    static std::unordered_map<std::string, std::chrono::steady_clock::time_point> lastQuery;

    std::lock_guard<std::mutex> lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    const auto it = lastQuery.find(orderNo);
    if (it != lastQuery.end() &&
        now - it->second < std::chrono::seconds(30))
    {
        return false;
    }
    if (lastQuery.size() > 20000)
    {
        lastQuery.clear();
    }
    lastQuery[orderNo] = now;
    return true;
}

bool ShouldQueryProvider(const std::string &orderNo)
{
    static std::mutex mutex;
    static std::unordered_map<std::string, std::chrono::steady_clock::time_point> lastQuery;

    std::lock_guard<std::mutex> lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    const auto it = lastQuery.find(orderNo);
    if (it != lastQuery.end() &&
        now - it->second < std::chrono::seconds(kQueryThrottleSeconds))
    {
        return false;
    }
    if (lastQuery.size() > 20000)
    {
        lastQuery.clear();
    }
    lastQuery[orderNo] = now;
    return true;
}

struct AddonSkuInfo
{
    int64_t amountCents = 0;
    std::string kind;
    int amount = 0;
    int days = 0;
    std::string description;
    // 订阅 SKU（sub_<套餐>_<月数>m）专用：结算时按这里的信息写 team_subscription，
    // 而不是像积分包 / 云空间那样写 team_addon。
    bool isSubscription = false;
    std::string planCode; // plan_config.code，例如 plus / pro / max / pdms
    int months = 0;       // 1 / 3 / 12
};

bool LookupAddonSku(const std::string &sku, AddonSkuInfo &info)
{
    if (sku == "credits_500")
    {
        info.amountCents = 5900;
        info.kind = "credits";
        info.amount = 500;
        info.days = 30;
        info.description = "UEAICAD 积分包 500 积分";
        return true;
    }
    if (sku == "storage_100gb")
    {
        info.amountCents = 29900;
        info.kind = "storage";
        info.amount = 100;
        info.days = 365;
        info.description = "UEAICAD 云工程空间 100GB";
        return true;
    }
    if (sku == "storage_500gb")
    {
        info.amountCents = 129900;
        info.kind = "storage";
        info.amount = 500;
        info.days = 365;
        info.description = "UEAICAD 云工程空间 500GB";
        return true;
    }
    return false;
}

// plan_config 的 price_month / price_quarter 可空：NULL 表示按年付反推，
// 填了数值（含 0）表示以后台配置为准。
bool ReadNullableIntField(const drogon::orm::Field &field, int &out)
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

// 订阅 SKU：sub_<套餐code>_<月数>m，例如 sub_plus_1m、sub_pro_3m、sub_max_12m。
// 金额不写死，直接读 plan_config——运维改库即改价，与 GET /api/plan/list 展示同源，
// 不会出现「页面显示 630、实际扣 680」这种两套价。
bool LookupSubscriptionSku(const std::string &sku, AddonSkuInfo &info)
{
    if (sku.rfind("sub_", 0) != 0)
    {
        return false;
    }
    const std::string rest = sku.substr(4);
    const std::string::size_type pos = rest.rfind('_');
    if (pos == std::string::npos || pos == 0 || pos + 1 >= rest.size())
    {
        return false;
    }
    const std::string planCode = rest.substr(0, pos);
    const std::string tail = rest.substr(pos + 1);
    if (tail.back() != 'm')
    {
        return false;
    }
    const int months = std::atoi(tail.c_str());
    if (months != 1 && months != 3 && months != 12)
    {
        return false;
    }

    try
    {
        auto db = drogon::app().getDbClient();
        auto rows = db->execSqlSync(
            "select code, name, price_year, price_month, price_quarter"
            "  from plan_config"
            " where code = $1 and status = 1",
            planCode);
        if (rows.empty())
        {
            return false;
        }
        const auto &r = rows[0];
        const int yearPrice = r["price_year"].as<int>();
        int monthPrice = 0;
        int quarterPrice = 0;
        const bool hasMonth = ReadNullableIntField(r["price_month"], monthPrice);
        const bool hasQuarter = ReadNullableIntField(r["price_quarter"], quarterPrice);

        const int priceYuan = PeriodPriceFromConfig(yearPrice, hasMonth, monthPrice,
                                                    hasQuarter, quarterPrice, months);
        // 算出来 0 元有两种情况：套餐本身免费（不卖），或后台显式关掉了这个周期
        // （PDMS 月付 / 季付填 0，只开年付）。两种情况都不能下单。
        if (priceYuan <= 0)
        {
            return false;
        }

        std::string planName = r["name"].as<std::string>();
        info.amountCents = static_cast<int64_t>(priceYuan) * 100;
        info.isSubscription = true;
        info.planCode = planCode;
        info.months = months;
        info.days = months * 30;
        info.description = planName + " " + std::to_string(months) + " 个月订阅";
        return true;
    }
    catch (const std::exception &e)
    {
        LOG_ERROR << "订阅 SKU 价格读取失败 sku=" << sku << " err=" << e.what();
        return false;
    }
}

// 下单入口统一走这里：先试加购 SKU（价格写死），再试订阅 SKU（价格读 plan_config）。
bool LookupSku(const std::string &sku, AddonSkuInfo &info)
{
    if (LookupAddonSku(sku, info))
    {
        return true;
    }
    return LookupSubscriptionSku(sku, info);
}

Task<PayCreateResult> CreateProviderOrder(int channel, const std::string &orderNo,
                                          int64_t amountCents, const std::string &description)
{
    if (channel == 1)
    {
        co_return co_await AlipayProvider::CreateOrder(orderNo, amountCents, description);
    }
    if (channel == 2)
    {
        co_return co_await WechatPayProvider::CreateNative(orderNo, amountCents, description);
    }
    PayCreateResult result;
    result.error = "不支持的支付渠道";
    co_return result;
}

Task<PayQueryResult> QueryProvider(int channel, const std::string &orderNo)
{
    if (channel == 1)
    {
        co_return co_await AlipayProvider::Query(orderNo);
    }
    if (channel == 2)
    {
        co_return co_await WechatPayProvider::Query(orderNo);
    }
    PayQueryResult result;
    result.error = "不支持的支付渠道";
    co_return result;
}

Task<PayCloseResult> CloseProviderOrder(int channel, const std::string &orderNo)
{
    if (channel == 1)
    {
        co_return co_await AlipayProvider::Close(orderNo);
    }
    if (channel == 2)
    {
        co_return co_await WechatPayProvider::Close(orderNo);
    }
    PayCloseResult result;
    result.ok = true;  // 模拟渠道无渠道侧订单
    co_return result;
}

bool SettleOrder(const std::string &orderNo,
                 int channel,
                 const std::string &providerTradeNo,
                 int64_t paidCents,
                 const char *source,
                 std::string &error);

// 关闭同组内其余待支付订单。关单时渠道若已支付，立即查单入账，
// 再交给重复支付退款兜底，避免只依赖异步通知。
Task<void> CloseSiblings(const std::string &groupNo, const std::string &paidOrderNo)
{
    if (groupNo.empty())
    {
        co_return;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select order_no, channel::int as channel from payment_order "
            "where pay_group = $1 and order_no <> $2 and status = 0",
            groupNo, paidOrderNo);
        for (const auto &r : rows)
        {
            const std::string orderNo = r["order_no"].as<std::string>();
            const int channel = r["channel"].as<int>();
            if (channel == 1 || channel == 2)
            {
                PayCloseResult closed = co_await CloseProviderOrder(channel, orderNo);
                if (closed.alreadyPaid)
                {
                    PayQueryResult query = co_await QueryProvider(channel, orderNo);
                    if (query.ok && query.paid)
                    {
                        std::string settleError;
                        if (!SettleOrder(orderNo, channel, query.providerTradeNo, query.paidCents,
                                         "sibling-close", settleError))
                        {
                            LOG_WARN << "[Payment] 同级订单已支付但入账失败 orderNo=" << orderNo
                                     << " reason=" << settleError;
                        }
                    }
                    continue;
                }
                if (!closed.ok)
                {
                    LOG_WARN << "[Payment] 同级订单关单失败 orderNo=" << orderNo
                             << " reason=" << closed.error;
                    continue;
                }
            }
            db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0", orderNo);
            LOG_INFO << "[Payment] 已关闭同级订单 orderNo=" << orderNo << " paidOrderNo=" << paidOrderNo;
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "[Payment] 关闭同级订单失败: " << e.base().what();
    }
}

void ScheduleCloseSiblings(const std::string &groupNo, const std::string &paidOrderNo)
{
    if (groupNo.empty())
    {
        return;
    }
    // 结算可能发生在回调线程里，关单需要网络请求，异步执行，不阻塞渠道应答
    drogon::async_run([groupNo, paidOrderNo]() -> Task<void> {
        co_await CloseSiblings(groupNo, paidOrderNo);
    });
}

// 同一支付组两笔都支付成功时，为后结算的一笔自动提交退款申请（仍需超管审核）
void CreateDuplicateRefundRequest(const std::string &orderNo, int userId, int64_t amountCents)
{
    auto db = drogon::app().getDbClient();
    try
    {
        // 每笔重复支付只自动提交一次；超管驳回后不再反复生成
        db->execSqlSync(
            "insert into payment_refund (refund_no, order_no, user_id, amount_cents, status, reason) "
            "select $1, $2, $3, $4, 0, $5 "
            "where not exists (select 1 from payment_refund where order_no = $2) "
            "on conflict do nothing",
            GenerateRefundNo(), orderNo, userId, amountCents, "同组重复支付，系统自动提交退款");
        LOG_WARN << "[Payment] 同组重复支付，已自动创建退款申请 orderNo=" << orderNo;
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "[Payment] 创建重复支付退款申请失败: orderNo=" << orderNo << " " << e.base().what();
    }
}

// 幂等结算：校验订单/渠道/金额后，一条 CTE 完成「置为已支付 + 建余额行 + 加余额 + 记流水」。
// 回调与主动查单都走这里，out_trade_no 唯一 + update ... where status = 0 保证并发安全。
bool SettleOrder(const std::string &orderNo,
                 int channel,
                 const std::string &providerTradeNo,
                 int64_t paidCents,
                 const char *source,
                 std::string &error)
{
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select user_id, amount_cents, channel::int as channel, status::int as status, "
            "       product_code, team_id "
            "from payment_order where order_no = $1",
            orderNo);
        if (rows.empty())
        {
            error = "订单不存在";
            LOG_WARN << "[Payment][" << source << "] 结算失败: orderNo=" << orderNo << " 不存在";
            return false;
        }
        const auto &r = rows[0];
        const int orderChannel = r["channel"].as<int>();
        const int status = r["status"].as<int>();
        const int64_t amountCents = r["amount_cents"].as<int64_t>();

        if (orderChannel != channel)
        {
            error = "支付渠道不匹配";
            LOG_ERROR << "[Payment][" << source << "] 结算失败: orderNo=" << orderNo << " 渠道不一致";
            return false;
        }
        if (paidCents != amountCents)
        {
            error = "支付金额与订单不一致";
            LOG_ERROR << "[Payment][" << source << "] 结算失败: orderNo=" << orderNo
                      << " 实付=" << paidCents << " 应付=" << amountCents;
            return false;
        }
        if (status == 1)
        {
            error.clear();
            return true;
        }
        if (status != 0 && status != 2)
        {
            error = "订单状态不允许结算";
            LOG_WARN << "[Payment][" << source << "] 结算失败: orderNo=" << orderNo << " status=" << status;
            return false;
        }
        if (status == 2)
        {
            // 关单与用户付款并发：渠道确认已支付，按已支付入账；同组重复支付由退款申请兜底
            LOG_WARN << "[Payment][" << source << "] 订单已关闭但渠道确认已支付，按已支付入账 orderNo="
                     << orderNo;
        }

        const std::string productCode =
            r["product_code"].isNull() ? "" : r["product_code"].as<std::string>();
        if (!productCode.empty())
        {
            const int teamId = r["team_id"].isNull() ? 0 : r["team_id"].as<int>();
            if (teamId <= 0)
            {
                error = "订单缺少团队";
                LOG_ERROR << "[Payment][" << source << "] 结算失败: orderNo=" << orderNo
                          << " product=" << productCode << " 缺少 team_id";
                return false;
            }

            // 订阅订单：product_code 形如 sub_<套餐>_<月数>m，结算写 team_subscription。
            // 起算日取「今天」与「现有订阅到期次日」的较大值——续费自动顺延，
            // 不会把客户尚未用完的余量覆盖掉；到期日按自然月推进后回退一天（含首日），
            // 月末由 PostgreSQL 自动 clamp（1/31 买 1 个月 → 2/27）。
            // PDMS 与 AI 套餐是两条独立授权线，各算各的到期日。
            if (productCode.rfind("sub_", 0) == 0)
            {
                auto settled = db->execSqlSync(
                    "with o as ("
                    "    update payment_order set status = 1, paid_at = now(), "
                    "        provider_trade_no = coalesce(nullif($2, ''), provider_trade_no) "
                    "    where order_no = $1 and status in (0, 2) "
                    "    returning id, team_id, product_code, user_id"
                    "), p as ("
                    "    select o.team_id, o.user_id, "
                    "           split_part(o.product_code, '_', 2) as plan_code, "
                    "           replace(split_part(o.product_code, '_', 3), 'm', '')::int as months "
                    "    from o"
                    "), b as ("
                    "    select p.*, greatest("
                    "        current_date, "
                    "        coalesce((select max(s.end_date) + 1 from team_subscription s "
                    "                   where s.team_id = p.team_id "
                    "                     and s.product = case when p.plan_code = 'pdms' "
                    "                                          then 'pdms' else 'ueaicad' end "
                    "                     and s.status = 1 "
                    "                     and s.end_date >= current_date), current_date)"
                    "    ) as start_d from p"
                    "), i as ("
                    "    insert into team_subscription "
                    "        (team_id, product, plan, start_date, end_date, status, updated_by, is_trial) "
                    "    select b.team_id, "
                    "           case when b.plan_code = 'pdms' then 'pdms' else 'ueaicad' end, "
                    "           case when b.plan_code = 'pdms' then 'network' else b.plan_code end, "
                    "           b.start_d, "
                    "           (b.start_d + (b.months::text || ' months')::interval "
                    "                       - interval '1 day')::date, "
                    "           1, b.user_id, false "
                    "    from b returning id"
                    ") select id from o",
                    orderNo, providerTradeNo);
                if (settled.empty())
                {
                    error.clear();
                    return true;
                }
                LOG_INFO << "[Payment][" << source << "] 订阅开通成功 orderNo=" << orderNo
                         << " product=" << productCode << " teamId=" << teamId;
                error.clear();
                return true;
            }

            auto settled = db->execSqlSync(
                "with o as ("
                "    update payment_order set status = 1, paid_at = now(), "
                "        provider_trade_no = coalesce(nullif($2, ''), provider_trade_no) "
                "    where order_no = $1 and status in (0, 2) "
                "    returning id, team_id, product_code"
                "), a as ("
                "    insert into team_addon (team_id, kind, amount, order_no, end_at) "
                "    select o.team_id, "
                "           case when o.product_code = 'credits_500' then 'credits' else 'storage' end, "
                "           case o.product_code when 'credits_500' then 500 "
                "                when 'storage_100gb' then 100 "
                "                when 'storage_500gb' then 500 else 0 end, "
                "           $1, case when o.product_code = 'credits_500' "
                "                then (date_trunc('month', now() at time zone 'Asia/Shanghai') "
                "                      + interval '1 month') at time zone 'Asia/Shanghai' "
                "                else now() + interval '365 days' end "
                "    from o where o.team_id is not null "
                "    on conflict (order_no) do nothing "
                "    returning id"
                ") select id from o",
                orderNo, providerTradeNo);
            if (settled.empty())
            {
                error.clear();
                return true;
            }
            LOG_INFO << "[Payment][" << source << "] 加购发放成功 orderNo=" << orderNo
                     << " product=" << productCode << " teamId=" << teamId;
            error.clear();
            return true;
        }

        const std::string extRef = "order:" + orderNo;
        auto settled = db->execSqlSync(
            "with o as ("
            "    update payment_order set status = 1, paid_at = now(), "
            "        provider_trade_no = coalesce(nullif($2, ''), provider_trade_no) "
            "    where order_no = $1 and status in (0, 2) "
            "    returning id, user_id, amount_cents"
            "), ensured as ("
            "    insert into user_balance (user_id) select user_id from o "
            "    on conflict (user_id) do nothing returning user_id"
            "), up as ("
            "    update user_balance ub set balance_cents = ub.balance_cents + o.amount_cents, updated_at = now() "
            "    from o where ub.user_id = o.user_id "
            "    returning ub.user_id, ub.balance_cents, o.amount_cents, o.id as order_id"
            "), txn as ("
            "    insert into balance_txn (user_id, type, amount_cents, balance_after, order_id, ext_ref, remark) "
            "    select up.user_id, 1, up.amount_cents, up.balance_cents, up.order_id, $3, '充值' from up "
            "    returning id"
            ") select up.balance_cents from up",
            orderNo, providerTradeNo, extRef);

        if (settled.empty())
        {
            // 并发竞争：另一个请求已完成入账
            error.clear();
            return true;
        }
        LOG_INFO << "[Payment][" << source << "] 入账成功 orderNo=" << orderNo
                 << " amount=" << amountCents
                 << " balance=" << settled[0]["balance_cents"].as<int64_t>()
                 << " tradeNo=" << providerTradeNo;

        // 支付组：任一方支付成功后关闭另一单；若另一单也已支付，为本单自动提交退款申请
        std::string groupNo;
        try
        {
            auto groupRows = db->execSqlSync("select pay_group from payment_order where order_no = $1", orderNo);
            if (!groupRows.empty() && !groupRows[0]["pay_group"].isNull())
            {
                groupNo = groupRows[0]["pay_group"].as<std::string>();
            }
        }
        catch (const drogon::orm::DrogonDbException &e)
        {
            LOG_WARN << "[Payment] 读取支付组失败: " << e.base().what();
        }

        if (!groupNo.empty())
        {
            try
            {
                // 同一支付组只把最早支付的一笔视为有效，后支付的重复单自动申请退款
                auto winner = db->execSqlSync(
                    "select order_no from payment_order "
                    "where pay_group = $1 and status = 1 "
                    "order by paid_at asc nulls last, id asc limit 1",
                    groupNo);
                if (!winner.empty() && winner[0]["order_no"].as<std::string>() != orderNo)
                {
                    CreateDuplicateRefundRequest(orderNo, r["user_id"].as<int>(), amountCents);
                }
            }
            catch (const drogon::orm::DrogonDbException &e)
            {
                LOG_WARN << "[Payment] 检查同组支付状态失败: " << e.base().what();
            }
            ScheduleCloseSiblings(groupNo, orderNo);
        }

        error.clear();
        return true;
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        error = "数据库错误";
        LOG_ERROR << "[Payment][" << source << "] 结算异常: " << e.base().what();
        return false;
    }
}

void LogCallback(const std::string &orderNo,
                 int channel,
                 const std::string &body,
                 const std::map<std::string, std::string> &headers,
                 bool verified)
{
    auto db = drogon::app().getDbClient();
    try
    {
        Json::Value headerJson(Json::objectValue);
        for (const auto &[key, value] : headers)
        {
            headerJson[key] = value;
        }
        db->execSqlSync(
            "insert into payment_callback_log (order_no, channel, raw_body, headers, verified) "
            "values (nullif($1, ''), $2::int, $3, $4::jsonb, $5)",
            orderNo,
            channel,
            body.substr(0, 65535),
            PaymentUtils::JsonCompact(headerJson),
            verified);
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        // 回调日志失败不影响验签与入账，只记录一条错误
        LOG_ERROR << "[Payment] 写回调日志失败: " << e.base().what();
    }
}

std::string MockQrContent(const std::string &orderNo)
{
    return "mockpay://order/" + orderNo;
}

// 模拟支付必须同时满足：TestMode 开启 + 进程显式设置 UEADMIN_ALLOW_MOCK_PAY。
// 仅误开 TestMode 不允许凭空入账，生产即使配置错误也默认安全。
bool MockPayEnabled()
{
    return IsTestMode() && std::getenv("UEADMIN_ALLOW_MOCK_PAY") != nullptr;
}

bool ShouldUseMock(int channel)
{
    if (channel == 9)
    {
        return MockPayEnabled();
    }
    // 真实渠道未配置时，仅显式开启模拟支付才退回模拟二维码。
    return !PaymentConfig::ChannelReady(channel) && MockPayEnabled();
}

} // namespace

bool BillService::AddonQuote(const std::string &sku,int64_t &cents,std::string &label)
{
    AddonSkuInfo info;
    if(!LookupAddonSku(sku,info)) return false;
    cents=info.amountCents;
    label=info.description+"（"+std::to_string(info.days)+" 天）";
    return true;
}

Task<bool> BillService::ClosePersonalOrder(int uid,std::string no)
{
    auto db=app().getDbClient();
    auto rows=db->execSqlSync("select channel from payment_order where user_id=$1 and order_no=$2 "
        "and status=0 and pay_group is null",uid,no);
    if(rows.empty()) co_return false;
    int ch=rows[0]["channel"].as<int>();
    if(ch==1 || ch==2){
        if(!PaymentConfig::ChannelReady(ch)) co_return false;
        auto result=co_await CloseProviderOrder(ch,no);
        if(!result.ok || result.alreadyPaid){
            auto query=co_await QueryProvider(ch,no);
            if(query.ok && query.paid){
                std::string err;
                SettleOrder(no,ch,query.providerTradeNo,query.paidCents,"close-query",err);
            }
            if(!query.ok || query.paid || !query.closed) co_return false;
        }
    } else if(ch!=9 || !MockPayEnabled()) co_return false;
    co_return !db->execSqlSync("update payment_order set status=2 where user_id=$1 and order_no=$2 "
        "and status=0 and pay_group is null returning id",uid,no).empty();
}

Task<HttpResult> BillService::CreateOrder(int userId, int64_t amountCents, int channel, const std::string &idemKey)
{
    HttpResult result;
    if (amountCents <= 0 || amountCents > kMaxAmountCents)
    {
        result.setResult(ApiErrorCode::ApiError_AmountInvalid);
        co_return result;
    }
    // 模拟渠道 9 仅供显式开启的联调环境使用，生产一律拒绝，避免凭空入账
    if (channel != 1 && channel != 2 && !(channel == 9 && MockPayEnabled()))
    {
        result.setResult(ApiErrorCode::ApiError_PayChannelUnsupported);
        co_return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        // 幂等：同一 idemKey 直接返回原订单
        if (!idemKey.empty())
        {
            auto exist = db->execSqlSync(
                "select order_no, amount_cents, channel::int as channel, status::int as status, "
                "       qr_content, pay_url, "
                "       (expire_at is not null and expire_at < now()) as expired, "
                "       to_char(expire_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as expire_at "
                "from payment_order where user_id = $1 and idem_key = $2",
                userId, idemKey);
            if (!exist.empty())
            {
                const auto &r = exist[0];
                const std::string orderNo = r["order_no"].as<std::string>();
                const int status = r["status"].as<int>();
                const bool expired = r["expired"].as<bool>();
                std::string qrContent = r["qr_content"].isNull() ? "" : r["qr_content"].as<std::string>();
                std::string payUrl = r["pay_url"].isNull() ? "" : r["pay_url"].as<std::string>();

                if (status == 2 || (status == 0 && expired))
                {
                    result.setResult(ApiErrorCode::ApiError_OrderStateInvalid, "订单已关闭或已过期，请重新下单");
                    co_return result;
                }

                if (status == 0 && qrContent.empty() && payUrl.empty())
                {
                    if (ShouldUseMock(channel))
                    {
                        qrContent = MockQrContent(orderNo);
                    }
                    else if (!PaymentConfig::ChannelReady(channel))
                    {
                        result.setResult(ApiErrorCode::ApiError_PayProviderError,
                                         std::string("支付渠道未配置: ") + (channel == 1 ? "支付宝" : "微信支付"));
                        co_return result;
                    }
                    else
                    {
                        PayCreateResult created = co_await CreateProviderOrder(channel, orderNo, amountCents, "AutoPDMS 余额充值");
                        if (!created.ok)
                        {
                            db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0",
                                            orderNo);
                            result.setResult(ApiErrorCode::ApiError_PayProviderError, created.error);
                            co_return result;
                        }
                        qrContent = created.qrContent;
                        payUrl = created.payUrl;
                        db->execSqlSync(
                            "update payment_order set qr_content = nullif($2, ''), pay_url = nullif($3, ''), "
                            "       provider_trade_no = coalesce(nullif($4, ''), provider_trade_no) "
                            "where order_no = $1",
                            orderNo, qrContent, payUrl, created.providerTradeNo);
                    }
                    if (!qrContent.empty() && ShouldUseMock(channel))
                    {
                        db->execSqlSync("update payment_order set qr_content = $2 where order_no = $1",
                                        orderNo, qrContent);
                    }
                }

                result.jsondata["orderNo"] = orderNo;
                result.jsondata["amountCents"] = static_cast<Json::Int64>(r["amount_cents"].as<int64_t>());
                result.jsondata["channel"] = r["channel"].as<int>();
                result.jsondata["status"] = status;
                result.jsondata["expireAt"] = r["expire_at"].isNull() ? "" : r["expire_at"].as<std::string>();
                result.jsondata["qrContent"] = qrContent;
                result.jsondata["payUrl"] = payUrl;
                result.jsondata["qrPngUrl"] = BuildQrUrl(orderNo);
                result.setResult(ApiErrorCode::ApiError_Success, "order exists");
                co_return result;
            }
        }

        const std::string orderNo = GenerateOrderNo();
        const std::string idemValue = idemKey.empty() ? orderNo : idemKey;

        auto rows = db->execSqlSync(
            "insert into payment_order (order_no, user_id, amount_cents, channel, status, idem_key, expire_at) "
            "values ($1, $2, $3, $4::int, 0, $5, now() + ($6::int * interval '1 minute')) "
            "returning to_char(expire_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as expire_at",
            orderNo, userId, amountCents, channel, idemValue, std::to_string(kOrderExpireMinutes));

        std::string qrContent;
        std::string payUrl;
        if (ShouldUseMock(channel))
        {
            qrContent = MockQrContent(orderNo);
        }
        else if (!PaymentConfig::ChannelReady(channel))
        {
            db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0", orderNo);
            result.setResult(ApiErrorCode::ApiError_PayProviderError,
                             std::string("支付渠道未配置: ") + (channel == 1 ? "支付宝" : "微信支付"));
            co_return result;
        }
        else
        {
            PayCreateResult created = co_await CreateProviderOrder(channel, orderNo, amountCents, "AutoPDMS 余额充值");
            if (!created.ok)
            {
                db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0", orderNo);
                result.setResult(ApiErrorCode::ApiError_PayProviderError, created.error);
                co_return result;
            }
            qrContent = created.qrContent;
            payUrl = created.payUrl;
            db->execSqlSync(
                "update payment_order set qr_content = nullif($2, ''), pay_url = nullif($3, ''), "
                "       provider_trade_no = coalesce(nullif($4, ''), provider_trade_no) "
                "where order_no = $1",
                orderNo, qrContent, payUrl, created.providerTradeNo);
        }

        if (ShouldUseMock(channel))
        {
            db->execSqlSync("update payment_order set qr_content = $2 where order_no = $1", orderNo, qrContent);
        }

        result.jsondata["orderNo"] = orderNo;
        result.jsondata["amountCents"] = static_cast<Json::Int64>(amountCents);
        result.jsondata["channel"] = channel;
        result.jsondata["status"] = 0;
        result.jsondata["qrContent"] = qrContent;
        result.jsondata["payUrl"] = payUrl;
        result.jsondata["qrPngUrl"] = BuildQrUrl(orderNo);
        result.jsondata["expireAt"] = rows.empty() ? "" : rows[0]["expire_at"].as<std::string>();
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "CreateOrder 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    co_return result;
}

Task<HttpResult> BillService::CreateAddonOrder(int userId, const std::string &sku,
                                              int channel, const std::string &idemKey,
                                              int expectedTeam, int64_t expectedCents)
{
    HttpResult result;
    AddonSkuInfo info;
    if (!LookupSku(sku, info))
    {
        // 订阅 SKU 命中但周期不开放（PDMS 只卖年付）也走这里，文案要能对上。
        result.setResult(ApiErrorCode::ApiError_InvalidOperation,
                         sku.rfind("sub_", 0) == 0
                             ? "该套餐不支持所选周期，或套餐已下架"
                             : "未知的加购商品");
        co_return result;
    }
    if (channel != 1 && channel != 2 && !(channel == 9 && MockPayEnabled()))
    {
        result.setResult(ApiErrorCode::ApiError_PayChannelUnsupported);
        co_return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto teamRows = db->execSqlSync(
            "select t.id from team_member tm "
            "join team t on t.id = tm.team_id "
            "join role r on r.id = tm.role_id "
            "where tm.user_id = $1 and tm.status = 1 and t.status = 1 "
            "  and r.code = 'team_admin' order by t.id limit 1",
            userId);
        if (teamRows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation,
                             "仅团队管理员可下单，请联系团队管理员");
            co_return result;
        }
        const int teamId = teamRows[0]["id"].as<int>();

        // A confirmed bot preview is valid only for the quoted team and price.
        if (expectedTeam && (expectedTeam != teamId ||
                             expectedCents != info.amountCents))
        {
            result.setResult(ApiErrorCode::ApiError_InvalidOperation, "团队或价格已变化，请重新预览");
            co_return result;
        }

        auto fillOrder = [&](const std::string &orderNo, const std::string &qrContent,
                             const std::string &payUrl, int status,
                             const std::string &expireAt) {
            result.jsondata["orderNo"] = orderNo;
            result.jsondata["amountCents"] = static_cast<Json::Int64>(info.amountCents);
            result.jsondata["channel"] = channel;
            result.jsondata["status"] = status;
            result.jsondata["qrContent"] = qrContent;
            result.jsondata["payUrl"] = payUrl;
            result.jsondata["qrPngUrl"] = BuildQrUrl(orderNo);
            result.jsondata["qrPngBase64"] = QrBase64For(qrContent, channel);
            result.jsondata["expireAt"] = expireAt;
            result.jsondata["productCode"] = sku;
            result.jsondata["productName"] = info.description;
            result.jsondata["teamId"] = teamId;
        };

        if (!idemKey.empty())
        {
            auto exist = db->execSqlSync(
                "select order_no, amount_cents, channel::int as channel, status::int as status, "
                "       qr_content, pay_url, product_code, "
                "       (expire_at is not null and expire_at < now()) as expired, "
                "       to_char(expire_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as expire_at "
                "from payment_order where user_id = $1 and idem_key = $2",
                userId, idemKey);
            if (!exist.empty())
            {
                const auto &r = exist[0];
                if (r["product_code"].isNull() ||
                    r["product_code"].as<std::string>() != sku)
                {
                    result.setResult(ApiErrorCode::ApiError_OrderStateInvalid,
                                     "幂等键已用于其他订单");
                    co_return result;
                }
                const std::string orderNo = r["order_no"].as<std::string>();
                const int status = r["status"].as<int>();
                const bool expired = r["expired"].as<bool>();
                std::string qrContent =
                    r["qr_content"].isNull() ? "" : r["qr_content"].as<std::string>();
                std::string payUrl =
                    r["pay_url"].isNull() ? "" : r["pay_url"].as<std::string>();

                if (status == 2 || (status == 0 && expired))
                {
                    result.setResult(ApiErrorCode::ApiError_OrderStateInvalid,
                                     "订单已关闭或已过期，请重新下单");
                    co_return result;
                }
                if (status == 0 && qrContent.empty() && payUrl.empty())
                {
                    if (ShouldUseMock(channel))
                    {
                        qrContent = MockQrContent(orderNo);
                    }
                    else if (!PaymentConfig::ChannelReady(channel))
                    {
                        result.setResult(ApiErrorCode::ApiError_PayProviderError,
                                         std::string("支付渠道未配置: ") +
                                             (channel == 1 ? "支付宝" : "微信支付"));
                        co_return result;
                    }
                    else
                    {
                        PayCreateResult created = co_await CreateProviderOrder(
                            channel, orderNo, info.amountCents, info.description);
                        if (!created.ok)
                        {
                            db->execSqlSync(
                                "update payment_order set status = 2 where order_no = $1 and status = 0",
                                orderNo);
                            result.setResult(ApiErrorCode::ApiError_PayProviderError,
                                             created.error);
                            co_return result;
                        }
                        qrContent = created.qrContent;
                        payUrl = created.payUrl;
                        db->execSqlSync(
                            "update payment_order set qr_content = nullif($2, ''), "
                            "       pay_url = nullif($3, ''), "
                            "       provider_trade_no = coalesce(nullif($4, ''), provider_trade_no) "
                            "where order_no = $1",
                            orderNo, qrContent, payUrl, created.providerTradeNo);
                    }
                    if (!qrContent.empty() && ShouldUseMock(channel))
                    {
                        db->execSqlSync(
                            "update payment_order set qr_content = $2 where order_no = $1",
                            orderNo, qrContent);
                    }
                }
                fillOrder(orderNo, qrContent, payUrl, status,
                          r["expire_at"].isNull() ? "" : r["expire_at"].as<std::string>());
                result.setResult(ApiErrorCode::ApiError_Success, "order exists");
                co_return result;
            }
        }

        const std::string orderNo = GenerateOrderNo();
        const std::string idemValue = idemKey.empty() ? orderNo : idemKey;
        auto rows = db->execSqlSync(
            "insert into payment_order (order_no, user_id, amount_cents, channel, status, "
            "                           idem_key, expire_at, product_code, team_id) "
            "values ($1, $2, $3, $4::int, 0, $5, now() + ($6::int * interval '1 minute'), $7, $8) "
            "returning to_char(expire_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as expire_at",
            orderNo, userId, info.amountCents, channel, idemValue,
            std::to_string(kOrderExpireMinutes), sku, teamId);
        const std::string expireAt =
            rows.empty() ? "" : rows[0]["expire_at"].as<std::string>();

        std::string qrContent;
        std::string payUrl;
        if (ShouldUseMock(channel))
        {
            qrContent = MockQrContent(orderNo);
        }
        else if (!PaymentConfig::ChannelReady(channel))
        {
            db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0",
                            orderNo);
            result.setResult(ApiErrorCode::ApiError_PayProviderError,
                             std::string("支付渠道未配置: ") +
                                 (channel == 1 ? "支付宝" : "微信支付"));
            co_return result;
        }
        else
        {
            PayCreateResult created = co_await CreateProviderOrder(
                channel, orderNo, info.amountCents, info.description);
            if (!created.ok)
            {
                db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0",
                                orderNo);
                result.setResult(ApiErrorCode::ApiError_PayProviderError, created.error);
                co_return result;
            }
            qrContent = created.qrContent;
            payUrl = created.payUrl;
            db->execSqlSync(
                "update payment_order set qr_content = nullif($2, ''), "
                "       pay_url = nullif($3, ''), "
                "       provider_trade_no = coalesce(nullif($4, ''), provider_trade_no) "
                "where order_no = $1",
                orderNo, qrContent, payUrl, created.providerTradeNo);
        }
        if (ShouldUseMock(channel))
        {
            db->execSqlSync("update payment_order set qr_content = $2 where order_no = $1",
                            orderNo, qrContent);
        }

        fillOrder(orderNo, qrContent, payUrl, 0, expireAt);
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "CreateAddonOrder 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    co_return result;
}

Task<HttpResult> BillService::CreateOrderGroup(int userId, int64_t amountCents, const std::string &idemKey)
{
    HttpResult result;
    if (amountCents <= 0 || amountCents > kMaxAmountCents)
    {
        result.setResult(ApiErrorCode::ApiError_AmountInvalid);
        co_return result;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        // 幂等：同一 idemKey 直接返回原支付组
        if (!idemKey.empty())
        {
            auto exist = db->execSqlSync(
                "select pay_group from payment_order "
                "where user_id = $1 and idem_key in ($2::text, $3::text) and pay_group is not null limit 1",
                userId, idemKey + ":1", idemKey + ":2");
            if (!exist.empty())
            {
                const std::string groupNo = exist[0]["pay_group"].as<std::string>();

                // 上次下单时某渠道临时失败：订单仍待支付且没有二维码/收银台，重试时补建
                auto missing = db->execSqlSync(
                    "select order_no, channel::int as channel, amount_cents from payment_order "
                    "where pay_group = $1 and user_id = $2 and status = 0 "
                    "  and coalesce(qr_content, '') = '' and coalesce(pay_url, '') = ''",
                    groupNo, userId);
                for (const auto &r : missing)
                {
                    const int channel = r["channel"].as<int>();
                    if ((channel != 1 && channel != 2) || !PaymentConfig::ChannelReady(channel))
                    {
                        continue;
                    }
                    const std::string orderNo = r["order_no"].as<std::string>();
                    PayCreateResult created = co_await CreateProviderOrder(
                        channel, orderNo, r["amount_cents"].as<int64_t>(), "AutoPDMS 余额充值");
                    if (!created.ok)
                    {
                        LOG_WARN << "[Payment] 支付组补建渠道订单失败 orderNo=" << orderNo
                                 << " reason=" << created.error;
                        continue;
                    }
                    db->execSqlSync(
                        "update payment_order set qr_content = nullif($2, ''), pay_url = nullif($3, ''), "
                        "       provider_trade_no = coalesce(nullif($4, ''), provider_trade_no) "
                        "where order_no = $1",
                        orderNo, created.qrContent, created.payUrl, created.providerTradeNo);
                }

                HttpResult group = co_await GetOrderGroup(userId, groupNo);
                co_return group;
            }
        }

        std::vector<int> channels;
        for (int channel : {1, 2})
        {
            if (PaymentConfig::ChannelReady(channel))
            {
                channels.push_back(channel);
            }
        }
        if (channels.empty())
        {
            result.setResult(ApiErrorCode::ApiError_PayProviderError, "支付渠道未配置");
            co_return result;
        }

        Json::Value unavailable(Json::arrayValue);
        for (int channel : {1, 2})
        {
            if (!PaymentConfig::ChannelReady(channel))
            {
                Json::Value item;
                item["channel"] = channel;
                item["message"] = std::string(channel == 1 ? "支付宝" : "微信支付") + "暂未开通";
                unavailable.append(item);
            }
        }

        const std::string groupNo = GenerateGroupNo();
        bool anyPayable = false;
        for (int channel : channels)
        {
            const std::string orderNo = GenerateOrderNo();
            // 组内每单的幂等键加渠道后缀，保留 payment_order.idem_key 的唯一约束
            const std::string channelIdem = idemKey.empty() ? orderNo : idemKey + ":" + std::to_string(channel);
            db->execSqlSync(
                "insert into payment_order "
                "(order_no, user_id, amount_cents, channel, status, idem_key, pay_group, expire_at) "
                "values ($1, $2, $3, $4::int, 0, $5, $6, now() + ($7::int * interval '1 minute'))",
                orderNo, userId, amountCents, channel, channelIdem, groupNo, kOrderExpireMinutes);

            std::string qrContent;
            std::string payUrl;
            std::string providerTradeNo;
            if (channel == 9)
            {
                qrContent = MockQrContent(orderNo);
            }
            else
            {
                PayCreateResult created = co_await CreateProviderOrder(channel, orderNo, amountCents, "AutoPDMS 余额充值");
                if (!created.ok)
                {
                    // 保留待支付状态，同一次重试仍可补建渠道订单
                    Json::Value item;
                    item["channel"] = channel;
                    item["message"] = created.error.empty() ? "渠道下单失败" : created.error;
                    unavailable.append(item);
                    continue;
                }
                qrContent = created.qrContent;
                payUrl = created.payUrl;
                providerTradeNo = created.providerTradeNo;
            }
            if (!qrContent.empty() || !payUrl.empty())
            {
                anyPayable = true;
            }
            db->execSqlSync(
                "update payment_order set qr_content = nullif($2, ''), pay_url = nullif($3, ''), "
                "       provider_trade_no = coalesce(nullif($4, ''), provider_trade_no) "
                "where order_no = $1",
                orderNo, qrContent, payUrl, providerTradeNo);
        }

        if (!anyPayable)
        {
            db->execSqlSync("delete from payment_order where pay_group = $1 and user_id = $2 and status = 0",
                            groupNo, userId);
            std::string message = "支付渠道下单失败，请稍后重试";
            if (!unavailable.empty() && unavailable[0].isMember("message"))
            {
                message += "：" + unavailable[0]["message"].asString();
            }
            result.setResult(ApiErrorCode::ApiError_PayProviderError, message);
            co_return result;
        }

        auto rows = db->execSqlSync(
            "select order_no, amount_cents, channel::int as channel, status::int as status, "
            "       qr_content, pay_url, "
            "       (expire_at is not null and expire_at < now()) as expired, "
            "       to_char(expire_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as expire_at, "
            "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
            "       to_char(paid_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as paid_at "
            "from payment_order where pay_group = $1 and user_id = $2 order by channel",
            groupNo, userId);
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_DatabaseError);
            co_return result;
        }

        Json::Value orders(Json::arrayValue);
        bool paid = false;
        bool pending = false;
        for (const auto &r : rows)
        {
            orders.append(BuildOrderJson(r));
            const int status = r["status"].as<int>();
            if (status == 1)
            {
                paid = true;
            }
            else if (status == 0 && !r["expired"].as<bool>())
            {
                pending = true;
            }
        }

        result.jsondata["groupNo"] = groupNo;
        result.jsondata["amountCents"] = static_cast<Json::Int64>(amountCents);
        result.jsondata["paid"] = paid;
        result.jsondata["status"] = paid ? 1 : (pending ? 0 : 2);
        result.jsondata["expireAt"] = rows[0]["expire_at"].isNull() ? "" : rows[0]["expire_at"].as<std::string>();
        result.jsondata["orders"] = orders;
        result.jsondata["unavailable"] = unavailable;
        result.jsondata["balanceAfterCents"] = 0;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "CreateOrderGroup 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    co_return result;
}

Task<HttpResult> BillService::GetOrderGroup(int userId, const std::string &groupNo)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto load = [&]() {
            return db->execSqlSync(
                "select order_no, amount_cents, channel::int as channel, status::int as status, "
                "       qr_content, pay_url, "
                "       (expire_at is not null and expire_at < now()) as expired, "
                "       to_char(expire_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as expire_at, "
                "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
                "       to_char(paid_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as paid_at "
                "from payment_order where pay_group = $1 and user_id = $2 order by channel",
                groupNo, userId);
        };

        auto rows = load();
        if (rows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_OrderNotFound);
            co_return result;
        }

        // 回调可能丢失：轮询时对待支付订单主动查单（同一订单 4 秒内最多一次）
        bool refreshed = false;
        for (const auto &r : rows)
        {
            const std::string orderNo = r["order_no"].as<std::string>();
            const int status = r["status"].as<int>();
            const int channel = r["channel"].as<int>();
            if (status != 0 || r["expired"].as<bool>() || (channel != 1 && channel != 2) ||
                !PaymentConfig::ChannelReady(channel) || !ShouldQueryProvider(orderNo))
            {
                continue;
            }

            PayQueryResult query = co_await QueryProvider(channel, orderNo);
            if (query.ok)
            {
                if (query.paid)
                {
                    std::string settleError;
                    if (!SettleOrder(orderNo, channel, query.providerTradeNo, query.paidCents,
                                     "group-query", settleError))
                    {
                        LOG_WARN << "[Payment][group-query] 查单已支付但入账失败: orderNo=" << orderNo
                                 << " reason=" << settleError;
                    }
                    refreshed = true;
                }
                else if (query.closed)
                {
                    db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0",
                                    orderNo);
                    refreshed = true;
                }
            }
            else if (!query.error.empty())
            {
                LOG_DEBUG << "[Payment][group-query] 查单失败 orderNo=" << orderNo
                          << " reason=" << query.error;
            }
        }
        if (refreshed)
        {
            rows = load();
        }

        std::string paidOrderNo;
        for (const auto &r : rows)
        {
            if (r["status"].as<int>() == 1)
            {
                paidOrderNo = r["order_no"].as<std::string>();
                break;
            }
        }
        if (!paidOrderNo.empty())
        {
            co_await CloseSiblings(groupNo, paidOrderNo);
            rows = load();
        }

        // 兜底：同组两笔都已支付但退款申请未落库（结算时插入失败/并发遗漏）时补建
        int paidCount = 0;
        for (const auto &r : rows)
        {
            if (r["status"].as<int>() == 1)
            {
                ++paidCount;
            }
        }
        if (paidCount >= 2)
        {
            try
            {
                auto paidRows = db->execSqlSync(
                    "select order_no, user_id, amount_cents from payment_order "
                    "where pay_group = $1 and status = 1 order by paid_at asc nulls last, id asc",
                    groupNo);
                for (size_t i = 1; i < paidRows.size(); ++i)
                {
                    const auto &dup = paidRows[i];
                    CreateDuplicateRefundRequest(dup["order_no"].as<std::string>(),
                                                 dup["user_id"].as<int>(),
                                                 dup["amount_cents"].as<int64_t>());
                }
            }
            catch (const drogon::orm::DrogonDbException &e)
            {
                LOG_WARN << "[Payment] 补建重复支付退款申请失败: " << e.base().what();
            }
        }

        Json::Value orders(Json::arrayValue);
        bool paid = false;
        bool pending = false;
        for (const auto &r : rows)
        {
            orders.append(BuildOrderJson(r));
            const int status = r["status"].as<int>();
            if (status == 1)
            {
                paid = true;
            }
            else if (status == 0 && !r["expired"].as<bool>())
            {
                pending = true;
            }
        }

        Json::Value unavailable(Json::arrayValue);
        for (int channel : {1, 2})
        {
            if (!PaymentConfig::ChannelReady(channel))
            {
                Json::Value item;
                item["channel"] = channel;
                item["message"] = std::string(channel == 1 ? "支付宝" : "微信支付") + "暂未开通";
                unavailable.append(item);
            }
        }

        result.jsondata["groupNo"] = groupNo;
        result.jsondata["amountCents"] = static_cast<Json::Int64>(rows[0]["amount_cents"].as<int64_t>());
        result.jsondata["paid"] = paid;
        result.jsondata["status"] = paid ? 1 : (pending ? 0 : 2);
        result.jsondata["expireAt"] = rows[0]["expire_at"].isNull() ? "" : rows[0]["expire_at"].as<std::string>();
        result.jsondata["orders"] = orders;
        result.jsondata["unavailable"] = unavailable;
        result.jsondata["balanceAfterCents"] = 0;

        if (paid)
        {
            auto bal = db->execSqlSync("select balance_cents from user_balance where user_id = $1", userId);
            result.jsondata["balanceAfterCents"] =
                bal.empty() ? 0 : static_cast<Json::Int64>(bal[0]["balance_cents"].as<int64_t>());
        }
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "GetOrderGroup 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    co_return result;
}

Task<HttpResult> BillService::GetOrder(int userId, const std::string &orderNo)
{
    HttpResult result;
    auto db = drogon::app().getDbClient();
    try
    {
        auto load = [&]() -> std::optional<drogon::orm::Row> {
            auto rows = db->execSqlSync(
                "select order_no, amount_cents, channel::int as channel, status::int as status, "
                "       qr_content, pay_url, "
                "       (expire_at is not null and expire_at < now()) as expired, "
                "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
                "       to_char(paid_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as paid_at "
                "from payment_order where order_no = $1 and user_id = $2",
                orderNo, userId);
            if (rows.empty())
            {
                return std::optional<drogon::orm::Row>{};
            }
            return std::optional<drogon::orm::Row>{rows[0]};
        };

        auto row = load();
        if (!row.has_value())
        {
            result.setResult(ApiErrorCode::ApiError_OrderNotFound);
            co_return result;
        }

        int status = (*row)["status"].as<int>();
        const int channel = (*row)["channel"].as<int>();
        const bool expired = (*row)["expired"].as<bool>();

        // 回调可能丢失：轮询查单时主动向渠道确认一次（同一订单 4 秒内最多一次）
        if (status == 0 && !expired && (channel == 1 || channel == 2) &&
            PaymentConfig::ChannelReady(channel) && ShouldQueryProvider(orderNo))
        {
            PayQueryResult query = co_await QueryProvider(channel, orderNo);
            if (query.ok)
            {
                if (query.paid)
                {
                    std::string settleError;
                    if (!SettleOrder(orderNo, channel, query.providerTradeNo, query.paidCents, "query", settleError))
                    {
                        LOG_WARN << "[Payment][query] 查单已支付但入账失败: orderNo=" << orderNo
                                 << " reason=" << settleError;
                    }
                }
                else if (query.closed)
                {
                    db->execSqlSync("update payment_order set status = 2 where order_no = $1 and status = 0", orderNo);
                }
            }
            else if (!query.error.empty())
            {
                LOG_DEBUG << "[Payment][query] 查单失败 orderNo=" << orderNo << " reason=" << query.error;
            }
            row = load();
            if (!row.has_value())
            {
                result.setResult(ApiErrorCode::ApiError_OrderNotFound);
                co_return result;
            }
            status = (*row)["status"].as<int>();
        }

        result.jsondata["orderNo"] = (*row)["order_no"].as<std::string>();
        result.jsondata["amountCents"] = static_cast<Json::Int64>((*row)["amount_cents"].as<int64_t>());
        result.jsondata["channel"] = channel;
        result.jsondata["status"] = status;
        result.jsondata["paid"] = (status == 1);
        const std::string qrContent =
            (*row)["qr_content"].isNull() ? "" : (*row)["qr_content"].as<std::string>();
        result.jsondata["qrContent"] = qrContent;
        result.jsondata["payUrl"] = (*row)["pay_url"].isNull() ? "" : (*row)["pay_url"].as<std::string>();
        result.jsondata["qrPngUrl"] = BuildQrUrl(orderNo);
        result.jsondata["qrPngBase64"] = QrBase64For(qrContent, channel);
        result.jsondata["createdAt"] = (*row)["created_at"].as<std::string>();
        result.jsondata["paidAt"] = (*row)["paid_at"].isNull() ? "" : (*row)["paid_at"].as<std::string>();

        if (status == 1)
        {
            auto bal = db->execSqlSync("select balance_cents from user_balance where user_id = $1", userId);
            result.jsondata["balanceAfterCents"] =
                bal.empty() ? 0 : static_cast<Json::Int64>(bal[0]["balance_cents"].as<int64_t>());

            auto refunds = db->execSqlSync(
                "select id, refund_no, status::int as status, amount_cents, reason, review_remark, error_msg, "
                "       to_char(created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
                "       to_char(reviewed_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as reviewed_at, "
                "       to_char(refunded_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as refunded_at "
                "from payment_refund where order_no = $1 order by id desc limit 1",
                orderNo);
            if (!refunds.empty())
            {
                const auto &rf = refunds[0];
                Json::Value refund;
                refund["id"] = static_cast<Json::Int64>(rf["id"].as<long long>());
                refund["refundNo"] = rf["refund_no"].as<std::string>();
                const int rs = rf["status"].as<int>();
                refund["status"] = rs;
                refund["statusText"] = RefundService::StatusText(rs);
                refund["amountCents"] = static_cast<Json::Int64>(rf["amount_cents"].as<int64_t>());
                refund["reason"] = rf["reason"].isNull() ? "" : rf["reason"].as<std::string>();
                refund["reviewRemark"] = rf["review_remark"].isNull() ? "" : rf["review_remark"].as<std::string>();
                refund["errorMsg"] = rf["error_msg"].isNull() ? "" : rf["error_msg"].as<std::string>();
                refund["createdAt"] = rf["created_at"].as<std::string>();
                refund["reviewedAt"] = rf["reviewed_at"].isNull() ? "" : rf["reviewed_at"].as<std::string>();
                refund["refundedAt"] = rf["refunded_at"].isNull() ? "" : rf["refunded_at"].as<std::string>();
                result.jsondata["refund"] = refund;
            }
        }

        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "GetOrder 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    co_return result;
}

HttpResult BillService::ListOrders(int userId, int page, int size)
{
    HttpResult result;
    if (page <= 0)
    {
        page = 1;
    }
    if (size <= 0 || size > 100)
    {
        size = 20;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto countRows = db->execSqlSync(
            "select count(*) as total from payment_order where user_id = $1 and status = 1", userId);
        const int64_t total = countRows.empty() ? 0 : countRows[0]["total"].as<int64_t>();

        auto rows = db->execSqlSync(
            "select o.order_no, o.amount_cents, o.channel::int as channel, o.status::int as status, "
            "       to_char(o.paid_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as paid_at, "
            "       r.id as refund_id, r.refund_no, r.status::int as refund_status, "
            "       r.amount_cents as refund_amount_cents, r.reason as refund_reason, "
            "       r.review_remark as refund_review_remark, r.error_msg as refund_error, "
            "       to_char(r.created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as refund_created_at, "
            "       to_char(r.refunded_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as refund_refunded_at "
            "from payment_order o "
            "left join lateral ("
            "    select * from payment_refund where order_no = o.order_no order by id desc limit 1"
            ") r on true "
            "where o.user_id = $1 and o.status = 1 "
            "order by o.paid_at desc nulls last, o.id desc limit $2::int offset $3::int",
            userId, size, (page - 1) * size);

        Json::Value items(Json::arrayValue);
        for (const auto &r : rows)
        {
            Json::Value item;
            item["orderNo"] = r["order_no"].as<std::string>();
            item["amountCents"] = static_cast<Json::Int64>(r["amount_cents"].as<int64_t>());
            item["channel"] = r["channel"].as<int>();
            item["status"] = r["status"].as<int>();
            item["paidAt"] = r["paid_at"].isNull() ? "" : r["paid_at"].as<std::string>();
            if (!r["refund_id"].isNull())
            {
                Json::Value refund;
                refund["id"] = static_cast<Json::Int64>(r["refund_id"].as<long long>());
                refund["refundNo"] = r["refund_no"].as<std::string>();
                const int rs = r["refund_status"].as<int>();
                refund["status"] = rs;
                refund["statusText"] = RefundService::StatusText(rs);
                refund["amountCents"] = static_cast<Json::Int64>(r["refund_amount_cents"].as<int64_t>());
                refund["reason"] = r["refund_reason"].isNull() ? "" : r["refund_reason"].as<std::string>();
                refund["reviewRemark"] =
                    r["refund_review_remark"].isNull() ? "" : r["refund_review_remark"].as<std::string>();
                refund["errorMsg"] = r["refund_error"].isNull() ? "" : r["refund_error"].as<std::string>();
                refund["createdAt"] = r["refund_created_at"].as<std::string>();
                refund["refundedAt"] =
                    r["refund_refunded_at"].isNull() ? "" : r["refund_refunded_at"].as<std::string>();
                item["refund"] = refund;
            }
            items.append(item);
        }

        result.jsondata["total"] = static_cast<Json::Int64>(total);
        result.jsondata["page"] = page;
        result.jsondata["size"] = size;
        result.jsondata["items"] = items;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "[Bill] ListOrders 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult BillService::ListTransactions(int userId, int type, int page, int size)
{
    HttpResult result;
    if (page <= 0)
    {
        page = 1;
    }
    if (size <= 0 || size > 200)
    {
        size = 50;
    }

    auto db = drogon::app().getDbClient();
    try
    {
        auto countRows = db->execSqlSync(
            "select count(*) as total from balance_txn where user_id = $1 and ($2::int = 0 or type::int = $2::int)",
            userId, type);
        const int64_t total = countRows.empty() ? 0 : countRows[0]["total"].as<int64_t>();

        auto rows = db->execSqlSync(
            "select bt.id, bt.type::int as type, bt.amount_cents, bt.balance_after, bt.remark, "
            "       to_char(bt.created_at AT TIME ZONE 'Asia/Shanghai', 'YYYY-MM-DD HH24:MI:SS') as created_at, "
            "       coalesce(po.channel, po2.channel, 0)::int as channel "
            "from balance_txn bt "
            "left join payment_order po on po.id = bt.order_id "
            "left join payment_refund pr on pr.id = case when bt.ext_ref ~ '^refund:[0-9]+:' "
            "    then substring(bt.ext_ref from '^refund:([0-9]+):')::bigint end "
            "left join payment_order po2 on po2.order_no = pr.order_no "
            "where bt.user_id = $1 and ($2::int = 0 or bt.type::int = $2::int) "
            "order by bt.id desc limit $3::int offset $4::int",
            userId, type, size, (page - 1) * size);

        Json::Value items(Json::arrayValue);
        for (const auto &r : rows)
        {
            Json::Value item;
            item["id"] = static_cast<Json::Int64>(r["id"].as<int64_t>());
            item["type"] = r["type"].as<int>();
            item["amountCents"] = static_cast<Json::Int64>(r["amount_cents"].as<int64_t>());
            item["balanceAfterCents"] = static_cast<Json::Int64>(r["balance_after"].as<int64_t>());
            item["remark"] = r["remark"].isNull() ? "" : r["remark"].as<std::string>();
            item["createdAt"] = r["created_at"].as<std::string>();
            item["channel"] = r["channel"].as<int>();
            items.append(item);
        }

        result.jsondata["total"] = static_cast<Json::Int64>(total);
        result.jsondata["page"] = page;
        result.jsondata["size"] = size;
        result.jsondata["items"] = items;
        result.setResult(ApiErrorCode::ApiError_Success, "success");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "ListTransactions 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

HttpResult BillService::MockPaid(int userId, const std::string &orderNo)
{
    HttpResult result;
    if (!MockPayEnabled())
    {
        result.setResult(ApiErrorCode::ApiError_MockPayDisabled);
        return result;
    }
    auto db = drogon::app().getDbClient();
    try
    {
        auto orderRows = db->execSqlSync(
            "select status::int as status, channel::int as channel, amount_cents from payment_order where order_no = $1 and user_id = $2",
            orderNo, userId);
        if (orderRows.empty())
        {
            result.setResult(ApiErrorCode::ApiError_OrderNotFound);
            return result;
        }

        const int status = orderRows[0]["status"].as<int>();
        const int channel = orderRows[0]["channel"].as<int>();
        if (status == 2)
        {
            result.setResult(ApiErrorCode::ApiError_OrderStateInvalid);
            return result;
        }
        if (status == 1)
        {
            // 幂等：已支付直接返回当前余额，不重复入账
            auto bal = db->execSqlSync("select balance_cents from user_balance where user_id = $1", userId);
            result.jsondata["orderNo"] = orderNo;
            result.jsondata["paid"] = true;
            result.jsondata["balanceAfterCents"] =
                bal.empty() ? 0 : static_cast<Json::Int64>(bal[0]["balance_cents"].as<int64_t>());
            result.setResult(ApiErrorCode::ApiError_Success, "already paid");
            return result;
        }

        std::string settleError;
        if (!SettleOrder(orderNo, channel, "", orderRows[0]["amount_cents"].as<int64_t>(), "mock", settleError))
        {
            result.setResult(ApiErrorCode::ApiError_DatabaseError, settleError);
            return result;
        }

        auto bal = db->execSqlSync(
            "select balance_cents from user_balance where user_id = $1", userId);
        result.jsondata["orderNo"] = orderNo;
        result.jsondata["paid"] = true;
        result.jsondata["amountCents"] = static_cast<Json::Int64>(orderRows[0]["amount_cents"].as<int64_t>());
        result.jsondata["balanceAfterCents"] =
            bal.empty() ? 0 : static_cast<Json::Int64>(bal[0]["balance_cents"].as<int64_t>());
        result.setResult(ApiErrorCode::ApiError_Success, "paid");
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "MockPaid 失败: " << e.base().what();
        result.setResult(ApiErrorCode::ApiError_DatabaseError);
    }
    return result;
}

NotifyReply BillService::HandleAlipayNotify(const std::string &body,
                                           const std::map<std::string, std::string> &headers)
{
    NotifyReply reply;
    PayNotifyResult notify = AlipayProvider::ParseNotify(body);
    LogCallback(notify.orderNo, 1, body, headers, notify.ok);

    if (!notify.ok)
    {
        reply.message = notify.error;
        LOG_WARN << "[Payment][alipay-notify] " << notify.error;
        return reply;
    }
    if (!notify.paid)
    {
        // 非成功状态（如 WAIT_BUYER_PAY / TRADE_CLOSED）只确认收到，不入账
        reply.ok = true;
        reply.message = "success";
        return reply;
    }

    std::string error;
    if (!SettleOrder(notify.orderNo, 1, notify.providerTradeNo, notify.paidCents, "alipay-notify", error))
    {
        reply.message = error;
        return reply;
    }
    reply.ok = true;
    reply.message = "success";
    return reply;
}

NotifyReply BillService::HandleWechatNotify(const std::string &body,
                                           const std::map<std::string, std::string> &headers)
{
    NotifyReply reply;
    PayNotifyResult notify = WechatPayProvider::ParseNotify(headers, body);
    LogCallback(notify.orderNo, 2, body, headers, notify.ok);

    if (!notify.ok)
    {
        reply.message = notify.error;
        LOG_WARN << "[Payment][wechat-notify] " << notify.error;
        return reply;
    }
    if (!notify.paid)
    {
        reply.ok = true;
        reply.message = "成功";
        return reply;
    }

    std::string error;
    if (!SettleOrder(notify.orderNo, 2, notify.providerTradeNo, notify.paidCents, "wechat-notify", error))
    {
        reply.message = error;
        return reply;
    }
    reply.ok = true;
    reply.message = "成功";
    return reply;
}

Task<void> BillService::ReconcileClosedSiblings()
{
    if(app().getCustomConfig()["BotCheckout"].get("CloseExpired",false).asBool()){
        try {
            app().getDbClient()->execSqlSync("update bot_grant set draft=null, draft_op=null, confirm_hash=null, confirm_until=null "
                "where confirm_until<=now() and draft_op='invoice'");
            auto stale=app().getDbClient()->execSqlSync("select user_id,order_no from payment_order "
                "where status=0 and pay_group is null and expire_at<=now() order by expire_at limit 10");
            for(const auto &r:stale)
                co_await ClosePersonalOrder(r["user_id"].as<int>(),r["order_no"].as<std::string>());
        } catch(...) { LOG_WARN << "Expired order reconciliation failed"; }
    }

    auto db = drogon::app().getDbClient();
    try
    {
        // 只补偿“组内另一笔已支付、自己被关闭”的订单：这是关单与付款并发的主要窗口
        auto rows = db->execSqlSync(
            "select o.order_no, o.channel::int as channel "
            "from payment_order o "
            "join payment_order p on p.pay_group = o.pay_group and p.status = 1 "
            "where o.status = 2 and o.pay_group is not null "
            "  and o.created_at > now() - interval '2 hours' "
            "  and o.channel in (1, 2) "
            "  and (coalesce(o.qr_content, '') <> '' or coalesce(o.pay_url, '') <> '') "
            "limit 100");

        for (const auto &r : rows)
        {
            const std::string orderNo = r["order_no"].as<std::string>();
            const int channel = r["channel"].as<int>();
            if (!PaymentConfig::ChannelReady(channel) || !ShouldQueryClosed(orderNo))
            {
                continue;
            }

            PayQueryResult query = co_await QueryProvider(channel, orderNo);
            if (!query.ok || !query.paid)
            {
                continue;
            }

            LOG_WARN << "[Payment][reconcile] 已关闭订单收到支付，按已支付入账 orderNo=" << orderNo;
            std::string settleError;
            if (!SettleOrder(orderNo, channel, query.providerTradeNo, query.paidCents, "reconcile", settleError))
            {
                LOG_WARN << "[Payment][reconcile] 入账失败 orderNo=" << orderNo << " reason=" << settleError;
            }
        }
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "[Payment][reconcile] 查询待补偿订单失败: " << e.base().what();
    }
    co_return;
}

bool BillService::GetQrPng(const std::string &orderNo, std::string &png)
{
    png.clear();
    auto db = drogon::app().getDbClient();
    try
    {
        auto rows = db->execSqlSync(
            "select qr_content, channel::int as channel from payment_order where order_no = $1",
            orderNo);
        if (rows.empty())
        {
            return false;
        }
        const int channel = rows[0]["channel"].as<int>();
        const std::string qrContent = rows[0]["qr_content"].isNull() ? "" : rows[0]["qr_content"].as<std::string>();
        if (channel == 9 || qrContent.empty())
        {
            return false;
        }
        png = RenderQrPng(qrContent);
        return !png.empty();
    }
    catch (const drogon::orm::DrogonDbException &e)
    {
        LOG_ERROR << "[Payment] 读取二维码失败: " << e.base().what();
        return false;
    }
}

} // namespace Services
} // namespace UEAdminAPI

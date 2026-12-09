#pragma once

// 套餐周期价折算：对外展示（GET /api/plan/list）与下单金额（BillService）
// 必须共用同一份口径，否则页面显示一个价、实际扣另一个价。

namespace UEAdminAPI {
namespace utils {

// 按年付价反推某个周期的应收金额（元）。
//
// 口径：打折的是年付——月付 / 季付按原价，承诺一整年才给 9 折，因此
//   年付 = 月付年化 × 0.9  →  月付 = 年付 ÷ 0.9 ÷ 12
// 整数运算并四舍五入到元：月付 = (年付 × 10 + 54) ÷ 108；季付取月付的三倍，
// 保证季付年化与月付年化一致。
// 例：标准版年付 6800 → 月付 630、季付 1890，年化 7560，约为年付的 9 折（6804）。
inline int DerivePeriodPrice(int yearPrice, int months)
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

// 从 plan_config 一行算出指定月数的应收金额（元）。
//
// price_month / price_quarter 为 NULL（hasMonth / hasQuarter = false）时按年付反推；
// 显式填了数值（含 0）则以后台配置为准——填 0 表示该套餐不开放这个周期，
// 例如 PDMS 只卖年付，月付 / 季付都是 0，调用方据此拒绝下单。
inline int PeriodPriceFromConfig(int yearPrice,
                                 bool hasMonth,
                                 int monthPrice,
                                 bool hasQuarter,
                                 int quarterPrice,
                                 int months)
{
    if (months <= 0)
    {
        return 0;
    }
    if (months % 12 == 0)
    {
        return yearPrice > 0 ? yearPrice * (months / 12) : 0;
    }
    if (months == 1)
    {
        return hasMonth ? monthPrice : DerivePeriodPrice(yearPrice, 1);
    }
    if (months == 3)
    {
        return hasQuarter ? quarterPrice : DerivePeriodPrice(yearPrice, 3);
    }
    return DerivePeriodPrice(yearPrice, months);
}

} // namespace utils
} // namespace UEAdminAPI

-- 0035 修「加量包比套餐便宜」与「越大的套餐越不划算」
--
-- 背景一：加量包单价低于套餐单价（倒挂）
--   加量包 500 积分卖 59 元 = 0.118 元/积分；
--   标准版 6800 元/年、原 4,000 积分/月 = 0.1417 元/积分。
--   溢价只有 0.83 倍（是反的），用户只买包、不升套餐。
--   对标 WorkBuddy：其加量包对标准版连包月的溢价是 2.86 倍。
--
-- 背景二：套餐越大，每积分反而越贵
--   改前：plus 0.1417 / pro 0.1400 / max 0.1658 元/积分，
--   旗舰版比标准版贵 17%，与「量大从优」相反。
--
-- 处理（不动任何标价，只调整每月积分额度）
--   plus  4,000 →  5,000 积分/月（500M tokens）  = 6800/60000  = 0.1133 元/积分
--   pro  10,000 → 12,500 积分/月（1.25G tokens）= 16800/150000 = 0.1120 元/积分
--   max  20,000 → 30,000 积分/月（3G tokens）   = 39800/360000 = 0.1106 元/积分
--
--   改后梯度 0.1133 > 0.1120 > 0.1106，单调递减；
--   加量包 0.118 相对标准版溢价 1.04 倍，倒挂消除。
--   满额毛利（按 0.09 元/积分成本）：21% / 19.6% / 18.6%。
--
-- 注意
--   1. plan_config.credits 只是客户端展示值；真正生效的月度额度在
--      controllers/AiController.cc 的 TokenQuotaForPlan()（含默认值），
--      以及 config.yaml 的 Subscription.TokenQuota（配了就覆盖代码默认值）。
--      **三处必须同步**，否则会出现「卡片显示 12500、实际只给 10000」。
--   2. max 的 token 额度 3,000,000,000 超出 int32 范围。代码里读配置用的是
--      Json::Value::isInt()/asInt()，该分支对超界值不成立，会回落到
--      TokenQuotaForPlan() 里的硬编码默认值——两处数值已保持一致，结果相同。

UPDATE plan_config
   SET credits    = 5000,
       updated_at = now()
 WHERE code = 'plus';

UPDATE plan_config
   SET credits    = 12500,
       updated_at = now()
 WHERE code = 'pro';

UPDATE plan_config
   SET credits    = 30000,
       updated_at = now()
 WHERE code = 'max';

-- 0033 模型不再分档：ai_setting 只留 defaultModel
--
-- 背景
--   0032 让上游能声明承载哪些模型，但 ai_setting 里仍是 tiers.standard /
--   tiers.flagship 两档。两档同时存在会出现「设置页显示标准模型，实际请求
--   却按旗舰档计费」这类分叉，而且套餐仍然被写进 plans 里，与「任何套餐都能
--   选全部开放模型，只有积分不同」相矛盾。
--
-- 本次改变
--   1. 把老数据里的 tiers.standard.model 搬成 defaultModel（旗舰档丢弃，
--      它只是同一批模型的另一个默认指向，没有独立语义）。
--   2. 从 ai_setting.data 里删掉 tiers 键，接口也不再下发。
--   3. ai_usage_log.model_tier 只作为历史列保留，新数据统一写 'model'。
--
-- 兼容
--   服务端 ParseAiSettings 仍能读老 tiers.standard.model（接成 defaultModel），
--   所以回滚到旧版本也不会因为缺字段而读不到模型。

UPDATE ai_setting
SET data = jsonb_set(
        data - 'tiers',
        '{defaultModel}',
        coalesce(
            data #> '{defaultModel}',
            data #> '{tiers,standard,model}',
            to_jsonb(''::text)
        ),
        true
    ),
    updated_at = now()
WHERE data ? 'tiers';

COMMENT ON COLUMN ai_usage_log.model_tier IS
    '历史列：standard / flagship / model。模型已不分档，新数据固定写 model';

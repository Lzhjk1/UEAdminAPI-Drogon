-- 0032 开放模型由厂商管理
--
-- 背景
--   以前「哪个模型能用」绑在套餐档位上：standard / flagship 两档，旗舰档还要
--   高级版以上套餐才开放，改一个模型要动代码里的档位定义，Studio 里也只列
--   两三个名字。客户要的是「厂商开放哪些模型，Studio 就列哪些」。
--
-- 本次改变
--   1. 上游自己声明它能承载哪些模型（supported_models），一个上游可带多个模型，
--      同一模型也可以被多个上游承载，调用时按 priority 取第一个能用的。
--   2. 档位（standard / flagship）退化成「没指定模型时的默认模型」，不再限制套餐。
--   3. 计费只看积分消耗：模型条目带 price（元 / 百万 tokens），
--      倍率 = price ÷ 2.00（基准单价），套餐不再影响可选范围。
--
-- 兼容
--   老数据没有 supported_models 时按 [] 处理，回落到 model_standard /
--   model_flagship 两列；两列保留不删，老客户端读到的行为不变。

ALTER TABLE ai_upstream
    ADD COLUMN IF NOT EXISTS supported_models jsonb NOT NULL DEFAULT '[]'::jsonb;

ALTER TABLE team_ai_provider
    ADD COLUMN IF NOT EXISTS supported_models jsonb NOT NULL DEFAULT '[]'::jsonb;

COMMENT ON COLUMN ai_upstream.supported_models IS
    '该上游能承载的 model id 列表；空数组表示沿用 model_standard / model_flagship';
COMMENT ON COLUMN team_ai_provider.supported_models IS
    '企业自带 Key 可用的 model id 列表；空数组表示不限制';

CREATE INDEX IF NOT EXISTS idx_ai_upstream_supported_models
    ON ai_upstream USING gin (supported_models);

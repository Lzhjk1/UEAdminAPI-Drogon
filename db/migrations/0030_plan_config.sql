-- 0029 套餐与订阅价格：服务端唯一来源
--
-- 背景
--   套餐价格原先硬编码在客户端桥（ue-ai-cad/bridge/server.py 的 PLANS），
--   每次调价都要重新打包发版，老版本客户端还会一直显示旧价。
--   本表把「对外销售的套餐定义与价格」搬到服务端，客户端通过
--   GET /api/plan/list 拉取，运维改这张表即可生效（客户端缓存 TTL 约 5 分钟）。
--
-- 设计
--   一行一个套餐，按 sort_order 下发。
--   price_month / price_quarter 为 NULL 时，接口按年费自动折算
--     （年费 × 月数 × 9 ÷ 120，即「年费折算后 9 折」）；
--   填了具体数值则以后台为准，便于对个别套餐做专项折扣。
--   status = 1 生效，2 下架（接口不再下发，历史 team_subscription 记录不受影响）。
--
-- 注意
--   本迁移只插入缺失的套餐，不覆盖已有行（ON CONFLICT DO NOTHING），
--   重复执行不会把运维改过的价格打回默认值。

CREATE TABLE IF NOT EXISTS plan_config
(
    code          text PRIMARY KEY,
    name          text        NOT NULL,
    tag           text        NOT NULL DEFAULT '',
    price_year    integer     NOT NULL DEFAULT 0,
    price_month   integer,
    price_quarter integer,
    seats         integer     NOT NULL DEFAULT 1,
    extra_seat    integer     NOT NULL DEFAULT 0,
    cloud_gb      integer     NOT NULL DEFAULT 0,
    credits       integer     NOT NULL DEFAULT 0,
    support       text        NOT NULL DEFAULT '标准支持',
    quote_only    boolean     NOT NULL DEFAULT false,
    descr         text        NOT NULL DEFAULT '',
    highlights    jsonb       NOT NULL DEFAULT '[]'::jsonb,
    sort_order    integer     NOT NULL DEFAULT 0,
    status        smallint    NOT NULL DEFAULT 1,
    updated_at    timestamptz NOT NULL DEFAULT now(),
    updated_by    integer
);

COMMENT ON TABLE plan_config IS '对外销售的套餐与价格；客户端 GET /api/plan/list 拉取';
COMMENT ON COLUMN plan_config.price_year IS '年付价（元，含税）；月付/季付留空时按此折算';
COMMENT ON COLUMN plan_config.price_month IS '月付价（元）；NULL = 按年费折算后 9 折';
COMMENT ON COLUMN plan_config.price_quarter IS '季付价（元）；NULL = 按年费折算后 9 折';
COMMENT ON COLUMN plan_config.quote_only IS 'true = 按服务报价，客户端价格后加「起」';
COMMENT ON COLUMN plan_config.status IS '1 生效 2 下架';

INSERT INTO plan_config
    (code, name, tag, price_year, price_month, price_quarter, seats, extra_seat, cloud_gb,
     credits, support, quote_only, descr, highlights, sort_order)
VALUES
    ('free', '免费版', '个人 / 体验', 0, NULL, NULL, 1, 0, 0, 100, '标准支持', false,
     '每月 100 积分；自带模型（BYOK / CLI）',
     '["每月 100 积分（内置 AI）", "自带模型（BYOK / CLI）", "MCP / 技能 / 本地工程", "在线更新"]'::jsonb,
     0),
    ('plus', '标准版', '小团队', 6800, NULL, NULL, 4, 1700, 10, 4000, '标准支持', false,
     '小团队的第一个 AI 设计席位包',
     '["AI 对话与批量任务", "团队共享积分池", "团队协作与权限", "在线更新"]'::jsonb,
     1),
    ('pro', '高级版', '标准团队', 16800, NULL, NULL, 10, 1700, 50, 10000, '标准支持', false,
     '标准管道 / 支吊架设计团队',
     '["标准版全部能力", "团队共享积分池", "团队协作与权限", "在线更新"]'::jsonb,
     2),
    ('max', '旗舰版', '设计院部门', 39800, NULL, NULL, 30, 1400, 200, 20000, '标准支持', true,
     '多专业部门 / 大型项目组',
     '["高级版全部能力", "团队共享积分池", "团队协作与权限", "在线更新"]'::jsonb,
     3),
    -- AutoPDMS 网络授权：不是席位套餐，客户端单列展示，不进套餐卡片。
    -- 只按年授权，月付/季付显式填 0（NULL 会被当成「自动折算」算出月供价）。
    ('pdms', 'AutoPDMS 网络授权', '', 50000, 0, 0, 0, 0, 0, 0, '标准支持', true,
     '不限节点；与平台订阅分开计费，可单独开通',
     '[]'::jsonb,
     9)
ON CONFLICT (code) DO NOTHING;

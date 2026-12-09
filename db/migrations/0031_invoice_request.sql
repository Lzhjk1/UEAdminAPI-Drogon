-- 0031 在线开票申请
--
-- 背景
--   原来客户端只在本地生成一张「开票申请单」让客户自己发邮件，服务端没有任何记录：
--   客户看不到进度，财务也拿不到待办清单，只能靠翻邮箱。
--   本表把申请落到服务端，形成「客户提交 → 厂商开票 → 客户查状态」的闭环。
--
-- 状态机
--   1 待开票 → 2 已开票（回填发票号 / 电子发票地址）
--            → 3 已驳回（回填驳回原因，客户可改后重提）
--            → 4 已取消（客户自行撤销，仅待开票状态可取消）
--
-- 权限
--   客户侧提交与查询限团队管理员；厂商侧由 team.is_vendor 的团队管理员或超级管理员处理。
--
-- 注意
--   invoice_no / invoice_url 是开票后人工回填的结果，不是接口自动生成；
--   发票本身由财务系统开具，本表只是受理与进度记录。

CREATE TABLE IF NOT EXISTS invoice_request
(
    id            bigserial PRIMARY KEY,
    team_id       integer     NOT NULL REFERENCES team (id),
    user_id       integer     NOT NULL REFERENCES "user" (id),
    invoice_type  text        NOT NULL DEFAULT 'normal',  -- normal 普票 / special 专票
    title         text        NOT NULL DEFAULT '',        -- 单位名称（发票抬头）
    tax_no        text        NOT NULL DEFAULT '',        -- 纳税人识别号
    content       text        NOT NULL DEFAULT '软件订阅服务费',
    amount_cents  bigint      NOT NULL CHECK (amount_cents > 0),
    email         text        NOT NULL DEFAULT '',        -- 接收电子发票的邮箱
    address       text        NOT NULL DEFAULT '',        -- 专票：注册地址
    phone         text        NOT NULL DEFAULT '',        -- 专票：注册电话
    bank          text        NOT NULL DEFAULT '',        -- 专票：开户银行
    bank_account  text        NOT NULL DEFAULT '',        -- 专票：银行账号
    order_nos     text[]      NOT NULL DEFAULT '{}',      -- 关联的支付订单号
    remark        text        NOT NULL DEFAULT '',
    status        smallint    NOT NULL DEFAULT 1,
    invoice_no    text        NOT NULL DEFAULT '',        -- 开票后回填
    invoice_url   text        NOT NULL DEFAULT '',        -- 电子发票下载地址，开票后回填
    reject_reason text        NOT NULL DEFAULT '',
    handled_by    integer,
    handled_at    timestamptz,
    created_at    timestamptz NOT NULL DEFAULT now(),
    updated_at    timestamptz NOT NULL DEFAULT now(),
    CONSTRAINT ck_invoice_request_type CHECK (invoice_type IN ('normal', 'special')),
    CONSTRAINT ck_invoice_request_status CHECK (status IN (1, 2, 3, 4))
);

CREATE INDEX IF NOT EXISTS idx_invoice_request_team
    ON invoice_request (team_id, created_at DESC);

CREATE INDEX IF NOT EXISTS idx_invoice_request_status
    ON invoice_request (status, created_at DESC);

COMMENT ON TABLE invoice_request IS '在线开票申请：客户提交，厂商回填发票号后闭环';
COMMENT ON COLUMN invoice_request.status IS '1 待开票 / 2 已开票 / 3 已驳回 / 4 已取消';
COMMENT ON COLUMN invoice_request.amount_cents IS '申请开票金额（分），与支付订单金额口径一致';
COMMENT ON COLUMN invoice_request.invoice_no IS '开票后由厂商回填的发票号码，不是接口自动生成';

-- 新建表默认只有建表角色有权限，应用账号读不到会报 -104。
-- 用 pg_roles 判存在，保证在空库跑迁移时也不报错（应用账号在空库尚未创建）。
DO $$
BEGIN
    IF EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'UEAdminAPI_drogon_user') THEN
        GRANT ALL PRIVILEGES ON invoice_request TO "UEAdminAPI_drogon_user";
        GRANT USAGE, SELECT ON SEQUENCE invoice_request_id_seq TO "UEAdminAPI_drogon_user";
    END IF;
END
$$;

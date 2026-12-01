-- 0029 GitLab 同步补偿任务表
--
-- 背景
--   用户注册不再强依赖 GitLab（创建账号、邀请加入默认项目、创建 Impersonation Token）。
--   当 GitLab 服务不可用或任一步骤失败时，注册仍正常完成，并将断点状态写入本表，
--   待 GitLab 上线后通过后台恢复接口或定时任务按步骤补偿执行。

CREATE TABLE IF NOT EXISTS gitlab_sync_task
(
    id              serial PRIMARY KEY,
    user_id         integer NOT NULL UNIQUE REFERENCES "user" (id) ON DELETE CASCADE,
    username        text    NOT NULL,
    email           text    NOT NULL,
    password_enc    text,
    project_id      integer NOT NULL DEFAULT 1,
    access_level    integer NOT NULL DEFAULT 30,
    gitlab_user_id  integer,
    failed_step     text    NOT NULL,
    status          text    NOT NULL DEFAULT 'pending',
    retry_count     integer NOT NULL DEFAULT 0,
    last_error      text,
    last_attempt_at timestamptz,
    created_at      timestamptz NOT NULL DEFAULT now(),
    updated_at      timestamptz NOT NULL DEFAULT now(),
    CONSTRAINT gitlab_sync_task_failed_step_chk
        CHECK (failed_step IN ('create_user', 'invite_project', 'create_token', 'done')),
    CONSTRAINT gitlab_sync_task_status_chk
        CHECK (status IN ('pending', 'succeeded', 'abandoned'))
);

CREATE INDEX IF NOT EXISTS idx_gitlab_sync_task_status
    ON gitlab_sync_task (status, updated_at);

COMMENT ON TABLE gitlab_sync_task IS '注册联动 GitLab 失败后的补偿任务表（支持断点续跑）';
COMMENT ON COLUMN gitlab_sync_task.user_id IS '本地 user.id，唯一，用户删除时级联清理';
COMMENT ON COLUMN gitlab_sync_task.password_enc IS 'AES-256-GCM 密文密码，仅在 create_user 阶段保留，建号成功后立即清空';
COMMENT ON COLUMN gitlab_sync_task.project_id IS '待加入的 GitLab 默认项目 ID';
COMMENT ON COLUMN gitlab_sync_task.access_level IS 'GitLab 项目权限级别（默认 30 = Developer）';
COMMENT ON COLUMN gitlab_sync_task.gitlab_user_id IS '已创建的 GitLab 用户 ID（用于断点恢复与幂等）';
COMMENT ON COLUMN gitlab_sync_task.failed_step IS '当前断点步骤：create_user / invite_project / create_token / done';
COMMENT ON COLUMN gitlab_sync_task.status IS '任务状态：pending / succeeded / abandoned';

# 已知问题

> 本文件记录项目当前已知、但不影响主流程修复或需要外部环境配合的问题。

## GitLab 创建 Impersonation Token 偶发失败

- **现象**：运行 pytest 时，创建测试用户接口偶发返回错误码 `-604`（`ApiError_GitLabAccountCreationFailure` / 创建 GitLab Impersonation Token 失败）。复现用例示例：`tests/test_user_manage.py::test_update_email_already_bound`。
- **原因**：原用户注册流程会强依赖同步调用外部 GitLab 服务（`config.yaml` 中 `GitLab.ApiHost`，当前为 `pidgin.uesoft.com`）创建账号、邀请项目及签发 Impersonation Token；当 GitLab 离线、令牌过期、超时或触发限流时会导致注册接口报错。
- **影响**：已解决阻断问题。当前注册流程已改为弱依赖：本地账号与个人团队创建成功后即返回成功，失败的 GitLab 步骤与断点状态记入 `gitlab_sync_task` 数据表，并在 GitLab 恢复上线后通过定时任务或 `/api/gitlab/sync/recover` 按断点续跑完成同步。
- **处理建议**：
  - 定期检查 `GitLab.AdminToken` 有效性（例如令牌过期会触发 401 `invalid_token`）并更新配置。
  - 可通过 `GET /api/gitlab/sync/tasks` 查看待补偿记录，或调用 `POST /api/gitlab/sync/recover` 手动触发补偿。
- **状态**：已解耦缓解（失败入表 + 断点补偿恢复）。

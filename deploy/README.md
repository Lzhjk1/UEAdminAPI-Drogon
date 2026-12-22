# UEAdminAPI 蓝绿无缝发布与外置 Redis 运维手册

本目录提供单机环境（`im.uesoft.com` / `debianroasal`）下的 **Docker 蓝绿双槽位 + Nginx 热切换** 发布脚本与外置 Redis 配置模板，用于在不中断线上请求的前提下完成版本升级与秒级回滚。

## 文件说明

- `deploy-bluegreen.sh`：蓝绿发布脚本（`status` / `migrate` / `deploy` / `switch` / `rollback` / `retire-old`）。
- `bluegreen.env.example`：蓝绿环境配置模板（含容器挂载与 `UE_REDIS_*` 环境变量）。
- `nginx-ueadmin-bluegreen.conf.example`：`nginx.conf` 最小改造片段。
- `docker-compose.redis.yml`：生产独立的 Redis 8 容器编排示例（AOF 持久化 + 密码认证 + 仅监听本机回环）。

## 正式服 `im.uesoft.com` 首次 0 停机接入流程

> 以下步骤可在当前 `UEAdminAPI_drogon`（占用 `6666`）正常提供服务期间直接完成，无需中断线上业务。

### 1. 启动外部 Redis 服务

```bash
mkdir -p /home/roasal/UEAdminAPI_Drogon/redis
# 生成强密码写入 /home/roasal/UEAdminAPI_Drogon/redis/.env 与 redis.env（chmod 600）
docker compose -f docker-compose.redis.yml up -d
```

> 建议让 `ueadmin_redis` 同时加入 `ueadminapi_drogon_default` 网络，容器间直连 `UE_REDIS_HOST=ueadmin_redis`，避免依赖 `host.docker.internal`。

### 2. 改造 Nginx 为可热切 `upstream`（首次无缝切换）

1. 先写入初始 upstream 文件指向现网 `6666`：
   ```bash
   echo 'server 127.0.0.1:6666 max_fails=2 fail_timeout=5s;' | sudo tee /etc/nginx/conf.d/ueadmin_upstream.inc
   ```
2. 按 `nginx-ueadmin-bluegreen.conf.example` 调整 `/etc/nginx/nginx.conf`。
3. 校验并热重载（0 停机）：
   ```bash
   sudo nginx -t && sudo nginx -s reload
   ```

### 3. 数据库迁移铁律（先备库、向后兼容、限锁超时、回滚不删库）

1. 新版表结构必须遵守 **Expand-and-Contract**：先跑增量兼容迁移（如 `0036_bot_grants.sql`、`0037_bot_signals.sql` 均为新增表，不影响运行中的旧版本）。
2. 使用脚本执行迁移（自动先 `pg_dump` 逻辑备份，且以 `SET lock_timeout = '3s'` 防止拿锁阻塞线上流量）：
   ```bash
   sudo ./deploy-bluegreen.sh migrate db/migrations/0036_bot_grants.sql db/migrations/0037_bot_signals.sql
   ```

### 4. 部署新槽位、探活并热切

1. **务必使用固定短哈希标签**（如 `roasal55/ueadmin-api-drogon:<short_sha>`），不要使用会相互覆盖的 `:latest`：
   ```bash
   sudo ./deploy-bluegreen.sh deploy roasal55/ueadmin-api-drogon:<new_sha>
   ```
   此时新容器运行在 `127.0.0.1:6662`（`green`），可通过本地 `curl` 先验证接口与 Redis 连通性，**现网流量仍在旧容器**。
2. 确认新槽位正常后执行热切：
   ```bash
   sudo ./deploy-bluegreen.sh switch green
   ```
3. 观察 5～15 分钟（确认日志、支付/登录/MFA 均正常，期间可 1 秒 `sudo ./deploy-bluegreen.sh rollback` 切回 `6666`）。
4. 稳定后将旧槽位转为冷备（停止但不删除旧容器，防止 `DeltaBuilder` / 定时对账任务双跑）：
   ```bash
   sudo ./deploy-bluegreen.sh retire-old
   ```
   即使转为冷备，若数小时内仍需回滚，`sudo ./deploy-bluegreen.sh rollback` 也会在 ~1–2 秒内自动拉起旧容器 + 健康检查 + Nginx 切回。

## 日常后续发布

每次只需：
```bash
sudo ./deploy-bluegreen.sh deploy roasal55/ueadmin-api-drogon:<next_sha>
# 验证新端口 ok 后：
sudo ./deploy-bluegreen.sh switch <blue_or_green>
# 观察 5~15 分钟无异常后：
sudo ./deploy-bluegreen.sh retire-old
```
脚本会自动在 `blue`（`6661`）与 `green`（`6662`）之间交替部署与切换。

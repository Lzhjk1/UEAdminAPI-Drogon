-- 0034 用户名一经使用不得复用
--
-- 背景
--   注销走的是物理删除：user 行被删掉，身份字段备份进 user_deleted。
--   但查重只看 user 表，于是删掉的用户名可以被新账号重新注册。
--   后果是历史工单、GitLab 账号、审计日志里的用户名会指向另一个人，
--   而 GitLab 侧用户名还是全局唯一的，重名账号在同步时必然撞车。
--
-- 本次改变
--   1. user_deleted(name) 加唯一索引：一张已用用户名的台账，不允许重复记账。
--   2. user(name) 加唯一索引：把「代码里查重」升级为「数据库兜底」，
--      并发注册时不会因为两次查重都通过而插进两行同名。
--
-- 兼容
--   两张表当前都没有内部重名（已核对），加索引不会失败。
--   已存在的「user_deleted 有、user 也有」的同名记录是本次要禁止的历史现象，
--   不去清理：那些是测试残留，清理会破坏「哪次注销对应哪个 id」的追溯。

CREATE UNIQUE INDEX IF NOT EXISTS uq_user_deleted_name
    ON user_deleted (name);

CREATE UNIQUE INDEX IF NOT EXISTS uq_user_name
    ON "user" (name);

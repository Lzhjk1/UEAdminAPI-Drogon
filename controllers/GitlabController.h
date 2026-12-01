/**
 * @file GitlabController.h
 * @brief GitLab API控制器头文件
 * @details 该文件定义了GitLab相关的HTTP接口控制器
 * @version 1.0
 * @author UEAdminAPI团队
 * @date 2023-08-28
 */

#pragma once

#include <drogon/HttpController.h>

using namespace drogon;

class GitlabController : public drogon::HttpController<GitlabController>
{
public:
    METHOD_LIST_BEGIN
    // 用户管理相关接口：GitLab 管理员 Token 能直接操作用户与 Impersonation Token，
    // 必须与后台同等保护，禁止匿名调用。
    ADD_METHOD_TO(GitlabController::createUser, "/api/gitlab/user/create", Post, "AuthFilter", "SuperAdminFilter");
    ADD_METHOD_TO(GitlabController::deleteUser, "/api/gitlab/user/delete", Post, "AuthFilter", "SuperAdminFilter");
    ADD_METHOD_TO(GitlabController::modifyUserPassword, "/api/gitlab/user/password", Post, "AuthFilter", "SuperAdminFilter");
    ADD_METHOD_TO(GitlabController::createImpersonationToken, "/api/gitlab/user/token/create", Post, "AuthFilter", "SuperAdminFilter");
    ADD_METHOD_TO(GitlabController::deleteImpersonationToken, "/api/gitlab/user/token/delete", Post, "AuthFilter", "SuperAdminFilter");

    // 项目管理相关接口
    ADD_METHOD_TO(GitlabController::inviteToProject, "/api/gitlab/project/invite", Post, "AuthFilter", "SuperAdminFilter");

    // 注册补偿同步任务管理接口
    ADD_METHOD_TO(GitlabController::listSyncTasks, "/api/gitlab/sync/tasks", Get, "AuthFilter", "SuperAdminFilter");
    ADD_METHOD_TO(GitlabController::recoverSyncTasks, "/api/gitlab/sync/recover", Post, "AuthFilter", "SuperAdminFilter");

    METHOD_LIST_END

    /**
     * @brief 创建GitLab用户
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> createUser(HttpRequestPtr req);

    /**
     * @brief 删除GitLab用户
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> deleteUser(HttpRequestPtr req);

    /**
     * @brief 修改GitLab用户密码
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> modifyUserPassword(HttpRequestPtr req);

    /**
     * @brief 创建GitLab模拟用户令牌
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> createImpersonationToken(HttpRequestPtr req);

    /**
     * @brief 删除GitLab模拟用户令牌
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> deleteImpersonationToken(HttpRequestPtr req);

    /**
     * @brief 邀请用户加入GitLab项目
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> inviteToProject(HttpRequestPtr req);

    /**
     * @brief 查询注册阶段失败的 GitLab 同步补偿任务列表
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> listSyncTasks(HttpRequestPtr req);

    /**
     * @brief 手动触发 GitLab 同步补偿任务恢复
     * @param req HTTP请求对象
     * @return 响应对象
     */
    Task<HttpResponsePtr> recoverSyncTasks(HttpRequestPtr req);
};

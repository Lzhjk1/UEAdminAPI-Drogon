/**
 * @file GitlabService.h
 * @brief GitLab API服务类定义文件
 * @details 该文件定义了与GitLab服务器进行交互的服务类，包括用户创建、删除、项目邀请及注册补偿恢复等功能
 * @version 1.1
 * @author UEAdminAPI团队
 * @date 2023-08-28
 */

#pragma once

#include "utils/HttpResult.h"
#include "utils/SingletonWithInit.h"
#include "json/json.h"
#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <drogon/HttpClient.h>
#include <drogon/utils/coroutine.h>

namespace UEAdminAPI {

/**
 * @class GitlabService
 * @brief GitLab API服务类
 * @details 提供与GitLab服务器进行交互的方法集合，包括用户管理、项目管理、注册联动及失败补偿恢复等功能
 */
class GitlabService : public SingletonWithInit<GitlabService> {
public:
    /**
     * @enum AccessLevels
     * @brief GitLab访问级别枚举
     * @details 定义了GitLab中不同角色的访问权限级别
     */
    enum AccessLevels {
        NoAccess = 0,           ///< 无访问权限
        MinimalAccess = 5,      ///< 最小访问权限
        Guest = 10,             ///< 访客权限
        Reporter = 20,          ///< 报告者权限
        Developer = 30,         ///< 开发者权限
        Maintainer = 40         ///< 维护者权限
    };

    /**
     * @struct RegistrationSyncResult
     * @brief 注册阶段 GitLab 同步执行结果
     */
    struct RegistrationSyncResult {
        bool synced = false;        ///< 是否全部步骤同步成功
        std::string failedStep;     ///< 失败所在步骤（create_user / invite_project / create_token）
        std::string error;          ///< 失败详情
        int32_t gitlabUserId = 0;   ///< 已创建的 GitLab 用户 ID（若已生成）
    };

    /**
     * @brief 构造函数
     * @param config 配置JSON对象
     */
    GitlabService(const Json::Value &config);

    /**
     * @brief 检查管理员配置
     * @details 检查GitLab管理员令牌和API URL是否正确配置
     * @return true 配置正确
     * @return false 配置错误
     */
    bool checkAdminConfig();

    /**
     * @brief 获取后台补偿恢复间隔（秒），0 表示关闭定时恢复
     */
    int getSyncRetryIntervalSec() const { return _syncRetryIntervalSec; }

    /**
     * @brief 生成一个虚拟邮箱
     *
     * @param userName 用户名
     * @return std::string 生成的虚拟邮箱地址
     */
    std::string generateFakeEmail(const std::string &userName);

    /**
     * @brief 在GitLab中创建用户（同步接口）
     */
    bool createUser(const std::string &userName, const std::string &password,
                    const std::string &email, int32_t &git_id);

    /**
     * @brief 管理员邀请用户加入项目（同步接口）
     */
    bool adminInvitationProject(int32_t projectId, AccessLevels access_level, int32_t git_id);

    /**
     * @brief 删除GitLab用户
     */
    bool deleteUser(uint32_t id);

    /**
     * @brief 检查GitLab用户是否存在
     */
    bool isExitedUser(uint32_t id);

    /**
     * @brief 修改GitLab用户信息
     */
    bool modifyUserInfo(uint32_t id, std::unordered_map<std::string, std::string> &datas);

    /**
     * @brief 修改GitLab用户密码
     */
    bool modifyUserPassword(uint32_t id, const std::string &password);

    /**
     * @brief 创建模拟用户令牌（同步接口）
     */
    bool createImpersonationToken(uint32_t id, std::string &impersonationToken, uint32_t &impersonationTokenId);

    /**
     * @brief 删除模拟用户令牌
     */
    bool deleteImpersonationToken(uint32_t id, uint32_t impersonationTokenId);

    /**
     * @brief 协程检测 GitLab 服务与管理员凭据是否可用
     */
    drogon::Task<bool> isGitlabAvailableCoro(std::string &errorOut);

    /**
     * @brief 协程在 GitLab 中创建用户
     */
    drogon::Task<bool> createUserCoro(const std::string &userName,
                                      const std::string &password,
                                      const std::string &email,
                                      int32_t &gitId,
                                      std::string &errorOut);

    /**
     * @brief 协程按用户名（及可选邮箱）查询 GitLab 用户 ID，用于超时后的幂等认领
     */
    drogon::Task<bool> findUserIdByUsernameCoro(const std::string &userName,
                                                const std::string &expectedEmail,
                                                int32_t &gitId);

    /**
     * @brief 协程检查用户是否已加入指定 GitLab 项目
     */
    drogon::Task<bool> isProjectMemberCoro(int32_t projectId, int32_t gitId);

    /**
     * @brief 协程邀请用户加入 GitLab 项目
     */
    drogon::Task<bool> adminInvitationProjectCoro(int32_t projectId,
                                                  AccessLevels accessLevel,
                                                  int32_t gitId,
                                                  std::string &errorOut);

    /**
     * @brief 协程创建模拟用户令牌
     */
    drogon::Task<bool> createImpersonationTokenCoro(int32_t gitId,
                                                    std::string &impersonationToken,
                                                    uint32_t &impersonationTokenId,
                                                    std::string &errorOut);

    /**
     * @brief 注册阶段联动执行 GitLab 建号、入项目与生成令牌；失败时写入 gitlab_sync_task 表而不阻塞注册
     */
    drogon::Task<RegistrationSyncResult> provisionUserForRegistration(
        int32_t userId,
        const std::string &userName,
        const std::string &rawPassword,
        const std::string &email);

    /**
     * @brief 分页查询 GitLab 同步补偿任务列表（不返回加密密码）
     */
    drogon::Task<UEAdminAPI::utils::HttpResult> listSyncTasks(
        const std::string &status,
        int limit,
        int offset);

    /**
     * @brief 按断点步骤补偿恢复 pending 状态的 GitLab 同步任务
     * @param taskId 指定任务 ID（<=0 表示不限）
     * @param userId 指定本地用户 ID（<=0 表示不限）
     * @param limit 单批最大处理条数
     * @param skipIfOffline 为 true 时先探测 GitLab 可用性，不可用则直接跳过不计数失败
     */
    drogon::Task<UEAdminAPI::utils::HttpResult> recoverSyncTasks(
        int32_t taskId,
        int32_t userId,
        int limit,
        bool skipIfOffline);

private:
    std::string _gitlabAdminToken;     ///< GitLab管理员令牌
    std::string _gitlabApiHost;        ///< GitLab API主机（不含scheme）
    std::string _gitlabApiScheme;      ///< GitLab API协议(http/https)
    double _timeoutSec = 5.0;          ///< 单次 HTTP 请求超时（秒）
    int32_t _defaultProjectId = 1;     ///< 注册默认邀请加入的 GitLab 项目 ID
    int _syncRetryIntervalSec = 300;   ///< 后台定时恢复间隔（秒，0=关闭）
    std::string _syncKey;              ///< 用于加解密 password_enc 的 32 字节密钥
    drogon::HttpClientPtr _httpClient; ///< HTTP客户端对象
    std::atomic<bool> _recoverInProgress{false}; ///< 恢复流程并发防重入标记

    /**
     * @brief 设置GitLab API请求的通用头部信息
     * @details 添加Content-Type、PRIVATE-TOKEN和Host头部信息
     * @param req HTTP请求对象指针
     */
    void setGitlabApiHeaders(drogon::HttpRequestPtr req);

    std::string encryptSyncPassword(const std::string &rawPassword) const;
    bool decryptSyncPassword(const std::string &stored, std::string &rawPassword) const;

    void upsertSyncFailureTask(int32_t userId,
                               const std::string &userName,
                               const std::string &email,
                               const std::string &passwordEnc,
                               int32_t projectId,
                               int32_t accessLevel,
                               int32_t gitlabUserId,
                               const std::string &failedStep,
                               const std::string &lastError);

    bool upsertUserGitlabInfo(int32_t userId,
                              int32_t gitlabUserId,
                              uint32_t tokenId,
                              const std::string &token,
                              std::string &errorOut);
};

} // namespace UEAdminAPI

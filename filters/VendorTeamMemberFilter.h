#pragma once

#include <drogon/HttpFilter.h>

// 厂商团队成员校验（文档批注反馈查看）：必须在 AuthFilter 之后使用（依赖其注入的 userId 属性）。
// 仅放行厂商团队（team.is_vendor = true）中状态正常的成员（含团队管理员和普通成员）；
// 不在厂商团队内的超级管理员同样不放行，与需求「只有厂商团队的成员有权限查看」保持一致。
class VendorTeamMemberFilter : public drogon::HttpFilter<VendorTeamMemberFilter>
{
public:
    void doFilter(const drogon::HttpRequestPtr &req,
                  drogon::FilterCallback &&fcb,
                  drogon::FilterChainCallback &&fccb) override;
};

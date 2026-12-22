#include "VendorTeamMemberFilter.h"

#include "services/TeamService.h"
#include "utils/ApiErrorCodes.h"
#include "utils/HttpResult.h"

#include <drogon/drogon.h>

using namespace drogon;
using namespace UEAdminAPI;

void VendorTeamMemberFilter::doFilter(const HttpRequestPtr &req,
                                      FilterCallback &&fcb,
                                      FilterChainCallback &&fccb)
{
    int userId = -1;
    auto attributes = req->getAttributes();
    if (attributes->find("userId"))
    {
        userId = attributes->get<int>("userId");
    }

    if (userId <= 0)
    {
        UEAdminAPI::utils::HttpResult result;
        result.setResult(ApiErrorCode::ApiError_TokenMissing, "缺少登录态");
        auto resp = HttpResponse::newHttpJsonResponse(result.toJson());
        resp->setStatusCode(k401Unauthorized);
        fcb(resp);
        return;
    }

    if (!Services::TeamService::IsVendorTeamMember(userId))
    {
        UEAdminAPI::utils::HttpResult result;
        result.setResult(ApiErrorCode::ApiError_AdminPrivilegeRequired,
                         "仅厂商团队成员可查看文档批注反馈");
        auto resp = HttpResponse::newHttpJsonResponse(result.toJson());
        resp->setStatusCode(k403Forbidden);
        fcb(resp);
        return;
    }

    fccb();
}

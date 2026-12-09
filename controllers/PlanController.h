#pragma once

#include <drogon/HttpController.h>

using namespace drogon;

// 对外销售的套餐与价格：客户端拉取 /api/plan/list 渲染订阅页。
// 价格以 plan_config 表为准，调整后无需重新发版客户端。
class PlanController : public drogon::HttpController<PlanController>
{
public:
    METHOD_LIST_BEGIN
    // 公开接口：未登录的免费版用户、注册引导也要能看到价格
    ADD_METHOD_TO(PlanController::listPlans, "/api/plan/list", Get);
    METHOD_LIST_END

    Task<HttpResponsePtr> listPlans(HttpRequestPtr req);
};

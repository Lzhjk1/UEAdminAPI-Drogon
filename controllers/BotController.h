#pragma once
#include <drogon/HttpController.h>

class BotController : public drogon::HttpController<BotController> {
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(BotController::device, "/bot/device", drogon::Get, drogon::Post, "RateLimitFilter");
    ADD_METHOD_TO(BotController::dispatch, "/api/bot/v1/action", drogon::Post);
    METHOD_LIST_END
    drogon::Task<drogon::HttpResponsePtr> device(drogon::HttpRequestPtr req);
    drogon::Task<drogon::HttpResponsePtr> dispatch(drogon::HttpRequestPtr req);
};

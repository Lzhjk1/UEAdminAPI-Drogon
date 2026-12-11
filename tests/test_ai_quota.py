"""内置 AI 月度积分额度闸门回归。

不调用真实模型上游：直接把本月用量写入 ai_usage_log，验证网关在转发前返回 -914。
"""
from __future__ import annotations

from api_client import ApiClient
from conftest import _psql, _sql_lit


def _set_subscription(team_id: int, product: str, plan: str, *, days: int = 365,
                      is_trial: bool = False):
    _psql(f"delete from team_subscription where team_id = {team_id}")
    _psql(
        "insert into team_subscription(team_id, product, plan, start_date, end_date, status, is_trial) "
        f"values ({team_id}, {_sql_lit(product)}, {_sql_lit(plan)}, "
        "(now() at time zone 'Asia/Shanghai')::date - 1, "
        f"(now() at time zone 'Asia/Shanghai')::date + {days}, 1, "
        f"{'true' if is_trial else 'false'})"
    )


def _seed_usage(team_id: int, user_id: int, tokens: int):
    _psql(
        "insert into ai_usage_log(user_id, team_id, model, prompt_tokens, "
        "completion_tokens, total_tokens) "
        f"values ({user_id}, {team_id}, 'test', {tokens}, 0, {tokens})"
    )


def _chat(client: ApiClient) -> dict:
    return client._request(
        "POST", "/api/ai/chat",
        json_body={"messages": [{"role": "user", "content": "ping"}]},
        check=False,
    )


def test_plus_quota_exceeded(seeded_org, logged_client):
    _set_subscription(seeded_org.team_id, "ueaicad", "plus")
    _seed_usage(seeded_org.team_id, seeded_org.admin_id, 400000000)
    client = logged_client(seeded_org.admin_name, seeded_org.admin_password)

    body = _chat(client)
    assert body["code"] == -914, body
    quota = body["data"]["quota"]
    assert quota["monthlyTokens"] == 400000000
    assert quota["monthlyCredits"] == 4000
    assert quota["usedTokens"] >= 400000000
    assert quota["remainingTokens"] == 0

    usage = client._request("GET", "/api/ai/usage", check=False)
    assert usage["code"] == 0, usage
    assert usage["data"]["quota"]["monthlyTokens"] == 400000000
    assert usage["data"]["quota"]["monthlyCredits"] == 4000
    assert usage["data"]["quota"]["usedTokens"] >= 400000000

    _psql(f"delete from ai_usage_log where team_id = {seeded_org.team_id}")


def test_trial_quota_exceeded(seeded_org, logged_client):
    _set_subscription(seeded_org.team_id, "ueaicad", "trial", days=5, is_trial=True)
    _seed_usage(seeded_org.team_id, seeded_org.admin_id, 50000000)
    client = logged_client(seeded_org.admin_name, seeded_org.admin_password)

    body = _chat(client)
    assert body["code"] == -914, body
    assert body["data"]["quota"]["monthlyTokens"] == 50000000
    assert body["data"]["quota"]["monthlyCredits"] == 500


def test_free_tier_quota_exceeded(seeded_org, logged_client):
    _set_subscription(seeded_org.team_id, "ueaicad", "plus", days=-1)
    _seed_usage(seeded_org.team_id, seeded_org.admin_id, 10000000)
    client = logged_client(seeded_org.admin_name, seeded_org.admin_password)

    body = _chat(client)
    assert body["code"] == -914, body
    assert body["data"]["quota"]["monthlyTokens"] == 10000000
    assert body["data"]["quota"]["monthlyCredits"] == 100

    _psql(f"delete from ai_usage_log where team_id = {seeded_org.team_id}")

    _psql(f"delete from ai_usage_log where team_id = {seeded_org.team_id}")


def test_pdms_only_ai_denied(seeded_org, logged_client):
    _set_subscription(seeded_org.team_id, "pdms", "network")
    client = logged_client(seeded_org.admin_name, seeded_org.admin_password)

    body = _chat(client)
    assert body["code"] == -808, body
    assert "AutoPDMS" in body["msg"], body

def test_usage_endpoint_reports_weighted_credits(seeded_org, logged_client):
    """顶层 usedCredits 必须按积分单位折算，且与 quota 精度版一致。

    客户端（胶囊/账号中心）优先读顶层字段，若只在 quota 里给整数积分，
    混用高倍率模型时已用会被整数除法截断，所以这里锁死两条路径的一致性。
    """
    _set_subscription(seeded_org.team_id, "ueaicad", "plus")
    _seed_usage(seeded_org.team_id, seeded_org.admin_id, 400000000)
    client = logged_client(seeded_org.admin_name, seeded_org.admin_password)

    usage = client._request("GET", "/api/ai/usage", check=False)
    assert usage["code"] == 0, usage
    data = usage["data"]

    # 顶层字段对所有账号都下发（厂商/管理员没有 quota 时也能拿到已用）
    assert data["usedTokens"] >= 400000000
    assert round(float(data["usedCredits"]), 2) >= 4000.0

    # quota 内的精度版必须与顶层完全一致
    quota = data["quota"]
    assert float(quota["usedCredits"]) == float(data["usedCredits"])
    assert float(quota["remainingCredits"]) == 0.0

    _psql(f"delete from ai_usage_log where team_id = {seeded_org.team_id}")

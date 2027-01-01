"""厂商团队套餐展示回归。

背景：厂商团队没有 team_subscription 记录，但全体成员按最高权益生效
（TeamService::CheckSubscriptionAccess）。管理端的「AI 服务 → 企业客户」、
订阅管理团队列表与团队详情曾只读订阅表，把厂商团队显示成「免费版 / 无订阅」。
三处接口必须同口径：旗舰版（max）、无限期、不限额度。

依赖 conftest 的 seeded_vendor_org 夹具（直连数据库种入厂商团队与普通团队）。
运行前设置：
  UEADMINAPI_BASE_URL=http://127.0.0.1:6666
  UEADMINAPI_TEST_DB_URL=postgresql://...@127.0.0.1:5432/UEAdminAPI
"""
from __future__ import annotations

from conftest import _psql

USAGE_MARKER = "vendor-plan-display-test"


def _ok(body: dict) -> dict:
    assert body.get("code") == 0, f"接口失败: {body}"
    return body.get("data") or {}


def _ai_team(client, team_id: int) -> dict:
    data = _ok(client._request("GET", "/api/admin/ai/teams"))
    for item in data.get("items") or []:
        if int(item["teamId"]) == int(team_id):
            return item
    raise AssertionError(f"/api/admin/ai/teams 未返回团队 {team_id}")


def _subs_team(client, team_id: int) -> dict:
    data = _ok(client._request("GET", "/api/admin/teams"))
    for team in data.get("teams") or []:
        if int(team["id"]) == int(team_id):
            return team
    raise AssertionError(f"/api/admin/teams 未返回团队 {team_id}")


def _seed_vendor_usage(team_id: int, user_id: int, tokens: int) -> None:
    _psql(
        "insert into ai_usage_log(user_id, team_id, model, prompt_tokens, "
        "completion_tokens, total_tokens) "
        f"values ({user_id}, {team_id}, '{USAGE_MARKER}', {tokens}, 0, {tokens})"
    )


def _clear_usage(team_id: int) -> None:
    _psql(f"delete from ai_usage_log where team_id = {team_id} and model = '{USAGE_MARKER}'")


def test_ai_teams_vendor_shows_flagship_and_unlimited(seeded_vendor_org, logged_client):
    """厂商团队在 AI 服务企业列表里是旗舰版，用量超出免费额度也不显示额度用完。"""
    vendor = seeded_vendor_org
    _seed_vendor_usage(vendor.vendor_team_id, vendor.vendor_id, 20000000)
    try:
        client = logged_client(vendor.vendor_name, vendor.vendor_password)
        item = _ai_team(client, vendor.vendor_team_id)

        assert item["plan"] == "max"
        assert item["trial"] is False
        assert item["endDate"] == "无限期"
        assert item["monthlyTokens"] == 0
        assert item["monthlyCredits"] == 0
        assert item["usedCredits"] >= 200
        assert item["status"] == "ok"
    finally:
        _clear_usage(vendor.vendor_team_id)


def test_ai_teams_normal_team_stays_free_with_quota(seeded_vendor_org, logged_client):
    """普通团队没有订阅仍是免费版 + 100 积分额度，用量超限显示额度用完。"""
    org = seeded_vendor_org
    _seed_vendor_usage(org.team_id, org.admin_id, 20000000)
    try:
        client = logged_client(org.vendor_name, org.vendor_password)
        item = _ai_team(client, org.team_id)

        assert item["plan"] == "free"
        assert item["monthlyCredits"] == 100
        assert item["usedCredits"] >= 200
        assert item["status"] == "exhausted"
    finally:
        _clear_usage(org.team_id)


def test_admin_teams_list_vendor_flagship(seeded_vendor_org, logged_client):
    """订阅管理团队列表：厂商团队按旗舰版 / 无限期 / 已开通展示。"""
    org = seeded_vendor_org
    client = logged_client(org.vendor_name, org.vendor_password)
    team = _subs_team(client, org.vendor_team_id)
    sub = team["subscription"]

    assert sub["plan"] == "max"
    assert sub["active"] is True
    assert sub["endDate"] == "无限期"
    assert sub["isTrial"] is False
    assert sub["remainingDays"] == 0
    assert team["pdmsActive"] is True

    normal = _subs_team(client, org.team_id)
    assert normal["subscription"]["plan"] == ""
    assert normal["subscription"]["active"] is False
    assert normal["pdmsActive"] is False


def test_admin_teams_filters_treat_vendor_as_active(seeded_vendor_org, logged_client):
    """厂商团队算有效付费，不出现在已到期列表。"""
    org = seeded_vendor_org
    client = logged_client(org.vendor_name, org.vendor_password)

    paid = _ok(client._request("GET", "/api/admin/teams?paid=1"))
    paid_ids = {int(t["id"]) for t in paid.get("teams") or []}
    assert org.vendor_team_id in paid_ids

    expired = _ok(client._request("GET", "/api/admin/teams?expired=1"))
    expired_ids = {int(t["id"]) for t in expired.get("teams") or []}
    assert org.vendor_team_id not in expired_ids
    assert org.team_id in expired_ids


def test_admin_team_detail_vendor_flagship(seeded_vendor_org, logged_client):
    """团队详情：订阅与产品权益都按厂商团队有效权益返回。"""
    org = seeded_vendor_org
    client = logged_client(org.vendor_name, org.vendor_password)
    data = _ok(client._request("GET", f"/api/admin/teams/{org.vendor_team_id}"))

    sub = data["subscription"]
    assert sub["plan"] == "max"
    assert sub["active"] is True
    assert sub["endDate"] == "无限期"
    assert sub["isTrial"] is False
    assert sub["remainingDays"] == 0

    products = data["products"]
    assert products["ueaicad"]["active"] is True
    assert products["ueaicad"]["plan"] == "max"
    assert products["ueaicad"]["source"] == "vendor"
    assert products["pdms"]["active"] is True
    assert products["pdms"]["source"] == "vendor"

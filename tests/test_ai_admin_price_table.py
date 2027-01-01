"""管理端 AI 设置响应必须带官方价目表。

背景：管理页「从上游目录添加模型」用 ai.settings.priceTable 给每行预填单价
（上游 /models 只返回模型 id 与厂商，不含价格）。此前 priceTable 只在
/api/ai/models 下发，overview / settings 漏了该字段，导致连已收录的
hy4-flash、glm-5.4 等模型也全部显示「未收录」。
"""
from __future__ import annotations


def _ok(body: dict) -> dict:
    assert body.get("code") == 0, f"接口失败: {body}"
    return body.get("data") or {}


def _admin_client(org, logged_client):
    return logged_client(org.vendor_name, org.vendor_password)


def test_admin_overview_settings_includes_price_table(seeded_vendor_org, logged_client):
    client = _admin_client(seeded_vendor_org, logged_client)
    data = _ok(client._request("GET", "/api/admin/ai/overview"))
    settings = data.get("settings") or {}
    table = settings.get("priceTable")

    assert isinstance(table, dict) and table, settings
    assert abs(float(table["hy4-flash"]) - 0.88) < 1e-9
    assert abs(float(table["glm-5.4"]) - 13.0) < 1e-9
    assert abs(float(table["kimi-k3.1-pro"]) - 26.75) < 1e-9
    # 2026-12-31 官方价目表新增的新上线模型（广州目录价，DeepSeek 取高峰）
    assert abs(float(table["deepseek-v4.1-flash-1214"]) - 3.50) < 1e-9
    assert abs(float(table["kimi-k3.2-flash"]) - 3.50) < 1e-9
    assert abs(float(table["minimax-m4-highspeed"]) - 17.50) < 1e-9
    assert abs(float(table["minimax-m3.1-flash"]) - 1.75) < 1e-9
    assert abs(float(table["minimax-m3"]) - 7.35) < 1e-9
    assert abs(float(table["step-5"]) - 10.25) < 1e-9
    assert abs(float(settings["basePricePerMillion"]) - 1.1) < 1e-9


def test_admin_settings_endpoint_includes_price_table(seeded_vendor_org, logged_client):
    client = _admin_client(seeded_vendor_org, logged_client)
    data = _ok(client._request("GET", "/api/admin/ai/settings"))
    table = data.get("priceTable")

    assert isinstance(table, dict) and table, data
    assert abs(float(table["hy4-flash"]) - 0.88) < 1e-9
    assert abs(float(data["basePricePerMillion"]) - 1.1) < 1e-9


def test_ai_models_admin_payload_keeps_price_table(seeded_vendor_org, logged_client):
    client = _admin_client(seeded_vendor_org, logged_client)
    data = _ok(client._request("GET", "/api/ai/models"))
    table = data.get("priceTable")

    assert isinstance(table, dict) and table, data
    assert abs(float(table["hy4-flash"]) - 0.88) < 1e-9

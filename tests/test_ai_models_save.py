"""模型清单保存接口（POST /api/ai/models/save）的计费口径回归。

核心约束：**倍率不能由调用方指定**。倍率只是「上游单价 ÷ 基准价」的折算结果，
一旦允许外部直接写 multiplier，任何能调该接口的人把倍率改成 0.1 就能按 1/10
扣积分。这里锁住三件事：

1. 同时传 price 和 multiplier 时，以 price 为准，multiplier 被忽略；
2. 只传 multiplier（老客户端）时，用它反推单价，再按单价重新折算倍率；
3. 保存接口会回传 basePricePerMillion，供客户端做「单价 → 倍率」即时预览。

用例结束会恢复原有清单，避免污染其他用例。
"""
from __future__ import annotations


def _catalog(client) -> list[dict]:
    body = client._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    data = body.get("data") or {}
    return data.get("models") or []


def _save(client, models: list[dict]) -> dict:
    return client._request("POST", "/api/ai/models/save",
                           json_body={"models": models}, check=False)


def test_price_wins_over_hand_set_multiplier(seeded_org, logged_client):
    """同时给 price 和 multiplier：倍率按 price 折算，手填的 0.1 被忽略。"""
    client = logged_client(seeded_org.vendor_name, seeded_org.vendor_password)
    original = _catalog(client)
    try:
        body = _save(client, [
            {"id": "regress-price", "name": "回归", "price": 4.0,
             "multiplier": 0.1, "enabled": True},
        ])
        assert body.get("code") == 0, body
        assert body["data"]["basePricePerMillion"] == 1.1, body
        models = _catalog(client)
        hit = [m for m in models if m["id"] == "regress-price"]
        assert hit, models
        # 4.0 / 1.1 = 3.636…，倍率保留一位小数后是 3.6；若手填的 0.1 生效会是 0.1
        assert float(hit[0]["multiplier"]) == 3.6, hit[0]
        assert float(hit[0]["price"]) == 4.0, hit[0]
    finally:
        _save(client, original)


def test_legacy_multiplier_derives_price(seeded_org, logged_client):
    """只传 multiplier（老客户端）：用它反推单价，倍率保持不变。"""
    client = logged_client(seeded_org.vendor_name, seeded_org.vendor_password)
    original = _catalog(client)
    try:
        body = _save(client, [
            {"id": "regress-legacy", "name": "老客户端", "multiplier": 3.0,
             "enabled": True},
        ])
        assert body.get("code") == 0, body
        models = _catalog(client)
        hit = [m for m in models if m["id"] == "regress-legacy"]
        assert hit, models
        assert float(hit[0]["multiplier"]) == 3.0, hit[0]
        # 3 倍 × 1.10 元/M 基准 = ¥3.30 / 百万 tokens
        assert abs(float(hit[0]["price"]) - 3.3) < 1e-9, hit[0]
    finally:
        _save(client, original)


def test_save_rejects_non_vendor(seeded_org, logged_client):
    """普通团队管理员不能改清单：倍率口径只能由厂商侧定义。"""
    client = logged_client(seeded_org.admin_name, seeded_org.admin_password)
    body = _save(client, [{"id": "x", "name": "x", "price": 2.0, "enabled": True}])
    assert body.get("code") != 0, body

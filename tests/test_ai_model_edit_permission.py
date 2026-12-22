"""模型清单编辑权回归：canEdit 必须与保存接口的 VendorConsoleFilter 同口径。

背景
  /api/ai/models 只要登录就能读（客户端要拿它渲染模型选择器），但「能不能改」是
  另一回事。此前 canEdit 用的是 IsVendorSideUser（厂商团队任意成员），而保存接口
  /api/ai/models/save 走 VendorConsoleFilter（厂商团队管理员 / 超管 / Admin 位），
  于是厂商团队的普通成员会看到可编辑表格和「保存」按钮，一点就 403。
  现在 canEdit 改成同一套判定：看得见编辑态的人，一定存得进去。

依赖 conftest 的 seeded_vendor_org 夹具。运行前设置：
  UEADMINAPI_BASE_URL=http://127.0.0.1:6666
  UEADMINAPI_TEST_DB_URL=postgresql://ueadmin:ueadmin@127.0.0.1:5432/UEAdminAPI
"""
from __future__ import annotations

import pytest


@pytest.fixture
def restore_ai_setting():
    """保存接口是全量覆盖 ai_setting.data，用例跑完必须还原，否则会污染同库其他用例
    （清单被换成探针模型后，读清单的用例会拿到空列表）。

    还原走 psql 不会触发服务端的 InvalidateAiSettings，而 LoadAiSettings 有 5 秒
    缓存，所以这里等过 TTL 再交还，避免下一个用例读到探针。
    """
    import time

    from conftest import _psql

    original = _psql("select coalesce(data::text, '{}') from ai_setting where id = 1")
    snapshot = original[0] if original else "{}"
    try:
        yield
    finally:
        _psql("update ai_setting set data = "
              + _sql_lit_plain(snapshot)
              + "::jsonb, updated_at = now() where id = 1")
        time.sleep(5.2)


def _sql_lit_plain(text: str) -> str:
    return "'" + text.replace("'", "''") + "'"


def _can_edit(client) -> bool:
    body = client._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    return bool((body.get("data") or {}).get("canEdit"))


def _save(client, models: list[dict]) -> dict:
    return client._request("POST", "/api/ai/models/save",
                           json_body={"models": models}, check=False)


def test_vendor_team_admin_can_edit(seeded_vendor_org, logged_client, restore_ai_setting):
    """厂商团队的团队管理员：canEdit=true，且保存能通过（两者必须一致）。"""
    client = logged_client(seeded_vendor_org.vadmin_name,
                           seeded_vendor_org.vadmin_password)
    assert _can_edit(client) is True
    body = _save(client, [{"id": "canedit-probe", "name": "探针", "price": 2.0,
                           "enabled": False}])
    assert body.get("code") == 0, body


def test_vendor_superadmin_can_edit(seeded_vendor_org, logged_client):
    """厂商超管（privilege=7 且是厂商团队管理员）：canEdit=true。"""
    client = logged_client(seeded_vendor_org.vendor_name,
                           seeded_vendor_org.vendor_password)
    assert _can_edit(client) is True


def test_superadmin_outside_vendor_team_can_edit(seeded_vendor_org, logged_client):
    """有 Admin 位的超管即使不在厂商团队，也能改（与 VendorConsoleFilter 一致）。"""
    client = logged_client(seeded_vendor_org.outsider_name,
                           seeded_vendor_org.outsider_password)
    assert _can_edit(client) is True


def test_vendor_plain_member_cannot_edit(seeded_vendor_org, logged_client):
    """厂商团队里的非管理员成员：canEdit=false —— 这正是本次修复的错配点。"""
    vendor_id = seeded_vendor_org.vendor_id
    team_id = seeded_vendor_org.vendor_team_id
    suffix = seeded_vendor_org.vendor_name.rsplit("_", 1)[-1]
    name = f"vt_plain_{suffix}"
    password = seeded_vendor_org.vendor_password

    from conftest import _psql, _seed_user, _sql_lit
    user_id = _seed_user(name, password, 3)
    try:
        _psql(
            "insert into team_member(team_id, user_id, role_id, status) "
            f"select {team_id}, {user_id}, id, 1 from role where code = 'engineer'"
        )
        client = logged_client(name, password)
        # 是厂商团队的人，但不是团队管理员
        assert _can_edit(client) is False
        # 且保存确实被拒 —— 证明 false 不是保守过头
        body = _save(client, [{"id": "x", "name": "x", "price": 1.0, "enabled": True}])
        assert body.get("code") != 0, body
    finally:
        _psql("delete from team_member_role where team_member_id in "
              f"(select id from team_member where user_id = {user_id})")
        _psql(f"delete from team_member where user_id = {user_id}")
        _psql(f"delete from user_balance where user_id = {user_id}")
        _psql(f'delete from "user" where id = {user_id}')
    assert vendor_id  # 夹具字段被用到，避免 lint 误判


def test_normal_team_admin_cannot_edit(seeded_vendor_org, logged_client):
    """企业自己的团队管理员（privilege=3，无 Admin 位）：只能看。"""
    client = logged_client(seeded_vendor_org.admin_name,
                           seeded_vendor_org.admin_password)
    assert _can_edit(client) is False


def test_engineer_cannot_edit(seeded_vendor_org, logged_client):
    """普通工程师：只能看。"""
    client = logged_client(seeded_vendor_org.eng_name,
                           seeded_vendor_org.eng_password)
    assert _can_edit(client) is False


def test_readable_by_any_logged_in_user(seeded_vendor_org, logged_client):
    """读清单不受限：普通工程师也能拿到模型列表（客户端要用它渲染选择器）。

    但只给倍率、不给采购单价：单价属厂商成本，价目表与基准价也一并不下发。
    """
    client = logged_client(seeded_vendor_org.eng_name,
                           seeded_vendor_org.eng_password)
    body = client._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    data = body.get("data") or {}
    assert isinstance(data.get("models"), list)
    assert data.get("canEdit") is False
    for model in data.get("models") or []:
        assert "price" not in model, model
        assert model.get("multiplier") is not None, model
    assert "priceTable" not in data
    assert "basePricePerMillion" not in data


def test_anonymous_cannot_read(logged_client, seeded_vendor_org):
    """未登录读清单应被 AuthFilter 拦下。"""
    from api_client import ApiClient
    anon = ApiClient("http://127.0.0.1:6666")
    body = anon._request("GET", "/api/ai/models", check=False)
    assert body.get("code") != 0, body

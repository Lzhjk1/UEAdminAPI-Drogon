"""注销时的账目与团队保护。

注销是物理删除（备份进 user_deleted），所以两条边界必须守住：

1. 有订单 / 发票 / 退款 / 余额流水的账号不能删——账目会挂空；
2. 名下还有非个人团队（别人的团队还在用）的账号不能删——团队会失去所有者。

这两条不靠「用户自觉」，在 DeleteUserForce 里硬拦，返回 -310 并说明原因。
"""
from __future__ import annotations

import uuid

import pytest

from api_client import ApiClient, ApiError
from conftest import (
    _psql,
    _seed_user,
    _sql_lit,
    _unique_password,
    fetch_code,
    TestAccount,
)

DELETE_FAILED = -310


def _login(name: str, password: str, base_url: str) -> ApiClient:
    client = ApiClient(base_url)
    client.login_pwd(name, password)
    return client


def _try_delete(client: ApiClient, email: str) -> ApiError:
    """申请 DeleteUser ActionToken 并调用删除，返回捕获到的 ApiError"""
    code = fetch_code(client, email, "DeleteUser")
    token = client.action_token("DeleteUser", code, email)["data"]["actionToken"]
    client.set_action_token(token)
    try:
        with pytest.raises(ApiError) as exc:
            client.delete_user()
        return exc.value
    finally:
        client.set_action_token(None)


def test_user_with_paid_order_cannot_be_deleted(fresh_client, test_domain):
    """有订单记录的账号注销必须被拒，且原因说明指向账目"""
    suffix = uuid.uuid4().hex[:8]
    name = f"bill_{suffix}"
    password = _unique_password()
    email = f"bill_{suffix}@{test_domain}"

    user_id = _seed_user(name, password, 3)
    _psql(f"insert into user_balance(user_id) values ({user_id})")
    _psql(
        "insert into payment_order(order_no, user_id, amount_cents, channel, status) "
        f"values ({_sql_lit('TEST' + suffix)}, {user_id}, 9900, 1, 1)"
    )

    client = _login(name, password, fresh_client.base_url)
    err = _try_delete(client, email)

    assert err.code == DELETE_FAILED, f"有订单的账号居然删成功了: {err.code} {err}"

    # 账号必须还在（不能被删掉）
    still = _psql(f'select count(*) from "user" where id = {user_id}')
    assert still[0] == "1", "账号被误删了"

    # 清理：先删订单再删用户
    _psql(f"delete from payment_order where user_id = {user_id}")
    _psql(f"delete from user_balance where user_id = {user_id}")
    _psql(f'delete from "user" where id = {user_id}')


def test_team_owner_of_shared_team_cannot_be_deleted(fresh_client, test_domain):
    """名下有非个人团队（含其他成员）的账号注销必须被拒"""
    suffix = uuid.uuid4().hex[:8]
    owner_name = f"owner_{suffix}"
    member_name = f"mate_{suffix}"
    password = _unique_password()
    email = f"owner_{suffix}@{test_domain}"
    team_name = f"SHARED-{suffix}"

    owner_id = _seed_user(owner_name, password, 3)
    member_id = _seed_user(member_name, password, 3)

    # 非个人团队，owner 是 owner_id，另外还挂了一个成员
    team_id = int(_psql(
        "insert into team(name, owner_user_id, status, is_personal) "
        f"values ({_sql_lit(team_name)}, {owner_id}, 1, false) returning id"
    )[0])
    _psql(
        "insert into team_member(team_id, user_id, role_id, status) "
        f"select {team_id}, {owner_id}, id, 1 from role where code = 'team_admin'"
    )
    _psql(
        "insert into team_member(team_id, user_id, role_id, status) "
        f"select {team_id}, {member_id}, id, 1 from role where code = 'engineer'"
    )
    _psql(f"insert into user_balance(user_id) values ({owner_id}), ({member_id})")

    client = _login(owner_name, password, fresh_client.base_url)
    err = _try_delete(client, email)

    assert err.code == DELETE_FAILED, f"团队所有者居然删成功了: {err.code} {err}"

    # 团队和成员都必须还在
    assert _psql(f"select count(*) from team where id = {team_id}")[0] == "1"
    assert _psql(f"select count(*) from team_member where team_id = {team_id}")[0] == "2"

    # 清理
    _psql(f"delete from team_member where team_id = {team_id}")
    _psql(f"delete from team where id = {team_id}")
    _psql(f"delete from user_balance where user_id in ({owner_id}, {member_id})")
    _psql(f'delete from "user" where id in ({owner_id}, {member_id})')

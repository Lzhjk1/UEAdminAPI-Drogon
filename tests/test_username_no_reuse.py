"""用户名一经使用不得复用。

背景：注销走物理删除，user 行被删掉、身份备份进 user_deleted。
如果查重只看 user 表，被删掉的用户名就能被新账号重新注册走，
历史工单 / GitLab 账号 / 审计日志里的用户名就指向了另一个人。

这里锁死两条路径：
  1. 注销后的用户名不能再次注册；
  2. 改名时不能改成别人注销过的用户名。
"""
import uuid

import pytest

from api_client import ApiClient, ApiError
from conftest import fetch_code, _delete_account, _unique_password, TestAccount

USERNAME_TAKEN = -303


def _unique_username() -> str:
    return f"reuse_{uuid.uuid4().hex[:8]}"


def _register(client: ApiClient, username: str, email: str, password: str) -> dict:
    """走完整注册链路：动态取码 -> 匿名 ActionToken -> 注册"""
    code = fetch_code(client, email, "Register")
    body = client.action_token_anonymous("Register", code, email)
    token = (body.get("data") or {}).get("actionToken")
    assert token, f"获取 ActionToken 失败: {body}"

    client.set_action_token(token)
    try:
        return client.register(username=username, password=password, email=email)
    finally:
        client.set_action_token(None)


def _login_and_delete(base_url: str, username: str, password: str, email: str) -> None:
    """用独立 client 登录后注销自己（DeleteUser 验证码 + ActionToken）"""
    owner = ApiClient(base_url)
    owner.login_pwd(username, password)

    code = fetch_code(owner, email, "DeleteUser")
    token = owner.action_token("DeleteUser", code, email)["data"]["actionToken"]
    owner.set_action_token(token)
    try:
        body = owner.delete_user()
        assert body["code"] == 0, f"注销失败: {body}"
    finally:
        owner.set_action_token(None)

    with pytest.raises(ApiError):
        owner.get_self()


def test_deleted_username_cannot_be_reused(fresh_client, test_domain):
    """注销后的用户名再注册必须被拒（-303）"""
    username = _unique_username()
    password = _unique_password()
    email = f"reuse_{uuid.uuid4().hex[:8]}@{test_domain}"

    reg = _register(fresh_client, username, email, password)
    assert reg["code"] == 0, f"注册失败: {reg}"

    _login_and_delete(fresh_client.base_url, username, password, email)

    # 关键断言：同名再注册必须被拒
    with pytest.raises(ApiError) as exc:
        _register(fresh_client, username, f"reuse2_{uuid.uuid4().hex[:8]}@{test_domain}",
                  _unique_password())
    assert exc.value.code == USERNAME_TAKEN, \
        f"注销后的用户名被复用了（期望 {USERNAME_TAKEN}）: {exc.value.code} {exc.value}"


def test_rename_cannot_take_deleted_username(fresh_client, test_domain):
    """改名时不能改成别人注销过的用户名"""
    retired = _unique_username()
    retired_pwd = _unique_password()
    retired_email = f"retire_{uuid.uuid4().hex[:8]}@{test_domain}"

    reg = _register(fresh_client, retired, retired_email, retired_pwd)
    assert reg["code"] == 0, f"注册失败: {reg}"
    _login_and_delete(fresh_client.base_url, retired, retired_pwd, retired_email)

    # 另起一个活着的账号，尝试把自己改名成那个已注销的名字
    live_name = _unique_username()
    live_pwd = _unique_password()
    live_email = f"live_{uuid.uuid4().hex[:8]}@{test_domain}"
    live_reg = _register(fresh_client, live_name, live_email, live_pwd)
    assert live_reg["code"] == 0, f"注册失败: {live_reg}"

    live = ApiClient(fresh_client.base_url)
    live.login_pwd(live_name, live_pwd)
    account = TestAccount(live_name, live_pwd, email=live_email)
    account.client = live
    account.user_id = (live_reg.get("data") or {}).get("userId")
    try:
        # 改名需要 ModifyUser ActionToken
        code = fetch_code(live, live_email, "ModifyUser")
        token = live.action_token("ModifyUser", code, live_email)["data"]["actionToken"]
        live.set_action_token(token)
        with pytest.raises(ApiError) as exc:
            live.update_user(username=retired)
        assert exc.value.code == USERNAME_TAKEN, \
            f"改名占用了已注销的用户名（期望 {USERNAME_TAKEN}）: {exc.value.code} {exc.value}"
    finally:
        live.set_action_token(None)
        _delete_account(account)

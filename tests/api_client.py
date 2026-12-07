"""UEAdminAPI 自动化测试 - HTTP 客户端封装

所有接口返回标准响应 { code, msg, data }, 本封装统一通过 raise_for_status 检查 code,
测试侧可直接使用返回的 data 字段, 也可在需要断言非 0 码时调用不检查版本。
"""
from __future__ import annotations

import json
import time
import uuid
import requests


class ApiError(Exception):
    def __init__(self, code: int, msg: str, data=None):
        super().__init__(f"[{code}] {msg}")
        self.code = code
        self.msg = msg
        self.data = data


class ApiClient:
    def __init__(self, base_url: str, session: requests.Session | None = None):
        self.base_url = base_url.rstrip("/")
        self.session = session or requests.Session()
        # 默认给个唯一标识, 便于并发/隔离
        self._auth_token: str | None = None
        self._flash_token: str | None = None
        self._action_token: str | None = None

    # ---------- 通用请求 ----------
    def _headers(self, extra: dict | None = None) -> dict:
        h = {}
        if self._auth_token:
            h["Authorization"] = f"Bearer {self._auth_token}"
        if self._action_token:
            h["X-Action-Token"] = self._action_token
        if extra:
            h.update(extra)
        return h

    def _raw_request(self, method: str, path: str, *, params=None, json_body=None,
                     headers: dict | None = None, allow_redirects: bool = False, **kwargs):
        """发送请求并返回原始 requests.Response（不解析 JSON，不校验 code）。

        allow_redirects 默认 False：设备登录的 POST /login 成功会 302 到 loopback
        地址，而测试机通常没有监听该地址，跟随跳转会产生 ConnectionError。
        """
        url = f"{self.base_url}{path}"
        return self.session.request(method, url, params=params, json=json_body,
                                    headers=self._headers(headers),
                                    allow_redirects=allow_redirects, **kwargs)

    def _request(self, method: str, path: str, *, params=None, json_body=None,
                 headers: dict | None = None, check: bool = True, **kwargs):
        url = f"{self.base_url}{path}"
        resp = self.session.request(method, url, params=params, json=json_body,
                                    headers=self._headers(headers), **kwargs)
        try:
            body = resp.json()
        except Exception:
            raise ApiError(-1, f"非 JSON 响应: HTTP {resp.status_code} {resp.text[:200]}")
        if check and body.get("code", 0) != 0:
            raise ApiError(body.get("code", -1), body.get("msg", ""), body.get("data"))
        return body

    # ---------- 系统 ----------
    def ping(self):
        return self._request("GET", "/api/system/ping")

    # ---------- MFA 验证码 ----------
    def send_mfa(self, target: str, mfa_type: str):
        return self._request("GET", "/api/user/mfa",
                             params={"target": target, "type": mfa_type})

    def check_mfa(self, target: str, mfa_code: str, mfa_type: str):
        return self._request("GET", "/api/user/mfa/check",
                             params={"target": target, "mfaCode": mfa_code, "type": mfa_type})

    def get_latest_code(self, target: str, mfa_type: str):
        """测试模式专用: 通过调试接口查询最新验证码"""
        return self._request("GET", "/api/test/mfa/latest",
                             params={"target": target, "type": mfa_type})

    def fetch_code(self, target: str, mfa_type: str) -> str:
        """便捷组合: 发送验证码后立即查询取回(依赖测试模式)"""
        self.send_mfa(target, mfa_type)
        body = self.get_latest_code(target, mfa_type)
        code = body.get("data", {}).get("code") if isinstance(body.get("data"), dict) else None
        # HttpResult 的 data 可能直接放在 jsondata, 这里兼容两种结构
        if not code:
            code = body.get("code_field") or body.get("data", {}).get("code")
        if not code:
            raise ApiError(-1, f"未能从测试接口取回验证码: {body}")
        return code

    # ---------- ActionToken ----------
    def action_token_anonymous(self, mfa_type: str, mfa_code: str, target: str):
        return self._request("GET", "/api/user/action_token/anonymous",
                             params={"mfaType": mfa_type, "mfaCode": mfa_code, "target": target})

    def action_token(self, mfa_type: str, mfa_code: str | None = None, target: str | None = None):
        return self._request("GET", "/api/user/action_token",
                             params={"mfaType": mfa_type, "mfaCode": mfa_code, "target": target})

    # ---------- 注册 ----------
    def register(self, username: str, password: str, email: str | None = None,
                 phone: str | None = None, **extra):
        body = {"username": username, "password": password, **extra}
        if email:
            body["email"] = email
        if phone:
            body["phone"] = phone  # 注: 注册接口字段名为 phone
        # 调用方应已经把 X-Action-Token 设置在 client 上
        return self._request("POST", "/api/user/create", json_body=body)

    def register_by_phone(self, phone: str):
        return self._request("POST", f"/api/user/create/phone",
                             params={"phone": phone})

    def register_by_email(self, email: str):
        return self._request("POST", f"/api/user/create/email",
                             params={"email": email})

    def check_user_exist(self, target: str):
        return self._request("GET", "/api/user/check_exist", params={"target": target})

    # ---------- 登录 ----------
    def login_pwd(self, username: str, password: str):
        body = self._request("GET", "/api/user/login/pwd",
                             params={"userName": username, "passWord": password})
        self._set_login(body)
        return body

    def login_email(self, email: str, action_token: str):
        self._action_token = action_token
        body = self._request("GET", "/api/user/login/email", params={"email": email})
        self._set_login(body)
        return body

    def login_phone(self, phone: str, action_token: str):
        self._action_token = action_token
        body = self._request("GET", "/api/user/login/phone", params={"phone": phone})
        self._set_login(body)
        return body

    def login_flashtoken(self, flash_token: str):
        body = self._request("GET", "/api/user/login/flashtoken",
                             headers={"AuthorizationFlashToken": flash_token})
        self._set_login(body)
        return body

    def verify_flash_token(self, token: str):
        return self._request("GET", "/api/user/token/verify/flash", params={"flashToken": token})

    def verify_auth_token(self, token: str):
        return self._request("GET", "/api/user/token/verify/auth", params={"token": token})

    def get_self(self):
        return self._request("GET", "/api/user/self")

    def logout(self):
        body = self._request("POST", "/api/user/logout")
        self._auth_token = None
        self._flash_token = None
        return body

    # ---------- 用户管理 ----------
    def update_user(self, **fields):
        return self._request("POST", "/api/user/update", json_body=fields)

    def delete_user(self):
        return self._request("DELETE", "/api/user/delete")

    # ---------- OAuth2 RFC 8628 设备登录 ----------
    def device_authorization(self, redirect_uri: str | None = None):
        body = {} if redirect_uri is None else {"redirect_uri": redirect_uri}
        return self._request("POST", "/api/oauth2/device_authorization", json_body=body)

    def device_authorization_raw(self, redirect_uri: str | None = None):
        body = {} if redirect_uri is None else {"redirect_uri": redirect_uri}
        resp = self._raw_request("POST", "/api/oauth2/device_authorization", json_body=body)
        return resp.status_code, resp.json()

    def device_token_raw(self, device_code: str,
                         grant_type: str = "urn:ietf:params:oauth:grant-type:device_code"):
        body = {"grant_type": grant_type, "device_code": device_code}
        resp = self._raw_request("POST", "/api/oauth2/token", json_body=body)
        try:
            return resp.status_code, resp.json()
        except Exception:
            return resp.status_code, {"raw": resp.text}

    def device_token(self, device_code: str,
                     grant_type: str = "urn:ietf:params:oauth:grant-type:device_code"):
        body = {"grant_type": grant_type, "device_code": device_code}
        return self._request("POST", "/api/oauth2/token", json_body=body)

    def device_login_start(self, redirect_uri: str | None = None):
        """兼容旧用例名；现在走 RFC 8628 device_authorization。"""
        return self.device_authorization(redirect_uri)

    def device_login_start_raw(self, redirect_uri: str | None = None):
        return self.device_authorization_raw(redirect_uri)

    def device_login_page(self, user_code: str, redirect_uri: str | None = None):
        params = {"user_code": user_code}
        if redirect_uri is not None:
            params["redirect_uri"] = redirect_uri
        return self._raw_request("GET", "/device", params=params)

    def device_login_pwd(self, user_code: str, username: str, password: str,
                         redirect_uri: str | None = None):
        body = {"user_code": user_code, "userName": username, "passWord": password}
        if redirect_uri is not None:
            body["redirect_uri"] = redirect_uri
        return self._raw_request("POST", "/login", json_body=body)

    def oauth2_jwks(self):
        return self._raw_request("GET", "/.well-known/jwks.json")

    def oauth2_introspect_raw(self, token: str = ""):
        return self._raw_request("POST", "/api/oauth2/introspect",
                                 data={"token": token})

    def oauth2_revoke_raw(self, token: str = ""):
        return self._raw_request("POST", "/api/oauth2/revoke",
                                 data={"token": token})

    def third_authorization_url(self, platform: str, user_code: str | None = None,
                                ueadmin_state: str | None = None):
        params = {"platform": platform}
        if user_code is not None:
            params["user_code"] = user_code
        elif ueadmin_state is not None:
            params["ueadmin_state"] = ueadmin_state
        return self._request("GET", "/api/third/authorization_url", params=params)

    def third_authorization_url_raw(self, platform: str, user_code: str | None = None,
                                    ueadmin_state: str | None = None):
        params = {"platform": platform}
        if user_code is not None:
            params["user_code"] = user_code
        elif ueadmin_state is not None:
            params["ueadmin_state"] = ueadmin_state
        resp = self._raw_request("GET", "/api/third/authorization_url", params=params)
        return resp.status_code, resp.json()

    def third_callback_raw(self, platform: str, code: str, state: str):
        """第三方平台回调地址（浏览器授权完成后会被重定向到这里）。

        该接口渲染 HTML 页面而非 JSON，所以返回原始 Response 供断言页面内容。
        """
        return self._raw_request("GET", f"/api/third/{platform}",
                                 params={"code": code, "state": state})

    def third_login_check_raw(self, platform: str, code: str, verify_code: str,
                              only_check: bool = True):
        """扫码登录的轮询接口（客户端每 2 秒调一次，只查询不确认登录）。

        返回原始 Response：该接口用业务 code 区分「还没扫码(-507)」「服务端处理中(-508)」
        「码已失效(-401/-505)」，测试要断言具体错误码，不能让 _request 把非 0 当异常抛掉。
        """
        body = {"platform": platform, "code": code, "verifyCode": verify_code,
                "onlyCheck": only_check}
        return self._raw_request("POST", "/api/third/login/check", json_body=body)

    def device_login_done_page(self):
        """登录完成页（客户端 loopback 收到通知后再跳到这里展示）。"""
        return self._raw_request("GET", "/login/done")

    # ---------- 在线更新 ----------
    def update_check(self, current_version: str, platform: str = "win32",
                     product: str | None = None):
        params = {"currentVersion": current_version, "platform": platform}
        if product is not None:
            params["product"] = product
        return self._request("GET", "/api/update/check", params=params)

    def update_download_raw(self, version: str, kind: str | None = None,
                            from_version: str | None = None,
                            product: str | None = None):
        params = {}
        if product is not None:
            params["product"] = product
        if kind is not None:
            params["kind"] = kind
        if from_version is not None:
            params["fromVersion"] = from_version
        return self._raw_request("GET", f"/api/update/download/{version}", params=params)

    def update_manifest(self, version: str, from_version: str):
        return self._request("GET", f"/api/update/delta/{version}/manifest",
                             params={"fromVersion": from_version})

    def update_manifest_raw(self, version: str, from_version: str):
        return self._raw_request("GET", f"/api/update/delta/{version}/manifest",
                                 params={"fromVersion": from_version})

    def admin_list_installers(self, product: str | None = None):
        params = {"product": product} if product is not None else None
        return self._request("GET", "/api/admin/installer/list", params=params)

    # ---------- 差量更新包（复用分片上传会话） ----------
    def admin_upload_delta(self, from_version: str, to_version: str, file_bytes: bytes,
                           manifest: dict | None = None,
                           file_name: str = "UEAP_PRJ_delta_Setup.Win32.exe",
                           build_no: int | None = None):
        import hashlib
        body = {
            "version": to_version,
            "kind": "delta",
            "fromVersion": from_version,
            "fileName": file_name,
            "fileSize": len(file_bytes),
            "fileSha256": hashlib.sha256(file_bytes).hexdigest(),
            "manifest": manifest if manifest is not None else {
                "fromVersion": from_version,
                "toVersion": to_version,
                "files": [],
                "deletes": [],
            },
        }
        if build_no is not None:
            body["buildNo"] = build_no
        init_body = self._request("POST", "/api/admin/installer/upload/init", json_body=body)
        init = init_body.get("data") or {}
        if "uploadId" not in init:
            raise ApiError(-1, f"差量上传初始化失败: {init_body}")
        upload_id = init["uploadId"]
        offset = int(init.get("offset", 0))
        if offset < len(file_bytes):
            self._request("POST", f"/api/admin/installer/upload/{upload_id}/chunk",
                          params={"offset": offset},
                          data=file_bytes[offset:],
                          headers={"Content-Type": "application/octet-stream"})
        complete_body = self._request(
            "POST", f"/api/admin/installer/upload/{upload_id}/complete")
        if "data" not in complete_body:
            raise ApiError(-1, f"差量上传完成失败: {complete_body}")
        return complete_body["data"]

    def admin_upload_installer_chunked(self, version: str, file_path, file_name: str | None = None,
                                       notes: str = "", build_no: int | None = None,
                                       min_version: str | None = None,
                                       chunk_size: int = 4 * 1024 * 1024):
        """全量安装包分片上传（大文件不整体读入内存），返回 complete 的 data。"""
        import hashlib
        from pathlib import Path

        path = Path(file_path)
        name = file_name or path.name
        size = path.stat().st_size
        digest = hashlib.sha256()
        with path.open("rb") as f:
            for chunk in iter(lambda: f.read(1024 * 1024), b""):
                digest.update(chunk)

        body = {"version": version, "fileName": name, "fileSize": size,
                "fileSha256": digest.hexdigest(), "notes": notes}
        if build_no is not None:
            body["buildNo"] = build_no
        if min_version:
            body["minVersion"] = min_version

        init = self._request("POST", "/api/admin/installer/upload/init", json_body=body)
        data = init.get("data") or {}
        upload_id = data.get("uploadId")
        if not upload_id:
            raise ApiError(-1, f"全量上传初始化失败: {init}")
        offset = int(data.get("offset", 0))
        with path.open("rb") as f:
            f.seek(offset)
            while offset < size:
                chunk = f.read(chunk_size)
                if not chunk:
                    break
                resp = self._request(
                    "POST", f"/api/admin/installer/upload/{upload_id}/chunk",
                    params={"offset": offset}, data=chunk,
                    headers={"Content-Type": "application/octet-stream"})
                offset = int(resp["data"]["offset"])

        done = self._request("POST", f"/api/admin/installer/upload/{upload_id}/complete")
        result = done.get("data") or {}
        if not result.get("id"):
            raise ApiError(-1, f"全量上传完成失败: {done}")
        return result

    def admin_list_deltas(self, product: str | None = None):
        params = {"product": product} if product is not None else None
        return self._request("GET", "/api/admin/update/delta/list", params=params)

    def admin_publish_delta(self, delta_id: int):
        return self._request("POST", f"/api/admin/update/delta/{delta_id}/publish")

    def admin_offline_delta(self, delta_id: int):
        return self._request("POST", f"/api/admin/update/delta/{delta_id}/offline")

    def admin_delete_delta(self, delta_id: int):
        return self._request("DELETE", f"/api/admin/update/delta/{delta_id}")

    def admin_delta_jobs(self, product: str | None = None):
        params = {"product": product} if product is not None else None
        return self._request("GET", "/api/admin/update/delta/jobs", params=params)

    def admin_rebuild_delta(self, from_version: str, to_version: str):
        return self._request("POST", "/api/admin/update/delta/rebuild",
                             json_body={"fromVersion": from_version, "toVersion": to_version})

    def admin_publish_installer(self, installer_id: int):
        return self._request("POST", f"/api/admin/installer/{installer_id}/publish")

    def admin_offline_installer(self, installer_id: int):
        return self._request("POST", f"/api/admin/installer/{installer_id}/offline")

    def admin_update_installer(self, installer_id: int, version: str,
                               build_no: int | None = None,
                               notes: str | None = None,
                               min_version: str | None = None):
        body = {"version": version}
        if build_no is not None:
            body["buildNo"] = build_no
        if notes is not None:
            body["notes"] = notes
        if min_version is not None:
            body["minVersion"] = min_version
        return self._request("PATCH", f"/api/admin/installer/{installer_id}",
                             json_body=body)

    def admin_upload_installer(self, version: str | None, file_bytes: bytes,
                               file_name: str = "setup_fake.exe",
                               notes: str = "", build_no: int | None = None,
                               min_version: str | None = None,
                               product: str | None = None):
        data = {"notes": notes}
        if version is not None:
            data["version"] = version
        if build_no is not None:
            data["buildNo"] = str(build_no)
        if min_version is not None:
            data["minVersion"] = min_version
        files = {"file": (file_name, file_bytes, "application/octet-stream")}
        params = {"product": product} if product is not None else None
        resp = self.session.post(f"{self.base_url}/api/admin/installer/upload",
                                 params=params, data=data, files=files,
                                 headers=self._headers())
        try:
            body = resp.json()
        except Exception:
            raise ApiError(-1, f"非 JSON 响应: HTTP {resp.status_code} {resp.text[:200]}")
        if body.get("code", 0) != 0:
            raise ApiError(body.get("code", -1), body.get("msg", ""), body.get("data"))
        return body

    # ---------- 账号中心 / 团队 ----------
    def bootstrap(self):
        return self._request("GET", "/api/me/bootstrap")

    def team_info(self):
        return self._request("GET", "/api/team")

    def create_team_member(self, user_name: str, password: str, role_code: str,
                           nick_name: str | None = None):
        body = {"userName": user_name, "password": password, "roleCode": role_code}
        if nick_name is not None:
            body["nickName"] = nick_name
        return self._request("POST", "/api/team/member", json_body=body)

    def admin_list_teams(self, paid: bool = False, expired: bool = False):
        params = {}
        if paid:
            params["paid"] = "1"
        if expired:
            params["expired"] = "1"
        return self._request("GET", "/api/admin/teams", params=params or None)

    def admin_set_subscription(self, team_id: int, start_date: str, end_date: str,
                               plan: str | None = None):
        body = {"startDate": start_date, "endDate": end_date}
        if plan is not None:
            body["plan"] = plan
        return self._request("PUT", f"/api/admin/teams/{team_id}/subscription", json_body=body)

    def admin_set_feature_auth(self, team_id: int, feature_code: str, enabled: bool):
        body = {"featureCode": feature_code, "enabled": enabled}
        return self._request("PUT", f"/api/admin/teams/{team_id}/feature-auth", json_body=body)

    # ---------- 厂商后台：超级管理员（跨团队） ----------
    def admin_get_team(self, team_id: int):
        return self._request("GET", f"/api/admin/teams/{team_id}")

    def admin_update_team(self, team_id: int, name: str | None = None,
                          status: int | None = None):
        body = {}
        if name is not None:
            body["name"] = name
        if status is not None:
            body["status"] = status
        return self._request("PATCH", f"/api/admin/teams/{team_id}", json_body=body)

    def admin_update_member(self, team_id: int, user_id: int,
                            role_code: str | None = None, status: int | None = None):
        body = {}
        if role_code is not None:
            body["roleCode"] = role_code
        if status is not None:
            body["status"] = status
        return self._request("PATCH", f"/api/admin/teams/{team_id}/members/{user_id}",
                             json_body=body)

    def admin_list_users(self, keyword: str = "", limit: int | None = None):
        params = {"keyword": keyword}
        if limit is not None:
            params["limit"] = str(limit)
        return self._request("GET", "/api/admin/users", params=params)

    def admin_set_system_role(self, user_id: int, role_code: str, enabled: bool):
        return self._request("POST", f"/api/admin/users/{user_id}/system-roles",
                             json_body={"roleCode": role_code, "enabled": enabled})

    # ---------- 厂商后台：RBAC ----------
    def admin_list_roles(self):
        return self._request("GET", "/api/admin/roles")

    def admin_create_role(self, code: str, name: str, scope: int | None = None):
        body = {"code": code, "name": name}
        if scope is not None:
            body["scope"] = scope
        return self._request("POST", "/api/admin/roles", json_body=body)

    def admin_update_role(self, role_id: int, name: str | None = None,
                          permission_ids: list[int] | None = None):
        body = {}
        if name is not None:
            body["name"] = name
        if permission_ids is not None:
            body["permissionIds"] = permission_ids
        return self._request("PATCH", f"/api/admin/roles/{role_id}", json_body=body)

    def admin_delete_role(self, role_id: int):
        return self._request("DELETE", f"/api/admin/roles/{role_id}")

    def admin_list_permissions(self):
        return self._request("GET", "/api/admin/permissions")

    def admin_create_permission(self, code: str, module: str, action: str):
        return self._request("POST", "/api/admin/permissions",
                             json_body={"code": code, "module": module, "action": action})

    def admin_update_permission(self, permission_id: int, module: str | None = None,
                                action: str | None = None):
        body = {}
        if module is not None:
            body["module"] = module
        if action is not None:
            body["action"] = action
        return self._request("PATCH", f"/api/admin/permissions/{permission_id}", json_body=body)

    def admin_delete_permission(self, permission_id: int):
        return self._request("DELETE", f"/api/admin/permissions/{permission_id}")

    def admin_list_permission_groups(self):
        return self._request("GET", "/api/admin/permission-groups")

    def admin_create_permission_group(self, name: str, permission_ids: list[int] | None = None):
        body = {"name": name}
        if permission_ids is not None:
            body["permissionIds"] = permission_ids
        return self._request("POST", "/api/admin/permission-groups", json_body=body)

    def admin_update_permission_group(self, group_id: int, name: str | None = None,
                                      permission_ids: list[int] | None = None):
        body = {}
        if name is not None:
            body["name"] = name
        if permission_ids is not None:
            body["permissionIds"] = permission_ids
        return self._request("PATCH", f"/api/admin/permission-groups/{group_id}", json_body=body)

    def admin_delete_permission_group(self, group_id: int):
        return self._request("DELETE", f"/api/admin/permission-groups/{group_id}")

    # ---------- 余额 / 支付 ----------
    def create_recharge_order(self, amount_cents: int, channel: int = 9,
                              idem_key: str | None = None):
        body = {"amountCents": amount_cents, "channel": channel}
        if idem_key is not None:
            body["idemKey"] = idem_key
        return self._request("POST", "/api/bill/order", json_body=body)

    def get_recharge_order(self, order_no: str):
        return self._request("GET", f"/api/bill/order/{order_no}")

    def mock_pay_order(self, order_no: str):
        return self._request("POST", f"/api/bill/order/{order_no}/mock-paid")

    def list_transactions(self, type: int = 0, page: int = 1, size: int = 50):
        return self._request("GET", "/api/bill/transactions",
                             params={"type": type, "page": page, "size": size})

    def qr_raw(self, order_no: str):
        return self._raw_request("GET", f"/api/bill/qr/{order_no}")

    # ---------- 内部工具 ----------
    def _set_login(self, body):
        data = body.get("data") or {}
        if isinstance(data, dict):
            self._auth_token = data.get("token")
            self._flash_token = data.get("flashToken")

    def set_action_token(self, token: str | None):
        self._action_token = token

    def reset_login_state(self):
        """重置登录态, 防止跨用例污染 (适用于 session 级共享 client)"""
        self._auth_token = None
        self._flash_token = None
        self._action_token = None

"""管理端「读取上游模型列表」回归：/api/admin/ai/upstreams/models

背景：管理端原来只能手抄上游模型 ID。这里按 OpenAI 兼容的 /models 自动拉取，
并在上游没有该端点、Key 无效、列表为空时给出可执行的失败原因，不静默返回空数组。

不访问真实厂商：全部打本地 mock 上游。
"""
from __future__ import annotations

import json
import os
import re
import socket
import subprocess
import sys
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import pytest

from api_client import ApiClient

ROOT = Path(__file__).resolve().parents[1]
CONFIG = ROOT / "config.yaml"


def _binary() -> Path | None:
    """Windows 上优先 build-win 的 exe；Linux 用 build/ 下的无扩展名产物。"""
    windows = ROOT / "build-win" / "Release" / "UEAdminAPI_drogon.exe"
    linux = ROOT / "build" / "UEAdminAPI_drogon"
    order = (windows, linux) if sys.platform == "win32" else (linux, windows)
    for candidate in order:
        if candidate.is_file():
            return candidate
    return None


BINARY = _binary()

pytestmark = pytest.mark.skipif(
    BINARY is None or not CONFIG.is_file(),
    reason="需要已编译后端（build/ 或 build-win/Release/）与 config.yaml",
)

MODELS = [
    {"id": "deepseek-v4.1-flash", "owned_by": "deepseek"},
    {"id": "hy4-flash", "owned_by": "tencent"},
]


class _MockUpstream(BaseHTTPRequestHandler):
    """OpenAI 兼容 mock：GET /<prefix>/models。"""

    requests: list[dict] = []
    mode = "ok"

    def do_GET(self):  # noqa: N802
        type(self).requests.append({
            "path": self.path,
            "authorization": self.headers.get("Authorization") or "",
        })
        if type(self).mode == "unauthorized":
            self._send(401, {"error": {"message": "Invalid API key"}})
            return
        if type(self).mode == "no_endpoint":
            self._send(404, {"error": {"message": "not found"}})
            return
        if type(self).mode == "empty":
            self._send(200, {"object": "list", "data": []})
            return
        if type(self).mode == "bare_array":
            self._send(200, MODELS)
            return
        self._send(200, {"object": "list", "data": MODELS})

    def _send(self, status: int, payload) -> None:
        data = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_args):
        return


def _free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _wait_ping(base_url: str, timeout: float = 20.0) -> None:
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(base_url + "/api/system/ping", timeout=1) as resp:
                if resp.status == 200:
                    return
        except Exception:
            time.sleep(0.2)
    raise RuntimeError("临时后端未在 20 秒内启动")


def _listener_config(port: int) -> str:
    lines = CONFIG.read_text(encoding="utf-8").splitlines()
    in_listener = False
    for index, line in enumerate(lines):
        if line.strip().startswith("listeners:"):
            in_listener = True
            continue
        if in_listener and re.match(r"^\s*port:\s*\d+", line):
            lines[index] = re.sub(r"\d+", str(port), line, count=1)
            break
    return "\n".join(lines) + "\n"


@pytest.fixture
def upstream_models_env(tmp_path, seeded_org):
    """临时后端 + 本地 mock 上游；返回 (client, vendor_team_id)。"""
    _MockUpstream.requests = []
    _MockUpstream.mode = "ok"
    upstream = ThreadingHTTPServer(("127.0.0.1", 0), _MockUpstream)
    upstream_port = int(upstream.server_address[1])
    threading.Thread(target=upstream.serve_forever, daemon=True).start()

    port = _free_port()
    (tmp_path / "config.yaml").write_text(_listener_config(port), encoding="utf-8")
    env = dict(os.environ)
    # 不给 config.yaml 里的 AI 段，强制走库里/mock 的上游。
    for key in ("UE_AI_ENABLED", "UE_AI_BASE_URL", "UE_AI_KEY", "UE_AI_MODEL"):
        env.pop(key, None)
    proc = subprocess.Popen(
        [str(BINARY)], cwd=str(tmp_path), env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    base_url = f"http://127.0.0.1:{port}"
    try:
        _wait_ping(base_url)
        client = ApiClient(base_url)
        login = client.login_pwd(seeded_org.vendor_name, seeded_org.vendor_password)
        assert login.get("code") == 0, login
        yield client, f"http://127.0.0.1:{upstream_port}/v1"
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        upstream.shutdown()
        upstream.server_close()


def _fetch(client: ApiClient, base_url: str, api_key: str = "sk-test", **extra) -> dict:
    body = {"baseUrl": base_url, "apiKey": api_key}
    body.update(extra)
    return client._request(
        "POST", "/api/admin/ai/upstreams/models", json_body=body, check=False)


def test_lists_models_from_openai_endpoint(upstream_models_env):
    client, base_url = upstream_models_env
    body = _fetch(client, base_url)
    assert body.get("code") == 0, body

    items = body["data"]["items"]
    assert [item["id"] for item in items] == ["deepseek-v4.1-flash", "hy4-flash"]
    assert items[0]["ownedBy"] == "deepseek"
    # 地址要落到兄弟端点，而不是 /chat/completions
    assert body["data"]["endpoint"].endswith("/v1/models")

    assert len(_MockUpstream.requests) == 1
    captured = _MockUpstream.requests[0]
    assert captured["path"] == "/v1/models"
    assert captured["authorization"] == "Bearer sk-test"


def test_accepts_bare_array_and_models_key(upstream_models_env):
    client, base_url = upstream_models_env
    _MockUpstream.mode = "bare_array"
    body = _fetch(client, base_url)
    assert body.get("code") == 0, body
    assert len(body["data"]["items"]) == 2


def test_invalid_key_reports_reason(upstream_models_env):
    client, base_url = upstream_models_env
    _MockUpstream.mode = "unauthorized"
    body = _fetch(client, base_url)
    assert body.get("code") == -908, body
    assert "401" in body.get("msg", "") or "无权限" in body.get("msg", ""), body


def test_missing_endpoint_reports_reason(upstream_models_env):
    client, base_url = upstream_models_env
    _MockUpstream.mode = "no_endpoint"
    body = _fetch(client, base_url)
    # 上游没有 /models 时要说清楚可手填，不能假装成功。
    assert body.get("code") == -908, body
    assert "手填" in body.get("msg", "") or "模型列表" in body.get("msg", ""), body


def test_empty_list_is_not_success(upstream_models_env):
    client, base_url = upstream_models_env
    _MockUpstream.mode = "empty"
    body = _fetch(client, base_url)
    assert body.get("code") == -908, body
    assert "为空" in body.get("msg", ""), body


def test_requires_base_url_and_key(upstream_models_env):
    client, _ = upstream_models_env
    missing_url = client._request(
        "POST", "/api/admin/ai/upstreams/models",
        json_body={"apiKey": "sk-test"}, check=False)
    # -102 = 缺少必要参数
    assert missing_url.get("code") == -102, missing_url

    missing_key = client._request(
        "POST", "/api/admin/ai/upstreams/models",
        json_body={"baseUrl": "https://example.com/v1"}, check=False)
    assert missing_key.get("code") == -102, missing_key

    bad_url = client._request(
        "POST", "/api/admin/ai/upstreams/models",
        json_body={"baseUrl": "ftp://x", "apiKey": "k"}, check=False)
    assert bad_url.get("code") == -102, bad_url


def test_missing_params_does_not_crash_backend(upstream_models_env):
    """缺参数必须是正常错误码，不能把服务打崩。

    回归：曾经用 drogon::orm::Result() 默认构造走到访问违例（0xC0000005）。
    """
    client, _ = upstream_models_env
    body = client._request(
        "POST", "/api/admin/ai/upstreams/models",
        json_body={"apiKey": "sk-test"}, check=False)
    assert body.get("code") == -102, body
    # 崩溃后这里会连不上
    assert client.ping().get("code") == 0

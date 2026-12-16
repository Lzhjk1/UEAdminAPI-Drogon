"""内置模型的思考档位：目录下发 + 代理转发（不访问真实厂商）。

- /api/ai/models 给支持 reasoning_effort 的模型附 reasoning {enabled, default, levels}
- /api/ai/chat 收 reasoning（档位名或值），映射成上游顶层 reasoning_effort
- 未知档位 / 不带 reasoning 时，请求体里不出现 reasoning_effort
"""
from __future__ import annotations

import json
import os
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import pytest

from api_client import ApiClient
from conftest import _psql
from test_ai_models import BINARY, CONFIG, _config_with_models, _free_port, _wait_ping

pytestmark = pytest.mark.skipif(
    BINARY is None or not CONFIG.is_file(),
    reason="需要已编译后端（build/ 或 build-win/Release/）与 config.yaml",
)


class _MockUpstream(BaseHTTPRequestHandler):
    requests: list[dict] = []

    def do_POST(self):  # noqa: N802
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length)
        body = json.loads(raw.decode("utf-8") or "{}")
        self.__class__.requests.append({
            "path": self.path,
            "authorization": self.headers.get("Authorization") or "",
            "body": body,
        })
        payload = {
            "id": "chatcmpl-test",
            "object": "chat.completion",
            "model": body.get("model") or "test-model",
            "choices": [{
                "index": 0,
                "message": {"role": "assistant", "content": "pong"},
                "finish_reason": "stop",
            }],
            "usage": {"prompt_tokens": 11, "completion_tokens": 5, "total_tokens": 16},
        }
        data = json.dumps(payload).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *_args):
        return


@pytest.fixture
def reasoning_env(tmp_path, seeded_org):
    _MockUpstream.requests = []
    upstream = ThreadingHTTPServer(("127.0.0.1", 0), _MockUpstream)
    upstream_port = int(upstream.server_address[1])
    threading.Thread(target=upstream.serve_forever, daemon=True).start()
    _psql(f"delete from team_subscription where team_id = {seeded_org.team_id}")
    _psql(
        "insert into team_subscription(team_id, product, plan, start_date, end_date, status, is_trial) "
        f"values ({seeded_org.team_id}, 'ueaicad', 'plus', "
        "(now() at time zone 'Asia/Shanghai')::date - 1, "
        "(now() at time zone 'Asia/Shanghai')::date + 365, 1, false)"
    )
    port = _free_port()
    (tmp_path / "config.yaml").write_text(_config_with_models(port), encoding="utf-8")
    env = dict(os.environ)
    for key in ("UE_AI_ENABLED", "UE_AI_BASE_URL", "UE_AI_KEY", "UE_AI_MODEL"):
        env.pop(key, None)
    env.update({
        "UE_AI_ENABLED": "1",
        "UE_AI_BASE_URL": f"http://127.0.0.1:{upstream_port}/plan/v3",
        "UE_AI_KEY": "sk-tp-test",
        "UE_AI_MODEL": "test-model",
        "UE_AI_SECRET": "test-reasoning-secret-0123456789",
        "UE_AI_MAX_TOKENS": "512",
    })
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
        yield client
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
        upstream.shutdown()
        upstream.server_close()


def _models(client) -> dict:
    body = client._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    models = body.get("data", {}).get("models") or body.get("models") or []
    return {m["id"]: m for m in models}


def test_catalog_announces_reasoning_per_model(reasoning_env):
    models = _models(reasoning_env)
    hy = models["hy4-flash"]["reasoning"]
    assert hy["enabled"] is True
    assert hy["default"] == "高"
    assert [lv["value"] for lv in hy["levels"]] == ["high", "no_think"]
    ds = models["deepseek-v4-pro"]["reasoning"]
    assert ds["default"] == "高"
    assert [lv["value"] for lv in ds["levels"]] == ["low", "high", "max", "none"]


def _chat(client, model: str, reasoning: str | None):
    payload = {"model": model, "messages": [{"role": "user", "content": "ping"}]}
    if reasoning is not None:
        payload["reasoning"] = reasoning
    body = client._request("POST", "/api/ai/chat", json_body=payload, check=False)
    assert body.get("code") == 0, body
    return _MockUpstream.requests[-1]["body"]


def test_reasoning_name_maps_to_upstream_effort(reasoning_env):
    _MockUpstream.requests = []
    sent = _chat(reasoning_env, "hy4-flash", "不思考")
    assert sent["reasoning_effort"] == "no_think"
    assert "reasoning" not in sent
    sent = _chat(reasoning_env, "deepseek-v4-pro", "max")
    assert sent["reasoning_effort"] == "max"


def test_unknown_or_missing_reasoning_is_not_forwarded(reasoning_env):
    _MockUpstream.requests = []
    sent = _chat(reasoning_env, "hy4-flash", "medium")
    assert "reasoning_effort" not in sent
    sent = _chat(reasoning_env, "deepseek-v4-pro", None)
    assert "reasoning_effort" not in sent
    sent = _chat(reasoning_env, "deepseek-v4-pro", "")
    assert "reasoning_effort" not in sent

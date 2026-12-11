"""账户模型清单接口（/api/ai/models）。

清单来自配置文件 AI.Models，加模型重启即生效，不依赖数据库里的两档配置。
这里验证：按配置返回、字段完整、不泄漏 Key、未登录拒绝。
"""
from __future__ import annotations

import os
import re
import socket
import subprocess
import time
import urllib.request
from pathlib import Path

import pytest
import requests

from api_client import ApiClient

ROOT = Path(__file__).resolve().parents[1]
CONFIG = ROOT / "config.yaml"


def _binary() -> Path | None:
    """挑一个能在当前平台直接跑起来的后端二进制。

    build/ 是 WSL 里 CMake 配出来的 Linux ELF，build-win/ 是 MSVC 的 exe。
    两个目录都是 .gitignore 的本地产物，同一台机器上可能同时存在；
    在 Windows 上若先命中 ELF，Popen 会以 WinError 193 失败，
    所以这里按平台给候选排序，而不是按目录名硬排。
    """
    linux_build = ROOT / "build" / "UEAdminAPI_drogon"
    windows_build = ROOT / "build-win" / "Release" / "UEAdminAPI_drogon.exe"
    candidates = ((windows_build, linux_build) if os.name == "nt"
                  else (linux_build, windows_build))
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


BINARY = _binary()

pytestmark = pytest.mark.skipif(
    BINARY is None or not CONFIG.is_file(),
    reason="需要已编译后端（build/ 或 build-win/Release/）与 config.yaml",
)

MODELS_YAML = """  AI:
    Enabled: true
    Models:
      - Id: hy4-flash
        Name: 混元 4 Flash
        Multiplier: 1.0
        Note: 日常问答与出图
      - Id: deepseek-v4-pro
        Name: DeepSeek V4 Pro
        Multiplier: 10.0
        Note: 复杂推理与长流程
"""


def _free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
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


def _config_with_models(port: int) -> str:
    """把 AI.Models 注入 custom_config，并把监听端口换掉。"""
    lines = CONFIG.read_text(encoding="utf-8").splitlines()
    out: list[str] = []
    injected = False
    for line in lines:
        out.append(line)
        if not injected and line.strip() == "custom_config:":
            out.extend(MODELS_YAML.rstrip("\n").split("\n"))
            injected = True
    assert injected, "config.yaml 里没有 custom_config 段"
    text = "\n".join(out) + "\n"
    return re.sub(r"(listeners:\s*\n(?:.*\n)*?\s*port:\s*)\d+",
                  lambda m: m.group(1) + str(port), text, count=1)


@pytest.fixture
def models_env(tmp_path, seeded_org):
    port = _free_port()
    (tmp_path / "config.yaml").write_text(_config_with_models(port), encoding="utf-8")
    env = dict(os.environ)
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
        yield client
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()


def test_lists_configured_models(models_env):
    body = models_env._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    models = body.get("data", {}).get("models") or body.get("models") or []
    assert [m["id"] for m in models] == ["hy4-flash", "deepseek-v4-pro"]
    assert models[1]["name"] == "DeepSeek V4 Pro"
    assert float(models[1]["multiplier"]) == 10.0
    assert models[1]["note"] == "复杂推理与长流程"


def test_does_not_leak_api_key(models_env):
    body = models_env._request("GET", "/api/ai/models", check=False)
    text = str(body)
    assert "ApiKey" not in text and "apiKey" not in text
    assert "Secret" not in text


def test_requires_login(models_env):
    resp = requests.get(models_env.base_url + "/api/ai/models", timeout=5)
    assert resp.status_code in (401, 403) or resp.json().get("code") != 0


def test_yaml_injection_keeps_listener_port():
    # 纯字符串检查：注入 AI 段的同时不能把监听端口改丢
    text = _config_with_models(12345)
    assert "port: 12345" in text
    assert "Id: hy4-flash" in text

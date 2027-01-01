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

MODELS_YAML = """    Enabled: true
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


def _config_with_models(port: int, extra_yaml: str = "") -> str:
    """把 AI 的模型清单（以及可选的额外配置）合并进已有的 AI 段，并把监听端口换掉。

    注意：不能新插一个 `AI:` 键——config.yaml 里已有 `AI:`（放 ModelMultipliers），
    YAML 重复键会让后出现的覆盖先出现的，注入的 Models 就悄悄丢失了。
    """
    lines = CONFIG.read_text(encoding="utf-8").splitlines()
    out: list[str] = []
    injected = False
    for line in lines:
        out.append(line)
        if not injected and re.fullmatch(r"  AI:\s*", line):
            out.extend(MODELS_YAML.rstrip("\n").split("\n"))
            if extra_yaml:
                out.extend(extra_yaml.rstrip("\n").split("\n"))
            injected = True
    assert injected, "config.yaml 里没有 AI 段"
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


def test_exposes_official_price_table(models_env):
    """价目表跟着模型清单一起下发，管理端的「从上游目录添加」靠它预填单价。"""
    body = models_env._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    data = body.get("data") or {}
    table = data.get("priceTable") or body.get("priceTable") or {}
    expected = {
        "hy4-flash": 0.88,
        "hy4": 9.00,
        "hy-mt3-pro": 0.88,
        "hy-mt2-pro": 0.88,
        "hy-mt3-plus": 0.88,
        "hy-mt2-plus": 0.88,
        "hy-mt3-lite": 0.53,
        "hy-mt2-lite": 0.53,
        "deepseek-v4.1-flash-1017": 3.50,
        "deepseek-v4.1-flash-1214": 3.50,
        "deepseek-v4.1-flash": 3.50,
        "deepseek/deepseek-flash": 3.50,
        "deepseek-v4.1-flash-economy": 2.80,
        "deepseek-v4-pro-202606": 13.50,
        "deepseek-v4-pro-0813": 13.50,
        "deepseek/deepseek-v4-pro-0813": 13.50,
        "deepseek/deepseek-v4-pro": 13.50,
        "deepseek-v4-pro": 15.00,
        "glm-5.4": 13.00,
        "glm-5.3": 13.00,
        "glm-5.2": 13.00,
        "glm-5.3-flashx": 3.25,
        "glm-5.3-flash": 1.30,
        "kimi-k3.2-flash": 3.50,
        "kimi-k3.1-pro": 26.75,
        "kimi-k3.1-pro-highspeed": 53.50,
        "kimi-k3": 40.00,
        "kimi-k2.8-preview": 11.63,
        "kimi-k2.7-code-highspeed": 23.25,
        "kimi-k2.7-code": 11.63,
        "kimi-k2.6": 11.63,
        "minimax-m4": 8.75,
        "minimax-m4-highspeed": 17.50,
        "minimax-m3.1-flash": 1.75,
        "minimax-m3": 7.35,
        "mimo-v2.6-pro": 3.75,
        "mimo-v2.6-flash": 1.25,
        "step-5": 10.25,
        "step-5-preview": 10.25,
    }
    for model_id, price in expected.items():
        assert model_id in table, f"价目表缺少 {model_id}: {table}"
        assert abs(float(table[model_id]) - price) < 1e-6, (model_id, table[model_id])
    assert len(table) == len(expected), f"价目表条目数不符: {sorted(set(table) ^ set(expected))}"


def test_plain_user_does_not_receive_upstream_price(models_env, registered_email_account):
    """普通用户只该看到倍率：清单照发，采购单价 / 价目表 / 基准价都不下发。

    界面不显示还不够——单价是厂商成本，直接请求接口也不该拿到。
    """
    plain = ApiClient(models_env.base_url)
    registered_email_account.login(plain)
    body = plain._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    data = body.get("data") or {}
    models = data.get("models") or body.get("models") or []
    assert models, f"清单应当照常下发: {body}"
    assert data.get("canEdit") is False, data
    for model in models:
        assert "price" not in model, f"普通用户不该拿到上游单价: {model}"
    assert "priceTable" not in data and "priceTable" not in body
    assert "basePricePerMillion" not in data and "basePricePerMillion" not in body
    assert all(m.get("multiplier") is not None for m in models), models


def test_vendor_keeps_upstream_price(models_env):
    """厂商要拿单价预填价目表、算倍率，不能跟着一起剥。"""
    body = models_env._request("GET", "/api/ai/models", check=False)
    assert body.get("code") == 0, body
    data = body.get("data") or {}
    models = data.get("models") or body.get("models") or []
    assert data.get("canEdit") is True, data
    assert all(isinstance(m.get("price"), (int, float)) for m in models), models
    assert data.get("basePricePerMillion") is not None, data


def test_config_price_table_overrides_default(tmp_path, seeded_org):
    """config 里配了 AI.PriceTable 就整表覆盖内置默认表，加模型不用改代码。"""
    port = _free_port()
    extra = """    PriceTable:
      custom-model: 4.5
"""
    (tmp_path / "config.yaml").write_text(_config_with_models(port, extra), encoding="utf-8")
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
        body = client._request("GET", "/api/ai/models", check=False)
        assert body.get("code") == 0, body
        table = (body.get("data") or {}).get("priceTable") or body.get("priceTable") or {}
        assert table == {"custom-model": 4.5}, table
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()

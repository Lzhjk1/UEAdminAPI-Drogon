#!/usr/bin/env python3
"""发版漂移检查：本地写了、线上没有的代码，一眼就能看见。

背景（2026-12-12）
  「开放模型」加入清单失败，排查后发现前端与后端代码都在本地分支上，
  6 条提交从未 push、从未触发 CI、从未部署，线上还是上一次构建的版本。
  单元测试与端到端测试全绿，因为它们跑的是本地进程和 fake 后端——
  测的是「代码对不对」，没人测「线上跑的是不是这份代码」。

  这个脚本补的正是这一段：拿本地 HEAD 去比远端分支和线上接口。

用法
  python tools/check_release_drift.py
  python tools/check_release_drift.py --branch main-liyunfan
  # 连线上契约一起比（需要登录令牌文件，只做只读 GET）
  python tools/check_release_drift.py --token-file "%LOCALAPPDATA%/UEAI Studio/account.json" \
      --expect /api/admin/ai/settings:models

退出码
  0  没有漂移
  1  有未推送提交，或线上契约缺字段
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request

DEFAULT_BASE = "https://im.uesoft.com"


def git(*args: str) -> str:
    result = subprocess.run(
        ["git"] + list(args),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if result.returncode != 0:
        return ""
    return result.stdout.strip()


def current_branch() -> str:
    name = git("rev-parse", "--abbrev-ref", "HEAD")
    return name if name and name != "HEAD" else ""


def remote_ref(remote: str, branch: str) -> str:
    """优先用同名远端分支，没有就退回远端主干。"""
    for candidate in ("%s/%s" % (remote, branch), "%s/main" % remote, "%s/master" % remote):
        if git("rev-parse", "--verify", "--quiet", candidate):
            return candidate
    return ""


def pending_commits(ref: str) -> list[tuple[str, str]]:
    out = git("log", "--format=%h%x00%s", "%s..HEAD" % ref)
    rows = []
    for line in out.splitlines():
        if not line.strip():
            continue
        sha, _, subject = line.partition("\x00")
        rows.append((sha, subject))
    return rows


def changed_files(ref: str) -> list[str]:
    out = git("diff", "--name-only", "%s..HEAD" % ref)
    return [line for line in out.splitlines() if line.strip()]


def migrations_touched(files: list[str]) -> list[str]:
    return sorted(f for f in files if f.startswith("db/migrations/"))


def read_token(path: str) -> str:
    try:
        with open(path, "r", encoding="utf-8") as handle:
            data = json.load(handle)
    except (OSError, ValueError):
        return ""
    if isinstance(data, dict):
        return str(data.get("token") or "").strip()
    return ""


def probe(base: str, path: str, token: str) -> dict:
    """探测一个接口。区分三种结果，因为含义完全不同：

    404  路由不存在 —— 线上版本没有这个接口，是最硬的漂移证据
    401  令牌问题 —— 无法判断接口在不在，不能当成漂移
    200  接口在 —— 继续看字段
    """
    headers = {"Accept": "application/json"}
    if token:
        headers["Authorization"] = "Bearer " + token
    request = urllib.request.Request(base.rstrip("/") + path, headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=20) as response:
            status = response.status
            body = response.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        status = exc.code
        body = exc.read().decode("utf-8", "replace")
    except Exception as exc:  # noqa: BLE001 - 网络问题一律当探测失败
        return {"status": 0, "error": str(exc)}

    payload = None
    try:
        parsed = json.loads(body)
        if isinstance(parsed, dict):
            payload = parsed
    except ValueError:
        pass
    return {"status": status, "payload": payload}


def dig(data, dotted: str):
    """按 a.b.c 取嵌套字段，取不到返回 (False, None)。"""
    node = data
    for part in dotted.split("."):
        if not isinstance(node, dict) or part not in node:
            return False, None
        node = node[part]
    return True, node


def main() -> int:
    parser = argparse.ArgumentParser(description="检查本地代码与已发布版本之间的漂移")
    parser.add_argument("--remote", default="origin", help="远端名，默认 origin")
    parser.add_argument("--branch", default="", help="对比的远端分支，默认当前分支同名分支")
    parser.add_argument("--base", default=DEFAULT_BASE, help="账号服务地址")
    parser.add_argument("--token-file", default="", help="含 token 字段的 JSON 文件（只读探测用）")
    parser.add_argument(
        "--expect",
        action="append",
        default=[],
        metavar="PATH:FIELD",
        help="断言线上接口返回里存在该字段，可重复，如 /api/admin/ai/settings:models",
    )
    args = parser.parse_args()

    branch = args.branch or current_branch()
    ref = remote_ref(args.remote, branch)
    problems = 0

    print("本地分支: %s" % (branch or "(游离 HEAD)"))
    if not ref:
        print("找不到可对比的远端分支，跳过提交比对")
    else:
        rows = pending_commits(ref)
        print("对比对象: %s" % ref)
        if not rows:
            print("提交: 与远端一致，没有未推送的提交")
        else:
            problems += 1
            print("提交: 有 %d 条未推送——这些代码线上一定没有" % len(rows))
            build_hits = 0
            for sha, subject in rows:
                mark = ""
                if "[build]" in subject:
                    build_hits += 1
                    mark = "  (带 [build]，本应触发构建)"
                print("  %s %s%s" % (sha, subject, mark))
            if build_hits:
                print("  其中 %d 条标了 [build]：说明当时以为按下发布，实际没推上去" % build_hits)

        files = changed_files(ref)
        migrations = migrations_touched(files)
        if migrations:
            print("迁移: 未发布的迁移 %d 个，发版时必须执行" % len(migrations))
            for item in migrations:
                print("  " + item)
            problems += 1

    if args.expect:
        token = read_token(os.path.expandvars(args.token_file)) if args.token_file else ""
        print("契约: 探测 %s%s" % (args.base, "" if token else "（未带令牌，只能看路由在不在）"))
        cache: dict[str, dict] = {}
        for spec in args.expect:
            path, _, field = spec.partition(":")
            if not path:
                continue
            if path not in cache:
                cache[path] = probe(args.base, path, token)
            res = cache[path]
            status = res.get("status", 0)
            if status == 404:
                problems += 1
                print("  %-38s 路由不存在——线上没有这个接口" % path)
            elif status == 401:
                print("  %-38s 令牌失效，判断不了（换一个令牌再跑）" % path)
            elif status != 200:
                print("  %-38s 请求失败: HTTP %s %s" % (path, status, res.get("error", "")))
            else:
                data = (res.get("payload") or {}).get("data")
                if not field:
                    print("  %-38s 接口在" % path)
                    continue
                found, _ = dig(data, field)
                if found:
                    print("  %-38s 字段 %s: 在" % (path, field))
                else:
                    problems += 1
                    keys = sorted(data.keys()) if isinstance(data, dict) else type(data).__name__
                    print("  %-38s 字段 %s: 缺失（线上实际有 %s）" % (path, field, keys))

    print()
    print("结论: %s" % ("发现漂移，先发版再谈功能" if problems else "没有漂移"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

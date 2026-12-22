#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ENV_FILE="${BG_ENV_FILE:-${SCRIPT_DIR}/bluegreen.env}"

if [[ -f "$ENV_FILE" ]]; then
    # shellcheck disable=SC1090
    source "$ENV_FILE"
fi

BLUE_CONTAINER="${BLUE_CONTAINER:-UEAdminAPI_drogon_blue}"
GREEN_CONTAINER="${GREEN_CONTAINER:-UEAdminAPI_drogon_green}"
LEGACY_CONTAINER="${LEGACY_CONTAINER:-UEAdminAPI_drogon}"

BLUE_PORT="${BLUE_PORT:-6661}"
GREEN_PORT="${GREEN_PORT:-6662}"
LEGACY_PORT="${LEGACY_PORT:-6666}"
CONTAINER_PORT="${CONTAINER_PORT:-6666}"

UPSTREAM_FILE="${UPSTREAM_FILE:-/etc/nginx/conf.d/ueadmin_upstream.inc}"
STATE_FILE="${STATE_FILE:-/var/lib/ueadmin-bluegreen.state}"
NGINX_TEST_CMD="${NGINX_TEST_CMD:-nginx -t}"
NGINX_RELOAD_CMD="${NGINX_RELOAD_CMD:-nginx -s reload}"
HEALTH_TIMEOUT="${HEALTH_TIMEOUT:-30}"
SKIP_PULL="${SKIP_PULL:-0}"
CONTAINER_ENTRYPOINT="${CONTAINER_ENTRYPOINT:-}"
DOCKER_CONNECT_NETS="${DOCKER_CONNECT_NETS:-}"

PG_CONTAINER="${PG_CONTAINER:-postgres_db}"
PG_USER="${PG_USER:-postgres}"
PG_DB="${PG_DB:-postgres}"
BACKUP_DIR="${BACKUP_DIR:-/var/backups/ueadmin}"

log() {
    printf '[%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*"
}

die() {
    printf '[ERROR] %s\n' "$*" >&2
    exit 1
}

slot_container() {
    case "$1" in
        blue)   echo "$BLUE_CONTAINER" ;;
        green)  echo "$GREEN_CONTAINER" ;;
        legacy) echo "$LEGACY_CONTAINER" ;;
        *) die "未知槽位: $1（仅支持 blue / green / legacy）" ;;
    esac
}

slot_port() {
    case "$1" in
        blue)   echo "$BLUE_PORT" ;;
        green)  echo "$GREEN_PORT" ;;
        legacy) echo "$LEGACY_PORT" ;;
        *) die "未知槽位: $1" ;;
    esac
}

container_state() {
    if docker inspect "$1" >/dev/null 2>&1; then
        docker inspect -f '{{.State.Status}}' "$1"
    else
        echo "absent"
    fi
}

container_image() {
    if docker inspect "$1" >/dev/null 2>&1; then
        docker inspect -f '{{.Config.Image}}' "$1"
    else
        echo "-"
    fi
}

load_state() {
    ACTIVE_SLOT=""
    PREV_SLOT=""
    BLUE_IMAGE="-"
    GREEN_IMAGE="-"
    LEGACY_IMAGE="-"
    if [[ -f "$STATE_FILE" ]]; then
        # shellcheck disable=SC1090
        source "$STATE_FILE"
    fi
    if [[ -z "$ACTIVE_SLOT" && -f "$UPSTREAM_FILE" ]]; then
        if grep -q ":${BLUE_PORT}[ ;]" "$UPSTREAM_FILE" 2>/dev/null; then
            ACTIVE_SLOT="blue"
        elif grep -q ":${GREEN_PORT}[ ;]" "$UPSTREAM_FILE" 2>/dev/null; then
            ACTIVE_SLOT="green"
        elif grep -q ":${LEGACY_PORT}[ ;]" "$UPSTREAM_FILE" 2>/dev/null; then
            ACTIVE_SLOT="legacy"
        fi
    fi
    if [[ -z "$ACTIVE_SLOT" ]]; then
        if [[ "$(container_state "$LEGACY_CONTAINER")" == "running" ]]; then
            ACTIVE_SLOT="legacy"
        elif [[ "$(container_state "$BLUE_CONTAINER")" == "running" ]]; then
            ACTIVE_SLOT="blue"
        elif [[ "$(container_state "$GREEN_CONTAINER")" == "running" ]]; then
            ACTIVE_SLOT="green"
        else
            ACTIVE_SLOT="none"
        fi
    fi
}

save_state() {
    local state_dir
    state_dir="$(dirname "$STATE_FILE")"
    mkdir -p "$state_dir"
    local tmp_state="${STATE_FILE}.tmp.$$"
    cat >"$tmp_state" <<EOF
ACTIVE_SLOT="${ACTIVE_SLOT}"
PREV_SLOT="${PREV_SLOT}"
BLUE_IMAGE="${BLUE_IMAGE}"
GREEN_IMAGE="${GREEN_IMAGE}"
LEGACY_IMAGE="${LEGACY_IMAGE}"
UPDATED_AT="$(date '+%Y-%m-%d %H:%M:%S')"
EOF
    mv "$tmp_state" "$STATE_FILE"
}

check_port_healthy() {
    local port="$1"
    local ping_code jwks_body
    ping_code="$(curl -s --max-time 2 -o /dev/null -w '%{http_code}' "http://127.0.0.1:${port}/api/system/ping" 2>/dev/null || echo "000")"
    [[ "$ping_code" == "200" ]] || return 1
    jwks_body="$(curl -s --max-time 2 "http://127.0.0.1:${port}/.well-known/jwks.json" 2>/dev/null || true)"
    [[ "$jwks_body" == *'"keys"'* ]] || return 1
    return 0
}

wait_healthy() {
    local slot="$1"
    local cname port deadline
    cname="$(slot_container "$slot")"
    port="$(slot_port "$slot")"
    deadline=$((SECONDS + HEALTH_TIMEOUT))
    log "等待槽位 ${slot} (${cname}, 127.0.0.1:${port}) 就绪，超时 ${HEALTH_TIMEOUT}s..."
    while ((SECONDS < deadline)); do
        if [[ "$(container_state "$cname")" != "running" ]]; then
            log "容器 ${cname} 未处于 running 状态"
            docker logs --tail 30 "$cname" >&2 || true
            return 1
        fi
        if check_port_healthy "$port"; then
            log "槽位 ${slot} 健康检查通过 (/api/system/ping + /.well-known/jwks.json)"
            return 0
        fi
        sleep 0.5
    done
    log "槽位 ${slot} 健康检查超时"
    docker logs --tail 40 "$cname" >&2 || true
    return 1
}

write_upstream_and_reload() {
    local target_port="$1"
    local up_dir backup_file="" tmp_file
    up_dir="$(dirname "$UPSTREAM_FILE")"
    mkdir -p "$up_dir"

    if [[ -f "$UPSTREAM_FILE" ]]; then
        backup_file="${UPSTREAM_FILE}.bak.$$"
        cp -p "$UPSTREAM_FILE" "$backup_file"
    fi

    tmp_file="${UPSTREAM_FILE}.tmp.$$"
    cat >"$tmp_file" <<EOF
# 由 deploy-bluegreen.sh 自动维护，请勿手工修改
server 127.0.0.1:${target_port} max_fails=2 fail_timeout=5s;
EOF
    mv "$tmp_file" "$UPSTREAM_FILE"

    if ! bash -c "$NGINX_TEST_CMD" >/dev/null 2>&1; then
        log "Nginx 配置校验失败，正在自动还原 upstream 文件..."
        if [[ -n "$backup_file" && -f "$backup_file" ]]; then
            mv "$backup_file" "$UPSTREAM_FILE"
        else
            rm -f "$UPSTREAM_FILE"
        fi
        bash -c "$NGINX_TEST_CMD" || true
        die "已回退 upstream 文件，取消 reload"
    fi

    rm -f "$backup_file"
    bash -c "$NGINX_RELOAD_CMD"
    log "Nginx 已热重载，流量切换至 127.0.0.1:${target_port}"
}

cmd_status() {
    load_state
    echo "=== UEAdminAPI 蓝绿状态 ==="
    echo "ACTIVE_SLOT=${ACTIVE_SLOT}  PREV_SLOT=${PREV_SLOT:-none}"
    if [[ -f "$UPSTREAM_FILE" ]]; then
        echo "UPSTREAM(${UPSTREAM_FILE}): $(tr '\n' ' ' < "$UPSTREAM_FILE")"
    else
        echo "UPSTREAM(${UPSTREAM_FILE}): <不存在>"
    fi
    for s in blue green legacy; do
        local c p st img hp="unhealthy"
        c="$(slot_container "$s")"
        p="$(slot_port "$s")"
        st="$(container_state "$c")"
        img="$(container_image "$c")"
        if [[ "$st" == "running" ]] && check_port_healthy "$p"; then
            hp="healthy"
        elif [[ "$st" != "running" ]]; then
            hp="-"
        fi
        printf '  %-6s container=%-26s port=127.0.0.1:%-5s state=%-9s health=%-9s image=%s\n' \
            "$s" "$c" "$p" "$st" "$hp" "$img"
    done
}

cmd_migrate() {
    [[ $# -ge 1 ]] || die "用法: $0 migrate <sql_file...>"
    for f in "$@"; do
        [[ -f "$f" ]] || die "找不到迁移 SQL 文件: $f"
    done

    mkdir -p "$BACKUP_DIR"
    local stamp dump_file
    stamp="$(date '+%Y%m%d_%H%M%S')"
    dump_file="${BACKUP_DIR}/ueadmin_pre_migrate_${stamp}.sql.gz"
    log "先备份数据库 (${PG_CONTAINER}/${PG_DB}) 到 ${dump_file}..."
    docker exec "$PG_CONTAINER" pg_dump -U "$PG_USER" -d "$PG_DB" | gzip > "$dump_file"
    log "数据库备份完成: $(du -h "$dump_file" | awk '{print $1}')"

    for f in "$@"; do
        log "执行迁移 (lock_timeout=3s): $f"
        {
            printf "SET lock_timeout = '3s';\n"
            cat "$f"
        } | docker exec -i "$PG_CONTAINER" psql -U "$PG_USER" -d "$PG_DB" -v ON_ERROR_STOP=1
        log "迁移完成: $f"
    done
}

cmd_deploy() {
    [[ $# -ge 1 ]] || die "用法: $0 deploy <image_ref> [--switch]"
    local image_ref="$1"
    shift
    local do_switch=0
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --switch) do_switch=1 ;;
            *) die "未知参数: $1" ;;
        esac
        shift
    done

    load_state
    local target_slot="green"
    if [[ "$ACTIVE_SLOT" == "green" ]]; then
        target_slot="blue"
    fi
    local cname port
    cname="$(slot_container "$target_slot")"
    port="$(slot_port "$target_slot")"

    log "当前生效槽位: ${ACTIVE_SLOT} -> 本次部署目标槽位: ${target_slot} (${cname}, 127.0.0.1:${port})"

    if [[ "$SKIP_PULL" != "1" ]]; then
        log "拉取镜像: ${image_ref}"
        docker pull "$image_ref"
    else
        log "SKIP_PULL=1，使用本机已有镜像: ${image_ref}"
    fi

    if [[ "$(container_state "$cname")" != "absent" ]]; then
        log "清理目标非活跃槽位旧容器: ${cname}"
        docker stop "$cname" >/dev/null 2>&1 || true
        docker rm "$cname" >/dev/null 2>&1 || true
    fi

    local -a create_cmd=(
        docker create
        --name "$cname"
        --restart unless-stopped
        -p "127.0.0.1:${port}:${CONTAINER_PORT}"
    )

    if [[ -n "$CONTAINER_ENTRYPOINT" ]]; then
        create_cmd+=(--entrypoint "$CONTAINER_ENTRYPOINT")
    fi
    if declare -p DOCKER_RUN_ARGS >/dev/null 2>&1; then
        create_cmd+=("${DOCKER_RUN_ARGS[@]}")
    fi
    if [[ -n "${EXTRA_DOCKER_ARGS:-}" ]]; then
        # shellcheck disable=SC2206
        local -a extra_arr=($EXTRA_DOCKER_ARGS)
        create_cmd+=("${extra_arr[@]}")
    fi
    create_cmd+=("$image_ref")

    log "创建并启动新容器 ${cname}..."
    "${create_cmd[@]}" >/dev/null
    if [[ -n "$DOCKER_CONNECT_NETS" ]]; then
        for net in $DOCKER_CONNECT_NETS; do
            docker network connect "$net" "$cname" >/dev/null
        done
    fi
    docker start "$cname" >/dev/null

    if ! wait_healthy "$target_slot"; then
        die "新容器 ${cname} 启动或健康检查失败，在线槽位 ${ACTIVE_SLOT} 未受影响"
    fi

    if [[ "$target_slot" == "blue" ]]; then
        BLUE_IMAGE="$image_ref"
    else
        GREEN_IMAGE="$image_ref"
    fi
    save_state

    if [[ "$do_switch" == "1" ]]; then
        cmd_switch "$target_slot"
    else
        log "槽位 ${target_slot} 已就绪，可先本地验证 http://127.0.0.1:${port} 后执行: $0 switch ${target_slot}"
    fi
}

cmd_switch() {
    [[ $# -eq 1 ]] || die "用法: $0 switch <blue|green|legacy>"
    local target="$1"
    local cname port
    cname="$(slot_container "$target")"
    port="$(slot_port "$target")"

    load_state
    if [[ "$(container_state "$cname")" != "running" ]]; then
        die "拒绝切换：目标槽位 ${target} (${cname}) 当前未运行"
    fi
    if ! check_port_healthy "$port"; then
        die "拒绝切换：目标槽位 ${target} (127.0.0.1:${port}) 健康检查未通过"
    fi

    local t_start t_end
    t_start="$(date +%s%3N)"
    write_upstream_and_reload "$port"
    t_end="$(date +%s%3N)"

    if [[ "$ACTIVE_SLOT" != "$target" && "$ACTIVE_SLOT" != "none" ]]; then
        PREV_SLOT="$ACTIVE_SLOT"
    fi
    ACTIVE_SLOT="$target"
    save_state
    log "切流完成：${PREV_SLOT:-none} -> ${ACTIVE_SLOT}（切换耗时 $((t_end - t_start)) ms）"
}

cmd_rollback() {
    load_state
    [[ -n "$PREV_SLOT" && "$PREV_SLOT" != "$ACTIVE_SLOT" ]] || die "没有可回滚的 PREV_SLOT (当前=${ACTIVE_SLOT}, 前一槽位=${PREV_SLOT:-none})"
    local cname st t_start t_end
    cname="$(slot_container "$PREV_SLOT")"
    st="$(container_state "$cname")"
    t_start="$(date +%s%3N)"

    if [[ "$st" == "absent" ]]; then
        die "旧槽位容器 ${cname} 不存在，请使用 $0 deploy <旧镜像tag> --switch 恢复"
    fi
    if [[ "$st" != "running" ]]; then
        log "旧槽位 ${PREV_SLOT} (${cname}) 处于冷备 (${st})，正在拉起并等待健康检查..."
        docker start "$cname" >/dev/null
        wait_healthy "$PREV_SLOT" || die "旧槽位拉起后健康检查失败"
    fi

    cmd_switch "$PREV_SLOT"
    t_end="$(date +%s%3N)"
    log "回滚完成，总耗时 $((t_end - t_start)) ms"
}

cmd_retire_old() {
    load_state
    [[ -n "$PREV_SLOT" && "$PREV_SLOT" != "$ACTIVE_SLOT" ]] || {
        log "当前无待停用的旧槽位 (ACTIVE=${ACTIVE_SLOT}, PREV=${PREV_SLOT:-none})"
        return 0
    }
    local cname st
    cname="$(slot_container "$PREV_SLOT")"
    st="$(container_state "$cname")"
    if [[ "$st" == "running" ]]; then
        log "停止旧槽位 ${PREV_SLOT} (${cname}) 转为冷备（保留容器以便 <2s 快速回滚）..."
        docker stop "$cname" >/dev/null
        log "旧槽位 ${cname} 已转为冷备"
    else
        log "旧槽位 ${PREV_SLOT} (${cname}) 当前状态为 ${st}，无需停止"
    fi
}

usage() {
    cat <<EOF
用法: $0 <子命令> [参数]
  status                      查看蓝绿槽位、Nginx upstream 与健康状态
  migrate <sql_file...>       先 pg_dump 备份库，再以 lock_timeout=3s 执行迁移
  deploy <image> [--switch]   向非活跃槽位部署指定固定标签镜像并健康检查
  switch <blue|green|legacy>  校验目标健康后热切 Nginx 流量
  rollback                    切回 PREV_SLOT（冷备时自动 start+探活+reload）
  retire-old                  停止旧槽位转为冷备（避免后台任务双跑，保留容器与镜像）
EOF
}

main() {
    [[ $# -ge 1 ]] || { usage; exit 1; }
    local cmd="$1"
    shift
    case "$cmd" in
        status)     cmd_status "$@" ;;
        migrate)    cmd_migrate "$@" ;;
        deploy)     cmd_deploy "$@" ;;
        switch)     cmd_switch "$@" ;;
        rollback)   cmd_rollback "$@" ;;
        retire-old) cmd_retire_old "$@" ;;
        -h|--help|help) usage ;;
        *) die "未知子命令: $cmd" ;;
    esac
}

main "$@"

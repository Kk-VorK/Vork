#!/bin/sh
# Container entrypoint: supplies network/path defaults and wires optional
# sealed VORCFG01 (.x) configuration files mounted at /etc/vorkd.
set -eu

if [ "$#" -eq 0 ]; then
  set -- vorkd
fi

cmd="$1"
shift

case "$cmd" in
  vorkd)
    if [ -f /etc/vorkd/acl.x ]; then
      exec vorkd \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --data-dir "${VORK_DATA_DIR:-${KLIB_DATA_DIR:-/var/lib/vorkd}}" \
        --save-interval "${VORK_SAVE_INTERVAL:-${KLIB_SAVE_INTERVAL:-15}}" \
        --acl-file /etc/vorkd/acl.x \
        "$@"
    elif [ -f /etc/vorkd/acl.txt ]; then
      exec vorkd \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --data-dir "${VORK_DATA_DIR:-${KLIB_DATA_DIR:-/var/lib/vorkd}}" \
        --save-interval "${VORK_SAVE_INTERVAL:-${KLIB_SAVE_INTERVAL:-15}}" \
        --acl-file /etc/vorkd/acl.txt \
        "$@"
    else
      exec vorkd \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --data-dir "${VORK_DATA_DIR:-${KLIB_DATA_DIR:-/var/lib/vorkd}}" \
        --save-interval "${VORK_SAVE_INTERVAL:-${KLIB_SAVE_INTERVAL:-15}}" \
        "$@"
    fi
    ;;
  vork-http)
    if [ -f /etc/vorkd/http.token.x ]; then
      exec vork-http \
        --host "${VORK_HTTP_HOST:-${KLIB_HTTP_HOST:-0.0.0.0}}" \
        --port "${VORK_HTTP_PORT:-${KLIB_HTTP_PORT:-8085}}" \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --token-file /etc/vorkd/http.token.x \
        "$@"
    elif [ -f /etc/vorkd/http.token ]; then
      exec vork-http \
        --host "${VORK_HTTP_HOST:-${KLIB_HTTP_HOST:-0.0.0.0}}" \
        --port "${VORK_HTTP_PORT:-${KLIB_HTTP_PORT:-8085}}" \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --token-file /etc/vorkd/http.token \
        "$@"
    else
      exec vork-http \
        --host "${VORK_HTTP_HOST:-${KLIB_HTTP_HOST:-0.0.0.0}}" \
        --port "${VORK_HTTP_PORT:-${KLIB_HTTP_PORT:-8085}}" \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        "$@"
    fi
    ;;
  vork-redis)
    if [ -f /etc/vorkd/redis.token.x ]; then
      exec vork-redis \
        --host "${VORK_REDIS_HOST:-${KLIB_REDIS_HOST:-0.0.0.0}}" \
        --port "${VORK_REDIS_PORT:-${KLIB_REDIS_PORT:-6379}}" \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --vault "${VORK_VAULT:-${KLIB_VAULT:-redis}}" \
        --token-file /etc/vorkd/redis.token.x \
        "$@"
    elif [ -f /etc/vorkd/redis.token ]; then
      exec vork-redis \
        --host "${VORK_REDIS_HOST:-${KLIB_REDIS_HOST:-0.0.0.0}}" \
        --port "${VORK_REDIS_PORT:-${KLIB_REDIS_PORT:-6379}}" \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --vault "${VORK_VAULT:-${KLIB_VAULT:-redis}}" \
        --token-file /etc/vorkd/redis.token \
        "$@"
    else
      exec vork-redis \
        --host "${VORK_REDIS_HOST:-${KLIB_REDIS_HOST:-0.0.0.0}}" \
        --port "${VORK_REDIS_PORT:-${KLIB_REDIS_PORT:-6379}}" \
        --socket "${VORK_SOCKET:-${KLIB_SOCKET:-/run/vorkd/vortex.sock}}" \
        --vault "${VORK_VAULT:-${KLIB_VAULT:-redis}}" \
        "$@"
    fi
    ;;
  *)
    exec "$cmd" "$@"
    ;;
esac

#!/bin/sh
# Container entrypoint: supplies network/path defaults and wires optional
# sealed VORCFG01 (.x) configuration files mounted at /etc/klibd.
set -eu

if [ "$#" -eq 0 ]; then
  set -- klibd
fi

cmd="$1"
shift

case "$cmd" in
  klibd)
    if [ -f /etc/klibd/acl.x ]; then
      exec klibd \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --data-dir "${KLIB_DATA_DIR:-/var/lib/klibd}" \
        --save-interval "${KLIB_SAVE_INTERVAL:-15}" \
        --acl-file /etc/klibd/acl.x \
        "$@"
    elif [ -f /etc/klibd/acl.txt ]; then
      exec klibd \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --data-dir "${KLIB_DATA_DIR:-/var/lib/klibd}" \
        --save-interval "${KLIB_SAVE_INTERVAL:-15}" \
        --acl-file /etc/klibd/acl.txt \
        "$@"
    else
      exec klibd \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --data-dir "${KLIB_DATA_DIR:-/var/lib/klibd}" \
        --save-interval "${KLIB_SAVE_INTERVAL:-15}" \
        "$@"
    fi
    ;;
  klib-http)
    if [ -f /etc/klibd/http.token.x ]; then
      exec klib-http \
        --host "${KLIB_HTTP_HOST:-0.0.0.0}" \
        --port "${KLIB_HTTP_PORT:-8085}" \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --token-file /etc/klibd/http.token.x \
        "$@"
    elif [ -f /etc/klibd/http.token ]; then
      exec klib-http \
        --host "${KLIB_HTTP_HOST:-0.0.0.0}" \
        --port "${KLIB_HTTP_PORT:-8085}" \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --token-file /etc/klibd/http.token \
        "$@"
    else
      exec klib-http \
        --host "${KLIB_HTTP_HOST:-0.0.0.0}" \
        --port "${KLIB_HTTP_PORT:-8085}" \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        "$@"
    fi
    ;;
  klib-redis)
    if [ -f /etc/klibd/redis.token.x ]; then
      exec klib-redis \
        --host "${KLIB_REDIS_HOST:-0.0.0.0}" \
        --port "${KLIB_REDIS_PORT:-6379}" \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --vault "${KLIB_VAULT:-redis}" \
        --token-file /etc/klibd/redis.token.x \
        "$@"
    elif [ -f /etc/klibd/redis.token ]; then
      exec klib-redis \
        --host "${KLIB_REDIS_HOST:-0.0.0.0}" \
        --port "${KLIB_REDIS_PORT:-6379}" \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --vault "${KLIB_VAULT:-redis}" \
        --token-file /etc/klibd/redis.token \
        "$@"
    else
      exec klib-redis \
        --host "${KLIB_REDIS_HOST:-0.0.0.0}" \
        --port "${KLIB_REDIS_PORT:-6379}" \
        --socket "${KLIB_SOCKET:-/run/klibd/vortex.sock}" \
        --vault "${KLIB_VAULT:-redis}" \
        "$@"
    fi
    ;;
  *)
    exec "$cmd" "$@"
    ;;
esac

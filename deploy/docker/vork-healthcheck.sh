#!/bin/sh
# Native Docker healthcheck against vork-http /v1/health (authenticated).
set -eu

url="${VORK_HEALTHCHECK_URL:-${KLIB_HEALTHCHECK_URL:-http://127.0.0.1:${VORK_HTTP_PORT:-${KLIB_HTTP_PORT:-8085}}/v1/health}}"
token="${VORK_HTTP_TOKEN:-${KLIB_HTTP_TOKEN:-}}"

read_token_file() {
  file="$1"
  if [ "${file##*.}" = "x" ]; then
    content="$(vork-cli config show "$file" 2>/dev/null || true)"
  else
    content="$(cat "$file" 2>/dev/null || true)"
  fi

  while IFS= read -r line || [ -n "$line" ]; do
    line="$(printf '%s' "$line" | tr -d '[:space:]')"
    case "$line" in
      ''|'#'*) continue ;;
      VORK_HTTP_TOKEN=*) token="${line#VORK_HTTP_TOKEN=}" ;;
      KLIB_HTTP_TOKEN=*) token="${line#KLIB_HTTP_TOKEN=}" ;;
      *) token="$line" ;;
    esac
    [ -n "$token" ] && break
  done <<EOF
$content
EOF
}

if [ -z "$token" ]; then
  for candidate in /etc/vorkd/http.token /etc/vorkd/http.token.x; do
    [ -f "$candidate" ] || continue
    read_token_file "$candidate"
    [ -n "$token" ] && break
  done
fi

if [ -z "$token" ]; then
  echo "vork healthcheck: no HTTP token available" >&2
  exit 1
fi

exec curl -fsS --max-time 4 \
  -H "Authorization: Bearer $token" \
  "$url" >/dev/null

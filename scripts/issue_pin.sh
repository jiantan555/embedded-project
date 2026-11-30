#!/usr/bin/env sh
set -eu

# Issue a new PIN. The board generates it and sends it to Telegram.
# Usage: ADMIN_TOKEN=... ./scripts/issue_pin.sh [ttl_min]
#        BASE_URL=https://box.example.com ADMIN_TOKEN=... ./scripts/issue_pin.sh 60

: "${ADMIN_TOKEN:?set ADMIN_TOKEN}"
BASE_URL="${BASE_URL:-http://localhost:8012}"
TTL="${1:-}"

if [ -n "$TTL" ]; then
  BODY="{\"ttl_min\": ${TTL}}"
else
  BODY="{}"
fi

curl -fsS -X POST "${BASE_URL}/api/v1/admin/issue-pin" \
  -H "Authorization: Bearer ${ADMIN_TOKEN}" \
  -H "Content-Type: application/json" \
  -d "${BODY}"
echo

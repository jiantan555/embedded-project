#!/usr/bin/env sh
set -eu

# Revoke the current PIN immediately.
# Usage: ADMIN_TOKEN=... ./scripts/revoke_pin.sh

: "${ADMIN_TOKEN:?set ADMIN_TOKEN}"
BASE_URL="${BASE_URL:-http://localhost:8012}"

curl -fsS -X POST "${BASE_URL}/api/v1/admin/revoke-pin" \
  -H "Authorization: Bearer ${ADMIN_TOKEN}" \
  -H "Content-Type: application/json" \
  -d '{}'
echo

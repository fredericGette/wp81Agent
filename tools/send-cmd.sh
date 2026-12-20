#!/bin/bash
# Queues a command for a phone: tools/send-cmd.sh <phone-id> '<json>'
#   tools/send-cmd.sh lumia-34 '{"cmd":"stop","at":"2026-12-12T09:00"}'
: "${BUCKET:?set the BUCKET environment variable to the name of the GCS bucket of the fleet}"
[ $# -eq 2 ] || { sed -n '2,3p' "$0"; exit 1; }
printf '%s' "$2" | gsutil -q -h "Content-Type:application/json" cp - "gs://$BUCKET/commands/$1.json"

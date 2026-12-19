#!/bin/bash
# Waits until the pending command of a phone has been taken (max 3 min), then shows its report: tools/wait-cmd.sh <phone-id>
BUCKET="${BUCKET:-gettefr.firebasestorage.app}"
for i in $(seq 1 36); do
  gsutil -q stat "gs://$BUCKET/commands/$1.json" 2>/dev/null || break
  sleep 5
done
sleep 3
gsutil cat "gs://$BUCKET/devices/$1.json" 2>/dev/null; echo

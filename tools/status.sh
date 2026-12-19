#!/bin/bash
# Shows the device report of a phone and its pending command: tools/status.sh <phone-id>
BUCKET="${BUCKET:-gettefr.firebasestorage.app}"
echo "device:  $(gsutil cat gs://$BUCKET/devices/$1.json 2>/dev/null)"
echo "command: $(gsutil cat gs://$BUCKET/commands/$1.json 2>/dev/null || echo none)"

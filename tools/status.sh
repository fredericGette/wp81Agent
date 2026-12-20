#!/bin/bash
# Shows the device report of a phone and its pending command: tools/status.sh <phone-id>
: "${BUCKET:?set the BUCKET environment variable to the name of the GCS bucket of the fleet}"
echo "device:  $(gsutil cat gs://$BUCKET/devices/$1.json 2>/dev/null)"
echo "command: $(gsutil cat gs://$BUCKET/commands/$1.json 2>/dev/null || echo none)"

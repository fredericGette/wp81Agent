#!/bin/bash
# Phase 0 check: launches an app, then logs its execution state every 250 ms for N seconds while someone at the phone
# (1) switches away without closing (Start button), then comes back, (2) closes it in the task switcher (long press Back, X).
# Usage: tools/appstate-test.sh [aumid] [seconds]
cd "$(dirname "$0")/.."
. tools/phone.sh
A=${1:-4eaac987-b40b-4fde-a9d3-b415812ccd74_fkkem3zpb3x42!App}
ph "$AGENT probe launch $A & $AGENT probe appstate $A ${2:-120}"

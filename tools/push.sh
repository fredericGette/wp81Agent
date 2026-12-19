#!/bin/bash
# Copies the built wp81Agent.exe to the test phone (stops the service first if it is installed).
cd "$(dirname "$0")/.."
. tools/phone.sh
ph 'sc stop wp81Agent >NUL 2>&1 & mkdir C:\Data\wp81Agent >NUL 2>&1'
# (up to 12 s: the camera finishes its file)
for i in $(seq 1 15); do ph 'sc query wp81Agent' | grep -q 'STOPPED\|1060' && break; sleep 1; done
$SCP wp81Agent/build/wp81Agent.exe "user@$PHONE:C:/Data/wp81Agent/wp81Agent.exe" 2>&1 | quiet
echo "pushed to $PHONE"

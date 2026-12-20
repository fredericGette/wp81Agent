#!/bin/bash
# Adds a phone to the fleet: tools/add-phone.sh <phone-ip> <phone-id> <path to key.json>
#   tools/add-phone.sh 192.168.1.36 lumia-36 ../key.json
# Copies wp81Agent, its tools and the key, installs the wp81Beacon app and the service, then waits for the first report.
# It can be run again with the same id, to repair a phone or to update it to the current builds.
# The phone needs: wp81Sshd with the SSH key of this PC, and TH.exe. The PC needs: gsutil, python and the builds listed below.
set -uo pipefail

[ $# -eq 3 ] || { sed -n '2,6p' "$0"; exit 1; }
PHONE="$1"; ID="$2"; KEY="$3"
: "${BUCKET:?set the BUCKET environment variable to the name of the GCS bucket of the fleet}"
case "$KEY" in [A-Za-z]:*) KEY="$(cygpath -u "$KEY")";; esac
die() { echo "ERROR: $*" >&2; exit 1; }
[[ "$PHONE" =~ ^[0-9]{1,3}(\.[0-9]{1,3}){3}$ ]] || die "\"$PHONE\" is not an IP address"
[[ "$ID" =~ ^[A-Za-z0-9_-]+$ ]] || die "the id must match [A-Za-z0-9_-]+"
[[ "$BUCKET" =~ ^[a-z0-9._-]+$ ]] || die "BUCKET \"$BUCKET\" is not a bucket name (without gs://)"
[ -f "$KEY" ] || die "no such file: $KEY"
KEY="$(realpath "$KEY")"
python -I -c 'import json,sys
k = json.load(open(sys.argv[1], encoding="utf-8"))
sys.exit(not (k.get("type") == "service_account" and k.get("client_email") and k.get("private_key")))' "$(cygpath -m "$KEY")" 2>/dev/null \
  || die "$KEY is not a service account key"

cd "$(dirname "$0")/.." || exit 1
. tools/phone.sh
# A new phone isn't in known_hosts yet. (A changed host key is still refused.)
SSH="$SSH -o StrictHostKeyChecking=accept-new"
SCP="$SCP -o StrictHostKeyChecking=accept-new"

AGENT_EXE=wp81Agent/build/wp81Agent.exe
BEACON_APPX=wp81Beacon/wp81Beacon/build/wp81Beacon_1.0.0.0_ARM.appx
TOOLS=(
  ../wp81powertool/wp81powertool/build/wp81powertool.exe   # clock
  wp81CamAgent/build/wp81CamAgent.exe                      # camera
  ../wp81daylimit/wp81daylimit/build/wp81daylimit.exe      # limit
  ../wp81Equities/wp81Equities/build/wp81Equities.exe      # market
)
DRIVER=../wp81RawCamDump/driver/rawcam/build/wp81rawcam.sys   # raw camera, used by wp81CamAgent. Signed after each build
for f in "$AGENT_EXE" "$BEACON_APPX" "$DRIVER" "${TOOLS[@]}"; do [ -f "$f" ] || die "not built: $f"; done

# Runs a command on the phone: stdout + stderr without CR, and the exit code of the command.
run() { local out rc; out=$($SSH "user@$PHONE" "$1" 2>&1 </dev/null); rc=$?; printf '%s\n' "$out" | tr -d '\r' | quiet; return $rc; }
# copy <local file> <remote path>
copy() {
  local out
  out=$(cd "$(dirname "$1")" && $SCP "./$(basename "$1")" "user@$PHONE:$2" 2>&1) || die "copy of $1 failed: $(echo "$out" | quiet)"
}
service_state() { run 'sc query wp81Agent' | sed -n 's/.*STATE *: *[0-9]* *\([A-Z_]*\).*/\1/p'; }
# gsutil sometimes hangs: 45 s at most, 3 attempts. Returns 124 (or 137) if every attempt hung.
gs() {
  local i rc
  for i in 1 2 3; do
    timeout -k 5 45 gsutil "$@" </dev/null; rc=$?
    [ $rc -eq 124 ] || [ $rc -eq 137 ] || return $rc
    echo "    gsutil doesn't answer (attempt $i of 3)" >&2
  done
  return $rc
}
report() { gs cat "gs://$BUCKET/devices/$ID.json" 2>/dev/null; }
# Names in a folder of the bucket. Fails if it can't be read (an empty folder is not an error).
names() {
  local out rc
  out=$(gs ls "gs://$BUCKET/$1/" 2>&1); rc=$?
  if [ $rc -ne 0 ] && ! grep -q 'matched no objects' <<<"$out"; then echo "$out" >&2; return 1; fi
  printf '%s\n' "$out" | tr -d '\r'
}

echo "1/6 Checking $PHONE and the id $ID"
out=$(run 'cmd /c exit 0') || die "no SSH access to user@$PHONE: $out"
run 'cmd /c if not exist C:\Windows\System32\TH.exe exit 1' >/dev/null || die "TH.exe is missing on the phone (needed to install apps)"
current=$(run 'reg query HKLM\SYSTEM\CurrentControlSet\Services\wp81Agent\Parameters /v Id' | sed -n 's/^ *Id *REG_SZ *//p')
if [ -n "$current" ] && [ "$current" != "$ID" ]; then
  die "this phone is already in the fleet as \"$current\""
fi
if [ -z "$current" ]; then
  devices=$(names devices) || die "can't list the phones of the fleet"
  if grep -q "/devices/$ID\.json$" <<<"$devices"; then
    die "the id $ID is already used: $(report)
If that phone is gone: gsutil rm gs://$BUCKET/devices/$ID.json"
  fi
  commands=$(names commands) || die "can't list the pending commands"
  if grep -q "/commands/$ID\.json$" <<<"$commands"; then
    die "a command already waits for $ID, the phone would run it at once. To drop it: gsutil rm gs://$BUCKET/commands/$ID.json"
  fi
else
  echo "    already set up as $ID: updating it"
fi
before=$(report)

echo "2/6 Stopping the service (if it is installed)"
state=$(service_state)
if [ -n "$state" ] && [ "$state" != STOPPED ]; then
  run 'sc stop wp81Agent' >/dev/null
  for i in $(seq 1 20); do state=$(service_state); [ "$state" = STOPPED ] && break; sleep 1; done
  [ "$state" = STOPPED ] || die "the service doesn't stop (state: ${state:-unknown})"
fi

echo "3/6 Copying the agent, its tools and the key"
for d in 'C:\Data\wp81Agent' 'C:\Data\wp81Agent\bin' 'C:\Data\wp81Agent\download'; do
  run "cmd /c if not exist $d mkdir $d" || die "can't create $d"
done
copy "$AGENT_EXE" C:/Data/wp81Agent/wp81Agent.exe
for f in "${TOOLS[@]}"; do copy "$f" "C:/Data/wp81Agent/bin/$(basename "$f")"; done
copy "$KEY" C:/Data/wp81Agent/key.json
# The raw camera driver: started on demand by wp81CamAgent, never at boot. (An existing service keeps the file it has.)
if [ -z "$(run 'sc query wp81rawcam' | grep STATE)" ]; then
  copy "$DRIVER" C:/Data/wp81Agent/bin/wp81rawcam.sys
  out=$(run 'sc create wp81rawcam type= kernel start= demand binPath= C:\Data\wp81Agent\bin\wp81rawcam.sys') || die "the camera driver can't be installed. The service is not started. $out"
fi
run 'sc start wp81rawcam' >/dev/null
[ -n "$(run 'sc query wp81rawcam' | grep RUNNING)" ] || echo "    WARNING: the camera driver doesn't start (test-signing mode off?): the camera command won't work" >&2

echo "4/6 Installing the wp81Beacon app"
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
# (repacked with a higher version each time, otherwise TH.exe refuses to update it)
prepared=$(python -I tools/appx-prepare.py "$BEACON_APPX" "$(cygpath -m "$tmp")/beacon.appx") || die "appx-prepare.py failed"
remote="wp81Beacon_$(date +%s).appx"
copy "$tmp/beacon.appx" "C:/Data/wp81Agent/download/$remote"
out=$(run "C:\\Windows\\System32\\TH.exe C:\\Data\\wp81Agent\\download\\$remote -di"); rc=$?
run "del C:\\Data\\wp81Agent\\download\\$remote" >/dev/null
[ $rc -eq 0 ] || die "TH.exe failed ($rc). The service is not started. $out"

echo "5/6 Installing and starting the service"
out=$(run "reg add HKLM\\SYSTEM\\CurrentControlSet\\Services\\wp81Agent\\Parameters /v Id /t REG_SZ /d $ID /f") || die "reg add failed: $out"
out=$(run "reg add HKLM\\SYSTEM\\CurrentControlSet\\Services\\wp81Agent\\Parameters /v Bucket /t REG_SZ /d $BUCKET /f") || die "reg add failed: $out"
if [ -z "$state" ]; then
  out=$(run "$AGENT install") || die "service installation failed: $out"
fi
out=$(run 'sc start wp81Agent') || die "the service doesn't start: $out"

echo "6/6 Waiting for the first report (up to 3 min)"
for i in $(seq 1 18); do
  sleep 10
  now=$(report)
  if [ -n "$now" ] && [ "$now" != "$before" ]; then
    echo "OK: $ID is in the fleet"
    echo "$now"
    exit 0
  fi
done
echo "End of the agent log:" >&2
run "$LOGCMD" | tail -15 >&2
die "the service runs, but $ID has not reported yet"

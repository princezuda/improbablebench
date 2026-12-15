#!/bin/sh
# Boot Infinity 95 with the https / WININET / browser self test enabled.
#
#   apps/webtest/run_webtest.sh [seconds] [shot.py options...]
#
# Builds the normal image (make image), then build/webtest.img with
# C:\INFINITY\WEBTEST.CFG and the test root certificate installed as
# C:\INFINITY\SYSTEM\CERTS\TESTROOT.CER, starts webtest_server.py on the host
# (the guest reaches it as 10.0.2.2, ports BASE..BASE+5) and boots. Without
# shot.py options the serial log goes to build/webtest.log; with them the run
# goes through tools/shot.py and the screenshots land at $SHOT (default
# build/webtest_shot_<t>.png).
#   EXTERNAL=https://example.com/   also try the real internet
#   BROWSE=url                      start WEB.EXE on url after the tests
set -e
cd "$(dirname "$0")/../.."
SECS=${1:-120}
[ $# -gt 0 ] && shift
BASE=${WEBTEST_PORT:-9440}
CERTS=${CERTS:-build/webtest_certs}
make -s image >/dev/null
python3 apps/webtest/webtest_server.py "$CERTS" --certs-only
rm -rf build/webtest_root
cp -r build/root build/webtest_root
mkdir -p build/webtest_root/INFINITY/SYSTEM/CERTS
cp "$CERTS/root.der" build/webtest_root/INFINITY/SYSTEM/CERTS/TESTROOT.CER
cat > build/webtest_root/INFINITY/WEBTEST.CFG <<EOF
host=10.0.2.2
base=$BASE
external=${EXTERNAL:-}
browse=${BROWSE:-}
EOF
[ -n "$EXTRA_FILES" ] && cp -r $EXTRA_FILES build/webtest_root/INFINITY/SYSTEM/ 2>/dev/null || true
python3 tools/mkimage.py --out build/webtest.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root build/webtest_root --droot rootfs_d --size-mb 512 >/dev/null
python3 apps/webtest/webtest_server.py "$CERTS" "$BASE" >build/webtest_server.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
sleep 1
if [ $# -gt 0 ]; then
    IMG=build/webtest.img python3 tools/shot.py --seconds "$SECS" --out "${SHOT:-build/webtest_shot}" "$@"
    LOG=${SHOT:-build/webtest_shot}.log
else
    LOG=build/webtest.log
    rm -f "$LOG"
    IMG=build/webtest.img SERIAL=file:$LOG timeout "$SECS" tools/run.sh -display none || true
fi
grep -E 'webtest|wininet|infweb|FAULT' "$LOG" || true

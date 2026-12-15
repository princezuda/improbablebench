#!/bin/sh
# Boot Infinity 95 with the game-technique DOS tests (DOSGAMES.CFG) and check
# what they produced from the host: every frame they saved against the
# reference renderer, the recorded sound against the marks they logged, and
# their own verdicts (apps/dostest/gamecheck.py).
#
#   apps/dostest/run_dosgames.sh [max seconds] [config]
#
# Serial log build/dosgames.log, audio build/dosgames.wav, frames and the DOS
# logs in build/dosgames/. TRACE=1 logs the DOS machines' calls (DOSTRACE.ON). QEMU is stopped a few seconds after DOSTEST.EXE
# reports "finished" (the disk cache flushes every second).
set -e
cd "$(dirname "$0")/../.."
SECS=${1:-400}
CFG=${2:-rootfs/INFINITY/DOSTEST/DOSGAMES.CFG}
python3 rootfs/INFINITY/DOSTEST/SRC/build.py >/dev/null
make -s image >/dev/null
rm -rf build/dosgames_root build/dosgames
cp -r build/root build/dosgames_root
cp "$CFG" build/dosgames_root/INFINITY/DOSTEST.CFG
[ -n "$TRACE" ] && : > build/dosgames_root/INFINITY/DOSTRACE.ON
python3 tools/mkimage.py --out build/dosgames.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root build/dosgames_root --droot rootfs_d --size-mb 512 >/dev/null
rm -f build/dosgames.log build/dosgames.wav
IMG=build/dosgames.img SERIAL=file:build/dosgames.log AUDIODEV=wav,path=build/dosgames.wav \
    timeout "$SECS" tools/run.sh -display none &
QPID=$!
n=0
while [ $n -lt "$SECS" ]; do
    sleep 1
    n=$((n + 1))
    if grep -a -q 'dostest: finished' build/dosgames.log 2>/dev/null; then
        sleep 4
        break
    fi
    kill -0 $QPID 2>/dev/null || break
done
kill $QPID 2>/dev/null || true
wait $QPID 2>/dev/null || true
mkdir -p build/dosgames
for f in DOS.LOG FAULT.LOG APP.LOG; do
    python3 tools/fatls.py build/dosgames.img get "INFINITY\\LOGS\\$f" "build/dosgames/$f" 2>/dev/null || true
done
for f in $(python3 tools/fatls.py build/dosgames.img ls 'INFINITY\LOGS' 2>/dev/null | awk '{print $NF}' | grep '\.BMP$' | sort -u); do
    python3 tools/fatls.py build/dosgames.img get "INFINITY\\LOGS\\$f" "build/dosgames/$f" 2>/dev/null || true
done
python3 apps/dostest/gamecheck.py build/dosgames.log build/dosgames.wav build/dosgames

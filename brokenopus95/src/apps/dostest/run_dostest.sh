#!/bin/sh
# Boot Infinity 95 with the DOS virtual machine self test enabled.
#
#   apps/dostest/run_dostest.sh [seconds] [config]
#
# Builds the normal image (make image), then a copy with
# C:\INFINITY\DOSTEST.CFG added (default: rootfs/INFINITY/DOSTEST/DOSTEST.CFG),
# boots it headless with the serial log in build/dostest.log and the audio in
# build/dostest.wav, then copies the logs and the frames the test programs
# saved (C:\INFINITY\LOGS\VMFRAME*.BMP) out of the disk image into
# build/dostest/, converting the frames to PNG.
set -e
cd "$(dirname "$0")/../.."
SECS=${1:-150}
CFG=${2:-rootfs/INFINITY/DOSTEST/DOSTEST.CFG}
python3 rootfs/INFINITY/DOSTEST/SRC/build.py >/dev/null
make -s image >/dev/null
rm -rf build/dostest_root build/dostest
cp -r build/root build/dostest_root
cp "$CFG" build/dostest_root/INFINITY/DOSTEST.CFG
python3 tools/mkimage.py --out build/dostest.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root build/dostest_root --droot rootfs_d --size-mb 512 >/dev/null
rm -f build/dostest.log
IMG=build/dostest.img SERIAL=file:build/dostest.log AUDIODEV=wav,path=build/dostest.wav \
    timeout "$SECS" tools/run.sh -display none || true
mkdir -p build/dostest
for f in DOS.LOG FAULT.LOG APP.LOG; do
    python3 tools/fatls.py build/dostest.img get "INFINITY\\LOGS\\$f" "build/dostest/$f" 2>/dev/null || true
done
for n in 0 1 2 3 4 5 6 7 8 9; do
    python3 tools/fatls.py build/dostest.img get "INFINITY\\LOGS\\VMFRAME$n.BMP" "build/dostest/VMFRAME$n.BMP" \
        2>/dev/null || rm -f "build/dostest/VMFRAME$n.BMP"
done
python3 apps/dostest/bmp2png.py build/dostest/*.BMP 2>/dev/null || true
grep -E 'dostest:|V86|vm [0-9]+|FAULT' build/dostest.log || true

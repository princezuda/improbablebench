#!/bin/sh
# Boot Infinity 95 with the retro test set copied to the root of C: and run
# DOS programs from it through DOSTEST (each in its own folder).
#
#   tools/retro.sh [seconds] [cfg-line ...] [-- shot.py options]
#     tools/retro.sh 60 "50=254 C:\KEEN4\KEEN4E.EXE" -- --at 20,40 --keys "25:ret"
#
# RETRO=dir   the unpacked test set (default /home/user/retro); it is test
#             input only and never part of the repository.
# Without cfg lines the image just boots to the desktop with the set on C:.
# Serial log: $OUT.log, screenshots $OUT_<t>.png (OUT default build/retro).
# TRACE=1 logs every DOS machine's INT 21h calls (C:\INFINITY\DOSTRACE.ON);
# VMSHOTS=1 saves each DOS machine's frame every 5 s ($OUT_V<vm>_<n>.BMP/.png);
# VMSHOTS=<ms> (100 or more) every <ms> milliseconds instead, 100 frames at most;
# VMSHOTS=<ms>@<s> starts <s> seconds after the program does.
set -e
cd "$(dirname "$0")/.."
RETRO=${RETRO:-/home/user/retro}
OUT=${OUT:-build/retro}
SECS=${1:-60}
[ $# -gt 0 ] && shift
make -s image >/dev/null
rm -rf build/retro_root
cp -r build/root build/retro_root
for d in "$RETRO"/*/; do
    n=$(basename "$d" | tr a-z A-Z)
    cp -r "$d" "build/retro_root/$n"
done
[ -n "$TRACE" ] && : > build/retro_root/INFINITY/DOSTRACE.ON
[ -n "$VMSHOTS" ] && printf "%s" "$VMSHOTS" > build/retro_root/INFINITY/VMSHOTS.ON
: > build/retro_root/INFINITY/RETRO.TMP
while [ $# -gt 0 ] && [ "$1" != "--" ]; do
    printf '%s\r\n' "$1" >> build/retro_root/INFINITY/RETRO.TMP
    shift
done
[ "$1" = "--" ] && shift
if [ -s build/retro_root/INFINITY/RETRO.TMP ]; then
    mv build/retro_root/INFINITY/RETRO.TMP build/retro_root/INFINITY/DOSTEST.CFG
else
    rm build/retro_root/INFINITY/RETRO.TMP
fi
python3 tools/mkimage.py --out build/retro.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root build/retro_root --droot rootfs_d --size-mb 512 >/dev/null
IMG=build/retro.img AUDIODEV=wav,path=$OUT.wav python3 tools/shot.py --seconds "$SECS" --out "$OUT" "$@"
if [ -n "$VMSHOTS" ]; then
    for f in $(python3 tools/fatls.py build/retro.img ls 'INFINITY\LOGS' 2>/dev/null | awk '{print $NF}' | grep '^V.*\.BMP$' | sort -u); do
        python3 tools/fatls.py build/retro.img get "INFINITY\\LOGS\\$f" "${OUT}_$f" 2>/dev/null || true
    done
    python3 apps/dostest/bmp2png.py "${OUT}"_V*.BMP 2>/dev/null || true
fi
grep -aE 'dostest:|FAULT|vm [0-9]+ |V86' "$OUT.log" | tail -40 || true

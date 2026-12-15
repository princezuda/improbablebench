#!/bin/sh
# MSCDEX test: boot with the MSCDEX test ISO in the ATAPI drive and an audio
# disc (data track + two tone tracks) mounted as a virtual drive, then run
# CDROM.COM in a DOS machine. Serial log: build/mscdex.log.
#   apps/dostest/run_mscdex.sh [seconds]
set -e
cd "$(dirname "$0")/../.."
SECS=${1:-90}
OUT=build/mscdex
python3 rootfs/INFINITY/DOSTEST/SRC/build.py >/dev/null
make -s image >/dev/null
rm -rf $OUT build/mscdex_root
mkdir -p $OUT/tree $OUT/adata
printf 'MSCDEX test disc\r\n' > $OUT/tree/README.TXT
printf 'second file\r\n' > $OUT/tree/OTHER.TXT
python3 tools/mkiso.py iso $OUT/tree $OUT/data.iso --label MSCDEXTEST >/dev/null
printf 'audio disc data track\r\n' > $OUT/adata/README.TXT
cp -r build/root build/mscdex_root
mkdir -p build/mscdex_root/INFINITY/DOSTEST/CD
python3 tools/mkiso.py cue build/mscdex_root/INFINITY/DOSTEST/CD/AUDIO.CUE --data-dir $OUT/adata \
    --tone 500:5 --tone 750:3 >/dev/null
cat > build/mscdex_root/INFINITY/DOSTEST.CFG <<CFG
S C:\\INFINITY\\COMMAND\\ISOMOUNT.EXE C:\\INFINITY\\DOSTEST\\CD\\AUDIO.CUE
40 CDROM.COM
CFG
python3 tools/mkimage.py --out build/mscdex.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root build/mscdex_root --droot rootfs_d --size-mb 512 >/dev/null
rm -f build/mscdex.log
IMG=build/mscdex.img CDROM=$OUT/data.iso SERIAL=file:build/mscdex.log AUDIODEV=wav,path=$OUT/audio.wav \
    timeout "$SECS" tools/run.sh -display none || true
grep -aE 'dostest:|cdrom:|FAULT|isomount|ISOMOUNT' build/mscdex.log || true

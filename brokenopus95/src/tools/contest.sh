#!/bin/sh
# Console / ∞ Prompt boot test. Builds the normal image, then a copy of it
# with C:\INFINITY\CONTEST.CFG and the scripts from apps/prompt/tests, boots
# that copy headless and prints what the consoles wrote (the "conN|" lines
# of the APP log) plus the contest markers.
#   tools/contest.sh            run and show the console output
#   KEEP_LOG=1 tools/contest.sh the whole serial log stays in build/contest.log
cd "$(dirname "$0")/.."
make image >/dev/null || { echo "build failed"; exit 1; }
R=build/root_contest
rm -rf "$R"
cp -r build/root "$R"
mkdir -p "$R/TESTS"
cp apps/prompt/tests/* "$R/TESTS/"
{
    printf '; console boot test (tools/contest.sh): each line runs as PROMPT.EXE /C <line>\r\n'
    printf '!timeout %s\r\n' "${TEST_TIMEOUT:-90}"
    printf 'C:\\TESTS\\CONTEST.BAT\r\n'
    printf 'C:\\TESTS\\BREAK.BAT\r\n'
    printf 'C:\\INFINITY\\PROMPT.EXE < C:\\TESTS\\TYPED.TXT\r\n'
    printf '!poweroff\r\n'
} > "$R/INFINITY/CONTEST.CFG"
python3 tools/mkimage.py --out build/contest.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root "$R" --droot rootfs_d --size-mb 512 >/dev/null || exit 1
rm -f build/contest.log
IMG=build/contest.img SERIAL=file:build/contest.log timeout "${QEMU_TIMEOUT:-150}" tools/run.sh -display none \
    >/dev/null 2>&1
tr -d '\r' < build/contest.log | grep -a -E "con[0-9]+\||contest:|control event|FAULT|exception" \
    | sed -E 's/^\[ *[0-9.]+\] //'

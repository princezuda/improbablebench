#!/bin/sh
# Game controller test with outside input, driven over QMP (tools/shot.py).
#
#   apps/joytest/run_joytest.sh keys [seconds]    keypad 4 / 2 / 0 typed on QEMU's PS/2 keyboard
#   apps/joytest/run_joytest.sh virtio [seconds]  a virtio-tablet-pci taken as a joystick
#                                                 (TabletAsJoystick = 1) and moved over QMP
#
# The plain run (tools/testall.sh JOYTEST) types the keys through the kernel's
# own keyboard path; these two feed the same code from (virtual) hardware.
# The log is build/joytest_<mode>.log; the verdict is its "JOYTEST: done" line.
set -e
cd "$(dirname "$0")/../.."
MODE=${1:-keys}
SECS=${2:-60}
make -s image TESTCFG="JOYTEST.CFG=$MODE" >/dev/null
# one round of input every second from t=4 until 10 s before the end
EV=$(python3 - "$MODE" "$SECS" <<'PY'
import sys
mode, secs = sys.argv[1], int(sys.argv[2])
moves, clicks, keys = [], [], []
for t in range(4, secs - 10):
    moves += ["%d:0,0" % t, "%d.3:1023,384" % t, "%d.6:512,0" % t]
    clicks += ["%d.8:512,384" % t]
    keys += ["%d:kp_4" % t, "%d.3:kp_2" % t, "%d.6:kp_0" % t]
if mode == "virtio":
    print('--move "%s" --click "%s"' % (";".join(moves), ";".join(clicks)))
else:
    print('--keys "%s"' % ";".join(keys))
PY
)
if [ "$MODE" = virtio ]; then
    eval python3 tools/shot.py --seconds "$SECS" --out build/joytest_virtio $EV -device virtio-tablet-pci,id=joy0 \
        >/dev/null 2>&1 || true
else
    eval python3 tools/shot.py --seconds "$SECS" --out build/joytest_keys $EV >/dev/null 2>&1 || true
fi
grep -a 'JOYTEST: \(FAIL\|done\|virtio\|PS/2\|the virtio\)\|virtio-input' "build/joytest_$MODE.log" || true

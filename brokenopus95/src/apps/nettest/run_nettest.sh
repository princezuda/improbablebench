#!/bin/sh
# Boot Infinity 95 with the network self test enabled and print its results.
#
#   apps/nettest/run_nettest.sh [ne2k_pci|rtl8139|e1000] [seconds]
#
# Builds the normal image first (make image), then a copy of it with
# C:\INFINITY\NETTEST.CFG added (build/nettest.img), starts a throwaway HTTP
# server on the host's loopback (QEMU user networking shows it to the guest
# as 10.0.2.2) and boots. The serial log goes to build/nettest-<nic>.log.
set -e
cd "$(dirname "$0")/../.."
NIC=${1:-ne2k_pci}
SECS=${2:-90}
PORT=${HTTP_PORT:-8000}
make -s image >/dev/null
rm -rf build/nettest_root
cp -r build/root build/nettest_root
cat > build/nettest_root/INFINITY/NETTEST.CFG <<EOF
ping_host=10.0.2.2
dns_name=${DNS_NAME:-example.com}
bad_name=no-such-host.invalid
http_host=10.0.2.2
http_port=$PORT
http_path=/
EOF
python3 tools/mkimage.py --out build/nettest.img --mbr build/boot/mbr.bin --vbr build/boot/vbr.bin \
    --stage2 build/boot/stage2.bin --root build/nettest_root --droot rootfs_d --size-mb 512 >/dev/null
python3 apps/nettest/httpd.py "$PORT" >/dev/null 2>&1 &
HTTPD=$!
trap 'kill $HTTPD 2>/dev/null' EXIT
LOG=build/nettest-$NIC.log
rm -f "$LOG"
IMG=build/nettest.img NIC=$NIC SERIAL=file:$LOG timeout "$SECS" tools/run.sh -display none || true
grep -E 'NET |ne2k|rtl8139|e1000|nettest|PING.EXE\]|FAULT' "$LOG" || true

"""Generate an empty Infinity 95 data disk. Never modify existing files."""
import os
import sys

if len(sys.argv) != 2:
    raise SystemExit("usage: python3 tools/volume.py NEW-IMAGE")
# Distinct volume identity for hot-swap detection. The remaining bytes are
# zero, in particular there is no partition table or BIOS boot signature.
stamp = (b"Infinity95 dedicated ATA data v1" + os.urandom(16)).ljust(512, b"\x00")
assert stamp[32:48] != bytes(16)
with open(sys.argv[1], "xb") as f:
    f.write(stamp)
    f.seek(32767 * 512)
    f.write(stamp)

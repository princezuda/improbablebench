#!/bin/sh
# Boot Infinity 95 in QEMU with the hardware its drivers support:
# IDE disk, PS/2 keyboard and mouse, standard VGA (VBE + Bochs dispi),
# Sound Blaster 16 + AdLib OPL2, NE2000 PCI network card with user networking.
# Extra arguments are passed to QEMU (e.g. -display none -serial stdio).
# CDROM=path.iso adds an ATAPI CD-ROM drive (secondary master) holding that
# image; CDROM=empty adds the drive with no disc. The QEMU drive id is
# ide1-cd0 (monitor: "eject -f ide1-cd0", "change ide1-cd0 file.iso raw").
# FLOPPY=path.ima puts that disk in drive A: (FLOPPYB=path.ima in drive B:);
# QEMU always has a 1.44 MB drive A:, empty unless FLOPPY is set. The drive
# ids are floppy0 / floppy1 (monitor: "change floppy0 disk2.ima raw",
# "eject -f floppy0"). FLOPPYB=empty adds an empty drive B:.
cd "$(dirname "$0")/.."
IMG=${IMG:-build/infinity95.img}

if [ -n "$FLOPPYB" ]; then
    if [ "$FLOPPYB" = empty ]; then
        set -- -drive if=floppy,index=1 "$@"
    else
        set -- -drive file="$FLOPPYB",format=raw,if=floppy,index=1 "$@"
    fi
fi
if [ -n "$FLOPPY" ]; then
    if [ "$FLOPPY" = empty ]; then
        set -- -drive if=floppy,index=0 "$@"
    else
        set -- -drive file="$FLOPPY",format=raw,if=floppy,index=0 "$@"
    fi
fi

if [ -n "$CDROM" ]; then
    if [ "$CDROM" = empty ]; then
        set -- -drive if=ide,index=2,media=cdrom "$@"
    else
        set -- -drive file="$CDROM",format=raw,if=ide,index=2,media=cdrom "$@"
    fi
fi
exec qemu-system-i386 \
    -m ${MEM:-256} \
    -drive file="$IMG",format=raw,if=ide,index=0 \
    -vga std \
    -audiodev ${AUDIODEV:-none},id=snd0 \
    -device sb16,audiodev=snd0 \
    -device adlib,audiodev=snd0 \
    -netdev user,id=n0 -device ${NIC:-ne2k_pci},netdev=n0 \
    -rtc base=localtime \
    -serial ${SERIAL:-stdio} \
    "$@"

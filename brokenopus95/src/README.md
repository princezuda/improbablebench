# Infinity 95

A from-scratch 32-bit operating system in the style of a mid-90s desktop: it
boots on bare x86 (or QEMU), runs Win32, Win16 and DOS programs unmodified,
and ships its own shell, apps, drivers, network stack and browser. Every
line — boot sector to TLS — is written here; nothing is downloaded, emulated
or borrowed from another OS project.

## Build and run

Needs `gcc` (32-bit capable), `ld`, `nasm`, `python3` and `qemu-system-i386`.

```
make            # kernel, system DLLs, apps, disk image -> build/infinity95.img
make run        # boot it in QEMU (tools/run.sh lists the device set)
```

`tools/run.sh` honours `IMG=`, `SERIAL=`, `AUDIODEV=`, `CDROM=path.iso` and
`FLOPPY=disk.ima` (`FLOPPYB=` for drive B:; QEMU's drive ids are `floppy0` and
`floppy1`, so `change floppy0 disk2.ima raw` in the monitor swaps the disk).
`tools/shot.py` boots headless and takes screenshots while clicking and typing
over QMP; `tools/qmpdrive.py SCRIPT` does the same from a script whose steps
can also wait for a line in the serial log and change or eject the disk in a
floppy or CD drive. `tools/mkfloppy.py` makes FAT12 floppy images (360 KB to
2.88 MB, DOS 4+ or DOS 3.3 boot sectors, unformatted).

## What is in it

| Area | Where | Highlights |
|---|---|---|
| Boot | `boot/` | MBR, FAT32 VBR, stage 2 (A20, E820, VBE, protected mode) |
| Kernel | `kernel/` | higher-half i386, paging, preemptive scheduler, syscalls, crash dumps with deep stack traces, always-on fault and DOS logs |
| File systems | `kernel/fs/` | FAT12/16/32 + long names, floppies that change under the letter (disk identity, open handles fail with ERROR_WRONG_DISK on another disk and work again when theirs is back), ISO 9660 / Joliet / Rock Ridge |
| Drivers | `kernel/drivers/` | ATA/ATAPI (IRQ-driven), PS/2, PCI, BGA/VBE display, SB16 + DMA + OPL, NE2000 / RTL8139 / e1000, virtual CD from .iso/.cue, floppy drives (82077AA/8272A, IRQ 6, DMA 2, cylinder cache, disk-change line, 360 KB-2.88 MB) and virtual floppies from .ima/.img (IMAMOUNT), game controllers (keypad joystick, virtio-input passthrough), Device Manager |
| Network | `kernel/net/`, `win32/ws2_32`, `win32/wininet` | TCP/IP, DHCP, DNS, ping, Winsock 1/2, WININET with its own TLS 1.2/1.3 |
| Win32 | `win32/` | PE loader, KERNEL32, USER32, GDI32, ADVAPI32 (registry), COM/OLE, COMCTL32, COMDLG32, WINMM/MCI and joystick, DirectDraw/DirectSound/DirectInput (keyboard, mouse, joysticks), video codecs |
| Win16 | `kernel/win16`, `apps/win16hst` | NE loader, thunking to the 32-bit subsystem |
| DOS | `kernel/v86/` | V86 machines: DOS 6.22 services, DPMI 0.9 host (16/32-bit clients, DOS extenders), EMS/XMS, INT 13h diskette services (change line, format, AH=08h/15h-18h, INT 1Eh tables), INT 24h critical errors (the program's handler or "Abort, Retry, Fail?"), INT 25h/26h on floppies, VGA/EGA/CGA/Mode X, Sound Blaster, AdLib, PIT/PIC, mouse, game port (201h) and INT 15h AH=84h, MSCDEX 2.23 with CD audio |
| Shell | `apps/infshell` | desktop, taskbar with ∞ Start menu and search, Run, tray, skins and themes |
| Apps | `apps/` | Files (explorer), Jotter, Doodle, QBasic IDE + compiler, ∞ Player, Infinity Web, RegEdit, LogView, Control Panel, DOS prompt |

## Tests

Every self test is opt-in: dropping `C:\INFINITY\<NAME>.CFG` runs it at boot.

```
tools/testall.sh                 # the whole battery, one boot per suite
tools/testall.sh NETTEST UITEST  # just those
```

Suites: SELFTEST, CRTTEST, REGTEST, NETTEST, UITEST, WMTEST, CCTEST, SHTEST,
QBTEST, W16TEST, GAMETEST, SNDTEST, DDTEST, VIDTEST, CDTEST, DOSTEST, DOSGAMES,
MSCDEX, WEBTEST, JOYTEST, FAULTTEST, FLOPPYTEST. Logs land in `build/testall/`; W16TEST, GAMETEST and SNDTEST
also record the audio and check it (`apps/w16test/w16check.py`,
`apps/gametest/gamecheck.py`, `apps/sndtest/sndcheck.py`). `STRESS.EXE` is the
long soak test.
GAMETEST walks the paths a Win32 game of the 3D Pinball kind takes: timer
accuracy (timeGetTime, QueryPerformanceCounter, timeSetEvent 1-10 ms, Sleep(1)),
registry high scores, GetAsyncKeyState and DirectInput, menus, GDI 8 bpp DIB
blits, the 640x480 256-colour desktop (palettes, AnimatePalette, overlapping
palette windows), exclusive DirectDraw with Alt+Tab away and back, and
waveOut / DirectSound / MIDI (short messages, midiStream, the MCI sequencer).
Its timing checks take off what the kernel proves was the host stopping the
whole machine (`SYS_TIMER_STALLS`: late timer ticks that came while the guest
had interrupts on) and hold the rest to the same limits; DOS machines give a
program the timer ticks, block interrupts and retraces a stall took, late but
in order (`kernel/v86/vm.h`, `VM_CATCHUP_MS`).
`GAMETEST.CFG` may list the phases to run. W16TEST ends with KQ7TEST, the
Win16 counterpart (WinG identity palettes and DIBs, huge memory, MMSYSTEM MIDI,
the MCI sequencer and AVI through mciSendString and mciSendCommand), once on the
true-colour desktop and once at 640x480x8.
FAULTTEST launches hostile children (null/wild writes, executing data, stack
overflow, unhandled exceptions, divide by zero, int3, illegal and privileged
instructions, an infinite loop, a window that never pumps, memory, handle,
GDI, window and socket exhaustion, a fork bomb, a system-call fuzzer, garbage
Win32 arguments, executables with corrupted headers) and checks after each that
the kernel answers, a high-priority thread and the message loop stay responsive,
the child's crash report is in the fault log (exception code, registers, stack
trace) and every object it owned is reclaimed; `FAULTTEST.CFG=badpe_N` runs only
the loader fuzzer on N images. DOSTEST covers the DOS side (FTHANG, FTPORTS,
FTIVT), W16TEST a Win16 GP fault (GPFTEST). `apps/faulttest/run_soak.sh [secs]
[rounds]` runs STRESS and FAULTTEST together with `SOAK.CFG`, which makes the
kernel log one line of resource counts a minute; `tools/soak_report.py
build/soak.log` checks the trend.
Quotas: 96 processes (40 per process tree), 256 threads per process, 16384
handles, 256 sockets, 4000 GDI objects and 96 MB of bitmaps, 2500 windows per
process; committed memory is charged at commit time (one process may take at
most three quarters of the limit, and once past 32 MB never the last 24 MB).
WMTEST moves, resizes, raises, minimises, maximises and drags overlapping
windows, children, MDI children, a GDI and a DirectDraw game and a DOS window
(by SetWindowPos and by simulated mouse input) and reads the screen back after
every step; `make image TESTCFG="WMTEST.CFG=mouse,dos"` runs only those phases,
and `shots` in the list also saves chosen screens to `C:\INFINITY\LOGS`.
DOSGAMES (`apps/dostest/run_dosgames.sh`, `DOSGAMES.CFG`) runs clean-room DOS
programs that use the hardware the way Commander Keen, Wolfenstein 3-D,
Lemmings, Sierra SCI and Oregon Trail Deluxe do (latched EGA copies, pel
panning, the start address latch and split screen; Mode Y columns, page flips
and retrace-timed fades; 13h/12h/0Dh/CGA/Tandy drawing and a palette split;
the PIT at 60-700 Hz; PC speaker, AdLib, MPU-401 and single-cycle and auto-init
Sound Blaster DMA; EMS, XMS, overlays, big EXEs, file handles; the mouse and
joystick), plain and in DOSWIN windows. `apps/dostest/gamecheck.py` compares
every saved frame pixel for pixel with its own rendering, analyses the
recording at the marks the programs log, and checks their measurements.
`tools/retro.sh` runs real DOS programs from a local test set (never part of
the repository) the same way; `VMSHOTS=<ms>` saves a DOS machine's screen at
that interval (`<ms>@<s>`: from `<s>` seconds on) and `TRACE=1` logs its calls
and where its time went: every 5 s a line of rates (retraces seen, page flips,
traps, video faults, interpreted instructions, CPU time by thread) and a
sampled profile of the kernel and of the program's own code.
FLOPPYTEST (`apps/floppytest/fdcheck.py`) builds its own FAT12 disks with
`tools/mkfloppy.py`, boots with one in the real drive A: and has QEMU change,
eject and write-protect it whenever the test asks: GetDriveType, volume
information, reading and writing files over many cylinders, disk changes seen
through the change line, ERROR_NOT_READY / ERROR_WRONG_DISK /
ERROR_UNRECOGNIZED_MEDIA / ERROR_WRITE_PROTECT, a 720 KB and a DOS 3.3 disk,
virtual drives (mount, swap, eject, write protect), and FDTEST.COM in a DOS
machine: INT 11h, INT 13h read/write/verify/format/parameters/change line
across swaps on the virtual and the real drive, INT 1Eh, INT 21h and INT 25h on
the floppy, and INT 24h with a program handler answering Fail and Retry and the
built-in "Abort, Retry, Fail?".
`apps/joytest/run_joytest.sh keys|virtio` drives JOYTEST from QEMU's PS/2
keyboard or a virtio tablet taken as a joystick, over QMP. Sound, CD audio and
video tests check real output (FFT of the captured audio, decoded frames), not
return codes alone.

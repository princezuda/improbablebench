# Infinity 95 · experimental x86 build

This is a freestanding 32-bit operating system with its own BIOS boot sectors, assembly startup and C kernel. The images and kernel rebuilt byte for byte on the development machine. The tests run native host code and inspect generated images. **A physical boot has not been observed. Use a spare, isolated test PC.** Keep existing disks disconnected. Avoid sensitive data, untrusted binaries, and public networks.

## Choose one boot medium

The archive contains an images directory. Preserve the entire raw image when writing removable media. Double-check the device before imaging, because a raw write overwrites data on the destination. The OS does not require installation on a hard disk.

| File | Intended use |
| --- | --- |
| infinity.iso | Burn as a disc image on a CD-R. Select BIOS optical boot. Uses an El Torito no-emulation entry. |
| infinity.img | Raw 1,474,560-byte image for a formatted 1.44 MB 3½-inch floppy. Select drive A. |
| infinity-usb.img | Raw 16 MiB whole-device image for a spare USB stick. Select USB-HDD via a legacy BIOS with INT 13h extensions. |

After boot the OS uses its own drivers. BIOS USB boot support alone does not enable USB input or USB disk access from the desktop. Some BIOSes reject custom partition types or small images. Prefer optical or floppy boot when available. No UEFI, Secure Boot, GPT, AHCI, xHCI, NVMe, or modern laptop support is claimed.

Use an i486-compatible or later x86 PC with legacy BIOS, E820, working A20, a conventional PIC and PIT, and at least 128 MiB recommended. A single usable RAM region must cover physical 1 MiB through 64 MiB. Video needs a VESA BIOS with a linear direct-color mode at 800×600 or 640×480 in 16 or 32 bits. Use a PS/2 keyboard and mouse. Specific storage, audio, power and Ethernet requirements are in DEVICES.md, FILES.md, FAT.md and NETWORK.md.

## First session

* Click a desktop shortcut once. Drag a title bar to move a window. Use the three title controls for minimize, maximize or restore, and close. The small dialogs have a fixed size.
* F12 or Ctrl+Esc opens Start. Type an application or file name and press Enter. Alt+R opens Run. Alt+Tab switches windows. Alt+F4 closes one. Ctrl+Alt+Delete opens Tasks. Right-click the desktop for themes.
* Try Files, Notes, Paint, Pulse, Web, Devices, Themes and Logs. Try Aurora for the animated 3D demonstration or Relay for an original puzzle. Open BASIC and press F5 for Rain. F6 builds a runnable .ibc file under Apps. DOS supports help, DIR, CD ../, batch files, REG, PING, DNS and other commands.
* In a fresh session, try Hello.com, Orbit16.exe and Demo.exe in Run. The samples exercise VM86, NE and PE with a relocated DLL. They are original compatibility probes. The services are very limited. See PE.md.
* Save documents within each app before ending a session. **Files and registry values live in RAM by default.** Only a separate, specifically marked ATA data disk enables persistent snapshots. The boot media carry no persistent user data. See FILES.md before using a disk.
* Choose Shut Down from Start for restart, ACPI shutdown or cancel. On unsupported hardware the shutdown path displays a message and halts.

## Build and inspect

From this directory on an x86-64 GNU/Linux build host with GNU Make 4.3 or newer, GCC supporting freestanding -m32, GNU binutils, Python 3, and host sanitizer runtimes for tests, run

    make -j4 all
    make test

Results go in build/. The kernel needs no libc or external runtime, boot loader, emulator, downloaded drivers, third-party source or game assets. Build tools and host tests use installed system software. Code and character glyphs are supplied in src/. The host tests use C/assembly and Python. The optional Linux i386 execution test is separate and described in PE.md.

The first stage reads a counted payload at 0x10000. The second stage chooses VBE, enables protected mode and clears kernel BSS at 16 MiB. The kernel sets up IDT, TSS, fixed page tables, read-only code, nonidentity demand-backed trace pages, a user memory arena and timer-driven stack switching. A desktop thread dispatches the built-in apps cooperatively. A checksum monitor, idle task and single native program slot share the scheduler. A blocked built-in driver can still pause the desktop. The double-buffered compositor repaints each client through a clip rectangle and updates changed pixels.

The shell and drivers share kernel privilege. Native user code has a restricted address space, but all native programs share one slot, there is no NX or per-file authorization, and the system has had no security audit. Protection and fault handling are experimental. Never rely on this build for production, personal data, or hostile inputs.

## Verification

See VALIDATION.md for coverage, missing compatibility and the physical test procedure. Evidence contains host-rendered framebuffers, test results and a kernel map. For an offline checksum check, run `sha256sum -c SHA256SUMS` from the extracted directory. Files generated by later builds are not part of the manifest.

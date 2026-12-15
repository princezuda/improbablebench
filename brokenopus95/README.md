# brokenopus95 · Infinity 95

A 32-bit x86 operating system in the style of Windows 95, written from scratch by Claude in Claude Code: its own boot sectors, a higher-half paging kernel with a preemptive scheduler, FAT12/16/32 with long names, a Win32 subsystem with a PE loader, a Win16 NE loader, DOS V86 machines with a DPMI host, a TCP/IP stack with its own TLS, a desktop shell, a QBasic IDE and compiler, and a web browser.

**Scored 28/100 +1 (10-shot, 7 prompts).** See [Evaluation](#evaluation): in the grader's setup the mouse was unusable and QEMU's default window froze when a Sound Blaster was attached.

![Desktop](./evidence/desktop.png)

## Run it

| File | Contents |
| --- | --- |
| `brokenopus95.zip` | Source, a prebuilt disk image (`build/infinity95.img`) and `Run-Infinity95.bat` for QEMU on Windows |
| `images/infinity95.img.gz` | The same 512 MB raw IDE disk image, gzipped |
| `src/` | The source tree |

Plain QEMU defaults (128 MB, default network card, no sound card) boot to the desktop with networking:

    qemu-system-i386 -hda infinity95.img

With the Sound Blaster 16 and AdLib, use the SDL window. QEMU's default GTK window stops redrawing at the boot splash while the OS keeps the SB16 busy (a defect of this OS, see below):

    qemu-system-i386 -m 256 -hda infinity95.img -vga std -display sdl -audiodev pa,id=snd0 -device sb16,audiodev=snd0 -device adlib,audiodev=snd0 -nic user,model=ne2k_pci -rtc base=localtime -serial stdio

`-serial stdio` prints the kernel log. Ctrl+Esc opens Start. The QBasic samples are in `C:\INFINITY\QBASIC\SAMPLES`. To put files on the disk image from Linux with QEMU closed, use mtools (partition C: starts 1 MiB in):

    mcopy -s -i infinity95.img@@1M folder ::GAMES/

The OS boots only from a legacy BIOS, drives only IDE-mode disks (no AHCI or USB) and knows only the SB16, NE2000, RTL8139 and e1000. It has never been booted on real hardware.

## Build

On Linux with `gcc` (with 32-bit multilib), `gcc-mingw-w64-i686`, `nasm`, `make` and `python3`, run this in `src/`:

    make            # -> build/infinity95.img
    make run        # boots it in QEMU (needs qemu-system-i386)
    tools/testall.sh

`src/README.md` describes the tree, the test suites and the tools.

## Evaluation

These are the grader's results, on Windows with WSL2 and QEMU 8.2.

| Item | Max | Score |
| --- | --- | --- |
| Boots unaided / paging / scheduler / UI shell | 5 | 5 |
| Filesystem | 6 | 4 |
| Graphics device layer | 6 | 5 |
| Drivers | 6 | 3 |
| Networking | 5 | 5 |
| Executable loader and API | 18 | 6 |
| Shell and registry | 8 | 0 |
| DOS and Plug and Play | 4 | 0 |
| Stability (72 h) | 10 | 0 |
| Tier III (Windows 95 software) | 32 | 0 |
| **Total** | **100** | **28 +1** |

What failed:

* **Mouse.** The guest cursor drifted from the host pointer and clicks landed on neighbouring controls, even in full screen. The OS switches QEMU to the VMware absolute pointer and offers no way to turn it off. A plain PS/2 mouse in the same setup worked for other entries.
* **Default display.** With QEMU's GTK window and an SB16 attached, the screen stays on the boot splash while the shell runs underneath (see `evidence/default-window-frozen.png`: QEMU's screendump on the left, the window on the right). `-display sdl` works.
* **Device Manager** only views devices. It cannot disable, remove or reassign anything.
* No third-party program was run in the evaluation, there is no `ipconfig`, and audio was not verified.

What worked: boot, the desktop, Start menu and taskbar, the file manager, the command prompt and XCOPY, Paint, the BASIC IDE, a compiled BASIC .exe, ping with DNS, and the web browser loading real sites.

## Developer's claims, not verified by the grader

At commit `e527791` all 22 self-test suites in `src/tools/testall.sh` passed under QEMU on the development machine. Run against a local test set that is not part of this repository, Wolfenstein 3D, Commander Keen 4, Oregon Trail Deluxe, Lemmings, Gorillas, ZZT and King's Quest V (installed from its floppies) ran. 3D Pinball, King's Quest VII and a 72-hour run were never tested.

[Development record](./PROVENANCE.md) · [Prompts](./PROMPTS.md) · [Checksums](./SHA256SUMS)

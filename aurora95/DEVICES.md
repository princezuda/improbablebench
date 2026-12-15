# Device Manager and hardware checks

This is a legacy PC driver set. Physical boot, IRQ delivery, media reads and audible output still require a hardware test. The system log records startup inventory and diagnostic attempts. The first rows list the selected driver interfaces, followed by firmware records and PCI functions. PCI enumeration reports class, bus, device, function, vendor ID and device ID. A PCI listing alone gives no assurance that a driver has attached.

Use Up, Down, Page Up, Page Down, Home, End or the scrollbar to browse. Left and Right reveal long lines. Buttons and number keys start these tests.

| Key | Test | Evidence to collect |
| --- | --- | --- |
| 1 | PC speaker | Listen at the case for a 659 Hz tone of about 350 ms. |
| 2 | FM | Check the audio output for a 440 Hz note of about 650 ms. |
| 3 | PCM | Record the line output. The 4,096 samples contain 128 cycles of a triangle wave at approximately 344 Hz over 0.37 s. Check the IRQ result separately. |
| 4 | Read A | Insert a known good 1.44 MB, 3½-inch disk and read sector 0. Compare an imported file with its original. |
| 5 | Read CD | Insert a data CD with an ISO 9660 primary volume descriptor. Check sector 16 and import a known file. |

Start with a low amplifier volume. A completed DMA interrupt cannot confirm that sound reached the connector. Capture the actual signal from the card and, separately, the PC speaker. Keep recordings with the machine inventory, boot image hash and serial log. Repeat the tests under window movement and CPU load, and repeat after a cold boot.

## Driver boundaries

- The speaker uses PIT channel 2. FM uses an OPL timer probe at 388h, a two-operator patch and a single monophonic voice. An AdLib-compatible chip uses register writes for FM. The ISA sound DSP uses hardware DMA for PCM.
- DSP ports 220h and 240h are probed. Version 4 reads the selected 8-bit DMA channel (0, 1 or 3) and IRQ (5 or 7) from the mixer. Earlier DSPs assume DMA 1 and accept IRQ 5 or 7. Configure the card and enable its analog output before boot. ISA Plug and Play resource assignment, mixer routing, shared IRQ arbitration, 16-bit playback and sampling are outside this driver.
- PCM accepts unsigned mono bytes at nominal rates of 4,000–22,050 Hz, up to 32,768 bytes per request. The legacy DSP time constant rounds the sample rate. Busy requests fail immediately. PIT and FM note endings run on the desktop loop, so blocking media operations can lengthen notes.
- The first floppy uses the 765-compatible controller, IRQ 6, DMA 2 and 80×2×18 geometry. The DMA buffers occupy 80000h–8FFFFh, disabled when the BIOS reports under 576 KiB of conventional RAM.
- Optical reads use the first compatible drive accepting 12-byte ATAPI packets on legacy IDE channels 170h or 1F0h. Use a data disc with 2,048-byte logical sectors. Floppy and optical operations are synchronous, read-only and use bounded retries. Slow, missing or damaged media can pause interaction for several seconds. USB drives, SATA in AHCI mode and audio CDs are unsupported here.
- BIOS SMBIOS 2, SMBIOS 3 and standalone DMI anchors are checksum checked. The parser reads firmware, system, board, processor and installed memory records. It limits tables to 1 MiB, addresses below 4 GiB and 4,096 records. The inventory has 256 rows of 87 characters. Firmware addresses and PCI configuration are trusted. Review recorded identifiers before sharing logs.
- Shutdown attempts ACPI S5 using BIOS RSDP, RSDT or low XSDT, legacy FADT I/O registers and literal DSDT sleep values. Firmware requiring AML methods or newer power interfaces may need the physical switch after halt. Restart requests an 8042 reset with a triple-fault fallback.
- The handwritten Orbit bitmap face has 8×16 cells, CP437 glyphs and full-edge box and block patterns. NUL, space and the final nonbreaking space are intentionally blank.

## Host checks

Run `sh tests/devices.sh` in the source root. This compiles and runs pure C tests of bitmap coverage, line continuity, DMI records and bounds, AML sleep package decoding, timer wrap and 24,000 deterministic malformed inputs. They execute no privileged instructions. They do not exercise the hardware or measure audio.

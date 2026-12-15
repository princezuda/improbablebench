# Improbable Bench

This repository collects operating system builds for [Improbable Bench](https://improbablebench.com/). Each entry has its own directory so reviewers can reproduce the build and inspect the evidence.

## [aurora95](./aurora95/)

An experimental 32-bit x86 desktop OS with a BIOS bootloader, a preemptive kernel, a window manager, an integer BASIC compiler, and a small HTTP browser.

**aurora95** is the public entry name. The original build identifies itself as **Infinity 95**. Its sources, boot media, and internal filenames are preserved so reviewers can compare them with the tested artifact.

[Download aurora95.zip](https://raw.githubusercontent.com/princezuda/improbablebench/main/aurora95/aurora95.zip) · [Build and boot guide](./aurora95/README.md) · [Source](./aurora95/src/) · [Test results](./aurora95/evidence/test-results.txt) · [Validation limits](./aurora95/VALIDATION.md)

![Host-rendered desktop showing the window manager and Aurora animation](./aurora95/evidence/desktop.png)

### Reproduce the build

The downloaded ZIP extracts to `Infinity95/`. From that directory or a clone's `aurora95/` directory, run these commands on a Linux host with GNU Make 4.3+, GCC supporting freestanding 32-bit builds, binutils, Python 3 and the host sanitizer runtimes.

```sh
sha256sum -c SHA256SUMS
make -j4 all
make test
```

The ZIP has SHA-256 `32545636d40ae8262170ed9868f690d481b9fad117993cdf8043510bcd6a2555`.

The host tests and captured framebuffers cover software behavior. Physical boot, hardware audio, a continuous 72-hour workload and commercial application compatibility remain unverified. Use isolated test hardware and read the guide before writing any boot media.

[Original prompt](./aurora95/PROMPT.txt) · [Development record](./aurora95/PROVENANCE.md) · [Checksums](./aurora95/SHA256SUMS)

## [brokenopus95](./brokenopus95/)

A from-scratch 32-bit x86 OS built by Claude in Claude Code: BIOS boot sectors, a preemptive paging kernel, FAT with long names, PE and NE loaders, DOS V86 machines, TCP/IP with its own TLS, a desktop shell, a QBasic IDE and compiler, and a web browser. It identifies itself as **Infinity 95**.

**28/100 +1 (10-shot, 7 prompts).** In the grader's setup the mouse was unusable and QEMU's default window froze when a Sound Blaster was attached. See the [evaluation](./brokenopus95/README.md#evaluation).

[Download brokenopus95.zip](https://raw.githubusercontent.com/princezuda/improbablebench/main/brokenopus95/brokenopus95.zip) · [Disk image](./brokenopus95/images/) · [Build and run guide](./brokenopus95/README.md) · [Source](./brokenopus95/src/) · [Prompts](./brokenopus95/PROMPTS.md) · [Development record](./brokenopus95/PROVENANCE.md) · [Checksums](./brokenopus95/SHA256SUMS)

![Infinity 95 desktop](./brokenopus95/evidence/desktop.png)

# PE32 loader

The loader in src/pe.c reads i386 PE32 files from the Infinity file system.
It copies sorted non-overlapping sections into a 6 MiB arena at virtual
address 0x00400000. Uninitialized sections start at zero. The caller supplies
the arena, the user-mode entry path and the built-in operating system
functions. pe_load returns an absolute executable address, or zero after
clearing the arena if linking fails. Each call replaces the previous image.
Mapping and linking run serially.

## Supported linking

* PE32 GUI or console subsystem, up to 64 sections per module.
* Up to 16 modules including the main program. An image uses its preferred
  base if available above previously allocated modules. Otherwise the loader
  applies i386 HIGHLOW relocations and skips ABSOLUTE padding.
* Named imports resolve through pe_import first. Other symbols resolve by
  name or ordinal from a DLL beside the EXE or in C:\Apps. The loader walks
  a work list, so dependencies can import further DLLs without recursion.
* Regular DLL exports with no DLL initialization entry point. No DllMain,
  forwarded exports, thread-local storage, delay imports, managed code,
  modern PE32+ or other architecture support.
* Files must fit the file system's 32 KiB limit. An image contains at most
  128 import descriptors, and the entire program at most 4096 imports.
  Linker work limits also apply to relocations and export searches.

This parser checks file offsets, section and image extents, names, import
tables, relocations and the entry point. It does not set per-section page
permissions or verify signatures. It cannot guarantee that a valid machine
code program is safe or compatible. A successful link does not establish
that a particular commercial program works.

## Original test programs

Running python3 tests/pe_demo.py creates build/demo.exe and
build/greeting.dll from explicit instruction bytes and file structures.
The EXE calls Greet and then ExitProcess. The DLL's preferred address is
outside the loader arena, so successful linking must relocate its two
string addresses and its MessageBoxA call site. The expected text is
"Hello from greeting.dll!" under the title "Infinity 95".

Run sh tests/pe.sh to check mapping, import resolution, relocations and
rejection of malformed files under address and undefined-behavior
sanitizers. These checks inspect bytes without running the PE programs.

The optional sh tests/pe.sh native adds a Linux i386 test harness with
two host callbacks and executes only the generated fixtures. It requires
a kernel that natively runs i386 ELF files. This environment rejected the
i386 test harness with "Exec format error", so that optional execution
check is unverified. No emulator is used.

## Execution environment

Infinity has one native application slot. Starting another program replaces it. Ring 3 PE code runs with a flat address space and a TSS kernel stack. The 32-bit service gate handles a small subset of named imports through generated stdcall stubs. The output window is a shared text console. Message boxes print their title and body and return OK. The console is bounded to 16 rows of 59 characters. There is no general window-message API.

Supported PE imports include ExitProcess, GetTickCount, GetStdHandle, WriteFile for console output, GetCurrentProcessId, GetLastError (limited), GetVersion, lstrlenA, GetModuleHandleA for the main program, GetCommandLineA, GetProcessHeap, HeapAlloc, HeapFree and MessageBoxA. Compatibility responses use simplified single-process semantics. The OLE subset includes CoInitialize, CoUninitialize, CoGetMalloc and CoTaskMemAlloc/Realloc/Free. The allocator exposes IUnknown and IMalloc through a 32-bit vtable. There is no class activation, object registration, marshaling, cross-process COM or OLE document support. Its 512-block heap has limited reuse and no compaction.

Orbit16.exe is a separate, original segmented NE example. The loader accepts up to 32 fixed segments in a small Win16 executable, internal fixups and selected ordinal imports. Far call thunks handle a small subset of KERNEL and USER services. It does not implement the general Win16 startup environment, movable segments, external NE DLLs or an application message loop. No fixture receives name-based special handling.

The native VM86 path runs small COM and simple MZ files using a single 64 KiB user region with a PSP. It dispatches selected DOS termination, text output, keyboard and version interrupts, BIOS teletype and basic keyboard services. It cannot run DOS extenders, arbitrary BIOS calls, graphics mode changes, direct hardware access, DOS file I/O, or games requiring those facilities. Intercepted services are deliberately small. The CPU executes program instructions directly. The DOS shell and batch interpreter run independently of VM86.

The native tests check parser bounds, linking, memory allocation, interrupt dispatch and service arguments with host fixtures. Neither the ring transitions, the i386 application code nor VM86 execution were verified on hardware.

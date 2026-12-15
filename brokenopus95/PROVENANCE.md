# Development record

Claude in Claude Code wrote the OS, across many cloud sessions between September and December 2026. A main agent coordinated, and many same-model subagents worked in separate git worktrees: DPMI, joysticks, window-manager tests, fault isolation, games tests, audio, the DOS video speed-up, floppy drives and others. Their branches were merged by the main agent. No human wrote, patched or repaired any of the code.

The source is the `infinity95/` folder of `princezuda/ember`, branch `claude/great-cori-ni6nwy`, commit `e527791`. `src/` here is an export of that folder at that commit. The disk image in `images/` and `brokenopus95.zip` was built from it with `make`.

Toolchain: GCC 13.3, mingw-w64 GCC 13 (i686), GNU ld, NASM 2.16.01 and Python 3. Testing used QEMU 8.2.2. The image contains no third-party code, fonts, firmware or game assets. The test inputs the person supplied (a DOS games set and King's Quest V floppy images) were used only to test the OS on the development machine. They were never copied into either repository.

After the build, setup help for the evaluation (how to run QEMU, packaging the zip, importing games) came from the same assistant and changed no OS code. One of those instructions pointed the grader's games CD at an empty folder, which is why no games reached the OS in the evaluation.

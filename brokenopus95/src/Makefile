# Infinity 95 build
#   make            kernel + system files + disk image (build/infinity95.img)
#   make run        boot it in QEMU (see tools/run.sh for the device set)
#   make image TESTCFG="UITEST.CFG ..."   also drop opt-in self-test switches into C:\INFINITY
#                                        (NAME.CFG=value writes value into the file)
#   make image DROOT=dir                 fill D: from dir (default rootfs_d)

BUILD   := build
CC      := gcc
LD      := ld
NASM    := nasm
PY      := python3
DROOT   ?= rootfs_d

KCFLAGS := -Wno-address-of-packed-member -m32 -march=i686 -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-builtin \
           -nostdlib -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
           -fno-omit-frame-pointer -mgeneral-regs-only -fno-strict-aliasing -fno-delete-null-pointer-checks \
           -Ikernel/include -Ikernel -Iinclude -std=gnu11

# The DOS machines' instruction interpreter runs a switch per instruction and
# per operand: compare chains instead of jump tables, because an indirect jump
# is what an emulating host (QEMU without virtualisation) does slowest.
KCFLAGS_emu := -fno-jump-tables

KSRC := $(shell find kernel -name '*.c' | sort)
KASM := kernel/arch/isr.asm kernel/arch/entry.asm kernel/arch/uaccess.asm
KOBJ := $(patsubst %.c,$(BUILD)/%.o,$(KSRC)) $(patsubst %.asm,$(BUILD)/%.o,$(KASM))

.PHONY: all kernel image run clean win32 apps media vidcheck

all: image

$(BUILD)/%.o: %.c $(shell find kernel include -name '*.h')
	@mkdir -p $(dir $@)
	$(CC) $(KCFLAGS) $(KCFLAGS_$(notdir $*)) -c $< -o $@

$(BUILD)/%.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf32 $< -o $@

$(BUILD)/boot/%.bin: boot/%.asm
	@mkdir -p $(dir $@)
	$(NASM) -f bin $< -o $@

# two-pass link: the second pass embeds the text symbol table for crash dumps
$(BUILD)/kernel.elf: $(KOBJ) kernel/linker.ld tools/mksyms.py
	@mkdir -p $(BUILD)/ksyms
	echo "" > $(BUILD)/ksyms/empty.nm
	$(PY) tools/mksyms.py $(BUILD)/ksyms/empty.nm $(BUILD)/ksyms/ksyms0.c
	$(CC) $(KCFLAGS) -c $(BUILD)/ksyms/ksyms0.c -o $(BUILD)/ksyms/ksyms0.o
	$(LD) -m elf_i386 -T kernel/linker.ld -o $(BUILD)/kernel.pass1.elf $(KOBJ) $(BUILD)/ksyms/ksyms0.o
	nm -n $(BUILD)/kernel.pass1.elf > $(BUILD)/ksyms/pass1.nm
	$(PY) tools/mksyms.py $(BUILD)/ksyms/pass1.nm $(BUILD)/ksyms/ksyms1.c
	$(CC) $(KCFLAGS) -c $(BUILD)/ksyms/ksyms1.c -o $(BUILD)/ksyms/ksyms1.o
	$(LD) -m elf_i386 -T kernel/linker.ld -o $@ $(KOBJ) $(BUILD)/ksyms/ksyms1.o
	@nm -n $@ | grep -i ' t ' > $(BUILD)/ksyms/pass2.nm; \
	 nm -n $(BUILD)/kernel.pass1.elf | grep -i ' t ' | diff -q - $(BUILD)/ksyms/pass2.nm >/dev/null || \
	 (echo "text moved between passes"; exit 1)

$(BUILD)/kernel.sys: $(BUILD)/kernel.elf
	objcopy -O binary $< $@

kernel: $(BUILD)/kernel.sys

include win32/win32.mk

# test media for the video subsystem, generated procedurally (tools/mkvideo.py)
MEDIA_DEPS := tools/mkvideo.py tools/mpegenc.py tools/mpegtab.py tools/mpa_tables.py win32/vidcore/mpeg1v.c
$(BUILD)/media/.stamp: $(MEDIA_DEPS)
	$(PY) tools/mkvideo.py --out $(BUILD)/media --ref $(BUILD)/mediaref
	@touch $@
media: $(BUILD)/media/.stamp

# decode every generated file with the same decoder sources built for the host
vidcheck: media
	$(CC) -O2 -Iwin32/vidcore tools/vidcheck.c $(wildcard win32/vidcore/*.c) -o $(BUILD)/vidcheck -lm
	$(BUILD)/vidcheck $(BUILD)/media $(BUILD)/mediaref

image: $(BUILD)/boot/mbr.bin $(BUILD)/boot/vbr.bin $(BUILD)/boot/stage2.bin $(BUILD)/kernel.sys win32 apps media
	rm -rf $(BUILD)/root
	mkdir -p $(BUILD)/root
	cp -r rootfs/. $(BUILD)/root/ 2>/dev/null || true
	cp $(BUILD)/kernel.sys $(BUILD)/root/KERNEL.SYS
	$(MAKE) --no-print-directory stage-win32
	$(PY) apps/win16hst/tests/build_tests.py $(BUILD)/root/INFINITY/WIN16 >/dev/null   # Win16 NE test programs
	@mkdir -p $(BUILD)/root/INFINITY/MEDIA
	cp $(BUILD)/media/*.* $(BUILD)/root/INFINITY/MEDIA/
	@mkdir -p $(BUILD)/root/INFINITY
	@for c in $(TESTCFG); do n=$${c%%=*}; v=$${c#*=}; [ "$$v" = "$$c" ] && v=test; echo "$$v" > $(BUILD)/root/INFINITY/$$n; done
	$(PY) tools/mkimage.py --out $(BUILD)/infinity95.img --mbr $(BUILD)/boot/mbr.bin \
	    --vbr $(BUILD)/boot/vbr.bin --stage2 $(BUILD)/boot/stage2.bin --root $(BUILD)/root \
	    --droot $(DROOT) --size-mb 512

run: image
	tools/run.sh

clean:
	rm -rf $(BUILD)

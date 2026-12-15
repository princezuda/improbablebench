SHELL = /bin/sh
.DEFAULT_GOAL := all
CC = gcc
CFLAGS = -std=gnu11 -m32 -march=i486 -Os -ffreestanding -fno-stack-protector -fno-pic -fno-pie -fno-builtin -fwrapv -fno-asynchronous-unwind-tables -fno-omit-frame-pointer -mpreferred-stack-boundary=2 -mno-sse -msoft-float -Wall -Wextra -Werror=implicit-function-declaration -Wno-unused-parameter -Isrc
OBJ = build/start.o build/irq.o build/ne_demo.o $(patsubst src/%.c,build/%.o,$(sort $(wildcard src/*.c))) build/media.o
all: build/infinity.img build/infinity.iso build/infinity-usb.img
build:
	mkdir -p build
build/%.o: src/%.c src/os.h src/kernel.h src/schedule.h | build
	$(CC) $(CFLAGS) -c $< -o $@
build/%.o: src/%.S | build
	as --32 $< -o $@
build/media.o: tests/pe_demo.py src/media.S | build
	python3 tests/pe_demo.py
	as --32 src/media.S -o $@
build/kernel.elf: $(OBJ) src/link.ld
	ld -m elf_i386 -nostdlib -z noexecstack -T src/link.ld -Map build/kernel.map -o $@ $(OBJ)
	size $@
build/kernel.bin: build/kernel.elf
	objcopy -O binary $< $@
build/boot.bin: src/boot.S build/kernel.bin
	as --32 --defsym SECTORS=$$((($$(wc -c <build/kernel.bin)+511)/512)) $< -o build/boot.o
	ld -m elf_i386 -Ttext 0x7c00 --oformat binary -o $@ build/boot.o
build/cdboot.bin: src/boot.S build/kernel.bin
	as --32 --defsym CD=1 --defsym SECTORS=$$((($$(wc -c <build/kernel.bin)+2047)/2048)) $< -o build/cdboot.o
	ld -m elf_i386 -Ttext 0x7c00 --oformat binary -o $@ build/cdboot.o
build/infinity.img build/infinity.iso build/infinity-usb.img &: build/boot.bin build/cdboot.bin build/kernel.bin tools/pack.py
	python3 tools/pack.py
test: all
	set -e; for t in tests/*.sh; do echo "$$t"; sh "$$t"; done
	python3 tests/image.py
.PHONY: all test

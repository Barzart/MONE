# SPDX-License-Identifier: GPL-2.0-or-later
# Construcción de MONE.
#
#   make deps       descarga Limine, limine-protocol y flanterm
#   make            compila el kernel y crea build/mone.iso
#   make run-bios   arranca la ISO en QEMU con BIOS
#   make run-uefi   arranca la ISO en QEMU con UEFI (OVMF)
#   make test       arranca con BIOS y con UEFI y comprueba "Hola, MONE"

CC      := clang
LD      := ld.lld
QEMU    := qemu-system-x86_64
OVMF    ?= /usr/share/ovmf/OVMF.fd

BUILD   := build
KERNEL  := $(BUILD)/mone-kernel
ISO     := $(BUILD)/mone.iso
LIMINE  := deps/limine

CFLAGS := \
    --target=x86_64-unknown-elf \
    -std=c17 -O2 -g -Wall -Wextra \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-stack-check \
    -fno-PIC -fno-pie -fno-lto \
    -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
    -mno-red-zone -mcmodel=kernel \
    -I kernel/src \
    -I deps/limine-protocol/include \
    -I deps/flanterm/src

# Programas de usuario: se compilan aparte y se incrustan en el kernel.
USER_PROGS := $(shell sed -n 's/^PROGRAM.\([a-z_0-9]*\),.*/\1/p' kernel/src/programs.def)
USER_ELFS  := $(patsubst %,$(BUILD)/user/%.elf,$(USER_PROGS))
USER_CFLAGS := \
    --target=x86_64-unknown-elf -std=c17 -O2 -Wall -Wextra \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
    -mno-red-zone -I user

LDFLAGS := -nostdlib -static -z max-page-size=0x1000 --gc-sections -T kernel/linker.ld

SRCS := \
    $(wildcard kernel/src/*.c) \
    deps/flanterm/src/flanterm.c \
    deps/flanterm/src/flanterm_backends/fb.c
ASMS := $(wildcard kernel/src/*.S)
OBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(SRCS)) $(patsubst %.S,$(BUILD)/obj/%.o,$(ASMS)) \
        $(BUILD)/obj/programs-data.o

.PHONY: all deps run-bios run-uefi test clean

all: $(ISO)

deps:
	./scripts/get-deps.sh

$(BUILD)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) --target=x86_64-unknown-elf -c $< -o $@

-include $(OBJS:.o=.d)

$(BUILD)/user/%.elf: user/%.c user/lib/mone.c user/lib/mone.h user/user.ld
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $(BUILD)/user/$*.o
	$(CC) $(USER_CFLAGS) -c user/lib/mone.c -o $(BUILD)/user/$*-mone.o
	$(LD) -nostdlib -static -z max-page-size=0x1000 -T user/user.ld \
	    $(BUILD)/user/$*.o $(BUILD)/user/$*-mone.o -o $@

$(BUILD)/gen/programs.S: kernel/src/programs.def
	@mkdir -p $(dir $@)
	printf '    .section .rodata\n' > $@
	for p in $(USER_PROGS); do \
	    printf '    .balign 16\n    .globl program_%s_start\n    .globl program_%s_end\nprogram_%s_start:\n    .incbin "$(BUILD)/user/%s.elf"\nprogram_%s_end:\n' $$p $$p $$p $$p $$p >> $@; \
	done
	printf '    .section .note.GNU-stack, "", @progbits\n' >> $@

$(BUILD)/obj/programs-data.o: $(BUILD)/gen/programs.S $(USER_ELFS)
	@mkdir -p $(dir $@)
	$(CC) --target=x86_64-unknown-elf -c $< -o $@

$(KERNEL): $(OBJS) kernel/linker.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

$(ISO): $(KERNEL) limine.conf
	rm -rf $(BUILD)/iso_root
	mkdir -p $(BUILD)/iso_root/boot/limine $(BUILD)/iso_root/EFI/BOOT
	cp $(KERNEL) $(BUILD)/iso_root/boot/
	cp limine.conf $(LIMINE)/limine-bios.sys $(LIMINE)/limine-bios-cd.bin \
	   $(LIMINE)/limine-uefi-cd.bin $(BUILD)/iso_root/boot/limine/
	cp $(LIMINE)/BOOTX64.EFI $(LIMINE)/BOOTIA32.EFI $(BUILD)/iso_root/EFI/BOOT/
	xorriso -as mkisofs -R -r -J \
	    -b boot/limine/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 -boot-info-table \
	    -hfsplus -apm-block-size 2048 \
	    --efi-boot boot/limine/limine-uefi-cd.bin -efi-boot-part --efi-boot-image \
	    --protective-msdos-label $(BUILD)/iso_root -o $@ 2>/dev/null
	$(LIMINE)/limine bios-install $@ 2>/dev/null

run-bios: $(ISO)
	$(QEMU) -M q35 -m 512M -cdrom $(ISO) -serial stdio

run-uefi: $(ISO)
	$(QEMU) -M q35 -m 512M -bios $(OVMF) -cdrom $(ISO) -serial stdio

test: $(ISO)
	./scripts/test-boot.sh $(ISO) $(OVMF)

clean:
	rm -rf $(BUILD)

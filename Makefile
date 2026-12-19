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
# Programas que solo van en el disco de prueba, no dentro del kernel.
DISK_ONLY_PROGS := saludo archivos
# Compatibilidad con Windows: DLL propias de MONE (clang, destino MinGW) y
# programas .exe de prueba compilados con MinGW (gcc), como cualquier .exe.
WIN_DLLS := ntdll kernel32
WIN_EXES := hola vuelve flotante falta
WIN_CC   := x86_64-w64-mingw32-gcc
WIN_DLL_CFLAGS := --target=x86_64-w64-mingw32 -std=c17 -O2 -Wall -Wextra \
    -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe -nostdlib
WIN_DLL_FILES := $(patsubst %,$(BUILD)/win/%.dll,$(WIN_DLLS))
WIN_EXE_FILES := $(patsubst %,$(BUILD)/win/%.exe,$(WIN_EXES))

DISK_FILES := docs/leeme-disco.txt=/leeme.txt \
    $(foreach p,$(USER_PROGS) $(DISK_ONLY_PROGS),$(BUILD)/user/$(p).elf=/programas/$(p).elf) \
    $(foreach d,$(WIN_DLLS),$(BUILD)/win/$(d).dll=/sistema/$(d).dll) \
    $(foreach e,$(WIN_EXES),$(BUILD)/win/$(e).exe=/programas/$(e).exe) \
    docs/plan.md="/documentos/plan de MONE.md"
DISK_DEPS := docs/leeme-disco.txt docs/plan.md scripts/make-disk.py \
    $(patsubst %,$(BUILD)/user/%.elf,$(USER_PROGS) $(DISK_ONLY_PROGS)) \
    $(WIN_DLL_FILES) $(WIN_EXE_FILES)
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

.SECONDARY:
.PHONY: all deps disks run-bios run-uefi test clean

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

$(BUILD)/win/ntdll.dll: user/win/ntdll.c user/win/mone-syscall.h
	@mkdir -p $(dir $@)
	$(CC) $(WIN_DLL_CFLAGS) -shared -fuse-ld=lld -Wl,--entry=DllMainCRTStartup \
	    -Wl,--out-implib,$(BUILD)/win/libntdll.a $< -o $@

$(BUILD)/win/kernel32.dll: user/win/kernel32.c user/win/kernel32.def $(BUILD)/win/ntdll.dll
	@mkdir -p $(dir $@)
	$(CC) $(WIN_DLL_CFLAGS) -shared -fuse-ld=lld -Wl,--entry=DllMainCRTStartup \
	    -Wl,--out-implib,$(BUILD)/win/libkernel32.a user/win/kernel32.c user/win/kernel32.def \
	    -L$(BUILD)/win -lntdll -o $@

# Los .exe se enlazan con las bibliotecas de importación de MinGW, no con las
# de MONE: así son iguales a los que se harían para Windows.
$(BUILD)/win/%.exe: user/win/%.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall -nostdlib -e inicio $< -lkernel32 -o $@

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

# Discos de prueba: uno con tabla MBR y otro con GPT, ambos con FAT32.
disks: $(BUILD)/disco-mbr.img $(BUILD)/disco-gpt.img $(BUILD)/disco-ntfs.img

$(BUILD)/disco-ntfs.img: scripts/make-ntfs-disk.py
	python3 scripts/make-ntfs-disk.py $@

$(BUILD)/disco-%.img: $(DISK_DEPS)
	python3 scripts/make-disk.py $@ $* $(DISK_FILES)

DISK_ARGS = -drive file=$(1),format=raw,if=none,id=disco -device ide-hd,drive=disco,bus=ide.0

run-bios: $(ISO) $(BUILD)/disco-mbr.img
	$(QEMU) -M q35 -m 512M -boot d -cdrom $(ISO) $(call DISK_ARGS,$(BUILD)/disco-mbr.img) -serial stdio

run-uefi: $(ISO) $(BUILD)/disco-gpt.img
	$(QEMU) -M q35 -m 512M -boot d -bios $(OVMF) -cdrom $(ISO) $(call DISK_ARGS,$(BUILD)/disco-gpt.img) -serial stdio

test: $(ISO) disks
	./scripts/test-boot.sh $(ISO) $(OVMF)

clean:
	rm -rf $(BUILD)

# SPDX-License-Identifier: GPL-2.0-or-later
# Construcción de MONE.
#
#   make deps       descarga Limine, limine-protocol y flanterm
#   make wine       compila las DLL de Wine (ntdll, kernel32...) para el disco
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
    -ffreestanding -fno-builtin -fno-stack-check \
    -fstack-protector-strong -mstack-protector-guard=global \
    -fPIE -fno-lto \
    -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
    -mno-red-zone \
    -I kernel/src \
    -I deps/limine-protocol/include \
    -I deps/flanterm/src

# Programas de usuario: se compilan aparte y se incrustan en el kernel.
USER_PROGS := $(shell sed -n 's/^PROGRAM.\([a-z_0-9]*\),.*/\1/p' kernel/src/programs.def)
USER_ELFS  := $(patsubst %,$(BUILD)/user/%.elf,$(USER_PROGS))
# Programas que solo van en el disco de prueba, no dentro del kernel.
DISK_ONLY_PROGS := saludo archivos
# Compatibilidad con Windows: las DLL de Wine (ntdll, kernel32, msvcrt...)
# compiladas con MinGW por scripts/build-wine.sh; el kernel de MONE atiende
# sus llamadas al sistema. Los .exe de prueba se compilan con MinGW (gcc),
# como cualquier programa de Windows.
WINE_VERSION := 11.0
WINE_DIR := $(BUILD)/wine
WINE_DLLS := ntdll kernelbase kernel32 msvcrt ucrtbase apisetschema advapi32 sechost cryptbase
WINE_PROGS := cmd notepad
# DLL propias de MONE (user/sistema/): user32 y gdi32 con las ventanas, y
# shell32, oleaut32, shlwapi, comctl32, comdlg32 y ole32 para los programas,
# y ws2_32 (Winsock) para que usen la red
# (como el Bloc de notas de Wine o el Administrador de archivos de 7-Zip).
MONE_DLLS := user32 gdi32 shell32 oleaut32 shlwapi comctl32 comdlg32 ole32 ws2_32 winhttp wininet
MONE_DLL_FILES := $(patsubst %,$(BUILD)/sistema/%.dll,$(MONE_DLLS))
# 7-Zip de consola (7za.exe): un programa real de Windows para probar MONE.
SEVENZIP_VERSION := 26.00
SEVENZIP_DIR := $(BUILD)/7zip
SEVENZIP_STAMP := $(SEVENZIP_DIR)/VERSION
WINE_NLS := locale l_intl sortdefault c_437 c_850 c_1252 c_20127 normnfc normnfd normnfkc normnfkd normidna
WINE_STAMP := $(WINE_DIR)/VERSION
WIN_EXES := hola vuelve flotante falta holamundo hilos registro hijo padre ventana dibujos seguro internet udp web
WIN_CC   := x86_64-w64-mingw32-gcc
WIN_EXE_FILES := $(patsubst %,$(BUILD)/win/%.exe,$(WIN_EXES))

CERTS_DIR := $(BUILD)/certificados
DISK_FILES := docs/leeme-disco.txt=/leeme.txt \
    $(foreach p,$(USER_PROGS) $(DISK_ONLY_PROGS),$(BUILD)/user/$(p).elf=/programas/$(p).elf) \
    $(foreach d,$(WINE_DLLS),$(WINE_DIR)/$(d).dll=/sistema/$(d).dll) \
    $(foreach p,$(WINE_PROGS),$(WINE_DIR)/$(p).exe=/sistema/$(p).exe) \
    $(foreach d,$(MONE_DLLS),$(BUILD)/sistema/$(d).dll=/sistema/$(d).dll) \
    $(foreach n,$(WINE_NLS),$(WINE_DIR)/nls/$(n).nls=/sistema/nls/$(n).nls) \
    $(SEVENZIP_DIR)/7za.exe=/programas/7za.exe $(SEVENZIP_DIR)/7za-licencia.txt=/programas/7za-licencia.txt \
    $(SEVENZIP_DIR)/fm/7zFM.exe=/programas/7-Zip/7zFM.exe $(SEVENZIP_DIR)/fm/7z.dll=/programas/7-Zip/7z.dll \
    $(SEVENZIP_DIR)/fm/Lang/es.txt=/programas/7-Zip/Lang/es.txt $(SEVENZIP_DIR)/7za-licencia.txt=/programas/7-Zip/License.txt \
    $(foreach e,$(WIN_EXES),$(BUILD)/win/$(e).exe=/programas/$(e).exe) \
    fonts/OFL.txt=/sistema/letra-licencia.txt \
    docs/plan.md="/documentos/plan de MONE.md" $(BUILD)/ejemplo.7z=/documentos/ejemplo.7z \
    $(CERTS_DIR)/mozilla.der=/sistema/certificados/mozilla.der \
    $(CERTS_DIR)/prueba/pruebas.der=/sistema/certificados/pruebas.der
DISK_DEPS := docs/leeme-disco.txt docs/plan.md fonts/OFL.txt scripts/make-disk.py $(BUILD)/ejemplo.7z \
    $(CERTS_DIR)/mozilla.der $(CERTS_DIR)/prueba/pruebas.der \
    $(patsubst %,$(BUILD)/user/%.elf,$(USER_PROGS) $(DISK_ONLY_PROGS)) \
    $(WINE_STAMP) $(WIN_EXE_FILES) $(MONE_DLL_FILES) $(SEVENZIP_STAMP)
USER_CFLAGS := \
    --target=x86_64-unknown-elf -std=c17 -O2 -Wall -Wextra \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
    -mno-red-zone -I user

# El kernel es "independiente de la posición" (PIE): Limine lo carga en una
# dirección al azar en cada arranque (KASLR, ver limine.conf).
LDFLAGS := -nostdlib -pie --no-dynamic-linker -z text -z max-page-size=0x1000 --gc-sections -T kernel/linker.ld

SRCS := \
    $(wildcard kernel/src/*.c) \
    deps/flanterm/src/flanterm.c \
    deps/flanterm/src/flanterm_backends/fb.c
ASMS := $(wildcard kernel/src/*.S)
OBJS := $(patsubst %.c,$(BUILD)/obj/%.o,$(SRCS)) $(patsubst %.S,$(BUILD)/obj/%.o,$(ASMS)) \
        $(BUILD)/obj/programs-data.o $(BUILD)/obj/gen/font.o $(BUILD)/obj/gen/letra-kernel.o

.SECONDARY:
.PHONY: all deps disks wine 7zip run-bios run-uefi test prueba-cripto prueba-red clean

all: $(ISO)

deps:
	./scripts/get-deps.sh

$(BUILD)/obj/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# Letra de 8x16 puntos del escritorio, sacada de flanterm.
$(BUILD)/gen/font.c: deps/flanterm/src/flanterm_backends/fb.c scripts/gen-font.py
	@mkdir -p $(dir $@)
	python3 scripts/gen-font.py $< $@

$(BUILD)/obj/gen/font.o: $(BUILD)/gen/font.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# MONE Letra ya dibujada: tamaños para el escritorio (kernel) y para gdi32.dll.
LETRA_R := fonts/MONELetra-Regular.ttf
LETRA_B := fonts/MONELetra-Bold.ttf

$(BUILD)/gen/letra-kernel.c: $(LETRA_R) $(LETRA_B) scripts/hacer-letra.py
	@mkdir -p $(dir $@)
	python3 scripts/hacer-letra.py $@ letra_r14=$(LETRA_R):14 letra_b14=$(LETRA_B):14 letra_b28=$(LETRA_B):28

$(BUILD)/gen/letra-gdi.c: $(LETRA_R) $(LETRA_B) scripts/hacer-letra.py
	@mkdir -p $(dir $@)
	python3 scripts/hacer-letra.py $@ letra_r12=$(LETRA_R):12 letra_r14=$(LETRA_R):14 letra_r18=$(LETRA_R):18 \
	    letra_r24=$(LETRA_R):24 letra_b12=$(LETRA_B):12 letra_b14=$(LETRA_B):14 letra_b18=$(LETRA_B):18 \
	    letra_b24=$(LETRA_B):24

$(BUILD)/obj/gen/letra-kernel.o: $(BUILD)/gen/letra-kernel.c kernel/src/letra.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Ikernel/src -c $< -o $@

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

$(WINE_STAMP): scripts/build-wine.sh $(wildcard scripts/wine-parches/*.patch)
	./scripts/build-wine.sh $(WINE_VERSION) $(WINE_DIR)

wine: $(WINE_STAMP)

$(SEVENZIP_STAMP): scripts/get-7zip.sh
	./scripts/get-7zip.sh $(SEVENZIP_VERSION) $(SEVENZIP_DIR)

7zip: $(SEVENZIP_STAMP)

# Un archivo comprimido de ejemplo para abrir con el Administrador de
# archivos de 7-Zip: el plan y el leeme, en una carpeta "ejemplo".
$(BUILD)/ejemplo.7z: docs/plan.md docs/leeme-disco.txt
	@mkdir -p $(BUILD)/ejemplo-tmp/ejemplo
	cp docs/plan.md $(BUILD)/ejemplo-tmp/ejemplo/plan.md
	cp docs/leeme-disco.txt $(BUILD)/ejemplo-tmp/ejemplo/leeme.txt
	rm -f $@
	cd $(BUILD)/ejemplo-tmp && 7z a -bd ../ejemplo.7z ejemplo >/dev/null
	rm -rf $(BUILD)/ejemplo-tmp

# gdi32 lleva la letra de 8x16 puntos; user32 tiene las ventanas en
# ventanas.c y usa funciones propias de la gdi32 de MONE.
MONE_DLL_CFLAGS := -O2 -Wall -Wextra -Ikernel/src -Iuser/sistema -shared -nostdlib -e DllMain

$(BUILD)/sistema/gdi32.dll: user/sistema/gdi32.c user/sistema/gdi32.def user/sistema/gdi_mone.h kernel/src/cp437.h kernel/src/letra.h $(BUILD)/gen/font.c $(BUILD)/gen/letra-gdi.c
	@mkdir -p $(dir $@)
	$(WIN_CC) $(MONE_DLL_CFLAGS) user/sistema/gdi32.c $(BUILD)/gen/font.c $(BUILD)/gen/letra-gdi.c user/sistema/gdi32.def -lkernel32 -o $@
	x86_64-w64-mingw32-strip $@

$(BUILD)/sistema/libgdi32mone.a: user/sistema/gdi32.def
	@mkdir -p $(dir $@)
	x86_64-w64-mingw32-dlltool -d $< -l $@

$(BUILD)/sistema/user32.dll: user/sistema/user32.c user/sistema/ventanas.c user/sistema/menus.c user/sistema/dialogos.c user/sistema/edicion.c user/sistema/portapapeles.c user/sistema/otros.c user/sistema/user32_int.h user/sistema/user32.def user/sistema/gdi_mone.h kernel/src/moneui.h $(BUILD)/sistema/libgdi32mone.a
	@mkdir -p $(dir $@)
	$(WIN_CC) $(MONE_DLL_CFLAGS) user/sistema/user32.c user/sistema/ventanas.c user/sistema/menus.c user/sistema/dialogos.c user/sistema/edicion.c user/sistema/portapapeles.c user/sistema/otros.c user/sistema/user32.def $(BUILD)/sistema/libgdi32mone.a -lkernel32 -o $@
	x86_64-w64-mingw32-strip $@

# Las demás DLL propias se enlazan sin biblioteca de C, con kernel32 y lo
# que pida cada una.
DLL_LIBS_shell32 := -luser32 -lgdi32 -lcomctl32
DLL_LIBS_shlwapi := -luser32 -ladvapi32
DLL_LIBS_ole32 := -luser32
DLL_LIBS_comctl32 := -luser32 $(BUILD)/sistema/libgdi32mone.a
DLL_LIBS_comdlg32 := -luser32 $(BUILD)/sistema/libgdi32mone.a -lshlwapi
# comctl32 tiene varios archivos: los controles van aparte.
COMCTL32_SRCS := user/sistema/comctl32.c user/sistema/lista.c user/sistema/barras.c user/sistema/imagenes.c
$(BUILD)/sistema/comctl32.dll: $(COMCTL32_SRCS) user/sistema/comctl32_int.h user/sistema/comctl32.def user/sistema/gdi_mone.h user/sistema/minic.h
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall -Wextra -Ikernel/src -Iuser/sistema -shared -nostdlib -e DllMain $(COMCTL32_SRCS) user/sistema/comctl32.def $(DLL_LIBS_comctl32) -lkernel32 -o $@
	x86_64-w64-mingw32-strip $@
$(BUILD)/sistema/comctl32.dll $(BUILD)/sistema/comdlg32.dll: $(BUILD)/sistema/libgdi32mone.a
$(BUILD)/sistema/ws2_32.dll: kernel/src/monenet.h
# winhttp y wininet (HTTP y HTTPS) comparten httpcore.h y usan MoneSocketTls
# de ws2_32, que no está en la biblioteca de MinGW: se hace una propia.
$(BUILD)/sistema/libws2_32mone.a: user/sistema/ws2_32.def
	@mkdir -p $(dir $@)
	x86_64-w64-mingw32-dlltool -d $< -l $@
DLL_LIBS_winhttp := $(BUILD)/sistema/libws2_32mone.a
DLL_LIBS_wininet := $(BUILD)/sistema/libws2_32mone.a
$(BUILD)/sistema/winhttp.dll $(BUILD)/sistema/wininet.dll: user/sistema/httpcore.h user/sistema/minic.h kernel/src/monenet.h $(BUILD)/sistema/libws2_32mone.a
$(BUILD)/sistema/%.dll: user/sistema/%.c user/sistema/%.def
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall -Wextra -Ikernel/src -Iuser/sistema -shared -nostdlib -e DllMain $< user/sistema/$*.def $(DLL_LIBS_$*) -lkernel32 -o $@
	x86_64-w64-mingw32-strip $@

# Los .exe se enlazan con las bibliotecas de importación de MinGW: así son
# iguales a los que se harían para Windows. hola, vuelve y flotante no usan
# la biblioteca de C (empiezan en "inicio"); holamundo, hilos, registro, hijo, padre y seguro son programas
# de C normales, con printf de msvcrt.dll.
$(BUILD)/win/holamundo.exe $(BUILD)/win/hilos.exe $(BUILD)/win/registro.exe $(BUILD)/win/hijo.exe $(BUILD)/win/padre.exe $(BUILD)/win/seguro.exe: $(BUILD)/win/%.exe: user/win/%.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall $< -o $@

# internet.exe y udp.exe usan la red con Winsock (ws2_32.dll).
$(BUILD)/win/internet.exe $(BUILD)/win/udp.exe: $(BUILD)/win/%.exe: user/win/%.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall $< -lws2_32 -o $@

# web.exe baja páginas con WinHTTP y WinINet (HTTP y HTTPS).
$(BUILD)/win/web.exe: user/win/web.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall $< -lwinhttp -lwininet -o $@

# ventana.exe es un programa de Windows con ventana (gcc -mwindows).
$(BUILD)/win/ventana.exe: user/win/ventana.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -Wall -municode -mwindows $< -o $@

# dibujos.exe lleva recursos (.rc): menú, cuadro de diálogo e imágenes BMP
# hechas por scripts/hacer-bmp.py.
$(BUILD)/win/dibujos.exe: user/win/dibujos.c user/win/dibujos.rc user/win/dibujos.h scripts/hacer-bmp.py
	@mkdir -p $(BUILD)/win/dibujos
	python3 scripts/hacer-bmp.py $(BUILD)/win/dibujos
	x86_64-w64-mingw32-windres -Iuser/win -I$(BUILD)/win/dibujos user/win/dibujos.rc -O coff -o $(BUILD)/win/dibujos/recursos.o
	$(WIN_CC) -O2 -Wall -Iuser/win -municode -mwindows $< $(BUILD)/win/dibujos/recursos.o -o $@

# falta.exe usa una función que no existe en kernel32.dll, para comprobar
# que MONE lo explica en lugar de fallar.
$(BUILD)/win/falta.exe: user/win/falta.c user/win/falta.def
	@mkdir -p $(dir $@)
	x86_64-w64-mingw32-dlltool -d user/win/falta.def -l $(BUILD)/win/libfalta.a
	$(WIN_CC) -O2 -Wall -nostdlib -e inicio $< $(BUILD)/win/libfalta.a -lkernel32 -o $@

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

# HTTPS: las autoridades de confianza (la lista de Mozilla que trae el
# paquete ca-certificates) y, solo para los discos de prueba, autoridades y
# certificados de prueba (scripts/hacer-certificados.py; los usa
# scripts/servidor-https.py en make test).
CA_BUNDLE ?= /etc/ssl/certs/ca-certificates.crt
$(CERTS_DIR)/mozilla.der: scripts/hacer-raices.py
	@mkdir -p $(dir $@)
	python3 scripts/hacer-raices.py $(CA_BUNDLE) $@

$(CERTS_DIR)/prueba/pruebas.der: scripts/hacer-certificados.py
	python3 scripts/hacer-certificados.py $(dir $@)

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

# El cifrado del kernel (TLS, certificados, firmas) probado en Linux con
# AddressSanitizer y comparado con la biblioteca cryptography de Python.
prueba-cripto:
	python3 pruebas/cripto/prueba.py $(BUILD)/prueba-cripto

# El controlador RTL8111/8168 (QEMU no emula esa tarjeta) contra una
# tarjeta falsa, el wifi contra un punto de acceso falso (pruebas/red/ap.py)
# y el archivo de redes wifi guardadas,
# con AddressSanitizer. Se copia el .c para que tome los
# encabezados de mentira de pruebas/red/stubs.
prueba-red:
	@mkdir -p $(BUILD)/prueba-red
	cp kernel/src/rtl8168.c $(BUILD)/prueba-red/rtl8168-copia.c
	cc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Ipruebas/red/stubs -I$(BUILD)/prueba-red pruebas/red/rtl8168.c -o $(BUILD)/prueba-red/rtl8168
	$(BUILD)/prueba-red/rtl8168
	cp kernel/src/wifi.c $(BUILD)/prueba-red/wifi-copia.c
	cc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Ipruebas/red/stubs -I$(BUILD)/prueba-red -Ikernel/src pruebas/red/wifi.c \
	    kernel/src/wpa.c kernel/src/aead.c kernel/src/crypto.c -o $(BUILD)/prueba-red/wifi
	python3 pruebas/red/ap.py $(BUILD)/prueba-red/wifi
	cc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -Ikernel/src pruebas/red/wifisave.c kernel/src/wifisave.c -o $(BUILD)/prueba-red/wifisave
	$(BUILD)/prueba-red/wifisave

test: $(ISO) disks
	./scripts/test-boot.sh $(ISO) $(OVMF)

clean:
	rm -rf $(BUILD)

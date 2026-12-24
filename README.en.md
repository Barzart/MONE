<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo/mone-coral-oscuro.svg">
    <img src="docs/logo/mone-coral-claro.svg" alt="MONE" width="360">
  </picture>
</p>

# MONE

*[Español](README.md) · English*

MONE is a free, community operating system written from scratch. Its goal is to run Windows programs on both old and new PCs. MONE looks familiar to Windows users, but it is its own system and is not related to Microsoft Windows.

MONE has two main languages, Spanish and English, at the same level: when you install it or sign in for the first time, it asks which one to use. The project documentation is written in both languages.

The full plan (architecture, stages, tools, license and comparison with ReactOS and Wine) is in [docs/plan.md](docs/plan.md) (in Spanish for now).

## Status

- **Milestone 1:** the kernel boots with the Limine bootloader on both BIOS and UEFI.
- **Stage 3 (basic kernel):**
  - Processor tables (GDT, TSS, IDT) and exceptions with error reports.
  - Physical memory, its own page tables and a kernel heap (`kmalloc`).
  - ACPI, local and I/O APIC, a 100 Hz timer and a PS/2 keyboard with the Latin American layout.
  - Threads and a preemptive round-robin scheduler with 10 ms slices.
  - User-mode processes, each with its own address space, loaded from ELF executables.
  - System calls (`exit`, `write`, `sleep`, `getpid`, `yield`, `uptime`).
  - If a program crashes, MONE stops it and keeps running.
  - Command console: `ayuda` (help), `programas`, `ejecutar` (run), `esperar` (run and wait), `ps`, `memoria`, `tiempo`, `eco`, `limpiar`.

- **Stage 4 (disks and files), part 1:**
  - PCI bus device discovery.
  - SATA (AHCI) disk driver that reads and writes sectors.
  - MBR and GPT partitions.
  - FAT12/16/32 reading with long names and accents.
  - Programs loaded from disk (`/programas/*.elf`).
  - New commands: `discos`, `pci`, `dir [path]`, `leer <file>`.

- **Stage 4 (disks and files), part 2 (stage complete):**
  - FAT12/16/32 writing: create, write, delete, move and rename files and folders, with long names.
  - NVMe disk driver.
  - NTFS (the Windows file system) reading, including heavily fragmented files and large folders. Other disks appear under `/discos/<name>`.
  - System calls so programs can open, read, write and delete files.
  - PC clock (file dates and times).
  - New commands: `escribir`, `agregar`, `copiar`, `mover`, `borrar`, `carpeta`, `espacio`, `suma`, `fecha`.

- **Milestone 2: first Windows .exe.**
  - Windows program loader (64-bit PE, `.exe` and `.dll`): sections, relocations, imports by name and ordinal, and forwarded functions.
  - MONE's own minimal `ntdll.dll` and `kernel32.dll` in `/sistema/` on disk. They were replaced by Wine's in stage 6.
  - Thread (TEB) and process (PEB) blocks in `gs`, as Windows programs expect.
  - SSE registers saved on every program switch.
  - `hola.exe`, built with MinGW just like a Windows program, writes to the MONE console: `esperar hola.exe`.
  - If a program uses a function MONE does not have yet, MONE names it instead of crashing.

- **Stage 6, part 1: Windows programs with Wine's DLLs.**
  - MONE uses the Windows DLLs of the Wine 11.0 project (`ntdll`, `kernelbase`, `kernel32`, `msvcrt`, `ucrtbase`, and from part 2 on `advapi32` and `sechost`) without changes. On Linux, Wine's `ntdll` talks to a Linux-side part of Wine; on MONE the kernel itself plays that role and serves the Windows system calls (more than 100 so far).
  - The kernel creates Windows processes the way Wine does: process, thread, stack, parameters, environment, shared memory with the time (`KUSER_SHARED_DATA`) and the API set map (`apisetschema`).
  - Windows virtual memory (reserve, commit, protect, query), sections and mapped files, disk files and folders with `C:\` paths, the Windows console, events, mutexes, semaphores and waits.
  - Program faults (for example, an invalid memory access) reach the program as Windows exceptions, so it can catch them with `try`/`except`.
  - Mexican Spanish (es-MX) locale with Wine's language tables.
  - `holamundo.exe`, a normal C program built with MinGW: uses `printf`, arguments, dynamic memory, creates, reads and deletes a file, and asks for the time: `esperar holamundo.exe`.
  - Clear messages when something is missing.
  - New command: `rastreo` shows every Windows system call and its result (to diagnose programs that do not work).

- **Stage 6, part 2: threads and registry.**
  - Windows programs can have several threads: `CreateThread`, suspended threads (`ResumeThread`), ending a thread or the whole program with its threads, critical sections, events and waits that wake up immediately.
  - In-memory Windows registry (`RegCreateKey`, `RegSetValue`, `RegQueryValue`, enumerate and delete), shared by all programs while the PC is on. Wine's `advapi32` and `sechost` were added.
  - Test programs: `hilos.exe` (4 threads adding at once, TLS, a suspended thread) and `registro.exe`.
  - The `ps` command shows suspended threads.

- **Stage 6, part 3: a program starts other programs.**
  - `CreateProcess` works: the child gets its command line, its folder, the parent's environment variables and, if asked, its input and output (for example, a file).
  - The parent waits for the child and reads its exit code, can create it suspended and start it later, and can end it (`TerminateProcess`).
  - Test programs: `padre.exe` and `hijo.exe`.
  - As a safeguard, at most 64 programs can be open at once.

- **Stage 6, part 4: real console programs.**
  - Wine's `cmd.exe` console runs on MONE, alone or with arguments: `esperar cmd.exe` opens the Windows command prompt (`dir`, `cd`, `echo`, `set`, `type`, `ver`, redirection to files, `&&`) and `esperar cmd.exe /c dir C:\programas` runs a single command.
  - 64-bit 7-Zip 26.00 (`7za.exe`, the official unmodified program) compresses, tests and extracts `.7z` archives, also when started from `cmd`, which finds it through `PATH`.
  - MONE's own minimal `user32.dll`, `shell32.dll` and `oleaut32.dll` (in `user/sistema/`), with only what these console programs use. They will be replaced by Wine's full versions once MONE has windows. Wine's `cryptbase.dll` was also added.
  - Kernel random number generator (ChaCha20), seeded by the processor (RDRAND/RDSEED) and by interrupt timing. Programs that ask for secure random numbers use it, and so does the secret Windows uses to protect pointers (`ProcessCookie`).
  - The `ejecutar` and `esperar` commands pass arguments to Windows programs and also look for `.exe` files in `/sistema/`.
  - Fixes: 32-bit console lengths arrived with garbage (extra memory was printed on screen), Windows wildcards in file names (`7za.*`), changing a file's size, and line reading with completion.

- **Stage 7, part 1: desktop, windows and mouse.**
  - PS/2 mouse driver with wheel support (USB mice also work when the PC presents them as PS/2). No click is lost even when the screen is slow to draw.
  - MONE's own in-memory drawing: colors, transparency, gradients, rounded corners, shadows and text with accents.
  - The `escritorio` command opens the desktop in the style of the approved design: a top bar pinned to the edge (logo, current desktop, ES/EN language and clock) and a dock at the bottom with the M button and one icon per window. `texto` goes back to the text screen.
  - Windows can be dragged with the mouse, brought to the front with a click and hidden with the red and yellow buttons. The dock shows them again.
  - The MONE console lives in a window: commands, `cmd.exe` and 7-Zip work there. The keyboard only types into it when it is in front.
  - "Acerca de MONE" (screen, memory, processors) and "Bienvenida" (welcome) windows.
  - The automatic test opens the desktop, drags a window with the mouse, brings the console to the front with a click and returns to text mode.
  - For now the clock shows the PC's time (UTC).

- **Stage 7, part 2: Windows programs with windows.**
  - Windows programs now open their own windows on the MONE desktop. `ventana.exe` (built with MinGW exactly as for Windows) shows text, shapes, a text box and two buttons.
  - MONE's own `user32.dll` with windows: classes, messages (`GetMessage`, `DispatchMessage`, `PostQuitMessage`), painting (`BeginPaint`, `InvalidateRect`), timers, mouse and keyboard, and the Button, Check box, Static and Edit controls. `MessageBox` now opens a real dialog with its buttons.
  - MONE's own `gdi32.dll`: brushes, pens, text with accents, rectangles, ellipses, lines and pixels.
  - The kernel keeps each window's image, sends each program the mouse and keyboard input for its window, and closes its windows when the program ends. The first program with a window opens the desktop by itself.
  - Security: a program can only touch its own windows (8 at most), cannot take the front position or the keyboard away from another window, and the kernel checks every size and address it receives.
  - The automatic test opens `ventana.exe`, types a name, presses "Saludar" (which changes the title) and "Cerrar".

- **Stage 7, part 3: resizing, menus, dialogs and images.**
  - Windows can be resized by dragging the bottom-right corner, and the green button enlarges them to the whole desktop (another click restores them). The program receives `WM_SIZE` and repaints.
  - Menus: the window's menu bar, lists with submenus, check marks (✓ and radio), disabled items, `TrackPopupMenu` for pop-up menus, and menus from program resources (`LoadMenu`).
  - Dialogs from resources (`DialogBoxParam`, `CreateDialogParam`, `EndDialog`), with Tab, Enter and Esc, plus the List box, Combo box, Radio button and Group box controls.
  - BMP images (1, 4, 8, 24 and 32 bits) from resources or a file (`LoadBitmap`, `LoadImage`), and in `gdi32.dll` memory drawing (`CreateCompatibleDC`, `CreateDIBSection`), `BitBlt`, `StretchBlt` and `StretchDIBits`.
  - `dibujos.exe` is the test program: it has a menu, a dialog and images as resources (`.rc`), just like a classic Windows program.
  - Security: the kernel limits the size and position a program asks for, frameless windows (menus, lists) cannot cover the top bar, and images and dialog templates are read checking every size.
  - The automatic test resizes `dibujos.exe`, opens its menu, opens the dialog and presses OK, enlarges it with the green button and closes it with the red one. The program also checks the colors of its images.

- **MONE Letra, the system font.**
  - MONE has its own font, "MONE Letra": a blend of Liberation Sans (Arial-like) and Liberation Serif (Times New Roman-like), regular and bold. It lives in `fonts/`, under the SIL Open Font License 1.1.
  - At build time, `scripts/hacer-letra.py` turns it into pre-rendered, anti-aliased glyphs in several sizes.
  - The desktop uses it in the top bar, window titles, clock, dock and "Acerca de".
  - Windows programs use it too: `gdi32.dll` draws and measures text with it (`GetTextExtentPoint32`, `GetTextMetrics`, `DrawText`), and `CreateFont` picks size and weight. Fixed-width fonts (Courier, Consolas) and the console keep the 8x16 font.

- **Notepad runs on MONE.**
  - Wine's Notepad (`notepad.exe`) opens in Spanish: you can type, copy and paste, find and replace, change the font, and open and save files.
  - Full keyboard for programs: arrows, Home, End, Delete, Page Up, Page Down, and shortcuts with Ctrl and Option (Alt), such as Ctrl+S or Ctrl+C (`TranslateAccelerator`, `GetKeyState`).
  - A system clipboard shared between programs (`OpenClipboard`, `SetClipboardData`, `GetClipboardData`), up to 4 MiB.
  - A full text box (`Edit`): multiple lines, word wrap, mouse and keyboard selection, scroll bars, undo and the `EM_*` messages.
  - New DLLs of MONE's own: `comdlg32.dll` with the Open, Save As, Find, Replace and Font dialogs (no printing yet: MONE says there are no printers yet), `comctl32.dll` with the status bar, and `shlwapi.dll` with string and path functions.
  - Wine is now built with its translations (`gettext`), so its programs show up in Spanish.
  - A small fix to Wine's Notepad (`scripts/wine-parches/`): "Replace All" never stopped once the text was no longer found.
  - The automatic test opens Notepad, types, copies and pastes, saves with Ctrl+S in "Save As", closes it with the red button and checks the saved file.

- **7-Zip's File Manager runs on MONE.**
  - It is the first real windowed program from another vendor: `7zFM.exe` from 7-Zip 26.00 (downloaded from 7-zip.org with a pinned SHA-256, in `/programas/7-Zip/`), in Spanish with its language file.
  - It shows drive C:, browses folders, opens `.7z` archives and extracts them with its "Copy" dialog. The disk ships `/documentos/ejemplo.7z` to try it.
  - New pieces in `comctl32.dll`: the list with columns (`SysListView32`, with header, sorting, selection and keyboard), the toolbar, the rebar, the combo box with icons (`ComboBoxEx32`) and image lists (`ImageList_*`).
  - `shell32.dll` provides file, folder and drive icons (`SHGetFileInfo`) and special folders; new minimal `ole32.dll`.
  - `user32.dll`: extended menus (`MENUEX`), double click, right-click menus, `SystemParametersInfo`, `WindowFromPoint`, editable drop-down combo boxes and text cut with "..." when it does not fit.
  - The kernel reports which drives exist (`NtQueryDirectoryObject`), so `GetLogicalDrives` finds C:.
  - The automatic test opens `ejemplo.7z` in the file manager, extracts everything with F5, closes it with the red button and checks the extracted file.

- **Stage 7b, part 1: memory protection.** So that attacking MONE is hard even when a program or the kernel has a bug.
  - The processor watches the kernel: with **SMEP** the kernel never runs a program's code, with **SMAP** it cannot read or write a program's memory except in the checked copies, and with **UMIP** programs cannot see where the kernel's tables are. They turn on by themselves when the processor has them (almost every PC since 2014).
  - **Random addresses (ASLR):** every `.exe` and `.dll` that allows it goes to a different address on each run, and so do programs' stacks and memory. The kernel also goes to a random address on every boot (**KASLR**). An attacker does not know where the thing they want to attack is.
  - **Protected stack:** the kernel is built with a secret value on the stack of each function; if an overflow overwrites it, MONE stops before the attacker takes control.
  - The kernel never uses a program's pointer directly anymore: data goes through a kernel buffer (before, a program with two threads could crash the system).
  - **Protected `/sistema`:** no program, and not the console either, can create, change, delete or rename anything in `/sistema` (the DLLs, `cmd.exe`, the font), nor reach it with tricks such as `/programas/../sistema`. Reading is allowed.
  - New `seguridad` command: shows which protections are active.
  - The automatic test runs `seguro.exe` twice: it checks that it cannot touch `/sistema` and that the program and `kernel32.dll` land at different addresses each time. Two of the test configurations use a processor with SMEP, SMAP and UMIP.
  - `SECURITY.md` explains how to report a security bug privately.

- **Stage 7b, part 2: users with passwords.**
  - The first time MONE boots with a disk it asks you to create your user, who will be the administrator. After that, every boot asks for user name and password. Without a disk you enter as a guest (there is nothing to save).
  - Passwords are never stored: MONE stores a fingerprint made with PBKDF2-SHA-256 (200,000 rounds and a random salt) in `/configuracion/usuarios.txt`. No program or user can read that file, only the kernel.
  - After each wrong password you have to wait longer (1, 2, 4... up to 30 seconds), and the response time does not reveal whether the user exists.
  - Each user has a folder `/usuarios/<name>` that other users cannot enter. Only administrators install into `/programas` and create or delete users.
  - The programs you open are yours: they have your permissions, and Windows programs see your name in `USERNAME` and your folder in `USERPROFILE`.
  - New commands: `quien`, `usuarios`, `usuario-nuevo <name> [admin]`, `borrar-usuario <name>`, `contrasena` and `salir`.
  - The automatic test creates the administrator, creates "ana", tries a wrong password, logs in as ana and checks she cannot read the user list (not even with `cmd.exe`), enter someone else's folder or install programs.

- **Stage 7b, part 3: isolated apps.**
  - `aislado <program>` opens a program in a "box": it can only read `/sistema` and its own folder (for example `/programas/7-Zip`), and can only write to your personal folder and `/temp`. It does not see your other files, other users' files or the rest of the disk.
  - Programs opened by an isolated program are isolated too.
  - In the Windows registry, an isolated app can only change the user's part (`HKEY_CURRENT_USER`), not the machine part that all programs share.
  - Programs were already separated from each other: each one has its own memory and can only open its own child processes.
  - `ps` shows which user each program belongs to and whether it is isolated.
  - The automatic test opens an isolated `cmd.exe` and checks that it cannot read or write a file in the root folder, but can write in the user's folder.

- **Stage 7b, part 4: remaining security and stability items.**
  - Clipboard: an isolated app can only read it while its window is in front (when you paste into it), so it cannot spy on what you copy in other programs.
  - A large frameless window (more than a quarter of the screen) shows up in the dock and can be hidden: a program can no longer cover the desktop with a window that cannot be removed.
  - Windows programs' waits no longer check every 10 ms: the thread sleeps until something changes (an event, a mutex, a child that ends) or the deadline passes. It uses less CPU and responds right away.
  - A mutex whose owner thread ends becomes free and "abandoned", as in Windows. Before, it kept a pointer to a thread that was already freed.
  - Kernel memory (pages and heap) now has a lock: a thread switch right in the middle can no longer hand out the same memory twice. It also prepares for using several processors.
  - Still pending for later: letting several threads of the same Windows program make kernel calls at the same time (today they go one at a time per program, which is safer but slower).

- **Network, part 1: cable, IP address and ping.** MONE connects to the network by cable.
  - Driver for Intel PRO/1000 cards (**e1000**: the 82540EM found in QEMU, VirtualBox and VMware, and other desktop cards) and **e1000e** (82574L and 82583V).
  - MONE's own network stack: Ethernet, ARP, IPv4, ICMP (ping) and UDP.
  - **DHCP**: when the cable is connected, MONE asks the home router for an address and learns the gateway and the DNS servers. It renews the lease by itself halfway through.
  - New commands: `red` (cards, IP address, DNS and packets) and `ping <ip>`.
  - Security: everything that comes from the network is treated as hostile. Headers are measured before they are read, checksums are verified, IP fragments, packets pretending to come from MONE and echoes to the broadcast address are dropped, ping replies are limited (50 per second), and the ARP table does not let a forged reply change the router's address (against "ARP poisoning").
  - The automatic test uses the e1000 and the e1000e: it gets an address by DHCP and pings the gateway. Another test connects MONE to a fake router (`scripts/red-hostil.py`) that sends it fake DHCP offers, broken packets, a ping flood and forged ARP replies: MONE must withstand all of it and keep working.

- **Network, part 2: names (DNS), connections (TCP) and downloads.**
  - **DNS**: MONE turns names like `example.com` into addresses by asking the servers given by DHCP, and keeps the answers for a while (at most 1 hour).
  - **TCP**: MONE opens connections to other computers, resending what gets lost and with flow control (64 KiB window). Outgoing connections only: MONE still listens on no port.
  - New commands: `dns <name>`, `descargar http://... [file]` (without a file it shows the text) and `conexiones`. `ping` also accepts names. HTTPS (encryption) comes later with TLS.
  - DNS security: each query leaves from a random port with a random number; an answer is only believed if it comes from the server that was asked, with that number, the same question and addresses for the name asked. Names are read with limits (against loops and cut packets).
  - TCP security: random initial number and port; a RST only closes the connection if it carries the exact number (RFC 5961), a SYN does not reset it and out-of-order data is dropped. The `descargar` address is checked so nobody can sneak fake headers in.
  - The automatic test downloads from a test web server (`scripts/servidor-http.py`) a text, a redirect and 1 MiB checked with its CRC32. The fake router now also sends forged DNS answers and attacks the TCP connection with RST, SYN and fake data during a download.

- **Network, part 3: Winsock, the internet for Windows programs.**
  - MONE's own `ws2_32.dll`: `WSAStartup`, `socket`, `connect`, `send`, `recv`, `select`, `shutdown`, `closesocket`, `getaddrinfo`, `gethostbyname`, `inet_ntop` and the other basic functions. The kernel does the work with its network stack (`MNET_*` calls, see `kernel/src/monenet.h`).
  - For now outgoing TCP and IPv4: programs can connect to servers, but cannot yet accept connections from outside (`listen` and `accept` say no) or use UDP.
  - Security: each program has its own sockets (it cannot use another's), data always goes through a kernel buffer, connections close by themselves when the program ends, and **isolated apps have no network**.
  - Test program `internet.exe`: downloads a page with Winsock like any Windows program would. The automatic test runs it normally (it downloads) and isolated (Windows tells it "no permission", error 10013).
  - Next: more cards (virtio-net, Realtek), UDP, firewall, TLS for `https://` and Wi-Fi.

- **Network, part 4: more network cards.**
  - **virtio-net** (1.x specification): the card of QEMU/KVM, Proxmox and many clouds. MONE reads its configuration structures from the PCI capabilities and uses two queues (receive and send).
  - **Realtek RTL8139** (and the D-Link and Accton cards with the same chip): very common in PCs from the 2000s, good for "old PC mode". Its memory is taken below 4 GiB, because the card does not understand higher addresses.
  - What each card hands over is measured before it is copied; if the RTL8139 ring looks broken, it is restarted.
  - The automatic test now uses a different card in each configuration: e1000, e1000e, virtio-net and RTL8139, all with DHCP, ping, downloads and Winsock.
  - Next: the modern Realtek (RTL8111/8168, the most common in today's PCs), firewall, UDP for programs, TLS for `https://` and Wi-Fi.
- **Network, part 5: UDP for programs and a firewall.**
  - **UDP in Winsock**: Windows programs can now use `sendto`, `recvfrom`, `connect`, `send`, `recv` and `select` with UDP sockets (network games, calls, their own DNS...). Each socket receives on a random port; a fixed port cannot be requested yet, so programs still cannot act as servers.
  - A UDP socket only receives what is addressed to MONE (no broadcasts) and, if the program used `connect`, only what that address and port send. If the program does not read, extra datagrams are dropped (up to 16 can wait).
  - **Per-program firewall**: `cortafuegos` shows the programs without network; `cortafuegos bloquear <program>` and `cortafuegos permitir <program>` (administrators only) take the network away or give it back. Blocking cuts the connections the program already had open right away.
  - Programs opened by a blocked program also have no network, so it cannot get around the rule by starting a copy of itself under another name.
  - The rules are saved in `/configuracion/cortafuegos.txt`, which only the system can read or change: no program can unblock itself.
  - Test program `udp.exe`: talks UDP to an echo server (`scripts/eco-udp.py`) and checks that a datagram from another port does not get into a connected socket. The automatic test also blocks `internet.exe` with the firewall (Windows tells it "no permission") and allows it again.
  - Next: TLS for `https://`, the modern Realtek (RTL8111/8168) and Wi-Fi.
- **Network, part 6: HTTPS (secure connections).**
  - `descargar https://...` works: MONE speaks **TLS 1.3**, the encryption of secure web pages, written from scratch in the kernel: X25519 key agreement, ChaCha20-Poly1305 or AES-128-GCM encryption, and RSA (2048 to 4096 bits) and ECDSA (P-256 and P-384) signatures.
  - **The server certificate is always checked**: that a trusted authority signed it, that it is valid now, that it belongs to the site you asked for, and that every intermediate authority is really allowed to sign. If anything is wrong, nothing is downloaded and MONE explains why in plain words ("the certificate belongs to another site", "it has expired"...).
  - The trusted authorities are Mozilla's list (the same one Firefox and Linux use), in `/sistema/certificados`, which nobody can change while MONE runs.
  - TLS 1.3 only: servers that only speak TLS 1.2 or older are refused with a clear message (few are left). No session resumption or 0-RTT either: less code, fewer attacks.
  - The encryption uses no tables or branches that depend on the key (so it cannot be guessed by measuring time). That makes AES slow without help from the processor, so MONE prefers ChaCha20.
  - Tests: `make prueba-cripto` builds the same kernel code on Linux with AddressSanitizer and compares it with Python's `cryptography` library (test vectors, about 150 signatures, good and bad certificate chains, 9,000 randomly altered certificates and real TLS connections). The boot test downloads over HTTPS (1 MiB too) and checks that expired certificates, certificates for another site, from an unknown authority or signed by a non-authority, and TLS 1.2 servers are refused.
- **Network, part 7: HTTPS for Windows programs.**
  - MONE's own `winhttp.dll` and `wininet.dll`: what Windows programs use to download pages (installers, updates, games...). WinHTTP: `WinHttpOpen`, `WinHttpConnect`, `WinHttpOpenRequest`, `WinHttpSendRequest`, `WinHttpReceiveResponse`, `WinHttpQueryHeaders`, `WinHttpReadData`, `WinHttpCrackUrl` and more. WinINet: `InternetOpenUrl`, `InternetReadFile`, `HttpOpenRequest`, `HttpSendRequest`, `HttpQueryInfo` and more (A and W).
  - HTTPS is done by the kernel: a program asks "make it secure" (`MNET_TLS`, in `ws2_32.dll` as `MoneSocketTls`) and the kernel encrypts with its TLS 1.3 and checks the certificate. The program cannot skip the check.
  - Redirects (never from https to http), chunked responses and cut-off downloads (an error instead of a half file).
  - Test program `web.exe`: downloads over HTTPS with WinHTTP and WinINet (1 MiB too), follows a redirect and checks that each bad certificate gives its Windows error (12037 expired, 12038 other site, 12045 unknown authority, 12175 the rest).
  - For now: synchronous mode only (no `WINHTTP_FLAG_ASYNC`), no proxy, no cache or stored cookies, no FTP.
- **Network, part 8: Realtek RTL8111/8168, the most common wired card.**
  - Driver for the Realtek RTL8111/8168 (gigabit, found on almost every motherboard of the last 15 years), RTL8169 (gigabit, PCI) and RTL8101/8102 (100 Mbit), plus the D-Link, Linksys and US Robotics cards with those chips. The RTL8125 (2.5 gigabit) is different and not supported yet.
  - What the card hands over is checked: the length of each frame, that it comes whole and without errors. Short frames are padded with zeros when sent.
  - QEMU does not emulate this card, so `make prueba-red` (also in CI) tests the driver on Linux against a fake card, with AddressSanitizer: 300 frames going around the ring, a full ring, bad descriptors and 200,000 random descriptors. It still needs testing on a real PC: at boot, MONE prints the chip version (`version del chip ...`), which helps report a card that does not work.
  - Next: Wi-Fi.
- **Wi-Fi, part 1: the shared part (no card yet).**
  - `kernel/src/wifi.c`: scanning, joining (open authentication and association) and the **WPA2-Personal** 4-way handshake; every frame is encrypted with CCMP (AES). For the rest of MONE a Wi-Fi card will be one more network interface, with DHCP and all.
  - `kernel/src/wpa.c`: WPA2 cryptography (SHA-1, the key from the password with PBKDF2, the connection keys, AES Key Wrap and AES-CCM).
  - Security: the MIC of every handshake message is checked, its counter must always go up, and the cipher in message 3 must be the one the network announced (nobody can downgrade us); protected against KRACK (an installed key is never reset); once keys are installed, anything that arrives unencrypted, altered or replayed is dropped. WEP, WPA1/TKIP, WPA3 and enterprise networks are refused with a clear message.
  - Tests (`make prueba-red`, also in CI): a fake access point written in Python (`pruebas/red/ap.py`, without MONE's code) connects and tries attacks: replayed, altered and unencrypted frames, a replayed message 3, a downgrade attempt, a wrong password, unsupported networks and 4,000 broken frames under AddressSanitizer. The WPA2 crypto tests are in `make prueba-cripto`.
  - Next: the `wifi buscar` and `wifi conectar` commands, and the driver for Intel Wi-Fi cards.
- **Wi-Fi, part 2: the `wifi` command and saved networks.**
  - `wifi buscar` (scan) lists networks (signal, security and whether it is saved), `wifi conectar <network>` (connect) asks for the password without showing it, `wifi desconectar` (disconnect), `wifi guardadas` (saved) and `wifi olvidar <network>` (forget, admins only). At boot MONE joins the saved network with the best signal on its own, and reconnects if it drops.
  - Passwords are not stored: only each network's key (the WPA2 PMK) is, in `/configuracion/wifi.txt`, which no program can read. It lets you join that network, but the password, which many people reuse elsewhere, cannot be recovered from it. If a network rejects the saved key, MONE waits 5 minutes before trying again.
  - Network names are shown cleaned up (a name with odd characters cannot mess up the screen).
  - Tests: `make prueba-red` tests the saved-networks file (round trip, broken lines and 20,000 random files); the boot test checks that `wifi` says clearly when there is no card.
  - Next: the driver for Intel Wi-Fi cards (it has to be tested on a real laptop).

Next in the plan: more Windows programs and, at the end, MONE 0.1 on USB.

## Build and test

You need Linux (or WSL2 on Windows) with these tools:

```sh
sudo apt install clang lld make git xorriso qemu-system-x86 ovmf python3 python3-pil python3-fonttools mtools dosfstools ntfs-3g gcc-mingw-w64-x86-64 gcc flex bison p7zip-full
```

Then:

```sh
make deps      # downloads Limine, limine-protocol and flanterm
make wine      # downloads Wine 11.0 and builds its Windows DLLs and cmd.exe (takes a few minutes, first time only)
make 7zip      # downloads 7-Zip 26.00 from GitHub and checks its SHA-256 hash
make           # builds the kernel and creates build/mone.iso
make disks     # creates FAT32 (MBR and GPT) and NTFS test disks in build/ (NTFS uses sudo and ntfs-3g)
make run-bios  # boots in QEMU with BIOS
make run-uefi  # boots in QEMU with UEFI
make test      # boots with BIOS, UEFI and 4 CPUs/4 GiB; tests processes, keyboard, console, SATA and NVMe disks, FAT and NTFS, .exe programs, cmd, 7-Zip and the network
```

The `build/mone.iso` image can also be written to a USB stick to try on a real PC; it opens the MONE command console. The keyboard uses the Latin American layout (ñ, accents and AltGr). The console commands are in Spanish for now; English commands will come with the language selection.

## Layout

| Folder | Contents |
| --- | --- |
| `kernel/src/` | Kernel source code in C |
| `user/` | Example user-mode programs and their minimal library |
| `kernel/linker.ld` | How the kernel is placed in memory |
| `limine.conf` | Bootloader configuration |
| `user/win/` | Windows test programs (`.exe`), built with MinGW |
| `user/sistema/` | MONE's own DLLs (`user32`, `gdi32`, `comdlg32`, `comctl32`, `shlwapi`, `shell32`, `oleaut32`, `ws2_32`, `winhttp`, `wininet`) |
| `scripts/wine-parches/` | Small fixes to Wine programs |
| `fonts/` | MONE Letra, the system font (SIL OFL 1.1) |
| `scripts/` | Dependency downloads, Wine and 7-Zip builds, and the boot test |
| `docs/` | Plan and documentation |

## Contribution rules

- Code is not accepted from anyone who has seen leaked Microsoft source code, nor anything copied from Windows.
- MONE's name and look do not imitate Windows trademarks or logos.
- Issues and pull requests are welcome in Spanish or English.

## License

MONE is free software under the **GPL-2.0-or-later** license (see [LICENSE](LICENSE)). User libraries added later will use **LGPL-2.1-or-later**, so any program can run on top of them. External dependencies have their own free licenses: Limine and limine-protocol (BSD-2-Clause and 0BSD), flanterm (BSD-2-Clause), Wine (**LGPL-2.1-or-later**) and 7-Zip (**LGPL-2.1-or-later**, with BSD-3-Clause and BSD-2-Clause parts; its license is copied to the disk as `/programas/7za-licencia.txt` and `/programas/7-Zip/License.txt`). MONE's own DLLs in `user/sistema/` use **LGPL-2.1-or-later**. MONE Letra (`fonts/`, based on Red Hat's Liberation Sans and Liberation Serif) uses the **SIL Open Font License 1.1**; its license is copied to the disk as `/sistema/letra-licencia.txt`. For what MONE Letra lacks (the console, fixed-width fonts), the system uses flanterm's 8x16 font (BSD-2-Clause, Copyright (C) 2022-2026 Mintsuki and contributors). Wine's DLLs are built from their public source code (`scripts/build-wine.sh`) and copied to the disk unchanged (Notepad carries a small fix, in `scripts/wine-parches/`); anyone who distributes a MONE disk with them must also offer that source code, as the LGPL requires.

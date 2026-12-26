# Roadmap — Tushi OS NEXT

Stato sincronizzato con la realta' del codice. Etichette: IMPLEMENTATO+
TESTATO / IMPLEMENTATO NON TESTATO / PIANIFICATO / NOT TESTED.
SKIP non conta mai come PASS.

## M0 — Fondazione — IMPLEMENTATO
Struttura repo, coding standard, build clang/lld con un
comando, script QEMU, CI (M11 fase 2: build + host + boot QEMU +
release in job paralleli, run reale in attesa di push),
documentazione e ADR-001..005.

## M1 — Primo boot — IMPLEMENTATO + TESTATO (prove in TESTING.md)
Bootloader UEFI proprio: carica `kernel.elf` dall'ESP, mappa i PT_LOAD,
GOP framebuffer, RSDP ACPI, memory map, ExitBootServices con retry,
boot-info versionata, salto al kernel. Kernel: COM1, validazione
boot-info, accounting RAM, identity screen, panic, halt pulito.
Test: unit host + boot QEMU con marker seriali e screendump + negativi
(kernel assente/corrotto).
Limiti onesti: niente W^X per-segmento (M2), niente Secure Boot,
hardware reale NOT TESTED.

## M2 — Kernel foundation — IMPLEMENTATO + TESTATO (prove in TESTING.md)
Prove registrate in TESTING.md; screenshot docs/m2-boot.png.
- Kernel higher-half a 0xFFFFFFFF80000000 (mcmodel=kernel), caricato
  fisicamente a 1 MiB, entry tradotta VA->PA dai PT_LOAD (ADR-006).
- GDT propria (segmenti user preparati, non usati) + TSS/IST1 per
  double fault; IDT con stub eccezioni 0-31, dump registri, #BP
  riprendibile (docs/INTERRUPTS.md).
- PMM bitmap dalla memory map UEFI; VMM 4 livelli proprio: direct
  map RAM, framebuffer con PAT write-combining, W^X per segmento,
  EFER.NXE + CR0.WP, guard page sugli stack (docs/MEMORY.md).
- Heap kernel kmalloc/kfree: free-list con coalescing su arena
  fissa da 1 MiB mappata a pagine 4 KiB (crescita dinamica: M3).
- PIC 8259 rimappato (APIC/SMP rimandati, ADR-006), PIT 100 Hz con
  tick (sleep con lo scheduler M3).
- Logging strutturato, HAL arch/x86_64.
Limiti dichiarati fin da ora: niente user space (M3), niente swap,
niente APIC/SMP, hardware reale e Secure Boot NOT TESTED.

## M3 — Multitasking — IMPLEMENTATO + TESTATO (prove in TESTING.md)
Scheduler preemptive su PIT (quanto 3 tick, 3 priorita'), context
switch asm, thread kernel, mutex/semaforo/spinlock IRQ-safe,
processi ring 3 con address space per-processo e loader ELF64
minimale W^X, syscall native SYSCALL/SYSRET (ADR-007) con
validazione puntatori utente, IPC mailbox bloccante, isolamento
fault utente, exit/wait con reap completo. Screenshot
docs/m3-boot.png, dettagli docs/SCHEDULER.md.
Limiti: un thread per processo, programmi embedded, niente
segnali/mmap utente, SMP/APIC NOT TESTED.

## M4 — Storage e filesystem — IMPLEMENTATO + TESTATO (prove in TESTING.md)
PCI legacy scan, VirtIO block transitional (polling, bounce DMA),
block device abstraction, TushiFS v1 (superblock CRC32, bitmap,
inode con checksum, indiretto, directory), VFS con fd per-processo
collegati alle syscall. Persistenza provata su due boot stessa
immagine, immagine corrotta rifiutata. Screenshot docs/m4-boot.png,
dettagli docs/STORAGE.md.
Limiti: niente journaling, permessi enforced da M5, niente
AHCI/NVMe/USB, hardware reale NOT TESTED.

## M5 — Userspace e fondamenta compat — IMPLEMENTATO + TESTATO
Exec da TushiFS (ELF64 nativo con nota Tushi / Linux / PE32+,
personality per-processo ADR-008), argv/envp/auxv SysV, spawn/wait/
mmap/munmap/ticks/chmod/mkdir/unlink/getuid/setuid, stdin seriale
bloccante IRQ4, permessi single-owner other-bit enforced, SDK
nativa (crt0/libtushi/linker script), shell ring 3 da disco
(interattiva + --selftest), mkimage host per popolare il disco,
parser ELF/PE puri con host test ostili, PEB/TEB con GS base.
Screenshot docs/m5-boot.png, dettagli docs/USERSPACE.md.
Limiti: dynamic linking rifiutato (NOT TESTED), un thread/processo,
niente segnali/fork, heap kernel arena 1 MiB.

## M6 — Prime app Linux e Windows reali — IMPLEMENTATO + TESTATO
Layer syscall Linux x86-64 (read/write/openat/close/brk/mmap/
munmap/clock_gettime/uname/getpid/getrandom/exit_group testate da
linux_hello statico nostdlib; ENOSYS onesto altrove) e PE32+
console win_hello con la nostra kernel32.dll (import resolution,
IAT patching, relocazioni DIR64 provate a base forzata, PEB/TEB,
heap/VirtualAlloc/file). Tabelle verificate docs/COMPAT-LINUX.md
e docs/COMPAT-WINDOWS.md; screenshot docs/m6-boot.png.
Limiti dichiarati: nessuna app di terzi, niente libc/CRT veri,
dynamic linking/DllMain/SEH/TLS/thread NOT TESTED, getrandom non
crittografico, futex minimo single-thread.

## M7 — Grafica e desktop — IMPLEMENTATO + TESTATO
Display server/compositor ring 3 (il kernel fornisce solo FB claim
esclusivo, input PS/2 IRQ1/IRQ12 e shm refcountata via syscall),
libreria grafica SDK pura host-testata (blending, rounded rect AA,
gradienti, testo nostro), WM con drag/resize/snap/Alt+Tab, Tushi
Desktop (wallpaper firma, top bar con orologio RTC, dock flottante
glass, toast, light/dark persistito). Dettagli docs/DESKTOP.md,
screenshot docs/m7-desktop.png.
Limiti: solo PS/2, rendering software, istanza singola per app,
niente force-kill, hardware reale/GPU/USB HID NOT TESTED.

## M8 — Applicazioni native — IMPLEMENTATO + TESTATO
Welcome, Explorer (TushiFS vero), Terminal (shell in finestra),
Text (salva su TushiFS, persistenza verificata al reboot),
Calculator (7x6=42 assertito), Task Manager (proc_list reale),
Settings (tema persistito e riletto). Screenshot
docs/m8-desktop.png. Store/Browser/Media PIANIFICATO, non finti.

## M9 — Hardware e networking — IMPLEMENTATO + TESTATO (QEMU)
Scelte dichiarate: AHCI SATA (polling DMA, multi-device; NVMe
PIANIFICATO), USB UHCI + HID boot protocol kbd/mouse nello stesso
input subsystem PS/2 (xHCI PIANIFICATO), audio AC97 PCM (WAV capture
analizzata ~440 Hz; HDA PIANIFICATO), virtio-net legacy + stack
nostro Ethernet/ARP/IPv4/ICMP/UDP/DHCP/DNS/TCP client, ACPI base
(RSDP/XSDT/MADT, CPU count dichiarato, niente SMP finto).
Prova di rete contro peer Python su socket netdev (DHCP/ARP/ICMP/
DNS/TCP su Ethernet reale): in questo ambiente host l'egress UDP e'
bloccato dalla sandbox, quindi il DNS proxy slirp e' irraggiungibile
(pcap: ICMP net-unreachable) — dichiarato, non nascosto.
HCL onesta in docs/HARDWARE.md: solo QEMU, hardware reale NOT TESTED.
Marker: ACPI-OK AHCI-OK AHCI-TUSHIFS-OK AHCI-PERSIST-OK USB-HID-OK
AUDIO-OK DHCP-OK PING-OK DNS-OK TCP-OK NET-OK TUSHI-NEXT-M9-OK.

## M10 — Release engineering — IMPLEMENTATO + TESTATO (QEMU)
Immagine GPT con ESP FAT32 (build/tushi-gpt.img, boot verificato
dall'immagine), installer ring-3 su disco virtuale (GPT ESP+TushiFS,
utente/config, conferma --yes, rifiuta disco root), reboot dal disco
installato senza live con desktop e /home/<user>, update A/B slot
kernel con pacchetto SHA-256+HMAC (NON firma crittografica asimmetrica:
chiave test pubblicata, vedi release notes), update corrotto rifiutato,
rollback e recovery bootloader (slot corrotto -> altro slot,
RECOVERY-OK) provati. Release candidate locale 0.1.0-rc1 in
build/release/ con SHA256SUMS; nessuna pubblicazione GitHub.
Marker: INSTALL-OK UPDATE-OK UPDATE-REJECTED ROLLBACK-OK RECOVERY-OK
INSTALLED-USER-OK. Screenshot docs/m10-desktop.png.
ISO ibrida: NON prodotta (formato dichiarato = immagine GPT raw).

## M11 — Stabilizzazione e sicurezza
Fase 1 audit (docs/M11-AUDIT.md), fase 2 CI completa. Fase 3
sicurezza IMPLEMENTATA + TESTATA (QEMU): multiuser uid/gid 1000 +
capability, root solo serviced dichiarato, FB claim per capability
non per nome (ADR-010); self-test M3-M6/M9 solo dietro gate
live/test, installer senza fixture ostili; update v2 firmato
Ed25519 nostro (RFC 8032) con HMAC v1 rifiutato, firma detached
kernel verificata dal bootloader, trial boot con contatore
persistito, conferma a desktop su e rollback automatico dopo 3
tentativi (ADR-011); Secure Boot provato in OVMF con chiavi TEST
snakeoil (firmato boota, non firmato rifiutato). Chiave update e
Secure Boot di produzione: provisioning documentato in
SECURITY.md, NON fatto. Login/password, SMAP/SMEP, KASLR/ASLR:
non fatti, dichiarati.

Fase 4 hardware + parte fase 6 IMPLEMENTATE + TESTATE (QEMU):
APIC LAPIC+IOAPIC da MADT con timer calibrato e fallback PIC+PIT
dichiarato (\NOAPIC), SMP con AP via INIT/SIPI (timer per-CPU, IPI
ping, work-queue, TLB shootdown; scheduler/processi ancora solo
BSP, dichiarato — ADR-012), GOP multi-risoluzione 1024x768 /
1280x800 / 1920x1080 via \video.cfg con input scalato, report
hardware (hwinfo/HWREPORT-OK), NVMe polling completo (admin+IO
queue, TushiFS, persistenza due-boot), desktop che sopravvive a
un client che crasha (test permanente). Piano primo boot reale:
docs/REAL-HARDWARE-PLAN.md. Hardware reale NOT TESTED.

Fase 5 compat + chiusura fase 6 IMPLEMENTATE + TESTATE (QEMU,
ADR-013): Linux pipe/segnali/fork eager/clone thread+futex/
getdents64/mprotect reali e dynamic ELF con ld-tushi nostro
(linux-posix 67 check, linux-dynamic; musl/glibc NOT TESTED,
socket Linux ed execve ENOSYS a quel punto, chiusi in
M12/M16); Windows registry DLL
ricorsivo con DllMain/TLS directory+callback/LoadLibrary refcount,
CreateThread, user32 nostra con finestra vera nel compositor
(win-posix, win-gui; SEH non implementato dichiarato). SDK grafica
documentata in docs/SDK.md con esempi veri, performance compositor
dichiarata da misura QEMU/TCG, desktop reliability riverificata
(crash client + BYE pulito). Matrici solo app nominate:
docs/COMPAT-LINUX.md, docs/COMPAT-WINDOWS.md.

## M12 — Linux Foundation (Linux-first) — IMPLEMENTATO + TESTATO (QEMU)
Fix regressione CI shell session (run 51831626310, driver
marker-driven, assert invariati). execve vera con rollback/
CLOEXEC/de-exec, cwd per-processo + dirfd reali, rename,
truncate/ftruncate, fsync/fdatasync, umask+mode, statx,
readlink, waitid, prctl minimo, arch_prctl GS,
madvise DONTNEED, mremap. App nominata linux-m12 (exit 13) +
host test path/rename. Docs: LINUX_COMPATIBILITY_STATUS,
LINUX_SYSCALL_STATUS, LINUX_RUNTIME, LINUX_APPLICATION_MATRIX,
DEVELOPMENT_STATUS. (A chiusura M12 socket/symlink/MAP_SHARED
erano dichiarati non fatti: chiusi dopo da M14/M16/M20 sotto.)

## M13 — Linux Runtime musl (Linux-first) — IMPLEMENTATO + TESTATO (QEMU)
musl vera statica (8 app nominate exit 31-38) e dinamica via
ld-musl reale (4 app 41-44 + static-PIE 45 + interp load_min
47, libreria propria, dlopen, TLS), PT_INTERP generalizzato
con negativi provati, MAP_FIXED/NOREPLACE, CLONE_FILES
condivisa, clone posix_spawn, prlimit set, affinity/robust/
membarrier onesti. Toolchain musl-tools in CI, nessun blob nel
repo.

## M14 — Linux Userspace — IMPLEMENTATO + TESTATO (QEMU)
FHS completo (mkimage/installer/seed kernel, /run+/run/user
inclusi), /dev virtuale (null/zero/full/random/urandom/tty
seriale, isatty vero, TCGETS ENOTTY dichiarato), /proc reale
(self=tgid/cmdline/stat/status/meminfo/cpuinfo/uptime/version/
mounts; self/exe+fd+maps ENOENT dichiarato), symlink veri
TushiFS+VFS (ELOOP/NOFOLLOW/lstat/dangling), sticky /tmp,
perms 12 bit (setuid mai onorato). Prova: musl-userspace
exit 46 in /usr/bin.

## M15 — Ecosystem / BusyBox — PARZIALE + TESTATO (app nominate)
BusyBox 1.37.0 ufficiale statico musl (ash + applet elencati
in LINUX_APPLICATION_MATRIX.md, exit 48, zero ENOSYS), Lua
5.4.8 (exit 51), SQLite 3.50.4 (exit 52, lock fcntl veri,
persistenza due-boot). Gap: coreutils complete no, Python
NOT TESTED, BusyBox non copiato dall'installer nel sistema
installato, applet rete/init/vi/tar/touch NOT TESTED.

## M16 — ABI/IPC + processi — IMPLEMENTATO + TESTATO (subset dichiarato)
epoll/eventfd/timerfd/signalfd/select/pselect6/poll/ppoll
veri (musl-epoll exit 48); AF_UNIX stream+dgram pathname
(identity inode+generation + write perm su connect E sendto,
symlink seguiti, audit swarm2 G) e abstract (musl-unix 49);
AF_INET TCP/UDP loopback (musl-inet 50); memfd_create +
MAP_SHARED su memfd + SCM_RIGHTS di un memfd verso il bridge
Wayland. Processi (musl-jobctl exit 54, 146 check): pgid/sid
veri, setpgid/getpgrp/setsid/getpgid/getsid con regole Linux,
job control stop/cont vero (SIGSTOP/SIGTSTP/SIGTTIN/SIGTTOU,
SIGCONT, SIGKILL su fermato, SIGCHLD), kill pid 0/-1/<-1 e
wait4/waitid per gruppo (WUNTRACED/WCONTINUED, P_PGID), tty
foreground TIOCGPGRP/TIOCSPGRP; MAP_SHARED su file regolare
vero (page cache kernel, writeback msync/munmap/exec/exit),
shm_open/shm_unlink POSIX su /tmp/.shm-*, futex e mutex
process-shared. Gap: fd passing generico EINVAL, MAP_SHARED
anon/FIXED ENOSYS (file max 4MiB/8 mapping, munmap shared
whole-mapping, oltre EOF zeri), job control senza
termios/TOSTOP/controlling-tty/SIGHUP orfano, pool 32
oggetti, dgram <=1024 B, ring 4 KiB.

## M17 — Networking / TLS — IMPLEMENTATO + TESTATO (peer harness)
Loopback AF_INET completo + TCP/UDP esterni persistenti sopra
virtio-net/stack M9 (connect blocking/nonblock, refused/RST/
timeout, opzioni), DNS musl getaddrinfo via UDP
(/etc/resolv.conf dal lease DHCP), TLS 1.3 client Mbed TLS
3.6.2 con verifica catena+hostname. Prova: musl-net exit 53,
musl-tls exit 54 vs peer harness socket-netdev (10.0.2.2/
10.0.2.3, porta host effimera). Gap: Internet reale/slirp
egress NOT TESTED, listen esterno EOPNOTSUPP, dgram esterno
<=1472 B senza frammentazione, niente probe keepalive.

## M18 — musl CLI — PARZIALE + TESTATO (app nominate)
CLI reali via BusyBox ash/applet, Lua e SQLite sopra.
Gap: nessuna suite coreutils nominata oltre BusyBox, shell
POSIX di sistema assente, locale/keymap assenti.

## M19 — glibc — PARZIALE + TESTATO (app nominate)
ld-linux-x86-64.so.2 + libc.so.6 reali (copie host build-time
verificate, nessun blob nel repo): glibc-hello/fileio/pthread
exit 51-53, sed/grep di sistema non modificati exit 0,
mincore/copy_file_range veri. Gap: statfs/sigaltstack/
sendfile ENOSYS con fallback provato, niente ld.so.cache/
NSS/locale archive, dlopen moduli glibc NOT TESTED, nessuna
claim generica "compatibile glibc".

## M20 — Wayland — PARZIALE + TESTATO (subset dichiarato)
Server wl_* (display/registry/compositor/shm/xdg_wm_base/
seat v7/output v4/subcompositor/data-device) nel desktop
nativo, client grezzo musl-wayland exit 39 + client
libwayland 1.22.0 vero musl-wayland-real exit 41 su AF_UNIX
`/run/user/1000/wayland-0` con memfd/pipe SCM_RIGHTS (max
4 fd, anche server->client per keymap/clipboard), finestra
vera + subsurface + clipboard self + maximize/resize +
input evdev + screendump assertito; host 52 check. Gap:
toolkit GTK/Qt/Firefox e client terzi NOT TESTED,
xkbcommon guest NOT TESTED, niente dmabuf/popup/drag&drop/
touch/axis, una finestra+una subsurface per client,
clipboard cross-client solo host-side. Dettaglio:
docs/WAYLAND.md.

## Audit swarm2 G (2026-12-26)
Tabella M13-M20 stato/prova/gap in docs/DEVELOPMENT_STATUS.md;
finding HIGH/MEDIUM chiusi con regressioni (SECURITY.md);
fuzz host ASan 920k input (ELF/PE/TushiFS/path/sockaddr/
proc-dev/wayland-wire). Integrato su main con M16 processi:
baseline host 1033 PASS, boot 171/0/0. Nessuna feature nuova
in questo track (M16 processi e' di main). M17 networking/TLS
integrato sopra (main a3e7440): baseline host 1037, boot
181/0/0. SWARM2 track D tool GNU make/tar/gzip + curl
musl integrato sopra M17: boot 182/0/0 (181+1), host 1037.
SWARM2 track E glibc2 (dlopen/NSS, statfs/sendfile/
sigaltstack, pthread2, coreutils/mawk sistema) integrato
sopra tools (30692cc): boot 184/0/0 (182+2), host 1040
(1037+3). SWARM2 track C CPython 3.12.12 musl statico
integrato sopra main glibc2 (4aa7c5c): boot 185/0/0
(184+1), host 1040.
WAYLAND2 libwayland vero integrato sopra main 24cfd08
(CPython+glibc2+tools): host 1061 (1040+21), boot
187/0/0 (185+2).
SWARM3 track A timestamp FS veri integrato sopra
442e894 (WAYLAND2): host 1081 (1061+20), boot 188/0/0
(187+1).
SWARM2 track E hardening (DRBG/ASLR/SMAP-SMEP) integrato
sopra 1a91b65: host 1100 (1081+19), boot 189/0/0 (188+1).
SWARM3 track F curl HTTPS (mbedTLS 3.6.2 pin M17 + CA
bundle Mozilla pinnato, prova vs peer TLS locale, Internet
reale NOT TESTED) integrato sopra 350b7e3 (hardening su
main 6859b6f): boot 194/0/0 (189+5), host 1103.

## Oltre M20 (non fatto, dichiarato)
Hardware reale con Tushi (boot su ASUS/Acer, HCL vera),
GTK/Qt/D-Bus/Mesa/Firefox e compatibilita' app terze oltre le
app nominate, scheduler multi-core (runqueue per-CPU),
xHCI/HDA, journaling TushiFS, provisioning chiavi di
produzione, login/password.

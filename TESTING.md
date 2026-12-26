# Testing — Tushi OS NEXT

Regole: ogni feature ha una strategia di test; SKIP non e' mai PASS;
un test non eseguito si dichiara NOT TESTED.

## Suite (stato attuale M13-M20 + audit swarm2 G + tools track D + glibc2 track E + hardening track E)

1. **Host unit test** (`make test-host`, 18 suite in `tests/host/`,
   ASan/UBSan): logica pura condivisa — ELF64/PE32+ ostili, PMM/VMM/
   heap/GDT/IDT, PCI/VirtIO decode, TushiFS, FAT32+SHA256/legacy
   pkg rifiutato, GPT, ACPI, net parser, gfx/scancode,
   AHCI/UHCI/AC97/NVMe decode, **security** (cred/capability,
   SHA-512 FIPS, Ed25519 RFC 8032 + negativi, pacchetto v2).
   Baseline: **1103 PASS / 0 FAIL** totali (1084 base
   main 6859b6f: 1061 WAYLAND2 su main 24cfd08 + 23 check
   timestamp TushiFS SWARM3 track A incl. 3 relatime
   atime==ctime PR19 round3; +19 RANDOM-HOST DRBG
   HMAC-SHA256 SWARM2 track E hardening; fuzz: 920k
   input mutati deterministici su ELF64/PE32+/TushiFS/
   path_resolve/sockaddr/proc-dev/wayland-wire,
   `tools/fuzz.sh [scale]` per run piu' lunghi;
   SECURITY.md).
2. **Boot test QEMU** (`make test-boot`, `tests/boot_test.py` +
   `tests/boot_m9m10.py`): boot ESP/GPT con OVMF, marker seriali
   esatti M1-M11, screendump PPM pixel-check (+PNG se PIL presente,
   altrimenti SKIP contato), negativi kernel assente/corrotto/non
   firmato, fault indotti firmati, RAM 128/256/512 MiB, persistenza
   due-boot, corruzione FS rifiutata, shell interattiva, compat
   Linux/Windows, GUI con input PS/2 iniettato,
   AHCI/NVMe/UHCI/AC97/virtio-net con peer Python (NVMe pattern +
   TushiFS + persistenza due-boot), installer su disco
   virtuale, sessione installata uid1000 senza self-test, update
   corrupt/wrongkey/legacy rifiutati, trial boot confermato e
   rollback automatico dopo 3 panic, Secure Boot OVMF snakeoil
   (firmato boota, non firmato rifiutato), APIC-OK + SMP-SKIP
   single-cpu, HWREPORT-OK, shell `hwinfo`, desktop che
   sopravvive a client che crasha (WINDOW-DEAD + F2 tema),
   `-smp 4` SMP-OK cpus=4 (contatori/IPI/job), fallback `\NOAPIC`
   PIC+PIT, GOP 1024x768 e 1920x1080 via `\video.cfg`
   (screendump dimensioni+pixel, click dock scalato).
   Baseline: **BOOT-TESTS PASS=197 FAIL=0 SKIP=0 attesi**
   (196 base cairo su b36aca6 +1 check SWARM3 track D
   installer installed-linux: install+reboot da installato,
   /etc/installed-linux-check.sh INSTALLED-LINUX-OK;
   boot mirato PASS, suite completa da confermare a
   integrazione/CI; 195 base git su a00a587 +1 check SWARM3 track C cairo:
   cairo/pixman/fontconfig/freetype statici musl,
   /bin/cairo-test exit 55, COMPAT-CAIRO-OK; 194
   base curl-https su f905c62 +1 check SWARM3 track B git:
   git 2.47.1 + zlib 1.3.1 statici musl
   NO_CURL/NO_EXPAT/NO_OPENSSL, /etc/git-test.sh exit 55,
   COMPAT-GIT-OK; 189
   base hardening su 350b7e3/main 6859b6f: 188 timestamp
   su main 6859b6f = 187 WAYLAND2 su main 24cfd08 +1 check
   SWARM3 track A timestamps musl-timestamps exit 55/
   touch/make-mtime/tar-mtime, +1 check SWARM2 track E
   hardening: musl-hardening exit 56, marker RANDOM
   source=/HARDENING smap=on smep=on/ASLR addr
   parent!=child, CPU qemu64,+rdrand,+rdseed,+smap,+smep;
   +5 check SWARM3 track F curl-https: curl 8.11.1+mbedTLS
   3.6.2, CA bundle Mozilla pinnato, /etc/curl-https-test.sh
   exit 55 vs peer TLS locale — GET verificato, wrong-host/
   CA non fidata/bundle default rifiutati exit 60; Internet
   reale e trasporto git remoto NOT TESTED; 182 tools su
   M17, +2 check SWARM2 track E glibc2, +1 check SWARM2
   track C CPython 3.12.12 musl statico COMPAT-PYTHON-OK,
   track D tools
   COMPAT-TOOLS-OK, /etc/tools-test.sh exit 54; M17 peer
   socket-netdev porta host effimera: DNS
   getaddrinfo/TCP/UDP musl-net exit 53, TLS 1.3 Mbed TLS
   musl-tls exit 54 + wrong-host rifiutato, resolv.conf
   da lease DHCP; Internet reale/slirp egress NOT TESTED)
   Su base originaria 30692cc la baseline track B era
   **BOOT-TESTS PASS=183 FAIL=0 SKIP=0** (182
   tools+M17, +1 check SWARM3 track B git: git 2.47.1 +
   zlib 1.3.1 statici musl NO_CURL/NO_EXPAT/NO_OPENSSL,
   /etc/git-test.sh exit 55, COMPAT-GIT-OK; prima 181 main
   M16+audit G+M17, +1 check SWARM2 track D tools: GNU
   make/tar/gzip + curl HTTP-only statici musl,
   /etc/tools-test.sh exit 54, COMPAT-TOOLS-OK; M17 peer
   socket-netdev porta host effimera: DNS getaddrinfo/TCP/UDP
   musl-net exit 53, TLS 1.3 Mbed TLS musl-tls exit 54 +
   wrong-host rifiutato, resolv.conf da lease DHCP; Internet
   reale/slirp egress NOT TESTED)
   (165 su main con fuzz hardening + Lua/SQLite + BusyBox +
   IPC epoll/unix/inet, +1 check M14 musl-userspace exit 46,
   +2 check track C glibc: app ld-linux exit 51-53 con uname
   0.14.0 assertito + sed/grep di sistema non modificati exit 0,
   +2 check Wayland finestra/input/screendump,
   +1 check CPython SWARM2 track C exit 54)
   (M12 159 + 3 check musl static/dynamic/interp-negativi;
   app linux-posix/linux-dynamic/linux-m12/win-posix e musl
   nominate in self-test M6 con exit code assertiti e leak
   frame esatto; sessione shell marker-driven con resend
   F2/exit dopo la regressione CI run 51831626310)
   (con PIL, `make clean && make test` rc=0, 2026-12-25).
   Nota integrazione track C (2026-12-26, carico swarm
   parallelo): due run complete 164 PASS / 4 FAIL / 0 SKIP
   (totale check 168, entrambi i check glibc PASS); gli stessi
   4 FAIL update slot A/B (second update/trial/rollback/
   reboot) riprodotti su main `435cef1` senza glibc
   (155/11/0, totale 166, +7 FAIL m9 rete): preesistenti/
   contesa, non regressione track C. Baseline 168/0/0 era
   il gate atteso a macchina scarica/CI; con Wayland il gate
   finale era 170/0/0 (168+2 check Wayland); con M16
   processi su main il gate era 171/0/0 (170+1); con M17
   networking/TLS il gate era 181/0/0 (171+10); con SWARM2
   track D (tool GNU make/tar/gzip + curl, +1 check) il gate
   era 182/0/0; con SWARM2 track E glibc2 (+2 check) era
   184/0/0; con SWARM2 track C CPython (+1 check) era
   185/0/0; con WAYLAND2 (libwayland vero, +2 check) era
   187/0/0; con SWARM3 track A timestamp (+1 check) il
   gate era 188/0/0; con SWARM2 track E hardening (+1
   check) il gate era 189/0/0; con SWARM3 track F curl
   HTTPS integrato su 350b7e3 (+5 check) il gate era
   194/0/0; con SWARM3 track B git integrato su f905c62
   (+1 check) il gate era 195/0/0; con SWARM3 track C
   cairo integrato su a00a587 (+1 check) il gate era
   196/0/0; con SWARM3 track D installer integrato su
   b36aca6 (+1 check installed-linux) il gate corrente
   e' 197/0/0 attesi a macchina scarica/CI.
   Prova integrazione hardening su main 6859b6f in worktree:
   host completa 1103/0 18 suite, build rc=0, boot mirato
   disco M6 completo (marker hardening/random/ASLR +
   timestamps/touch/make-mtime/tar-mtime + python/glibc/
   tools/busybox, nessun MUSL-FAIL/M6-SELFTEST-FAIL/
   PANIC); suite boot completa 189 NOT TESTED in locale,
   gate CI.
   Prova integrazione curl-https su 350b7e3 in worktree:
   host completa 1103/0 18 suite (parser CI), build
   esp+disk rc=0, boot mirato scenario M17 completo
   15/15 PASS/0 FAIL/0 SKIP (10 check M17 preesistenti
   musl-net exit 53/musl-tls exit 54 + 5 check curl-https:
   CURL-HTTPS-VERSION-OK, CURL-CA-BUNDLE-OK,
   CURL-HTTPS-GET-OK 200/body esatto,
   CURL-HTTPS-WRONGHOST-REJECTED,
   CURL-HTTPS-UNTRUSTED-REJECTED,
   CURL-HTTPS-DEFAULT-BUNDLE-REJECTS-TESTCA, script
   [exit 55], nessun CURL-HTTPS-FAIL/PANIC); suite boot
   completa 194 NOT TESTED in locale, gate CI. Internet
   reale NOT TESTED.
   Prova integrazione git su f905c62 in worktree: host
   completa 1103/0 18 suite (parser CI), build esp+disk
   rc=0 (disk.img 48 MiB, 4839/12190 blocchi liberi; a
   32 MiB con git 3.956.824 B restavano 775/8126), boot
   QEMU mirato disco M6 completo: GIT-*-OK x13 +
   COMPAT-GIT-OK, COMPAT-PYTHON/TOOLS/BUSYBOX/GLIBC/
   TIMESTAMPS-OK, HARDENING-OK, nessun GIT-FAIL/
   M6-SELFTEST-FAIL/PANIC; suite boot completa 195 NOT
   TESTED in locale, gate CI.
   Prova integrazione cairo su a00a587 in worktree
   (rebase union da 30692cc via ac333e2): host
   completa 1103/0
   18 suite (parser CI), build completa rc=0 (disk.img
   48 MiB, 4015/12190 blocchi liberi con cairo-test
   2594744 B + DejaVuSans.ttf; gperf installato in
   locale, in CI da apt esplicito), boot QEMU mirato
   disco M6 completo: cairo 1.16.0 pixman 0.42.2
   fontconfig 21500 freetype 2.13.3, match DejaVu Sans
   esatto, CAIRO-FONTCONFIG-OK fonts=1,
   CAIRO-PIXEL-OK dark=516, CAIRO-PNG-OK size=3389
   pnghash=89077e7b87d226f4, CAIRO-APP-OK,
   COMPAT-CAIRO-OK, frames 50956 dopo COMPAT-CAIRO-OK, +
   COMPAT-GIT/PYTHON/TOOLS/BUSYBOX-OK, nessun
   CAIRO-FAIL/GIT-FAIL/M6-SELFTEST-FAIL/PANIC; suite
   boot completa 196 NOT TESTED in locale, gate CI.
   GTK NOT TESTED (solo stack grafico/font).
   (Su base originaria 30692cc la suite boot completa
   locale track C era 183/0/0 rc=0, host 1037/0.)
   Prova integrazione installer su b36aca6 in worktree
   (rebase --onto b36aca6 da f697de9, nessun conflitto;
   prima integrazione su f697de9 conflitti UNION
   TESTING/ci/boot_m9m10): host completa 1103/0
   18 suite (parser CI), make all rc=0 (disk.img 48 MiB,
   4013/12190 blocchi liberi), boot QEMU mirato installer:
   install su disco virtuale blank 128 MiB (payload
   25 MiB, root 86 MiB, INSTALL-OK) + reboot dal solo
   disco installato (INSTALLED-USER-OK) +
   /etc/installed-linux-check.sh uid 1000
   INSTALLED-LINUX-OK + [exit 0], sotto-marker
   PYTHON/GIT/CAIRO/CA-BUNDLE/CURL-HTTPS/TOUCH/
   GLIBC-LS/MAWK-OK, nessun INSTALLED-LINUX-FAIL/PANIC;
   suite boot completa 197 NOT TESTED in locale, gate CI.
   Solo immagini QEMU, hardware reale NOT TESTED.
   Senza QEMU/OVMF la suite esce 1: uno skip non e' un pass.
   Performance compositor misurata in QEMU/TCG (frame full-screen,
   `GFX-OK frame_ticks_x10`, decimi di tick da 10 ms): 1280x800
   ~8, 1024x768 ~44, 1920x1080 ~14 — varianza TCG alta, sono
   misure di quel contesto, non performance hardware reale.
   Hardware reale: NOT TESTED (docs/REAL-HARDWARE-PLAN.md).

I risultati per milestone sotto sono lo storico registrato al momento
di ciascuna chiusura; i conteggi correnti sono le baseline qui sopra.

## Risultati registrati

Run del 2026-12-25 (QEMU 8.2.2, OVMF 2024.02, VM q35 256 MiB,
`make clean && make test`):

- Host: `HOST-TESTS PASS=26 FAIL=0 SKIP=0` (con ASan/UBSan)
- Boot: `BOOT-TESTS PASS=13 FAIL=0 SKIP=0`
- Marker seriali osservati: `MEM_REGIONS=131`, `RAM_MIB=205`
  (memoria convenzionale libera), `RSDP=present`,
  `FB=1280x800 STRIDE=1280`, `TUSHI-NEXT-BOOT-OK` (una sola volta)
- Negativi: `TUSHI-NEXT-ERROR kernel-missing` e
  `TUSHI-NEXT-ERROR kernel-invalid`, nessun BOOT-OK
- Screendump verificato a pixel e visivamente: `docs/first-boot.png`

Revisione avversaria indipendente eseguita prima della chiusura M1:
trovati e corretti allineamento stack SysV, hazard registri nel salto,
interrupt attivi dopo ExitBootServices, validazione ELF (entry eseguibile,
overlap, paddr minimo, ET_EXEC), validazione framebuffer, falsi positivi
nel boot test (screendump stantio, marker contati, -no-reboot), GUID
SimpleFS/FileInfo errati (0x8e3f invece di 0x8e39) scoperti dal boot test.

## Risultati M2 (2026-12-25)

Suite estesa: host test con PMM/VMM/heap/descriptor encoding ed ELF
higher-half; boot test con marker M2 contati esattamente una volta
(`GDT-OK IDT-OK PMM-OK VMM-OK HEAP-OK TIMER-OK TUSHI-NEXT-M2-OK`),
accounting PMM a 128/256/512 MiB, e 6 kernel a fault indotto
(`FAULT_MODE` in kernel/main.c) ciascuno in boot separato con assert
su `FAULT-CR2`/`FAULT-ERR` e panic controllato senza BOOT-OK:
lettura non mappata (CR2 esatto, P=0), scrittura su .rodata (P+W),
esecuzione da heap NX (P+IFETCH), divide-by-zero (#DE), scrittura su
guard page dello stack (CR2 esatto, P=0), lettura dell'identity
map rimossa (CR2=0x100000, P=0). Negativi M1 invariati.

Run `make clean && make test` (QEMU/OVMF, VM q35):

- Host: `HOST-TESTS PASS=77 FAIL=0 SKIP=0` (ASan/UBSan)
- Boot: `BOOT-TESTS PASS=38 FAIL=0 SKIP=0`
- Marker 256 MiB: `PMM_USABLE_PAGES=52526`, `PMM_FREE_PAGES=52215`,
  `TIMER_TICKS=30` (sleep 300 ms a 100 Hz), `TUSHI-NEXT-M2-OK`,
  `TUSHI-NEXT-BOOT-OK` una sola volta
- Screendump M2 verificato a pixel e visivamente: `docs/m2-boot.png`
  (lo screenshot storico M1 `docs/first-boot.png` e' conservato)

Revisione avversaria indipendente M2: trovati e corretti TLB globale
residua dopo rimozione identity (invlpg espliciti + fault test
dedicato), WP/PGE/PAT attivati troppo presto su tabelle firmware,
finestra senza IDT propria (GDT/IDT ora caricate in fase 1), PMM che
liberava frame riservati (bitmap usable aggiunta), direct map che
copriva buchi MMIO in write-back (ora solo regioni RAM descritte),
claim docs su heap on-demand/sleep, allineamento stack fase 2,
validazione descrittori memmap e layout kernel nel bootloader.

## Risultati M3 (2026-12-25)

Suite estesa: host test con validazione range utente e ring IPC;
boot test con marker M3 contati esattamente una volta
(`SCHED-OK MUTEX-OK SEM-OK USER-OK EXIT-OK SYSCALL-OK IPC-OK
ISOLATION-OK TUSHI-NEXT-M3-OK`) piu' assert su output ring 3
(USER-HELLO, HOSTILE-OK, IPC-PINGPONG-OK, DATA-OK-*, 4 USER-FAULT).
Self-test in kernel: alternanza yield, preemption di thread busy
(contatori entrambi >10^7 in 600 ms), starvation priorita', sleep,
mutex 4x25000=100000 esatto con controprova racy che perde
aggiornamenti, semaforo 500, processo ring 3 exit 42 con accounting
frame PMM identico prima/dopo reap, argomenti syscall ostili
respinti, IPC ping-pong 100 round trip verificati, isolamento
same-VA tra due processi, 4 fault utente (kernel addr, unmapped,
div0, exec NX) terminati singolarmente con kernel vivo.

Run `make clean && make test` (QEMU/OVMF, VM q35):

- Host: `HOST-TESTS PASS=103 FAIL=0 SKIP=0` (ASan/UBSan)
- Boot: `BOOT-TESTS PASS=52 FAIL=0 SKIP=0` (regressioni M1+M2 incluse;
  run finale tranche M3+M4: boot 61/0/0, vedi sotto)
- Screendump M3 verificato a pixel e visivamente: `docs/m3-boot.png`

Bug trovato dai test in sviluppo: ingresso syscall con swapgs si
rompeva quando una syscall bloccava/usciva cambiando contesto
(stato GS trapelato tra processi); corretto con blocco per-CPU
RIP-relative e stack utente nel frame (ADR-007).

Revisione avversaria indipendente M3: 4 finding ALTA corretti con
regressioni permanenti in kernel (marker `REVIEW-M3-OK`): ELF con
segmento memsz=0 che mappava una pagina USER nella metà kernel,
sender IPC bloccato su mailbox piena con destinatario uscito
(ora ESRCH, `IPC-FILL-OK`), doppio reap con due waiter, stato
FPU/XMM non salvato tra task (ora FXSAVE/FXRSTOR per task,
`FPU-OK-1/2`). Corrette anche: syscall con IF mascherata (ora sti
nel dispatch), propagazione entry PML4 kernel nuove, OOM stack
kernel come errore non panic, IPC verso task kernel rifiutata,
mutex owner-check, write atomica multi-chunk.

## Risultati M4 (2026-12-25)

Host: PCI/VirtIO decode+init-reject, TushiFS su RAM disk (format/
mount, file con indiretto, directory, unlink/accounting, truncate,
sparse, remount, disco pieno, corruzione, blank). Boot QEMU:
disco VirtIO 16 MiB creato da zero, boot1 formatta e scrive
persist 200 KiB (`PERSIST-WROTE`), boot2 stessa immagine verifica
byte-per-byte (`PERSIST-OK`), directory/list/truncate/unlink,
file da ring 3 via syscall (`FILE-RING3-OK`), immagine corrotta
rifiutata con kernel vivo, boot senza disco degradato
(`M4-SKIP-NODISK`). Marker: `PCI-OK VIRTIO-BLK-OK TUSHIFS-OK
VFS-OK TUSHI-NEXT-M4-OK`.

Run finale `make clean && make test` (2026-12-25, QEMU/OVMF q35):

- Host principale: `HOST-TESTS PASS=103 FAIL=0 SKIP=0`
- Host PCI: `35 PASS / 0 FAIL / 0 SKIP`
- Host TushiFS: `SUMMARY pass=115 fail=0`
- Boot: `BOOT-TESTS PASS=61 FAIL=0 SKIP=0` (regressioni M1+M2+M3
  incluse, RAM 128/256/512 MiB, fault indotti, persistenza due
  boot, corruzione rifiutata)
- Screendump: `docs/m3-boot.png`, `docs/m4-boot.png`

Revisione avversaria indipendente M4: finding corretti con
regressioni host permanenti — auto-format solo su device
interamente zero (scan completo; zero-superblock con dati dopo =
CORRUPT), selftest storage mai panicking e su nomi
`/.tushi-selftest*` (errori = boot degradato), fd chiusi
all'uscita del processo, claim crash-consistency ridimensionata
all'ordine scritture senza barriere, fsck-lite al mount (bitmap
azzerata/blocchi condivisi rifiutati), leak blocco indiretto su
ENOSPC, fd path+inode con EBADF su unlink+recreate, disco RO con
EROFS, slot open riservato prima delle mutazioni, dirent con nomi
illegali rifiutate, seek overflow, fd troncati, BAR PCI tipo 01,
INTx-disable in polling, used.len VirtIO validata.

## Risultati M5+M6 (2026-12-25)

Host: parser ELF64 ostile 48, parser PE32+ ostile 57 (troncati,
overlap, overflow, entry fuori sezione, W+X, import/export/reloc
malformati), oltre a regressioni M1-M4. Boot QEMU disco popolato
da mkimage: hello da /bin con argv/env/auxv/mmap exit 42
(`EXEC-FS-OK`), shell --selftest (`SHELL-OK`) e shell interattiva
via socket seriale con input UART reale (help/ls/cat/echo/run/
exit + respawn), permtest uid 1000 negato (`PERM-DENIED-OK`),
ELF troncato e PE con DLL assente rifiutati (`EXEC-REJECT-OK`,
`PE-REJECT-OK`), linux_hello statico (`LINUX-APP-OK`, exit 7),
win_hello PE con kernel32 nostra (`WINDOWS-APP-OK` x2 incl.
base forzata con relocazioni `PE-RELOC-OK`, exit 9), accounting
frame esatto attorno alle app compat (`COMPAT-REAP-OK`), boot
M5-only senza app compat (M6 skip dichiarato), boot senza disco
e corrotto degradati senza M5/M6 OK.

Run `make test` (2026-12-25, QEMU/OVMF q35):

- Host: 103 + 35 + 115 + `ELF64-HOST PASS=48` + `PE32-HOST PASS=57`
- Boot: `BOOT-TESTS PASS=67 FAIL=0 SKIP=0` (regressioni M1-M4
  incluse)
- Screendump: `docs/m5-boot.png`, `docs/m6-boot.png`

Revisione avversaria indipendente M5+M6 (parser fuzzati host
800k mutazioni ASAN/UBSAN senza crash): corretti FS/GS base
riscritti incondizionatamente a ogni switch, zombie orfani
reparentati e reapati da idle, ET_DYN con PT_DYNAMIC rifiutato
ENOEXEC, owner uid + generation negli inode (bit owner, chmod
owner, fd non rediretto da unlink+recreate), execute sugli
antenati, race buffer listdir, PROT_NONE non-presente, rollback
mmap/brk esatto, cap reloc/thunk, TLS nella DLL rifiutato,
ReadFile console a una read, prlimit64 ENOSYS onesto, drain IRQ
seriale limitato. Regressioni host: dynamic-reported, page-overlap.

## Risultati M7+M8 (2026-12-25)

Suite da `make clean && make test`:

- Host: 103 + 35 + 115 + `ELF64-HOST PASS=48` + `PE32-HOST PASS=57`
  + `GFX-HOST PASS=52` (primitive grafiche, scancode PS/2 incl.
  keypad, dimensione protocollo GUI)
- Boot: `BOOT-TESTS PASS=82 FAIL=0 SKIP=0` (regressioni M1-M6
  incluse; il disco principale ora autostarta il desktop)
- Scenario GUI con input PS/2 iniettato via monitor QEMU
  (sendkey/mouse_move/mouse_button, calibrazione cursore a passi
  <=100px): desktop Welcome+Explorer, F2 tema light/dark con
  assert pixel top bar, click dock per Terminal/Text/Calculator/
  Task Manager/Settings, `TERM-ECHO ciao42`, Text salva
  (`TEXT-SAVED bytes=75`), `CALC-RESULT=42`, Task Manager elenca
  processi reali, Settings tema light/dark, drag finestra
  (`WM-DRAG-OK`), chiusura (`WINDOW-CLOSED`), marker
  `GFX-OK INPUT-OK WM-OK DESKTOP-OK TUSHI-NEXT-M7-OK
  TUSHI-NEXT-M8-OK`
- Reboot sullo stesso disco: tema light persistito
  (`DESKTOP-OK theme=light`) e testo salvato riletto
  (`TEXT-LOADED bytes>=75`)
- Frame full-screen 1280x800 misurato: ~1 tick (10 ms) composite+
  present in QEMU (`frame_ticks_x10=8..10`); nessun claim 60 fps
- Screendump: `docs/m7-desktop.png`, `docs/m8-desktop.png`

Revisione avversaria indipendente M7/M8: corretti dimensioni
finestra non validate contro la shm (crash/leak desktop), desktop
che poteva mappare shm di altri client (ora `shm_map_for` con
owner atteso verificato dal kernel), FB claim squattabile (ora
solo processo desktop), HELLO duplicati e identita' app da titolo
falsificabile (ora da pid spawnato), THEME_SET/LAUNCH da pid senza
finestra, eventi critici persi in mailbox piena (retry limitato +
move solo a finestra focalizzata), client bloccati su send (retry
limitato) e orfani dopo respawn desktop (re-register), IRQ PS/2
che scartavano byte dell'altro device (drain unico con routing
AUX), overflow ring che scartava key/button (ora solo move),
overflow int64 Calculator, Text che troncava file grandi in save
(ora sola lettura), Terminal `run` bloccante, RTC letto due volte,
quota shm per processo, lock output seriale unico klog/console.

## M9/M10 (tests/boot_m9m10.py, dentro make test-boot)
- M9 boot con AHCI disk dedicato + piix3-usb-uhci usb-kbd/usb-mouse
  + AC97 WAV capture + virtio-net su socket netdev verso peer Python
  (DHCP/ARP/ICMP/DNS/TCP su Ethernet reale; egress UDP host bloccato
  dalla sandbox, DNS proxy slirp irraggiungibile pcap-verificato):
  marker ACPI/AHCI/AHCI-TUSHIFS/USB-HID/AUDIO/DHCP/PING/DNS/TCP/NET/
  TUSHI-NEXT-M9-OK, WAV analizzata RMS+frequenza ~440 Hz, secondo
  boot AHCI-PERSIST-OK. Input USB iniettato via monitor dopo
  USB-READY (sendkey/mouse_move), distinto dai report PS/2.
- M10: boot immagine GPT slot A; installer da shell seriale su disco
  virtuale blank (INSTALL-OK, payload Linux userspace incluso);
  boot dal solo disco installato (INSTALLED-USER-OK, desktop
  non-blank, screenshot docs/m10-desktop.png); check userspace
  Linux da installato (`/etc/installed-linux-check.sh` uid 1000:
  applet BusyBox incl. touch, make/tar/gzip, curl HTTPS +
  bundle CA, Lua, SQLite, CPython selftest exit 54, git repo
  cycle, cairo/font exit 55, sed/grep/ls/mawk glibc, ld-musl;
  INSTALLED-LINUX-OK + sotto-marker PYTHON/GIT/CAIRO/
  CA-BUNDLE/CURL-HTTPS/TOUCH-OK + exit 0); update corrotto
  rifiutato, update buono
  slot B, reboot slot B, rollback, reboot slot A, KERNEL.ELF
  corrotto host-side -> recovery slot B (RECOVERY-OK).
- Host test nuovi: acpi, net parser, fat32+sha256/hmac+update pkg,
  gpt, ahci, uhci, ac97 (conteggi nella run da clean).
- Revisione avversaria indipendente M9/M10: corretti self-test a
  ogni boot (ora gate /etc/m9-selftest solo su dischi live/test,
  init produzione USB/net + poll in init loop), chiave update
  fixture non copiata di default, stack smash username installer,
  FAT32 mount bounds/coverage FAT + updater confinato alla ESP,
  GPT overlap rifiutati + GUID TushiFS unificato make-gpt/kernel,
  AHCI nel registry dischi VFS + candidate falliti claimed, AC97
  DMA non liberata se engine non halted, cfg bootloader strict,
  updater valida ELF e ripristina versione al rollback, ARP solo
  sollecitato/coerente. Limiti residui dichiarati: root-from-AHCI
  NOT TESTED, niente trial-boot counter, processi uid 0.

## CI (M11 fase 2, conteggi fase 4)

`.github/workflows/ci.yml`, tre job paralleli su ubuntu-24.04,
trigger push/pull_request/workflow_dispatch, log come artifact
(`upload-artifact`, `if: always()`, retention 14 giorni):

1. **host** (timeout 20m): apt clang/lld/gcc/make/python3/mtools/
   musl-tools + curl/openssl/bzip2 (M17 Mbed TLS) +
   xz-utils/binutils (track D/F: fetch+build sorgenti pinnate
   make/tar/gzip/curl + CA bundle Mozilla cacert pinnato,
   curl --with-mbedtls lib M17, readelf static proof) +
   libc6/sed/grep/libpcre2-8-0/libacl1/libselinux1 +
   coreutils/mawk/libattr1 (file host track C+E glibc
   copiati a build time, `make
   glibc-verify` prerequisito immagine: assenza/divergenza =
   failure rumoroso, mai skip),
   `make` completa, `make test-host` con assert conteggi: 18 suite,
   PASS totale >= 1103, FAIL = 0.
2. **boot** (timeout job 60m, step 50m): apt come sopra +
   qemu-system-x86/ovmf/python3-pil/sbsigntool + pacchetti glibc
   host come sopra (PIL apposta: niente
   SKIP PNG), verifica esplicita QEMU/OVMF/PIL + file host
   ld-linux/libc.so.6/sed/grep/libpcre2/libacl/libselinux
   presenti (assenza =
   failure), `make test-boot` — QEMU UEFI M1-M10 inclusi compat
   Linux/Windows, installer e update A/B/rollback/recovery, che
   stanno dentro la suite boot — con assert
   `BOOT-TESTS PASS>=197 FAIL=0 SKIP=0` (peer M17 su porta
   host effimera). Artifact: log, seriali,
   screendump PPM, WAV.
3. **release** (timeout 20m): apt come host (inclusi pacchetti
   glibc track C), `make release`, `sha256sum -c
   SHA256SUMS`, artifact con immagini+note+log. Artefatto CI interno,
   non release pubblica: il system image contiene fixture di test
   (seed test pubblicato, pacchetti fixture, app bad-*).

SKIP mai successo silenzioso: baseline PASS dichiarate nel workflow
e qui; abbassarle e' una regressione di copertura, alzarle quando si
aggiungono test. Escluso da CI, con motivo: hardware reale
(niente device; Secure Boot OVMF snakeoil, SMP -smp 4 e NVMe
sono invece nella suite boot), rete slirp/Internet (peer locale
nella suite), power-loss (restart pulito soltanto). Comandi CI
simulati uno per uno in locale (M11 fase 4): make clean && make
test rc=0, host 836/0, boot 154/0/0,
YAML valido. La prova CI vera resta **NOT TESTED** finche' il push
del branch non produce una run GitHub Actions verde: fino ad allora
non dichiarare "CI verde".

## NOT TESTED (dichiarati)

Hardware reale, Secure Boot reale/di produzione, scheduler
multi-core (AP solo kernel idle/work, ADR-012), risoluzioni GOP
oltre 1024x768/1280x800/1920x1080, GPU acceleration, xHCI/
HDA/e1000, dischi fisici, rete su slirp/Internet reale (peer locale
soltanto, vedi sopra), durabilità
power-loss (persistenza provata solo su restart QEMU pulito),
run CI GitHub Actions reale (workflow pronto M11 fase 2, in attesa
di push), dynamic linking ELF/PE, app Linux/Windows di
terzi o con libc/CRT veri, DllMain/SEH/TLS, thread/fork/segnali.
Vedi ROADMAP per quando arrivano.

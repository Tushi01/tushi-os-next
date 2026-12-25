# M11 Audit — Tushi OS NEXT (fase 1 della direttiva M11)

Audit codice-vs-docs su branch `feat/m11-stabilization`, base locale
`147d44c` (GPL-3.0), M0–M10 dichiarate implementate e provate in QEMU.
Metodo: lettura di docs e codice reale, verifica a campione con grep e
lettura mirata dei percorsi critici (init/uid, syscall raw-disk, FB claim,
bootloader A/B, updater/installer, self-test in-kernel, compat, net,
limiti statici), più run locale completa `make clean && make test`
(conteggi in fondo). Le label non sono state prese per buone: dove docs e
codice divergono, vince il codice e il finding lo dice.

Scala: severità = impatto × probabilità nel contesto attuale (prototipo
QEMU, single-user, hardware reale NOT TESTED). "Sicurezza" qui significa
confini reali tra processi/dischi/update, non claim da prodotto finito.

## Verdetto sintetico

La base M0–M10 è reale e coerente: bootloader UEFI proprio con slot A/B,
kernel higher-half W^X, scheduler preemptive ring 3, TushiFS/VFS, loader
ELF/PE con personality, desktop ring 3, driver QEMU (AHCI/UHCI/AC97/
virtio-net) e installer/updater esistono nel codice e sono esercitati
dalla suite boot. I limiti dichiarati principali (hardware reale, Secure
Boot, SMP/APIC, dynamic linking, app terze, journaling) sono veri.

I problemi veri sono di **stabilizzazione**, non di esistenza feature:
1. non esiste ancora un confine di privilegio (tutti uid 0);
2. la catena di fiducia boot/update è simmetrica e senza trial-boot;
3. i self-test girano nel kernel di produzione a ogni boot;
4. la CI non esegue la suite QEMU (fase 2, questo branch);
5. una parte delle docs secondarie è rimasta a milestone vecchie e
   afferma il falso (corretta in commit separato, solo docs).

## Finding rankati

### F1 — ALTA · sicurezza · Nessun confine di privilegio: tutti i processi uid 0
Verifica: `kernel/main.c` init spawna desktop e shell con `spawn_opts_t`
azzerata (`opts.uid` mai impostato → 0); spawn da syscall eredita
`t->uid` (`kernel/syscall.c:319`); solo i self-test usano uid 1000
(`kernel/m5_test.c`, permtest). Le syscall raw-disk DISK_READ/WRITE e
SETUID sono "root only" (`kernel/syscall.c`), ma root è chiunque:
qualsiasi app nativa/Linux/Windows eseguita può leggere/scrivere settori
grezzi di ogni disco registrato, inclusi ESP e root. Permessi file,
installer `--yes`, gate updater sono quindi igiene, non sicurezza.
Dichiarato onestamente in `docs/HARDWARE.md` e release notes, ma è il
primo blocco per qualunque uso multiutente o app non fidate.
Dipendenze: account/login, uid per desktop/shell/app, capability per
installer/updater/display. → Fase 3.

### F2 — ALTA · sicurezza/reliability · Catena di fiducia boot/update debole
Verifica: bootloader non firmato, Secure Boot NOT TESTED
(`boot/boot.c`: "No Secure Boot verification yet"); kernel ELF validato
strutturalmente ma non autenticato; update = SHA-256 + HMAC-SHA256 con
chiave condivisa in `/etc/update.key` (`apps/updater.c`,
`kernel/update_pkg.h`), presente come fixture pubblicata nell'immagine
live (0644 via mkimage) e copiata nell'installato solo con flag esplicito
di test. Un default install non ha chiave → nessun percorso di
provisioning reale documentato. Chi legge la chiave (con F1: chiunque)
forgia pacchetti. Manca firma asimmetrica con chiave pubblica nel
bootloader/updater e chiave privata fuori dal device. → Fase 3.

### F3 — ALTA · reliability · A/B senza trial-boot counter
Verifica: il bootloader ripiega sull'altro slot solo se quello scelto è
assente/invalido come ELF (`boot/boot.c`, RECOVERY-OK); un kernel valido
che panica o si blocca dopo il salto non viene mai marcato cattivo.
L'updater committa `package_version` al momento dell'apply
(`apps/updater.c`, dichiarato nel codice), non dopo un boot riuscito
dello slot B. Un update "buono" ma che non boota = sistema fermo sullo
slot cattivo finché l'utente non corregge `tushi.cfg` a mano.
Serve: contatore tentativi in ESP, commit dopo boot-ok, rollback
automatico. → Fase 3.

### F4 — ALTA · reliability/sicurezza · Self-test nel kernel di produzione
Verifica: `kernel/main.c` esegue a ogni boot `m3_selftest()`,
`m4_selftest()`, `m5_selftest()`, `m6_selftest()` senza gate; solo M9 è
gated da `/etc/m9-selftest`. M4 scrive/verifica un file persist da
200 KiB, M5 crea `/etc/secret` e spawna permtest, M6 esegue le app compat
se presenti — e l'installer copia nell'installato anche `linux-hello`,
`win-hello.exe`, `win-bad.exe`, `bad-elf` (`apps/installer.c`), quindi
anche un sistema installato riesegue le prove compat a ogni avvio.
Costi: tempo di boot, scritture su disco, superficie d'attacco (parser
ELF/PE esercitati su file di sistema), rischio che un self-test
degradato mascheri un guasto vero. I marker servono alla suite boot:
vanno dietro un gate unico (file di test o build flag), come già M9.
→ Fase 3 (gate) / Fase 6 (build di release senza test).

### F5 — MEDIA-ALTA · sicurezza · Identità display server per nome processo
Verifica: `sys_fb_claim` (`kernel/display.c`) concede il framebuffer a
chi ha nome processo esattamente `desktop` (basename del path exec).
Qualsiasi binario copiato/spawnato come `desktop` può squattare il
display quando il desktop vero è uscito (finestra di respawn in init) e
con esso l'input (`input_read` è solo per il FB owner). Con F1 è
sfruttabile da qualunque app. Serve identità non falsificabile: pid
registrato da init o capability passata allo spawn del desktop.
Positivi verificati: claim esclusivo, shm_map_for con owner atteso,
quota shm per processo. → Fase 3.

### F6 — MEDIA · memory-safety · Hardening assente oltre W^X
Verifica: `-fno-stack-protector` in tutti i flag (boot/kernel/user/
compat, Makefile); nessun enable SMAP/SMEP trovato (CR4 = PAE|PGE|
OSFXSR|OSXMMEXCPT in `kernel/main.c`); basi fisse (kernel higher-half
fisso, user 0x400000, PE 0x140000000): niente KASLR/ASLR; `getrandom`
Linux e AT_RANDOM sono xorshift da tick/pid, dichiarati non
crittografici (`kernel/syscall.c`, `kernel/process.c`); porte effimere,
DNS TXID e TCP ISN derivano dai tick PIT (`kernel/net.c`), prevedibili.
Positivi verificati: W^X per segmento kernel/user/PE, NX, guard page,
`copy_from/to_user` con validazione pagine USER/WRITE
(`kernel/process.c`), cap su trasferimenti e mmap W+X rifiutata.
Priorità: canary kernel/user, SMAP/SMEP se CPU lo supporta, sorgente
random vera (RDRAND/virtio-rng con fallback dichiarato). → Fase 3.

### F7 — MEDIA · reliability · TushiFS senza journaling, limiti stretti
Verifica: `docs/STORAGE.md` descrive correttamente ordine scritture
senza barriere tra passi: power-loss può persistere gli update in
qualsiasi ordine; fsck-lite al mount rifiuta inconsistenze (sicuro ma
rende il volume non montabile invece di ripararlo); file max ~4 MiB
(12 diretti + 1 indiretto, `fs/tushifs.h`), disco supportato ≤256 MiB,
niente rename/link/timestamp; auto-format solo su disco virtio
interamente zero (verificato, scan completo) — ma un disco dati
azzerato per errore viene formattato in silenzio al primo boot.
Persistenza provata solo su restart QEMU pulito; power-loss NOT TESTED.
→ Fase 4 (journaling o copy-on-write metadata, fsck riparatore,
limiti dichiarati in installer).

### F8 — MEDIA · complessità/scalabilità · Limiti statici ovunque
Verifica a campione: heap kernel arena fissa 1 MiB
(`kernel/main.c` HEAP_PAGES=256), TASK_MAX 32, fd 16/processo, open
globali 32, dischi registrati max 6, frame per processo max 4096
(~16 MiB, tabella statica in `process_t`), shm max 32 oggetti/8 MiB,
FB claim cap 8192 pagine, VFS un mutex globale, driver polling una
richiesta alla volta, net con un waiter e una connessione TCP attiva,
scheduler single-CPU PIC/PIT senza aging (starvation per design).
A 1280×800 regge (misurato); risoluzioni GOP superiori NOT TESTED e il
desktop (backbuffer+wallpaper) è già vicino al cap frame. Ogni limite
va o alzato con misura o dichiarato come vincolo di prodotto.
→ Fase 4 (hardware/risoluzioni) e Fase 6 (budget risorse).

### F9 — MEDIA · compat · Compatibilità stretta e in parte non esercitata
Verifica: tabelle `docs/COMPAT-LINUX.md`/`COMPAT-WINDOWS.md` coerenti
col codice a campione (16 export kernel32, syscall Linux elencate nel
dispatcher). Ma: solo app nominate nostre (linux_hello nostdlib,
win_hello senza CRT), dynamic linking rifiutato ENOEXEC, niente
libc/CRT veri, DllMain mai chiamato, TLS directory = rifiuto, niente
SEH/thread/fork/segnali/pipe/dup; molte syscall Linux
"IMPLEMENTATA NON TESTATA" (open/stat/writev/access/futex/arch_prctl…)
e futex è un minimo single-thread che risponde ETIMEDOUT. Il rischio
non è il claim (onesto) ma regressioni silenziose nelle API non
esercitate. → Fase 5 (app reali terze piccole, musl statico, matrice
esercitata, poi dynamic linking per gradi).
**Stato dopo fase 5 (2026-12-25):** pipe/segnali/fork/clone+futex/
dynamic ELF con ld nostro, DllMain/TLS/LoadLibrary/CreateThread/
user32 implementati e provati da app nominate (linux-posix,
linux-dynamic, win-posix, win-gui; ADR-013, matrici aggiornate).
Restano dichiarati: musl/glibc e app terze NOT TESTED, socket
Linux ed execve ENOSYS, SEH assente, heap Win32 non thread-safe.

### F10 — MEDIA · non testato · Hardware reale e device moderni assenti
Verifica: HCL onesta (`docs/HARDWARE.md`): tutto solo QEMU q35/OVMF.
UHCI only (xHCI/EHCI/OHCI e mass-storage pianificati: su hardware
moderno l'USB HID reale è quasi sempre xHCI), niente NVMe/HDA/e1000/
GPU, AHCI polling, root-from-AHCI presente nel codice
(`fs/vfs.c` registra AHCI e può montare root GPT da lì) ma NOT TESTED,
ACPI solo parsing tabelle (niente AML/power), GOP testata solo
1280×800. Il primo boot su ASUS/Acer è il gate che può invalidare
assunzioni firmware (AllocatePages a indirizzo fisso senza fallback,
`docs/BOOT.md`). → Fase 4.

### F11 — MEDIA · copertura test · Suite forte ma monolitica e senza fuzz in repo
Positivi: host test ASan/UBSan su logica pura (ELF/PE/TushiFS/FAT32/
GPT/PCI/ACPI/net/gfx/driver decode), boot test con marker esatti,
negativi, fault indotti, persistenza due-boot, GUI con input iniettato,
installer/update end-to-end. Buchi: scheduler/process/syscall/display/
VFS/net integration provati solo via marker QEMU (niente host test del
dispatcher); il fuzzing parser citato in TESTING.md (800k mutazioni)
non ha harness versionato nel repo, quindi non è riproducibile in CI;
nessuna metrica di coverage; formati summary host incoerenti tra suite
(`PASS=/FAIL=`, `SUMMARY pass=`, `N PASS / N FAIL`); boot test
sequenziale unico (~20 boot QEMU) sensibile ai timing GUI sotto TCG;
export PNG dipende da PIL e conta come SKIP (3 punti) se assente.
CI boot assente fino a questa fase. → Fase 2 (CI) e Fase 6 (fuzz
harness, coverage, split suite).

### F12 — BASSA-MEDIA · build/release · Riproducibilità e versioni
Verifica: build one-command reale (`make`, `make test`, `make release`
nel Makefile), `-Wall -Wextra -Werror` ovunque. Ma: versione
0.1.0-rc1 hardcoded in Makefile e docs; PE/FAT con timestamp → non
bit-riproducibile (dichiarato); toolchain CI non pinnata (apt floating
su ubuntu-24.04); dipendenze header grossolane (ogni oggetto kernel
dipende da tutti gli header kernel) e incomplete per alcune app
(es. oggetti GUI non dipendono da tutti gli header SDK usati) → build
incrementali possono mancare rebuild; `make release` include nel
system image fixture di test (chiave update pubblicata, pacchetti,
app bad-*) senza separazione release/test. → Fase 2/6.

### F13 — BASSA · docs errate · Docs secondarie rimaste a milestone vecchie
Verifica: README di `compositor/`, `installer/`, `exec/`, `fs/vfs/`,
`fs/tushifs/` dicono "PIANIFICATO, nessun codice" mentre il codice
esiste altrove (apps/desktop.c, apps/installer.c, exec/*.c, fs/*.c);
`arch/x86_64/README.md`, `kernel/README.md`, `drivers/README.md`,
`mm/README.md`, `compat/*/README.md` fermi a M2/M6 "in corso";
`docs/BOOT.md` dice kernel linkato a 1 MiB (è higher-half da M2);
`ARCHITECTURE.md` ha sezioni "pianificato M3/M4" e "compat zero in M1"
senza stato attuale; `SECURITY.md` fermo a M1 ("firme pianificate
M10"); `docs/STORAGE.md` dice permessi non enforced e niente AHCI
(entrambi superati); `docs/SCHEDULER.md` limiti M3 (niente mmap/loader
FS) superati; `docs/DESKTOP.md` dice USB HID NOT TESTED (M9 lo prova);
`docs/COMPAT-LINUX.md` cap processo 8 MiB/2048 pagine (ora 4096/~16
MiB); `BUILDING.md` output `make` incompleto; `TESTING.md` descrizione
suite ferma a M1 (i risultati storici restano validi). Corrette in
commit separato solo-docs su questo branch; le sezioni storiche per
milestone non sono state riscritte, è stato aggiunto lo stato attuale.

### F14 — BASSA · inconsistenze minori
- `CHANGELOG.md` M7: host test grafica "50", TESTING.md dice 52
  (conteggio reale da run locale in fondo; allineare al numero vero).
- `syscall.h`: commento DISK_INFO dice "index counts virtio-blk disks",
  ma il registry include anche AHCI (`fs/vfs.c`).
- Directory placeholder vuote (`compositor/`, `desktop/`, `graphics/`,
  `installer/`, `libc/`) con solo README: il codice vero vive in
  `apps/`+`sdk/`+`kernel/display.c`; la mappa repo in ARCHITECTURE
  non lo riflette. Decidere: spostare o documentare la mappa reale.
- `tests/__pycache__` presente nel tree locale (gitignored, ok).

## Cose verificate sane (campione)
- W^X/NX kernel e user, fault indotti con CR2/error bit attesi.
- Validazione puntatori utente e cap trasferimenti; argomenti ostili
  respinti da ring 3 (HOSTILE-OK).
- Parser ELF/PE ostili con host test negativi; import DLL assente e
  ELF troncato rifiutati senza eseguire codice.
- TushiFS: corruzione rifiutata, fsck-lite anti blocchi condivisi,
  auto-format solo disco interamente zero, fd non rediretto da
  unlink+recreate (generation).
- Installer: preflight prima di cancellare, rifiuta root disk e
  assenza `--yes`, username validato; updater: verifica prima di
  scrivere, allowlist target, versione monotona, rollback ripristina
  versione.
- Net: ARP solo sollecitato/coerente, checksum e parser host-testati,
  ENOSYS onesto fuori tabella.
- Display: claim esclusivo, input solo owner, shm owner-checked,
  quota per processo, munmap non libera frame altrui.

## Piano M11 ordinato (fasi 2–6), motivato dai finding

Fase 2 — CI completa (questo branch): build + host test, boot test
QEMU M1–M10 (include compat, installer, update) e release come job
paralleli, log come artifact anche in failure, SKIP mai silenzioso
(conteggi asseriti). Chiude il buco F11/F12 più urgente: senza CI QEMU
ogni fase successiva regredisce in silenzio. → F11, F12.

Fase 3 — Sicurezza e confini: uid reali (desktop/shell/app non-root,
login o utente iniziale dall'installer), capability per raw-disk/
display/installer, identità desktop non per nome (F5), firma update
asimmetrica + provisioning chiave + piano Secure Boot (F2),
trial-boot counter con commit post-boot (F3), gate self-test (F4),
canary/SMAP-SMEP/random vero (F6). È la fase che trasforma i gate
esistenti da igiene a confine. Dipende da Fase 2 per non regredire.

Fase 4 — Hardware e storage: primo boot reale ASUS/Acer con HCL
aggiornata dai fatti, xHCI HID, NVMe o AHCI root testato, risoluzioni
GOP multiple con budget frame desktop (F8/F10), TushiFS journaling o
metadata COW + fsck riparatore + limiti file/disco rivisti (F7).
Dipende da Fase 3 solo per non esporre raw-disk a tutti su hardware
vero.

Fase 5 — Compatibilità profonda: esercitare le API "implementata non
testata" con app reali piccole di terzi, musl statico poi dynamic
linking ELF (ld.so) per gradi, Win32: DllMain, TLS, SEH, threading,
windowing minimo, CRT reale; matrice COMPAT aggiornata solo con prove
(F9). Ogni gradino con app nominata e test in CI (Fase 2).

Fase 6 — Stabilizzazione/release: fuzz harness versionato per parser
ELF/PE/FS/net in CI, coverage host, split boot suite per tempi,
build riproducibile o dichiarata con SOURCE_DATE_EPOCH, versione da
unica sorgente, separazione artefatti release/test, docs generate o
controllate contro il codice (F11–F14). Gate: release solo con CI
verde completa e limiti NOT TESTED espliciti.

## Run locale di verifica (audit)
`make clean && make test` su questo branch (QEMU 8.2.2, OVMF
2024.02, clang 23, gcc 13): **exit 0 in 5m22s**, host **778 PASS /
0 FAIL** nelle 13 suite, boot **BOOT-TESTS PASS=129 FAIL=0 SKIP=0**.
Prima run della giornata fallita 70/56 per QEMU/OVMF assenti in
locale (pacchetti apt effimeri spariti, estrazione .deb incompleta
senza moduli TCG/rom): non un difetto del codice, ma la prova che
l'ambiente locale non e' affidabile quanto la CI della fase 2.

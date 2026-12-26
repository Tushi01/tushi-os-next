# FreeTNU vs Tushi OS NEXT — piano benchmark riproducibile

Compagno di [FREETNU_VS_TUSHI_MATRIX.md](FREETNU_VS_TUSHI_MATRIX.md),
[ARCHITECTURAL_GAP_ANALYSIS.md](ARCHITECTURAL_GAP_ANALYSIS.md) e
[TUSHI_OPTIMIZATION_PROPOSALS.md](TUSHI_OPTIMIZATION_PROPOSALS.md).

**Stato: ogni benchmark in questo documento è `NOT TESTED`.** Nessun numero di
performance è riportato, perché nessun benchmark è stato eseguito. Non
inventare numeri: un item diventa "misurato" solo dopo run reali archiviate
(log seriali grezzi + script + hash binario + config completa).

## 0. Tentativo effettuato e blocco esatto

La missione chiedeva di tentare build/boot FreeTNU in QEMU e, se fattibile
senza modifiche invasive, eseguire almeno un micro-workload identico su
entrambi. **Non è stato possibile**, per un blocco preciso:

> Il clone FreeTNU (`7473eb966a0527348ce101003e2485bf7e183fbc`, BSD-2-Clause,
> in sola lettura fuori dal repo Tushi) **ha fallito un controllo di rischio
> esecuzione**. Vincolo vincolante: vietato buildare/eseguire/testare FreeTNU,
> lanciare suoi make/cargo/script o git nella directory; consentita solo
> lettura testo. Serve **approvazione esplicita dell'utente che nomini
> l'esecuzione di FreeTNU** per sbloccare; un generico "vai avanti" non basta.

Blocchi tecnici secondari (dopo lo sblocco): localmente rustc/cargo/zig
assenti, tre submodule FreeTNU vuoti nel clone (`invidio`,
`kernel/compat/bsd`, `kernel/compat/nvidia` — build userland/kernel
prevedibilmente impossibile senza), fetch di rete previsti dalla build
(Limine v9.6.7-binary pinnato, pacchetti universev2), path OVMF del Makefile
FreeTNU inesistenti localmente, RAM host limitata, **`/dev/kvm` assente →
solo QEMU TCG**.

Quindi: build/boot FreeTNU `NOT TESTED`, micro-workload identico `NOT TESTED`,
con passi di sblocco sicuro in §6. Il resto del piano è pronto da eseguire.

## 1. Fattibilità del workload identico (da lettura codice)

**Sì, tecnicamente fattibile con lo stesso ELF statico**, caso raro e
prezioso: entrambi espongono ABI syscall Linux x86_64 e loader ELF64
(statico ET_EXEC e dinamico ET_DYN/PT_INTERP). FreeTNU dichiara binari
glibc/musl non modificati (evidenza: `kernel/src/syscall/`, `proc/elf.rs`,
test statici musl); Tushi ha app musl statiche vere in self-test
(`musl-gcc -static` nel Makefile) e le syscall chiave presenti
(fork/clone/execve/mmap/pipe/futex/socket/clock_gettime; clone3 ENOSYS
dichiarato in entrambi).

- **Un solo binario:** sorgente C99 unico, compilato una volta
  `musl-gcc -static -O2` (flag registrati, SHA-256 registrato; musl-gcc è
  presente localmente, zig no: scegliere uno e non cambiarlo tra gli OS),
  sottocomandi + probe `--check` di equivalenza funzionale prima di misurare.
  Raw syscall dove conta (niente wrapper libc che cachano, niente stdio nel
  loop misurato), checksum di verifica stampato a fine run.
- **Iniezione asimmetrica, binario identico:** FreeTNU via disco ext2 IDE da
  montare (metodo dei loro test, `tests/progs/build.sh` → `progs.img`) senza
  modificare l'ISO; Tushi via bake mkimage in `disk.img` TushiFS. Cambia il
  contenitore, non l'ELF: per i benchmark FS è parte dell'oggetto misurato e
  va dichiarato; per gli altri si neutralizza con warmup/page cache calda.
- **Intersezione ABI:** il workload comune usa solo syscall presenti e
  semanticamente equivalenti in entrambi, verificato dal probe `--check`
  (stesso esito/errno atteso). Se una syscall misurata diverge, quel item è
  **NON CONFRONTABILE** e si riporta come tale: non si "adatta" in silenzio.
  Varianti equivalenti ammesse solo di setup (path/fd), documentate riga per riga.
- **Ambiente guest da controllare:** edizione FreeTNU minimal, nessun servizio
  extra; Tushi senza desktop attivo nei micro-benchmark (o dichiarato);
  stessa RAM guest (default diversi: 1–2 GiB vs 256 MiB → fissare es. 2 GiB,
  verificando il boot Tushi a 2 GiB: NOT TESTED); processi di background dichiarati.
- **Orologio:** entrambi `clock_gettime(CLOCK_MONOTONIC)` (FreeTNU anche vDSO;
  Tushi sempre syscall). Il binario si auto-calibra (overhead timer con loop
  vuoto) e riporta tempo guest + wall-clock host tra marker seriali,
  dichiarando quale è primario. In TCG nessuno dei due è tempo hardware.

### Workload minimo identico (sottocomandi)

| Sottocomando | Syscall | Note equivalenza |
|---|---|---|
| `syscall-getpid` | getpid raw loop | ingresso/uscita kernel quasi vuoto |
| `syscall-write-null` | write /dev/null 1B e 4KiB | verificare /dev/null in probe; mai seriale nel loop |
| `pipe-pingpong` | pipe+fork+read/write 1B/64B | context switch + wakeup |
| `fork-exit` / `fork-exec` | fork+wait4; fork+execve(self)+wait4 | /proc/self/exe da probe, altrimenti path noto argv |
| `mmap-fault` | mmap anon MAP_PRIVATE, touch 1B/pagina, munmap | demand-zero; su Tushi oggi eager: differenza è l'oggetto |
| `cow` | alloc+touch, fork, figlio scrive tutto | su Tushi fork eager: misura il gap P0-1 |
| `fileio` | openat/write/read/lseek/fsync/unlink | cwd/FS dichiarato per tier (§3.4) |
| `sock-loopback` | TCP 127.0.0.1 ping-pong+bulk, UDP echo | porta effimera, checksum payload |

## 2. Ambiente locale verificato (2026-12-26, solo versioni)

QEMU 8.2.2 · **niente /dev/kvm → solo TCG** · OVMF 4M presente
(`/usr/share/OVMF/OVMF_CODE_4M.fd`) · gcc 13.3, clang 23.1.8, musl-gcc
presenti · rustc/cargo/zig assenti · xorriso 1.5.6, mtools, python3 3.12 ·
host 4 CPU, ~7,8 GiB RAM (VM benchmark ≤2 GiB, una alla volta, host scarico).
QEMU locale più vecchio di quello citato nei docs FreeTNU (11.1.4): risultati
TCG locali non confrontabili con numeri upstream senza dichiarare versione.
Nessuna suite benchmark esiste in nessuno dei due repo; riusabili gli harness
QEMU (FreeTNU `tools/qemu_script.py`/`vmprof.py`, Tushi `tests/boot_test.py`)
dopo lo sblocco. FreeTNU dichiara VirtIO testato solo in TCG, mai KVM; Tushi
dichiara desktop su hardware reale NOT TESTED (boot ASUS TESTED limitato a UEFI/kernel/GOP/RAM): entrambi i lati sono onesti, il
piano li prende sul serio.

## 3. Piano per famiglia

### 3.0 Regole comuni (valgono per tutte)

- **Config QEMU identica e registrata:** stessa versione, `-machine q35`,
  stessa RAM (proposta 2 GiB), serie principale **1 vCPU** (isola costo kernel
  senza contesa/BKL/single-core), serie SMP 4 separata e dichiarata, stesso
  `-cpu` per entrambi (da scegliere e verificare boot entrambi: NOT TESTED),
  `-display none`, seriale su file, `-no-reboot`, `-nic none` salvo networking,
  dischi raw con stesso `cache=` dichiarato (writeback vs none cambia fsync:
  fissare, serie separata se serve), firmware UEFI/OVMF per entrambi o
  differenza dichiarata (il firmware non entra nella misura).
- **Stesso binario:** un ELF, SHA-256, stessi argv/env/cwd/ulimit, compilatore
  e flag registrati, sorgente versionato fuori dai repo sotto test.
- **Statistica:** ≥3 run warmup scartate, **N≥30 run** indipendenti (processo
  nuovo; N≥10 dichiarato per item lunghi), ordine OS alternato/randomizzato,
  una VM alla volta, host scarico. Riportare **mediana, media, p95, p99, min,
  IQR/deviazione, N**, intervallo bootstrap sulla mediana; mai solo la media;
  outlier riportati, mai rimossi in silenzio.
- **Doppio orologio:** guest CLOCK_MONOTONIC (overhead misurato) + host
  wall-clock tra marker seriali; divergenze sistematiche riportate e spiegate.
- **Equivalenza prima della velocità:** probe `--check` + checksum identici;
  run con checksum diverso = invalida.
- **Minacce alla validità stampate in ogni report:** TCG≠hardware (traduzione
  dinamica, niente cache/TLB reali, timer virtuali, costo syscall/interrupt
  deformato in modo non uniforme: i rapporti TCG possono invertirsi su
  KVM/hardware); KVM≠hardware quando disponibile (serie separata, mai mescolata
  con TCG); host condiviso/frequenza non fissata; default guest diversi
  (servizi, FS root, mitigazioni CPU) registrati.
- **Regola ferrea: nessun numero QEMU (TCG o KVM) va mai presentato come
  performance su hardware reale**, né in titolo né in tabella né a voce. Ogni
  tabella porta in intestazione: QEMU versione, accel, cpu, RAM, smp, host,
  commit di entrambi gli OS, hash binario, data.

### 3.1 Syscall e context switch — NOT TESTED
getpid raw; write 1B/4KiB /dev/null; read 0B pipe vuota non bloccante (EAGAIN);
clock_gettime MONOTONIC (costo timer/vDSO); pipe ping-pong 1B/64B processi;
ping-pong thread separato; sched_yield loop se probe ok. Metrica ns/op,
iterazioni ≥10^5 per item corti, run ≥1 s guest, distribuzione §3.0.
1 vCPU principale; SMP separata (ping-pong può diventare parallelo).

### 3.2 Memoria — NOT TESTED
mmap+touch+munmap anonimo (4KiB/64KiB/16MiB); page fault demand-zero
sequenziale e random (seed fisso); COW post-fork; malloc/free pattern stesso
allocator musl (misura il kernel sotto); mprotect flip; fault file mmap
private/shared tier dichiarato. Metrica ns/pagina, ns/op, MiB/s guest.
Controlli: stessa RAM, swap dichiarato (FreeTNU lo supporta: verificare non
attiva in minimal/live; Tushi assente), working set < RAM, checksum pagine.
Atteso da codice (ipotesi, non misura): Tushi paga fork eager e mmap per copia.

### 3.3 Processi e thread — NOT TESTED
fork+exit+wait4; fork+execve(self); pthread create/join N thread; futex
ping-pong (thread e processi MAP_SHARED); contesa mutex dichiarata; segnali
kill+handler round-trip separato. Metrica µs/op, ns/handoff, distribuzione.
Controlli: clone3 escluso (ENOSYS entrambi), stack thread fissato, niente RT
nella serie base.

### 3.4 Filesystem — NOT TESTED, due tier mai mescolati
Tier RAM: FreeTNU root initrd vs Tushi tmpfs equivalente da probe; se non
esiste, tier RAM NON CONFRONTABILE dichiarato. Tier disco: stesso device
virtio-blk raw/dimensione/`cache=`, FS nativo ciascuno (ext4 installato vs
TushiFS) come oggetto dichiarato; FreeTNU richiede installazione o disco dati
montato (live root è RAM). Workload: seq write/read 1MiB/64MiB (chunk
4KiB/128KiB), random 4KiB su 64MiB seed fisso, metadata create/unlink 1000,
rename, stat loop, readdir 1000 entry, fsync/fdatasync per scrittura piccola
(serie cache=none separata). Metrica MiB/s, IOPS, µs/op, latenza fsync.
Nota cap Tushi: file max ~4,14 MiB rende il workload 64MiB **non eseguibile**
su TushiFS oggi: va riportato come limite funzionale, non aggirato riducendo
il workload in silenzio (eventuale serie ridotta dichiarata separata).

### 3.5 Networking — NOT TESTED
Loopback primario stesso binario: TCP ping-pong 1B/64B/16KiB (RTT riportato
come RTT, non dimezzato in silenzio), TCP bulk 64MiB, UDP echo ping-pong/bulk
con perdita conteggiata, churn connect/accept/close loopback. Virtio
secondario: stesso `-netdev user`/tap e `virtio-net-pci`, peer host stesso
programma, offload assenti dichiarati (FreeTNU polling 1 ms niente
checksum/TSO/GRO; Tushi polling in socket call). Metrica µs RTT
mediana/p95/p99, MiB/s, connessioni/s, drop. Controlli: MTU 1500, buffer
default registrati, TCP_NODELAY entrambi o nessuno dichiarato, checksum.
Nota: listen esterno Tushi EOPNOTSUPP → server virtio non confrontabile oggi;
loopback sì.

### 3.6 Desktop — NOT TESTED, task equivalenti non stesso workload
Plasma/KWin/Wayland (FreeTNU) vs desktop nativo+subset Wayland (Tushi):
nessun binario comune sensato, presentarlo come stesso test sarebbe falso.
Sezione separata con titolo esplicito "task equivalenti, stack diversi, QEMU
TCG, framebuffer software — non è un confronto GPU/desktop su hardware":
boot→desktop interattivo (marker/screendump; in TCG misura soprattutto
TCG+llvmpipe), RAM idle guest (metrica equivalente da definire o omessa),
frame time animazione definita per-OS, input latency sintetica
sendkey→marker/screendump con risoluzione grossolana dichiarata.

## 4. Build/boot dei due OS (da lettura, per riproducibilità futura)

FreeTNU: Rust stable + target `x86_64-unknown-none` ma flag `-Z` via
`RUSTC_BOOTSTRAP=1` e nessuna versione rustc pinnata (da registrare/congelare);
`make iso` minimal / `iso-server` / `iso-desktop`, `make run` BIOS,
`run-uefi` OVMF; catena clona Limine e scarica universev2 (rete); kernel
`build.rs` esegue comandi a build time (date/git/rustc/clang su C BSD del
submodule) — rilevante per review sicurezza. QEMU Makefile: q35, 1G, nessun
accel/cpu/smp (TCG 1 vCPU default); harness variano (2G, `-cpu max`,
IvyBridge/8G/smp6): armonizzare secondo §3.0.

Tushi: clang+lld, mtools, musl-tools (assenza = build failure rumoroso, mai
skip); `make` → ESP + dischi TushiFS, niente ISO; QEMU q35 256 MiB
`qemu64,+rdrand,+rdseed,+smap,+smep` OVMF pflash, TCG 1 vCPU, seriale file in
boot test (scelta deliberata anti back-pressure UART). Iniezione benchmark:
riga mkimage + rebuild `disk.img`, binario byte-identico.

## 5. Cosa costruire (una volta, fuori dai repo sotto test)

Binario benchmark unico + probe `--check`; driver host che prepara le due
immagini con lo stesso ELF (hash registrato), avvia QEMU config §3.0 identica,
alterna gli OS, raccoglie seriali grezzi, calcola statistica §3.0, emette
tabella con intestazione config completa e dicitura TCG. Nessuna codebase
modificata oltre l'iniezione del binario.

## 6. Sblocco sicuro dell'esecuzione FreeTNU (in ordine)

1. **Approvazione esplicita utente** che nomini l'esecuzione di FreeTNU, con
   perimetro (build da sorgente vs ISO release; QEMU locale; rete per fetch sì/no).
2. **Review statica prima di eseguire:** `kernel/build.rs`, `userland/build.rs`,
   Makefile, `tools/build_rootfs.py`, `tools/fetch_universe.py`, `tools/mkiso.sh`,
   `tests/progs/build.sh`, workflow CI; fetch solo URL dichiarati
   (limine-bootloader, tnuproject/*), commit/hash pinnati di tutto lo scaricato.
3. **Ambiente isolato:** VM/container usa-e-getta o utente dedicato; guest
   senza rete (`-nic none`) durante i benchmark (fetch build-time separati e
   registrati); nessun mount host nel guest; dischi raw dedicati con
   snapshot/copia prima di ogni serie; seriale su file.
4. Toolchain pinnata/registrata: rustc/cargo + target, zig vs musl-gcc deciso
   (musl-gcc già presente), QEMU/OVMF/clang/gcc registrati.
5. Prima esecuzione = **smoke test non misurato**: boot minimal TCG, login
   seriale, probe `--check`, checksum. Solo dopo: serie §3 con log archiviati.
6. ISO release ufficiale invece di build: stessa approvazione (è esecuzione di
   codice FreeTNU), hash/firma verificati, e dichiarazione che il kernel
   misurato coincide col commit auditato solo se tag/commit verificabili.

## 7. Verdetto

Fattibile tecnicamente con stesso ELF statico Linux per syscall/switch/
memoria/processi/loopback e, a tier dichiarati, filesystem; desktop solo task
equivalenti. Oggi bloccato da controllo rischio esecuzione (approvazione
utente) e poi da toolchain/submodule assenti; localmente solo TCG, quindi ogni
numero futuro sarà "QEMU TCG config X", mai hardware reale. Tutti i benchmark:
**NOT TESTED**.

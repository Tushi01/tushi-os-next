# Tushi OS NEXT — proposte dai gap FreeTNU (audit, nessuna implementazione)

Compagno di [FREETNU_VS_TUSHI_MATRIX.md](FREETNU_VS_TUSHI_MATRIX.md),
[ARCHITECTURAL_GAP_ANALYSIS.md](ARCHITECTURAL_GAP_ANALYSIS.md) e
[BENCHMARK_PLAN.md](BENCHMARK_PLAN.md). Questa missione è **solo audit**:
nessuna ottimizzazione è implementata qui. Prima l'audit, poi le modifiche —
altrimenti si spendono giorni su componenti che non sono il collo di bottiglia.

Categorie: **ADOPT** miglioramento chiaramente utile e compatibile ·
**ADAPT** idea valida da reinterpretare per Tushi · **REJECT** non adatta o
costo>beneficio · **INVESTIGATE** servono ulteriori prove.

Regole non negoziabili (identità Tushi): kernel indipendente C/Assembly, ABI
Linux nativa nel kernel proprio, bootloader/VFS/TushiFS/scheduler/memoria/
compositor propri, nessuna dipendenza da kernel Linux o VM Linux nascosta,
nessun codice FreeTNU copiato (solo interfacce/comportamenti/decisioni
studiati), niente sottosistemi finti, SKIP mai PASS, claim solo per
app/hardware nominati e testati.

Ogni proposta: motivazione, costo, rischio, impatto atteso, verifica
(test/benchmark prima-dopo). I benchmark citati sono quelli di
[BENCHMARK_PLAN.md](BENCHMARK_PLAN.md), oggi tutti NOT TESTED.

## Roadmap ordinata per impatto/rischio

### P0 — rimuovere i tetti (in quest'ordine)

#### P0-1 · ADAPT — VM a VMA con COW + demand paging
- **Cosa:** modello VMA (set ordinato, backing Anon/File/Shm/Dev) e oggetto
  page-cache unico dietro mmap/memfd/file; fork COW con refcount frame;
  fault handler che risolve demand-zero/file/SHM/swap-futuro; stack growth;
  reclaim tabelle di pagina intermedie. Reinterpretazione Tushi del modello
  osservato in FreeTNU, implementazione propria in C sui moduli puri esistenti.
- **Motivazione:** fork eager O(RSS) + niente demand paging è il tetto che
  rende costosi CPython/git e impossibile l'overcommit/lazy load; è prerequisito
  di quasi tutto il resto.
- **Costo:** alto. **Rischio:** alto (tocca process.c, exec, mmap, shm Wayland).
- **Impatto atteso:** fork proporzionale alle pagine scritte, exec lazy,
  MAP_SHARED coerente, rimozione cap 32 MiB/processo.
- **Verifica:** test host moduli puri (VMA merge/cut, refcount) + boot test
  COW (padre/figlio isolamento), demand fault, stack growth, SIGSEGV siginfo;
  benchmark `cow`/`mmap-fault` prima-dopo; baseline host/boot non deve scendere.

#### P0-2 · ADOPT — Tabelle dinamiche: via i cap 32/32/32
- **Cosa:** task, fd/processo, file aperti globali, entry epoll, oggetti
  IPC/socket (32 globali), pipe (32 globali), chiavi futex (64 globali,
  wake-all + polling 100 Hz), memfd (8 globali), connessioni TCP/UDP
  (8+8 endpoint) da statici minuscoli a strutture dinamiche
  con limiti alti dichiarati (ulimit-like), heap kernel espandibile da PMM
  oltre l'arena 1 MiB.
- **Motivazione:** 32 task/fd/file è incompatibile con toolkit, browser,
  server, build reali; è il gap più visibile per le app.
- **Costo:** medio (prerequisito: heap espandibile). **Rischio:** medio
  (OOM path da progettare, niente leak).
- **Impatto atteso:** app multi-thread/multi-fd reali; epoll server veri.
- **Verifica:** stress host+boot (1000 fd, 256 thread, epoll 1000 entry),
  OOM controllato senza panic, fuzz dispatch; benchmark processi/thread.

#### P0-3 · ADOPT — SA_RESTART + correzione docs false
- **Cosa:** restart syscall interrotte con handler SA_RESTART (lavoro
  separato, non in questa PR docs); correzione delle discrepanze
  documentali elencate in
  [ARCHITECTURAL_GAP_ANALYSIS.md](ARCHITECTURAL_GAP_ANALYSIS.md) §10
  voci 1-6 **fatta nella PR docs post-audit** (syscall status con
  renameat/geteuid/getrandom/header 197, tabella DEVELOPMENT_STATUS
  unica, README, HARDWARE, SCHEDULER/MEMORY/ARCHITECTURE banner,
  installer README); voce 7 resta limite di evidenza dichiarato.
- **Motivazione:** SA_RESTART assente rompe software corretto in modo
  intermittente; docs false spendono credibilità e guidano male le priorità.
- **Costo:** basso/medio. **Rischio:** basso.
- **Impatto atteso:** semantica Linux corretta su segnali; docs affidabili.
- **Verifica:** test musl segnali con SA_RESTART (read/pipe/socket interrotti),
  grep docs vs dispatch in CI.

#### P0-4 · ADAPT — xHCI + USB mass-storage (desktop da USB su hardware reale)
- **Cosa:** driver xHCI proprio + mass-storage per raggiungere desktop/root
  da USB sull'ASUS X541U (primo boot reale TESTED limitato a UEFI/kernel/GOP/RAM, schermata statica).
  FreeTNU ha xHCI IMPLEMENTED: è la prova che il percorso è percorribile,
  non un modello da copiare.
- **Motivazione:** senza, l'hardware reale resta una schermata; con, diventa
  il banco di prova vero. Nota: M21/xHCI è stata fermata da Tushi in attesa di questo audit; questa proposta è candidata P0, la decisione di priorità è sua.
- **Costo:** alto. **Rischio:** alto (hardware reale, timing USB).
- **Impatto atteso:** desktop su ASUS, log reali, HCL che cresce.
- **Verifica:** QEMU xHCI+usb-storage boot two-stage, poi ASUS con foto/log
  seriali; claim solo per hardware nominato testato.

#### P0-5 · ADAPT — SMP scheduling user code (gradino BKL dichiarato)
- **Cosa:** user code sugli AP; scheduler per-CPU o globale con lock dichiarato
  stile "big kernel lock onesto" come gradino, poi split per sottosistema;
  copy_user senza IRQ off e senza assunzione BSP; mutex FS ridotto.
- **Motivazione:** single-core effettivo è il tetto prestazionale principale;
  la lezione FreeTNU è che BKL dichiarato+corretto batte lock fini improvvisati.
- **Costo:** alto. **Rischio:** alto (race, TLB shootdown già presente).
- **Impatto atteso:** parallelismo reale thread/processi, desktop reattivo.
- **Verifica:** stress SMP boot (mutex counter esatto, ping-pong, futex),
  adversarial busy-task preemption su AP; benchmark context switch 1 vs 4 vCPU
  dichiarati QEMU TCG, mai hardware.

#### P0-6 · ADAPT — TushiFS: journaling + file grandi; VFS multi-mount
- **Cosa:** journal o COW metadata in TushiFS (identità preservata), file
  oltre 4,047 MiB (oggi 12 diretti + 1024 indiretti da 4 KiB;
  indiretti multipli/extent propri), root oltre 256 MiB,
  VFS con mount multipli + tmpfs, /proc/self/exe|fd|maps.
- **Motivazione:** crash safety e dimensione file sono requisiti di sistema
  installato credibile; /proc/self/* è richiesto da app reali.
- **Costo:** alto. **Rischio:** medio/alto (formato disco: migrazione/versioning).
- **Impatto atteso:** persistenza affidabile, payload reali, compatibilità app.
- **Verifica:** two-boot + power-loss harness (kill QEMU a metà scrittura,
  fsck, byte-compare), file 64 MiB, test /proc/self; benchmark filesystem tier disco.

#### P0-7 · ADOPT — TCP server esterno + reassembly out-of-order
- **Cosa:** listen/accept su interfaccia esterna, ricezione OOO con window,
  cap connessioni dinamici, congestion control base, keepalive effettivo.
  **Fix onesta immediata proposta (prima del server vero):** oggi
  listen su wildcard 0.0.0.0 riesce ma e' silenziosamente
  irraggiungibile dall'esterno (solo connect locali; bind su IP
  esterno invece rifiuta EOPNOTSUPP) — o EOPNOTSUPP anche per
  wildcard finche' manca l'endpoint wire, o endpoint wire vero;
  mai successo finto. Documentato come limite noto in
  LINUX_SYSCALL_STATUS.md/HARDWARE.md, fix codice fuori dalla PR docs.
- **Motivazione:** senza listen esterno Tushi non può ospitare servizi; è il
  gap networking più netto vs FreeTNU (nginx/sshd test presenti lì).
- **Costo:** alto. **Rischio:** medio.
- **Impatto atteso:** server reali nominati (es. httpd/BusyBox httpd, poi sshd
  se fattibile), egress testato dichiarato.
- **Verifica:** peer harness locale + slirp egress dichiarato NOT TESTED finché
  non provato; benchmark loopback/virtio; fuzz parser TCP.

### P1 — semantica e superficie

| # | Categoria | Proposta | Costo | Rischio | Verifica |
|---|---|---|---|---|---|
| P1-1 | ADOPT | futex requeue + robust list percorsa (PI in P2) | medio | medio | test musl pthread robust/condvar |
| P1-2 | ADOPT | vDSO clock_gettime/getcpu | medio | basso | benchmark syscall clock prima-dopo |
| P1-3 | ADOPT | /proc completo + tmpfs + hardlink TushiFS | medio | medio | matrice app /proc, linkat test |
| P1-4 | ADOPT | euid separato/setuid onorato + no_new_privs + login minimale | medio | medio | test credenziali, setuid binario nominato |
| P1-5 | ADAPT | Wayland popup/positioner, axis/touch, dmabuf, multi-finestra/client | alto | medio | libwayland client popup/dnd nominati, screendump |
| P1-6 | ADOPT | Espansione syscall guidata da ENOSYS log (openat2, close_range, pidfd, statx…) | medio | basso | matrice syscall, app nominate prima-dopo |
| P1-7 | ADOPT | Split `syscall.c` per famiglia + docs-audit in CI | medio | basso | baseline invariata, grep gate |
| P1-8 | ADAPT | Device QEMU simulati per hardware assente (tecnica FreeTNU) | medio | basso | test driver senza hardware, dichiarati simulati |
| P1-9 | ADOPT | Stack canary kernel, più entropia ASLR PIE | basso | basso | boot test canary, distribuzione slide |
| P1-10 | ADAPT | Supervisore servizi ring 3 proprio (init minimale, restart policy) | medio | medio | boot test servizi, crash/restart |
| P1-11 | ADOPT | RX rete IRQ-driven + code virtio-net | alto | medio | benchmark networking, latenza distribuzione |
| P1-12 | ADOPT | Aging/nice scheduler, wakeup con reschedule | basso | basso | test starvation, benchmark ping-pong |

### P2 — dopo i tetti

| # | Categoria | Proposta | Costo | Rischio | Verifica |
|---|---|---|---|---|---|
| P2-1 | ADAPT | Namespace pid/mount/user + seccomp minimo | alto | alto | test anti-escape propri, bubblewrap nominato |
| P2-2 | INVESTIGATE | io_uring, ptrace minimo, cgroups v2 | alto | medio | app nominate che li richiedono |
| P2-3 | ADAPT | IPv6 + netlink + NAT/firewall base | alto | medio | iproute2 nominato, peer v6 harness |
| P2-4 | INVESTIGATE | Swap, huge pages user, KASLR, NUMA | medio/alto | medio | benchmark memoria, fault stress |
| P2-5 | ADAPT | FAT32 montabile user, automount volumi | medio | medio | volume QEMU two-boot |
| P2-6 | INVESTIGATE | virtio-gpu prima di GPU reale; D-Bus/Mesa per GTK/Qt | alto | alto | client GTK nominato, screendump |
| P2-7 | INVESTIGATE | Package manager firmato proprio (repo Tushi) | medio | medio | install/update firmato two-boot |
| P2-8 | ADAPT | Driver Ethernet reale (e1000 prima di Wi-Fi) | alto | medio | QEMU e1000, poi hardware nominato |

### REJECT — esplicitamente non fare

| Proposta scartata | Perché |
|---|---|
| Riscrivere kernel in Rust / "perché FreeTNU usa Rust" | Il linguaggio non è il gap; i tetti strutturali sì. Riscrittura = buttare M0–M20 verificati. |
| Adottare Limine come bootloader | Tushi ha bootloader proprio firmato A/B: è avanti, non indietro. |
| Adottare ext4/NTFS come root / copiare FS FreeTNU | TushiFS è identità; journaling e file grandi si fanno in TushiFS (ADAPT). NTFS rw costo alto, beneficio basso ora. |
| Desktop = KDE/Plasma/KWin wholesale | Cancella compositor/desktop propri; peso CPU llvmpipe inadatto a hardware debole. Wayland si completa nel compositor Tushi. |
| Compat i386 / Wine completo ora | Fuori missione Linux-first x86_64; personality Windows esistente resta, non si espande a scapito P0. |
| MAC SELinux/AppArmor, LUKS root ora | Superficie enorme prima di ns/seccomp/login; rivalutare dopo P2-1. |
| Dipendenza da ecosistema pacchetti esterno opaco | Pin/hash e payload propri restano il modello; niente universev2-like non auditato. |
| Benchmark QEMU presentati come hardware | Regola ferrea, vedi [BENCHMARK_PLAN.md](BENCHMARK_PLAN.md). |

### INVESTIGATE — prove da raccogliere prima di decidere

1. **Modello gate/stamp FreeTNU** vs wait-queue classiche per Tushi SMP:
   prototipo host-testabile e misura contesa prima di scegliere.
2. **BKL Tushi**: quanto serializza davvero il percorso syscall sotto carico
   (profiling QEMU dichiarato TCG) prima dello split lock.
3. **Swap**: serve davvero con RAM reale 8 GiB e cap rimossi, o basta OOM
   killer onesto? Decidere con workload nominati.
4. **io_uring/ptrace/cgroup**: quali app nominate li richiedono davvero
   (ENOSYS log come evidenza), non per checklist.
5. **Benchmark FreeTNU**: cancellati in QEMU per decisione di Tushi
   (2026-12-26 19:10 CET, TCG senza KVM = valore limitato); confronto serio
   rimandato a hardware reale, piano in
   [BENCHMARK_PLAN.md](BENCHMARK_PLAN.md).

## Top 5 (sintesi per decisione)

1. **P0-1 ADAPT** VM VMA+COW+demand paging — sblocca tutto il resto.
2. **P0-2 ADOPT** cap dinamici 32/32/32 + heap espandibile — app reali.
3. **P0-3 ADOPT** SA_RESTART + docs false — basso costo, alto valore semantico/credibilità.
4. **P0-4 ADAPT** xHCI/USB mass-storage — desktop su hardware reale ASUS (M21 fermata, da riavviare solo su decisione post-audit).
5. **P0-5 ADAPT** SMP user code con gradino lock dichiarato — parallelismo vero.

Ordine consigliato di esecuzione: P0-3 (rapido), poi P0-1+P0-2 come
fondazione, quindi P0-5, P0-6, P0-7; P0-4 (xHCI) solo se Tushi la
riavvia dopo l'audit. Ogni passo
chiude con baseline host/boot non inferiore, test nominati e limiti NOT TESTED
dichiarati; nessun passo dichiara prestazioni senza benchmark prima-dopo
riproducibile.

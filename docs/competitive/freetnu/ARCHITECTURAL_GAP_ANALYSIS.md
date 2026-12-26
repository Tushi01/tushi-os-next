# FreeTNU vs Tushi OS NEXT — analisi dei gap architetturali

Compagno di [FREETNU_VS_TUSHI_MATRIX.md](FREETNU_VS_TUSHI_MATRIX.md) (metodo,
commit, classificazioni e asimmetria delle evidenze sono definiti lì e valgono
anche qui), [TUSHI_OPTIMIZATION_PROPOSALS.md](TUSHI_OPTIMIZATION_PROPOSALS.md) e
[BENCHMARK_PLAN.md](BENCHMARK_PLAN.md).

Regola dell'audit: studiare interfacce, comportamenti e decisioni; non copiare
implementazioni. FreeTNU commit `7473eb9…` (2026-12-26, BSD-2-Clause), solo
lettura, mai eseguito. Tushi main `e02bcf7`, baseline host 1103 / boot QEMU
197/0/0 in CI, primo boot hardware reale ASUS X541U da USB 2026-12-26 19:01
TESTED limitato a bootloader UEFI/kernel/GOP/mappa RAM (schermata identità
statica, RAM 7962 MiB, TICKS 56 congelato nel disegno: non prova timer live);
desktop da USB, xHCI, input, storage su hardware reale NOT TESTED. M21/xHCI
fermata da Tushi: questo audit decide le prossime priorità.

## 0. La differenza di fondo in una pagina

Entrambi sono kernel indipendenti da zero che parlano ABI Linux nativamente —
nessuno dei due è una distro, nessuno usa il kernel Linux. La differenza è di
**scala e tetti**, non di direzione:

- **FreeTNU** (~74,7k righe kernel + ~31,5k userland) ha già superato i tetti
  strutturali: VM completa con COW/demand paging/swap/page cache, ~300
  syscall con semantica fine, namespace+cgroup, ext4 journaled, rete
  IPv4/IPv6 con TCP server/NAT/firewall, desktop Plasma/KWin/Firefox via stack
  Linux standard. I suoi limiti dichiarati sono di scalabilità (big kernel
  lock), hardware (una macchina di riferimento, GPU sperimentale fuori tree)
  e dipendenza da ecosistema esterno (Limine, submodule driver, pacchetti).
- **Tushi** (~43,5k LOC kernel-side + ~12k userland) ha fondamenta più
  originali in alcuni punti (bootloader proprio A/B firmato, tre personality,
  compositor Wayland proprio host-testabile, fuzzing+gate CI) ma vive dentro
  tetti duri pensati per le milestone iniziali: 32 task / 32 fd / 32 file
  aperti globali, fork eager senza COW, niente demand paging, heap kernel
  1 MiB, 8192 frame privati/processo (32 MiB incluse page table;
  frame MAP_SHARED/shm esclusi), file max 4,047 MiB
  (4.243.456 byte: 12 blocchi diretti + 1024 indiretti da 4 KiB),
  single-core effettivo, TCP client-only. Cap aggiuntivi verificati
  nel codice (post-audit): 32 oggetti IPC/socket globali, 32 pipe
  globali, 64 chiavi futex globali, 8 endpoint TCP client + 8 UDP,
  8 memfd globali, epoll 32 entry; PROT_NONE alloca comunque frame;
  segnali RT 32-64 assenti; futex wake-all + polling 100 Hz;
  argv/envp execve <=32+32 stringhe, path risolto <=127 char
  (buffer 128), PT_INTERP <=63 byte. Quasi ogni gap sotto è una conseguenza di questi tetti, non di
  scelte sbagliate: erano il prezzo per chiudere M0–M20 in giorni.

Conclusione operativa: le proposte P0 non sono "funzionalità nuove" ma
**rimozione dei tetti** nell'ordine giusto (VM → cap dinamici → SMP → FS/rete),
perché senza quella rimozione ogni funzionalità aggiunta (GTK, server, container)
resta una demo.

## 1. Memoria: COW, page faults, allocator, mapping

**FreeTNU COW/page faults** (`kernel/src/mm/paging.rs` `clone_user()`/`fault()`,
`mm/pmm.rs` refcount frame): fork copia VMA e page table, rimappa le pagine
presenti read-only con bit COW in entrambe le copie e incrementa il refcount;
SHM e device mapping restano condivise, pagine swap condivise con refcount.
Al fault in scrittura: se il frame è ancora condiviso alloca+copia+rimappa,
se è l'ultimo proprietario prende possesso in place. Il fault handler
(`kernel/src/trap.rs` → `AddressSpace::fault()`) risolve anche demand paging
anonimo (frame azzerato), file-backed da page cache, SHM private (COW), device
fault handler per DRM/GPU e swap-in; irrisolvibile → SIGSEGV con siginfo
MAPERR/ACCERR. Stack demand-paged con top pre-popolato.

**Tushi** (`kernel/process.c:2694` `fork_copy_level`, `:2623`
`handle_user_exception`): fork è copia fisica ricorsiva di ogni pagina user —
O(RSS), niente condivisione read-only, niente COW. Un page fault ring 3 non
viene mai risolto: diventa segnale o terminazione. Stack fisso 256 KiB, niente
stack growth, overcommit, swap, OOM killer. mmap private è per copia (niente
page cache condivisa), MAP_SHARED vero solo su memfd e file ≤4 MiB con
writeback a msync/munmap/exit e incoerenza read/write fino ad allora
(dichiarata). MAP_FIXED/MAP_FIXED_NOREPLACE **privato e'
implementato** (arena mmap + finestra brk, fuori EINVAL; usato da
ld-musl/ld-linux); il cap 8 riguarda solo i mapping MAP_SHARED
file/processo, non mmap privati o memfd. MAP_SHARED anonimo e
MAP_SHARED|FIXED restano ENOSYS, hint senza FIXED ignorato,
oltre EOF MAP_SHARED legge zeri senza SIGBUS, PROT_NONE alloca
comunque un frame per pagina (niente riserva virtuale). Tabelle di pagina intermedie mai liberate all'unmap
(`mm/vmm.h:24`): leak strutturale sotto churn.

**Allocator.** FreeTNU kernel: slab per classi piccole + ordini per grandi,
self-test boot, magic check su bad free (`mm/heap.rs`); PMM free-list con
riserve OOM, pool DMA e bassa memoria (`mm/pmm.rs`). User nativo: heap su brk;
i programmi Linux usano il proprio malloc. Tushi kernel: free-list ordinata
con coalescing e poison — buona logica, ma su **arena fissa 1 MiB**
(`HEAP_PAGES 256`): oltre, `kmalloc=NULL`. PMM bitmap senza buddy, niente
allocazioni contigue grandi. User: nessun allocator proprio (corretto: musl/
glibc sopra brk/mmap), ma cap 8192 frame privati/processo
(32 MiB incluse page table e PML4; frame MAP_SHARED/shm fuori
conteggio, quindi non e' un cap RSS totale).

**Quale mapping per le app Linux.** La lezione FreeTNU non è un algoritmo ma
un modello: **VMA come oggetto primario** (set ordinato con merge/cut/protect,
backing tipizzato Anon/File/Shm/Dev/Phys) + **un unico oggetto page-cache**
(`ShmObj`) dietro file mmap, memfd, SysV shm e dma-buf-like. Con quel modello
COW, demand paging, MAP_SHARED coerente e lazy ELF load sono conseguenze,
non feature separate. In Tushi mmap è invece una procedura che copia: ogni
semantica nuova (shared anonimo, SIGBUS, mremap vero, file grandi mappati)
richiede un caso speciale. Gap: **architetturale, P0**.

## 2. Processi, thread, sincronizzazione

**Modello.** Convergenti: task=thread, tgid, clone flags, pgid/sid, job
control. FreeTNU più completo: vfork con wake a exec/exit, kernel thread,
FPU/XSAVE e TLS i386 per task. Tushi: clone thread e fork-shaped veri, execve
con rollback totale pre-load (scelta interessante: exec fallita non distrugge
il processo), wait WUNTRACED/WCONTINUED veri; ma vfork=fork eager, immagine
exec ≤4 MiB, cap 32 task totali thread inclusi.

**futex/epoll/segnali.** FreeTNU: futex WAIT/WAKE/bitset/requeue/PI/waitv/
robust-exit (`kernel/src/futex.rs`); epoll ET/one-shot/nesting anti-ciclo
(`fs/epoll.rs`); segnali con queue+siginfo, altstack, signalfd, POSIX timer
(`proc/signal.rs`). Tushi: futex WAIT/WAKE con bitset non modellato,
REQUEUE/PI ENOSYS, **robust list mai percorsa** (owner-death non recuperata),
max 64 chiavi futex globali, wake che sveglia **tutti** i waiter della
chiave anche se count e' minore (ritorno cappato a count) e attesa in
polling a tick 100 Hz (`task_sleep(1)`); epoll ET/ONESHOT/RDHUP veri ma
**max 32 entry** e niente nesting; pool IPC/socket 32 oggetti globali e
32 pipe globali; segnali 1-31 solidi (ucontext+siginfo, altstack vero) ma
**niente SA_RESTART** — ogni syscall interrotta ritorna EINTR anche con
handler SA_RESTART — pending a bitmask senza queueing e **segnali RT
32-64 assenti** (EINVAL). SA_RESTART è il singolo gap semantico più
pericoloso per software reale: rompe codice corretto in modo intermittente.

**Colli di bottiglia.** FreeTNU dichiara il proprio: **big kernel lock** —
user code parallelo su tutti i CPU, codice kernel serializzato, con
mitigazioni (priorità RT/IRQ nella coda del lock, scritture NVMe/SATA fuori
dal lock). Il suo modello di attesa a gate/stamp (gli oggetti timbrano eventi,
i waiter si svegliano solo se lo stamp è cambiato) è pensato per restare
corretto sotto BKL evitando scansioni complete. Tushi ha il problema opposto e
più grave: **single-core effettivo** (AP senza user code, `g_current` globale),
sincronizzazione `cli/sti` diffusa, mutex FS globale, copy_user con IRQ off che
assume "tasks run only on BSP" (`process.c:2563`). Passare a SMP vero in Tushi
richiede riprogettare scheduler, VFS, net e copy_user — esattamente il punto
in cui il BKL FreeTNU è una lezione: un lock grosso dichiarato e corretto è un
gradino legittimo verso SMP, meglio di lock fini improvvisati.

## 3. Compatibilità Linux: semantica, libc, app che falliscono

**Completezza semantica.** FreeTNU ~300 numeri x86_64 + i386 completo, con
attenzione ai dettagli che rompono le app: restart syscall con registri
intatti, maschere temporanee ppoll/pselect/epoll_pwait, troncamento fd a
int32, traduzione pid namespace in/out, timeout socket, OOM retry. Stub
onesti e rari (clone3/rseq ENOSYS, mbind stub, ENOSYS 18 occorrenze in tutto
il kernel). Tushi ~169 numeri con case nel dispatch/~164 reali concentrati su ciò che musl/glibc usano,
ENOSYS onesto con log rate-limited (meccanismo di scoperta eccellente), ma
semantica ridotta dichiarata in molte righe. (Post-audit: renameat
264 e' ora in tabella con test diretto linux-m12, getuid/geteuid
marcate testate da musl-hello, getrandom descritto come DRBG con
seed condizionale RDSEED/RDRAND/weak-jitter, header a boot 197;
geteuid/getegid =uid/=gid, fallthrough 102/107 e 104/108.)

**glibc/musl.** Entrambi delegano al linker vero (ld-linux/ld-musl): nessuno
emula libc, ed è la scelta giusta in entrambi. FreeTNU dichiara entrambi +
i386 con evidenza indiretta forte (test bash/curl/Plasma/Firefox presenti,
esiti non verificati da noi). Tushi li ha **testati nominati**: musl statica e
dinamica con dlopen/TLS, glibc con ld-linux vero (pthread/dlopen/NSS files/
locale) e binari Ubuntu non modificati (sed/grep/ls/cat/head/wc/mkdir/cp/rm/
mawk; sort/gawk esclusi dichiarati). Comportamenti non riprodotti in Tushi che
le libc/app incontrano: SA_RESTART, robust futex, MAP_SHARED anonimo,
hardlink (EPERM), /proc/self/exe|fd|maps (ENOENT), euid separato, gruppi
supplementari, termios/controlling tty, clone3/rseq (fallback libc ok).

**App reali che falliscono in Tushi e perché** (per classe, evidenza cap):
qualsiasi cosa con >32 thread/fd/file aperti (browser, toolkit, server);
file >4,047 MiB o immagine exec >4 MiB; processi oltre 8192 frame privati (32 MiB incluse page table); server di rete
(listen esterno EOPNOTSUPP); app che richiedono /proc/self/*, hardlink,
setuid onorato, namespace/seccomp (sandbox browser, bubblewrap, Podman);
GTK/Qt (dmabuf/popup/dnd/D-Bus/Mesa assenti). In FreeTNU le classi deboli
dichiarate sono altre: GPU accelerata, Wi-Fi recente/WPA3, veth/VLAN,
Btrfs/XFS/FUSE, LUKS root, container con limiti I/O, Steam/Proton (solo
prerequisiti testati), app del catalogo pacchetti solo dichiarate
(DOCUMENTED ONLY: Podman senza test trovato, VSCodium/LibreOffice ecc.).

## 4. Networking

FreeTNU: stack proprio completo (`kernel/src/net/` ~9,4k righe) IPv4/IPv6,
TCP con stati/RTO/keepalive/PMTU, UDP, Unix seqpacket con SCM_RIGHTS e
credenziali, raw/packet/netlink, conntrack/NAT/firewall, DHCP/DNS userland,
driver e1000/r8169/virtio nativi e iwx AX201 dichiarato su hardware vero
(altri driver nel submodule vuoto: DOCUMENTED ONLY). Socket con timeout
integrati nel wait, readiness epoll/poll con edge counter. Limite dichiarato:
polling cooperativo sotto BKL, virtio-net una coda polling 1 ms senza offload
— latenza sotto carico sconosciuta, NOT TESTED da noi.

Tushi: stack proprio IPv4 (`kernel/net.c`) con DHCP/DNS A, TCP **client**
stop-and-wait max 8 connessioni (+8 endpoint UDP, 8 memfd globali),
ricezione solo in-order (gap=drop), **listen esterno assente**:
bind su IP esterno + listen rifiuta onesto EOPNOTSUPP, ma
**listen su wildcard 0.0.0.0 riesce ed e' silenziosamente
irraggiungibile dall'esterno** (nessun endpoint wire per listener
TCP in `ipc_listen`: raggiungibile solo da connect locali) —
limite noto documentato post-audit, fix proposto in
[TUSHI_OPTIMIZATION_PROPOSALS.md](TUSHI_OPTIMIZATION_PROPOSALS.md)
P0-7 (EOPNOTSUPP anche per wildcard finche' manca il server
esterno, oppure endpoint wire vero); server solo loopback/AF_UNIX,
niente IPv6,
frammentazione, congestion control moderno; polling dentro socket call/idle,
niente IRQ RX; opzioni socket in parte memorizzate senza effetto. TLS è
userspace (mbedTLS+curl) verificata solo contro peer harness locale; egress
Internet reale NOT TESTED. Per applicazioni di rete moderne manca in ordine:
listen/accept esterno, reassembly out-of-order + window, cap connessioni
dinamici, RX IRQ-driven, IPv6, netlink (per iproute2/NetworkManager), poi
NAT/firewall. Il loopback Tushi è invece solido e testato: è la base giusta
per il benchmark comparativo ([BENCHMARK_PLAN.md](BENCHMARK_PLAN.md)).

## 5. Grafica: dalla syscall alla finestra

**FreeTNU:** app → protocollo Wayland standard su socket Unix (+dma-buf/PRIME
o shm) → **KWin** (compositor esterno, Plasma 6/SDDM) → DRM/KMS minimale
proprio sopra framebuffer firmware (dumb buffer, page flip, PRIME) oppure
driver DRM veri fuori tree (submodule vuoto, NOT TESTED su hardware, i915 con
errori dichiarato) → rendering CPU llvmpipe di default. Il kernel fornisce
DRM/evdev/logind-seat emulato; **nessun compositor proprio, by design**.
Vantaggio: compatibilità desktop immediata. Costo: desktop pesante su CPU,
dipendenza da stack esterno enorme, identità grafica nulla.

**Tushi:** app → AF_UNIX `/run/user/1000/wayland-0` → **bridge kernel** che
frammenta lo stream e traduce SCM_RIGHTS memfd/pipe in shm nativa → desktop
ring 3 (uid 1000+CAP_DISPLAY) che ospita il motore di protocollo Wayland puro
host-testabile (`compositor/wayland_server.c`) → compositor software proprio,
blit CPU su GOP framebuffer claimato via syscall nativa. 7 globals, libwayland
1.22 vera testata; popup/positioner/drag&drop/dmabuf/touch/axis assenti con
errore protocollo dichiarato; max 12 finestre, una finestra+una subsurface per
client, niente vsync/GPU.

**Distanza da GTK/Qt/Wayland reali (Tushi):** grande e misurabile in prerequisiti,
non in "protocollo": dmabuf, popup, drag&drop, touch/axis, xkbcommon guest,
D-Bus, Mesa/GL o almeno rendering shm efficiente, font stack di sistema
(cairo/fontconfig provati solo come test statico), e soprattutto rimozione dei
cap 32/32/32 e file max 4,047 MiB. FreeTNU quella distanza l'ha saltata adottando lo
stack Linux; Tushi la deve percorrere mantenendo il compositor proprio — è
più lenta ma è l'identità del progetto, e il motore puro host-testabile è un
vantaggio di qualità che FreeTNU non ha (il suo desktop non è testabile senza
l'intero stack).

## 6. Filesystem e storage

FreeTNU VFS a Node Arc con mount namespace veri, bind/pivot/overlay e walk
anti-escape; ext4 proprio con extent/htree/journal/ACL/xattr e page cache;
FAT/exFAT/NTFS rw; proc/sys/dev/tmpfs/cgroup2 montabili; automount USB.
Tushi: una root TushiFS + overlay virtuali /proc /dev, niente mount(2),
mutex FS globale, 32 file aperti globali, path risolto <=127 char (buffer 128 con NUL), argv/envp execve <=32+32, PT_INTERP <=63 byte, file max 4,047 MiB (12+1024 blocchi da 4 KiB),
nomi 48 byte, niente journal/hardlink/xattr/ACL, persistenza two-boot testata
in QEMU, power-loss NOT TESTED. La lezione non è "adottare ext4" (REJECT:
TushiFS è identità del progetto) ma: journaling o copy-on-write metadata,
file grandi (indiretti multipli/extent propri), VFS multi-mount con tmpfs e
/proc completo, cap dinamici, test power-loss. Driver: FreeTNU NVMe/AHCI/xHCI/
virtio (xHCI è esattamente ciò che blocca il desktop Tushi da USB su ASUS);
Tushi AHCI/NVMe/virtio-blk polling una richiesta alla volta.

## 7. Sicurezza

FreeTNU avanti su: KASLR, stack canary, UMIP, capability complete con file
caps, namespace+seccomp BPF+ptrace, utenti/login/sudo, W^X audit post-boot.
Tushi avanti su: bootloader firmato A/B con trial boot (FreeTNU: Limine,
Secure Boot da disattivare), fuzzing host (assente in FreeTNU), gate CI
numerici. Tushi indietro su: niente login/euid separato/seccomp/namespace/canary/
KASLR, setuid mai onorato, chiavi TEST (produzione = decisione utente, per
entrambi). Validazione puntatori syscall: entrambi seri (FreeTNU check con
fault-in; Tushi copy per-pagina chunked con stac/clac e fd validati) — Tushi
paga IRQ off durante la copia, da rimuovere con SMP.

## 8. Qualità e manutenibilità

FreeTNU: commenti "perché", naming coerente, errno precisi, harness QEMU con
device simulati per hardware assente (tecnica matura da adottare), release
note dettagliate, limiti dichiarati onestamente; ma unit test quasi assenti
(23 `#[test]` su ~107k righe), nessun lint gate trovato, file monolitici
(ext2 2.788, xhci 2.402 righe), zero TODO/FIXME (limiti solo in docs),
dipendenza da submodule/ecosistema esterno che frammenta audit e build.
Tushi: moduli puri host-testabili con ASan/UBSan, fuzz, marker seriali +
screendump pixel-check, CI con baseline che non si abbassano; ma `syscall.c`
5.972 righe e Makefile 1.346 sono gli hotspot dove ogni track ha aggiunto
case, e la documentazione stratificata si contraddice (§10). Entrambi hanno
il problema dei file grandi; Tushi ha il processo di verifica più rigoroso,
FreeTNU la superficie più vasta.

## 9. Dove Tushi è avanti o ha scelte da proteggere

1. Bootloader UEFI proprio firmato A/B + trial/rollback (FreeTNU: Limine esterno).
2. Tre personality (nativa, Linux ELF, Windows PE/Win32) allo stesso exec.
3. Compositor Wayland proprio come motore puro host-testabile; kernel che non
   conosce Wayland.
4. Moduli puri con callback testati su host (vmm, heap, tushifs, net_proto,
   cred, wayland_server) + fuzzing + ASan/UBSan.
5. Gate CI numerici host/boot, SKIP mai PASS, app nominate una a una.
6. ENOSYS discovery log rate-limited: le libc reali dicono cosa manca.
7. Installer con preflight payload/cap prima di toccare il disco; installa
   l'userspace Linux vero del live.
8. Execve con rollback totale pre-load.

Nessuna di queste va sacrificata per inseguire FreeTNU: le proposte in
[TUSHI_OPTIMIZATION_PROPOSALS.md](TUSHI_OPTIMIZATION_PROPOSALS.md) sono
classificate anche su questo criterio.

## 10. Documentazione Tushi falsa o stale trovata dall'audit (da correggere)

Audit prima, modifiche dopo: qui l'elenco originale. **Stato
post-audit (PR docs correzioni): voci 1-6 corrette** (renameat in
tabella + test diretto, getuid/geteuid testate, getrandom DRBG
condizionale, header boot 197, tabella DEVELOPMENT_STATUS unica,
README/HARDWARE/SCHEDULER/MEMORY/ARCHITECTURE/installer
aggiornati); voce 7 resta come limite di evidenza dichiarato.
SA_RESTART resta lavoro separato (P0-3).

1. `docs/LINUX_SYSCALL_STATUS.md`: renameat (264) implementata non in
   tabella; getrandom "non crittografico"
   vs DRBG HMAC-SHA256 nel codice (stale pessimistica); header fermi a boot 195.
2. `docs/DEVELOPMENT_STATUS.md`: due tabelle M14–M20 contraddittorie (la
   vecchia: CPython NOT TESTED, Wayland senza libwayland, BusyBox non
   installato, timestamp ENOSYS).
3. `README.md` M15–M20 stale (solo loopback/sed/grep; mancano TCP/TLS/curl/
   git/CPython/cairo/glibc2/libwayland/installer).
4. `docs/HARDWARE.md`: "no TLS, no TCP server, single connection" falso post-M17.
5. `docs/SCHEDULER.md`, `docs/MEMORY.md`, `ARCHITECTURE.md`: limiti M2/M3/M6
   (niente fork/segnali/SMP/userspace) senza banner di obsolescenza — falsi oggi.
6. `installer/README.md`: "update HMAC, niente trial-boot" — falso (Ed25519+trial).
7. Baseline boot 197 "attesa": suite completa NOT TESTED in locale
   all'integrazione finale, claim da CI, con TOOLS-FAIL preesistente osservato
   due volte. Dichiarato nelle docs, ma il titolo "M20 chiuso" lo appiattisce.

Nessuna discrepanza sostanziale in `docs/WAYLAND.md`, `SECURITY.md`, limiti
FS/mmap/futex/epoll dichiarati e app nominate. Anche FreeTNU ha una
discrepanza (README "~50k righe kernel" vs ~74,7k misurate): la
stratificazione documentale è un rischio di entrambi, non una colpa di uno.

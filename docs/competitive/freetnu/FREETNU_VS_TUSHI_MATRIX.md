# FreeTNU vs Tushi OS NEXT — matrice tecnica competitiva

Audit di *competitive engineering* (2026-12-26): interfacce, comportamenti e
decisioni architetturali. **Non** è una gara Rust contro C, **non** copia
implementazioni o codice FreeTNU in Tushi. Obiettivo: capire con prove dove
FreeTNU è più maturo, dove Tushi ha scelte interessanti e quali miglioramenti
introdurre senza perdere l'indipendenza del progetto.

Documenti collegati:
[ARCHITECTURAL_GAP_ANALYSIS.md](ARCHITECTURAL_GAP_ANALYSIS.md) ·
[TUSHI_OPTIMIZATION_PROPOSALS.md](TUSHI_OPTIMIZATION_PROPOSALS.md) ·
[BENCHMARK_PLAN.md](BENCHMARK_PLAN.md)

## Perimetro e metodo

| | FreeTNU | Tushi OS NEXT |
|---|---|---|
| Sorgente | github.com/tnuproject/freetnu, clone read-only fuori dal repo Tushi | questo repo |
| Commit auditato | `7473eb966a0527348ce101003e2485bf7e183fbc` (2026-12-26, "Merge feat/pidns: release 0.5.16") | `e02bcf7` (main, M20 chiuso) |
| Licenza | BSD-2-Clause | GPL-3.0 (vedi `LICENSE`) |
| Identità | OS Unix-like x86_64 da zero, kernel `no_std` Rust che parla ABI syscall Linux | OS indipendente da zero, kernel C/Assembly, bootloader/VFS/TushiFS/compositor propri, ABI Linux nativa nel kernel |
| Dimensione misurata | kernel ~74,7k righe Rust, userland nativo ~31,5k (wc totale, inclusi commenti) | ~43,5k LOC kernel-side C/asm, boot ~1,1k, userland ~12k, test propri ~21,5k |
| Baseline test | suite presente nel repo (189 file in `tests/`), **non rieseguita da noi** | host 1103 PASS / boot QEMU 197/0/0, gate CI sul commit; suite completa non rieseguita localmente all'integrazione finale (claim da CI, dichiarato) |
| Hardware reale | una macchina di riferimento dichiarata (Vivobook Tiger Lake, Wi-Fi AX201); GPU/NVIDIA/BT/USB-audio/webcam/SOF dichiarati NOT TESTED o simulati | **TESTED limitato**: primo boot hardware reale ASUS X541U da USB (2026-12-26 19:01, foto: schermata identità, RAM 7962 MiB, TASKS 2, TICKS 56 — schermata statica, contatore congelato nel disegno, non prova timer live) = bootloader UEFI/kernel/GOP/mappa RAM provati; desktop da USB, xHCI, input, storage su hardware reale = NOT TESTED |

### Classificazioni

`IMPLEMENTED` presente nel codice letto · `TESTED` test specifici presenti
(vedi asimmetria sotto) · `PARTIAL` presente con limiti evidenti ·
`NOT TESTED` nessuna evidenza di verifica · `DOCUMENTED ONLY` solo
README/docs, prove insufficienti · `MISSING` assente/non trovato.

### ⚠️ Asimmetria delle evidenze (leggere prima delle tabelle)

1. **FreeTNU non è stato buildato né eseguito in questo audit** (solo
   lettura testo del clone). I benchmark QEMU FreeTNU sono stati cancellati
   per decisione di Tushi (2026-12-26 19:10 CET): TCG senza KVM, valore
   limitato; confronto serio rimandato a hardware reale. Per FreeTNU `TESTED` significa quindi *"esiste un test
   specifico nel repo"* (path citato), **esito non verificato da noi**.
   Per Tushi `TESTED` significa test QEMU/host con baseline asserita in CI.
   Confrontare i due `TESTED` come equivalenti sarebbe un errore: la colonna
   Evidenza dice sempre quale dei due è.
2. **Tre submodule FreeTNU sono vuoti nel clone** (`invidio`,
   `kernel/compat/bsd`, `kernel/compat/nvidia`): driver BSD (Wi-Fi/Ethernet/
   DRM i915/radeon/amdgpu) e moduli NVIDIA **non sono auditabili** qui; ogni
   claim su di essi è al massimo `DOCUMENTED ONLY` in questo audit.
3. README ≠ verificato, per entrambi. Dove docs e codice divergono, vale il
   codice e la divergenza è segnalata (per Tushi: elenco in
   [ARCHITECTURAL_GAP_ANALYSIS.md](ARCHITECTURAL_GAP_ANALYSIS.md) §10).
4. Nessun benchmark è stato eseguito (decisione Tushi, sopra): tutti `NOT TESTED`
   ([BENCHMARK_PLAN.md](BENCHMARK_PLAN.md)). Nessuna riga di questa matrice
   afferma prestazioni.

Legenda colonne: **Impatto** = impatto del gap su compatibilità/prestazioni
Tushi (alto/medio/basso); **Costo** = costo stimato per Tushi
(basso/medio/alto); **Priorità** P0/P1/P2. Le proposte sono dettagliate e
classificate ADOPT/ADAPT/REJECT/INVESTIGATE in
[TUSHI_OPTIMIZATION_PROPOSALS.md](TUSHI_OPTIMIZATION_PROPOSALS.md).

## 1. Boot e inizializzazione

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Bootloader | PARTIAL (esterno: Limine BIOS+UEFI, nessun bootloader proprio) | IMPLEMENTED+TESTED (UEFI proprio, GOP, slot A/B) | F: `boot/limine.conf`, `kernel/src/limine.rs`; T: `boot/boot.c` | F: dipendenza totale Limine; T: solo UEFI x86-64, niente BIOS | basso | Mantenere bootloader proprio (REJECT Limine) | — | P2 |
| Secure Boot | MISSING (da disattivare, dichiarato) | PARTIAL (OVMF, chiavi TEST pubblicate; produzione NOT TESTED) | F: README quick start; T: `SECURITY.md`, `scripts/secure-boot-test.sh` | Entrambi: produzione NOT TESTED | medio | Custodia chiavi = decisione utente, già documentata | medio | P2 |
| Firma kernel/update, rollback | IMPLEMENTED (OTA Ed25519, snapshot/rollback; test presenti) | IMPLEMENTED+TESTED (Ed25519, A/B, trial boot, rollback QEMU) | F: `docs/ota.md`, `userland/src/bin/tnu-update.rs`; T: `boot/boot.c:470`, installer | F: esito test non verificato; T: chiavi TEST | basso | Nessuna: parità concettuale, Tushi già avanti sul boot | — | P2 |
| Init userspace | IMPLEMENTED (PID1 `bootd`, unit INI, restart policy, 27 unit) | PARTIAL (init in-kernel, respawn serviced/desktop; niente init Linux) | F: `userland/src/bin/bootd.rs`, `rootfs/etc/bootd/`; T: `kernel/main.c:1037` | T: niente servizi Linux, niente login | medio | ADAPT: supervisore servizi ring 3 minimale proprio | medio | P1 |
| Root filesystem live/installata | IMPLEMENTED (initramfs tar/gzip lazy; root ext4 journaled) | IMPLEMENTED+TESTED (ESP FAT + TushiFS virtio-blk, installer) | F: `kernel/src/fs/initrd.rs`, `image.rs`; T: `fs/tushifs.c`, `apps/installer.c` | F: initramfs desktop ~2,4 GiB dichiarati; T: root ≤256 MiB | medio | Vedi §7 filesystem | alto | P1 |
| Hardware reale | PARTIAL (1 macchina dichiarata) | TESTED limitato (boot ASUS X541U: UEFI/kernel/GOP/RAM; desktop/xHCI/input/storage HW NOT TESTED) | F: README Status; T: foto boot 2026-12-26, `docs/HARDWARE.md` | Entrambi lontani da HCL ampia; T: niente xHCI/USB mass-storage | alto | ADAPT xHCI + USB mass-storage (M21 fermata da Tushi in attesa di questo audit: priorità da decidere) | alto | P0 |

## 2. Scheduler

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Preemption | IMPLEMENTED (slice/nice, wake-up preemption) | IMPLEMENTED+TESTED (RR 3 priorità, quanto 3 tick @100 Hz) | F: `kernel/src/proc/mod.rs` `schedule()`; T: `kernel/sched.c:455` | T: niente aging (starvation by design) | medio | ADOPT aging/nice semplice | basso | P1 |
| SMP user code | IMPLEMENTED (per-CPU runq + stealing, user code su tutti i CPU) | PARTIAL (AP bring-up reale, ma AP senza user code; `g_current` globale) | F: `kernel/src/proc/runq.rs`; T: `kernel/smp.c:94`, `kernel/sched.c` | F: big kernel lock serializza il kernel; T: single-core effettivo | alto | ADAPT SMP scheduling (vedi proposte) | alto | P0 |
| Locking kernel | PARTIAL (BKL dichiarato, mitigazioni RT/IRQ priority) | PARTIAL (`cli/sti` diffuso, mutex senza PI) | F: `kernel/src/arch/smp.rs:8`, README Status; T: `kernel/sched.c:121` | Entrambi: tetto scalabilità syscall-heavy | alto | INVESTIGATE modello gate/wait prima di SMP | medio | P0 |
| Policy RT / affinity / cgroup CPU | IMPLEMENTED (FIFO/RR anti-starvation, affinity, cpu.max/weight, freeze) | MISSING/PARTIAL (affinity dichiara solo CPU 0) | F: `proc/mod.rs` `level()`, `syscall/misc.rs` 203/204; T: dispatch affinity | F: DEADLINE non verificata | medio | ADAPT dopo SMP | medio | P2 |
| Limiti task | IMPLEMENTED (nessun cap statico evidente) | PARTIAL (cap duri: 32 task, 32 fd/proc, 32 file aperti globali, 32 oggetti IPC/socket globali, 32 pipe globali, 64 chiavi futex, 8 memfd globali) | T: `kernel/sched.h:22` | T: cap incompatibili con app moderne | alto | ADOPT tabelle dinamiche | medio | P0 |
| Modello attesa | IMPLEMENTED (enum `Block` + gate con stamp/generazioni) | IMPLEMENTED (wakeup senza reschedule immediato) | F: `proc/mod.rs:45`, `Gate`; T: `kernel/sched.c` | F: costo su molti task non misurabile da lettura | medio | INVESTIGATE (idea, non codice) | medio | P1 |

## 3. Memoria virtuale

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| COW fork | IMPLEMENTED (refcount frame, COW bit, possesso in place se ultimo owner) | MISSING (fork eager O(RSS), copia pagina per pagina) | F: `kernel/src/mm/paging.rs` `clone_user()`/`fault()`; T: `kernel/process.c:2694` `fork_copy_level` | T: fork di CPython/git costoso, niente condivisione RO | alto | ADAPT COW (P0) | alto | P0 |
| Demand paging / page fault | IMPLEMENTED (anon zero, file-backed, SHM, device, swap-in; SIGSEGV con siginfo) | MISSING (fault ring 3 = segnale/terminazione; stack fisso 256 KiB) | F: `kernel/src/trap.rs`, `mm/paging.rs` `fault()`; T: `kernel/process.c:2623` | T: niente stack growth, overcommit, lazy load | alto | ADAPT demand paging con COW | alto | P0 |
| mmap semantica | IMPLEMENTED (VMA BTree, backing Anon/File/Shm/Dev/Phys, MAP_SHARED/PRIVATE, mremap, mlock) | PARTIAL (private per copia con MAP_FIXED/NOREPLACE implementato in arena/brk; shared vero solo memfd/file ≤4 MiB, cap 8 = solo mapping MAP_SHARED file/processo, hint senza FIXED ignorato, PROT_NONE alloca frame) | F: `mm/vmas.rs`, `syscall/mem.rs`; T: `kernel/process.c:3119` | T: MAP_SHARED anonimo e MAP_SHARED|FIXED ENOSYS (MAP_FIXED privato ok), niente SIGBUS oltre EOF (zeri) | alto | ADAPT VMA model + page cache unificata | alto | P0 |
| Allocator kernel | IMPLEMENTED (slab classi piccole + ordini grandi, self-test, magic check) | PARTIAL (free-list con coalescing/poison su arena fissa 1 MiB) | F: `mm/heap.rs`; T: `mm/heap.c`, `kernel/main.c:53` | T: oltre 1 MiB kmalloc=NULL; PMM bitmap senza buddy | alto | ADOPT heap espandibile da PMM | medio | P0 |
| Page cache / shm | IMPLEMENTED (`ShmObj` unificato: page cache file, memfd, SysV shm, seals, evict) | PARTIAL (page cache solo MAP_SHARED file ≤4 MiB, writeback a msync/munmap/exit) | F: `mm/shm.rs`; T: `kernel/process.c` shared mapping | T: read/write incoerenti fino a writeback (dichiarato) | alto | ADAPT oggetto page-cache unico | alto | P1 |
| Swap / OOM | IMPLEMENTED (swap file/partizione, OOM kill largest + retry syscall) | MISSING (niente swap/overcommit/OOM killer; errore esplicito) | F: `mm/swap.rs`, `tests/progs/swap.c`; T: cap 32 MiB/proc `process.h:15` | T: cap 8192 frame privati/processo (32 MiB incluse page table; MAP_SHARED/shm esclusi, non RSS totale) | medio | INVESTIGATE swap; ADOPT rimozione cap rigido | medio | P1 |
| ASLR / W^X | IMPLEMENTED (PIE/mmap/stack/brk slide, KASLR via Limine, W^X audit) | PARTIAL (ASLR user per-exec, W^X enforced, niente KASLR) | F: `proc/elf.rs` `slide()`, `hardening.rs`; T: `kernel/process.c:46` | T: entropia PIE ~17 bit | medio | ADOPT più entropia; KASLR INVESTIGATE | basso/medio | P2 |
| Huge pages / NUMA | MISSING/NOT TESTED (nessun hit mm/; mbind stub 0) | PARTIAL (huge 2 MiB solo direct map/fb) | F: `syscall/misc.rs` 237/238; T: `mm/vmm.c` | Entrambi assenti lato user | basso | INVESTIGATE | medio | P2 |
| Leak strutturali | Non evidenti da lettura | PARTIAL (tabelle pagina intermedie mai liberate all'unmap) | T: `mm/vmm.h:24` | T: leak sotto churn address space | medio | ADOPT reclaim tabelle | medio | P1 |

## 4. Processi e thread

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| fork/clone/execve/wait | IMPLEMENTED (clone flags completi, vfork wake, wait4/waitid, pgid/sid, job control) | IMPLEMENTED+TESTED subset (clone thread/fork-shaped, execve con rollback, wait WUNTRACED/WCONTINUED, job control) | F: `proc/mod.rs` `clone()`; T: `kernel/syscall.c:3249`, `process.c:2856`, musl-jobctl | T: vfork=fork eager; immagine exec ≤4 MiB | medio | Vedi COW/cap | alto | P0 |
| Segnali | IMPLEMENTED (65 segnali, queue+siginfo, altstack, signalfd, POSIX timer) | PARTIAL+TESTED (rt_sigaction/altstack/signalfd/itimer, segnali 1-31; **niente SA_RESTART**, RT 32-64 assenti, pending bitmask) | F: `proc/signal.rs`; T: `kernel/compat.c:720` | T: EINTR anche con SA_RESTART = deviazione semantica per app reali | alto | ADOPT SA_RESTART | medio | P0 |
| futex | IMPLEMENTED (WAIT/WAKE/bitset/requeue/PI/waitv/robust exit) | PARTIAL+TESTED (WAIT/WAKE, bitset non modellato, REQUEUE/PI ENOSYS, robust mai percorsa, 64 chiavi globali, wake-all + polling 100 Hz) | F: `kernel/src/futex.rs`; T: `kernel/compat.c:1337` | T: owner-death non recuperata | alto | ADOPT requeue+robust; PI P2 | medio | P1 |
| epoll/poll/select | IMPLEMENTED (ET, one-shot, nesting anti-ciclo, pwait mask) | PARTIAL+TESTED (ET/ONESHOT/RDHUP veri, max 32 entry, niente nesting) | F: `fs/epoll.rs`; T: `kernel/ipc_sock.c` | T: cap 32 entry incompatibile con server/GUI | alto | ADOPT cap dinamici | basso | P0 |
| Namespaces | IMPLEMENTED (pid/user/mount/net/ipc/uts/cgroup, setns, test anti-escape) | MISSING | F: `proc/ns.rs`, `proc/cred.rs`, `fs/mount.rs`, `tests/progs/ns_escape.c` | F: netns senza veth; time ns MISSING | medio | ADAPT pid/mount ns dopo SMP/VM | alto | P2 |
| cgroups v2 | PARTIAL (pids/memory/cpu/cpuset/freeze; limiti dichiarati parziali) | MISSING | F: `cgroup.rs`, `cgroup/limits.rs` | F: niente limite I/O, file data non conteggiata | basso | INVESTIGATE | alto | P2 |
| IPC (SysV/POSIX mq/uring/AIO/pidfd/ptrace) | IMPLEMENTED (tutti, uring ~1300 righe) | PARTIAL (pipe/AF_UNIX/eventfd/timerfd/signalfd; uring/AIO/ptrace MISSING) | F: `syscall/ipc.rs`, `uring.rs`, `ptrace.rs`; T: `kernel/ipc_sock.c` | T: niente debugger/ptrace | medio | INVESTIGATE uring; ADAPT ptrace minimo | alto | P2 |
| TLS | IMPLEMENTED (arch_prctl FS/GS, CLONE_SETTLS, i386 GDT TLS, GS per Wine) | IMPLEMENTED+TESTED (arch_prctl FS/GS, musl/glibc TLS veri) | F: `syscall/process.rs` arch_prctl; T: musl-dyn-tls, glibc-pthread | T: niente i386 | basso | Nessuna | — | P2 |

## 5. Syscall e ABI

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Copertura numeri Linux x86_64 | IMPLEMENTED ~300 numeri gestiti (stima da match dispatch) | PARTIAL ~169 numeri con case nel dispatch, ~164 reali (~37% dei numeri, concentrati su musl/glibc) | F: `kernel/src/syscall/mod.rs` `route()`; T: `kernel/syscall.c:2515` `linux_dispatch` | Entrambi: clone3/rseq ENOSYS onesto | alto | ADOPT espansione guidata da ENOSYS log | medio | P1 |
| Compat i386 (int 0x80) | IMPLEMENTED (traduzione struct, MAP_32BIT, segnali 32-bit) | MISSING (niente ELF32) | F: `syscall/compat.rs`; T: `exec/elf64.c` | F: clone3/rseq ENOSYS anche i386 | basso | REJECT per ora (fuori missione Linux-first x86_64) | alto | P2 |
| Semantica fine (restart, maschere, fd truncation, timeout) | IMPLEMENTED (restart registri intatti, ppoll/pselect/epoll_pwait EINTR, SO_RCVTIMEO) | PARTIAL (niente SA_RESTART; opzioni socket in parte senza effetto) | F: `syscall/mod.rs` `descriptors()`; T: `kernel/compat.c:4` | Vedi segnali | alto | ADOPT SA_RESTART + audit semantica | medio | P0 |
| Validazione puntatori user | IMPLEMENTED (check pagina per pagina con fault-in, EFAULT, limiti argv/env) | IMPLEMENTED+TESTED (copy_user per-pagina chunked, stac/clac, fd 64-bit validati) | F: `syscall/mod.rs` `check()`; T: `kernel/process.c:2536`, musl-hardening | T: copy con IRQ off (latenza) | medio | ADAPT copy_user senza IRQ off dopo SMP | medio | P1 |
| glibc / musl non modificati | DOCUMENTED+evidenza indiretta forte (bash/curl/Plasma/Firefox test presenti; glibc rilevata da PT_INTERP) | TESTED nominati (musl statica/dinamica+dlopen, glibc ld-linux vero, binari Ubuntu sed/grep/ls/cat/head/wc/mkdir/cp/rm/mawk) | F: `proc/elf.rs`, `tests/qemu/segments.txt`; T: Makefile, boot_test marker | F: esiti non verificati da noi; T: sort/gawk esclusi dichiarati | alto | ADOPT matrice app nominate (già processo Tushi) | basso | P1 |
| Syscall proprie | IMPLEMENTED additive 500+ (proclist/dmesg/keymap…) | IMPLEMENTED ~50 `TUSHI_SYS_*` native + personality Windows PE | F: `syscall/process.rs`; T: `kernel/syscall.c:5769`, `compat/windows/kernel32.c` | — | basso | Mantenere identità: tre personality Tushi sono un differenziatore | — | P2 |
| Discrepanze docs syscall | README LOC kernel sottostimato (~50k dichiarati vs ~74,7k misurati) | **Corrette post-audit**: renameat (264) in tabella + test diretto linux-m12; header boot 197; getrandom DRBG seed condizionale RDSEED/RDRAND/weak-jitter; getuid/geteuid testate (musl-hello) | T: `docs/LINUX_SYSCALL_STATUS.md` vs `linux_dispatch` | geteuid/getegid =uid/=gid (fallthrough 102/107 e 104/108) | medio | Fatto (PR docs post-audit); resta docs-audit in CI | basso | P0 |

## 6. ELF e linker

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Loader ELF64 ET_EXEC/ET_DYN/PT_INTERP | IMPLEMENTED (segmenti VMA demand-paged, auxv completo, secure-exec) | IMPLEMENTED+TESTED subset (PT_INTERP via VFS, static-PIE, rollback exec; immagine ≤4 MiB) | F: `proc/elf.rs`; T: `exec/elf64.c`, `process.c:320` | T: PT_INTERP ≤63 byte, argv/envp execve ≤32+32, path ≤127 char, ET_DYN entro 1 GiB | medio | ADAPT lazy segment load con demand paging | alto | P1 |
| Dynamic linker | MISSING by design (ld-linux/ld-musl del programma) | MISSING by design per musl/glibc veri; loader proprio `ld_tushi` per binari tushi-linux | F: `proc/elf.rs`; T: `compat/linux/ld_tushi.c` | T: ld_tushi niente lazy PLT | basso | Mantenere delega a linker veri | — | P2 |
| vDSO | IMPLEMENTED (pagine vDSO, update time) | MISSING | F: `kernel/src/vdso.rs` | T: clock_gettime sempre syscall | medio | ADOPT vDSO clock/getcpu | medio | P1 |
| binfmt_misc / shebang | IMPLEMENTED (magic/extension; shebang PARTIAL non verificato path) | MISSING kernel-side (BusyBox ash in userland) | F: `kernel/src/binfmt.rs`; T: assenza in exec | — | basso | INVESTIGATE shebang kernel | basso | P2 |
| Core dump | NOT TESTED (non cercato in profondità) | MISSING (nessun percorso core) | T: grep exec/kernel | Entrambi deboli su debug post-mortem | basso | INVESTIGATE | medio | P2 |

## 7. Filesystem

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| VFS / mount | IMPLEMENTED (Node Arc, mount ns veri, bind/pivot/overlay, walk anti-escape) | PARTIAL (una root TushiFS + overlay /proc /dev; niente mount(2), bind, ns) | F: `fs/vfs.rs`, `fs/mount.rs`; T: `fs/vfs.c` | T: mutex FS globale, 32 file aperti globali, PATH_MAX 128 | alto | ADAPT VFS multi-mount; ADOPT cap dinamici | alto | P0/P1 |
| FS nativo/journal | IMPLEMENTED ext2/3/4 proprio (extent, htree, journal dichiarato, ACL/xattr) | PARTIAL TushiFS proprio (timestamp/permessi/symlink veri; niente journal, hardlink, xattr/ACL) | F: `fs/ext2.rs`, `fs/diskroot.rs`; T: `fs/tushifs.c` | F: ext4 64bit/csum write da fare; T: file max 4,047 MiB, power-loss NOT TESTED | alto | ADAPT journal TushiFS + file grandi (non copiare ext4) | alto | P0 |
| Volumi interop | IMPLEMENTED FAT/exFAT/NTFS rw, iso9660 (NTFS solo mkntfs: NOT TESTED dischi Windows veri) | PARTIAL FAT32 solo ESP, non montabile come root user | F: `fs/ntfs.rs`, `fs/volume.rs`; T: `fs/fat32.c` | F: Btrfs/XFS/FUSE/LUKS-root MISSING dichiarati | medio | ADAPT FAT32 montabile; REJECT NTFS ora | medio | P2 |
| /proc /sys /dev | IMPLEMENTED (procfs ampio, sysfs mirato libdrm/udev/Xorg, devpts/tmpfs/mqueue/cgroup2) | PARTIAL (/proc snapshot, niente self/exe/fd/maps; /dev base) | F: `fs/procfs.rs`, `syscall/mount.rs`; T: `fs/procfs.c` | T: app che leggono /proc/self/* falliscono | alto | ADOPT /proc/self/exe,fd,maps + tmpfs | medio | P1 |
| Permessi/utenti | IMPLEMENTED (uid/gid/mode, setuid, sticky, ACL, xattr capability, user ns mapping, login/sudo) | PARTIAL (12 bit, sticky enforced, setuid mai onorato, euid=uid non separato, niente gruppi supplementari/login) | F: `fs/vfs.rs` acl, `rootfs/etc/passwd`; T: `fs/tushifs.c`, `kernel/cred.h` | T: euid non separato da uid | alto | ADOPT euid separato + setuid onorato con no_new_privs | medio | P1 |
| Persistenza/crash safety | TESTED presenti (hostfs power/ext4/ntfs, fsyncs) — esiti non verificati | TESTED two-boot QEMU; crash/power-loss NOT TESTED | F: `tests/hostfs/`; T: boot test two-boot, `tushifs.h:91` | Entrambi: storage su hardware reale NOT TESTED | alto | ADOPT test power-loss harness | medio | P1 |

## 8. Networking

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Stack IP | IMPLEMENTED IPv4+IPv6/SLAAC, ARP, ICMP, routing, frammentazione, conntrack/NAT/firewall nft-ish, netlink | PARTIAL IPv4 only, niente frammentazione, ARP cache 8 | F: `kernel/src/net/` (~9,4k righe); T: `kernel/net.c` | F: veth/VLAN/VXLAN MISSING | alto | ADAPT IPv6 dopo TCP solido | alto | P2 |
| TCP | IMPLEMENTED (stati completi, retransmit/RTO, keepalive, window, PMTU, accept queue) | PARTIAL client stop-and-wait, max 8 conn TCP + 8 endpoint UDP, niente OOO reassembly, **listen esterno assente** (IP esterno EOPNOTSUPP; wildcard 0.0.0.0 riesce ma silenziosamente irraggiungibile dall'esterno, limite noto) | F: `net/tcp.rs`; T: `kernel/net.c:476`, `net.h:134` | T: niente server esterno (wildcard listen silenzioso = trappola per app server), niente congestion control moderno | alto | ADOPT listen esterno + OOO + window; prima EOPNOTSUPP onesto anche per wildcard | alto | P0 |
| UDP/socket API | IMPLEMENTED (INET/INET6/UNIX seqpacket/SCM_RIGHTS/creds, PACKET, NETLINK, sockopt, timeout) | PARTIAL+TESTED (UNIX stream/dgram/abstract, SCM_RIGHTS limitato max 4 fd, INET loopback+client) | F: `net/socket.rs`, `net/unix.rs`; T: `kernel/ipc_sock.c` | T: opzioni in parte memorizzate senza effetto | alto | ADOPT SCM_RIGHTS pieno, sockopt effettivi | medio | P1 |
| Polling/concorrenza | PARTIAL (eventi/gate + `net::poll()` cooperativo sotto BKL; virtio-net 1 coda polling 1 ms dichiarato) | PARTIAL (polling in socket call/idle, niente IRQ RX) | F: `docs/virtual-machines.md`; T: `kernel/net.c` `net_poll` | Entrambi: latenza sotto carico non misurata (NOT TESTED) | alto | ADAPT RX IRQ-driven + code | alto | P1 |
| DHCP/DNS/TLS app | IMPLEMENTED userland (dhclient RFC2131, resolv.conf, SNTP; resolver libc su socket kernel) | PARTIAL+TESTED (DHCP/DNS A kernel+musl; curl+mbedTLS HTTPS solo vs peer locale; egress reale NOT TESTED) | F: `userland/src/bin/netutils.rs`; T: `kernel/net.c`, Makefile curl | T: Internet reale NOT TESTED | alto | ADOPT test egress slirp dichiarato | basso | P1 |
| Driver rete/Wi-Fi | PARTIAL (e1000/r8169/rtl8139/virtio nativi; iwx AX201 dichiarato su HW vero; altri nel submodule vuoto = DOCUMENTED ONLY) | PARTIAL (virtio-net QEMU) | F: `drivers/net/`; T: `drivers/` virtio_net | F: WPA3/chip recenti MISSING; T: niente Ethernet/Wi-Fi reale | medio | INVESTIGATE e1000/virtio prima di Wi-Fi | alto | P2 |

## 9. Grafica

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Percorso app→finestra | IMPLEMENTED Wayland standard: app→KWin (compositor esterno) su Unix socket + dma-buf/PRIME o shm; kernel fornisce DRM dumb/PRIME, evdev, logind-seat | IMPLEMENTED+TESTED subset: app→AF_UNIX wayland-0→bridge kernel SCM_RIGHTS→desktop ring 3 (compositor proprio) → GOP fb software | F: `drivers/drm.rs`, `docs/desktop-kde-wayland.md`; T: `apps/desktop.c`, `compositor/wayland_server.c`, `kernel/display.c` | F: rendering CPU llvmpipe default; T: niente vsync/GPU | alto | Mantenere compositor proprio; ADAPT dmabuf/popup/dnd | alto | P1 |
| Wayland protocol coverage | IMPLEMENTED via KWin/Plasma 6 (test desktop presenti, esiti non verificati) | PARTIAL 7 globals (compositor/shm/xdg_wm_base/seat/output/subcompositor/data_device); popup/dnd/dmabuf/touch = errore dichiarato | F: `tests/qemu/desktop-ready.txt`; T: `compositor/wayland_server.c:1476`, libwayland 1.22 vera testata | T: 1 finestra+1 subsurface/client, max 12 finestre | alto | ADOPT popup/positioner, axis/touch, dmabuf | alto | P1 |
| Desktop/toolkit reali | DOCUMENTED+test presenti Plasma/SDDM/Firefox Wayland (KVM CI dichiarata) | NOT TESTED GTK/Qt/Firefox (dichiarato); cairo stack solo test statico musl | F: `tests/kvm/firefox.py`, screenshot; T: `docs/WAYLAND.md` | Distanza Tushi da GTK/Qt: ordini di grandezza (cap, D-Bus, Mesa, xkbcommon) | alto | Roadmap toolkit dopo cap/VM/FS | alto | P2 |
| GPU/accelerazione | PARTIAL/DOCUMENTED ONLY (DRM minimale proprio su fb; driver veri nel submodule vuoto, NOT TESTED HW, i915 con errori dichiarato) | MISSING (software GOP, blit CPU dirty-rect unica) | F: `drivers/drm.rs`, `docs/design/graphics.md`; T: `apps/desktop.c:540` | Entrambi: niente accelerazione verificata su HW | medio | INVESTIGATE virtio-gpu prima di GPU reale | alto | P2 |
| Input/seat | IMPLEMENTED evdev/libinput, logind emulato, VT switch | PARTIAL PS/2 + UHCI HID, seat proprio | F: `userland` tnu-logind; T: `drivers/` ps2/uhci | T: niente touch/axis | medio | ADOPT axis/touch Wayland | medio | P2 |

## 10. Sicurezza

| Funzionalità | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Hardening CPU | IMPLEMENTED NX/SMEP/SMAP/UMIP/canary/KASLR/W^X audit/ASLR | PARTIAL+TESTED NX/SMEP/SMAP/W^X/ASLR user; niente canary/KASLR | F: `arch/cpu.rs`, `hardening.rs`; T: `kernel/process.c`, musl-hardening | T: niente stack protector kernel | medio | ADOPT canary; KASLR INVESTIGATE | basso/medio | P1 |
| Isolamento | IMPLEMENTED ring3, caps, user/mount/pid/net ns, seccomp BPF, ptrace yama-like, cgroup device | PARTIAL ring3, capability mask non delegabile, caps azzerate a exec; niente ns/seccomp/landlock | F: `cred.rs`, `seccomp.rs`; T: `kernel/cred.h` | T: desktop CAP_DISPLAY, serviced uid0 | alto | ADAPT seccomp minimo dopo ns pid/mount | alto | P2 |
| Utenti/login | IMPLEMENTED passwd/sudo/polkit emulato, file caps | PARTIAL uid/gid+caps, niente login/password/euid | F: rootfs passwd/sudoers; T: `SECURITY.md:242` | T: sessione uid1000 default | medio | ADOPT euid + login minimale | medio | P1 |
| Update/pacchetti firmati | IMPLEMENTED Ed25519 tpkg/OTA | IMPLEMENTED+TESTED Ed25519 update A/B; niente package manager | F: `userland/src/sign.rs`; T: `boot/boot.c` | Entrambi chiavi produzione = decisione utente | basso | INVESTIGATE repo pacchetti firmato proprio | medio | P2 |
| Fuzzing | MISSING (nessun riferimento fuzzer in tests/) | IMPLEMENTED+TESTED fuzz host ~920k input dichiarati, ASan/UBSan | F: grep tests/; T: tests host | F: regression mirate forti, fuzz assente | medio | Mantenere vantaggio Tushi; ADOPT fuzz syscall dispatch | basso | P1 |
| MAC/disco cifrato | MISSING SELinux/AppArmor, LUKS root assente dichiarato | MISSING | F: grep kernel/src; T: `SECURITY.md` | Entrambi assenti | basso | REJECT ora | alto | P2 |

## 11. Qualità e manutenibilità (trasversale)

| Aspetto | FreeTNU | Tushi | Evidenza | Limite noto | Impatto | Proposta | Costo | Priorità |
|---|---|---|---|---|---|---|---|---|
| Modularità | IMPLEMENTED moduli per area, commenti "perché", naming coerente | PARTIAL moduli puri host-testabili, ma `syscall.c` 5.972 + `process.c` 3.922 righe monoliti | F: `kernel/src/main.rs` mod; T: wc kernel/ | F: file grandi ext2 2.788, xhci 2.402; T: Makefile 1.346 | medio | ADOPT split syscall.c per famiglia | medio | P1 |
| Test | PARTIAL integrazione QEMU vasta (189 file, device simulati, KVM Firefox CI), unit Rust quasi assenti (23 `#[test]`), niente lint gate trovato | IMPLEMENTED host ASan/UBSan 18 suite + boot QEMU marker/screendump + fuzz + gate CI numerici | F: `tests/`, `.github/workflows/`; T: `.github/workflows/ci.yml`, TESTING.md | F: esiti non verificati; T: baseline boot da CI | alto | Mantenere gate; ADOPT device simulati per HW assente | medio | P1 |
| Docs onestà | IMPLEMENTED limiti dichiarati in README Status con onestà insolita; LOC sottostimato | PARTIAL limiti dichiarati bene in WAYLAND/SECURITY; discrepanze storiche §10 corrette post-audit, stratificazione resta rischio | F: README Status; T: DEVELOPMENT_STATUS doppia tabella | Entrambi: stratificazione | medio | ADOPT banner obsolescenza + docs audit in CI | basso | P0 |
| Dipendenze/ecosistema | PARTIAL Limine, submodule driver, universev2 1380+ pacchetti esterni, Mesa/KDE/Firefox upstream | PARTIAL fetch pinnati hash ~10 progetti esterni a build time, nessun blob committato | F: `.gitmodules`, Makefile; T: Makefile righe 316-830 | F: maturità percepita dipende da esterno non auditato | medio | Mantenere pin/hash; REJECT dipendenza ecosistema esterno opaco | — | P2 |
| App reali nominate | Test presenti: bash/curl/Plasma/Firefox/nginx/sshd/bubblewrap/Wine; DOCUMENTED ONLY: Podman, VSCodium, LibreOffice, Steam (solo prerequisiti) | TESTED nominate: BusyBox/Lua/SQLite/CPython/git(no remoto)/cairo/make/tar/gzip/curl HTTPS peer locale/glibc Ubuntu subset | F: `tests/qemu/`, rootfs apps; T: Makefile/boot_test/installer | Asimmetria evidenze §metodo | alto | ADOPT matrice app con evidenza per riga (già processo) | basso | P1 |

## Sintesi onesta

**Dove FreeTNU è più maturo (evidenza codice):** compatibilità Linux come
prodotto (~300 syscall, i386, epoll/futex PI/uring/seccomp/ptrace/bpf),
namespace+cgroup quasi completi, VM completa (COW, demand paging, swap, page
cache unificata), storage serio (ext4 journal, NTFS/FAT/exFAT, NVMe/AHCI/xHCI),
networking completo (IPv6, TCP server, NAT/firewall/netlink, Wi-Fi AX201
dichiarato su HW), desktop reale Plasma/KWin/Firefox via stack Linux standard,
init con servizi, hardening con KASLR/canary.

**Dove Tushi ha scelte interessanti / è avanti:** bootloader UEFI proprio con
A/B+Ed25519+trial boot (FreeTNU dipende da Limine, niente Secure Boot), tre
personality (nativa/Linux/Windows PE) allo stesso exec, compositor Wayland
proprio come motore di protocollo puro host-testabile con kernel che non
conosce Wayland, moduli puri testati su host con ASan/UBSan + fuzzing (assente
in FreeTNU), gate CI numerici che non si abbassano, installer che installa
l'userspace Linux vero con preflight, ENOSYS discovery log. Tushi è molto più
giovane/piccolo: il gap principale non è di idee ma di **tetti strutturali**
(cap 32/32/32, fork eager, niente demand paging, heap 1 MiB, file max 4,047 MiB,
single-core effettivo, TCP client-only) che FreeTNU ha già superato.

**Cosa questa matrice non afferma:** prestazioni (nessun benchmark eseguito),
funzionamento FreeTNU (non eseguito), hardware reale oltre la macchina
dichiarata FreeTNU e il primo boot ASUS X541U di Tushi (TESTED limitato a
bootloader UEFI/kernel/GOP/mappa RAM, schermata statica; desktop da USB,
xHCI, input e storage su hardware reale NOT TESTED).

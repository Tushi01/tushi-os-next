# Security — Tushi OS NEXT

Principi: separazione kernel/user, W^X/NX, validazione di ogni input
non fidato (ELF/PE/filesystem/syscall/rete), permessi su file e
oggetti, niente esecuzione automatica di binari scaricati.
Audit e finding: `docs/M11-AUDIT.md` (F1 uid0, F2 catena fiducia,
F3 trial-boot, F4 self-test produzione, F5 FB claim per nome).
Fase 3 M11 li chiude come sotto; limiti residui dichiarati in fondo.

## Randomness, ASLR, SMAP/SMEP (track E hardening)

`getrandom`, `/dev/random`, `/dev/urandom` e i byte
`AT_RANDOM` dell'auxv sono output di un DRBG HMAC-SHA256
(counter mode, ratchet per blocco, `kernel/random_core.h`)
seedato a boot da `kernel/random.c`. La forza e' quella
della sorgente dichiarata nella riga di boot
`RANDOM source=... entropy_est_bits=...`:

- **rdseed** (CPUID leaf 7 EBX.18): seed 256 bit da RDSEED.
  In QEMU TCG (harness con `+rdseed,+rdrand`) e' backed
  dall'host getrandom: classe crittografica, fiducia
  nell'host/CPU dichiarata.
- **rdrand** (leaf 1 ECX.30, RDSEED assente o fallente):
  seed 256 bit dall'output condizionato del DRNG CPU.
- **weak-jitter** (nessun RNG hardware, es. `qemu64` senza
  flag o CPU vecchia): solo jitter TSC misurato a boot
  (distinct low-byte su 512 campioni, stima cappata a
  <=16 bit; misurato 5-9 distinct nei boot TCG di prova,
  stima dichiarata 1 bit) piu'
  mixing continuo del jitter IRQ del timer (non
  quantificato, mai contato). **Non e' un CSPRNG** in
  questa configurazione: output vario ma modellabile da
  chi conosce timing/boot; non usarlo per chiavi. Le libc
  lo ricevono comunque (canary/hash seed), come prima ma
  con dichiarazione esplicita della classe.

Reseed: hardware fresco ogni 1 MiB di output o 60 s;
jitter IRQ mischiato a blocchi di >=64 campioni. Niente
virtio-rng: NOT TESTED/assente, non un successo finto.
GRND_RANDOM/GRND_NONBLOCK accettati sulla stessa sorgente
(pool seedato a boot, mai bloccante); len > 1 MiB EINVAL.

**ASLR per-exec** (draw dal DRBG, granularita' pagina):
stack top 18 bit (finestra 1 GiB sotto 0x7FFFFFFFE000),
inizio arena mmap anon 28 bit (1 TiB sopra 0x700000000000),
bias PIE ET_DYN ~17 bit (finestra [0x10000000,0x30000000)
meno immagine e finestra brk 16 MiB: mai collisioni ne'
exec falliti per piazzamento), bias interp ~17 bit
([0x30000000,0x50000000) meno immagine; AT_BASE = bias).
Fork eredita il layout, execve ri-tira tutto. Limiti
dichiarati: ET_EXEC e PE preferred-base fissi (come Linux
senza PIE), brk eredita solo l'entropia PIE, niente KASLR,
con seed weak-jitter il piazzamento e' vario ma prevedibile
a chi modella il seed. Prova: `musl-hardening` exit 56
(static-PIE: finestre, exec-self con stack/mmap/main/
AT_RANDOM diversi, puntatori ostili EFAULT).

**SMAP/SMEP**: CR4.SMEP+SMAP attivi se CPUID leaf 7 li
dichiara (log `HARDENING smap=on smep=on`; in QEMU serve
`+smap,+smep`, gia' in run-qemu/boot harness). L'unico
accesso ring-0 a pagine user e' `copy_user_chunked`
(validato per pagina + cli): stac/clac attorno al chunk
esatto. Entry chiuse: SFMASK include AC, clac in
isr_dispatch (AC via popf), sigreturn azzera AC. AP
allineati al BSP. Senza feature CPU: off, dichiarato nel
log, validazione puntatori invariata (EFAULT provato da
musl-hardening in entrambe le configurazioni). Hardware
reale NOT TESTED.

## Confine di privilegio (ADR-010)

- Sessione utente **uid/gid 1000** (utente tushi): desktop, shell,
  app. Desktop con sola `CAP_DISPLAY`; shell/app nessuna capability.
- Root solo servizi dichiarati: `serviced` (CAP_DISK, broker
  installer/updater via `admin ...` con allowlist e validazione
  mittente) e `updater confirm` spawnato dal kernel.
- Syscall privilegiate richiedono uid 0 o capability dichiarata:
  raw disk (`CAP_DISK`), FB claim/input (`CAP_DISPLAY`, non piu'
  per nome processo; la creazione shm e' libera con quota per
  processo, mappare la superficie di un client richiede FB owner
  + `CAP_DISPLAY` + owner pid atteso), ICMP ping (`CAP_NET_RAW`).
  Spawn eredita
  uid/gid senza capability; credenziali esplicite (`SPAWN_EX`) solo
  da root; setuid/setgid root-only, drop irreversibile.
- Permessi file owner/group/other enforced (owner_uid+owner_gid).
- Prove: `permtest` SECURITY-USER-OK a ogni boot live; boot test
  installato (shell uid1000 negata su /etc, installer, FB claim).

## Catena boot/update (ADR-011)

- **Update v2 firmato Ed25519** (RFC 8032, verifica nostra in
  `crypto/`): firma pacchetto + firma detached kernel, key id,
  SHA-256 payload, allowlist target, versione monotona, verifica
  prima di scrivere qualsiasi slot. **HMAC v1 rifiutato**
  (`UPDATE-REJECTED legacy-hmac`); nessuna chiave privata o
  simmetrica sul device.
- **Bootloader verifica la firma detached di ogni slot kernel**
  (`KERNEL.SIG`/`KERNELB.SIG`): kernel ESP non firmato/manomesso
  non parte, recovery all'altro slot.
- **Trial boot**: apply arma `TRIAL.CFG` senza committare slot o
  versione; contatore tentativi persistito su ESP prima del jump;
  conferma (`BOOT-CONFIRMED`) solo a desktop raggiunto; dopo 3
  boot non confermati rollback automatico (`TRIAL-ROLLBACK`).
- **Self-test solo live/test** (gate `\SELFTEST` su ESP o
  `/etc/selftest`): sistema installato non esegue M3-M6/M9
  distruttivi e l'installer non copia fixture ostili
  (bad-elf/win-bad).

## Secure Boot

Provato in QEMU/OVMF con chiavi TEST snakeoil
(`scripts/secure-boot-test.sh`, integrato nel boot test): bootloader
firmato con `sbsign` boota con Secure Boot attivo (secboot CODE +
snakeoil VARS + SMM), bootloader non firmato rifiutato dal firmware
(Access Denied). Secure Boot autentica il bootloader; la firma
Ed25519 detached autentica il kernel. **Hardware reale NOT TESTED.**

Produzione, opzioni oneste:
1. **Chiave propria + enrollment**: genera la coppia offline,
   firma `BOOTX64.EFI` con `sbsign --key/--cert`, enrolla il
   certificato in db (firmware setup / `mokutil` con shim) su ogni
   macchina. Custodia chiave privata offline, mai nel repo.
2. **shim + MOK**: shim firmato Microsoft carica il bootloader
   firmato con la tua chiave MOK enrollata dall'utente.
3. **Microsoft UEFI CA**: submission per firma riconosciuta di
   default; processo esterno, non fatto.

## Chiave update: custodia e provisioning (per Tushi)

Oggi e' incorporata la **chiave TEST dichiarata**
`tushi-test-key-1` (seed pubblicato 00..1f in Makefile,
pubblica in `crypto/update_key.h`): chiunque puo' firmare, quindi
**non autentica produzione**. Per la produzione:

1. Genera il seed Ed25519 (32 byte) su macchina offline fidata;
   conservalo offline (backup cifrato separato). **Mai** nel repo,
   mai sul device, mai in chat/CI in chiaro.
2. `tools/update_pkg.py pubkey --signing-key-file seed.hex` ->
   sostituisci pubblica + key id in `crypto/update_key.h`.
3. Rebuild updater + bootloader + kernel.sig; ridistribuisci:
   la rotazione richiede nuovo updater/bootloader (niente keyring).
4. Firma pacchetti con `tools/update_pkg.py create
   --signing-key-file ... --key-id <nuovo>` fuori dal device.
5. Se il seed trapela: nuova chiave + rebuild + reinstallazione
   bootloader/updater; i pacchetti vecchi vanno rifiutati dal
   nuovo key id.

## Fuzzing parser (track G hardening)

Parser di input non fidato fuzzati host sotto ASan/UBSan in CI
(`tests/host/test_fuzz.c`, harness `tools/fuzz.sh [scale]`):
seed corpus validi (ELF ET_EXEC con PT_NOTE + ET_DYN con
PT_INTERP/PT_DYNAMIC, PE32+ con import/export/reloc/TLS,
TushiFS formattato con file indiretto, path, sockaddr
unix/abstract/inet, path /proc+/dev, sessione Wayland wire
valida) e mutazioni
strutturate deterministiche (seed PRNG fisso: byte flip,
field-write con valori interessanti, troncamenti; per TushiFS
anche riparazione CRC superblock/inode meta' delle volte per
raggiungere i controlli profondi di mount/fsck-lite, piu'
probe di scrittura su copia per i mount riusciti). Conteggi
dichiarati a scala 1 (CI): **200k ELF64 + 200k PE32+ (con
walk reloc/import/thunk/export sugli accettati) + 20k mount
TushiFS mutati + 200k path_resolve + 100k sockaddr
(round-trip format/parse) + 100k sintassi proc/dev + 100k
wayland-wire (feed frammentato, fd queue, output ben formato,
invarianti action) = 920k input mutati** (audit swarm2 G;
parser puri estratti in kernel/ipc_addr.h e
fs/procfs_parse.h, logica kernel esatta). Gli accettati
devono rispettare gli invarianti del loader (niente W+X,
entry in byte exec file-backed, range dentro il buffer, path
normalizzato senza `//`/`/./`/`/../`). Il fuzz wayland ha
trovato un overflow signed in create_buffer (w*4), corretto.
Un crash si riproduce da target + iterazione stampati.
Scala >1 per run locali piu' lunghi (`tools/fuzz.sh 5` =
4,6M input).
Copertura dichiarata, non esaustiva: niente coverage-guided
fuzzing (libFuzzer/AFL), niente fuzz del loader kernel
(process.c: mapping/relocazioni/TLS PE e PT_DYNAMIC, che il
parser ELF segnala soltanto), FAT32/GPT/rete fuori da questa
suite (hanno unit test ostili propri).

Audit syscall ostile a campione (track G, syscall M12/M13):
il pattern fd/pid 64-bit completo e' applicato su read/write/
close/dup2/dup3/fcntl F_DUPFD/mmap/pread/pwrite/readv/writev/
ioctl/fstat/getdents/ftruncate/fsync/fchdir/fchmod/statx
AT_EMPTY_PATH/dirfd (linux_fd_arg) e su kill/tkill/tgkill/
wait4/waitid/prlimit64/get_robust_list/sched_*affinity/
setuid/setgid (controllo >0x7fffffff o confronto int64 prima
di ogni cast). Poll/ppoll nfds<=64, readv/writev iovcnt<=64,
getgroups size negativa EINVAL senza scritture, affinity mask
oltre 8 byte scansionata (cap 128 B dichiarato). Finding
LOW dichiarati, non corretti in questo track (ownership
syscall.c esclusa; impatto solo sul processo chiamante):
`rt_sigaction` tronca il segnale a int (2^32+2 agisce su
SIGINT invece di EINVAL, come lseek whence) e `ppoll` non
valida tv_nsec ne' satura tv_sec*1000 (overflow = timeout
breve proprio, a differenza di nanosleep che satura).

Review avversaria swarm2 G (superfici IPC socket, memfd/
MAP_SHARED, symlink/proc/dev, glibc loader, Wayland bridge),
finding chiusi con regressioni nelle app nominate: HIGH
dgram AF_UNIX sendto senza write-perm check; connect su file
socket unlinkato e sostituito da file 0777 bypassava chmod
000 (ora identity inode+generation a bind, verificata a
connect/sendto, symlink seguiti); bind su symlink dangling
creava il target (ora lstat EADDRINUSE); target socket non
pinnato durante connect/enqueue bloccanti (close+reuse
aliasing); overflow signed wl_shm_pool.create_buffer.
MEDIUM: leak coda SCM_RIGHTS su sendmsg fallita (desync
fd_queue); titolo Wayland con newline (forging marker
seriali, ora sanitizzato); comm /proc con parentesi/control
(prctl name, ora neutralizzato); copy_file_range da
/dev/zero e /proc (ora solo file regolari); memfd_create
nome non validato; /proc/self = tid invece di tgid.
Residui LOW dichiarati: setsockopt timeout sec*100 puo'
wrappare (timeout breve proprio); signalfd/memfd owner
snapshot pid+proc, riuso solo a wrap pid 2^31 (pid monotoni);
memfd mmap prot non enforced (sempre RW+NX, mai W+X);
pool_size Wayland e' claim del client ma il desktop verifica
need <= shm.size reale prima di mappare; frame callback
sovrascritto senza commit perde un oggetto client (self-DoS,
cap 64).

Limiti risorse veri (resource exhaustion): fd 32/processo
con RLIMIT_NOFILE enforced (EMFILE su open/pipe/dup/F_DUPFD),
pipe globali 32 (ENOMEM), task globali 32 (fork/clone oltre
= ENOMEM/EAGAIN), frame 8192/processo (~32 MiB, RLIMIT_AS
per-mmap/brk/mremap dichiarato), shm 32 oggetti globali /
quota 8/processo / 8 MiB per superficie, file TushiFS max
~4 MiB e NOSPC a disco pieno, transfer syscall a chunk,
log ENOSYS/mmap-fail rate-limited. **Niente quota globale
per-uid su RAM/processi**: un processo uid 1000 puo'
esaurire RAM e slot task a danno della sessione desktop
(DoS intra-sessione dichiarato, non cross-uid: i permessi
restano enforced).

## Limiti residui dichiarati

- Chiave update e Secure Boot sono **TEST** finche' non provisioni
  le tue; hardware reale e Secure Boot reale **NOT TESTED**.
- Niente login/password: uid 1000 e' sessione di default, serviced
  non e' sudo con password (accetta solo il session leader
  spawnato da init: flag kernel, un orfano ripatentato a pid 1
  non basta — review M11).
- Anti-rollback fisico assente: chi puo' scrivere l'ESP puo'
  rimettere un vecchio kernel **firmato**; la versione monotona
  e' enforced dall'updater, non dal bootloader.
- Kill da segnale fatale di un task bloccato dentro una syscall
  (mutex/IPC) e' rinviata al ritorno dalla syscall: ucciderlo
  con lock kernel tenuti wedgerebbe il sistema (review M11).
- Niente **KASLR**, niente stack protector kernel; SMAP/SMEP,
  ASLR user e random crittografico solo con le feature CPU
  dichiarate sopra (weak-jitter altrimenti).
- Verifica Ed25519 non constant-time (solo input pubblici; non
  riusare per firma o segreti).
- TushiFS senza journaling (power-loss NOT TESTED), permessi senza
  ACL, un solo gid per processo.
- Compat Linux/Windows solo app nominate testate (docs/COMPAT-*).
- Non usare su dischi con dati importanti: l'installer cancella il
  target.

Segnalazioni di vulnerabilita': aprire una issue nel repo
(github.com/Tushi01/tushi-os-next) senza dettagli sfruttabili in
pubblico se il problema riguarda la catena boot/update.

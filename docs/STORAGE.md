# Storage e filesystem — M4

## PCI

Enumerazione via config space legacy 0xCF8/0xCFC (niente ECAM
ancora: funziona su q35 senza parsing ACPI MCFG), scan completo
bus/device/function con funzioni extra solo su device
multifunzione, decode BAR puro host-testato, bus mastering DMA.

## VirtIO block

Driver legacy/transitional PCI (1AF4:1001, BAR0 IO), come esposto
da QEMU `-device virtio-blk-pci`. Modern transport (1042) non
supportato e rifiutato. Una virtqueue split a dimensione piena
(QEMU offre 256; cap 1024), una richiesta alla volta, completamento
in polling bounded con device poisoned su timeout, bounce buffer
DMA 4 KiB (chunk max 8 settori) così i buffer chiamante non devono
essere contigui fisicamente. Feature negoziate: solo FLUSH e RO.
Memoria DMA da `pmm_alloc_contiguous`.

Limiti: niente IRQ (polling), throughput basso v1, hardware reale
NOT TESTED. AHCI SATA aggiunto in M9 (polling DMA, registry VFS;
root-from-AHCI NOT TESTED), NVMe pianificato.

## TushiFS v1

Formato completo in `fs/tushifs.h`: blocco 4 KiB, superblock con
CRC32, bitmap blocchi, inode 128 byte con checksum (12 diretti +
1 indiretto, file max ~4 MiB), directory a dirent 64 byte, nomi
max 48, path assoluti. Create/write/read/truncate/unlink/list,
buchi sparse, accounting blocchi liberi, mount che rifiuta
corruzione (magic/checksum/geometria/root) e distingue disco
vergine (intero device zero, verificato con scan completo) da
filesystem corrotto. Al mount un fsck-lite verifica che ogni
blocco referenziato da un inode abbia il bit bitmap a 1 e non sia
referenziato due volte: bitmap azzerata/strappata o blocchi
condivisi crafted rifiutano il mount invece di corrompere dati.

Crash consistency: solo ordine scritture documentato (bitmap prima
dei riferimenti, dati prima dell'inode, dirent dopo l'inode, flush
a fine operazione), SENZA flush/barriere tra i passi: l'ordine è
garantito solo su device write-through o che preservano l'ordine;
su cache writeback un power-loss può persistere i passi in
qualsiasi ordine e la durabilità vale solo per operazioni
completate. Niente journaling in v1: un crash può perdere
l'ultima operazione e leakare blocchi; il fsck-lite al mount
rifiuta i casi inconsistenti rilevabili. Permessi enforced
(owner/group/other, owner_uid+owner_gid nell'inode) con sessione
uid/gid 1000 e root solo servizi dichiarati (ADR-010, audit F1
chiuso). Niente hard
link. Timestamp atime/mtime/ctime veri nel tail reserved
dell'inode (sec+nsec, niente bump versione: immagini vecchie
leggono epoch e guadagnano tempi veri alla prima mutazione;
nsec >= 1e9 con checksum valido = corruzione rifiutata al
mount). Stamp da clock ancorato RTC+PIT del kernel (mkimage:
ora host; installer: RTC ancorato); mount read-only senza
clock, niente scritture atime. relatime su read/list.
Rename (M12): replace in-place del dirent
destinazione (mai unlink prima, NOSPC non perde dst),
non-replace con pre-check spazio; niente journaling, finestre
crash dichiarate in fs/tushifs.h (entrambi i nomi / inode
leaked, mai sorgente persa). Il format non azzera i blocchi dati.

Auto-format: solo su disco interamente zero (scan completo al
mount, costo lineare nella dimensione, max 256 MiB supportati).
Un disco con dati non-TushiFS — incluso superblock zero con dati
dopo — viene rifiutato come corrotto, mai formattato in silenzio.
Primo disco VirtIO trovato vince (deterministico). Disco
read-only: mount RO, mutazioni rifiutate con EROFS. Errori
storage non panicano mai il boot: sistema degradato senza FS.

## VFS

Un mount root, tabella open-file globale con fd per-processo
(3..18), open con CREATE/TRUNC, read/write/seek/stat/listdir via
syscall con validazione puntatori utente. Un mutex serializza
TushiFS. Gli open file sono riferiti per path+inode: se il path
viene cancellato e ricreato, read/write sul vecchio fd falliscono
con EBADF invece di scrivere sul nuovo file (niente ancora
inode-refcount: il file cancellato non resta leggibile). Gli fd
vengono chiusi automaticamente all'uscita del processo. Path
utente max 127 caratteri; listdir ritorna solo entry intere fino
a 8 KiB per chiamata, senza paginazione.

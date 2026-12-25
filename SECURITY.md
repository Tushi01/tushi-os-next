# Security — Tushi OS NEXT

Principi: separazione kernel/user, W^X/NX, validazione di ogni input
non fidato (ELF/PE/filesystem/syscall/rete), permessi su file e
oggetti, niente esecuzione automatica di binari scaricati.

Stato reale (M10, audit in `docs/M11-AUDIT.md`): le difese sopra
esistono e sono testate in QEMU, ma **non c'e' ancora un confine di
privilegio**: tutti i processi girano uid 0 (niente login/account),
quindi le syscall root-only (raw disk installer/updater) sono
raggiungibili da qualunque app. L'update e' autenticato con
HMAC-SHA256 a chiave condivisa (non firma asimmetrica; la chiave
fixture dell'immagine live e' pubblicata), il bootloader non e'
firmato e Secure Boot e' NOT TESTED. Hardware reale NOT TESTED.
Non usare su dischi con dati importanti: l'installer cancella il
target.

Segnalazioni di vulnerabilita': aprire una issue nel repo
(github.com/Tushi01/tushi-os-next) senza dettagli sfruttabili in
pubblico se il problema riguarda la catena boot/update.

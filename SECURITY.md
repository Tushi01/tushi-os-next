# Security — Tushi OS NEXT

Principi: separazione kernel/user, W^X/NX (M2), validazione di ogni
input non fidato (ELF/PE/filesystem/syscall), permessi su file e
oggetti, niente esecuzione automatica di binari scaricati.

Stato M1: il bootloader valida rigorosamente l'ELF del kernel
(magic, classe, macchina, range segmenti/entry) e fallisce in modo
controllato; il kernel valida magic/versione del boot-info. Secure
Boot e firme: NOT TESTED, pianificati (M10). Nessun dato utente viene
toccato: solo immagini virtuali in `build/`.

Segnalazioni di vulnerabilita': progetto privato in sviluppo; aprire
una issue nel repo quando sara' pubblicato.

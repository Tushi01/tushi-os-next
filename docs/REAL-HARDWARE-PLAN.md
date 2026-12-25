# Piano di test su hardware reale — Tushi OS NEXT

Stato: **hardware reale NOT TESTED**. Tutto ciò che è provato oggi è
provato in QEMU (q35 + OVMF) da `make test`. Questo documento è il
piano per il primo boot vero sulle macchine di Tushi (ASUS X541U e
Acer), scritto **prima** del test: criteri pass/fail decisi a priori,
niente "sembrava andare" dopo.

Regola madre, senza eccezioni:

> **MAI installare su disco principale senza backup verificato E
> conferma esplicita di Tushi per quella macchina e quel disco.**
> Il primo giro è **live da USB**, in sola lettura verso i dischi
> interni. L'installer non si lancia "per provare": scrive GPT e
> filesystem e distrugge il contenuto del disco scelto.

## 0. Cosa serve

- Chiavetta USB ≥ 1 GiB che si può cancellare (l'immagine la
  sovrascrive per intero).
- L'immagine GPT prodotta da `make release`
  (`build/release/`, con SHA256SUMS): contiene ESP FAT32 con
  `EFI/BOOT/BOOTX64.EFI`, `kernel.elf` + `kernel.sig` e la root
  TushiFS live. È un'immagine raw GPT, **non** un'ISO ibrida.
- Un telefono per foto/video dello schermo (la seriale COM1 su
  hardware reale quasi certamente non c'è: le foto SONO il log).
- Alimentatore collegato, batteria carica. Niente test a batteria
  scarica: uno spegnimento a metà scrittura confonde i risultati.
- 30–60 minuti per macchina, senza fretta.

## 1. Preparazione della USB (su un altro sistema)

1. Verifica checksum dell'immagine contro `SHA256SUMS` della
   release. Se non combacia, fermarsi: non si testa un'immagine
   corrotta.
2. Scrivi l'immagine raw sulla chiavetta (dd / Rufus in modalità
   DD / balenaEtcher). **Controlla due volte il device**: scrivere
   sul disco sbagliato distrugge quel disco.
3. Rileggi/verifica se lo strumento lo offre. Etichetta la
   chiavetta "TUSHI LIVE — NON INSTALLARE".

Nota onesta: l'immagine live contiene il gate `\SELFTEST` **solo**
nelle build di test; l'immagine di release/installata non deve
contenerlo (M11 F4). Prima del boot reale si verifica il contenuto
dell'ESP montandola in sola lettura: devono esserci BOOTX64.EFI,
kernel.elf, kernel.sig; NON deve esserci SELFTEST (i self-test M9
scrivono su dischi scratch e fanno traffico di rete: su hardware
vero non devono partire da soli).

## 2. Impostazioni firmware (prima accensione)

Ordine consigliato, una variabile alla volta:

1. **Secure Boot OFF** per il primo boot. Il bootloader di
   produzione non è firmato con chiavi Microsoft/produzione
   (Secure Boot è provato solo in OVMF con chiavi TEST snakeoil):
   con Secure Boot on, il firmware rifiuterà BOOTX64.EFI e questo
   è **atteso**, non un bug del kernel.
2. Boot mode **UEFI** (non Legacy/CSM: il bootloader è UEFI-only,
   ADR-001; in CSM la chiavetta non partirà o partirà un altro
   bootloader).
3. Fast Boot OFF se presente (rende il menu di boot raggiungibile
   e l'enumerazione USB completa).
4. Se il firmware chiede di "fidarsi" del file EFI o di aggiungere
   un'opzione di boot manuale: aggiungi `EFI/BOOT/BOOTX64.EFI`
   sulla chiavetta come voce di boot.

Solo **dopo** un boot live riuscito con Secure Boot off si prova
il percorso Secure Boot on (sezione 6).

## 3. Sequenza di boot live e cosa fotografare

Per ogni macchina, in ordine, foto a ogni passo (anche dei
fallimenti: una foto del fallimento vale più di dieci descrizioni):

1. Menu di boot firmware con la chiavetta elencata (nome esatto
   della voce: "UEFI: <nome chiavetta>" o simile).
2. Prima schermata del bootloader/kernel: qualsiasi testo, anche
   solo `[boot] Tushi OS NEXT bootloader starting` o un errore
   `TUSHI-NEXT-ERROR ...` (il marker esatto va trascritto).
3. Schermata identità kernel (gradiente + "TUSHI OS NEXT") se
   raggiunta: annota risoluzione apparente e se il testo è
   tagliato/deformato.
4. Desktop (top bar, dock, Welcome/Explorer) se raggiunto: foto
   intera + foto ravvicinata della top bar (orologio) e della dock.
5. Qualsiasi panic, freeze, reboot spontaneo, schermo nero:
   foto + **tempo trascorso dall'accensione** (cronometro del
   telefono) + ultimo passo riuscito.

Se c'è una seriale vera (dock/adattatore, raro su laptop): log
completo a 115200 8N1 salvato su file, è la prova migliore.
Marker chiave da cercare nel log o a schermo:

- `KERNEL-SIG-OK` — firma detached del kernel verificata.
- `APIC-OK` oppure `APIC-FALLBACK ...` — percorso interrupt scelto
  (fallback PIC+PIT è un esito valido e dichiarato, non un fail,
  ma va registrato: dice che MADT/APIC di quella macchina non è
  stato accettato e perché).
- `SMP-OK cpus=N` oppure `SMP-SKIP ...` — CPU online.
- `HWREPORT-OK` + riga `HWREPORT ...` — inventario hardware.
- `TUSHI-NEXT-BOOT-OK`, `DESKTOP-OK`, `SHELL-UID1000`.
- `SELFTEST-SKIP` — deve esserci sull'immagine di release. Se
  compare `SELFTEST-GATE-OK`, l'immagine è quella di test:
  fermarsi e rifare la chiavetta.

## 4. Checklist funzionale live (solo se il desktop parte)

Segna pass/fail per voce, senza "quasi":

- [ ] Tastiera interna: digitare in Terminale (`echo ciao42`
      risponde), tasti speciali (F2 cambia tema).
- [ ] Touchpad/mouse: cursore si muove, click sulla dock lancia
      un'app, drag di una finestra funziona. (Atteso onesto: il
      touchpad I2C/PS2 di molti laptop potrebbe NON funzionare —
      driver PS/2 + UHCI HID soltanto, xHCI/I2C-HID pianificati.
      Un mouse USB esterno su porta USB2 è il workaround da
      provare e registrare.)
- [ ] Risoluzione: desktop intero visibile, dock non tagliata,
      finestre dentro lo schermo. Annota la risoluzione GOP
      riportata (`FB=WxH` nel log / hwinfo).
- [ ] Orologio top bar: ora plausibile (RTC letto davvero).
- [ ] `hwinfo` dalla shell: CPU vendor/model, core online, RAM,
      device PCI con driver associato. Foto dell'output completo:
      è il materiale per la HCL vera.
- [ ] App: Welcome, Explorer, Terminale, Calcolatrice (7x6=42),
      Task Manager (processi veri), Impostazioni (tema).
- [ ] Stabilità: 10 minuti di uso leggero senza freeze/panic.
- [ ] Spegnimento: pulsante di accensione / chiusura forzata
      registrata come tale (poweroff ACPI pulito è pianificato,
      non promesso: se bisogna tenere premuto il tasto, si scrive
      così com'è).

**Non** provare in live: installer, updater, scritture sui dischi
interni, `admin ...`. Il disco interno non si tocca in questo giro.

## 5. Criteri pass/fail (decisi prima)

**PASS (boot live)** se, su quella macchina: bootloader parte da
USB UEFI, firma kernel OK, kernel raggiunge il desktop, tastiera
o mouse permettono almeno un'interazione reale, 10 minuti senza
panic/freeze, e `hwinfo` è stato raccolto.

**PASS parziale** (registrare quale): kernel parte ma desktop no;
desktop sì ma input no; APIC-FALLBACK invece di APIC-OK;
SMP-SKIP su macchina multicore. Ogni parziale è un finding con
foto/log, non un fallimento da nascondere.

**FAIL** se: la chiavetta non è elencata in UEFI (dopo aver
verificato CSM/Secure Boot), bootloader errore, panic prima del
desktop, reboot loop, schermo nero senza marker. Anche il FAIL è
un risultato: si raccoglie l'evidenza e si torna in QEMU a
riprodurre — non si ritenta a caso cambiando impostazioni.

## 6. Secure Boot: secondo giro, separato

Solo dopo PASS live con Secure Boot off:

1. Secure Boot ON con chiavi di fabbrica: atteso **rifiuto** del
   bootloader non firmato. Foto del messaggio firmware. Questo
   conferma che il firmware applica la policy; non è un bug.
2. Percorso MOK/shim o enrollment di chiavi proprie: **pianificato,
   non implementato** (provisioning chiavi di produzione è una
   decisione di custodia di Tushi, SECURITY.md). Non improvvisare
   enrollment sul laptop principale senza backup delle chiavi
   firmware e piano di ripristino: sbagliare qui può bloccare
   l'avvio di altri sistemi sulla stessa macchina.
3. Criterio: il giro Secure Boot è PASS se il comportamento è
   quello atteso e documentato (rifiuto pulito), finché non
   esiste una firma di produzione.

## 7. Recovery (se qualcosa va storto)

- **Boot loop / schermo nero**: spegnimento forzato (tasto 10 s),
  rimuovi la chiavetta, riaccendi: il sistema interno deve partire
  come prima (il live non scrive sul disco interno; se non parte,
  è un incidente da riportare subito con le foto).
- **Firmware non elenca più il disco interno**: ripristina le
  impostazioni firmware modificate (Secure Boot, Fast Boot, ordine
  di boot) ai valori annotati **prima** del test. Per questo prima
  di iniziare si fotografano le schermate firmware rilevanti.
- **Chiavetta non bootabile**: rifalla dall'immagine verificata;
  non "aggiustare" file a mano sull'ESP tra un tentativo e l'altro
  senza annotarlo: ogni modifica è una variabile nuova.
- **Mai** usare l'installer come recovery. Mai.

## 8. Installazione su disco: fuori da questo piano

L'installazione su disco interno (o su un disco esterno dedicato)
richiede, in quest'ordine:

1. PASS live su quella macchina (sezione 5).
2. Backup verificato del disco target (ripristino provato o
   almeno checksum + copia su supporto separato).
3. Conferma esplicita di Tushi che nomina macchina e disco.
4. Piano di rollback (supporto di reinstallazione del sistema
   precedente pronto prima di iniziare).

Senza tutti e quattro: non si installa. Punto.

## 9. Checklist per macchina

### ASUS X541U
- [ ] Foto impostazioni firmware iniziali (Secure Boot, Fast Boot,
      ordine boot).
- [ ] Secure Boot off, UEFI, Fast Boot off.
- [ ] Boot da USB, foto menu + primi marker.
- [ ] Desktop + input (tastiera/touchpad/mouse USB).
- [ ] `hwinfo` fotografato per intero.
- [ ] 10 minuti stabilità.
- [ ] Ripristino impostazioni firmware; Windows/sistema interno
      riparte come prima (verifica esplicita).

### Acer
- [ ] Stessa checklist, in una sessione separata (non dare per
      scontato che ciò che vale sull'ASUS valga sull'Acer:
      firmware, GOP, touchpad e ACPI possono differire tutti).

## 10. Raccolta HCL

Per ogni macchina si compila una riga HCL in `docs/HARDWARE.md`
**solo dai fatti raccolti** (foto/log/hwinfo), con: modello esatto,
CPU, RAM, risoluzione GOP, percorso interrupt (APIC-OK o
APIC-FALLBACK+motivo), CPU online, input funzionante/non
funzionante, storage visto da hwinfo, esito pass/parziale/fail,
data e immagine usata (versione + SHA256). Nessuna riga HCL senza
evidenza: "dovrebbe funzionare" non è una riga HCL.

Finché questa checklist non è eseguita, la dicitura corretta resta:
**hardware reale NOT TESTED**.

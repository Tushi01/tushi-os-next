# Grafica, input e Tushi Desktop (M7) + app native (M8)

Stato: **IMPLEMENTATO + TESTATO** in QEMU (prove in TESTING.md,
screenshot `docs/m7-desktop.png` e `docs/m8-desktop.png`).
Hardware reale e GPU acceleration: **NOT TESTED / PIANIFICATO**.
USB HID (UHCI), audio AC97 e rete virtio-net sono arrivati in M9 e
testati in QEMU (docs/HARDWARE.md).

## Architettura

Il desktop e' un vero processo ring 3 (`apps/desktop.c`), mai
disegnato dal kernel. Il kernel fornisce solo tre primitive
controllate (`kernel/display.c`, syscall 23-34 in
`common/include/tushi/syscall.h`):

- **Framebuffer claim esclusivo** (`fb_claim`): un solo display
  server puo' mappare il GOP framebuffer (write-combining via PAT);
  il claim si rilascia all'uscita del processo. `fb_owner` dice ai
  client a chi parlare.
- **Input** (`input_read`): coda eventi PS/2 leggibile solo dal
  proprietario del framebuffer.
- **Shared memory** (`shm_create/map/unmap`): oggetti refcountati
  (max 32, max 8 MiB); puo' mappare solo il creatore o il display
  server. I frame si liberano a refcount zero; `munmap` rifiuta
  range che si sovrappongono a mapping shm/FB, cosi' un client non
  puo' liberare frame non suoi.

Driver PS/2 (`drivers/ps2.c`): i8042, IRQ1 tastiera (traduzione
scancode set 1 attiva nel controller, mappa pura host-testata in
`drivers/ps2_keys.h`: shift/caps/F1-F12/frecce/modificatori) e
IRQ12 mouse (pacchetti 3 byte, resync su bit 3, overflow scartati,
posizione clampata al framebuffer). Coda eventi da 256: in overflow
si scarta il piu' vecchio e si conta lo scarto. Init con attese
limitate: device assente = degrado, non hang.

## Compositor / window manager

Protocollo finestre su IPC esistente (payload 56 byte,
`common/include/tushi/gui.h`): HELLO/WELCOME (surface shm per
client), DAMAGE, eventi mouse/tastiera inoltrati al focus,
CLOSE_REQ, BYE, THEME/THEME_SET, RESIZE/SURFACE, FOCUS, LAUNCH.
Il compositor non si blocca mai su un client lento (`ipc_trysend`),
rileva client morti (`proc_list` + `wait_nohang`) e rimuove le
finestre. Double buffering: backbuffer in RAM, dirty-rect present
con conversione al formato wire del framebuffer (BGRX/RGBX).

Window manager: decorazioni arrotondate con ombre morbide,
chiudi/minimizza/massimizza, focus, drag da titlebar, resize da
grip, z-order, snap ai bordi sinistro/destro, Alt+Tab, F2 cambia
tema. App a istanza singola: click sul dock focalizza/ripristina.

Libreria grafica SDK (`sdk/gfx.c`, pura e host-testata): alpha
blending, rounded rect/border con anti-aliasing, gradienti,
linee/cerchi/anelli, ombre, blit con alpha e maschera arrotondata,
dirty-rect, testo con font 5x7 disegnato da noi (minuscole vere,
smoothing bilineare). Icone e wallpaper procedurali, nessun asset
di terzi.

## Tushi Desktop

Wallpaper gradiente firma blu profondo -> teal con orbi traslucidi,
top bar glass (logo, titolo app focalizzata, pulsante tema
sole/luna, orologio da RTC CMOS vero via syscall `time`), dock
flottante glass con icone procedurali, indicatore running, hover
con tooltip e lancio da click, toast di notifica, tema light/dark
reale persistito in `/home/desktop.conf` (uid 1000) e riletto al boot.

Prestazioni misurate (oneste, risoluzione PIT 100 Hz): composite +
present full-screen 1280x800 in QEMU = 5 frame in 5 tick, cioe'
~1 tick (~10 ms) per frame (`GFX-OK ... frame_ticks_x10=10`).
Nessun claim 60 fps: il present normale e' dirty-rect, molto piu'
leggero del full-frame misurato.

## App native (M8)

Tutte ring 3 su SDK+WM, lanciabili dal dock, dati reali:

- **Welcome**: sysinfo vera (RAM, processi, syscall), scorciatoie.
- **Explorer**: naviga TushiFS vero, anteprima file, apri/cartelle.
- **Terminal**: shell in finestra (help/ls/cat/echo/ps/run/clear).
- **Text**: editor su `/home/note.txt`, Ctrl+S salva su TushiFS.
- **Calculator**: aritmetica fixed-point, mouse + tastiera.
- **Task Manager**: `proc_list` dal kernel (pid/nome/stato/CPU).
- **Settings**: tema light/dark persistito, risoluzione/RAM/about
  da `sysinfo`.
- **Demo** (M7): seconda finestra client di prova, resta sul disco
  ma fuori dal dock.

Store/Browser/Media: **PIANIFICATO**, non finti. Un browser vero e'
fuori scope M8.

## Limiti dichiarati

- Input PS/2 + USB HID UHCI (M9, stesso subsystem); solo pulsante
  sinistro guida il WM. xHCI pianificato.
- Rendering software, nessuna GPU acceleration.
- App a istanza singola, una finestra per processo.
- Niente force-kill: la chiusura chiede al client di uscire
  (client morto rilevato e finestra rimossa).
- Orologio da RTC (UTC in QEMU), niente timezone.
- Framebuffer 1280x800 da GOP; cambio risoluzione NOT TESTED.

## Wayland subset (track F)

Il desktop ospita anche un server Wayland minimale
(`compositor/wayland_server.c`, design e limiti dichiarati in
docs/WAYLAND.md): un client Linux musl si connette via AF_UNIX
`wayland-0`, crea surface/xdg_toplevel e un buffer `wl_shm` da
memfd passato con SCM_RIGHTS, e ottiene una finestra vera con le
stesse decorazioni/focus/drag delle app native; input tastiera
(evdev) e pointer gli vengono inoltrati come eventi Wayland.
Provato da `/bin/musl-wayland` nel boot test (pattern screendump +
input iniettato). Niente libwayland/browser: subset dichiarato.

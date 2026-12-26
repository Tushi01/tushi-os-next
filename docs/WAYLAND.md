# Wayland subset (SWARM track F)

Stato: **subset implementato + testato** (M20 parziale, audit
swarm2 G 2026-12-26). Design originale + sezioni "Provato" con
prove reali (host test / boot test) in fondo.
Nessun claim Firefox/browser/libwayland: il client di prova e' un
programma musl scritto da noi che parla il protocollo grezzo.

## Obiettivo e non-obiettivi

Obiettivo: un client Linux (musl) apre una finestra vera nel Tushi
Desktop parlando il **wire protocol Wayland reale** (stessi byte di
un compositor Wayland vero per il subset sotto), disegna in un
buffer `wl_shm`, riceve configure/frame/input.

Non-obiettivi dichiarati: libwayland (non disponibile nella
toolchain musl del repo), xdg-shell completo, subsurface, popup,
clipboard/selection, drag&drop, linux-dmabuf, presentation-time,
fractional scale, tablet/touch, keymap xkb, decorazioni lato client
(il desktop disegna le sue, come per le app native), multi-finestra
per client (il desktop e' una finestra per processo, M7).

## Stato di partenza (audit M13, fee81f5)

- Compositor = processo ring 3 `/bin/desktop` (`apps/desktop.c`),
  protocollo finestre nativo su mailbox IPC 56 byte
  (`common/include/tushi/gui.h`), surface = oggetti shm nativi
  (`SHM_CREATE/MAP_FOR`, creator + display server possono mappare).
- Linux personality: `socket` **ENOSYS**, `MAP_SHARED` **ENOSYS**,
  niente `memfd_create`, niente AF_UNIX, niente fd passing.
- Quindi servono tre pezzi nuovi, tutti dichiarati:
  1. kernel (`kernel/syscall.c`, hotspot segnalato): `memfd_create`
     + `ftruncate` + `mmap(MAP_SHARED)` su memfd sopra gli oggetti
     shm nativi esistenti; trasporto AF_UNIX (poi riconciliato
     sullo stack generico IPC di track D, vedi "Trasporto");
     `sendmsg` con `SCM_RIGHTS` limitato a memfd.
  2. server Wayland puro (`compositor/wayland_server.c`, nuovo):
     macchina a stati del protocollo, host-testabile, nessuna
     dipendenza kernel; il desktop lo ospita e traduce le azioni
     (finestra/present/input) sul suo window manager esistente.
  3. client musl grezzo (`tests/compat/linux/musl/musl_wayland.c`).

## Wire format (Wayland reale, non reinventato)

Ogni messaggio: `u32 object_id`, `u16 opcode`, `u16 size`
(size totale inclusi gli 8 byte di header, multiplo di 4).
Argomenti in ordine di firma, little-endian, allineati a 4 byte:

- `int`/`uint`/`fixed`/`new_id`/`object`: 4 byte. `fixed` = 24.8.
- `string`: `u32 len` (inclusa NUL), byte, padding a 4. len 0 = null.
- `array`: `u32 len`, byte, padding a 4.
- `fd`: **non viaggia nei byte**: su Linux vero e' ancillary data
  `SCM_RIGHTS` sul socket unix. Qui vedi "Trasporto" sotto.

ID client: 1 = `wl_display`, poi allocati dal client
(< 0xff000000). ID server: >= 0xff000000 (usati solo per
`wl_display.delete_id` di oggetti server, se mai).

## Oggetti e subset implementato

Globali annunciati da `wl_registry` (name, interface, version):

| Globale | Versione | Note |
|---------|----------|------|
| `wl_compositor` | 4 | solo `create_surface` (region: errore protocollo dichiarato) |
| `wl_shm` | 1 | formati `ARGB8888`(0), `XRGB8888`(1) via evento `format` |
| `xdg_wm_base` | 2 | `get_xdg_surface`, `pong`; `ping` dal server |
| `wl_seat` | 2 | `capabilities`(pointer+keyboard), `name`; `get_pointer`, `get_keyboard` (touch: errore dichiarato) |

Richieste client -> server (opcode veri):

- `wl_display`: `sync`(0) -> `wl_callback.done`; `get_registry`(1).
- `wl_registry`: `bind`(0) con firma generica
  (name, interface string, version, new_id).
- `wl_compositor`: `create_surface`(0).
- `wl_shm`: `create_pool`(0: new_id, fd, size).
- `wl_shm_pool`: `create_buffer`(0: new_id, offset, w, h, stride,
  format), `destroy`(1), `resize`(2, solo crescita entro la size
  del memfd dichiarato).
- `wl_buffer`: `destroy`(0). Evento `release`(0) dopo present.
- `wl_surface`: `destroy`(0), `attach`(1: buffer, x, y),
  `damage`(2), `frame`(3: new_id callback), `commit`(6).
  `set_opaque_region/input_region/buffer_transform/buffer_scale/
  damage_buffer/offset`: accettati come no-op **dichiarati** solo
  dove l'effetto e' nullo per questo compositor (scale=1,
  transform=0; altri valori = errore protocollo).
- `xdg_wm_base`: `destroy`(0), `get_xdg_surface`(1), `pong`(2).
- `xdg_surface`: `destroy`(0), `get_toplevel`(1),
  `ack_configure`(4). `get_popup/set_window_geometry`: errore
  dichiarato (popup non supportati; geometry ignorata = la finestra
  e' il buffer).
- `xdg_toplevel`: `destroy`(0), `set_parent`(1, null accettato),
  `set_title`(2), `set_app_id`(3), `set_min_size`(7),
  `set_max_size`(8) registrati; `show_window_menu/move/resize/
  set_maximized/unset_maximized/set_fullscreen/unset_fullscreen/
  set_minimized`: no-op dichiarati (il WM nativo gestisce
  drag/resize/bottoni; il client non puo' forzarli).
- `wl_seat`: `get_pointer`(0), `get_keyboard`(1), `release`(3).
- `wl_pointer`: `set_cursor`(0, surface null o ignorata: cursore
  del desktop), `release`(1).
- `wl_keyboard`: `release`(0).
- `wl_callback`: nessuna richiesta (solo evento `done`).

Eventi server -> client (opcode veri):

- `wl_display.error`(0: object, code, message), `delete_id`(1).
- `wl_registry.global`(0), `global_remove`(1, mai emesso: i globali
  sono statici).
- `wl_callback.done`(0: serial/time).
- `wl_shm.format`(0) x2 al bind.
- `wl_buffer.release`(0).
- `wl_surface.enter/leave`: **non emessi** (niente `wl_output`
  globale in questo subset, dichiarato).
- `xdg_wm_base.ping`(0) periodico se il client e' mappato.
- `xdg_surface.configure`(0: serial) — obbligatorio prima del primo
  commit con buffer; il client deve `ack_configure`.
- `xdg_toplevel.configure`(0: w, h, states array),
  `xdg_toplevel.close`(1) dal bottone chiudi del desktop.
- `wl_seat.capabilities`(0), `name`(1).
- `wl_pointer.enter`(0)/`leave`(1)/`motion`(2)/`button`(3, codici
  evdev BTN_LEFT 0x110 ecc.)/`axis`(4, non emesso: niente rotella
  PS/2 in questo subset)/`frame`(5).
- `wl_keyboard.enter`(1, keys array vuota)/`leave`(2)/`key`(3,
  keycode **evdev** tradotto dai codici Tushi; stato 1/0)/
  `modifiers`(4). `keymap`(0) **non emesso**: deviazione dichiarata
  (niente fd server->client nel trasporto sotto; il client del
  subset non deve richiedere xkb).

Semantica commit: attach+damage+frame sono stato pendente;
`commit` applica. Primo commit con xdg_toplevel e buffer: la
finestra appare nel desktop (titolo da `set_title`), frame callback
completata dopo il present, `buffer.release` dopo la copia nel
backbuffer del desktop (il desktop copia, non trattiene il buffer:
release immediata dopo composite, dichiarata). Commit senza buffer
= unmap (finestra rimossa, come Wayland vero). Configure: il server
manda `xdg_toplevel.configure(w,h)` + `xdg_surface.configure(serial)`
alla creazione del toplevel e a ogni resize dal WM; il client ack-a
e committa un buffer della nuova size (il resize nativo crea una
nuova surface shm: qui il client crea un nuovo pool/buffer).

Errori di protocollo (id sconosciuto, opcode sconosciuto, size
invalida, bind di globale inesistente, buffer fuori pool, formato
non supportato): `wl_display.error` + chiusura della connessione
lato server (il desktop rimuove la finestra), mai crash del desktop.

## Trasporto (riconciliato con track D IPC/socket)

Un solo stack socket: quello generico IPC di track D
(`kernel/ipc_sock.c`). Niente socket Wayland speciale.

- Il client fa `socket(AF_UNIX, SOCK_STREAM)` + `connect()` a
  `/run/user/1000/wayland-0` come su Linux vero. `/run` e
  `/run/user` fanno parte dello skeleton FHS M14
  (mkimage/installer/seed kernel a mount, 0755 root); al primo
  connect il kernel crea (come task desktop, logind-style)
  solo `/run/user/1000` (0700, uid/gid desktop) e un
  listener AF_UNIX vero su quel path — bind con file socket VFS,
  listen, accept generici IPC — tenuto dal kernel
  (`ipc_kernel_unix_listen/accept`, endpoint kernel-owned in
  `ipc_sock.h`), perche' il display server e' un'app nativa e non
  puo' fare syscall Linux. Senza desktop (nessun fb_owner):
  `ECONNREFUSED`. Desktop riavviato: listener stale chiuso, file
  socket unlinkato e rebind; un file socket stale da un boot
  precedente viene rimosso allo stesso modo (il path e' riservato
  al display server).
- Un bridge kernel (`kernel/syscall.c`, max 4 connessioni) pompa
  i byte tra l'endpoint server accettato e la mailbox IPC nativa
  del desktop in frammenti da 56 byte (magic, flags, `shm_id`,
  len, 40 byte dati), guidato dalle send del client e dalla recv
  mailbox del desktop. Backpressure vera: mailbox piena = byte
  fermi nel ring del socket (un frammento in stash al massimo),
  send del client blocca/EAGAIN come su socket vero. EOF/reset
  del client = frammento CLOSE, il desktop rimuove la finestra;
  CLOSE dal desktop = endpoint server chiuso, EOF al client.
  `read/write/poll/epoll/shutdown/getsockname/getpeername/
  setsockopt` sul socket sono quelli generici IPC.
- `sendmsg` con `SCM_RIGHTS`: accetta **un** fd, deve essere un
  memfd allocato, solo su una connessione Wayland bridged; il
  kernel lo traduce nell'id dell'oggetto shm nativo e lo accoda
  al bridge (FIFO, profondita' 4 come la fd_queue del server),
  consegnato al desktop nel frammento cosi' puo'
  `shm_map_for(id, client_pid)` con la verifica di proprieta'
  esistente. Dichiarato: fd passing generico NON implementato
  (ancillary altrove = `EINVAL`, come track D), nessun fd viaggia
  server->client (da qui niente keymap).
- `memfd_create(name, flags)`: fd anonimo; `ftruncate(fd, size)`
  alloca l'oggetto shm nativo (max 8 MiB, quota esistente);
  `mmap(MAP_SHARED, fd)` mappa quell'oggetto nel client (stessi
  frame che il desktop mappa: condivisione vera, non copia).
  `MAP_SHARED` su file regolari e' vero da M16 processi
  (page cache/writeback; anon/FIXED ENOSYS dichiarato).
  Resize del memfd dopo la prima allocazione: `EINVAL` dichiarato
  (il client crea un nuovo pool per il resize, come fanno i client
  veri con double buffering).
- `close/fstat/dup` del memfd refcountati; `fork/clone` con
  memfd aperto: `ENOSYS` dichiarato (il socket invece e' IPC
  generico e segue le sue regole di fork/dup); `execve` chiude il
  memfd se CLOEXEC, altrimenti resta valido solo nel processo che
  lo ha creato (owner pid verificato a ogni uso). `execve` con
  CLOEXEC chiude il fd ma lo slot kernel memfd viene riciclato
  solo alla morte del processo (leak limitato a 8 memfd,
  dichiarato); senza CLOEXEC il fd resta valido dopo exec (stesso
  processo). `pread/pwrite` su memfd: EBADF/ESPIPE dichiarati.

## Integrazione desktop (hook minimo, hotspot segnalato)

`apps/desktop.c` non e' ownership di questo track: l'hook e' il
minimo indispensabile e va segnalato in merge. Il desktop:
riconosce i frammenti Wayland nella mailbox, mantiene un
`wl_server_t` per client, crea una `window_t` normale (stesse
decorazioni/dock/focus/drag) la cui surface punta nel pool mappato
(offset/stride del buffer), inoltra input al server invece che come
`GUI_EVENT_*`, traduce chiudi/resize in `xdg_toplevel.close` /
configure, e rimuove la finestra se il client muore (reap esistente)
o chiude la connessione. Una finestra per processo resta la regola:
un secondo toplevel dello stesso client = errore protocollo
dichiarato.

## Prove previste

1. Host test `tests/host/test_wayland.c`: client grezzo in-process
   contro `wayland_server.c` — registry/bind, shm pool/buffer con
   fd finto (id shm), surface/toplevel, configure/ack, commit con
   pattern, frame callback, release, input tastiera/pointer,
   errori di protocollo, messaggi frammentati byte a byte.
2. Boot test: `run /bin/musl-wayland` dalla shell; marker seriali
   client + desktop, screendump con assert sul pattern
   (magenta/ciano) mentre la finestra e' aperta, input PS/2
   iniettato via monitor ricevuto dal client come `wl_keyboard.key`,
   chiusura pulita `WINDOW-CLOSED`.
3. Suite completa `make test` rc=0.

## Provato

- Host: `tests/host/test_wayland.c` 31 check PASS (registry/bind,
  title control-byte sanitised audit G,
  shm pool/buffer, configure/ack, commit-before-ack = errore,
  MAP/PRESENT/UNMAP, frame done, buffer release, input
  keyboard/pointer, ping/pong, resize configure, feed frammentato
  byte a byte, errori bind/oggetto/buffer fuori pool), ASan/UBSan,
  in `make test-host`.
- Boot QEMU (sessione shell interattiva, `tests/boot_test.py`):
  `run /bin/musl-wayland` -> connect, `WAYLAND-CONFIGURE 480x320`,
  finestra vera `WINDOW-OPEN WaylandTest 480x320` nel desktop,
  frame callback + buffer release (`WAYLAND-CLIENT-OK`), screendump
  con pattern scacchiera magenta/ciano asserito (>500 px per
  colore; misurato ~73k px per colore a 1280x800), input PS/2
  iniettato via monitor ricevuto come `wl_keyboard.key` evdev 30
  (`WAYLAND-INPUT-OK key=30`), chiusura pulita
  `WINDOW-CLOSED WaylandTest`, exit client 39. Negativi nel client:
  socket famiglia 99 = EAFNOSUPPORT (AF_INET esiste, track D),
  MAP_SHARED su file regolare readonly riesce e vede i byte
  (M16), writable su fd O_RDONLY = EACCES, memfd+MAP_SHARED
  lettura/scrittura+munmap. Integrazione su main (track D IPC):
  trasporto bridge sopra socket generico come sopra; integrazione
  successiva sopra main M14 (userspace/FHS) e integrazione
  finale sopra main con track C glibc: host 1026 all'union,
  1033 dopo audit G / 17 suite, boot BOOT-TESTS PASS=171
  FAIL=0 SKIP=0 (168+2 Wayland +1 M16 processi; check
  Wayland finestra/input +
  screendump inclusi, marker IPC/BusyBox/musl-userspace/app
  musl presenti nella stessa run).
- Non provato / NOT TESTED: libwayland vero (assente dalla
  toolchain musl), client di terze parti, resize dal WM con client
  che ri-committa (provato solo host-side), hardware reale.

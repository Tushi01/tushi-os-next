# Wayland subset (SWARM track F + WAYLAND2)

Stato: **subset implementato + testato** (M20 parziale, audit
swarm2 G 2026-12-26). Design originale + sezioni "Provato" con
prove reali (host test / boot test) in fondo.
WAYLAND2 aggiunge un client **libwayland vero** (upstream 1.22.0
vendored, statico musl, `tests/compat/linux/wayland-client/`)
oltre al client grezzo originale. Nessun claim GTK/Qt/Firefox:
nessun toolkit e' vendored o testato.

## Obiettivo e non-obiettivi

Obiettivo: un client Linux (musl) apre una finestra vera nel Tushi
Desktop parlando il **wire protocol Wayland reale** (stessi byte di
un compositor Wayland vero per il subset sotto), disegna in un
buffer `wl_shm`, riceve configure/frame/input.

Non-obiettivi dichiarati: xdg-shell completo, popup/positioner,
drag&drop (errore protocollo dichiarato), linux-dmabuf,
presentation-time, fractional scale, tablet/touch, decorazioni
lato client (il desktop disegna le sue, come per le app native),
multi-finestra per client (il desktop e' una finestra per
processo, M7), piu' di una subsurface per client, toolkit
(GTK/Qt/Firefox NOT TESTED).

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
| `xdg_wm_base` | 2 | `get_xdg_surface`(2), `pong`(3); `ping` dal server; `create_positioner`(1): errore dichiarato |
| `wl_seat` | 7 | `capabilities`(pointer+keyboard), `name`(v2+); `get_pointer`, `get_keyboard` con keymap xkb + `repeat_info`(v4+, nominale) (touch: errore dichiarato) |
| `wl_output` | 4 | geometry/mode/scale/name/description/done version-gated; refresh 60000 mHz nominale, non misurato; dimensioni fisiche 0 (sconosciute) |
| `wl_subcompositor` | 1 | una subsurface del toplevel, sync/desync |
| `wl_data_device_manager` | 3 | clipboard selection + trasferimento fd; drag&drop errore dichiarato |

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
- `xdg_wm_base`: `destroy`(0), `create_positioner`(1, errore
  dichiarato), `get_xdg_surface`(2), `pong`(3). (WAYLAND2 ha
  corretto gli opcode 1/2 usati in origine da server+client
  grezzo+host test: solo il client libwayland vero li ha esposti.)
- `xdg_surface`: `destroy`(0), `get_toplevel`(1),
  `ack_configure`(4). `get_popup/set_window_geometry`: errore
  dichiarato (popup non supportati; geometry ignorata = la finestra
  e' il buffer).
- `xdg_toplevel`: `destroy`(0), `set_parent`(1, null accettato),
  `set_title`(2), `set_app_id`(3), `set_max_size`(7),
  `set_min_size`(8) registrati; `set_maximized`(9)/
  `unset_maximized`(10) **onorati** dal WM desktop (configure
  resize con states maximized/activated; restore alla geometria
  precedente); `show_window_menu/move/resize/set_fullscreen/
  unset_fullscreen/set_minimized`: no-op dichiarati.
- `wl_seat`: `get_pointer`(0), `get_keyboard`(1), `release`(3).
- `wl_pointer`: `set_cursor`(0, surface null o ignorata: cursore
  del desktop), `release`(1).
- `wl_keyboard`: `release`(0).
- `wl_output`: `release`(0).
- `wl_subcompositor`: `destroy`(0), `get_subsurface`(1: id,
  surface, parent=toplevel; una sola, seconda = errore).
- `wl_subsurface`: `destroy`(0), `set_position`(1, applicata al
  commit subsurface in desync / al commit parent in sync,
  dichiarato), `place_above/below`(2/3, sibling valido solo
  parent o se stessa; stacking fisso), `set_sync`(4),
  `set_desync`(5).
- `wl_data_device_manager`: `create_data_source`(0),
  `get_data_device`(1: id, seat; uno per client).
- `wl_data_source`: `offer`(0, mime; max 4, extra scartati
  dichiarati; dopo set_selection = errore), `destroy`(1,
  azzera la selection se era la sorgente), `set_actions`(2,
  no-op dichiarato).
- `wl_data_device`: `start_drag`(0, errore dichiarato),
  `set_selection`(1: source|null, serial non verificato
  dichiarato), `release`(2).
- `wl_data_offer`: `accept`(0, no-op), `receive`(1: mime, fd
  pipe; mime sconosciuto o fd assente = errore), `destroy`(2),
  `finish`(3, no-op), `set_actions`(4, no-op).
- `wl_callback`: nessuna richiesta (solo evento `done`).

Eventi server -> client (opcode veri):

- `wl_display.error`(0: object, code, message), `delete_id`(1).
- `wl_registry.global`(0), `global_remove`(1, mai emesso: i globali
  sono statici).
- `wl_callback.done`(0: serial/time).
- `wl_shm.format`(0) x2 al bind.
- `wl_buffer.release`(0).
- `wl_surface.enter`(0)/`leave`(1) con l'output bound, a
  map/unmap (e al bind output se gia' mappata).
- `wl_output.geometry`(0)/`mode`(1)/`scale`(3, v2+)/`name`(4,
  v4)/`description`(5, v4)/`done`(2, v2+) al bind.
- `xdg_wm_base.ping`(0) periodico se il client e' mappato.
- `xdg_surface.configure`(0: serial) — obbligatorio prima del primo
  commit con buffer; il client deve `ack_configure`.
- `xdg_toplevel.configure`(0: w, h, states array),
  `xdg_toplevel.close`(1) dal bottone chiudi del desktop.
- `wl_seat.capabilities`(0), `name`(1, v2+).
- `wl_pointer.enter`(0)/`leave`(1)/`motion`(2)/`button`(3, codici
  evdev BTN_LEFT 0x110 ecc.)/`axis`(4, non emesso: niente rotella
  PS/2 in questo subset)/`frame`(5, solo pointer v5+).
- `wl_keyboard.keymap`(0, formato xkb_v1, fd shm con keymap
  minima US onesta: keycode evdev+8, lettere/cifre/spazio/enter/
  esc/backspace/tab/shift/ctrl/alt/caps/F1-F10/frecce/home/delete;
  validata compilandola con xkbcomp host, xkbcommon in guest
  NOT TESTED)/`enter`(1, keys array vuota, seguito da
  `modifiers`)/`leave`(2)/`key`(3, keycode **evdev** tradotto
  dai codici Tushi; stato 1/0)/`modifiers`(4, maschera
  Shift=1 Lock=2 Control=4 Mod1=8 coerente con la keymap)/
  `repeat_info`(5, v4+, rate/delay nominali).
- `wl_data_device.data_offer`(0, id allocato dal server
  >= 0xff000000)/`selection`(5, offer|null);
  `wl_data_offer.offer`(0, mime) per ogni mime;
  `wl_data_source.send`(1, mime, fd pipe)/`cancelled`(2).
  Selection broadcast a tutti i client connessi (niente focus
  gating, dichiarato); il relay cross-client e' coordinato dal
  desktop (callback host), il trasferimento e' fd pipe vero:
  chi riceve passa il write end, la sorgente ci scrive.

Semantica commit subsurface: desync = applicata e presentata al
suo commit; sync (default protocollo) = applicata al commit del
parent (un secondo commit sync sostituisce lo stash: buffer
rilasciato e callback completata, dichiarato). Il desktop
composita la subsurface sopra il contenuto a (sub_x, sub_y),
clippata al backbuffer e non alla finestra (dichiarato); input
sulla subsurface non distinto dal parent (dichiarato).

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
- `sendmsg` con `SCM_RIGHTS` client->server: accetta fino a
  **4** fd per cmsg (libwayland li raggruppa),
  solo su una connessione Wayland bridged: un memfd allocato
  (tradotto nell'id shm nativo, flag frammento `FD_SHM`) o un
  pipe end (clipboard `receive`, flag `FD_PIPE`, reference
  pinnata dal sendmsg e tenuta attraverso il bridge; rilasciata
  su drop connessione o se il desktop segnala owner sparito con
  `FD_PIPE|CLOSE`). FIFO profondita' 4 come la fd_queue del
  server. Dichiarato: fd passing generico altrove NON
  implementato (ancillary fuori dal bridge = `EINVAL`).
- fd server->client (WAYLAND2): frammento desktop con
  `FD_SHM` (keymap: oggetto shm del desktop; il kernel prende
  una reference `sys_shm_ref`, installa uno slot memfd
  "granted" per il client, `mmap` via `sys_shm_map_granted`
  kernel-interno non dispatchato come syscall) o `FD_PIPE`
  (clipboard `send`: lo stesso pipe end pinnato). L'ancillary
  e' accodato **prima** che i byte del frammento entrino nel
  ring del socket, cosi' l'ordine fd di libwayland regge; la
  consegna avviene nel `recvmsg` del client (path bounce,
  iov totale <= 8192, che copre il buffer di lettura 4096 di
  libwayland; recvmsg piu' grandi lasciano gli fd in coda per
  il successivo, dichiarato), `MSG_CMSG_CLOEXEC` consumato nel
  dispatch. Rollback completo se il ring e' pieno (il desktop
  ritenta bounded).
- `memfd_create(name, flags)`: fd anonimo; `ftruncate(fd, size)`
  alloca l'oggetto shm nativo (max 8 MiB, quota esistente);
  `mmap(MAP_SHARED, fd)` mappa quell'oggetto nel client (stessi
  frame che il desktop mappa: condivisione vera, non copia).
  `MAP_SHARED` su file regolari e' vero da M16 processi
  (page cache/writeback; MAP_SHARED anon e MAP_SHARED|FIXED
  ENOSYS dichiarati, MAP_FIXED privato implementato).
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
configure (states maximized/resizing/activated), e rimuove la
finestra se il client muore (reap esistente) o chiude la
connessione. WAYLAND2: mappa e composita la subsurface, onora
set/unset_maximized via `toggle_maximize`, crea lo shm keymap
per tastiera (unmap dopo il grant kernel), relaya la clipboard
selection tra client, riporta la dimensione framebuffer come
`wl_output`. Una finestra per processo resta la regola: un
secondo toplevel dello stesso client = errore protocollo
dichiarato. Hotspot segnalati WAYLAND2: `kernel/syscall.c`,
`kernel/display.c/.h`, `apps/desktop.c`, `Makefile`,
`tests/boot_test.py`, `tools/verify_musl.py`.

## Prove previste

1. Host test `tests/host/test_wayland.c`: client grezzo in-process
   contro `wayland_server.c` — registry/bind, shm pool/buffer con
   fd finto (id shm), surface/toplevel, configure/ack, commit con
   pattern, frame callback, release, input tastiera/pointer,
   output/subsurface sync+desync/clipboard self+remote/keymap/
   maximize/version gating, errori di protocollo, messaggi
   frammentati byte a byte.
2. Boot test: `run /bin/musl-wayland` (grezzo) e
   `run /bin/musl-wayland-real` (libwayland vero) dalla shell;
   marker seriali client + desktop, screendump con assert sul
   pattern (magenta/ciano, piu' giallo subsurface per il client
   vero a finestra massimizzata), input PS/2 iniettato via
   monitor ricevuto come `wl_keyboard.key`, chiusura pulita
   `WINDOW-CLOSED`.
3. Suite completa `make test` rc=0.

## Provato

- Host: `tests/host/test_wayland.c` 52 check PASS dopo
  integrazione WAYLAND2 su candidato tools 30692cc (31 su
  main M17 incl. title control-byte sanitised audit G, +21
  WAYLAND2; registry/bind,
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
- WAYLAND2 host sul track (base vecchia 294669c):
  `tests/host/test_wayland.c` 51 check PASS
  (30 originali + output geometry/mode/name/done, surface enter,
  subsurface desync present + sync applicata al commit parent,
  clipboard self send + remote receive routing + cancelled,
  keymap event/token, maximize action + configure states,
  no pointer frame/repeat_info a versioni basse), ASan/UBSan.
  Pre-boot: il client libwayland musl statico e' stato eseguito
  su Linux host contro `wayland_server.c` ospitato da un harness
  socket unix con fd passing vero: globals 7, keymap mmap
  verificata, pattern parent/subsurface letti dal memfd,
  clipboard round-trip, maximize 480x320->900x600->restore,
  input key 30, exit 41. La keymap compila con xkbcomp host.
- WAYLAND2 boot QEMU (shell session, `run /bin/musl-wayland-real`):
  marker `LIBWAYLAND-GLOBALS n=7`, `LIBWAYLAND-CLIENT-OK 480x320
  output=1280x800 name=Tushi-1 keymap=ok`,
  `LIBWAYLAND-CLIPBOARD-OK tushi-clip-42`,
  `LIBWAYLAND-RESIZE-OK 1264x620` (maximize), screendump
  1280x800 magenta=376197 cyan=376382 yellow(subsurface)=14476,
  `LIBWAYLAND-INPUT-OK key=30` (PS/2 iniettato),
  `LIBWAYLAND-RESTORE-OK 480x320`, `LIBWAYLAND-DONE`, exit 41,
  `WINDOW-CLOSED LibWaylandTest`; check boot
  "wayland2 libwayland client" + screendump assert in
  `tests/boot_test.py`. Il primo boot ha esposto che libwayland
  raggruppa piu' fd in un solo cmsg SCM_RIGHTS (due create_pool
  in un flush): il kernel ora accetta fino a 4 fd per sendmsg.
  Suite completa sul track in quell'ambiente: host tutto
  verde (WAYLAND-HOST 51/0); boot PASS=142 FAIL=30 SKIP=0
  con FAIL di timeout non Wayland sotto contesa CPU
  multi-agente; entrambi i check wayland2 PASS.
- Integrazione WAYLAND2 su candidato tools 30692cc
  (2026-12-26, rebase union): host completo 1058 PASS / 0
  FAIL su 17 suite (1037+21, WAYLAND-HOST 52/0), build
  completa rc=0, boot QEMU mirato sessione shell harness:
  marker LIBWAYLAND-GLOBALS n=7, CLIENT-OK 480x320
  output=1280x800 name=Tushi-1 keymap=ok, CLIPBOARD-OK
  tushi-clip-42, RESIZE-OK 1264x620, INPUT-OK key=30,
  RESTORE-OK 480x320, DONE, WINDOW-CLOSED LibWaylandTest,
  screendump 1280x800 magenta=376197 cyan=376382
  yellow=14476. Baseline boot dichiarata 184/0/0
  (182+2 check wayland2); totale boot completo da
  confermare in CI/ambiente quieto, qui provata la sessione
  shell mirata, non l'intera suite boot.
- Re-integrazione WAYLAND2 su main 24cfd08 (glibc2+CPython,
  2026-12-26, rebase union): baseline union host 1061
  (1040+21), boot 187/0/0 (185+2). Prove locali: host
  1061/0 17 suite, build rc=0, boot mirato M6
  (COMPAT-PYTHON-OK/COMPAT-TOOLS-OK/GLIBC-DLOPEN-OK/
  GLIBC-SYSCALL-OK) + shell wayland-real (globals n=7,
  keymap=ok, clipboard tushi-clip-42, resize 1264x620,
  input key=30, restore 480x320, LIBWAYLAND-DONE,
  screendump magenta=376192 cyan=376375 yellow=14476).
  Suite boot completa 187 NOT TESTED in locale, gate CI.
- Non provato / NOT TESTED: toolkit GTK/Qt/Firefox e client di
  terze parti, xkbcommon in guest, popup/positioner, drag&drop,
  touch/tablet, axis/rotella, piu' subsurface, clipboard
  cross-client in boot (provata host-side nel relay + self
  round-trip in boot), hardware reale.

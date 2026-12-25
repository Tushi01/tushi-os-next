# SDK nativa Tushi OS NEXT (M11 fase 6)

Come scrivere un'app nativa: console o grafica nel compositor.
Esempi veri nel repo: `apps/hello.c` (console), `apps/welcome.c`
e `apps/calculator.c` (GUI), `apps/sh.c` (shell).

## Pezzi

| File | Cosa |
|------|------|
| `sdk/include/tushi.h` | API pubblica: syscall wrapper, stringhe, `printf` minimale, `malloc/free`, file, spawn/wait, mmap |
| `sdk/crt0.S` | `_start`: argc/argv/envp/auxv, nota ELF `.note.tushi` (riconoscimento nativo), chiama `main` |
| `sdk/libtushi.c` | implementazione freestanding, nessuna libc host |
| `sdk/user.ld` | layout 0x400000, segmenti W^X, `PT_NOTE` |
| `sdk/include/gfx.h` + `sdk/gfx.c` | disegno su surface ARGB: fill/rect/rounded/circle/line, testo bitmap scalato, blend |
| `sdk/include/gui_client.h` + `sdk/gui_client.c` | client compositor: finestra, eventi, resize, tema |

## Build app console

```sh
clang -target x86_64-unknown-elf -ffreestanding -fno-builtin \
  -fno-stack-protector -fno-pic -mno-red-zone -mno-mmx -mno-sse \
  -mno-sse2 -Wall -Wextra -Werror -Icommon/include -Isdk/include \
  -c sdk/crt0.S -o crt0.o
clang <stessi flag> -c sdk/libtushi.c -o libtushi.o
clang <stessi flag> -c apps/hello.c -o hello.o
ld.lld -T sdk/user.ld crt0.o hello.o libtushi.o -o hello
```

Nel Makefile le app native sono gia' regole (`apps/` -> disco
`/bin/<nome>` via mkimage); per una nuova app aggiungi sorgente +
regola sul modello di `hello`.

```c
#include "tushi.h"
int main(int argc, char **argv) {
    printf("ciao %s\n", argc > 1 ? argv[1] : "tushi");
    return 42; /* exit code visto da wait/shell */
}
```

Contratto: fd 0/1/2 console seriale, file da 3; syscall ritornano
`>=0` o `-TUSHI_E*` (`common/include/tushi/syscall.h`);
`tushi_errstr()` per il nome. `printf`: `%s %d %i %u %x %X %c %p %%`
con `l/ll/z`, niente float/larghezza. `malloc`: arene mmap
first-fit con coalescing, mai restituite al kernel, non
thread-safe (app native single-thread, dichiarato).

## Build app grafica

Linka anche `sdk/gfx.c` e `sdk/gui_client.c`. Modello minimo
(dagli esempi reali in `apps/`):

```c
#include "tushi.h"
#include "gui_client.h"

int main(void) {
    gui_window_t win;
    if (gui_open(&win, "MiaApp", 420, 300) != 0)
        return 1; /* nessun display server */
    gui_palette_t pal = gui_palette(win.theme_dark);
    gfx_fill(&win.surface, pal.bg);
    gfx_draw_text(&win.surface, 24, 24, "Ciao", pal.text, 2);
    gui_present(&win); /* DAMAGE al compositor */
    for (;;) {
        gui_event_t ev;
        if (!gui_poll_event(&win, &ev, 10))
            continue;
        if (ev.type == GUI_EV_CLOSE)
            gui_close_exit(&win, 0); /* GUI_BYE + exit */
        if (ev.type == GUI_EV_RESIZE) {
            gui_resize(&win, ev.a, ev.b);
            /* ridisegna sulla nuova surface, poi gui_present */
        }
        if (ev.type == GUI_EV_THEME) {
            pal = gui_palette(ev.a);
            /* ridisegna */
        }
        /* GUI_EV_KEY (code/down/mods), GUI_EV_MOUSE (x/y/buttons/
         * kind 0 move 1 down 2 up, coordinate contenuto),
         * GUI_EV_FOCUS */
    }
}
```

Protocollo (`common/include/tushi/gui.h`): il compositor e' un
processo ring-3 (`/bin/desktop`) che possiede il framebuffer; il
client crea una surface shm, manda `GUI_HELLO` (titolo/dimensioni),
riceve `GUI_WELCOME`, disegna nella surface e manda `GUI_DAMAGE`.
Decorazioni/dock/topbar li disegna il compositor. Se il desktop
muore e risorge, `gui_poll_event` ri-registra la surface e
consegna un evento focus: ridisegna.

Limiti dichiarati: **una finestra per processo**, niente
trasparenza per-finestra oltre l'alpha dei pixel, input solo alla
finestra focalizzata, niente clipboard/drag&drop.

## Performance dichiarata

Frame full-screen compositor misurato in QEMU/TCG (non hardware
reale): 1280x800 ~1 tick (10 ms) composite+present
(`GFX-OK frame_ticks_x10=8..10` al boot); 1024x768 e 1920x1080
misurati in TESTING.md con varianza TCG alta. Nessun claim 60 fps
su hardware reale: **NOT TESTED**.

## Reliability desktop (fase 4/6, riverificata)

Un client che crasha in finestra viene reapato dal desktop
(`WINDOW-DEAD`) e il desktop resta vivo e interattivo (prova
permanente `/bin/crashclient` + F2 tema nel boot test). Un'uscita
pulita (`GUI_BYE`) e' `WINDOW-CLOSED`: il desktop drena la mailbox
anche prima del reap-check, cosi' un BYE arrivato durante la fase
input non diventa un falso DEAD (fix fase 6, provato da
`win-gui.exe`).

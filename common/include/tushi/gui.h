/* Tushi Desktop window protocol (M7).
 *
 * The compositor/window manager is an ordinary ring-3 process (the
 * display server, /bin/desktop) that exclusively claims the
 * framebuffer. GUI clients are separate ring-3 processes. They talk
 * over the M3 IPC mailbox (56-byte payloads); window content lives in
 * a shared-memory surface the client creates and the compositor maps
 * read/write (kernel restricts SHM_MAP to the creator and to the
 * framebuffer owner). The client draws into its surface with the SDK
 * graphics library and sends DAMAGE; the compositor composites
 * wallpaper, windows (with decorations it draws itself), dock, top
 * bar and cursor into a backbuffer and presents to the framebuffer.
 * Input events from the kernel PS/2 driver go only to the display
 * server, which hit-tests and forwards them to the focused client.
 */
#ifndef TUSHI_GUI_H
#define TUSHI_GUI_H

#include <stdint.h>
#include "tushi/syscall.h"

#define TUSHI_GUI_MSG_MAX 56

enum tushi_gui_msg_type {
    GUI_HELLO = 1,     /* client->wm: a=shm_id b=w c=h text=title */
    GUI_WELCOME = 2,   /* wm->client: a=window_id b=theme_dark */
    GUI_DAMAGE = 3,    /* client->wm: a=x b=y c=w d=h (0,0,0,0=full) */
    GUI_EVENT_KEY = 4, /* wm->client: a=code b=down c=mods */
    GUI_EVENT_MOUSE = 5, /* wm->client: a=x b=y c=buttons d=kind
                            kind: 0 move 1 down 2 up; x/y are
                            window-content coordinates */
    GUI_CLOSE_REQ = 6, /* wm->client: please exit */
    GUI_BYE = 7,       /* client->wm: exiting now */
    GUI_THEME = 8,     /* wm->client: a=theme_dark */
    GUI_THEME_SET = 9, /* client->wm: a=theme_dark (Settings) */
    GUI_RESIZE = 10,   /* wm->client: a=new_w b=new_h */
    GUI_SURFACE = 11,  /* client->wm: a=shm_id b=w c=h (after resize) */
    GUI_FOCUS = 12,    /* wm->client: a=focused 1/0 */
    GUI_LAUNCH = 13    /* client->wm: text=app path to launch */
};

typedef struct {
    uint32_t type;
    int32_t a, b, c, d;
    char text[36];
} tushi_gui_msg_t;

_Static_assert(sizeof(tushi_gui_msg_t) == TUSHI_GUI_MSG_MAX,
               "gui msg must fit one IPC payload");

#endif /* TUSHI_GUI_H */

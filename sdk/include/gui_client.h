/* Tushi Desktop client library (M7): one window per process.
 * Connects to the display server (framebuffer owner), creates a
 * shared-memory surface, exchanges events over IPC. See
 * common/include/tushi/gui.h for the wire protocol. */
#ifndef TUSHI_SDK_GUI_CLIENT_H
#define TUSHI_SDK_GUI_CLIENT_H

#include <stdint.h>
#include "tushi.h"
#include "tushi/gui.h"
#include "gfx.h"

typedef struct {
    int64_t desktop_pid;
    int32_t window_id;
    int32_t w, h;
    int theme_dark;
    int focused;
    gfx_surface_t surface; /* draw here, then gui_present() */
    int64_t shm_id;
    char title[36];
} gui_window_t;

enum gui_event_type {
    GUI_EV_NONE = 0,
    GUI_EV_KEY,       /* code, down, mods */
    GUI_EV_MOUSE,     /* x, y (content coords), buttons, kind */
    GUI_EV_CLOSE,     /* window manager asks to exit */
    GUI_EV_THEME,     /* theme_dark updated */
    GUI_EV_RESIZE,    /* a=new w, b=new h: call gui_resize() */
    GUI_EV_FOCUS      /* a=focused */
};
typedef struct {
    int type;
    int32_t code, down, mods;
    int32_t x, y, buttons, kind; /* kind 0 move 1 down 2 up */
    int32_t a, b;
} gui_event_t;

/* Open a window. 0 on success, negative TUSHI_E* on failure
 * (e.g. no desktop running). */
int gui_open(gui_window_t *win, const char *title, int32_t w, int32_t h);
/* Tell the compositor the surface changed (full damage). */
void gui_present(gui_window_t *win);
/* Poll one event; timeout_ticks 0 = non-blocking.
 * Returns 1 when *ev was filled. */
int gui_poll_event(gui_window_t *win, gui_event_t *ev,
                   uint64_t timeout_ticks);
/* Adopt a new size after GUI_EV_RESIZE: new surface, redraw after. */
int gui_resize(gui_window_t *win, int32_t w, int32_t h);
/* Ask the desktop to launch an app / set the theme (Settings). */
void gui_launch(gui_window_t *win, const char *path);
void gui_set_theme(gui_window_t *win, int dark);
/* Say goodbye and exit the process. */
_Noreturn void gui_close_exit(gui_window_t *win, int code);

/* ---- theme palette shared by all native apps ---- */
typedef struct {
    uint32_t bg, panel, panel2, text, muted, accent, accent_text;
    uint32_t border, danger, ok;
} gui_palette_t;
gui_palette_t gui_palette(int dark);

/* Number formatting helpers for app UIs. */
char *gui_u64(char *buf, uint64_t v);
char *gui_i64(char *buf, int64_t v);

/* Simple widgets drawn into a surface. */
void gui_button(gfx_surface_t *s, gfx_rect_t r, const char *label,
                const gui_palette_t *pal, int highlighted);
void gui_toggle(gfx_surface_t *s, int32_t x, int32_t y, int on,
                const gui_palette_t *pal);

#endif /* TUSHI_SDK_GUI_CLIENT_H */

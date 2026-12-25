/* CrashTest — deliberately crashing GUI client (M11 fase 6).
 * Opens a real window through the desktop, announces itself, then
 * dereferences a null pointer. The desktop must reap the dead
 * window and keep running; the boot test drives this from the
 * shell (`run /bin/crashclient`) and then proves the desktop is
 * still alive. Not in the dock: it exists to die. */
#include "tushi.h"
#include "gui_client.h"

static gui_window_t win;

int main(void)
{
    if (gui_open(&win, "CrashTest", 320, 200) < 0) {
        printf("CRASHCLIENT-FAIL no desktop\n");
        return 1;
    }
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_fill_rect(&win.surface, 0, 0, win.surface.w, win.surface.h,
                  p.panel);
    gfx_draw_text(&win.surface, 24, 40, "Sto per crashare...",
                  p.text, 2);
    gui_present(&win);
    printf("APP-CRASHCLIENT-OK\n");
    sleep_ticks(50); /* let the window really be composited */
    volatile uint32_t *nullp = (volatile uint32_t *)0;
    *nullp = 0xDEAD; /* ring-3 fault: kernel terminates only us */
    printf("CRASHCLIENT-SURVIVED\n"); /* must never print */
    return 0;
}

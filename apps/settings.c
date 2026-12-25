/* Tushi Settings (M8): theme light/dark (persisted by the
 * desktop in /home/desktop.conf), display info, about this system
 * with real kernel data. */
#include "tushi.h"
#include "gui_client.h"

static gui_window_t win;
static gfx_rect_t btn_dark, btn_light;

static void row(gui_palette_t *p, int32_t y, const char *label,
                const char *value)
{
    gfx_surface_t *s = &win.surface;
    gfx_draw_text(s, 28, y, label, p->muted, 2);
    int32_t tw = gfx_text_width(value, 2);
    gfx_draw_text(s, s->w - 28 - tw, y, value, p->text, 2);
}

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_fill(s, p.bg);
    gfx_draw_text(s, 24, 18, "Impostazioni", p.text, 3);
    /* Appearance card */
    gfx_rounded_rect(s, 16, 62, s->w - 32, 110, 14, p.panel);
    gfx_draw_text(s, 28, 76, "Aspetto", p.text, 2);
    btn_dark = (gfx_rect_t){28, 108, 150, 44};
    btn_light = (gfx_rect_t){190, 108, 150, 44};
    gui_button(s, btn_dark, "Scuro", &p, win.theme_dark);
    gui_button(s, btn_light, "Chiaro", &p, !win.theme_dark);
    /* Display + system card */
    tushi_sysinfo_t info;
    sysinfo(&info);
    gfx_rounded_rect(s, 16, 188, s->w - 32, 196, 14, p.panel);
    gfx_draw_text(s, 28, 202, "Sistema", p.text, 2);
    char val[64], num[32];
    int n, i;
    /* resolution */
    gui_u64(num, info.fb_width);
    n = 0;
    i = 0;
    while (num[i]) val[n++] = num[i++];
    val[n++] = 'x';
    gui_u64(num, info.fb_height);
    i = 0;
    while (num[i]) val[n++] = num[i++];
    val[n] = '\0';
    row(&p, 238, "Risoluzione", val);
    gui_u64(num, info.ram_mib);
    n = 0;
    i = 0;
    while (num[i]) val[n++] = num[i++];
    const char *mib = " MiB";
    i = 0;
    while (mib[i]) val[n++] = mib[i++];
    val[n] = '\0';
    row(&p, 268, "Memoria", val);
    gui_u64(val, info.task_count);
    row(&p, 298, "Processi attivi", val);
    gui_u64(val, info.total_syscalls);
    row(&p, 328, "Syscall totali", val);
    row(&p, 358, "Versione", "Tushi OS NEXT (M8)");
    gui_present(&win);
}

int main(void)
{
    if (gui_open(&win, "Settings", 540, 430) < 0)
        return 1;
    draw();
    printf("APP-SETTINGS-OK theme=%s\n",
           win.theme_dark ? "dark" : "light");
    for (;;) {
        gui_event_t ev;
        if (!gui_poll_event(&win, &ev, 50))
            continue;
        if (ev.type == GUI_EV_CLOSE)
            gui_close_exit(&win, 0);
        if (ev.type == GUI_EV_THEME || ev.type == GUI_EV_FOCUS)
            draw();
        if (ev.type == GUI_EV_RESIZE) {
            gui_resize(&win, ev.a, ev.b);
            draw();
        }
        if (ev.type == GUI_EV_MOUSE && ev.kind == 1) {
            if (gfx_rect_contains(btn_dark, ev.x, ev.y) &&
                !win.theme_dark) {
                gui_set_theme(&win, 1);
                printf("SETTINGS-THEME dark\n");
            } else if (gfx_rect_contains(btn_light, ev.x, ev.y) &&
                       win.theme_dark) {
                gui_set_theme(&win, 0);
                printf("SETTINGS-THEME light\n");
            }
        }
    }
}

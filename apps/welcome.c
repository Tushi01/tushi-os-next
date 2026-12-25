/* Welcome — first Tushi Desktop client (M7/M8).
 * Shows live system info and launches native apps via the desktop. */
#include "tushi.h"
#include "gui_client.h"

static gui_window_t win;
static gfx_rect_t btn_explorer, btn_terminal, btn_settings;

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_gradient_diag(s, p.panel, p.bg);
    /* Logo */
    gfx_circle(s, 64, 64, 34, p.accent);
    gfx_fill_rect(s, 46, 48, 36, 8, p.accent_text);
    gfx_fill_rect(s, 60, 48, 8, 36, p.accent_text);
    gfx_draw_text(s, 116, 36, "Tushi OS NEXT", p.text, 3);
    gfx_draw_text(s, 118, 66, "Il tuo sistema, da zero.", p.muted, 2);

    tushi_sysinfo_t si;
    memset(&si, 0, sizeof(si));
    sysinfo(&si);
    tushi_time_t tm;
    memset(&tm, 0, sizeof(tm));
    time_now(&tm);
    char line[96];
    int32_t y = 128;
    gfx_rounded_rect(s, 28, y - 12, s->w - 56, 118, 14,
                     (p.panel2 & 0x00FFFFFFu) | 0xCC000000u);
    /* Manual formatting: SDK printf has no width specifiers. */
    struct { const char *k; uint64_t v; const char *unit; } rows[] = {
        {"RAM", si.ram_mib, " MiB"},
        {"RAM libera", si.free_mib, " MiB"},
        {"Processi attivi", si.task_count, ""},
        {"Syscall totali", si.total_syscalls, ""},
    };
    for (int i = 0; i < 4; i++) {
        gfx_draw_text(s, 48, y, rows[i].k, p.muted, 2);
        /* value right-aligned-ish */
        char num[32];
        int n = 0;
        uint64_t v = rows[i].v;
        char tmp[24];
        int tn = 0;
        if (!v) tmp[tn++] = '0';
        while (v) { tmp[tn++] = (char)('0' + v % 10); v /= 10; }
        while (tn) num[n++] = tmp[--tn];
        const char *u = rows[i].unit;
        while (*u) num[n++] = *u++;
        num[n] = '\0';
        int32_t tw = gfx_text_width(num, 2);
        gfx_draw_text(s, s->w - 48 - tw, y, num, p.text, 2);
        y += 26;
    }
    (void)line;
    int32_t by = s->h - 64;
    int32_t bw = (s->w - 56 - 24) / 3;
    btn_explorer = (gfx_rect_t){28, by, bw, 40};
    btn_terminal = (gfx_rect_t){28 + bw + 12, by, bw, 40};
    btn_settings = (gfx_rect_t){28 + 2 * (bw + 12), by, bw, 40};
    gui_button(s, btn_explorer, "Explorer", &p, 1);
    gui_button(s, btn_terminal, "Terminale", &p, 0);
    gui_button(s, btn_settings, "Impostazioni", &p, 0);
    gui_present(&win);
}

int main(void)
{
    if (gui_open(&win, "Welcome", 560, 380) < 0) {
        printf("WELCOME-FAIL no desktop\n");
        return 1;
    }
    draw();
    printf("APP-WELCOME-OK\n");
    uint64_t last = (uint64_t)ticks();
    for (;;) {
        gui_event_t ev;
        if (gui_poll_event(&win, &ev, 20)) {
            if (ev.type == GUI_EV_CLOSE)
                gui_close_exit(&win, 0);
            if (ev.type == GUI_EV_THEME || ev.type == GUI_EV_FOCUS)
                draw();
            if (ev.type == GUI_EV_RESIZE) {
                gui_resize(&win, ev.a, ev.b);
                draw();
            }
            if (ev.type == GUI_EV_MOUSE && ev.kind == 1) {
                if (gfx_rect_contains(btn_explorer, ev.x, ev.y))
                    gui_launch(&win, "/bin/explorer");
                else if (gfx_rect_contains(btn_terminal, ev.x, ev.y))
                    gui_launch(&win, "/bin/terminal");
                else if (gfx_rect_contains(btn_settings, ev.x, ev.y))
                    gui_launch(&win, "/bin/settings");
            }
        }
        if ((uint64_t)ticks() - last >= 100) {
            last = (uint64_t)ticks();
            draw(); /* refresh live counters once a second */
        }
    }
}

/* Tushi Task Manager (M8): real process list from the kernel
 * (proc_list syscall): pid, name, state, CPU ticks, syscalls.
 * Refreshes every second. */
#include "tushi.h"
#include "gui_client.h"

static gui_window_t win;
static tushi_proc_info_t g_procs[32];
static int g_count;

static const char *state_name(uint32_t st)
{
    switch (st) {
    case 1: return "pronto";
    case 2: return "in esecuzione";
    case 3: return "in attesa";
    case 4: return "bloccato";
    case 5: return "terminato";
    case 6: return "chiusura";
    default: return "?";
    }
}

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_fill(s, p.bg);
    tushi_sysinfo_t info;
    sysinfo(&info);
    char line[128];
    char num[32];
    int n = 0;
    const char *pre = "Processi attivi: ";
    while (pre[n]) { line[n] = pre[n]; n++; }
    gui_u64(num, (uint64_t)g_count);
    int i = 0;
    while (num[i]) line[n++] = num[i++];
    const char *mid = "   RAM libera: ";
    i = 0;
    while (mid[i]) line[n++] = mid[i++];
    gui_u64(num, info.free_mib);
    i = 0;
    while (num[i]) line[n++] = num[i++];
    const char *suf = " MiB";
    i = 0;
    while (suf[i]) line[n++] = suf[i++];
    line[n] = '\0';
    gfx_draw_text(s, 16, 14, line, p.text, 2);
    /* Header */
    int32_t y = 48;
    gfx_rounded_rect(s, 12, y - 6, s->w - 24, 30, 8, p.panel2);
    gfx_draw_text(s, 22, y, "PID", p.muted, 2);
    gfx_draw_text(s, 90, y, "Nome", p.muted, 2);
    gfx_draw_text(s, 300, y, "Stato", p.muted, 2);
    gfx_draw_text(s, 440, y, "CPU", p.muted, 2);
    y += 38;
    for (int k = 0; k < g_count && y < s->h - 30; k++) {
        tushi_proc_info_t *pr = &g_procs[k];
        if (k % 2 == 0)
            gfx_rounded_rect(s, 12, y - 5, s->w - 24, 32, 8, p.panel);
        gui_u64(num, (uint64_t)pr->pid);
        gfx_draw_text(s, 22, y, num, p.text, 2);
        gfx_draw_text_fit(s, 90, y, pr->name, p.text, 2, 200);
        gfx_draw_text_fit(s, 300, y, state_name(pr->state), p.muted,
                          2, 130);
        gui_u64(num, pr->cpu_ticks);
        gfx_draw_text(s, 440, y, num, p.muted, 2);
        y += 36;
    }
    gui_present(&win);
}

static void refresh(int announce)
{
    int64_t cnt = proc_list(g_procs, 32);
    g_count = cnt > 0 ? (int)cnt : 0;
    if (announce) {
        printf("TASKMGR-LIST count=%d", g_count);
        for (int i = 0; i < g_count; i++)
            printf(" %s", g_procs[i].name);
        printf("\n");
    }
    draw();
}

int main(void)
{
    if (gui_open(&win, "Task Manager", 580, 410) < 0)
        return 1;
    refresh(1);
    printf("APP-TASKMGR-OK\n");
    uint64_t last = ticks();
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
        }
        uint64_t now = ticks();
        if (now - last >= 100) {
            last = now;
            refresh(0);
        }
    }
}

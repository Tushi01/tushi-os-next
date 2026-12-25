/* Tushi Explorer (M8): navigates the real TushiFS.
 * Click a folder to enter it, a file to preview it, "Su" to go up,
 * "Apri" opens text files in Tushi Text via the desktop. */
#include "tushi.h"
#include "gui_client.h"

#define MAX_ENTRIES 48
typedef struct {
    char name[48];
    int is_dir;
    uint64_t size;
} entry_t;

static gui_window_t win;
static char g_path[128] = "/home";
static entry_t g_entries[MAX_ENTRIES];
static int g_count;
static int g_selected = -1;
static char g_preview[512];
static gfx_rect_t btn_up, btn_open, btn_home;

static void load_dir(void)
{
    g_count = 0;
    g_selected = -1;
    g_preview[0] = '\0';
    static char buf[4096];
    int64_t n = listdir(g_path, buf, sizeof(buf) - 1);
    if (n < 0) {
        printf("EXPLORER-LIST-FAIL %s rc=%d\n", g_path, (int)n);
        return;
    }
    buf[n] = '\0';
    int64_t pos = 0;
    while (pos < n && g_count < MAX_ENTRIES) {
        int64_t start = pos;
        while (pos < n && buf[pos] != '\n')
            pos++;
        int64_t len = pos - start;
        pos++; /* skip newline */
        if (len <= 0)
            continue;
        entry_t *e = &g_entries[g_count];
        e->is_dir = 0;
        if (buf[start + len - 1] == '/') {
            e->is_dir = 1;
            len--;
        }
        if (len > 47)
            len = 47;
        memcpy(e->name, buf + start, (size_t)len);
        e->name[len] = '\0';
        /* stat for size */
        char full[192];
        int fn = 0;
        const char *p = g_path;
        while (*p && fn < 180) full[fn++] = *p++;
        if (fn == 0 || full[fn - 1] != '/')
            full[fn++] = '/';
        const char *nm = e->name;
        while (*nm && fn < 190) full[fn++] = *nm++;
        full[fn] = '\0';
        tushi_stat_t st;
        e->size = stat(full, &st) >= 0 ? st.size : 0;
        g_count++;
    }
    /* Folders first, then alphabetical (simple bubble sort). */
    for (int i = 0; i < g_count; i++)
        for (int j = i + 1; j < g_count; j++) {
            int swap = 0;
            if (g_entries[j].is_dir && !g_entries[i].is_dir)
                swap = 1;
            else if (g_entries[j].is_dir == g_entries[i].is_dir &&
                     strcmp(g_entries[j].name, g_entries[i].name) < 0)
                swap = 1;
            if (swap) {
                entry_t tmp = g_entries[i];
                g_entries[i] = g_entries[j];
                g_entries[j] = tmp;
            }
        }
    printf("EXPLORER-LIST %s entries=%d\n", g_path, g_count);
}

static void join_path(char *out, const char *name)
{
    int n = 0;
    const char *p = g_path;
    while (*p && n < 180) out[n++] = *p++;
    if (n == 0 || out[n - 1] != '/')
        out[n++] = '/';
    while (*name && n < 190) out[n++] = *name++;
    out[n] = '\0';
}

static void open_selected(void)
{
    if (g_selected < 0)
        return;
    entry_t *e = &g_entries[g_selected];
    char full[192];
    join_path(full, e->name);
    if (e->is_dir) {
        int n = 0;
        while (full[n] && n < 127) {
            g_path[n] = full[n];
            n++;
        }
        g_path[n] = '\0';
        load_dir();
        return;
    }
    int64_t fd = open(full, TUSHI_OPEN_READ_ONLY);
    if (fd < 0) {
        memcpy(g_preview, "(impossibile aprire)", 21);
        return;
    }
    int64_t n = read(fd, g_preview, sizeof(g_preview) - 1);
    close(fd);
    if (n < 0)
        n = 0;
    g_preview[n] = '\0';
    printf("EXPLORER-OPEN %s bytes=%d\n", full, (int)n);
}

static void go_up(void)
{
    int len = (int)strlen(g_path);
    if (len <= 1)
        return;
    while (len > 1 && g_path[len - 1] == '/')
        len--;
    while (len > 1 && g_path[len - 1] != '/')
        len--;
    if (len > 1)
        len--; /* drop trailing slash */
    g_path[len] = '\0';
    if (g_path[0] == '\0')
        memcpy(g_path, "/", 2);
    load_dir();
}

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_fill(s, p.bg);
    /* Toolbar */
    gfx_fill_rect(s, 0, 0, s->w, 52, p.panel);
    btn_up = (gfx_rect_t){12, 8, 64, 36};
    btn_home = (gfx_rect_t){84, 8, 76, 36};
    gui_button(s, btn_up, "Su", &p, 0);
    gui_button(s, btn_home, "Home", &p, 0);
    gfx_rounded_rect(s, 172, 8, s->w - 172 - 108, 36, 10, p.panel2);
    gfx_draw_text_fit(s, 184, 8 + (36 - gfx_text_height(2)) / 2,
                      g_path, p.text, 2, s->w - 172 - 132);
    btn_open = (gfx_rect_t){s->w - 96, 8, 84, 36};
    gui_button(s, btn_open, "Apri", &p, g_selected >= 0);
    /* File list */
    int32_t list_w = s->w * 55 / 100;
    int32_t y = 64;
    for (int i = 0; i < g_count && y < s->h - 40; i++) {
        entry_t *e = &g_entries[i];
        if (i == g_selected)
            gfx_rounded_rect(s, 10, y - 4, list_w - 20, 34, 8,
                             (p.accent & 0x00FFFFFFu) | 0x55000000u);
        /* icon */
        if (e->is_dir) {
            gfx_rounded_rect(s, 18, y + 2, 26, 18, 4,
                             GFX_RGB(0xFF, 0xC9, 0x4D));
            gfx_rounded_rect(s, 18, y - 2, 14, 8, 3,
                             GFX_RGB(0xFF, 0xD9, 0x7A));
        } else {
            gfx_rounded_rect(s, 21, y - 2, 20, 26, 3,
                             win.theme_dark ? GFX_RGB(0xE8, 0xEE, 0xF4)
                                            : GFX_RGB(0xFF, 0xFF, 0xFF));
            gfx_fill_rect(s, 25, y + 5, 12, 2, p.muted);
            gfx_fill_rect(s, 25, y + 10, 12, 2, p.muted);
            gfx_fill_rect(s, 25, y + 15, 8, 2, p.muted);
        }
        gfx_draw_text_fit(s, 54, y + 2, e->name, p.text, 2,
                          list_w - 150);
        if (!e->is_dir) {
            char num[32];
            gui_u64(num, e->size);
            int32_t tw = gfx_text_width(num, 2);
            gfx_draw_text(s, list_w - 24 - tw, y + 2, num, p.muted, 2);
        }
        y += 38;
    }
    if (g_count == 0)
        gfx_draw_text(s, 24, 80, "Cartella vuota", p.muted, 2);
    /* Preview pane */
    int32_t px = list_w + 8;
    gfx_fill_rect(s, list_w, 52, 1, s->h - 52, p.border);
    gfx_rounded_rect(s, px, 64, s->w - px - 14, s->h - 80, 12,
                     p.panel);
    if (g_selected >= 0 && !g_entries[g_selected].is_dir) {
        gfx_draw_text_fit(s, px + 14, 76, g_entries[g_selected].name,
                          p.text, 2, s->w - px - 42);
        /* preview text, line by line, sanitised */
        int32_t ly = 108;
        const char *t = g_preview;
        while (*t && ly < s->h - 40) {
            char line[64];
            int n = 0;
            while (*t && *t != '\n' && n < 40) {
                char c = *t++;
                line[n++] = (c >= 32 && c < 127) ? c : '.';
            }
            if (*t == '\n')
                t++;
            line[n] = '\0';
            gfx_draw_text_fit(s, px + 14, ly, line, p.muted, 2,
                              s->w - px - 42);
            ly += 22;
        }
        if (!g_preview[0])
            gfx_draw_text(s, px + 14, 108, "(vuoto o binario)",
                          p.muted, 2);
    } else {
        gfx_draw_text(s, px + 14, 76, "Anteprima", p.muted, 2);
        gfx_draw_text(s, px + 14, 104, "Seleziona un file.", p.muted, 2);
    }
    gui_present(&win);
}

int main(void)
{
    if (gui_open(&win, "Explorer", 600, 430) < 0)
        return 1;
    load_dir();
    draw();
    printf("APP-EXPLORER-OK\n");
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
            if (gfx_rect_contains(btn_up, ev.x, ev.y)) {
                go_up();
                draw();
            } else if (gfx_rect_contains(btn_home, ev.x, ev.y)) {
                memcpy(g_path, "/home", 6);
                load_dir();
                draw();
            } else if (gfx_rect_contains(btn_open, ev.x, ev.y)) {
                open_selected();
                draw();
            } else if (ev.y >= 60 && ev.x < win.w * 55 / 100) {
                int visible = (win.h - 100) / 38;
                int idx = (ev.y - 60) / 38;
                if (idx >= visible)
                    idx = -1;
                if (idx >= 0 && idx < g_count) {
                    int was = g_selected;
                    g_selected = idx;
                    if (was == idx)
                        open_selected(); /* second click opens */
                    else if (!g_entries[idx].is_dir)
                        open_selected(); /* preview immediately */
                    draw();
                }
            }
        }
        if (ev.type == GUI_EV_KEY && ev.down) {
            if (ev.code == TUSHI_KEY_DOWN &&
                g_selected + 1 < g_count) {
                g_selected++;
                if (!g_entries[g_selected].is_dir)
                    open_selected();
                draw();
            } else if (ev.code == TUSHI_KEY_UP && g_selected > 0) {
                g_selected--;
                if (!g_entries[g_selected].is_dir)
                    open_selected();
                draw();
            } else if (ev.code == TUSHI_KEY_ENTER) {
                open_selected();
                draw();
            } else if (ev.code == TUSHI_KEY_BACKSPACE) {
                go_up();
                draw();
            }
        }
    }
}

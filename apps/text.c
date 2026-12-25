/* Tushi Text (M8): minimal editor over a real TushiFS file.
 * Type to edit, arrows move, Ctrl+S (or Salva) writes the file. */
#include "tushi.h"
#include "gui_client.h"

#define TEXT_MAX 8192
static gui_window_t win;
static char g_buf[TEXT_MAX];
static int g_len;
static int g_cursor;
static int g_dirty;
static int g_readonly; /* file too large: never truncate on save */
static const char *g_path = "/home/note.txt";
static gfx_rect_t btn_save;

static uint32_t checksum(void)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < g_len; i++) {
        h ^= (uint8_t)g_buf[i];
        h *= 16777619u;
    }
    return h;
}

static void load_file(void)
{
    g_len = 0;
    g_cursor = 0;
    g_readonly = 0;
    tushi_stat_t st;
    if (stat(g_path, &st) >= 0 && st.size >= TEXT_MAX)
        g_readonly = 1;
    int64_t fd = open(g_path, TUSHI_OPEN_READ_ONLY);
    if (fd >= 0) {
        int64_t n = read(fd, g_buf, TEXT_MAX - 1);
        close(fd);
        if (n > 0)
            g_len = (int)n;
    }
    g_buf[g_len] = '\0';
    g_cursor = g_len;
    g_dirty = 0;
    printf("TEXT-LOADED %s bytes=%d cksum=%u\n", g_path, g_len,
           checksum());
}

static void save_file(void)
{
    if (g_readonly) {
        printf("TEXT-SAVE-REFUSED readonly-large\n");
        return;
    }
    int64_t fd = open(g_path, TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC |
                                  TUSHI_OPEN_WRITE_ONLY);
    if (fd < 0) {
        printf("TEXT-SAVE-FAIL rc=%d\n", (int)fd);
        return;
    }
    int64_t wrote = write(fd, g_buf, (uint64_t)g_len);
    close(fd);
    if (wrote == g_len) {
        g_dirty = 0;
        printf("TEXT-SAVED %s bytes=%d cksum=%u\n", g_path, g_len,
               checksum());
    } else {
        printf("TEXT-SAVE-FAIL wrote=%d\n", (int)wrote);
    }
}

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_fill(s, p.bg);
    gfx_fill_rect(s, 0, 0, s->w, 52, p.panel);
    gfx_draw_text_fit(s, 16, 8 + (36 - gfx_text_height(2)) / 2,
                      g_path, p.text, 2, s->w - 220);
    if (g_dirty)
        gfx_circle(s, s->w - 196, 26, 5, GFX_RGB(0xFF, 0xC9, 0x4D));
    btn_save = (gfx_rect_t){s->w - 172, 8, 76, 36};
    gui_button(s, btn_save, "Salva", &p, g_dirty);
    gfx_rect_t btn_new = {s->w - 88, 8, 76, 36};
    gui_button(s, btn_new, "Nuovo", &p, 0);
    /* Editor area */
    gfx_rounded_rect(s, 12, 64, s->w - 24, s->h - 92, 12, p.panel);
    int32_t lh = 22;
    int32_t max_chars = (s->w - 56) / 12;
    if (max_chars < 10)
        max_chars = 10;
    int32_t visible = (s->h - 116) / lh;
    /* Build visual lines and find cursor line/col. */
    int line_no = 0, col = 0;
    int cursor_line = 0, cursor_col = 0;
    for (int i = 0; i <= g_len; i++) {
        if (i == g_cursor) {
            cursor_line = line_no;
            cursor_col = col;
        }
        if (i == g_len)
            break;
        if (g_buf[i] == '\n' || col + 1 >= max_chars) {
            line_no++;
            col = 0;
            if (g_buf[i] == '\n')
                continue;
        }
        col++;
    }
    int first_line = cursor_line >= visible ? cursor_line - visible + 1
                                            : 0;
    /* Render lines from first_line. */
    int cur_line = 0, cur_col = 0;
    int32_t y = 78;
    char line[128];
    int ln = 0;
    for (int i = 0; i <= g_len; i++) {
        int at_end = i == g_len;
        char c = at_end ? '\0' : g_buf[i];
        if (at_end || c == '\n' || cur_col >= max_chars) {
            if (cur_line >= first_line &&
                cur_line < first_line + visible) {
                line[ln] = '\0';
                gfx_draw_text(s, 28, y, line, p.text, 2);
                if (cur_line == cursor_line)
                    gfx_fill_rect(s, 28 + cursor_col * 12, y, 2, 16,
                                  p.accent);
                y += lh;
            }
            cur_line++;
            cur_col = 0;
            ln = 0;
            if (at_end)
                break;
            if (c == '\n')
                continue;
        }
        if (ln < 120)
            line[ln++] = (c >= 32 && c < 127) ? c : '.';
        cur_col++;
    }
    /* Status bar */
    char status[96];
    const char *pre = g_readonly
        ? "Sola lettura (file grande)"
        : g_dirty ? "Modificato - Ctrl+S per salvare" : "Salvato";
    int n = 0;
    while (pre[n]) { status[n] = pre[n]; n++; }
    status[n] = '\0';
    gfx_draw_text(s, 16, s->h - 24, status, p.muted, 2);
    char num[32];
    gui_u64(num, (uint64_t)g_len);
    int32_t tw = gfx_text_width(num, 2);
    gfx_draw_text(s, s->w - 16 - tw, s->h - 24, num, p.muted, 2);
    gui_present(&win);
}

static void insert_char(char c)
{
    if (g_len >= TEXT_MAX - 1)
        return;
    for (int i = g_len; i > g_cursor; i--)
        g_buf[i] = g_buf[i - 1];
    g_buf[g_cursor++] = c;
    g_len++;
    g_buf[g_len] = '\0';
    g_dirty = 1;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (gui_open(&win, "Text", 560, 420) < 0)
        return 1;
    load_file();
    draw();
    printf("APP-TEXT-OK\n");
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
            if (gfx_rect_contains(btn_save, ev.x, ev.y)) {
                save_file();
                draw();
            } else if (ev.x > win.w - 88 && ev.y < 52) {
                g_len = 0;
                g_cursor = 0;
                g_buf[0] = '\0';
                g_dirty = 1;
                draw();
            }
        }
        if (ev.type == GUI_EV_KEY && ev.down) {
            if ((ev.mods & TUSHI_MOD_CTRL) &&
                (ev.code == 's' || ev.code == 'S')) {
                save_file();
            } else if (ev.code == TUSHI_KEY_ENTER) {
                insert_char('\n');
            } else if (ev.code == TUSHI_KEY_BACKSPACE) {
                if (g_cursor > 0) {
                    for (int i = g_cursor - 1; i < g_len; i++)
                        g_buf[i] = g_buf[i + 1];
                    g_cursor--;
                    g_len--;
                    g_dirty = 1;
                }
            } else if (ev.code == TUSHI_KEY_DELETE) {
                if (g_cursor < g_len) {
                    for (int i = g_cursor; i < g_len; i++)
                        g_buf[i] = g_buf[i + 1];
                    g_len--;
                    g_dirty = 1;
                }
            } else if (ev.code == TUSHI_KEY_LEFT) {
                if (g_cursor > 0) g_cursor--;
            } else if (ev.code == TUSHI_KEY_RIGHT) {
                if (g_cursor < g_len) g_cursor++;
            } else if (ev.code == TUSHI_KEY_HOME) {
                while (g_cursor > 0 && g_buf[g_cursor - 1] != '\n')
                    g_cursor--;
            } else if (ev.code == TUSHI_KEY_END) {
                while (g_cursor < g_len && g_buf[g_cursor] != '\n')
                    g_cursor++;
            } else if (ev.code >= 32 && ev.code < 127 &&
                       !(ev.mods & TUSHI_MOD_CTRL)) {
                insert_char((char)ev.code);
            }
            draw();
        }
    }
}

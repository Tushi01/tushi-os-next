/* Tushi Terminal (M8): the native shell in a window.
 * Real commands against TushiFS/processes: help, ls, cat, echo,
 * ps, run, clear, exit. Keyboard input arrives from the desktop. */
#include "tushi.h"
#include "gui_client.h"

#define LINES 64
#define COLS 88
static gui_window_t win;
static char g_lines[LINES][COLS];
static int g_nlines;
static char g_input[128];
static int g_input_len;
static int64_t g_child_pid; /* run: waited without blocking UI */

static void add_line(const char *text)
{
    if (g_nlines == LINES) {
        for (int i = 1; i < LINES; i++)
            memcpy(g_lines[i - 1], g_lines[i], COLS);
        g_nlines--;
    }
    int n = 0;
    while (text[n] && n < COLS - 1) {
        char c = text[n];
        g_lines[g_nlines][n] = (c >= 32 && c < 127) ? c : '.';
        n++;
    }
    g_lines[g_nlines][n] = '\0';
    g_nlines++;
}
static void add_text(const char *text)
{
    /* Split on newlines, wrap long lines crudely. */
    char line[COLS];
    int n = 0;
    for (const char *p = text;; p++) {
        if (*p == '\n' || *p == '\0' || n == COLS - 1) {
            line[n] = '\0';
            add_line(line);
            n = 0;
            if (*p == '\0')
                break;
            if (*p == '\n')
                continue;
        }
        if (*p)
            line[n++] = *p;
    }
}

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    uint32_t bg = win.theme_dark ? GFX_RGB(0x0B, 0x16, 0x26)
                                 : GFX_RGB(0xF4, 0xF7, 0xFB);
    gfx_fill(s, bg);
    int32_t lh = 20;
    int32_t visible = (s->h - 44) / lh;
    int start = g_nlines > visible ? g_nlines - visible : 0;
    int32_t y = 12;
    for (int i = start; i < g_nlines; i++) {
        gfx_draw_text_fit(s, 14, y, g_lines[i],
                          win.theme_dark ? GFX_RGB(0xC9, 0xF2, 0xE4)
                                         : p.text,
                          2, s->w - 28);
        y += lh;
    }
    /* Prompt + input + cursor */
    char prompt[160];
    const char *pre = "tushi> ";
    int n = 0;
    while (pre[n]) { prompt[n] = pre[n]; n++; }
    for (int i = 0; i < g_input_len && n < 150; i++)
        prompt[n++] = g_input[i];
    prompt[n] = '\0';
    gfx_draw_text_fit(s, 14, s->h - 32, prompt, p.accent, 2,
                      s->w - 60);
    int32_t cx = 14 + gfx_text_width(prompt, 2) + 4;
    if (cx < s->w - 16)
        gfx_fill_rect(s, cx, s->h - 32, 9, 15, p.accent);
    gui_present(&win);
}

static int starts_with(const char *s, const char *prefix)
{
    while (*prefix) {
        if (*s++ != *prefix++)
            return 0;
    }
    return 1;
}

static void run_command(char *cmd)
{
    char echo_line[160];
    const char *pre = "tushi> ";
    int n = 0;
    while (pre[n]) { echo_line[n] = pre[n]; n++; }
    int i = 0;
    while (cmd[i] && n < 150) echo_line[n++] = cmd[i++];
    echo_line[n] = '\0';
    add_line(echo_line);
    printf("TERM-CMD %s\n", cmd);

    if (cmd[0] == '\0')
        return;
    if (strcmp(cmd, "help") == 0) {
        add_text("Comandi: help, ls [path], cat <file>, echo <testo>,\n"
                 "ps, run <path>, clear, exit");
    } else if (strcmp(cmd, "clear") == 0) {
        g_nlines = 0;
    } else if (strcmp(cmd, "exit") == 0) {
        gui_close_exit(&win, 0);
    } else if (starts_with(cmd, "echo ")) {
        add_line(cmd + 5);
        printf("TERM-ECHO %s\n", cmd + 5);
    } else if (strcmp(cmd, "ls") == 0 || starts_with(cmd, "ls ")) {
        const char *path = cmd[2] ? cmd + 3 : "/";
        static char buf[2048];
        int64_t got = listdir(path, buf, sizeof(buf) - 1);
        if (got < 0) {
            add_line("ls: percorso non valido");
        } else {
            buf[got] = '\0';
            add_text(buf);
        }
    } else if (starts_with(cmd, "cat ")) {
        int64_t fd = open(cmd + 4, TUSHI_OPEN_READ_ONLY);
        if (fd < 0) {
            add_line("cat: file non trovato");
        } else {
            static char buf[2048];
            int64_t got = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            if (got < 0)
                got = 0;
            buf[got] = '\0';
            add_text(buf);
        }
    } else if (strcmp(cmd, "ps") == 0) {
        tushi_proc_info_t procs[32];
        int64_t cnt = proc_list(procs, 32);
        for (int64_t k = 0; k < cnt; k++) {
            char line[96];
            char num[24];
            int pos = 0;
            gui_u64(num, (uint64_t)procs[k].pid);
            while (num[pos]) { line[pos] = num[pos]; pos++; }
            line[pos++] = ' ';
            const char *nm = procs[k].name;
            while (*nm && pos < 90) line[pos++] = *nm++;
            line[pos] = '\0';
            add_line(line);
        }
    } else if (starts_with(cmd, "run ")) {
        char *argv[2];
        argv[0] = cmd + 4;
        argv[1] = NULL;
        int64_t pid = spawn(cmd + 4, argv);
        if (pid < 0) {
            add_line("run: avvio non riuscito");
        } else {
            g_child_pid = pid; /* reaped in the event loop */
            add_line("[in esecuzione...]");
        }
    } else {
        add_line("Comando sconosciuto. Prova: help");
    }
}

int main(void)
{
    if (gui_open(&win, "Terminal", 540, 370) < 0)
        return 1;
    add_line("Tushi Terminal - shell nativa");
    add_line("Scrivi 'help' per i comandi.");
    draw();
    printf("APP-TERMINAL-OK\n");
    for (;;) {
        if (g_child_pid > 0) {
            int32_t st = 0;
            if (wait_nohang(g_child_pid, &st) != 0) {
                g_child_pid = 0;
                char line[64];
                const char *p2 = "[exit ";
                int pos = 0;
                while (p2[pos]) { line[pos] = p2[pos]; pos++; }
                char num[24];
                gui_i64(num, st);
                int q = 0;
                while (num[q]) line[pos++] = num[q++];
                line[pos++] = ']';
                line[pos] = '\0';
                add_line(line);
                draw();
            }
        }
        gui_event_t ev;
        if (!gui_poll_event(&win, &ev, 20))
            continue;
        if (ev.type == GUI_EV_CLOSE)
            gui_close_exit(&win, 0);
        if (ev.type == GUI_EV_THEME || ev.type == GUI_EV_FOCUS)
            draw();
        if (ev.type == GUI_EV_RESIZE) {
            gui_resize(&win, ev.a, ev.b);
            draw();
        }
        if (ev.type == GUI_EV_KEY && ev.down) {
            if (ev.code == TUSHI_KEY_ENTER) {
                g_input[g_input_len] = '\0';
                char cmd[128];
                memcpy(cmd, g_input, sizeof(cmd));
                g_input_len = 0;
                g_input[0] = '\0';
                run_command(cmd);
                draw();
            } else if (ev.code == TUSHI_KEY_BACKSPACE) {
                if (g_input_len > 0)
                    g_input[--g_input_len] = '\0';
                draw();
            } else if (ev.code >= 32 && ev.code < 127 &&
                       g_input_len < 120) {
                g_input[g_input_len++] = (char)ev.code;
                g_input[g_input_len] = '\0';
                draw();
            }
        }
    }
}

/* Tushi Calculator (M8): fixed-point arithmetic (3 decimals),
 * mouse buttons + keyboard. Prints CALC-RESULT on equals. */
#include "tushi.h"
#include "gui_client.h"

static gui_window_t win;
static int64_t g_acc;      /* milli-units */
static int64_t g_cur;      /* milli-units being typed */
static int g_typing;
static int g_frac_digits;  /* -1 = integer part */
static char g_op;          /* pending operator or 0 */
static char g_expr[64];

static void fmt_milli(char *out, int64_t v)
{
    int neg = v < 0;
    uint64_t a = neg ? (uint64_t)(-v) : (uint64_t)v;
    char num[32];
    gui_u64(num, a / 1000);
    int n = 0;
    if (neg)
        out[n++] = '-';
    int i = 0;
    while (num[i])
        out[n++] = num[i++];
    uint64_t frac = a % 1000;
    if (frac) {
        out[n++] = '.';
        char f[4];
        f[0] = (char)('0' + frac / 100);
        f[1] = (char)('0' + (frac / 10) % 10);
        f[2] = (char)('0' + frac % 10);
        f[3] = '\0';
        int fl = 3;
        while (fl > 0 && f[fl - 1] == '0')
            fl--;
        for (int k = 0; k < fl; k++)
            out[n++] = f[k];
    }
    out[n] = '\0';
}

static int64_t apply_op(int64_t a, char op, int64_t b, int *err)
{
    *err = 0;
    /* Overflow guards: operands are milli-units; refuse results
     * that would overflow int64 instead of invoking UB. */
    const int64_t LIM = 4000000000000000LL; /* 4e15 milli */
    switch (op) {
    case '+':
        if ((b > 0 && a > LIM - b) || (b < 0 && a < -LIM - b)) {
            *err = 1;
            return 0;
        }
        return a + b;
    case '-':
        if ((b < 0 && a > LIM + b) || (b > 0 && a < -LIM + b)) {
            *err = 1;
            return 0;
        }
        return a - b;
    case 'x': {
        int64_t aa = a < 0 ? -a : a;
        int64_t bb = b < 0 ? -b : b;
        if (aa != 0 && bb > (LIM * 1000) / aa) {
            *err = 1;
            return 0;
        }
        return a * b / 1000;
    }
    case '/':
        if (b == 0 || a > LIM / 1000 || a < -LIM / 1000) {
            *err = 1;
            return 0;
        }
        return a * 1000 / b;
    case '%':
        if (b == 0) {
            *err = 1;
            return 0;
        }
        return a % b;
    default: return b;
    }
}

static void set_expr(void)
{
    if (!g_op) {
        g_expr[0] = '\0';
        return;
    }
    char num[32];
    fmt_milli(num, g_acc);
    int n = 0;
    while (num[n]) { g_expr[n] = num[n]; n++; }
    g_expr[n++] = ' ';
    g_expr[n++] = g_op;
    g_expr[n] = '\0';
}

static void press_digit(int d)
{
    if (!g_typing) {
        g_cur = 0;
        g_typing = 1;
        g_frac_digits = -1;
    }
    if (g_frac_digits < 0) {
        if (g_cur < 100000000000LL)
            g_cur = g_cur * 10 + d * 1000;
    } else if (g_frac_digits < 3) {
        static const int place[3] = {100, 10, 1};
        g_cur += d * place[g_frac_digits];
        g_frac_digits++;
    }
}
static void press_dot(void)
{
    if (!g_typing) {
        g_cur = 0;
        g_typing = 1;
    }
    if (g_frac_digits < 0)
        g_frac_digits = 0;
}
static void press_op(char op)
{
    int err = 0;
    if (g_op && g_typing)
        g_acc = apply_op(g_acc, g_op, g_cur, &err);
    else if (g_typing)
        g_acc = g_cur;
    if (err) {
        printf("CALC-ERROR div0\n");
        g_acc = 0;
    }
    g_op = op;
    g_typing = 0;
    g_cur = g_acc;
    set_expr();
}
static void press_equals(void)
{
    int err = 0;
    int64_t result = g_op ? apply_op(g_acc, g_op, g_cur, &err)
                          : g_cur;
    if (err) {
        printf("CALC-ERROR div0\n");
        result = 0;
    }
    g_acc = result;
    g_cur = result;
    g_op = 0;
    g_typing = 0;
    g_expr[0] = '\0';
    char num[40];
    fmt_milli(num, result);
    printf("CALC-RESULT=%s\n", num);
}
static void press_clear(void)
{
    g_acc = 0;
    g_cur = 0;
    g_op = 0;
    g_typing = 0;
    g_frac_digits = -1;
    g_expr[0] = '\0';
}
static void press_back(void)
{
    if (!g_typing)
        return;
    if (g_frac_digits > 0) {
        static const int place[3] = {100, 10, 1};
        g_frac_digits--;
        g_cur -= (g_cur / place[g_frac_digits] % 10) *
                 place[g_frac_digits];
    } else if (g_frac_digits == 0) {
        g_frac_digits = -1;
    } else {
        g_cur = (g_cur / 10000) * 1000;
    }
}

static const char *g_labels[5][4] = {
    {"C", "<", "%", "/"},
    {"7", "8", "9", "x"},
    {"4", "5", "6", "-"},
    {"1", "2", "3", "+"},
    {"+/-", "0", ".", "="},
};

static gfx_rect_t btn_rect(int r, int c)
{
    int32_t pad = 16, gap = 8;
    int32_t bw = (win.w - pad * 2 - gap * 3) / 4;
    int32_t bh = 54;
    int32_t y0 = 142; /* 142 + 5*54 + 4*8 = 444 <= 470 */
    gfx_rect_t rect = {pad + c * (bw + gap), y0 + r * (bh + gap),
                       bw, bh};
    return rect;
}

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_fill(s, p.bg);
    /* Display */
    gfx_rounded_rect(s, 16, 16, s->w - 32, 118, 16, p.panel);
    gfx_draw_text(s, 32, 30, g_expr[0] ? g_expr : " ", p.muted, 2);
    char num[40];
    fmt_milli(num, g_cur);
    int32_t scale = gfx_text_width(num, 4) > s->w - 64 ? 3 : 4;
    int32_t tw = gfx_text_width(num, scale);
    gfx_draw_text(s, s->w - 32 - tw, 118 - gfx_text_height(scale) - 8,
                  num, p.text, scale);
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 4; c++) {
            gfx_rect_t rect = btn_rect(r, c);
            int is_op = c == 3 || r == 0;
            int is_eq = r == 4 && c == 3;
            uint32_t bg = is_eq ? p.accent
                          : is_op ? p.panel2 : p.panel;
            uint32_t fg = is_eq ? p.accent_text
                          : is_op ? p.accent : p.text;
            gfx_rounded_rect(s, rect.x, rect.y, rect.w, rect.h, 14, bg);
            const char *label = g_labels[r][c];
            int32_t ltw = gfx_text_width(label, 3);
            gfx_draw_text(s, rect.x + (rect.w - ltw) / 2,
                          rect.y + (rect.h - gfx_text_height(3)) / 2,
                          label, fg, 3);
        }
    gui_present(&win);
}

static void press_label(const char *label)
{
    if (label[0] >= '0' && label[0] <= '9' && !label[1])
        press_digit(label[0] - '0');
    else if (strcmp(label, "C") == 0)
        press_clear();
    else if (strcmp(label, "<") == 0)
        press_back();
    else if (strcmp(label, ".") == 0)
        press_dot();
    else if (strcmp(label, "=") == 0)
        press_equals();
    else if (strcmp(label, "+/-") == 0)
        g_cur = -g_cur;
    else
        press_op(label[0]);
    draw();
}

int main(void)
{
    if (gui_open(&win, "Calculator", 320, 470) < 0)
        return 1;
    press_clear();
    draw();
    printf("APP-CALCULATOR-OK\n");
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
            for (int r = 0; r < 5; r++)
                for (int c = 0; c < 4; c++)
                    if (gfx_rect_contains(btn_rect(r, c), ev.x, ev.y))
                        press_label(g_labels[r][c]);
        }
        if (ev.type == GUI_EV_KEY && ev.down) {
            if (ev.code >= '0' && ev.code <= '9')
                press_digit(ev.code - '0');
            else if (ev.code == '+' || ev.code == '-' ||
                     ev.code == '/' || ev.code == '%')
                press_op((char)ev.code);
            else if (ev.code == '*' || ev.code == 'x')
                press_op('x');
            else if (ev.code == '=' || ev.code == TUSHI_KEY_ENTER)
                press_equals();
            else if (ev.code == '.')
                press_dot();
            else if (ev.code == TUSHI_KEY_BACKSPACE)
                press_back();
            else if (ev.code == TUSHI_KEY_ESC)
                press_clear();
            else
                continue;
            draw();
        }
    }
}

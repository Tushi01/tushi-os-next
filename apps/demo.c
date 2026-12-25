/* Demo — second M7 client: proves multi-window compositing,
 * mouse/keyboard routing and resize. Replaced in the dock by the
 * native app suite in M8; kept as a graphics playground. */
#include "tushi.h"
#include "gui_client.h"

static gui_window_t win;
static int counter;
static int32_t ball_x = 120, ball_y = 120;
static gfx_rect_t btn;

static void draw(void)
{
    gui_palette_t p = gui_palette(win.theme_dark);
    gfx_surface_t *s = &win.surface;
    gfx_gradient_diag(s, p.bg, p.panel);
    gfx_draw_text(s, 24, 20, "Finestra demo", p.text, 3);
    gfx_draw_text(s, 24, 52, "Clicca il pulsante o usa le frecce.",
                  p.muted, 2);
    /* Play field */
    gfx_rounded_rect(s, 24, 92, s->w - 48, s->h - 180, 14,
                     (p.panel2 & 0x00FFFFFFu) | 0xAA000000u);
    if (ball_x > s->w - 60) ball_x = s->w - 60;
    if (ball_y > s->h - 120) ball_y = s->h - 120;
    gfx_circle(s, ball_x, ball_y, 22, p.accent);
    gfx_circle(s, ball_x - 7, ball_y - 7, 7,
               GFX_RGBA(255, 255, 255, 160));
    char buf[48];
    const char *pre = "Click: ";
    int n = 0;
    while (pre[n]) { buf[n] = pre[n]; n++; }
    char tmp[16];
    int tn = 0, v = counter;
    if (!v) tmp[tn++] = '0';
    while (v) { tmp[tn++] = (char)('0' + v % 10); v /= 10; }
    while (tn) buf[n++] = tmp[--tn];
    buf[n] = '\0';
    gfx_draw_text(s, 24, s->h - 72, buf, p.text, 2);
    btn = (gfx_rect_t){s->w - 184, s->h - 80, 160, 44};
    gui_button(s, btn, "Premimi", &p, 1);
    gui_present(&win);
}

int main(void)
{
    if (gui_open(&win, "Demo", 460, 330) < 0) {
        printf("DEMO-FAIL no desktop\n");
        return 1;
    }
    draw();
    printf("APP-DEMO-OK\n");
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
        if (ev.type == GUI_EV_MOUSE && ev.kind == 1 &&
            gfx_rect_contains(btn, ev.x, ev.y)) {
            counter++;
            printf("DEMO-CLICK %d\n", counter);
            draw();
        }
        if (ev.type == GUI_EV_KEY && ev.down) {
            int moved = 1;
            if (ev.code == TUSHI_KEY_LEFT) ball_x -= 16;
            else if (ev.code == TUSHI_KEY_RIGHT) ball_x += 16;
            else if (ev.code == TUSHI_KEY_UP) ball_y -= 16;
            else if (ev.code == TUSHI_KEY_DOWN) ball_y += 16;
            else moved = 0;
            if (ball_x < 50) ball_x = 50;
            if (ball_y < 120) ball_y = 120;
            if (moved) {
                printf("DEMO-KEY %d\n", (int)ev.code);
                draw();
            }
        }
    }
}

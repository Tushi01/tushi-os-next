/* Tushi Desktop client library (M7). See gui_client.h. */
#include "gui_client.h"

static void msg_init(tushi_gui_msg_t *m, uint32_t type)
{
    memset(m, 0, sizeof(*m));
    m->type = type;
}
static void msg_send(gui_window_t *win, const tushi_gui_msg_t *m)
{
    /* Bounded retry on a full desktop mailbox: never block the
     * client forever (BYE must always be able to leave). */
    for (int i = 0; i < 50; i++) {
        if (ipc_trysend(win->desktop_pid, m, sizeof(*m)) >= 0)
            return;
        sleep_ticks(1);
    }
}

int gui_open(gui_window_t *win, const char *title, int32_t w, int32_t h)
{
    memset(win, 0, sizeof(*win));
    win->desktop_pid = fb_owner();
    if (win->desktop_pid <= 0)
        return -TUSHI_ESRCH; /* no display server */
    if (w < 120) w = 120;
    if (h < 80) h = 80;
    tushi_shm_info_t shm;
    int64_t rc = shm_create((uint64_t)w * (uint64_t)h * 4, &shm);
    if (rc < 0)
        return (int)rc;
    win->shm_id = shm.id;
    win->w = w;
    win->h = h;
    win->theme_dark = 1;
    win->surface.pixels = (uint32_t *)(uintptr_t)shm.addr;
    win->surface.w = w;
    win->surface.h = h;
    win->surface.stride = w;
    uint32_t i = 0;
    while (title[i] && i < sizeof(win->title) - 1) {
        win->title[i] = title[i];
        i++;
    }
    win->title[i] = '\0';
    tushi_gui_msg_t m;
    msg_init(&m, GUI_HELLO);
    m.a = (int32_t)shm.id;
    m.b = w;
    m.c = h;
    memcpy(m.text, win->title, sizeof(m.text));
    msg_send(win, &m);
    /* Wait for WELCOME (theme broadcasts may interleave). */
    for (int tries = 0; tries < 200; tries++) {
        tushi_ipc_msg_t im;
        int64_t sender = ipc_recv_timeout(&im, 10);
        if (sender <= 0)
            continue;
        if (sender != win->desktop_pid || im.len < sizeof(tushi_gui_msg_t))
            continue;
        const tushi_gui_msg_t *g = (const tushi_gui_msg_t *)im.data;
        if (g->type == GUI_WELCOME) {
            win->window_id = g->a;
            win->theme_dark = g->b;
            win->focused = 1;
            return 0;
        }
        if (g->type == GUI_THEME)
            win->theme_dark = g->a;
    }
    return -TUSHI_EIO;
}

void gui_present(gui_window_t *win)
{
    tushi_gui_msg_t m;
    msg_init(&m, GUI_DAMAGE);
    ipc_trysend(win->desktop_pid, &m, sizeof(m)); /* drop if busy */
}

int gui_poll_event(gui_window_t *win, gui_event_t *ev,
                   uint64_t timeout_ticks)
{
    memset(ev, 0, sizeof(*ev));
    tushi_ipc_msg_t im;
    int64_t sender = ipc_recv_timeout(&im, timeout_ticks);
    if (sender <= 0) {
        /* Desktop died and respawned? Re-register our surface
         * with the new display server and ask the app to redraw. */
        int64_t owner = fb_owner();
        if (owner > 0 && owner != win->desktop_pid) {
            win->desktop_pid = owner;
            tushi_gui_msg_t m;
            msg_init(&m, GUI_HELLO);
            m.a = (int32_t)win->shm_id;
            m.b = win->w;
            m.c = win->h;
            memcpy(m.text, win->title, sizeof(m.text));
            msg_send(win, &m);
            ev->type = GUI_EV_FOCUS;
            ev->a = 1;
            return 1;
        }
        return 0;
    }
    if (sender != win->desktop_pid || im.len < sizeof(tushi_gui_msg_t))
        return 0;
    const tushi_gui_msg_t *g = (const tushi_gui_msg_t *)im.data;
    switch (g->type) {
    case GUI_EVENT_KEY:
        ev->type = GUI_EV_KEY;
        ev->code = g->a;
        ev->down = g->b;
        ev->mods = g->c;
        return 1;
    case GUI_EVENT_MOUSE:
        ev->type = GUI_EV_MOUSE;
        ev->x = g->a;
        ev->y = g->b;
        ev->buttons = g->c;
        ev->kind = g->d;
        return 1;
    case GUI_CLOSE_REQ:
        ev->type = GUI_EV_CLOSE;
        return 1;
    case GUI_THEME:
        win->theme_dark = g->a;
        ev->type = GUI_EV_THEME;
        ev->a = g->a;
        return 1;
    case GUI_RESIZE:
        ev->type = GUI_EV_RESIZE;
        ev->a = g->a;
        ev->b = g->b;
        return 1;
    case GUI_FOCUS:
        win->focused = g->a;
        ev->type = GUI_EV_FOCUS;
        ev->a = g->a;
        return 1;
    default:
        return 0;
    }
}

int gui_resize(gui_window_t *win, int32_t w, int32_t h)
{
    if (w < 120) w = 120;
    if (h < 80) h = 80;
    if (w == win->w && h == win->h)
        return 0;
    tushi_shm_info_t shm;
    int64_t rc = shm_create((uint64_t)w * (uint64_t)h * 4, &shm);
    if (rc < 0)
        return (int)rc;
    void *old = win->surface.pixels;
    win->shm_id = shm.id;
    win->w = w;
    win->h = h;
    win->surface.pixels = (uint32_t *)(uintptr_t)shm.addr;
    win->surface.w = w;
    win->surface.h = h;
    win->surface.stride = w;
    tushi_gui_msg_t m;
    msg_init(&m, GUI_SURFACE);
    m.a = (int32_t)shm.id;
    m.b = w;
    m.c = h;
    msg_send(win, &m);
    shm_unmap(old); /* compositor keeps its own mapping until SURFACE */
    return 0;
}

void gui_launch(gui_window_t *win, const char *path)
{
    tushi_gui_msg_t m;
    msg_init(&m, GUI_LAUNCH);
    uint32_t i = 0;
    while (path[i] && i < sizeof(m.text) - 1) {
        m.text[i] = path[i];
        i++;
    }
    msg_send(win, &m);
}

void gui_set_theme(gui_window_t *win, int dark)
{
    tushi_gui_msg_t m;
    msg_init(&m, GUI_THEME_SET);
    m.a = dark;
    msg_send(win, &m);
}

_Noreturn void gui_close_exit(gui_window_t *win, int code)
{
    tushi_gui_msg_t m;
    msg_init(&m, GUI_BYE);
    msg_send(win, &m);
    exit(code);
}

char *gui_u64(char *buf, uint64_t v)
{
    char tmp[24];
    int n = 0, i = 0;
    if (!v) tmp[n++] = '0';
    while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) buf[i++] = tmp[--n];
    buf[i] = '\0';
    return buf;
}
char *gui_i64(char *buf, int64_t v)
{
    if (v < 0) {
        buf[0] = '-';
        gui_u64(buf + 1, (uint64_t)(-v));
        return buf;
    }
    return gui_u64(buf, (uint64_t)v);
}

gui_palette_t gui_palette(int dark)
{
    gui_palette_t p;
    if (dark) {
        p.bg = GFX_RGB(0x14, 0x24, 0x3D);
        p.panel = GFX_RGB(0x1B, 0x30, 0x4E);
        p.panel2 = GFX_RGB(0x23, 0x3E, 0x63);
        p.text = GFX_RGB(0xF2, 0xF6, 0xFC);
        p.muted = GFX_RGB(0x9F, 0xB4, 0xCC);
        p.accent = GFX_RGB(0x2E, 0xD9, 0xC3);
        p.accent_text = GFX_RGB(0x06, 0x2A, 0x2E);
        p.border = GFX_RGB(0x35, 0x52, 0x76);
        p.danger = GFX_RGB(0xFF, 0x6B, 0x6B);
        p.ok = GFX_RGB(0x51, 0xE0, 0x8A);
    } else {
        p.bg = GFX_RGB(0xEE, 0xF3, 0xF8);
        p.panel = GFX_RGB(0xFF, 0xFF, 0xFF);
        p.panel2 = GFX_RGB(0xE2, 0xEA, 0xF3);
        p.text = GFX_RGB(0x16, 0x2A, 0x42);
        p.muted = GFX_RGB(0x5A, 0x6F, 0x86);
        p.accent = GFX_RGB(0x0E, 0x9F, 0x8F);
        p.accent_text = GFX_RGB(0xFF, 0xFF, 0xFF);
        p.border = GFX_RGB(0xC4, 0xD2, 0xE2);
        p.danger = GFX_RGB(0xD9, 0x3A, 0x3A);
        p.ok = GFX_RGB(0x1E, 0x9E, 0x57);
    }
    return p;
}

void gui_button(gfx_surface_t *s, gfx_rect_t r, const char *label,
                const gui_palette_t *pal, int highlighted)
{
    uint32_t bg = highlighted ? pal->accent : pal->panel2;
    uint32_t fg = highlighted ? pal->accent_text : pal->text;
    gfx_rounded_rect(s, r.x, r.y, r.w, r.h, 8, bg);
    gfx_rounded_border(s, r.x, r.y, r.w, r.h, 8,
                       (pal->border & 0x00FFFFFFu) | 0xAA000000u);
    int32_t scale = 2;
    int32_t tw = gfx_text_width(label, scale);
    if (tw > r.w - 8)
        scale = 1;
    tw = gfx_text_width(label, scale);
    gfx_draw_text(s, r.x + (r.w - tw) / 2,
                  r.y + (r.h - gfx_text_height(scale)) / 2,
                  label, fg, scale);
}

void gui_toggle(gfx_surface_t *s, int32_t x, int32_t y, int on,
                const gui_palette_t *pal)
{
    gfx_rounded_rect(s, x, y, 52, 28, 14,
                     on ? pal->accent : pal->panel2);
    gfx_circle(s, x + (on ? 38 : 14), y + 14, 11,
               GFX_RGB(0xFF, 0xFF, 0xFF));
}

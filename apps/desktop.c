/* Tushi Desktop (M7): compositor + window manager + dock/top bar.
 *
 * An ordinary ring-3 process: it exclusively claims the GOP
 * framebuffer, receives PS/2 input from the kernel, spawns GUI
 * clients and composites their shared-memory surfaces with the SDK
 * graphics library into a backbuffer, presenting dirty rects to
 * the framebuffer. The kernel draws none of this UI.
 *
 * Visual identity: original hybrid — floating glass dock, glass
 * top bar, rounded windows with soft shadows, signature deep-blue
 * to teal gradient wallpaper, light/dark themes. Icons are drawn
 * procedurally in code; no third-party assets.
 */
#include "tushi.h"
#include "tushi/gui.h"
#include "gfx.h"
#include "gui_client.h"
#include "wayland.h"

#define TITLE_H 36
#define TOPBAR_H 34
#define DOCK_H 78
#define MAX_WINDOWS 12
#define MAX_PENDING 12

enum icon_kind {
    ICON_WELCOME, ICON_DEMO, ICON_EXPLORER, ICON_TERMINAL,
    ICON_TEXT, ICON_CALC, ICON_TASKS, ICON_SETTINGS
};

typedef struct {
    const char *name;  /* window title / dock label */
    const char *path;
    int icon;
    int32_t w, h;      /* default content size */
    int32_t x, y;      /* default position, -1 = cascade */
} app_def_t;

/* Dock applications. M8 fills this with the native app suite. */
static const app_def_t g_apps[] = {
    {"Welcome", "/bin/welcome", ICON_WELCOME, 560, 380, 80, 64},
    {"Explorer", "/bin/explorer", ICON_EXPLORER, 600, 430, 640, 56},
    {"Terminal", "/bin/terminal", ICON_TERMINAL, 540, 370, 690, 90},
    {"Text", "/bin/text", ICON_TEXT, 560, 420, 110, 190},
    {"Calculator", "/bin/calculator", ICON_CALC, 320, 470, 900, 150},
    {"Task Manager", "/bin/taskmgr", ICON_TASKS, 580, 410, 330, 210},
    {"Settings", "/bin/settings", ICON_SETTINGS, 540, 430, 660, 200},
};
#define N_APPS (int)(sizeof(g_apps) / sizeof(g_apps[0]))

typedef struct {
    int used;
    int64_t pid;
    int32_t id;
    char title[36];
    const app_def_t *app; /* matched by title, may be NULL */
    int32_t x, y;         /* outer top-left (incl. titlebar) */
    int32_t w, h;         /* content size */
    int minimized, maximized;
    int32_t prev_x, prev_y, prev_w, prev_h;
    gfx_surface_t surface;
    int64_t shm_id;
    void *shm_addr;
    int is_wayland;  /* Wayland subset client (track F) */
    int wl_client;   /* index into g_wl, -1 native */
    /* WAYLAND2 subsurface, composited over the content. */
    gfx_surface_t sub_surface;
    void *sub_shm_addr;
    int32_t sub_x, sub_y;
    int has_sub;
} window_t;

static tushi_fb_info_t g_fb;
static gfx_surface_t g_back;      /* composited frame */
static gfx_surface_t g_wall;      /* prerendered wallpaper */
static window_t g_wins[MAX_WINDOWS];
static int g_z[MAX_WINDOWS];      /* window indices, bottom..top */
static int g_nz;
static int g_focus = -1;          /* window index or -1 */
static int g_dark = 1;
static int32_t g_mouse_x = 640, g_mouse_y = 400;
static uint32_t g_buttons;
static int g_hover_dock = -1;
static gfx_rect_t g_dirty;
static int g_next_win_id = 1;
static struct { int64_t pid; int app; } g_pending[MAX_PENDING];
/* spawned by us, no window yet; app identity comes from the pid
 * we spawned, never from a client-chosen title (review fix) */
static char g_toast[64];
static uint64_t g_toast_until;
static int g_m7_announced, g_wm_announced, g_input_announced;
static int g_seen_apps; /* bitmask over g_apps for M8 marker */
static int g_m8_announced;
static tushi_time_t g_clock;
static uint64_t g_last_clock_check;
static uint64_t g_last_reap_check;

/* Wayland subset clients (track F, compositor/wayland_server.c). */
#define MAX_WL_CLIENTS 4
typedef struct {
    int used;
    int64_t pid;
    wl_server_t *srv;
    int win;
    int present_pending;
    int pointer_inside;
    char title[64];
    void *keymap_addr; /* shm mapping to drop after the keymap
                          fragment reaches the kernel grant */
} wl_client_t;
static wl_client_t g_wl[MAX_WL_CLIENTS];
static int g_wl_sel_owner = -1; /* clipboard owner index or -1 */
static void toggle_maximize(int idx);
static uint64_t g_last_wl_ping;
static void wl_on_fragment(int64_t pid, const wl_fragment_t *frag);
static void wl_focus_changed(window_t *w, int focused);
static void wl_forward_key(window_t *w,
                           const tushi_input_event_t *ev);
static void wl_client_drop(wl_client_t *c, const char *why);

/* drag state */
static int g_drag_win = -1;
static int g_drag_mode; /* 0 none 1 move 2 resize */
static int32_t g_drag_dx, g_drag_dy;
static int32_t g_drag_start_x, g_drag_start_y;

static gui_palette_t pal(void)
{
    /* Local palette (desktop does not link gui_client). */
    gui_palette_t p;
    if (g_dark) {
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

static void dirty_all(void)
{
    g_dirty.x = 0; g_dirty.y = 0;
    g_dirty.w = (int32_t)g_fb.width;
    g_dirty.h = (int32_t)g_fb.height;
}
static void dirty_add(gfx_rect_t r)
{
    g_dirty = gfx_rect_union(g_dirty, r);
}
static void dirty_window(const window_t *w)
{
    gfx_rect_t r = {w->x - 24, w->y - 16, w->w + 48,
                    w->h + TITLE_H + 40};
    dirty_add(r);
}

static void toast(const char *msg)
{
    uint32_t i = 0;
    while (msg[i] && i < sizeof(g_toast) - 1) {
        g_toast[i] = msg[i];
        i++;
    }
    g_toast[i] = '\0';
    g_toast_until = (uint64_t)ticks() + 300; /* 3 s */
    dirty_all();
}

static void send_msg(int64_t pid, const tushi_gui_msg_t *m)
{
    ipc_trysend(pid, m, sizeof(*m)); /* never block the compositor */
}
/* Critical messages (WELCOME/CLOSE/RESIZE) must not be lost to a
 * full client mailbox: bounded retry, still never blocks forever. */
static void send_critical(int64_t pid, const tushi_gui_msg_t *m)
{
    for (int i = 0; i < 20; i++) {
        if (ipc_trysend(pid, m, sizeof(*m)) >= 0)
            return;
        sleep_ticks(1);
    }
}
static void send_simple(window_t *w, uint32_t type, int32_t a)
{
    if (w->is_wayland)
        return; /* Wayland clients get protocol events, not GUI_* */
    tushi_gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.a = a;
    if (type == GUI_CLOSE_REQ || type == GUI_RESIZE)
        send_critical(w->pid, &m);
    else
        send_msg(w->pid, &m);
}

/* ---------------- icons (procedural) ---------------- */

static void draw_icon(gfx_surface_t *s, int kind, int32_t x, int32_t y,
                      int32_t size)
{
    /* Rounded tile with a simple glyph per app. */
    static const uint32_t tile_colors[] = {
        0x0E7C86, 0x7C4DBE, 0x1E88C7, 0x22304A,
        0xE8EEF4, 0x2E3A4E, 0x0E9F8F, 0x5A6F86
    };
    uint32_t tile = tile_colors[kind & 7] | 0xFF000000u;
    gfx_rounded_rect(s, x, y, size, size, size / 4, tile);
    gfx_rounded_border(s, x, y, size, size, size / 4,
                       GFX_RGBA(255, 255, 255, 70));
    int32_t cx = x + size / 2, cy = y + size / 2;
    uint32_t fg = GFX_RGB(0xFF, 0xFF, 0xFF);
    int32_t u = size / 8; /* unit */
    switch (kind) {
    case ICON_WELCOME: { /* T monogram */
        gfx_fill_rect(s, cx - 2 * u, cy - 2 * u, 4 * u, u, fg);
        gfx_fill_rect(s, cx - u / 2, cy - 2 * u, u, 4 * u, fg);
        break;
    }
    case ICON_DEMO:
        gfx_circle(s, cx - u, cy - u, u + 2, GFX_RGB(0xFF, 0xD1, 0x66));
        gfx_rounded_rect(s, cx - u, cy, 3 * u, 2 * u, 4,
                         GFX_RGB(0x37, 0xE0, 0xC8));
        break;
    case ICON_EXPLORER: /* folder */
        gfx_rounded_rect(s, x + u, cy - u, 3 * u, u + 2, 3,
                         GFX_RGB(0xFF, 0xC9, 0x4D));
        gfx_rounded_rect(s, x + u, cy - u / 2, 6 * u, 3 * u, 4,
                         GFX_RGB(0xFF, 0xD9, 0x7A));
        break;
    case ICON_TERMINAL: /* >_ */
        gfx_line(s, cx - 2 * u, cy - 2 * u, cx, cy, fg);
        gfx_line(s, cx, cy, cx - 2 * u, cy + 2 * u, fg);
        gfx_line(s, cx - 2 * u + 1, cy - 2 * u, cx + 1, cy, fg);
        gfx_line(s, cx + 1, cy, cx - 2 * u + 1, cy + 2 * u, fg);
        gfx_fill_rect(s, cx + u / 2, cy + 2 * u - 2, 2 * u, 3,
                      GFX_RGB(0x37, 0xE0, 0xC8));
        break;
    case ICON_TEXT: {
        uint32_t ink = GFX_RGB(0x2A, 0x3D, 0x57);
        for (int i = 0; i < 4; i++)
            gfx_fill_rect(s, x + 2 * u, y + 2 * u + i * u,
                          (i == 3 ? 3 : 4) * u, 3, ink);
        break;
    }
    case ICON_CALC: {
        gfx_rounded_rect(s, cx - 2 * u, cy - 3 * u, 4 * u, u + 2, 3,
                         GFX_RGB(0x37, 0xE0, 0xC8));
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                gfx_circle(s, cx - u + c * u, cy + r * u, 3, fg);
        break;
    }
    case ICON_TASKS: /* bars */
        for (int i = 0; i < 3; i++)
            gfx_rounded_rect(s, x + 2 * u + i * (u + 3),
                             cy + 2 * u - (i + 2) * u, u,
                             (i + 2) * u, 3, fg);
        break;
    case ICON_SETTINGS: /* gear: ring + spokes */
        gfx_ring(s, cx, cy, 2 * u, u / 2 + 2, fg);
        for (int i = 0; i < 8; i++) {
            static const int8_t dirs[8][2] = {
                {1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1}};
            gfx_line(s, cx + dirs[i][0] * 2 * u, cy + dirs[i][1] * 2 * u,
                     cx + dirs[i][0] * 3 * u, cy + dirs[i][1] * 3 * u,
                     fg);
        }
        gfx_circle(s, cx, cy, u / 2 + 1, tile);
        break;
    }
}

/* ---------------- wallpaper / chrome ---------------- */

static void render_wallpaper(void)
{
    if (g_dark)
        gfx_gradient_diag(&g_wall, GFX_RGB(0x0A, 0x1B, 0x3D),
                          GFX_RGB(0x0A, 0x7C, 0x86));
    else
        gfx_gradient_diag(&g_wall, GFX_RGB(0xCF, 0xE6, 0xF5),
                          GFX_RGB(0xB9, 0xEB, 0xDD));
    int32_t w = g_wall.w, h = g_wall.h;
    /* Soft translucent orbs + a signature ring, original artwork. */
    gfx_circle(&g_wall, w * 4 / 5, h / 4, 190,
               g_dark ? GFX_RGBA(0x37, 0xE0, 0xC8, 26)
                      : GFX_RGBA(0xFF, 0xFF, 0xFF, 70));
    gfx_circle(&g_wall, w / 6, h * 3 / 4, 150,
               g_dark ? GFX_RGBA(0x3D, 0x7C, 0xFF, 22)
                      : GFX_RGBA(0x7C, 0xC4, 0xFF, 60));
    gfx_circle(&g_wall, w * 3 / 5, h * 5 / 6, 90,
               g_dark ? GFX_RGBA(0xFF, 0xD1, 0x66, 16)
                      : GFX_RGBA(0xFF, 0xD1, 0x66, 50));
    gfx_ring(&g_wall, w * 4 / 5, h / 4, 120, 3,
             g_dark ? GFX_RGBA(0x9F, 0xE8, 0xDC, 60)
                    : GFX_RGBA(0x0E, 0x7C, 0x86, 70));
    /* Diagonal light streaks. */
    for (int i = 0; i < 5; i++) {
        int32_t off = i * 46;
        gfx_line(&g_wall, w / 2 + off, h, w + off - 200, 0,
                 g_dark ? GFX_RGBA(255, 255, 255, 10)
                        : GFX_RGBA(255, 255, 255, 36));
    }
}

static gfx_rect_t dock_rect(void)
{
    int32_t slot = 62;
    int32_t w = N_APPS * slot + 20;
    gfx_rect_t r = {(int32_t)g_fb.width / 2 - w / 2,
                    (int32_t)g_fb.height - DOCK_H - 12, w, DOCK_H};
    return r;
}
static gfx_rect_t dock_icon_rect(int i)
{
    gfx_rect_t d = dock_rect();
    int32_t slot = 62, size = 48;
    gfx_rect_t r = {d.x + 10 + i * slot + (slot - size) / 2,
                    d.y + 10, size, size};
    return r;
}

static void fmt2(char *out, uint32_t v)
{
    out[0] = (char)('0' + (v / 10) % 10);
    out[1] = (char)('0' + v % 10);
    out[2] = '\0';
}

static void draw_topbar(gfx_surface_t *s)
{
    gui_palette_t p = pal();
    uint32_t glass = g_dark ? GFX_RGBA(0x0D, 0x1D, 0x33, 205)
                            : GFX_RGBA(0xFF, 0xFF, 0xFF, 205);
    gfx_fill_rect(s, 0, 0, s->w, TOPBAR_H, glass);
    gfx_fill_rect(s, 0, TOPBAR_H - 1, s->w, 1,
                  (p.border & 0x00FFFFFFu) | 0x66000000u);
    /* Logo + name */
    gfx_circle(s, 20, TOPBAR_H / 2, 11, p.accent);
    gfx_fill_rect(s, 14, TOPBAR_H / 2 - 6, 12, 3, p.accent_text);
    gfx_fill_rect(s, 19, TOPBAR_H / 2 - 6, 3, 12, p.accent_text);
    gfx_draw_text(s, 38, (TOPBAR_H - gfx_text_height(2)) / 2,
                  "Tushi OS NEXT", p.text, 2);
    /* Focused app name, centred */
    if (g_focus >= 0 && g_wins[g_focus].used) {
        const char *t = g_wins[g_focus].title;
        int32_t tw = gfx_text_width(t, 2);
        gfx_draw_text(s, (s->w - tw) / 2,
                      (TOPBAR_H - gfx_text_height(2)) / 2, t, p.muted, 2);
    }
    /* Right: theme toggle icon + clock + date */
    char hh[3], mm[3], dd[3], mo[3];
    fmt2(hh, g_clock.hour);
    fmt2(mm, g_clock.minute);
    fmt2(dd, g_clock.day);
    fmt2(mo, g_clock.month);
    char clock[16];
    clock[0] = hh[0]; clock[1] = hh[1]; clock[2] = ':';
    clock[3] = mm[0]; clock[4] = mm[1]; clock[5] = ' ';
    clock[6] = ' '; clock[7] = dd[0]; clock[8] = dd[1];
    clock[9] = '/'; clock[10] = mo[0]; clock[11] = mo[1];
    clock[12] = '\0';
    int32_t cw = gfx_text_width(clock, 2);
    gfx_draw_text(s, s->w - cw - 16,
                  (TOPBAR_H - gfx_text_height(2)) / 2, clock, p.text, 2);
    /* Sun/moon theme button left of the clock. */
    int32_t tx = s->w - cw - 52, ty = TOPBAR_H / 2;
    if (g_dark) { /* moon */
        gfx_circle(s, tx, ty, 8, GFX_RGB(0xFF, 0xD1, 0x66));
        gfx_circle(s, tx + 4, ty - 3, 7,
                   GFX_RGB(0x0D, 0x1D, 0x33));
    } else { /* sun */
        gfx_circle(s, tx, ty, 6, GFX_RGB(0xF5, 0x9E, 0x0B));
        for (int i = 0; i < 8; i++) {
            static const int8_t dirs[8][2] = {
                {1,0},{1,1},{0,1},{-1,1},{-1,0},{-1,-1},{0,-1},{1,-1}};
            gfx_line(s, tx + dirs[i][0] * 8, ty + dirs[i][1] * 8,
                     tx + dirs[i][0] * 11, ty + dirs[i][1] * 11,
                     GFX_RGB(0xF5, 0x9E, 0x0B));
        }
    }
}

static int app_running(const app_def_t *app)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_wins[i].used && g_wins[i].app == app)
            return 1;
    return 0;
}

static void draw_dock(gfx_surface_t *s)
{
    gui_palette_t p = pal();
    gfx_rect_t d = dock_rect();
    gfx_shadow(s, d.x, d.y + 6, d.w, d.h, 22, 14, 90);
    uint32_t glass = g_dark ? GFX_RGBA(0x10, 0x22, 0x3C, 215)
                            : GFX_RGBA(0xFF, 0xFF, 0xFF, 215);
    gfx_rounded_rect(s, d.x, d.y, d.w, d.h, 22, glass);
    gfx_rounded_border(s, d.x, d.y, d.w, d.h, 22,
                       (p.border & 0x00FFFFFFu) | 0x88000000u);
    for (int i = 0; i < N_APPS; i++) {
        gfx_rect_t r = dock_icon_rect(i);
        int hover = (i == g_hover_dock);
        int32_t lift = hover ? 6 : 0;
        if (hover) {
            /* tooltip label above the dock */
            const char *name = g_apps[i].name;
            int32_t tw = gfx_text_width(name, 2);
            int32_t lx = r.x + r.w / 2 - tw / 2 - 10;
            int32_t ly = d.y - 34;
            gfx_rounded_rect(s, lx, ly, tw + 20, 26, 8,
                             g_dark ? GFX_RGBA(0x0D, 0x1D, 0x33, 230)
                                    : GFX_RGBA(0xFF, 0xFF, 0xFF, 235));
            gfx_draw_text(s, lx + 10,
                          ly + (26 - gfx_text_height(2)) / 2,
                          name, p.text, 2);
        }
        draw_icon(s, g_apps[i].icon, r.x, r.y - lift, r.w);
        if (app_running(&g_apps[i]))
            gfx_circle(s, r.x + r.w / 2, d.y + d.h - 8, 3, p.accent);
    }
}

static void draw_window(gfx_surface_t *s, window_t *w, int focused)
{
    gui_palette_t p = pal();
    int32_t ow = w->w, oh = w->h + TITLE_H;
    gfx_shadow(s, w->x, w->y + 10, ow, oh, 14, 18,
               focused ? 110 : 70);
    uint32_t frame = focused
        ? ((p.panel & 0x00FFFFFFu) | 0xFA000000u)
        : ((p.panel & 0x00FFFFFFu) | 0xE6000000u);
    gfx_rounded_rect(s, w->x, w->y, ow, oh, 14, frame);
    /* Titlebar gradient strip (clipped by rounded top corners via
     * a slightly inset rounded rect). */
    uint32_t t0 = g_dark ? GFX_RGB(0x24, 0x40, 0x66)
                         : GFX_RGB(0xE8, 0xF0, 0xF8);
    uint32_t t1 = g_dark ? GFX_RGB(0x1B, 0x30, 0x4E)
                         : GFX_RGB(0xD8, 0xE4, 0xF0);
    if (!focused) {
        t0 = gfx_mix(t0, p.panel, 120) | 0xFF000000u;
        t1 = gfx_mix(t1, p.panel, 120) | 0xFF000000u;
    }
    for (int32_t j = 0; j < TITLE_H; j++) {
        int32_t inset = j < 14 ? (14 - j) / 2 : 0;
        gfx_fill_rect(s, w->x + inset, w->y + j, ow - 2 * inset, 1,
                      gfx_mix(t0, t1, j * 255 / TITLE_H) |
                          0xFF000000u);
    }
    gfx_fill_rect(s, w->x, w->y + TITLE_H - 1, ow, 1,
                  (p.border & 0x00FFFFFFu) | 0x88000000u);
    /* Window buttons: close / minimize / maximize. */
    static const uint32_t btn_colors[3] = {0xFF6B6B, 0xFFC94D, 0x2ED9C3};
    for (int i = 0; i < 3; i++) {
        int32_t cx = w->x + 20 + i * 24, cy = w->y + TITLE_H / 2;
        uint32_t c = focused ? (btn_colors[i] | 0xFF000000u)
                             : GFX_RGBA(0x8A, 0x9B, 0xB0, 160);
        gfx_circle(s, cx, cy, 7, c);
        uint32_t ink = GFX_RGBA(0x20, 0x2A, 0x3A, 200);
        if (i == 0) {
            gfx_line(s, cx - 3, cy - 3, cx + 3, cy + 3, ink);
            gfx_line(s, cx + 3, cy - 3, cx - 3, cy + 3, ink);
        } else if (i == 1) {
            gfx_fill_rect(s, cx - 4, cy - 1, 8, 2, ink);
        } else {
            gfx_rounded_border(s, cx - 4, cy - 4, 8, 8, 2, ink);
        }
    }
    gfx_draw_text_fit(s, w->x + 92,
                      w->y + (TITLE_H - gfx_text_height(2)) / 2,
                      w->title, focused ? p.text : p.muted, 2,
                      ow - 110);
    /* Content surface, then the Wayland subsurface over it
     * (clipped to the backbuffer, not to the window: declared). */
    gfx_blit(s, &w->surface, w->x, w->y + TITLE_H, 255);
    if (w->has_sub)
        gfx_blit(s, &w->sub_surface, w->x + w->sub_x,
                 w->y + TITLE_H + w->sub_y, 255);
    gfx_rounded_border(s, w->x, w->y, ow, oh, 14,
                       (p.border & 0x00FFFFFFu) |
                           (focused ? 0xCC000000u : 0x66000000u));
    /* Resize grip. */
    for (int i = 0; i < 3; i++)
        gfx_line(s, w->x + ow - 6 - i * 5, w->y + oh - 4,
                 w->x + ow - 4, w->y + oh - 6 - i * 5,
                 (p.muted & 0x00FFFFFFu) | 0xAA000000u);
}

static void draw_cursor(gfx_surface_t *s, int32_t x, int32_t y)
{
    /* Arrow cursor: filled triangle + tail, white with dark edge. */
    static const char *shape[] = {
        "X........",
        "XX.......",
        "XWX......",
        "XWWX.....",
        "XWWWX....",
        "XWWWWX...",
        "XWWWWWX..",
        "XWWWWWWX.",
        "XWWWWXXXX",
        "XWWXWX...",
        "XWX.XWX..",
        "XX..XWX..",
        "X....XWX.",
        ".....XX..",
    };
    for (int j = 0; j < 14; j++)
        for (int i = 0; shape[j][i]; i++) {
            if (shape[j][i] == 'X')
                gfx_fill_rect(s, x + i, y + j, 1, 1,
                              GFX_RGB(0x14, 0x24, 0x3D));
            else if (shape[j][i] == 'W')
                gfx_fill_rect(s, x + i, y + j, 1, 1,
                              GFX_RGB(0xFF, 0xFF, 0xFF));
        }
}

static void composite(void)
{
    gfx_blit(&g_back, &g_wall, 0, 0, 255);
    for (int zi = 0; zi < g_nz; zi++) {
        window_t *w = &g_wins[g_z[zi]];
        if (w->used && !w->minimized)
            draw_window(&g_back, w, g_z[zi] == g_focus);
    }
    draw_topbar(&g_back);
    draw_dock(&g_back);
    if (g_toast[0] && (uint64_t)ticks() < g_toast_until) {
        gui_palette_t p = pal();
        int32_t tw = gfx_text_width(g_toast, 2);
        int32_t x = (int32_t)g_fb.width - tw - 48;
        int32_t y = TOPBAR_H + 14;
        gfx_shadow(&g_back, x, y + 4, tw + 32, 40, 12, 10, 80);
        gfx_rounded_rect(&g_back, x, y, tw + 32, 40, 12,
                         g_dark ? GFX_RGBA(0x10, 0x22, 0x3C, 235)
                                : GFX_RGBA(0xFF, 0xFF, 0xFF, 240));
        gfx_circle(&g_back, x + 18, y + 20, 5, p.accent);
        gfx_draw_text(&g_back, x + 30,
                      y + (40 - gfx_text_height(2)) / 2,
                      g_toast, p.text, 2);
    }
    draw_cursor(&g_back, g_mouse_x, g_mouse_y);
}

/* Present dirty rect: convert 0x00RRGGBB to the FB wire format. */
static void present(void)
{
    gfx_rect_t r = gfx_rect_clip(g_dirty, (int32_t)g_fb.width,
                                 (int32_t)g_fb.height);
    g_dirty.w = 0;
    g_dirty.h = 0;
    if (r.w <= 0 || r.h <= 0)
        return;
    volatile uint32_t *fb = (volatile uint32_t *)(uintptr_t)g_fb.addr;
    int bgrx = g_fb.format == 1; /* TUSHI_PIXEL_BGRX */
    for (int32_t j = r.y; j < r.y + r.h; j++) {
        const uint32_t *src = &g_back.pixels[j * g_back.stride + r.x];
        volatile uint32_t *dst = &fb[j * (int32_t)g_fb.stride + r.x];
        if (bgrx) {
            for (int32_t i = 0; i < r.w; i++)
                dst[i] = src[i] & 0x00FFFFFFu;
        } else {
            for (int32_t i = 0; i < r.w; i++) {
                uint32_t c = src[i];
                dst[i] = ((c & 0xFF) << 16) | (c & 0xFF00) |
                         ((c >> 16) & 0xFF);
            }
        }
    }
}

/* ---------------- window management ---------------- */

static void z_remove(int idx)
{
    for (int i = 0; i < g_nz; i++)
        if (g_z[i] == idx) {
            for (int j = i; j + 1 < g_nz; j++)
                g_z[j] = g_z[j + 1];
            g_nz--;
            return;
        }
}
static void z_raise(int idx)
{
    z_remove(idx);
    g_z[g_nz++] = idx;
}

static void set_focus(int idx)
{
    if (g_focus == idx)
        return;
    if (g_focus >= 0 && g_wins[g_focus].used) {
        if (g_wins[g_focus].is_wayland)
            wl_focus_changed(&g_wins[g_focus], 0);
        else
            send_simple(&g_wins[g_focus], GUI_FOCUS, 0);
        dirty_window(&g_wins[g_focus]);
    }
    g_focus = idx;
    if (idx >= 0) {
        z_raise(idx);
        if (g_wins[idx].is_wayland)
            wl_focus_changed(&g_wins[idx], 1);
        else
            send_simple(&g_wins[idx], GUI_FOCUS, 1);
        dirty_window(&g_wins[idx]);
    }
    gfx_rect_t top = {0, 0, (int32_t)g_fb.width, TOPBAR_H};
    dirty_add(top);
}

static void window_remove(int idx, int reap)
{
    window_t *w = &g_wins[idx];
    if (!w->used)
        return;
    dirty_window(w);
    if (g_drag_win == idx) {
        g_drag_win = -1;
        g_drag_mode = 0;
    }
    if (w->shm_addr)
        shm_unmap(w->shm_addr);
    if (w->sub_shm_addr)
        shm_unmap(w->sub_shm_addr);
    if (w->is_wayland && w->wl_client >= 0 &&
        g_wl[w->wl_client].win == idx)
        g_wl[w->wl_client].win = -1;
    int64_t pid = w->pid;
    z_remove(idx);
    if (g_focus == idx)
        g_focus = g_nz ? g_z[g_nz - 1] : -1;
    memset(w, 0, sizeof(*w));
    if (reap) {
        int32_t st;
        wait_nohang(pid, &st);
    }
    gfx_rect_t dock = dock_rect();
    dock.y -= 40;
    dock.h += 40;
    dirty_add(dock);
}

static void launch_app(const app_def_t *app)
{
    /* Single instance: focus/restore if already running. */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (g_wins[i].used && g_wins[i].app == app) {
            g_wins[i].minimized = 0;
            set_focus(i);
            dirty_window(&g_wins[i]);
            return;
        }
    }
    char *argv[2];
    argv[0] = (char *)app->name;
    argv[1] = NULL;
    int64_t pid = spawn(app->path, argv);
    if (pid < 0) {
        printf("DESKTOP-LAUNCH-FAIL %s rc=%d\n", app->path, (int)pid);
        toast("Avvio non riuscito");
        return;
    }
    printf("APP-LAUNCHED %s pid=%d\n", app->path, (int)pid);
    for (int i = 0; i < MAX_PENDING; i++)
        if (!g_pending[i].pid) {
            g_pending[i].pid = pid;
            g_pending[i].app = (int)(app - g_apps);
            break;
        }
    char msg[64];
    const char *pre = "Avvio ";
    uint32_t n = 0;
    while (pre[n] && n < 40) { msg[n] = pre[n]; n++; }
    uint32_t k = 0;
    while (app->name[k] && n < sizeof(msg) - 1)
        msg[n++] = app->name[k++];
    msg[n] = '\0';
    toast(msg);
}

static void apply_theme(int dark, int persist)
{
    g_dark = dark;
    render_wallpaper();
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_wins[i].used)
            send_simple(&g_wins[i], GUI_THEME, dark);
    if (persist) {
        int64_t fd = open("/home/desktop.conf",
                          TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC |
                              TUSHI_OPEN_WRITE_ONLY);
        if (fd >= 0) {
            const char *txt = dark ? "theme=dark\n" : "theme=light\n";
            write(fd, txt, strlen(txt));
            close(fd);
        }
    }
    printf("THEME-%s\n", dark ? "DARK" : "LIGHT");
    toast(dark ? "Tema scuro" : "Tema chiaro");
    dirty_all();
}

static void load_config(void)
{
    int64_t fd = open("/home/desktop.conf", TUSHI_OPEN_READ_ONLY);
    if (fd < 0)
        return;
    char buf[64];
    int64_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = '\0';
    /* tiny substring search for theme=light */
    for (int64_t i = 0; i + 11 <= n; i++)
        if (strncmp(buf + i, "theme=light", 11) == 0)
            g_dark = 0;
}

static int valid_surface_dims(int32_t w, int32_t h, uint64_t shm_size)
{
    if (w < 120 || h < 80)
        return 0;
    if (w > (int32_t)g_fb.width || h > (int32_t)g_fb.height)
        return 0;
    return (uint64_t)(uint32_t)w * (uint64_t)(uint32_t)h * 4 <=
           shm_size;
}

static void on_hello(int64_t pid, const tushi_gui_msg_t *m)
{
    /* One window per process. */
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_wins[i].used && g_wins[i].pid == pid) {
            printf("DESKTOP-HELLO-DUP pid=%d\n", (int)pid);
            return;
        }
    int idx = -1;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (!g_wins[i].used) {
            idx = i;
            break;
        }
    if (idx < 0) {
        tushi_gui_msg_t c;
        memset(&c, 0, sizeof(c));
        c.type = GUI_CLOSE_REQ;
        send_msg(pid, &c);
        return;
    }
    tushi_shm_info_t shm;
    if (shm_map_for(m->a, pid, &shm) < 0) {
        printf("DESKTOP-SHM-FAIL pid=%d\n", (int)pid);
        return;
    }
    if (!valid_surface_dims(m->b, m->c, shm.size)) {
        printf("DESKTOP-HELLO-BAD-DIMS pid=%d %dx%d\n", (int)pid,
               (int)m->b, (int)m->c);
        shm_unmap((void *)(uintptr_t)shm.addr);
        return;
    }
    window_t *w = &g_wins[idx];
    memset(w, 0, sizeof(*w));
    w->used = 1;
    w->pid = pid;
    w->id = g_next_win_id++;
    w->wl_client = -1;
    memcpy(w->title, m->text, sizeof(w->title));
    w->title[sizeof(w->title) - 1] = '\0';
    w->app = NULL;
    for (int i = 0; i < MAX_PENDING; i++)
        if (g_pending[i].pid == pid)
            w->app = &g_apps[g_pending[i].app];
    w->w = m->b;
    w->h = m->c;
    w->shm_id = shm.id;
    w->shm_addr = (void *)(uintptr_t)shm.addr;
    w->surface.pixels = (uint32_t *)(uintptr_t)shm.addr;
    w->surface.w = w->w;
    w->surface.h = w->h;
    w->surface.stride = w->w;
    if (w->app && w->app->x >= 0) {
        w->x = w->app->x;
        w->y = w->app->y;
    } else {
        int cascade = (idx % 5) * 36;
        w->x = 120 + cascade;
        w->y = 70 + cascade;
    }
    /* Keep the window on screen. */
    if (w->x + w->w > (int32_t)g_fb.width - 8)
        w->x = (int32_t)g_fb.width - w->w - 8;
    if (w->y + w->h + TITLE_H > (int32_t)g_fb.height - DOCK_H - 20)
        w->y = (int32_t)g_fb.height - DOCK_H - 20 - w->h - TITLE_H;
    if (w->x < 4) w->x = 4;
    if (w->y < TOPBAR_H + 4) w->y = TOPBAR_H + 4;
    for (int i = 0; i < MAX_PENDING; i++)
        if (g_pending[i].pid == pid)
            g_pending[i].pid = 0;
    if (w->app)
        g_seen_apps |= 1 << (int)(w->app - g_apps);
    tushi_gui_msg_t wel;
    memset(&wel, 0, sizeof(wel));
    wel.type = GUI_WELCOME;
    wel.a = w->id;
    wel.b = g_dark;
    send_critical(pid, &wel);
    z_raise(idx);
    set_focus(idx);
    dirty_window(w);
    printf("WINDOW-OPEN %s pid=%d %dx%d\n", w->title, (int)pid,
           (int)w->w, (int)w->h);
    int count = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_wins[i].used)
            count++;
    if (count >= 2 && !g_wm_announced) {
        g_wm_announced = 1;
        printf("WM-OK\n");
    }
    if (g_wm_announced && !g_m7_announced) {
        g_m7_announced = 1;
        printf("TUSHI-NEXT-M7-OK\n");
    }
    /* M8: all native apps seen at least once. */
    if (!g_m8_announced && N_APPS >= 7 &&
        g_seen_apps == (1 << N_APPS) - 1) {
        g_m8_announced = 1;
        printf("TUSHI-NEXT-M8-OK\n");
    }
}

static window_t *win_by_pid(int64_t pid, int *idx_out)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_wins[i].used && g_wins[i].pid == pid) {
            *idx_out = i;
            return &g_wins[i];
        }
    return NULL;
}

static void on_client_msg(int64_t pid, const tushi_gui_msg_t *m)
{
    int idx = -1;
    window_t *w = win_by_pid(pid, &idx);
    switch (m->type) {
    case GUI_HELLO:
        on_hello(pid, m);
        break;
    case GUI_DAMAGE:
        if (w && !w->minimized)
            dirty_window(w);
        break;
    case GUI_BYE:
        if (w) {
            printf("WINDOW-CLOSED %s\n", w->title);
            window_remove(idx, 1);
        }
        break;
    case GUI_SURFACE:
        if (w) {
            tushi_shm_info_t shm;
            memset(&shm, 0, sizeof(shm));
            if (shm_map_for(m->a, pid, &shm) >= 0 &&
                valid_surface_dims(m->b, m->c, shm.size)) {
                if (w->shm_addr)
                    shm_unmap(w->shm_addr);
                w->shm_id = shm.id;
                w->shm_addr = (void *)(uintptr_t)shm.addr;
                w->w = m->b;
                w->h = m->c;
                w->surface.pixels = (uint32_t *)(uintptr_t)shm.addr;
                w->surface.w = w->w;
                w->surface.h = w->h;
                w->surface.stride = w->w;
                dirty_all();
            } else if (shm.addr) {
                shm_unmap((void *)(uintptr_t)shm.addr);
            }
        }
        break;
    case GUI_THEME_SET:
        if (w)
            apply_theme(m->a != 0, 1);
        break;
    case GUI_LAUNCH: {
        if (!w)
            break;
        char path[36];
        memcpy(path, m->text, sizeof(path));
        path[sizeof(path) - 1] = '\0';
        for (int i = 0; i < N_APPS; i++)
            if (strcmp(g_apps[i].path, path) == 0) {
                launch_app(&g_apps[i]);
                break;
            }
        break;
    }
    default:
        break;
    }
}

/* Reap dead clients (crash/fault) and stale pending spawns. */
static void reap_check(void)
{
    tushi_proc_info_t procs[32];
    int64_t n = proc_list(procs, 32);
    if (n < 0)
        return;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!g_wins[i].used)
            continue;
        int alive = 0;
        for (int64_t j = 0; j < n; j++)
            if (procs[j].pid == g_wins[i].pid &&
                procs[j].state != 5 /* zombie */)
                alive = 1;
        if (!alive) {
            printf("WINDOW-DEAD %s pid=%d\n", g_wins[i].title,
                   (int)g_wins[i].pid);
            int wl = g_wins[i].is_wayland ? g_wins[i].wl_client : -1;
            window_remove(i, 1);
            if (wl >= 0 && g_wl[wl].used)
                wl_client_drop(&g_wl[wl], "dead");
        }
    }
    for (int i = 0; i < MAX_WL_CLIENTS; i++) {
        if (!g_wl[i].used || g_wl[i].win >= 0)
            continue;
        int alive = 0;
        for (int64_t j = 0; j < n; j++)
            if (procs[j].pid == g_wl[i].pid && procs[j].state != 5)
                alive = 1;
        if (!alive)
            wl_client_drop(&g_wl[i], "dead-nowin");
    }
    for (int i = 0; i < MAX_PENDING; i++) {
        if (!g_pending[i].pid)
            continue;
        int32_t st;
        if (wait_nohang(g_pending[i].pid, &st) != 0)
            g_pending[i].pid = 0; /* exited before opening a window */
    }
}

/* ---------------- Wayland subset host (track F) ----------------
 * The protocol engine lives in compositor/wayland_server.c; this
 * hook only translates between the desktop WM and wl actions.
 * Clients connect over a real AF_UNIX socket to the kernel-owned
 * wayland-0 listener; the kernel bridge fragments the stream
 * over this mailbox (wl_fragment_t, docs/WAYLAND.md). */
static void wl_host_send(void *user, const uint8_t *data,
                         uint32_t len)
{
    wl_client_t *c = user;
    uint32_t done = 0;
    while (done < len) {
        wl_fragment_t frag;
        memset(&frag, 0, sizeof(frag));
        frag.magic = WL_FRAG_MAGIC;
        frag.shm_id = -1;
        uint32_t chunk = len - done;
        if (chunk > WL_FRAG_DATA_MAX)
            chunk = WL_FRAG_DATA_MAX;
        frag.len = chunk;
        memcpy(frag.data, data + done, chunk);
        int sent = 0;
        for (int i = 0; i < 50 && !sent; i++) {
            if (ipc_trysend(c->pid, &frag, sizeof(frag)) >= 0)
                sent = 1;
            else
                sleep_ticks(1);
        }
        if (!sent)
            return; /* client socket rx full/dead: drop, reap later */
        done += chunk;
    }
}

/* Wire bytes carrying one fd: the token rides the first
 * fragment (kernel queues the ancillary fd before the bytes). */
static void wl_host_send_fd(void *user, const uint8_t *data,
                            uint32_t len, int kind, int64_t token)
{
    wl_client_t *c = user;
    uint32_t done = 0;
    int first = 1;
    while (done < len) {
        wl_fragment_t frag;
        memset(&frag, 0, sizeof(frag));
        frag.magic = WL_FRAG_MAGIC;
        frag.shm_id = -1;
        if (first) {
            frag.flags = kind == WL_FD_PIPE
                             ? WL_FRAG_FLAG_FD_PIPE
                             : WL_FRAG_FLAG_FD_SHM;
            frag.shm_id = (int32_t)token;
        }
        uint32_t chunk = len - done;
        if (chunk > WL_FRAG_DATA_MAX)
            chunk = WL_FRAG_DATA_MAX;
        frag.len = chunk;
        memcpy(frag.data, data + done, chunk);
        int sent = 0;
        for (int i = 0; i < 50 && !sent; i++) {
            if (ipc_trysend(c->pid, &frag, sizeof(frag)) >= 0)
                sent = 1;
            else
                sleep_ticks(1);
        }
        if (!sent)
            return; /* fd token leaks bounded, reap later */
        first = 0;
        done += chunk;
    }
    if (kind == WL_FD_SHM && c->keymap_addr) {
        /* Kernel holds a grant reference now; drop our mapping
         * so the shm quota slot frees when the client unmaps. */
        shm_unmap(c->keymap_addr);
        c->keymap_addr = NULL;
    }
}
static int wl_host_keymap_fd(void *user, const char *text,
                             uint32_t len, int64_t *token_out)
{
    wl_client_t *c = user;
    if (c->keymap_addr) {
        shm_unmap(c->keymap_addr);
        c->keymap_addr = NULL;
    }
    tushi_shm_info_t info;
    if (shm_create(len, &info) < 0)
        return -1;
    memcpy((void *)(uintptr_t)info.addr, text, len);
    c->keymap_addr = (void *)(uintptr_t)info.addr;
    *token_out = info.id;
    return 0;
}
/* Clipboard relay: selection is broadcast to every connected
 * client (no focus gating in this subset, declared). */
static void wl_host_selection_changed(void *user,
                                      const char *const *mimes,
                                      int n_mimes)
{
    wl_client_t *c = user;
    int idx = (int)(c - g_wl);
    if (n_mimes > 0) {
        if (g_wl_sel_owner >= 0 && g_wl_sel_owner != idx &&
            g_wl[g_wl_sel_owner].used && g_wl[g_wl_sel_owner].srv)
            wl_server_selection_cancelled(
                g_wl[g_wl_sel_owner].srv);
        g_wl_sel_owner = idx;
        for (int i = 0; i < MAX_WL_CLIENTS; i++)
            if (i != idx && g_wl[i].used && g_wl[i].srv)
                wl_server_remote_selection(g_wl[i].srv, mimes,
                                           n_mimes);
    } else if (g_wl_sel_owner == idx) {
        g_wl_sel_owner = -1;
        for (int i = 0; i < MAX_WL_CLIENTS; i++)
            if (i != idx && g_wl[i].used && g_wl[i].srv)
                wl_server_remote_selection(g_wl[i].srv, NULL, 0);
    }
}
static int wl_host_selection_receive(void *user, const char *mime,
                                     int kind, int64_t token)
{
    wl_client_t *c = user;
    int owner = g_wl_sel_owner;
    if (owner < 0 || !g_wl[owner].used || !g_wl[owner].srv ||
        &g_wl[owner] == c) {
        /* Owner gone: release the pipe write end so the
         * receiver reads EOF (empty clipboard), not a hang. */
        wl_fragment_t frag;
        memset(&frag, 0, sizeof(frag));
        frag.magic = WL_FRAG_MAGIC;
        frag.flags = WL_FRAG_FLAG_FD_PIPE | WL_FRAG_FLAG_CLOSE;
        frag.shm_id = (int32_t)token;
        ipc_trysend(c->pid, &frag, sizeof(frag));
        return 0;
    }
    wl_server_selection_send(g_wl[owner].srv, mime, kind, token);
    return 0;
}

static int wl_map_buffer(wl_client_t *c, int64_t shm_id,
                         uint32_t offset, int32_t bw, int32_t bh,
                         int32_t stride, void **addr_out,
                         gfx_surface_t *surf_out)
{
    if (bw < 1 || bh < 1 || bw > (int32_t)g_fb.width ||
        bh > (int32_t)g_fb.height || stride < bw)
        return -1;
    tushi_shm_info_t shm;
    if (shm_map_for(shm_id, c->pid, &shm) < 0)
        return -1;
    uint64_t need = (uint64_t)offset +
                    (uint64_t)(uint32_t)stride * 4 *
                        (uint32_t)(bh - 1) +
                    (uint64_t)(uint32_t)bw * 4;
    if (need > shm.size) {
        shm_unmap((void *)(uintptr_t)shm.addr);
        return -1;
    }
    *addr_out = (void *)(uintptr_t)shm.addr;
    surf_out->pixels =
        (uint32_t *)(uintptr_t)(shm.addr + offset);
    surf_out->w = bw;
    surf_out->h = bh;
    surf_out->stride = stride;
    return 0;
}
static int wl_map_surface(wl_client_t *c, window_t *w,
                          const wl_action_t *act)
{
    if (act->w < 16 || act->h < 16)
        return -1;
    void *addr = NULL, *sub_addr = NULL;
    gfx_surface_t surf, sub_surf;
    if (wl_map_buffer(c, act->shm_id, act->offset, act->w, act->h,
                      act->stride, &addr, &surf) != 0)
        return -1;
    if (act->has_sub &&
        wl_map_buffer(c, act->sub_shm_id, act->sub_offset,
                      act->sub_w, act->sub_h, act->sub_stride,
                      &sub_addr, &sub_surf) != 0) {
        shm_unmap(addr);
        return -1;
    }
    if (w->shm_addr)
        shm_unmap(w->shm_addr);
    if (w->sub_shm_addr)
        shm_unmap(w->sub_shm_addr);
    w->shm_id = act->shm_id;
    w->shm_addr = addr;
    w->surface = surf;
    w->w = act->w;
    w->h = act->h;
    w->has_sub = act->has_sub;
    w->sub_shm_addr = sub_addr;
    if (act->has_sub) {
        w->sub_surface = sub_surf;
        w->sub_x = act->sub_x;
        w->sub_y = act->sub_y;
    }
    return 0;
}

static int wl_host_action(void *user, const wl_action_t *act)
{
    wl_client_t *c = user;
    if (act->type == WL_ACT_TITLE) {
        memcpy(c->title, act->title, sizeof(c->title));
        c->title[sizeof(c->title) - 1] = '\0';
        if (c->win >= 0) {
            window_t *w = &g_wins[c->win];
            memcpy(w->title, act->title, sizeof(w->title));
            w->title[sizeof(w->title) - 1] = '\0';
            dirty_window(w);
        }
        return 0;
    }
    if (act->type == WL_ACT_UNMAP) {
        if (c->win >= 0) {
            /* One write for the pair: back-to-back printfs are
             * separate serial bursts and lost marker bytes
             * under chardev back-pressure (CI 51883857316). */
            printf("WAYLAND-UNMAP %s\nWINDOW-CLOSED %s\n",
                   c->title, c->title);
            window_remove(c->win, 0);
            c->win = -1;
        }
        return 0;
    }
    if (act->type == WL_ACT_MAP) {
        if (c->win >= 0)
            return -1;
        int idx = -1;
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (!g_wins[i].used) {
                idx = i;
                break;
            }
        if (idx < 0)
            return -1;
        window_t *w = &g_wins[idx];
        memset(w, 0, sizeof(*w));
        w->used = 1;
        w->pid = c->pid;
        w->id = g_next_win_id++;
        w->is_wayland = 1;
        w->wl_client = (int)(c - g_wl);
        memcpy(w->title, c->title, sizeof(w->title));
        w->title[sizeof(w->title) - 1] = '\0';
        if (wl_map_surface(c, w, act) != 0) {
            memset(w, 0, sizeof(*w));
            return -1;
        }
        int cascade = (idx % 5) * 36;
        w->x = 120 + cascade;
        w->y = 70 + cascade;
        if (w->x + w->w > (int32_t)g_fb.width - 8)
            w->x = (int32_t)g_fb.width - w->w - 8;
        if (w->y + w->h + TITLE_H >
            (int32_t)g_fb.height - DOCK_H - 20)
            w->y = (int32_t)g_fb.height - DOCK_H - 20 - w->h -
                   TITLE_H;
        if (w->x < 4) w->x = 4;
        if (w->y < TOPBAR_H + 4) w->y = TOPBAR_H + 4;
        c->win = idx;
        c->present_pending = 1;
        z_raise(idx);
        set_focus(idx);
        dirty_window(w);
        printf("WINDOW-OPEN %s pid=%d %dx%d\n"
               "WAYLAND-WINDOW-OPEN %s %dx%d\n", w->title,
               (int)c->pid, (int)w->w, (int)w->h, w->title,
               (int)w->w, (int)w->h);
        return 0;
    }
    if (act->type == WL_ACT_MAXIMIZE) {
        if (c->win < 0)
            return 0; /* before map: ignored, declared */
        window_t *w = &g_wins[c->win];
        if ((act->w && !w->maximized) ||
            (!act->w && w->maximized))
            toggle_maximize(c->win);
        return 0;
    }
    if (act->type == WL_ACT_PRESENT) {
        if (c->win < 0)
            return -1;
        window_t *w = &g_wins[c->win];
        if (wl_map_surface(c, w, act) != 0)
            return -1;
        c->present_pending = 1;
        dirty_window(w);
        return 0;
    }
    return -1;
}

static wl_client_t *wl_client_by_pid(int64_t pid)
{
    for (int i = 0; i < MAX_WL_CLIENTS; i++)
        if (g_wl[i].used && g_wl[i].pid == pid)
            return &g_wl[i];
    return NULL;
}
static void wl_client_drop(wl_client_t *c, const char *why)
{
    printf("WAYLAND-CLIENT-DROP pid=%d %s\n", (int)c->pid, why);
    if (g_wl_sel_owner == (int)(c - g_wl)) {
        g_wl_sel_owner = -1;
        for (int i = 0; i < MAX_WL_CLIENTS; i++)
            if (&g_wl[i] != c && g_wl[i].used && g_wl[i].srv)
                wl_server_remote_selection(g_wl[i].srv, NULL, 0);
    }
    if (c->keymap_addr) {
        shm_unmap(c->keymap_addr);
        c->keymap_addr = NULL;
    }
    if (c->win >= 0) {
        printf("WINDOW-CLOSED %s\n", g_wins[c->win].title);
        window_remove(c->win, 0);
        c->win = -1;
    }
    free(c->srv);
    memset(c, 0, sizeof(*c));
    c->win = -1;
}
static void wl_on_fragment(int64_t pid, const wl_fragment_t *frag)
{
    wl_client_t *c = wl_client_by_pid(pid);
    if (!c) {
        if (frag->flags & WL_FRAG_FLAG_CLOSE)
            return;
        for (int i = 0; i < MAX_WL_CLIENTS; i++)
            if (!g_wl[i].used) {
                c = &g_wl[i];
                break;
            }
        if (!c)
            return;
        memset(c, 0, sizeof(*c));
        c->used = 1;
        c->pid = pid;
        c->win = -1;
        c->srv = malloc(sizeof(wl_server_t));
        if (!c->srv) {
            memset(c, 0, sizeof(*c));
            c->win = -1;
            return;
        }
        wl_host_t host = {
            .user = c, .send = wl_host_send,
            .send_fd = wl_host_send_fd, .action = wl_host_action,
            .keymap_fd = wl_host_keymap_fd,
            .selection_changed = wl_host_selection_changed,
            .selection_receive = wl_host_selection_receive};
        wl_server_init(c->srv, &host);
        wl_server_set_default_size(c->srv, 480, 320);
        wl_server_set_output_size(c->srv, (int32_t)g_fb.width,
                                  (int32_t)g_fb.height);
        printf("WAYLAND-CLIENT-CONNECT pid=%d\n", (int)pid);
    }
    if (frag->flags & WL_FRAG_FLAG_FD_PIPE)
        wl_server_feed_fd_kind(c->srv, frag->shm_id, WL_FD_PIPE);
    else if (frag->shm_id >= 0)
        wl_server_feed_fd(c->srv, frag->shm_id);
    if (frag->len > 0 && frag->len <= WL_FRAG_DATA_MAX)
        wl_server_feed(c->srv, frag->data, frag->len);
    if (frag->flags & WL_FRAG_FLAG_CLOSE) {
        wl_client_drop(c, "close");
        return;
    }
    if (wl_server_dead(c->srv)) {
        printf("WAYLAND-PROTOCOL-ERROR pid=%d obj=%u code=%u %s\n",
               (int)pid, c->srv->err_object, c->srv->err_code,
               wl_server_last_error(c->srv));
        wl_client_drop(c, "protocol-error");
    }
}
/* Tushi key code -> evdev keycode (wl_keyboard.key). */
static uint32_t wl_evdev_key(int32_t code)
{
    if (code >= 'a' && code <= 'z') {
        static const uint8_t map[26] = {
            30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
            49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44
        };
        return map[code - 'a'];
    }
    if (code >= 'A' && code <= 'Z')
        return wl_evdev_key(code - 'A' + 'a');
    if (code >= '1' && code <= '9')
        return (uint32_t)(code - '1' + 2);
    switch (code) {
    case '0': return 11;
    case ' ': return 57;
    case 13: return 28;  /* KEY_ENTER */
    case 27: return 1;   /* KEY_ESC */
    case 8: return 14;   /* KEY_BACKSPACE */
    case 9: return 15;   /* KEY_TAB */
    case 1001: return 103; /* KEY_UP */
    case 1002: return 108; /* KEY_DOWN */
    case 1003: return 105; /* KEY_LEFT */
    case 1004: return 106; /* KEY_RIGHT */
    case 1005: return 102; /* KEY_HOME */
    case 1007: return 111; /* KEY_DELETE */
    default:
        if (code >= 1011 && code <= 1020) /* F1..F10 */
            return (uint32_t)(code - 1011 + 59);
        return 0;
    }
}
static void wl_forward_key(window_t *w, const tushi_input_event_t *ev)
{
    wl_client_t *c = &g_wl[w->wl_client];
    uint32_t time_ms = (uint32_t)(ticks() * 10);
    uint32_t mods = 0;
    if (ev->mods & TUSHI_MOD_SHIFT) mods |= 1;
    if (ev->mods & TUSHI_MOD_CAPS) mods |= 2;
    if (ev->mods & TUSHI_MOD_CTRL) mods |= 4;
    if (ev->mods & TUSHI_MOD_ALT) mods |= 8;
    wl_server_keyboard_modifiers(c->srv, mods, 0, 0, 0);
    uint32_t code = wl_evdev_key(ev->code);
    if (code)
        wl_server_keyboard_key(c->srv, code,
                               ev->type == TUSHI_EV_KEY_DOWN,
                               time_ms);
}

static void wl_focus_changed(window_t *w, int focused)
{
    if (w->wl_client < 0)
        return;
    wl_client_t *c = &g_wl[w->wl_client];
    if (!c->used || !c->srv)
        return;
    uint32_t time_ms = (uint32_t)(ticks() * 10);
    if (focused) {
        wl_server_keyboard_enter(c->srv, time_ms);
        wl_server_pointer_enter(c->srv, g_mouse_x - w->x,
                                g_mouse_y - (w->y + TITLE_H),
                                time_ms);
        c->pointer_inside = 1;
    } else {
        wl_server_keyboard_leave(c->srv, time_ms);
        wl_server_pointer_leave(c->srv, time_ms);
        c->pointer_inside = 0;
    }
}

/* ---------------- input ---------------- */

static int win_at(int32_t x, int32_t y)
{
    for (int zi = g_nz - 1; zi >= 0; zi--) {
        window_t *w = &g_wins[g_z[zi]];
        if (!w->used || w->minimized)
            continue;
        if (x >= w->x && x < w->x + w->w &&
            y >= w->y && y < w->y + w->h + TITLE_H)
            return g_z[zi];
    }
    return -1;
}

static void forward_mouse(window_t *w, int32_t x, int32_t y,
                          uint32_t buttons, int32_t kind)
{
    if (w->is_wayland && w->wl_client >= 0) {
        wl_client_t *c = &g_wl[w->wl_client];
        if (!c->used || !c->srv)
            return;
        uint32_t time_ms = (uint32_t)(ticks() * 10);
        int32_t lx = x - w->x;
        int32_t ly = y - (w->y + TITLE_H);
        if (!c->pointer_inside) {
            wl_server_pointer_enter(c->srv, lx, ly, time_ms);
            c->pointer_inside = 1;
        }
        if (kind == 0)
            wl_server_pointer_motion(c->srv, lx, ly, time_ms);
        else
            wl_server_pointer_button(c->srv, 0x110 /* BTN_LEFT */,
                                     kind == 1, time_ms);
        return;
    }
    tushi_gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_EVENT_MOUSE;
    m.a = x - w->x;
    m.b = y - (w->y + TITLE_H);
    m.c = (int32_t)buttons;
    m.d = kind;
    send_msg(w->pid, &m);
}

static void request_resize(window_t *w, int32_t nw, int32_t nh)
{
    if (nw < 240) nw = 240;
    if (nh < 160) nh = 160;
    int32_t maxw = (int32_t)g_fb.width - 16;
    int32_t maxh = (int32_t)g_fb.height - TOPBAR_H - DOCK_H - 32 -
                   TITLE_H;
    if (nw > maxw) nw = maxw;
    if (nh > maxh) nh = maxh;
    if (nw == w->w && nh == w->h)
        return;
    if (w->is_wayland && w->wl_client >= 0) {
        /* xdg configure; geometry adopted when the client commits
         * a buffer of the new size (WL_ACT_PRESENT). */
        wl_client_t *c = &g_wl[w->wl_client];
        if (c->used && c->srv) {
            uint32_t states = 1u << 4; /* activated */
            if (w->maximized)
                states |= 1u << 1;
            if (g_drag_mode == 2 &&
                g_drag_win == (int)(w - g_wins))
                states |= 1u << 3; /* resizing */
            wl_server_configure_states(c->srv, nw, nh, states);
        }
        dirty_all();
        return;
    }
    tushi_gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_RESIZE;
    m.a = nw;
    m.b = nh;
    send_msg(w->pid, &m);
    /* Optimistically adopt geometry; surface follows via SURFACE.
     * Until then the old surface is blitted at its own size. */
    dirty_all();
}

static void toggle_maximize(int idx)
{
    window_t *w = &g_wins[idx];
    if (!w->maximized) {
        w->prev_x = w->x; w->prev_y = w->y;
        w->prev_w = w->w; w->prev_h = w->h;
        w->maximized = 1;
        w->x = 8;
        w->y = TOPBAR_H + 8;
        request_resize(w, (int32_t)g_fb.width - 16,
                       (int32_t)g_fb.height - TOPBAR_H - DOCK_H - 32 -
                           TITLE_H);
    } else {
        w->maximized = 0;
        w->x = w->prev_x;
        w->y = w->prev_y;
        request_resize(w, w->prev_w, w->prev_h);
    }
    dirty_all();
}

static void on_mouse_button(int32_t x, int32_t y, int32_t button,
                            int down)
{
    if (button != 0)
        return; /* left button drives the WM in M7 */
    if (down)
        printf("MOUSE-CLICK x=%d y=%d\n", (int)x, (int)y);
    if (!down) {
        if (g_drag_mode == 1 && g_drag_win >= 0) {
            window_t *w = &g_wins[g_drag_win];
            int32_t moved = (x - g_drag_start_x) < 0
                                ? g_drag_start_x - x
                                : x - g_drag_start_x;
            moved += (y - g_drag_start_y) < 0 ? g_drag_start_y - y
                                              : y - g_drag_start_y;
            if (moved > 8)
                printf("WM-DRAG-OK %s x=%d y=%d\n", w->title,
                       (int)w->x, (int)w->y);
            /* Snap to left/right half at screen edges. */
            if (x <= 2 || x >= (int32_t)g_fb.width - 3) {
                int32_t half = (int32_t)g_fb.width / 2 - 12;
                w->x = x <= 2 ? 8 : (int32_t)g_fb.width / 2 + 4;
                w->y = TOPBAR_H + 8;
                request_resize(w, half,
                               (int32_t)g_fb.height - TOPBAR_H -
                                   DOCK_H - 32 - TITLE_H);
                printf("WM-SNAP-OK %s\n", w->title);
            }
        }
        if (g_drag_win >= 0 && g_wins[g_drag_win].used &&
            g_drag_mode == 0)
            forward_mouse(&g_wins[g_drag_win], x, y, g_buttons, 2);
        g_drag_mode = 0;
        g_drag_win = -1;
        dirty_all();
        return;
    }
    /* Dock click? */
    gfx_rect_t d = dock_rect();
    if (gfx_rect_contains(d, x, y)) {
        for (int i = 0; i < N_APPS; i++) {
            gfx_rect_t r = dock_icon_rect(i);
            r.y -= 8;
            r.h += 16;
            if (gfx_rect_contains(r, x, y)) {
                printf("DOCK-CLICK %s\n", g_apps[i].name);
                launch_app(&g_apps[i]);
                return;
            }
        }
        return;
    }
    /* Top bar theme button? */
    if (y < TOPBAR_H) {
        char hh[3], mm[3], dd[3], mo[3];
        fmt2(hh, g_clock.hour); fmt2(mm, g_clock.minute);
        fmt2(dd, g_clock.day); fmt2(mo, g_clock.month);
        int32_t cw = gfx_text_width("00:00  00/00", 2);
        int32_t tx = (int32_t)g_fb.width - cw - 52;
        if (x > tx - 14 && x < tx + 14)
            apply_theme(!g_dark, 1);
        return;
    }
    int idx = win_at(x, y);
    if (idx < 0)
        return;
    window_t *w = &g_wins[idx];
    set_focus(idx);
    if (y < w->y + TITLE_H) {
        /* Window buttons */
        for (int i = 0; i < 3; i++) {
            int32_t cx = w->x + 20 + i * 24;
            int32_t cy = w->y + TITLE_H / 2;
            int32_t dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= 100) {
                if (i == 0) {
                    printf("WINDOW-CLOSE-REQ %s\n", w->title);
                    if (w->is_wayland && w->wl_client >= 0 &&
                        g_wl[w->wl_client].used)
                        wl_server_close_request(
                            g_wl[w->wl_client].srv);
                    else
                        send_simple(w, GUI_CLOSE_REQ, 0);
                } else if (i == 1) {
                    w->minimized = 1;
                    printf("WINDOW-MINIMIZE %s\n", w->title);
                    g_focus = -1;
                    for (int zi = g_nz - 1; zi >= 0; zi--)
                        if (!g_wins[g_z[zi]].minimized) {
                            set_focus(g_z[zi]);
                            break;
                        }
                    dirty_all();
                } else {
                    toggle_maximize(idx);
                }
                return;
            }
        }
        /* Titlebar drag */
        g_drag_win = idx;
        g_drag_mode = 1;
        g_drag_dx = x - w->x;
        g_drag_dy = y - w->y;
        g_drag_start_x = x;
        g_drag_start_y = y;
        return;
    }
    /* Resize grip (bottom-right 18px) */
    if (x > w->x + w->w - 18 && y > w->y + w->h + TITLE_H - 18) {
        g_drag_win = idx;
        g_drag_mode = 2;
        g_drag_start_x = x;
        g_drag_start_y = y;
        return;
    }
    g_drag_win = idx; /* content press: forward release here too */
    g_drag_mode = 0;
    forward_mouse(w, x, y, g_buttons, 1);
}

static void on_mouse_move(int32_t x, int32_t y)
{
    gfx_rect_t cur = {g_mouse_x - 2, g_mouse_y - 2, 20, 22};
    dirty_add(cur);
    g_mouse_x = x;
    g_mouse_y = y;
    cur.x = x - 2;
    cur.y = y - 2;
    dirty_add(cur);
    /* Dock hover */
    int hover = -1;
    gfx_rect_t d = dock_rect();
    if (gfx_rect_contains(d, x, y))
        for (int i = 0; i < N_APPS; i++) {
            gfx_rect_t r = dock_icon_rect(i);
            r.y -= 8;
            r.h += 16;
            if (gfx_rect_contains(r, x, y))
                hover = i;
        }
    if (hover != g_hover_dock) {
        g_hover_dock = hover;
        gfx_rect_t dr = dock_rect();
        dr.y -= 44;
        dr.h += 44;
        dirty_add(dr);
    }
    if (g_drag_mode == 1 && g_drag_win >= 0) {
        window_t *w = &g_wins[g_drag_win];
        dirty_window(w);
        w->x = x - g_drag_dx;
        w->y = y - g_drag_dy;
        if (w->y < TOPBAR_H + 2) w->y = TOPBAR_H + 2;
        if (w->x < -w->w + 80) w->x = -w->w + 80;
        if (w->x > (int32_t)g_fb.width - 80)
            w->x = (int32_t)g_fb.width - 80;
        dirty_window(w);
        return;
    }
    if (g_drag_mode == 2 && g_drag_win >= 0) {
        window_t *w = &g_wins[g_drag_win];
        request_resize(w, x - w->x, y - (w->y + TITLE_H));
        return;
    }
    /* Forward moves only to the focused window (or while a button
     * is held): flooding every window under the cursor fills the
     * 8-message client mailboxes and drops critical events. */
    int idx = win_at(x, y);
    if (idx >= 0 && (idx == g_focus || g_buttons)) {
        window_t *w = &g_wins[idx];
        if (y >= w->y + TITLE_H)
            forward_mouse(w, x, y, g_buttons, 0);
    }
}

static void on_key(const tushi_input_event_t *ev)
{
    if (ev->type == TUSHI_EV_KEY_UP) {
        /* Native clients only ever got key-down; Wayland gets
         * wl_keyboard.key state 0 too. */
        if (g_focus >= 0 && g_wins[g_focus].used &&
            g_wins[g_focus].is_wayland)
            wl_forward_key(&g_wins[g_focus], ev);
        return;
    }
    if (ev->type != TUSHI_EV_KEY_DOWN)
        return;
    if (ev->code == TUSHI_KEY_F1 + 1) { /* F2: theme toggle */
        apply_theme(!g_dark, 1);
        return;
    }
    if (ev->code == TUSHI_KEY_TAB && (ev->mods & TUSHI_MOD_ALT)) {
        /* Alt+Tab: cycle focus to next visible window. */
        for (int k = 1; k <= g_nz; k++) {
            int zi = 0;
            for (int i = 0; i < g_nz; i++)
                if (g_z[i] == g_focus)
                    zi = i;
            int cand = g_z[(zi + g_nz - k % (g_nz ? g_nz : 1)) %
                           (g_nz ? g_nz : 1)];
            if (g_nz && !g_wins[cand].minimized && cand != g_focus) {
                set_focus(cand);
                printf("WM-TAB-OK %s\n", g_wins[cand].title);
                break;
            }
        }
        return;
    }
    if (g_focus >= 0 && g_wins[g_focus].used &&
        g_wins[g_focus].is_wayland) {
        wl_forward_key(&g_wins[g_focus], ev);
        return;
    }
    if (g_focus >= 0 && g_wins[g_focus].used) {
        tushi_gui_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = GUI_EVENT_KEY;
        m.a = ev->code;
        m.b = 1;
        m.c = (int32_t)ev->mods;
        send_msg(g_wins[g_focus].pid, &m);
    }
}

/* ---------------- main loop ---------------- */

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (fb_claim(&g_fb) < 0) {
        printf("DESKTOP-FAIL fb claim\n");
        return 1;
    }
    int32_t W = (int32_t)g_fb.width, H = (int32_t)g_fb.height;
    g_back.pixels = malloc((size_t)W * H * 4);
    g_wall.pixels = malloc((size_t)W * H * 4);
    if (!g_back.pixels || !g_wall.pixels) {
        printf("DESKTOP-FAIL backbuffer\n");
        return 1;
    }
    g_back.w = g_wall.w = W;
    g_back.h = g_wall.h = H;
    g_back.stride = g_wall.stride = W;
    g_mouse_x = W / 2;
    g_mouse_y = H / 2;
    load_config();
    render_wallpaper();
    time_now(&g_clock);
    g_dirty.w = 0;
    g_dirty.h = 0;
    dirty_all();

    /* Frame cost: composite+present a few full frames, honest ticks. */
    uint64_t t0 = (uint64_t)ticks();
    for (int i = 0; i < 5; i++) {
        composite();
        dirty_all();
        present();
    }
    uint64_t frame_ticks = ((uint64_t)ticks() - t0);
    printf("GFX-OK %dx%d frame_ticks_x10=%d\n", (int)W, (int)H,
           (int)(frame_ticks * 2)); /* per frame, tenths of a tick */
    printf("DESKTOP-OK theme=%s\n", g_dark ? "dark" : "light");

    /* Autostart the first two dock apps (Welcome + Explorer/Demo). */
    launch_app(&g_apps[0]);
    if (N_APPS > 1)
        launch_app(&g_apps[1]);

    for (;;) {
        int did_work = 0;
        /* Client messages (drain up to 16 per iteration). */
        for (int i = 0; i < 16; i++) {
            tushi_ipc_msg_t im;
            int64_t sender = ipc_recv_timeout(&im, 0);
            if (sender <= 0)
                break;
            did_work = 1;
            uint32_t magic = 0;
            if (im.len >= 4)
                memcpy(&magic, im.data, 4);
            if (im.len == sizeof(wl_fragment_t) &&
                magic == WL_FRAG_MAGIC)
                wl_on_fragment(sender,
                               (const wl_fragment_t *)im.data);
            else if (im.len >= sizeof(tushi_gui_msg_t))
                on_client_msg(sender,
                              (const tushi_gui_msg_t *)im.data);
        }
        /* Input events. */
        for (int i = 0; i < 32; i++) {
            tushi_input_event_t ev;
            int64_t rc = input_read(&ev, did_work ? 0 : 4);
            if (rc <= 0)
                break;
            did_work = 1;
            if (!g_input_announced) {
                g_input_announced = 1;
                printf("INPUT-OK\n");
            }
            if (ev.type == TUSHI_EV_MOUSE_MOVE) {
                g_buttons = ev.buttons;
                on_mouse_move(ev.x, ev.y);
            } else if (ev.type == TUSHI_EV_MOUSE_BUTTON) {
                int down = (ev.buttons & (1u << ev.code)) != 0;
                g_buttons = ev.buttons;
                g_mouse_x = ev.x;
                g_mouse_y = ev.y;
                on_mouse_button(ev.x, ev.y, ev.code, down);
                dirty_all();
            } else {
                on_key(&ev);
            }
        }
        uint64_t now = (uint64_t)ticks();
        if (now - g_last_clock_check >= 50) {
            g_last_clock_check = now;
            tushi_time_t tm;
            if (time_now(&tm) >= 0 &&
                (tm.minute != g_clock.minute ||
                 tm.hour != g_clock.hour)) {
                g_clock = tm;
                gfx_rect_t top = {0, 0, W, TOPBAR_H};
                dirty_add(top);
            }
            if (g_toast[0] && now >= g_toast_until) {
                g_toast[0] = '\0';
                dirty_all();
            }
        }
        if (now - g_last_reap_check >= 20) {
            g_last_reap_check = now;
            /* Drain BYE messages that arrived during the input
             * phase first, so a clean exit is WINDOW-CLOSED,
             * not a spurious WINDOW-DEAD (M11 fase 6). */
            for (int i = 0; i < 16; i++) {
                tushi_ipc_msg_t im;
                int64_t sender = ipc_recv_timeout(&im, 0);
                if (sender <= 0)
                    break;
                uint32_t magic = 0;
                if (im.len >= 4)
                    memcpy(&magic, im.data, 4);
                if (im.len == sizeof(wl_fragment_t) &&
                    magic == WL_FRAG_MAGIC)
                    wl_on_fragment(sender,
                                   (const wl_fragment_t *)im.data);
                else if (im.len >= sizeof(tushi_gui_msg_t))
                    on_client_msg(sender,
                                  (const tushi_gui_msg_t *)im.data);
            }
            reap_check();
        }
        if (g_dirty.w > 0 && g_dirty.h > 0) {
            composite();
            present();
            /* Wayland frame callbacks + buffer release after the
             * real present. */
            for (int i = 0; i < MAX_WL_CLIENTS; i++)
                if (g_wl[i].used && g_wl[i].present_pending) {
                    g_wl[i].present_pending = 0;
                    wl_server_presented(g_wl[i].srv,
                                        (uint32_t)(now * 10));
                }
        }
        if (now - g_last_wl_ping >= 500) {
            g_last_wl_ping = now;
            for (int i = 0; i < MAX_WL_CLIENTS; i++)
                if (g_wl[i].used && g_wl[i].srv)
                    wl_server_ping(g_wl[i].srv);
        }
        if (!did_work)
            sleep_ticks(1);
    }
    return 0;
}

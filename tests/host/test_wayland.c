/* Host tests for the Wayland subset server (compositor/).
 * A raw-protocol client in-process: same wire bytes a real
 * libwayland client would send for this subset. ASan/UBSan. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "wayland.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* ---- host side capture ---- */
static uint8_t g_out[65536];
static uint32_t g_out_len;
static wl_action_t g_actions[32];
static int g_n_actions;
static void host_send(void *user, const uint8_t *data, uint32_t len)
{
    (void)user;
    memcpy(g_out + g_out_len, data, len);
    g_out_len += len;
}
static int host_action(void *user, const wl_action_t *act)
{
    (void)user;
    g_actions[g_n_actions++] = *act;
    return 0;
}

/* ---- raw client message builder ---- */
typedef struct {
    uint8_t buf[1024];
    uint32_t len;
} msg_t;
static void m_begin(msg_t *m, uint32_t id, uint16_t opcode)
{
    m->len = 8;
    memcpy(m->buf, &id, 4);
    uint32_t hdr2 = opcode;
    memcpy(m->buf + 4, &hdr2, 4);
}
static void m_u32(msg_t *m, uint32_t v)
{
    memcpy(m->buf + m->len, &v, 4);
    m->len += 4;
}
static void m_string(msg_t *m, const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    m_u32(m, n);
    uint32_t padded = (n + 3) & ~3u;
    memset(m->buf + m->len, 0, padded);
    memcpy(m->buf + m->len, s, n);
    m->len += padded;
}
static void m_send(wl_server_t *s, msg_t *m)
{
    uint32_t hdr2 = (m->len << 16) | (m->buf[4] | (m->buf[5] << 8));
    memcpy(m->buf + 4, &hdr2, 4);
    wl_server_feed(s, m->buf, m->len);
}

/* ---- event scanner over captured server output ---- */
typedef struct {
    uint32_t id;
    uint16_t opcode;
    const uint8_t *args;
    uint32_t args_len;
} event_t;
static int scan_events(event_t *evs, int max)
{
    int n = 0;
    uint32_t off = 0;
    while (off + 8 <= g_out_len && n < max) {
        uint32_t id, hdr2;
        memcpy(&id, g_out + off, 4);
        memcpy(&hdr2, g_out + off + 4, 4);
        uint32_t size = hdr2 >> 16;
        if (size < 8 || off + size > g_out_len)
            break;
        evs[n].id = id;
        evs[n].opcode = (uint16_t)hdr2;
        evs[n].args = g_out + off + 8;
        evs[n].args_len = size - 8;
        n++;
        off += size;
    }
    return n;
}
static uint32_t arg_u32(const event_t *e, int idx)
{
    uint32_t v = 0;
    if ((uint32_t)(idx * 4 + 4) <= e->args_len)
        memcpy(&v, e->args + idx * 4, 4);
    return v;
}
static const event_t *find_ev(const event_t *evs, int n, uint32_t id,
                              uint16_t opcode)
{
    for (int i = 0; i < n; i++)
        if (evs[i].id == id && evs[i].opcode == opcode)
            return &evs[i];
    return NULL;
}
static int count_ev(const event_t *evs, int n, uint32_t id,
                    uint16_t opcode)
{
    int c = 0;
    for (int i = 0; i < n; i++)
        if (evs[i].id == id && evs[i].opcode == opcode)
            c++;
    return c;
}

int main(void)
{
    wl_server_t srv;
    wl_host_t host = {NULL, host_send, host_action};
    wl_server_init(&srv, &host);
    wl_server_set_default_size(&srv, 480, 320);
    msg_t m;
    event_t evs[64];
    int n;

    /* get_registry -> 4 globals with real names/versions */
    m_begin(&m, 1, 1); m_u32(&m, 2); m_send(&srv, &m); /* registry=2 */
    n = scan_events(evs, 64);
    CHECK("registry-globals", count_ev(evs, n, 2, 0) == 4);
    const event_t *g = find_ev(evs, n, 2, 0);
    CHECK("registry-first", g && arg_u32(g, 0) == 1);

    /* bind wl_compositor(3), wl_shm(4), xdg_wm_base(5), wl_seat(6) */
    struct { uint32_t name; const char *iface; uint32_t ver, id; }
    binds[] = {
        {1, "wl_compositor", 4, 3},
        {2, "wl_shm", 1, 4},
        {3, "xdg_wm_base", 2, 5},
        {4, "wl_seat", 2, 6},
    };
    for (int i = 0; i < 4; i++) {
        m_begin(&m, 2, 0);
        m_u32(&m, binds[i].name);
        m_string(&m, binds[i].iface);
        m_u32(&m, binds[i].ver);
        m_u32(&m, binds[i].id);
        m_send(&srv, &m);
    }
    CHECK("bind-ok", !wl_server_dead(&srv));
    n = scan_events(evs, 64);
    CHECK("shm-formats", count_ev(evs, n, 4, 0) == 2);
    CHECK("seat-caps", find_ev(evs, n, 6, 0) &&
          arg_u32(find_ev(evs, n, 6, 0), 0) == 3);
    CHECK("seat-name", find_ev(evs, n, 6, 1) != NULL);

    /* sync -> callback done + delete_id */
    m_begin(&m, 1, 0); m_u32(&m, 7); m_send(&srv, &m);
    n = scan_events(evs, 64);
    CHECK("sync-done", find_ev(evs, n, 7, 0) != NULL);
    CHECK("sync-delete-id", find_ev(evs, n, 1, 1) != NULL);

    /* surface(8), xdg_surface(9), toplevel(10), title */
    m_begin(&m, 3, 0); m_u32(&m, 8); m_send(&srv, &m);
    m_begin(&m, 5, 1); m_u32(&m, 9); m_u32(&m, 8); m_send(&srv, &m);
    m_begin(&m, 9, 1); m_u32(&m, 10); m_send(&srv, &m);
    n = scan_events(evs, 64);
    const event_t *tc = find_ev(evs, n, 10, 0);
    CHECK("toplevel-configure", tc && arg_u32(tc, 0) == 480 &&
          arg_u32(tc, 1) == 320);
    const event_t *xc = find_ev(evs, n, 9, 0);
    CHECK("xdg-configure", xc != NULL);
    uint32_t serial = xc ? arg_u32(xc, 0) : 0;
    m_begin(&m, 10, 2); m_string(&m, "WaylandTest"); m_send(&srv, &m);
    CHECK("title-action", g_n_actions >= 1 &&
          g_actions[g_n_actions - 1].type == WL_ACT_TITLE &&
          strcmp(g_actions[g_n_actions - 1].title, "WaylandTest") == 0);

    /* title control bytes are sanitised (no marker forging) */
    m_begin(&m, 10, 2); m_string(&m, "Evil\nWINDOW-CLOSED x");
    m_send(&srv, &m);
    CHECK("title-sanitised", g_n_actions >= 1 &&
          g_actions[g_n_actions - 1].type == WL_ACT_TITLE &&
          strcmp(g_actions[g_n_actions - 1].title,
                 "Evil?WINDOW-CLOSED x") == 0);
    m_begin(&m, 10, 2); m_string(&m, "WaylandTest"); m_send(&srv, &m);

    /* pool(11) via fd queue (shm id 42), buffer(12) 480x320 */
    wl_server_feed_fd(&srv, 42);
    m_begin(&m, 4, 0); m_u32(&m, 11); m_u32(&m, 480 * 320 * 4);
    m_send(&srv, &m);
    m_begin(&m, 11, 0);
    m_u32(&m, 12); m_u32(&m, 0); m_u32(&m, 480); m_u32(&m, 320);
    m_u32(&m, 480 * 4); m_u32(&m, 1); /* XRGB8888 */
    m_send(&srv, &m);
    CHECK("pool-buffer-ok", !wl_server_dead(&srv));

    /* commit before ack -> protocol error (fresh server check) */
    {
        wl_server_t s2;
        uint32_t saved = g_out_len;
        wl_server_init(&s2, &host);
        /* minimal: registry+binds+surface+xdg+toplevel+pool+buf */
        m_begin(&m, 1, 1); m_u32(&m, 2); m_send(&s2, &m);
        for (int i = 0; i < 4; i++) {
            m_begin(&m, 2, 0); m_u32(&m, binds[i].name);
            m_string(&m, binds[i].iface); m_u32(&m, binds[i].ver);
            m_u32(&m, binds[i].id); m_send(&s2, &m);
        }
        m_begin(&m, 3, 0); m_u32(&m, 8); m_send(&s2, &m);
        m_begin(&m, 5, 1); m_u32(&m, 9); m_u32(&m, 8); m_send(&s2, &m);
        m_begin(&m, 9, 1); m_u32(&m, 10); m_send(&s2, &m);
        wl_server_feed_fd(&s2, 7);
        m_begin(&m, 4, 0); m_u32(&m, 11); m_u32(&m, 480 * 320 * 4);
        m_send(&s2, &m);
        m_begin(&m, 11, 0); m_u32(&m, 12); m_u32(&m, 0);
        m_u32(&m, 480); m_u32(&m, 320); m_u32(&m, 480 * 4);
        m_u32(&m, 1); m_send(&s2, &m);
        m_begin(&m, 8, 1); m_u32(&m, 12); m_u32(&m, 0); m_u32(&m, 0);
        m_send(&s2, &m);
        m_begin(&m, 8, 6); m_send(&s2, &m); /* commit, no ack */
        CHECK("commit-before-ack-error", wl_server_dead(&s2));
        g_out_len = saved;
    }

    /* ack, attach, damage, frame(13), commit -> MAP action */
    m_begin(&m, 9, 4); m_u32(&m, serial); m_send(&srv, &m);
    m_begin(&m, 8, 1); m_u32(&m, 12); m_u32(&m, 0); m_u32(&m, 0);
    m_send(&srv, &m);
    m_begin(&m, 8, 2); m_u32(&m, 0); m_u32(&m, 0);
    m_u32(&m, 480); m_u32(&m, 320); m_send(&srv, &m);
    m_begin(&m, 8, 3); m_u32(&m, 13); m_send(&srv, &m);
    int acts_before = g_n_actions;
    m_begin(&m, 8, 6); m_send(&srv, &m);
    CHECK("map-action", g_n_actions == acts_before + 1 &&
          g_actions[g_n_actions - 1].type == WL_ACT_MAP &&
          g_actions[g_n_actions - 1].w == 480 &&
          g_actions[g_n_actions - 1].h == 320 &&
          g_actions[g_n_actions - 1].stride == 480 &&
          g_actions[g_n_actions - 1].shm_id == 42 &&
          strcmp(g_actions[g_n_actions - 1].title, "WaylandTest") == 0);
    CHECK("mapped", wl_server_mapped(&srv));

    /* presented -> buffer release + frame done */
    wl_server_presented(&srv, 1234);
    n = scan_events(evs, 64);
    CHECK("buffer-release", find_ev(evs, n, 12, 0) != NULL);
    const event_t *fd = find_ev(evs, n, 13, 0);
    CHECK("frame-done", fd && arg_u32(fd, 0) == 1234);

    /* seat pointer(14)/keyboard(15) + input injection */
    m_begin(&m, 6, 0); m_u32(&m, 14); m_send(&srv, &m);
    m_begin(&m, 6, 1); m_u32(&m, 15); m_send(&srv, &m);
    wl_server_keyboard_enter(&srv, 2000);
    wl_server_keyboard_key(&srv, 30, 1, 2001); /* KEY_A */
    wl_server_keyboard_key(&srv, 30, 0, 2002);
    wl_server_pointer_enter(&srv, 10, 20, 2003);
    wl_server_pointer_motion(&srv, 11, 21, 2004);
    wl_server_pointer_button(&srv, 0x110, 1, 2005); /* BTN_LEFT */
    n = scan_events(evs, 64);
    const event_t *key = find_ev(evs, n, 15, 3);
    CHECK("keyboard-key", key && arg_u32(key, 2) == 30 &&
          arg_u32(key, 3) == 1);
    const event_t *btn = find_ev(evs, n, 14, 3);
    CHECK("pointer-button", btn && arg_u32(btn, 2) == 0x110);
    const event_t *mot = find_ev(evs, n, 14, 2);
    CHECK("pointer-motion-fixed", mot &&
          arg_u32(mot, 1) == (11u << 8) && arg_u32(mot, 2) == (21u << 8));

    /* ping/pong */
    m_begin(&m, 5, 2); m_u32(&m, 999); m_send(&srv, &m);
    wl_server_ping(&srv);
    n = scan_events(evs, 64);
    CHECK("ping", find_ev(evs, n, 5, 0) != NULL);
    CHECK("pong-ok", !wl_server_dead(&srv));

    /* resize configure -> ack -> new buffer commit -> PRESENT */
    wl_server_configure(&srv, 320, 240);
    n = scan_events(evs, 64);
    /* last xdg configure */
    const event_t *xc2 = NULL;
    for (int i = 0; i < n; i++)
        if (evs[i].id == 9 && evs[i].opcode == 0)
            xc2 = &evs[i];
    CHECK("resize-configure", xc2 && arg_u32(xc2, 0) != serial);
    m_begin(&m, 9, 4); m_u32(&m, xc2 ? arg_u32(xc2, 0) : 0);
    m_send(&srv, &m);
    wl_server_feed_fd(&srv, 43);
    m_begin(&m, 4, 0); m_u32(&m, 16); m_u32(&m, 320 * 240 * 4);
    m_send(&srv, &m);
    m_begin(&m, 16, 0); m_u32(&m, 17); m_u32(&m, 0);
    m_u32(&m, 320); m_u32(&m, 240); m_u32(&m, 320 * 4);
    m_u32(&m, 0); m_send(&srv, &m);
    m_begin(&m, 8, 1); m_u32(&m, 17); m_u32(&m, 0); m_u32(&m, 0);
    m_send(&srv, &m);
    acts_before = g_n_actions;
    m_begin(&m, 8, 6); m_send(&srv, &m);
    CHECK("present-resize", g_n_actions == acts_before + 1 &&
          g_actions[g_n_actions - 1].type == WL_ACT_PRESENT &&
          g_actions[g_n_actions - 1].w == 320 &&
          g_actions[g_n_actions - 1].shm_id == 43);
    wl_server_presented(&srv, 3000);

    /* close request + null attach unmap */
    wl_server_close_request(&srv);
    n = scan_events(evs, 64);
    CHECK("toplevel-close", find_ev(evs, n, 10, 1) != NULL);
    m_begin(&m, 8, 1); m_u32(&m, 0); m_u32(&m, 0); m_u32(&m, 0);
    m_send(&srv, &m);
    acts_before = g_n_actions;
    m_begin(&m, 8, 6); m_send(&srv, &m);
    CHECK("unmap", g_n_actions == acts_before + 1 &&
          g_actions[g_n_actions - 1].type == WL_ACT_UNMAP &&
          !wl_server_mapped(&srv));

    /* fragmented feed: byte at a time on a fresh server */
    {
        wl_server_t s3;
        wl_server_init(&s3, &host);
        m_begin(&m, 1, 1); m_u32(&m, 2);
        uint32_t hdr2 = (m.len << 16) | 1;
        memcpy(m.buf + 4, &hdr2, 4);
        for (uint32_t i = 0; i < m.len; i++)
            wl_server_feed(&s3, m.buf + i, 1);
        CHECK("fragmented-feed", !wl_server_dead(&s3));
        /* unknown object -> error + dead */
        m_begin(&m, 99, 0); m_send(&s3, &m);
        CHECK("unknown-object-error", wl_server_dead(&s3));
    }
    /* bad bind (unknown global) -> error */
    {
        wl_server_t s4;
        wl_server_init(&s4, &host);
        m_begin(&m, 1, 1); m_u32(&m, 2); m_send(&s4, &m);
        m_begin(&m, 2, 0); m_u32(&m, 77);
        m_string(&m, "wl_output"); m_u32(&m, 1); m_u32(&m, 3);
        m_send(&s4, &m);
        CHECK("bad-bind-error", wl_server_dead(&s4));
    }
    /* buffer outside pool -> error */
    {
        wl_server_t s5;
        wl_server_init(&s5, &host);
        m_begin(&m, 1, 1); m_u32(&m, 2); m_send(&s5, &m);
        m_begin(&m, 2, 0); m_u32(&m, 2); m_string(&m, "wl_shm");
        m_u32(&m, 1); m_u32(&m, 4); m_send(&s5, &m);
        wl_server_feed_fd(&s5, 5);
        m_begin(&m, 4, 0); m_u32(&m, 11); m_u32(&m, 4096);
        m_send(&s5, &m);
        m_begin(&m, 11, 0); m_u32(&m, 12); m_u32(&m, 0);
        m_u32(&m, 480); m_u32(&m, 320); m_u32(&m, 480 * 4);
        m_u32(&m, 1); m_send(&s5, &m);
        CHECK("buffer-outside-pool-error", wl_server_dead(&s5));
    }

    printf("WAYLAND-HOST PASS=%d FAIL=%d\n", passed, failed);
    return failed ? 1 : 0;
}

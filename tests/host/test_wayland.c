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
static wl_action_t g_actions[64];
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
/* WAYLAND2 host callbacks: fd events, keymap, selection relay. */
static struct { int kind; int64_t token; uint32_t id; uint16_t op; }
    g_send_fds[16];
static int g_n_send_fds;
static void host_send_fd(void *user, const uint8_t *data,
                         uint32_t len, int kind, int64_t token)
{
    (void)user;
    if (g_n_send_fds < 16 && len >= 8) {
        uint32_t hdr2;
        memcpy(&g_send_fds[g_n_send_fds].id, data, 4);
        memcpy(&hdr2, data + 4, 4);
        g_send_fds[g_n_send_fds].op = (uint16_t)hdr2;
        g_send_fds[g_n_send_fds].kind = kind;
        g_send_fds[g_n_send_fds].token = token;
        g_n_send_fds++;
    }
    host_send(user, data, len);
}
static int host_keymap_fd(void *user, const char *text,
                          uint32_t len, int64_t *token_out)
{
    (void)user;
    if (!strstr(text, "xkb_keymap") || !strstr(text, "<AC01>") ||
        len < 1000)
        return -1;
    *token_out = 777;
    return 0;
}
static int g_sel_changed_n = -1;
static char g_sel_changed_mime[48];
static void host_selection_changed(void *user,
                                   const char *const *mimes,
                                   int n_mimes)
{
    (void)user;
    g_sel_changed_n = n_mimes;
    g_sel_changed_mime[0] = '\0';
    if (n_mimes > 0)
        strcpy(g_sel_changed_mime, mimes[0]);
}
static int g_sel_recv_calls;
static int64_t g_sel_recv_token;
static char g_sel_recv_mime[48];
static int host_selection_receive(void *user, const char *mime,
                                  int kind, int64_t token)
{
    (void)user;
    if (kind != WL_FD_PIPE)
        return -1;
    g_sel_recv_calls++;
    g_sel_recv_token = token;
    strcpy(g_sel_recv_mime, mime);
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
    wl_host_t host = {.user = NULL, .send = host_send,
                      .send_fd = host_send_fd,
                      .action = host_action,
                      .keymap_fd = host_keymap_fd,
                      .selection_changed = host_selection_changed,
                      .selection_receive = host_selection_receive};
    wl_server_init(&srv, &host);
    wl_server_set_default_size(&srv, 480, 320);
    msg_t m;
    event_t evs[256];
    int n;

    /* get_registry -> 7 globals with real names/versions */
    m_begin(&m, 1, 1); m_u32(&m, 2); m_send(&srv, &m); /* registry=2 */
    n = scan_events(evs, 256);
    CHECK("registry-globals", count_ev(evs, n, 2, 0) == 7);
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
    n = scan_events(evs, 256);
    CHECK("shm-formats", count_ev(evs, n, 4, 0) == 2);
    CHECK("seat-caps", find_ev(evs, n, 6, 0) &&
          arg_u32(find_ev(evs, n, 6, 0), 0) == 3);
    CHECK("seat-name", find_ev(evs, n, 6, 1) != NULL);

    /* sync -> callback done + delete_id */
    m_begin(&m, 1, 0); m_u32(&m, 7); m_send(&srv, &m);
    n = scan_events(evs, 256);
    CHECK("sync-done", find_ev(evs, n, 7, 0) != NULL);
    CHECK("sync-delete-id", find_ev(evs, n, 1, 1) != NULL);

    /* surface(8), xdg_surface(9), toplevel(10), title */
    m_begin(&m, 3, 0); m_u32(&m, 8); m_send(&srv, &m);
    m_begin(&m, 5, 2); m_u32(&m, 9); m_u32(&m, 8); m_send(&srv, &m);
    m_begin(&m, 9, 1); m_u32(&m, 10); m_send(&srv, &m);
    n = scan_events(evs, 256);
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
        m_begin(&m, 5, 2); m_u32(&m, 9); m_u32(&m, 8); m_send(&s2, &m);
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
    n = scan_events(evs, 256);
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
    n = scan_events(evs, 256);
    const event_t *key = find_ev(evs, n, 15, 3);
    CHECK("keyboard-key", key && arg_u32(key, 2) == 30 &&
          arg_u32(key, 3) == 1);
    const event_t *btn = find_ev(evs, n, 14, 3);
    CHECK("pointer-button", btn && arg_u32(btn, 2) == 0x110);
    const event_t *mot = find_ev(evs, n, 14, 2);
    CHECK("pointer-motion-fixed", mot &&
          arg_u32(mot, 1) == (11u << 8) && arg_u32(mot, 2) == (21u << 8));

    /* ping/pong */
    m_begin(&m, 5, 3); m_u32(&m, 999); m_send(&srv, &m);
    wl_server_ping(&srv);
    n = scan_events(evs, 256);
    CHECK("ping", find_ev(evs, n, 5, 0) != NULL);
    CHECK("pong-ok", !wl_server_dead(&srv));

    /* resize configure -> ack -> new buffer commit -> PRESENT */
    wl_server_configure(&srv, 320, 240);
    n = scan_events(evs, 256);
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

    /* ---- WAYLAND2: output, subsurface, clipboard, keymap ---- */
    /* keymap was sent at get_keyboard (15) via host fd token;
     * seat bound v2: no repeat_info, no pointer frame (v5). */
    n = scan_events(evs, 256);
    const event_t *km = find_ev(evs, n, 15, 0);
    CHECK("keymap-event", km && arg_u32(km, 0) == 1 &&
          arg_u32(km, 1) > 1000);
    CHECK("keymap-fd-token", g_n_send_fds >= 1 &&
          g_send_fds[0].kind == WL_FD_SHM &&
          g_send_fds[0].token == 777 && g_send_fds[0].id == 15);
    CHECK("no-repeat-info-v2", find_ev(evs, n, 15, 5) == NULL);
    CHECK("no-pointer-frame-v2", count_ev(evs, n, 14, 5) == 0);

    /* bind wl_output(20) v4: geometry/mode/scale/name/done +
     * surface enter (window is mapped). */
    m_begin(&m, 2, 0); m_u32(&m, 5);
    m_string(&m, "wl_output"); m_u32(&m, 4); m_u32(&m, 20);
    m_send(&srv, &m);
    n = scan_events(evs, 256);
    const event_t *mode = find_ev(evs, n, 20, 1);
    CHECK("output-mode", mode && arg_u32(mode, 1) == 1280 &&
          arg_u32(mode, 2) == 800);
    CHECK("output-geometry-name-done",
          find_ev(evs, n, 20, 0) && find_ev(evs, n, 20, 4) &&
          find_ev(evs, n, 20, 2));
    const event_t *enter = find_ev(evs, n, 8, 0);
    CHECK("surface-enter", enter && arg_u32(enter, 0) == 20);

    /* subsurface: bind subcompositor(21), surface(22),
     * subsurface(23) of parent 8, desync commit presents. */
    m_begin(&m, 2, 0); m_u32(&m, 6);
    m_string(&m, "wl_subcompositor"); m_u32(&m, 1); m_u32(&m, 21);
    m_send(&srv, &m);
    m_begin(&m, 3, 0); m_u32(&m, 22); m_send(&srv, &m);
    m_begin(&m, 21, 1); m_u32(&m, 23); m_u32(&m, 22);
    m_u32(&m, 8); m_send(&srv, &m);
    m_begin(&m, 23, 1); m_u32(&m, 10); m_u32(&m, 20);
    m_send(&srv, &m); /* set_position */
    m_begin(&m, 23, 5); m_send(&srv, &m); /* set_desync */
    wl_server_feed_fd(&srv, 44);
    m_begin(&m, 4, 0); m_u32(&m, 24); m_u32(&m, 64 * 48 * 4);
    m_send(&srv, &m);
    m_begin(&m, 24, 0);
    m_u32(&m, 25); m_u32(&m, 0); m_u32(&m, 64); m_u32(&m, 48);
    m_u32(&m, 64 * 4); m_u32(&m, 1); m_send(&srv, &m);
    m_begin(&m, 22, 1); m_u32(&m, 25); m_u32(&m, 0); m_u32(&m, 0);
    m_send(&srv, &m);
    m_begin(&m, 22, 3); m_u32(&m, 26); m_send(&srv, &m);
    acts_before = g_n_actions;
    m_begin(&m, 22, 6); m_send(&srv, &m); /* sub commit */
    CHECK("subsurface-present", g_n_actions == acts_before + 1 &&
          g_actions[g_n_actions - 1].type == WL_ACT_PRESENT &&
          g_actions[g_n_actions - 1].has_sub &&
          g_actions[g_n_actions - 1].sub_x == 10 &&
          g_actions[g_n_actions - 1].sub_y == 20 &&
          g_actions[g_n_actions - 1].sub_w == 64 &&
          g_actions[g_n_actions - 1].sub_shm_id == 44 &&
          g_actions[g_n_actions - 1].w == 320);
    wl_server_presented(&srv, 3100);
    n = scan_events(evs, 256);
    CHECK("subsurface-release-frame",
          find_ev(evs, n, 25, 0) && find_ev(evs, n, 26, 0));

    /* sync subsurface: commit alone does not present, parent
     * commit applies it. */
    m_begin(&m, 23, 4); m_send(&srv, &m); /* set_sync */
    m_begin(&m, 22, 1); m_u32(&m, 25); m_u32(&m, 0); m_u32(&m, 0);
    m_send(&srv, &m);
    acts_before = g_n_actions;
    m_begin(&m, 22, 6); m_send(&srv, &m);
    CHECK("sync-sub-no-present", g_n_actions == acts_before);
    m_begin(&m, 8, 6); m_send(&srv, &m); /* parent commit */
    CHECK("sync-sub-parent-present",
          g_n_actions == acts_before + 1 &&
          g_actions[g_n_actions - 1].has_sub);
    wl_server_presented(&srv, 3200);

    /* clipboard: manager(27), source(28), device(29). */
    m_begin(&m, 2, 0); m_u32(&m, 7);
    m_string(&m, "wl_data_device_manager"); m_u32(&m, 3);
    m_u32(&m, 27); m_send(&srv, &m);
    m_begin(&m, 27, 0); m_u32(&m, 28); m_send(&srv, &m);
    m_begin(&m, 28, 0); m_string(&m, "text/plain");
    m_send(&srv, &m);
    m_begin(&m, 27, 1); m_u32(&m, 29); m_u32(&m, 6);
    m_send(&srv, &m);
    m_begin(&m, 29, 1); m_u32(&m, 28); m_u32(&m, 1);
    m_send(&srv, &m); /* set_selection */
    n = scan_events(evs, 256);
    const event_t *dof = find_ev(evs, n, 29, 0);
    uint32_t offer_id = dof ? arg_u32(dof, 0) : 0;
    CHECK("data-offer-server-id", offer_id >= 0xff000000u);
    const event_t *sel_ev = NULL;
    for (int i = 0; i < n; i++)
        if (evs[i].id == 29 && evs[i].opcode == 5)
            sel_ev = &evs[i];
    CHECK("selection-event", sel_ev &&
          arg_u32(sel_ev, 0) == offer_id);
    CHECK("selection-changed-host", g_sel_changed_n == 1 &&
          strcmp(g_sel_changed_mime, "text/plain") == 0);
    int fds_before = g_n_send_fds;
    wl_server_feed_fd_kind(&srv, -1001, WL_FD_PIPE);
    m_begin(&m, offer_id, 1); m_string(&m, "text/plain");
    m_send(&srv, &m); /* receive(mime, fd) */
    CHECK("clipboard-self-send", g_n_send_fds == fds_before + 1 &&
          g_send_fds[fds_before].id == 28 &&
          g_send_fds[fds_before].op == 1 &&
          g_send_fds[fds_before].kind == WL_FD_PIPE &&
          g_send_fds[fds_before].token == -1001);
    /* clear own, then remote selection + receive routing */
    m_begin(&m, 29, 1); m_u32(&m, 0); m_u32(&m, 2);
    m_send(&srv, &m);
    n = scan_events(evs, 256);
    CHECK("source-cancelled", find_ev(evs, n, 28, 2) != NULL);
    const char *remote_mimes[] = {"text/plain"};
    wl_server_remote_selection(&srv, remote_mimes, 1);
    n = scan_events(evs, 256);
    const event_t *dof2 = NULL;
    for (int i = 0; i < n; i++)
        if (evs[i].id == 29 && evs[i].opcode == 0)
            dof2 = &evs[i];
    uint32_t offer2 = dof2 ? arg_u32(dof2, 0) : 0;
    CHECK("remote-offer", offer2 >= 0xff000000u &&
          offer2 != offer_id);
    wl_server_feed_fd_kind(&srv, -1002, WL_FD_PIPE);
    m_begin(&m, offer2, 1); m_string(&m, "text/plain");
    m_send(&srv, &m);
    CHECK("clipboard-remote-receive", g_sel_recv_calls == 1 &&
          g_sel_recv_token == -1002 &&
          strcmp(g_sel_recv_mime, "text/plain") == 0);
    CHECK("clipboard-ok", !wl_server_dead(&srv));

    /* maximize request -> host action; configure states. */
    acts_before = g_n_actions;
    m_begin(&m, 10, 9); m_send(&srv, &m); /* set_maximized */
    m_begin(&m, 10, 10); m_send(&srv, &m); /* unset */
    CHECK("maximize-actions", g_n_actions == acts_before + 2 &&
          g_actions[acts_before].type == WL_ACT_MAXIMIZE &&
          g_actions[acts_before].w == 1 &&
          g_actions[acts_before + 1].w == 0);
    wl_server_configure_states(&srv, 640, 400,
                               (1u << 4) | (1u << 1));
    n = scan_events(evs, 256);
    const event_t *mc = NULL;
    const event_t *mx = NULL;
    for (int i = 0; i < n; i++) {
        if (evs[i].id == 10 && evs[i].opcode == 0)
            mc = &evs[i];
        if (evs[i].id == 9 && evs[i].opcode == 0)
            mx = &evs[i];
    }
    CHECK("maximize-configure", mc && arg_u32(mc, 0) == 640 &&
          arg_u32(mc, 1) == 400 && arg_u32(mc, 2) == 8 &&
          arg_u32(mc, 3) == 1 && arg_u32(mc, 4) == 4);
    m_begin(&m, 9, 4); m_u32(&m, mx ? arg_u32(mx, 0) : 0);
    m_send(&srv, &m); /* ack */

    /* close request + null attach unmap */
    wl_server_close_request(&srv);
    n = scan_events(evs, 256);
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

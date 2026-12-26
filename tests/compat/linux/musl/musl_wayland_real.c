/* Real libwayland client (WAYLAND2, docs/WAYLAND.md).
 *
 * Links the vendored upstream libwayland-client 1.22.0 +
 * libffi (tests/compat/linux/wayland-client) static with musl
 * and speaks to the subset server through the public API only:
 * wl_display_connect, registry bind (compositor, shm,
 * xdg_wm_base, seat, output, subcompositor,
 * data_device_manager), xdg toplevel + subsurface, wl_shm
 * memfd buffers, frame callbacks, keyboard keymap fd (mmap +
 * verify), clipboard selection round-trip over a pipe fd,
 * set/unset_maximized configure resize with redraw, pointer/
 * keyboard input. No toolkit: this is not a GTK/Firefox claim.
 * Markers: LIBWAYLAND-CLIENT-OK, LIBWAYLAND-CLIPBOARD-OK,
 * LIBWAYLAND-RESIZE-OK, LIBWAYLAND-READY, LIBWAYLAND-INPUT-OK,
 * LIBWAYLAND-RESTORE-OK, LIBWAYLAND-DONE; exit 41. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include "musl_common.h"
#include "wayland-client.h"
#include "xdg-shell-client-protocol.h"

static struct wl_display *g_display;
static struct wl_registry *g_registry;
static struct wl_compositor *g_compositor;
static struct wl_shm *g_shm;
static struct xdg_wm_base *g_xdg;
static struct wl_seat *g_seat;
static struct wl_output *g_output;
static struct wl_subcompositor *g_subcomp;
static struct wl_data_device_manager *g_ddm;
static struct wl_surface *g_surface, *g_sub_surface;
static struct xdg_surface *g_xdg_surface;
static struct xdg_toplevel *g_toplevel;
static struct wl_subsurface *g_subsurface;
static struct wl_pointer *g_pointer;
static struct wl_keyboard *g_keyboard;
static struct wl_data_device *g_data_device;
static struct wl_data_source *g_data_source;
static struct wl_data_offer *g_offer;

static int g_n_globals, g_shm_formats, g_seat_caps;
static int g_output_w, g_output_h, g_output_done, g_surface_enter;
static char g_output_name[32];
static int g_keymap_ok, g_repeat_info, g_kbd_enter;
static int g_cfg_w, g_cfg_h, g_cfg_count, g_cfg_maximized;
static int g_frame_done, g_sub_frame_done;
static int g_buffer_released, g_sub_released;
static int g_key_code = -1, g_pointer_events, g_last_serial;
static int g_selection_offer, g_source_send, g_source_cancelled;

/* ---- registry ---- */
static void registry_global(void *data, struct wl_registry *reg,
                            uint32_t name, const char *iface,
                            uint32_t version)
{
    (void)data;
    g_n_globals++;
    if (strcmp(iface, wl_compositor_interface.name) == 0)
        g_compositor = wl_registry_bind(reg, name,
            &wl_compositor_interface, version < 4 ? version : 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0)
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (strcmp(iface, xdg_wm_base_interface.name) == 0)
        g_xdg = wl_registry_bind(reg, name, &xdg_wm_base_interface,
                                 version);
    else if (strcmp(iface, wl_seat_interface.name) == 0)
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface,
                                  version);
    else if (strcmp(iface, wl_output_interface.name) == 0)
        g_output = wl_registry_bind(reg, name,
            &wl_output_interface, version < 4 ? version : 4);
    else if (strcmp(iface, wl_subcompositor_interface.name) == 0)
        g_subcomp = wl_registry_bind(reg, name,
            &wl_subcompositor_interface, 1);
    else if (strcmp(iface,
                    wl_data_device_manager_interface.name) == 0)
        g_ddm = wl_registry_bind(reg, name,
            &wl_data_device_manager_interface,
            version < 3 ? version : 3);
}
static void registry_remove(void *data, struct wl_registry *reg,
                            uint32_t name)
{
    (void)data; (void)reg; (void)name;
}
static const struct wl_registry_listener registry_listener = {
    registry_global, registry_remove
};

/* ---- output / shm / seat ---- */
static void output_geometry(void *d, struct wl_output *o, int x,
                            int y, int pw, int ph, int sub,
                            const char *make, const char *model,
                            int transform)
{
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)sub; (void)make; (void)model; (void)transform;
}
static void output_mode(void *d, struct wl_output *o, uint32_t flags,
                        int w, int h, int refresh)
{
    (void)d; (void)o; (void)flags; (void)refresh;
    g_output_w = w;
    g_output_h = h;
}
static void output_done(void *d, struct wl_output *o)
{
    (void)d; (void)o;
    g_output_done = 1;
}
static void output_scale(void *d, struct wl_output *o, int32_t s)
{
    (void)d; (void)o; (void)s;
}
static void output_name(void *d, struct wl_output *o,
                        const char *name)
{
    (void)d; (void)o;
    snprintf(g_output_name, sizeof(g_output_name), "%s", name);
}
static void output_description(void *d, struct wl_output *o,
                               const char *desc)
{
    (void)d; (void)o; (void)desc;
}
static const struct wl_output_listener output_listener = {
    output_geometry, output_mode, output_done, output_scale,
    output_name, output_description
};
static void shm_format(void *d, struct wl_shm *s, uint32_t format)
{
    (void)d; (void)s; (void)format;
    g_shm_formats++;
}
static const struct wl_shm_listener shm_listener = { shm_format };
static void seat_capabilities(void *d, struct wl_seat *s,
                              uint32_t caps)
{
    (void)d; (void)s;
    g_seat_caps = (int)caps;
}
static void seat_name(void *d, struct wl_seat *s, const char *name)
{
    (void)d; (void)s; (void)name;
}
static const struct wl_seat_listener seat_listener = {
    seat_capabilities, seat_name
};

/* ---- pointer / keyboard ---- */
static void pointer_enter(void *d, struct wl_pointer *p,
                          uint32_t serial, struct wl_surface *surf,
                          wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)p; (void)surf; (void)x; (void)y;
    g_last_serial = (int)serial;
    g_pointer_events++;
}
static void pointer_leave(void *d, struct wl_pointer *p,
                          uint32_t serial, struct wl_surface *surf)
{
    (void)d; (void)p; (void)serial; (void)surf;
    g_pointer_events++;
}
static void pointer_motion(void *d, struct wl_pointer *p,
                           uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)p; (void)time; (void)x; (void)y;
    g_pointer_events++;
}
static void pointer_button(void *d, struct wl_pointer *p,
                           uint32_t serial, uint32_t time,
                           uint32_t button, uint32_t state)
{
    (void)d; (void)p; (void)time; (void)button; (void)state;
    g_last_serial = (int)serial;
    g_pointer_events++;
}
static void pointer_axis(void *d, struct wl_pointer *p,
                         uint32_t time, uint32_t axis, wl_fixed_t v)
{
    (void)d; (void)p; (void)time; (void)axis; (void)v;
}
static void pointer_frame(void *d, struct wl_pointer *p)
{
    (void)d; (void)p;
    g_pointer_events++;
}
static void pointer_axis_source(void *d, struct wl_pointer *p,
                                uint32_t source)
{
    (void)d; (void)p; (void)source;
}
static void pointer_axis_stop(void *d, struct wl_pointer *p,
                              uint32_t time, uint32_t axis)
{
    (void)d; (void)p; (void)time; (void)axis;
}
static void pointer_axis_discrete(void *d, struct wl_pointer *p,
                                  uint32_t axis, int32_t discrete)
{
    (void)d; (void)p; (void)axis; (void)discrete;
}
static void pointer_axis_value120(void *d, struct wl_pointer *p,
                                  uint32_t axis, int32_t v120)
{
    (void)d; (void)p; (void)axis; (void)v120;
}
static void pointer_axis_relative(void *d, struct wl_pointer *p,
                                  uint32_t axis, uint32_t direction)
{
    (void)d; (void)p; (void)axis; (void)direction;
}
static const struct wl_pointer_listener pointer_listener = {
    pointer_enter, pointer_leave, pointer_motion, pointer_button,
    pointer_axis, pointer_frame, pointer_axis_source,
    pointer_axis_stop, pointer_axis_discrete,
    pointer_axis_value120, pointer_axis_relative
};
static void keyboard_keymap(void *d, struct wl_keyboard *k,
                            uint32_t format, int fd, uint32_t size)
{
    (void)d; (void)k;
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 1000) {
        char *text = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
        if (text != MAP_FAILED) {
            if (strstr(text, "xkb_keymap") &&
                strstr(text, "<AC01>"))
                g_keymap_ok = 1;
            munmap(text, size);
        }
    }
    close(fd);
}
static void keyboard_enter(void *d, struct wl_keyboard *k,
                           uint32_t serial, struct wl_surface *surf,
                           struct wl_array *keys)
{
    (void)d; (void)k; (void)surf; (void)keys;
    g_last_serial = (int)serial;
    g_kbd_enter = 1;
}
static void keyboard_leave(void *d, struct wl_keyboard *k,
                           uint32_t serial, struct wl_surface *surf)
{
    (void)d; (void)k; (void)serial; (void)surf;
}
static void keyboard_key(void *d, struct wl_keyboard *k,
                         uint32_t serial, uint32_t time,
                         uint32_t key, uint32_t state)
{
    (void)d; (void)k; (void)time;
    g_last_serial = (int)serial;
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
        g_key_code = (int)key;
}
static void keyboard_modifiers(void *d, struct wl_keyboard *k,
                               uint32_t serial, uint32_t depressed,
                               uint32_t latched, uint32_t locked,
                               uint32_t group)
{
    (void)d; (void)k; (void)serial; (void)depressed;
    (void)latched; (void)locked; (void)group;
}
static void keyboard_repeat(void *d, struct wl_keyboard *k,
                            int32_t rate, int32_t delay)
{
    (void)d; (void)k; (void)rate; (void)delay;
    g_repeat_info = 1;
}
static const struct wl_keyboard_listener keyboard_listener = {
    keyboard_keymap, keyboard_enter, keyboard_leave, keyboard_key,
    keyboard_modifiers, keyboard_repeat
};

/* ---- xdg / surface / buffer / frame ---- */
static void xdg_ping(void *d, struct xdg_wm_base *base,
                     uint32_t serial)
{
    (void)d;
    xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener xdg_listener = { xdg_ping };
static void xdg_surface_configure(void *d,
                                  struct xdg_surface *surf,
                                  uint32_t serial)
{
    (void)d;
    xdg_surface_ack_configure(surf, serial);
    g_cfg_count++;
}
static const struct xdg_surface_listener xdg_surface_listener = {
    xdg_surface_configure
};
static void toplevel_configure(void *d, struct xdg_toplevel *top,
                               int32_t w, int32_t h,
                               struct wl_array *states)
{
    (void)d; (void)top;
    g_cfg_w = w;
    g_cfg_h = h;
    g_cfg_maximized = 0;
    uint32_t *st;
    wl_array_for_each(st, states)
        if (*st == XDG_TOPLEVEL_STATE_MAXIMIZED)
            g_cfg_maximized = 1;
}
static void toplevel_close(void *d, struct xdg_toplevel *top)
{
    (void)d; (void)top;
}
static void toplevel_bounds(void *d, struct xdg_toplevel *top,
                            int32_t w, int32_t h)
{
    (void)d; (void)top; (void)w; (void)h;
}
static void toplevel_wm_caps(void *d, struct xdg_toplevel *top,
                             struct wl_array *caps)
{
    (void)d; (void)top; (void)caps;
}
static const struct xdg_toplevel_listener toplevel_listener = {
    toplevel_configure, toplevel_close, toplevel_bounds,
    toplevel_wm_caps
};
static void surface_enter(void *d, struct wl_surface *surf,
                          struct wl_output *output)
{
    (void)d; (void)surf; (void)output;
    g_surface_enter = 1;
}
static void surface_leave(void *d, struct wl_surface *surf,
                          struct wl_output *output)
{
    (void)d; (void)surf; (void)output;
}
static void surface_pref_scale(void *d, struct wl_surface *surf,
                               int32_t factor)
{
    (void)d; (void)surf; (void)factor;
}
static void surface_pref_transform(void *d, struct wl_surface *surf,
                                   uint32_t transform)
{
    (void)d; (void)surf; (void)transform;
}
static const struct wl_surface_listener surface_listener = {
    surface_enter, surface_leave, surface_pref_scale,
    surface_pref_transform
};
static void buffer_release(void *d, struct wl_buffer *buffer)
{
    (void)buffer;
    *(int *)d = 1;
}
static const struct wl_buffer_listener buffer_listener = {
    buffer_release
};
static void frame_done(void *d, struct wl_callback *cb,
                       uint32_t time)
{
    (void)time;
    *(int *)d = 1;
    wl_callback_destroy(cb);
}
static const struct wl_callback_listener frame_listener = {
    frame_done
};

/* ---- clipboard ---- */
static void offer_offer(void *d, struct wl_data_offer *offer,
                        const char *mime)
{
    (void)d; (void)offer; (void)mime;
}
static void offer_source_actions(void *d,
                                 struct wl_data_offer *offer,
                                 uint32_t actions)
{
    (void)d; (void)offer; (void)actions;
}
static void offer_action(void *d, struct wl_data_offer *offer,
                         uint32_t action)
{
    (void)d; (void)offer; (void)action;
}
static const struct wl_data_offer_listener offer_listener = {
    offer_offer, offer_source_actions, offer_action
};
static void device_data_offer(void *d, struct wl_data_device *dev,
                              struct wl_data_offer *offer)
{
    (void)d; (void)dev;
    g_offer = offer;
    wl_data_offer_add_listener(offer, &offer_listener, NULL);
}
static void device_enter(void *d, struct wl_data_device *dev,
                         uint32_t serial, struct wl_surface *surf,
                         wl_fixed_t x, wl_fixed_t y,
                         struct wl_data_offer *offer)
{
    (void)d; (void)dev; (void)serial; (void)surf; (void)x;
    (void)y; (void)offer;
}
static void device_leave(void *d, struct wl_data_device *dev)
{
    (void)d; (void)dev;
}
static void device_motion(void *d, struct wl_data_device *dev,
                          uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)d; (void)dev; (void)time; (void)x; (void)y;
}
static void device_drop(void *d, struct wl_data_device *dev)
{
    (void)d; (void)dev;
}
static void device_selection(void *d, struct wl_data_device *dev,
                             struct wl_data_offer *offer)
{
    (void)d; (void)dev;
    if (offer)
        g_selection_offer = 1;
}
static const struct wl_data_device_listener device_listener = {
    device_data_offer, device_enter, device_leave, device_motion,
    device_drop, device_selection
};
static void source_target(void *d, struct wl_data_source *src,
                          const char *mime)
{
    (void)d; (void)src; (void)mime;
}
static void source_send(void *d, struct wl_data_source *src,
                        const char *mime, int fd)
{
    (void)d; (void)src; (void)mime;
    const char *text = "tushi-clip-42";
    ssize_t n = write(fd, text, strlen(text));
    (void)n;
    close(fd);
    g_source_send = 1;
}
static void source_cancelled(void *d, struct wl_data_source *src)
{
    (void)d; (void)src;
    g_source_cancelled = 1;
}
static void source_dnd_drop(void *d, struct wl_data_source *src)
{
    (void)d; (void)src;
}
static void source_dnd_finished(void *d, struct wl_data_source *src)
{
    (void)d; (void)src;
}
static void source_action(void *d, struct wl_data_source *src,
                          uint32_t action)
{
    (void)d; (void)src; (void)action;
}
static const struct wl_data_source_listener source_listener = {
    source_target, source_send, source_cancelled, source_dnd_drop,
    source_dnd_finished, source_action
};

/* ---- event pump ---- */
/* Dispatch until *flag or timeout. 0 ok, -1 timeout/error. */
static int wait_flag(int *flag, int timeout_ms)
{
    int waited = 0;
    while (!*flag && waited < timeout_ms) {
        while (wl_display_prepare_read(g_display) != 0)
            wl_display_dispatch_pending(g_display);
        wl_display_flush(g_display);
        struct pollfd pfd = { wl_display_get_fd(g_display),
                              POLLIN, 0 };
        int rc = poll(&pfd, 1, 200);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            if (wl_display_read_events(g_display) < 0)
                return -1;
        } else {
            wl_display_cancel_read(g_display);
        }
        if (wl_display_dispatch_pending(g_display) < 0)
            return -1;
        waited += 200;
    }
    return *flag ? 0 : -1;
}
static int wait_cfg_above(int min_w, int timeout_ms)
{
    int waited = 0;
    while (g_cfg_w <= min_w && waited < timeout_ms) {
        int dummy = 0;
        wait_flag(&dummy, 200); /* pump events for 200 ms */
        waited += 200;
        if (wl_display_get_error(g_display))
            return -1;
    }
    return g_cfg_w > min_w ? 0 : -1;
}

/* ---- buffers ---- */
struct buffer {
    struct wl_buffer *wl;
    struct wl_shm_pool *pool;
    int fd;
    uint32_t *px;
    int size, w, h;
};
static int make_buffer(struct buffer *b, int w, int h, int checker,
                       int *released_flag)
{
    b->w = w;
    b->h = h;
    b->size = w * h * 4;
    b->fd = memfd_create("wl-real-pool", MFD_CLOEXEC);
    if (b->fd < 0 || ftruncate(b->fd, b->size) != 0)
        return -1;
    b->px = mmap(NULL, b->size, PROT_READ | PROT_WRITE,
                 MAP_SHARED, b->fd, 0);
    if (b->px == MAP_FAILED)
        return -1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t c;
            if (checker) {
                c = ((x / 32) + (y / 32)) % 2 ? 0xFFFF00FFu
                                              : 0xFF00FFFFu;
                if (x < 4 || y < 4 || x >= w - 4 || y >= h - 4)
                    c = 0xFFFFFFFFu;
            } else {
                c = 0xFFFFFF00u; /* yellow subsurface */
                if (x < 3 || y < 3 || x >= w - 3 || y >= h - 3)
                    c = 0xFF000000u;
            }
            b->px[y * w + x] = c;
        }
    b->pool = wl_shm_create_pool(g_shm, b->fd, b->size);
    b->wl = wl_shm_pool_create_buffer(b->pool, 0, w, h, w * 4,
                                      WL_SHM_FORMAT_XRGB8888);
    if (b->wl)
        wl_buffer_add_listener(b->wl, &buffer_listener,
                               released_flag);
    return b->wl ? 0 : -1;
}
static void drop_buffer(struct buffer *b)
{
    if (b->wl)
        wl_buffer_destroy(b->wl);
    if (b->pool)
        wl_shm_pool_destroy(b->pool);
    if (b->px && b->px != MAP_FAILED)
        munmap(b->px, b->size);
    if (b->fd >= 0)
        close(b->fd);
    memset(b, 0, sizeof(*b));
    b->fd = -1;
}
/* Attach parent+sub buffers, commit both, wait frame+release. */
static int present(struct buffer *parent, struct buffer *sub)
{
    g_frame_done = g_sub_frame_done = 0;
    g_buffer_released = g_sub_released = 0;
    wl_surface_attach(g_sub_surface, sub->wl, 0, 0);
    wl_surface_damage_buffer(g_sub_surface, 0, 0, sub->w, sub->h);
    struct wl_callback *scb = wl_surface_frame(g_sub_surface);
    wl_callback_add_listener(scb, &frame_listener,
                             &g_sub_frame_done);
    wl_surface_commit(g_sub_surface);
    wl_surface_attach(g_surface, parent->wl, 0, 0);
    wl_surface_damage_buffer(g_surface, 0, 0, parent->w, parent->h);
    struct wl_callback *cb = wl_surface_frame(g_surface);
    wl_callback_add_listener(cb, &frame_listener, &g_frame_done);
    wl_surface_commit(g_surface);
    wl_display_flush(g_display);
    if (wait_flag(&g_frame_done, 5000) != 0)
        return -1;
    if (wait_flag(&g_sub_frame_done, 5000) != 0)
        return -1;
    if (wait_flag(&g_buffer_released, 5000) != 0)
        return -1;
    if (wait_flag(&g_sub_released, 5000) != 0)
        return -1;
    return 0;
}

int main(void)
{
    musl_app_name = "musl-wayland-real";
    if (!getenv("XDG_RUNTIME_DIR"))
    setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
    g_display = wl_display_connect(NULL);
    CHECK(g_display != NULL, 1);
    g_registry = wl_display_get_registry(g_display);
    wl_registry_add_listener(g_registry, &registry_listener, NULL);
    CHECK(wl_display_roundtrip(g_display) >= 0, 2);
    CHECK(g_compositor && g_shm && g_xdg && g_seat && g_output &&
          g_subcomp && g_ddm, 3);
    printf("LIBWAYLAND-GLOBALS n=%d\n", g_n_globals);
    fflush(stdout);
    wl_output_add_listener(g_output, &output_listener, NULL);
    wl_shm_add_listener(g_shm, &shm_listener, NULL);
    wl_seat_add_listener(g_seat, &seat_listener, NULL);
    xdg_wm_base_add_listener(g_xdg, &xdg_listener, NULL);
    CHECK(wl_display_roundtrip(g_display) >= 0, 4);
    CHECK(g_output_w > 0 && g_output_h > 0 && g_output_done, 5);
    CHECK(g_shm_formats >= 2, 6);
    CHECK((g_seat_caps & WL_SEAT_CAPABILITY_POINTER) &&
          (g_seat_caps & WL_SEAT_CAPABILITY_KEYBOARD), 7);
    g_pointer = wl_seat_get_pointer(g_seat);
    wl_pointer_add_listener(g_pointer, &pointer_listener, NULL);
    g_keyboard = wl_seat_get_keyboard(g_seat);
    wl_keyboard_add_listener(g_keyboard, &keyboard_listener, NULL);
    g_data_device = wl_data_device_manager_get_data_device(g_ddm,
                                                            g_seat);
    wl_data_device_add_listener(g_data_device, &device_listener,
                                NULL);
    CHECK(wl_display_roundtrip(g_display) >= 0, 8);
    CHECK(g_keymap_ok, 9);
    CHECK(g_repeat_info, 10);

    g_surface = wl_compositor_create_surface(g_compositor);
    wl_surface_add_listener(g_surface, &surface_listener, NULL);
    g_xdg_surface = xdg_wm_base_get_xdg_surface(g_xdg, g_surface);
    xdg_surface_add_listener(g_xdg_surface, &xdg_surface_listener,
                             NULL);
    g_toplevel = xdg_surface_get_toplevel(g_xdg_surface);
    xdg_toplevel_add_listener(g_toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(g_toplevel, "LibWaylandTest");
    xdg_toplevel_set_app_id(g_toplevel, "org.tushi.libwaylandtest");
    g_sub_surface = wl_compositor_create_surface(g_compositor);
    g_subsurface = wl_subcompositor_get_subsurface(g_subcomp,
                                                   g_sub_surface,
                                                   g_surface);
    wl_subsurface_set_position(g_subsurface, 40, 40);
    wl_subsurface_set_desync(g_subsurface);
    wl_surface_commit(g_surface);
    int cfg_before = g_cfg_count;
    CHECK(wait_flag(&g_cfg_count, 5000) == 0 &&
          g_cfg_count > cfg_before, 11);
    CHECK(g_cfg_w > 0 && g_cfg_h > 0, 12);

    struct buffer parent = { .fd = -1 }, sub = { .fd = -1 };
    CHECK(make_buffer(&parent, g_cfg_w, g_cfg_h, 1, &g_buffer_released) == 0, 13);
    CHECK(make_buffer(&sub, 160, 100, 0, &g_sub_released) == 0, 14);
    CHECK(present(&parent, &sub) == 0, 15);
    CHECK(g_surface_enter, 16);
    printf("LIBWAYLAND-CLIENT-OK %dx%d output=%dx%d name=%s "
           "keymap=ok\n",
           parent.w, parent.h, g_output_w, g_output_h,
           g_output_name);
    fflush(stdout);

    /* Clipboard: own selection, receive over a pipe fd. */
    g_data_source = wl_data_device_manager_create_data_source(g_ddm);
    wl_data_source_add_listener(g_data_source, &source_listener,
                                NULL);
    wl_data_source_offer(g_data_source, "text/plain");
    wl_data_device_set_selection(g_data_device, g_data_source,
                                 g_last_serial ? g_last_serial : 1);
    CHECK(wl_display_roundtrip(g_display) >= 0, 17);
    CHECK(g_selection_offer && g_offer, 18);
    int pipefd[2];
    CHECK(pipe(pipefd) == 0, 19);
    wl_data_offer_receive(g_offer, "text/plain", pipefd[1]);
    close(pipefd[1]);
    wl_display_flush(g_display);
    CHECK(wait_flag(&g_source_send, 5000) == 0, 20);
    char clip[64];
    ssize_t cn = 0;
    struct pollfd cpfd = { pipefd[0], POLLIN, 0 };
    CHECK(poll(&cpfd, 1, 5000) > 0, 21);
    cn = read(pipefd[0], clip, sizeof(clip) - 1);
    close(pipefd[0]);
    CHECK(cn > 0, 22);
    clip[cn] = '\0';
    CHECK(strcmp(clip, "tushi-clip-42") == 0, 23);
    printf("LIBWAYLAND-CLIPBOARD-OK %s\n", clip);
    fflush(stdout);

    /* Maximize: configure resize, ack, redraw at the new size. */
    int base_w = parent.w;
    xdg_toplevel_set_maximized(g_toplevel);
    wl_display_flush(g_display);
    CHECK(wait_cfg_above(base_w, 5000) == 0, 24);
    CHECK(g_cfg_maximized, 25);
    struct buffer big = { .fd = -1 };
    CHECK(make_buffer(&big, g_cfg_w, g_cfg_h, 1, &g_buffer_released) == 0, 26);
    CHECK(present(&big, &sub) == 0, 27);
    drop_buffer(&parent);
    parent = big;
    printf("LIBWAYLAND-RESIZE-OK %dx%d\nLIBWAYLAND-READY\n",
           parent.w, parent.h);
    fflush(stdout);

    /* Real PS/2 input injected by the boot test. */
    CHECK(wait_flag(&g_kbd_enter, 5000) == 0, 28);
    int waited = 0;
    while (g_key_code < 0 && waited < 30000) {
        int dummy = 0;
        wait_flag(&dummy, 200);
        waited += 200;
        if (wl_display_get_error(g_display))
            break;
    }
    CHECK(g_key_code == 30, 29); /* evdev KEY_A */
    printf("LIBWAYLAND-INPUT-OK key=%d pointer=%d\n", g_key_code,
           g_pointer_events);
    fflush(stdout);
    sleep(1); /* keep the window up for the screendump assert */

    /* Restore: configure back, redraw. */
    xdg_toplevel_unset_maximized(g_toplevel);
    wl_display_flush(g_display);
    waited = 0;
    while (g_cfg_w >= base_w + 1 && waited < 5000) {
        int dummy = 0;
        wait_flag(&dummy, 200);
        waited += 200;
    }
    /* g_cfg_w is the restored width (<= base_w) or unchanged on
     * timeout; the check below distinguishes them. */
    CHECK(g_cfg_w == base_w, 30);
    struct buffer restored = { .fd = -1 };
    CHECK(make_buffer(&restored, g_cfg_w, g_cfg_h, 1, &g_buffer_released) == 0, 31);
    CHECK(present(&restored, &sub) == 0, 32);
    drop_buffer(&parent);
    parent = restored;
    printf("LIBWAYLAND-RESTORE-OK %dx%d\n", parent.w, parent.h);
    fflush(stdout);

    wl_subsurface_destroy(g_subsurface);
    wl_surface_destroy(g_sub_surface);
    xdg_toplevel_destroy(g_toplevel);
    xdg_surface_destroy(g_xdg_surface);
    wl_surface_destroy(g_surface);
    drop_buffer(&parent);
    drop_buffer(&sub);
    if (g_offer)
        wl_data_offer_destroy(g_offer);
    wl_data_source_destroy(g_data_source);
    wl_data_device_release(g_data_device);
    wl_keyboard_release(g_keyboard);
    wl_pointer_release(g_pointer);
    wl_display_roundtrip(g_display);
    wl_display_disconnect(g_display);
    printf("LIBWAYLAND-DONE\n");
    fflush(stdout);
    return 41;
}

/* Wayland subset server: see compositor/wayland.h + docs/WAYLAND.md.
 * Real Wayland wire format and opcodes for the declared subset;
 * anything outside it is a protocol error, never a fake success. */
#include "wayland.h"

#include <stddef.h>

/* Freestanding-safe: the desktop links this without a libc
 * string.h; the SDK provides these symbols. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int strcmp(const char *a, const char *b);

enum obj_type {
    OBJ_NONE = 0,
    OBJ_DISPLAY,
    OBJ_REGISTRY,
    OBJ_COMPOSITOR,
    OBJ_SHM,
    OBJ_POOL,
    OBJ_BUFFER,
    OBJ_SURFACE,
    OBJ_XDG_WM,
    OBJ_XDG_SURFACE,
    OBJ_TOPLEVEL,
    OBJ_SEAT,
    OBJ_POINTER,
    OBJ_KEYBOARD,
    OBJ_CALLBACK
};

/* Globals: name, interface, advertised version. */
struct global_def {
    uint32_t name;
    const char *interface;
    uint32_t version;
    uint8_t type;
};
static const struct global_def g_globals[] = {
    {1, "wl_compositor", 4, OBJ_COMPOSITOR},
    {2, "wl_shm", 1, OBJ_SHM},
    {3, "xdg_wm_base", 2, OBJ_XDG_WM},
    {4, "wl_seat", 2, OBJ_SEAT},
};
#define N_GLOBALS (sizeof(g_globals) / sizeof(g_globals[0]))

/* ---------------- output helpers ---------------- */

typedef struct {
    uint8_t buf[512];
    uint32_t len;
    uint32_t id;
    uint16_t opcode;
} out_msg_t;

static void out_begin(out_msg_t *m, uint32_t id, uint16_t opcode)
{
    m->len = 8;
    m->id = id;
    m->opcode = opcode;
}
static void out_u32(out_msg_t *m, uint32_t v)
{
    if (m->len + 4 > sizeof(m->buf))
        return;
    memcpy(m->buf + m->len, &v, 4);
    m->len += 4;
}
static void out_string(out_msg_t *m, const char *s)
{
    uint32_t n = 0;
    while (s[n])
        n++;
    n++; /* NUL */
    out_u32(m, n);
    uint32_t padded = (n + 3) & ~3u;
    if (m->len + padded > sizeof(m->buf))
        return;
    memset(m->buf + m->len, 0, padded);
    memcpy(m->buf + m->len, s, n);
    m->len += padded;
}
static void out_array(out_msg_t *m, const void *data, uint32_t n)
{
    out_u32(m, n);
    uint32_t padded = (n + 3) & ~3u;
    if (m->len + padded > sizeof(m->buf))
        return;
    memset(m->buf + m->len, 0, padded);
    if (n)
        memcpy(m->buf + m->len, data, n);
    m->len += padded;
}
static void out_send(wl_server_t *s, out_msg_t *m)
{
    uint32_t hdr2 = ((uint32_t)m->len << 16) | m->opcode;
    memcpy(m->buf, &m->id, 4);
    memcpy(m->buf + 4, &hdr2, 4);
    if (s->host.send)
        s->host.send(s->host.user, m->buf, m->len);
}
static uint32_t next_serial(wl_server_t *s) { return ++s->serial; }

static void send_error(wl_server_t *s, uint32_t object, uint32_t code,
                       const char *message)
{
    if (s->dead)
        return;
    out_msg_t m;
    out_begin(&m, 1, 0); /* wl_display.error */
    out_u32(&m, object);
    out_u32(&m, code);
    out_string(&m, message);
    out_send(s, &m);
    s->dead = 1;
}
/* wl_display.error codes: 0 invalid_object, 1 invalid_method,
 * 3 implementation. */
#define ERR_OBJECT(s, id) send_error((s), (id), 0, "invalid object")
#define ERR_METHOD(s, id) send_error((s), (id), 1, "invalid method")
#define ERR_IMPL(s, id, msg) send_error((s), (id), 3, (msg))

static void send_delete_id(wl_server_t *s, uint32_t id)
{
    out_msg_t m;
    out_begin(&m, 1, 1); /* wl_display.delete_id */
    out_u32(&m, id);
    out_send(s, &m);
}
static void complete_callback(wl_server_t *s, uint32_t id,
                              uint32_t time_ms)
{
    out_msg_t m;
    out_begin(&m, id, 0); /* wl_callback.done */
    out_u32(&m, time_ms);
    out_send(s, &m);
    send_delete_id(s, id);
}

/* ---------------- object table ---------------- */

static wl_object_t *obj_find(wl_server_t *s, uint32_t id)
{
    for (int i = 0; i < WL_MAX_OBJECTS; i++)
        if (s->objs[i].used && s->objs[i].id == id)
            return &s->objs[i];
    return NULL;
}
static wl_object_t *obj_new(wl_server_t *s, uint32_t id, uint8_t type)
{
    if (id == 0 || id >= 0xff000000u || obj_find(s, id))
        return NULL;
    for (int i = 0; i < WL_MAX_OBJECTS; i++) {
        if (!s->objs[i].used) {
            memset(&s->objs[i], 0, sizeof(s->objs[i]));
            s->objs[i].used = 1;
            s->objs[i].id = id;
            s->objs[i].type = type;
            return &s->objs[i];
        }
    }
    return NULL;
}
static void obj_destroy(wl_server_t *s, wl_object_t *o)
{
    if (o->id == s->pointer_id)
        s->pointer_id = 0;
    if (o->id == s->keyboard_id)
        s->keyboard_id = 0;
    if (o->id == s->toplevel_id) {
        s->toplevel_id = 0;
        if (s->mapped) {
            s->mapped = 0;
            wl_action_t act;
            memset(&act, 0, sizeof(act));
            act.type = WL_ACT_UNMAP;
            if (s->host.action)
                s->host.action(s->host.user, &act);
        }
    }
    o->used = 0;
    o->id = 0;
    o->type = OBJ_NONE;
}

/* ---------------- argument reader ---------------- */

typedef struct {
    const uint8_t *p;
    uint32_t len; /* bytes remaining */
    int ok;
} reader_t;

static uint32_t rd_u32(reader_t *r)
{
    if (r->len < 4) {
        r->ok = 0;
        return 0;
    }
    uint32_t v;
    memcpy(&v, r->p, 4);
    r->p += 4;
    r->len -= 4;
    return v;
}
static int32_t rd_i32(reader_t *r) { return (int32_t)rd_u32(r); }
/* Copy a wire string into dst (truncated); returns 0 ok. */
static int rd_string(reader_t *r, char *dst, uint32_t dst_max)
{
    uint32_t n = rd_u32(r);
    if (!r->ok)
        return -1;
    if (n == 0) { /* null string */
        if (dst_max)
            dst[0] = '\0';
        return 0;
    }
    uint32_t padded = (n + 3) & ~3u;
    if (padded > r->len || padded < n) {
        r->ok = 0;
        return -1;
    }
    uint32_t copy = n - 1; /* drop NUL */
    if (copy >= dst_max)
        copy = dst_max - 1;
    memcpy(dst, r->p, copy);
    dst[copy] = '\0';
    r->p += padded;
    r->len -= padded;
    return 0;
}

/* ---------------- configure / present ---------------- */

void wl_server_configure(wl_server_t *s, int32_t w, int32_t h)
{
    if (s->dead || !s->toplevel_id || w <= 0 || h <= 0)
        return;
    wl_object_t *top = obj_find(s, s->toplevel_id);
    if (!top)
        return;
    wl_object_t *xs = NULL;
    for (int i = 0; i < WL_MAX_OBJECTS; i++)
        if (s->objs[i].used && s->objs[i].type == OBJ_XDG_SURFACE &&
            s->objs[i].toplevel_id == s->toplevel_id)
            xs = &s->objs[i];
    if (!xs)
        return;
    s->cfg_w = w;
    s->cfg_h = h;
    uint32_t states[1] = {4}; /* xdg_toplevel.state.activated */
    out_msg_t m;
    out_begin(&m, s->toplevel_id, 0); /* xdg_toplevel.configure */
    out_u32(&m, (uint32_t)w);
    out_u32(&m, (uint32_t)h);
    out_array(&m, states, sizeof(states));
    out_send(s, &m);
    uint32_t serial = next_serial(s);
    xs->configure_serial = serial;
    out_begin(&m, xs->id, 0); /* xdg_surface.configure */
    out_u32(&m, serial);
    out_send(s, &m);
}

void wl_server_presented(wl_server_t *s, uint32_t time_ms)
{
    if (s->pending_release) {
        out_msg_t m;
        out_begin(&m, s->pending_release, 0); /* wl_buffer.release */
        out_send(s, &m);
        s->pending_release = 0;
    }
    if (s->pending_frame_cb) {
        uint32_t id = s->pending_frame_cb;
        s->pending_frame_cb = 0;
        wl_object_t *cb = obj_find(s, id);
        if (cb)
            obj_destroy(s, cb);
        complete_callback(s, id, time_ms);
    }
}

void wl_server_close_request(wl_server_t *s)
{
    if (s->dead || !s->toplevel_id)
        return;
    out_msg_t m;
    out_begin(&m, s->toplevel_id, 1); /* xdg_toplevel.close */
    out_send(s, &m);
}

void wl_server_ping(wl_server_t *s)
{
    if (s->dead)
        return;
    for (int i = 0; i < WL_MAX_OBJECTS; i++) {
        if (s->objs[i].used && s->objs[i].type == OBJ_XDG_WM) {
            out_msg_t m;
            out_begin(&m, s->objs[i].id, 0); /* xdg_wm_base.ping */
            s->ping_serial = next_serial(s);
            out_u32(&m, s->ping_serial);
            out_send(s, &m);
            return;
        }
    }
}

/* ---------------- input events ---------------- */

static int32_t to_fixed(int32_t v) { return v << 8; }

void wl_server_pointer_enter(wl_server_t *s, int32_t x, int32_t y,
                             uint32_t time_ms)
{
    if (s->dead || !s->pointer_id || !s->surface_id)
        return;
    out_msg_t m;
    out_begin(&m, s->pointer_id, 0); /* wl_pointer.enter */
    out_u32(&m, next_serial(s));
    out_u32(&m, s->surface_id);
    out_u32(&m, (uint32_t)to_fixed(x));
    out_u32(&m, (uint32_t)to_fixed(y));
    out_send(s, &m);
    (void)time_ms;
}
void wl_server_pointer_leave(wl_server_t *s, uint32_t time_ms)
{
    (void)time_ms;
    if (s->dead || !s->pointer_id || !s->surface_id)
        return;
    out_msg_t m;
    out_begin(&m, s->pointer_id, 1); /* wl_pointer.leave */
    out_u32(&m, next_serial(s));
    out_u32(&m, s->surface_id);
    out_send(s, &m);
}
void wl_server_pointer_motion(wl_server_t *s, int32_t x, int32_t y,
                              uint32_t time_ms)
{
    if (s->dead || !s->pointer_id)
        return;
    out_msg_t m;
    out_begin(&m, s->pointer_id, 2); /* wl_pointer.motion */
    out_u32(&m, time_ms);
    out_u32(&m, (uint32_t)to_fixed(x));
    out_u32(&m, (uint32_t)to_fixed(y));
    out_send(s, &m);
    out_begin(&m, s->pointer_id, 5); /* wl_pointer.frame */
    out_send(s, &m);
}
void wl_server_pointer_button(wl_server_t *s, uint32_t button,
                              int down, uint32_t time_ms)
{
    if (s->dead || !s->pointer_id)
        return;
    out_msg_t m;
    out_begin(&m, s->pointer_id, 3); /* wl_pointer.button */
    out_u32(&m, next_serial(s));
    out_u32(&m, time_ms);
    out_u32(&m, button); /* evdev BTN_* */
    out_u32(&m, down ? 1 : 0);
    out_send(s, &m);
    out_begin(&m, s->pointer_id, 5); /* frame */
    out_send(s, &m);
}
void wl_server_keyboard_enter(wl_server_t *s, uint32_t time_ms)
{
    (void)time_ms;
    if (s->dead || !s->keyboard_id || !s->surface_id)
        return;
    out_msg_t m;
    out_begin(&m, s->keyboard_id, 1); /* wl_keyboard.enter */
    out_u32(&m, next_serial(s));
    out_u32(&m, s->surface_id);
    out_array(&m, NULL, 0); /* no keys held */
    out_send(s, &m);
}
void wl_server_keyboard_leave(wl_server_t *s, uint32_t time_ms)
{
    (void)time_ms;
    if (s->dead || !s->keyboard_id || !s->surface_id)
        return;
    out_msg_t m;
    out_begin(&m, s->keyboard_id, 2); /* wl_keyboard.leave */
    out_u32(&m, next_serial(s));
    out_u32(&m, s->surface_id);
    out_send(s, &m);
}
void wl_server_keyboard_key(wl_server_t *s, uint32_t evdev_code,
                            int down, uint32_t time_ms)
{
    if (s->dead || !s->keyboard_id)
        return;
    out_msg_t m;
    out_begin(&m, s->keyboard_id, 3); /* wl_keyboard.key */
    out_u32(&m, next_serial(s));
    out_u32(&m, time_ms);
    out_u32(&m, evdev_code);
    out_u32(&m, down ? 1 : 0);
    out_send(s, &m);
}
void wl_server_keyboard_modifiers(wl_server_t *s, uint32_t depressed,
                                  uint32_t latched, uint32_t locked,
                                  uint32_t group)
{
    if (s->dead || !s->keyboard_id)
        return;
    out_msg_t m;
    out_begin(&m, s->keyboard_id, 4); /* wl_keyboard.modifiers */
    out_u32(&m, next_serial(s));
    out_u32(&m, depressed);
    out_u32(&m, latched);
    out_u32(&m, locked);
    out_u32(&m, group);
    out_send(s, &m);
}

/* ---------------- request handling ---------------- */

static void handle_commit(wl_server_t *s, wl_object_t *surf)
{
    int is_toplevel_surface = surf->id == s->surface_id &&
                              s->toplevel_id != 0;
    uint32_t buf_id = surf->pending_buffer;
    surf->pending_buffer = 0;
    uint32_t frame_cb = surf->frame_cb;
    surf->frame_cb = 0;

    if (buf_id == 0xffffffffu) { /* null attach: unmap */
        surf->current_buffer = 0;
        if (is_toplevel_surface && s->mapped) {
            s->mapped = 0;
            wl_action_t act;
            memset(&act, 0, sizeof(act));
            act.type = WL_ACT_UNMAP;
            if (s->host.action)
                s->host.action(s->host.user, &act);
        }
        if (frame_cb) {
            wl_object_t *cb = obj_find(s, frame_cb);
            if (cb)
                obj_destroy(s, cb);
            complete_callback(s, frame_cb, 0);
        }
        return;
    }
    if (buf_id == 0) {
        /* Commit with no new buffer: damage-only or the initial
         * commit that triggers configure. Frame callback still
         * completes on present. */
        if (frame_cb) {
            if (s->pending_frame_cb) {
                uint32_t old = s->pending_frame_cb;
                wl_object_t *cb = obj_find(s, old);
                if (cb)
                    obj_destroy(s, cb);
                complete_callback(s, old, 0);
            }
            s->pending_frame_cb = frame_cb;
            if (!s->mapped)
                wl_server_presented(s, 0);
        }
        return;
    }
    wl_object_t *buf = obj_find(s, buf_id);
    if (!buf || buf->type != OBJ_BUFFER) {
        ERR_OBJECT(s, surf->id);
        return;
    }
    wl_object_t *pool = obj_find(s, buf->pool_id);
    if (!pool || pool->type != OBJ_POOL) {
        ERR_OBJECT(s, surf->id);
        return;
    }
    /* xdg-shell: a configure must be acked before committing a
     * buffer for the toplevel surface. */
    if (is_toplevel_surface && surf->xdg_surface_id) {
        wl_object_t *xs = obj_find(s, surf->xdg_surface_id);
        if (xs && xs->configure_serial != 0) {
            ERR_IMPL(s, surf->id, "commit before ack_configure");
            return;
        }
    }
    surf->current_buffer = buf_id;
    if (!is_toplevel_surface) {
        /* Non-toplevel surface (no subsurface support): accepted,
         * not composited, declared in docs/WAYLAND.md. */
        if (frame_cb) {
            wl_object_t *cb = obj_find(s, frame_cb);
            if (cb)
                obj_destroy(s, cb);
            complete_callback(s, frame_cb, 0);
        }
        out_msg_t m;
        out_begin(&m, buf_id, 0); /* release */
        out_send(s, &m);
        return;
    }
    wl_action_t act;
    memset(&act, 0, sizeof(act));
    act.type = s->mapped ? WL_ACT_PRESENT : WL_ACT_MAP;
    wl_object_t *top = obj_find(s, s->toplevel_id);
    if (top)
        memcpy(act.title, top->title, sizeof(act.title));
    act.w = buf->w;
    act.h = buf->h;
    act.stride = buf->stride;
    act.offset = buf->offset;
    act.format = buf->format;
    act.shm_id = pool->shm_id;
    int rc = s->host.action ? s->host.action(s->host.user, &act) : 0;
    if (rc != 0) {
        ERR_IMPL(s, surf->id, "host refused window");
        return;
    }
    s->mapped = 1;
    if (s->pending_frame_cb) {
        uint32_t old = s->pending_frame_cb;
        wl_object_t *cb = obj_find(s, old);
        if (cb)
            obj_destroy(s, cb);
        complete_callback(s, old, 0);
    }
    s->pending_frame_cb = frame_cb;
    s->pending_release = buf_id;
}

static void handle_message(wl_server_t *s, uint32_t id, uint16_t opcode,
                           const uint8_t *args, uint32_t args_len)
{
    reader_t r = {args, args_len, 1};
    wl_object_t *o = obj_find(s, id);
    if (!o) {
        ERR_OBJECT(s, id);
        return;
    }
    switch (o->type) {
    case OBJ_DISPLAY:
        if (opcode == 0) { /* sync(new_id callback) */
            uint32_t cb_id = rd_u32(&r);
            if (!r.ok || !obj_new(s, cb_id, OBJ_CALLBACK)) {
                ERR_METHOD(s, id);
                return;
            }
            wl_object_t *cb = obj_find(s, cb_id);
            obj_destroy(s, cb);
            complete_callback(s, cb_id, next_serial(s));
        } else if (opcode == 1) { /* get_registry(new_id) */
            uint32_t reg_id = rd_u32(&r);
            if (!r.ok || !obj_new(s, reg_id, OBJ_REGISTRY)) {
                ERR_METHOD(s, id);
                return;
            }
            for (size_t i = 0; i < N_GLOBALS; i++) {
                out_msg_t m;
                out_begin(&m, reg_id, 0); /* registry.global */
                out_u32(&m, g_globals[i].name);
                out_string(&m, g_globals[i].interface);
                out_u32(&m, g_globals[i].version);
                out_send(s, &m);
            }
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_REGISTRY:
        if (opcode != 0) { /* bind only */
            ERR_METHOD(s, id);
            return;
        }
        {
            uint32_t name = rd_u32(&r);
            char iface[32];
            if (rd_string(&r, iface, sizeof(iface)) != 0) {
                ERR_METHOD(s, id);
                return;
            }
            uint32_t version = rd_u32(&r);
            uint32_t new_id = rd_u32(&r);
            if (!r.ok) {
                ERR_METHOD(s, id);
                return;
            }
            const struct global_def *g = NULL;
            for (size_t i = 0; i < N_GLOBALS; i++)
                if (g_globals[i].name == name)
                    g = &g_globals[i];
            if (!g || strcmp(iface, g->interface) != 0 ||
                version == 0 || version > g->version) {
                ERR_IMPL(s, id, "unknown global");
                return;
            }
            if (!obj_new(s, new_id, g->type)) {
                ERR_METHOD(s, id);
                return;
            }
            if (g->type == OBJ_SHM) {
                for (uint32_t fmt = 0; fmt <= 1; fmt++) {
                    out_msg_t m;
                    out_begin(&m, new_id, 0); /* wl_shm.format */
                    out_u32(&m, fmt); /* ARGB8888, XRGB8888 */
                    out_send(s, &m);
                }
            } else if (g->type == OBJ_SEAT) {
                out_msg_t m;
                out_begin(&m, new_id, 0); /* wl_seat.capabilities */
                out_u32(&m, 1 | 2);       /* pointer | keyboard */
                out_send(s, &m);
                out_begin(&m, new_id, 1); /* wl_seat.name */
                out_string(&m, "seat0");
                out_send(s, &m);
            }
        }
        break;
    case OBJ_COMPOSITOR:
        if (opcode == 0) { /* create_surface(new_id) */
            uint32_t sid = rd_u32(&r);
            if (!r.ok || !obj_new(s, sid, OBJ_SURFACE)) {
                ERR_METHOD(s, id);
                return;
            }
        } else {
            ERR_IMPL(s, id, "create_region not supported");
        }
        break;
    case OBJ_SHM:
        if (opcode != 0) { /* create_pool(new_id, fd, size) */
            ERR_METHOD(s, id);
            return;
        }
        {
            uint32_t pool_id = rd_u32(&r);
            int32_t size = rd_i32(&r); /* fd is ancillary, not wire */
            if (!r.ok || size <= 0) {
                ERR_METHOD(s, id);
                return;
            }
            if (s->fd_count == 0) {
                ERR_IMPL(s, id, "create_pool without fd");
                return;
            }
            int64_t shm_id = s->fd_queue[s->fd_head];
            s->fd_head = (s->fd_head + 1) & 3;
            s->fd_count--;
            wl_object_t *pool = obj_new(s, pool_id, OBJ_POOL);
            if (!pool) {
                ERR_METHOD(s, id);
                return;
            }
            pool->shm_id = shm_id;
            pool->pool_size = size;
        }
        break;
    case OBJ_POOL:
        if (opcode == 0) { /* create_buffer */
            uint32_t buf_id = rd_u32(&r);
            int32_t offset = rd_i32(&r);
            int32_t w = rd_i32(&r);
            int32_t h = rd_i32(&r);
            int32_t stride = rd_i32(&r);
            uint32_t format = rd_u32(&r);
            if (!r.ok || w <= 0 || h <= 0 ||
                (int64_t)stride < (int64_t)w * 4 ||
                offset < 0 || format > 1 ||
                (int64_t)offset + (int64_t)stride * (h - 1) +
                        (int64_t)w * 4 >
                    o->pool_size) {
                ERR_IMPL(s, id, "invalid buffer geometry");
                return;
            }
            wl_object_t *buf = obj_new(s, buf_id, OBJ_BUFFER);
            if (!buf) {
                ERR_METHOD(s, id);
                return;
            }
            buf->pool_id = id;
            buf->offset = (uint32_t)offset;
            buf->w = w;
            buf->h = h;
            buf->stride = stride / 4; /* store pixels */
            buf->format = format;
        } else if (opcode == 1) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 2) { /* resize(size): growth only,
                                     bounded by the memfd the host
                                     maps; pool_size is the claim */
            int32_t size = rd_i32(&r);
            if (!r.ok || size < o->pool_size) {
                ERR_IMPL(s, id, "pool resize shrink unsupported");
                return;
            }
            o->pool_size = size;
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_BUFFER:
        if (opcode == 0) { /* destroy */
            if (s->pending_release == id)
                s->pending_release = 0;
            obj_destroy(s, o);
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_SURFACE:
        switch (opcode) {
        case 0: /* destroy */
            if (o->id == s->surface_id && s->mapped) {
                s->mapped = 0;
                wl_action_t act;
                memset(&act, 0, sizeof(act));
                act.type = WL_ACT_UNMAP;
                if (s->host.action)
                    s->host.action(s->host.user, &act);
            }
            obj_destroy(s, o);
            break;
        case 1: { /* attach(buffer, x, y) */
            uint32_t buf_id = rd_u32(&r);
            (void)rd_i32(&r);
            (void)rd_i32(&r);
            if (!r.ok) {
                ERR_METHOD(s, id);
                return;
            }
            if (buf_id == 0) {
                o->pending_buffer = 0xffffffffu;
            } else {
                wl_object_t *buf = obj_find(s, buf_id);
                if (!buf || buf->type != OBJ_BUFFER) {
                    ERR_OBJECT(s, id);
                    return;
                }
                o->pending_buffer = buf_id;
            }
            break;
        }
        case 2: /* damage(x,y,w,h): full redraw in this subset */
            (void)rd_i32(&r); (void)rd_i32(&r);
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 3: { /* frame(new_id callback) */
            uint32_t cb_id = rd_u32(&r);
            if (!r.ok || !obj_new(s, cb_id, OBJ_CALLBACK)) {
                ERR_METHOD(s, id);
                return;
            }
            o->frame_cb = cb_id;
            break;
        }
        case 4: /* set_opaque_region(region|null): ignored, the
                   desktop blends the whole surface (declared) */
        case 5: /* set_input_region: whole surface is input */
            (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 6: /* commit */
            handle_commit(s, o);
            break;
        case 7: { /* set_buffer_transform(int): only normal(0) */
            int32_t t = rd_i32(&r);
            if (!r.ok || t != 0)
                ERR_IMPL(s, id, "buffer transform unsupported");
            break;
        }
        case 8: { /* set_buffer_scale(int): only 1 */
            int32_t sc = rd_i32(&r);
            if (!r.ok || sc != 1)
                ERR_IMPL(s, id, "buffer scale unsupported");
            break;
        }
        case 9: /* damage_buffer(x,y,w,h) */
            (void)rd_i32(&r); (void)rd_i32(&r);
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 10: /* offset(x,y): accepted, not applied (declared) */
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        default:
            ERR_METHOD(s, id);
            break;
        }
        break;
    case OBJ_XDG_WM:
        if (opcode == 0) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 1) { /* get_xdg_surface(new_id, surf) */
            uint32_t xs_id = rd_u32(&r);
            uint32_t surf_id = rd_u32(&r);
            wl_object_t *surf = obj_find(s, surf_id);
            if (!r.ok || !surf || surf->type != OBJ_SURFACE ||
                surf->xdg_surface_id != 0) {
                ERR_IMPL(s, id, "bad surface for xdg_surface");
                return;
            }
            wl_object_t *xs = obj_new(s, xs_id, OBJ_XDG_SURFACE);
            if (!xs) {
                ERR_METHOD(s, id);
                return;
            }
            xs->surface_id = surf_id;
            surf->xdg_surface_id = xs_id;
        } else if (opcode == 2) { /* pong(serial) */
            (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_XDG_SURFACE:
        if (opcode == 0) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 1) { /* get_toplevel(new_id) */
            uint32_t top_id = rd_u32(&r);
            if (!r.ok || o->toplevel_id != 0 || s->toplevel_id != 0) {
                ERR_IMPL(s, id,
                         "one toplevel per client (desktop rule)");
                return;
            }
            wl_object_t *top = obj_new(s, top_id, OBJ_TOPLEVEL);
            if (!top) {
                ERR_METHOD(s, id);
                return;
            }
            o->toplevel_id = top_id;
            s->toplevel_id = top_id;
            s->surface_id = o->surface_id;
            /* Initial configure; client acks then commits. */
            wl_server_configure(s, s->default_w, s->default_h);
        } else if (opcode == 2) { /* get_popup: unsupported */
            ERR_IMPL(s, id, "popup not supported");
        } else if (opcode == 3) { /* set_window_geometry: ignored,
                                     window is the buffer */
            (void)rd_i32(&r); (void)rd_i32(&r);
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
        } else if (opcode == 4) { /* ack_configure(serial) */
            uint32_t serial = rd_u32(&r);
            if (!r.ok || serial != o->configure_serial) {
                ERR_IMPL(s, id, "ack of unknown configure serial");
                return;
            }
            o->configure_serial = 0;
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_TOPLEVEL:
        switch (opcode) {
        case 0: /* destroy */
            obj_destroy(s, o);
            break;
        case 1: { /* set_parent(toplevel|null) */
            uint32_t parent = rd_u32(&r);
            if (!r.ok || parent != 0)
                ERR_IMPL(s, id, "parent toplevel unsupported");
            break;
        }
        case 2: { /* set_title(string) */
            char title[64];
            if (rd_string(&r, title, sizeof(title)) != 0) {
                ERR_METHOD(s, id);
                return;
            }
            /* Title reaches desktop printf/serial markers:
             * strip control bytes so a client cannot forge
             * log/marker lines (audit swarm2 G). */
            for (int i = 0; title[i]; i++)
                if ((uint8_t)title[i] < 0x20 ||
                    (uint8_t)title[i] == 0x7f)
                    title[i] = '?';
            memcpy(o->title, title, sizeof(o->title));
            wl_action_t act;
            memset(&act, 0, sizeof(act));
            act.type = WL_ACT_TITLE;
            memcpy(act.title, title, sizeof(act.title));
            if (s->host.action)
                s->host.action(s->host.user, &act);
            break;
        }
        case 3: { /* set_app_id(string): recorded nowhere, accepted */
            char app_id[64];
            if (rd_string(&r, app_id, sizeof(app_id)) != 0)
                ERR_METHOD(s, id);
            break;
        }
        case 7: /* set_min_size(w,h) */
        case 8: /* set_max_size(w,h): WM clamps natively */
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 4: /* show_window_menu(seat, serial, x, y) */
            (void)rd_u32(&r); (void)rd_u32(&r);
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 5: /* move(seat, serial): WM titlebar drag instead */
        case 6: /* resize(seat, serial, edges) */
            (void)rd_u32(&r); (void)rd_u32(&r);
            if (opcode == 6)
                (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 9:  /* set_maximized */
        case 10: /* unset_maximized */
        case 11: /* set_fullscreen(output|null) */
            if (opcode == 11)
                (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 12: /* unset_fullscreen */
        case 13: /* set_minimized */
            break;
        default:
            ERR_METHOD(s, id);
            break;
        }
        break;
    case OBJ_SEAT:
        if (opcode == 0) { /* get_pointer(new_id) */
            uint32_t pid = rd_u32(&r);
            if (!r.ok || !obj_new(s, pid, OBJ_POINTER)) {
                ERR_METHOD(s, id);
                return;
            }
            s->pointer_id = pid;
        } else if (opcode == 1) { /* get_keyboard(new_id) */
            uint32_t kid = rd_u32(&r);
            if (!r.ok || !obj_new(s, kid, OBJ_KEYBOARD)) {
                ERR_METHOD(s, id);
                return;
            }
            s->keyboard_id = kid;
            /* No wl_keyboard.keymap event: declared deviation
             * (no server->client fd in this transport). */
        } else if (opcode == 3) { /* release */
            obj_destroy(s, o);
        } else {
            ERR_IMPL(s, id, "touch not supported");
        }
        break;
    case OBJ_POINTER:
        if (opcode == 0) { /* set_cursor(serial, surface, x, y):
                              desktop cursor is used (declared) */
            (void)rd_u32(&r); (void)rd_u32(&r);
            (void)rd_i32(&r); (void)rd_i32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
        } else if (opcode == 1) { /* release */
            obj_destroy(s, o);
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_KEYBOARD:
        if (opcode == 0) /* release */
            obj_destroy(s, o);
        else
            ERR_METHOD(s, id);
        break;
    case OBJ_CALLBACK:
    default:
        ERR_METHOD(s, id);
        break;
    }
}

/* ---------------- public entry ---------------- */

void wl_server_init(wl_server_t *s, const wl_host_t *host)
{
    memset(s, 0, sizeof(*s));
    s->host = *host;
    s->default_w = 480;
    s->default_h = 320;
    wl_object_t *d = obj_new(s, 1, OBJ_DISPLAY);
    (void)d;
}
void wl_server_set_default_size(wl_server_t *s, int32_t w, int32_t h)
{
    if (w > 0 && h > 0) {
        s->default_w = w;
        s->default_h = h;
    }
}
void wl_server_feed_fd(wl_server_t *s, int64_t shm_id)
{
    if (s->fd_count >= 4) {
        ERR_IMPL(s, 1, "too many fds in flight");
        return;
    }
    s->fd_queue[(s->fd_head + s->fd_count) & 3] = shm_id;
    s->fd_count++;
}
int wl_server_dead(const wl_server_t *s) { return s->dead; }
int wl_server_mapped(const wl_server_t *s) { return s->mapped; }

void wl_server_feed(wl_server_t *s, const uint8_t *data, uint32_t len)
{
    if (s->dead)
        return;
    if (len > WL_INBUF_MAX - s->inlen) {
        ERR_IMPL(s, 1, "message too large");
        return;
    }
    memcpy(s->inbuf + s->inlen, data, len);
    s->inlen += len;
    while (s->inlen >= 8 && !s->dead) {
        uint32_t id, hdr2;
        memcpy(&id, s->inbuf, 4);
        memcpy(&hdr2, s->inbuf + 4, 4);
        uint16_t opcode = (uint16_t)(hdr2 & 0xffff);
        uint32_t size = hdr2 >> 16;
        if (size < 8 || (size & 3) != 0 || size > WL_INBUF_MAX) {
            ERR_IMPL(s, id, "invalid message size");
            return;
        }
        if (s->inlen < size)
            break; /* wait for the rest */
        /* Copy out: handling may feed back via host actions. */
        uint8_t msg[WL_INBUF_MAX];
        memcpy(msg, s->inbuf, size);
        memmove(s->inbuf, s->inbuf + size, s->inlen - size);
        s->inlen -= size;
        handle_message(s, id, opcode, msg + 8, size - 8);
    }
}

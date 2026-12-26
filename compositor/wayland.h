/* Wayland subset server (SWARM track F). See docs/WAYLAND.md for
 * the design, the implemented subset and the declared deviations.
 *
 * Pure protocol state machine: no kernel/desktop dependencies, so
 * it is host-tested (tests/host/test_wayland.c) and hosted by the
 * ring-3 desktop compositor (apps/desktop.c hook). The host feeds
 * raw wire bytes (plus shm ids translated from SCM_RIGHTS memfds by
 * the kernel transport) and receives wire bytes to send back plus
 * window actions to apply on its own window manager. */
#ifndef TUSHI_WAYLAND_H
#define TUSHI_WAYLAND_H

#include <stdint.h>

/* Transport fragment shared by kernel (kernel/syscall.c), desktop
 * and this header: the client<->desktop byte stream is fragmented
 * over the native 56-byte IPC mailbox. shm_id >= 0 carries one
 * SCM_RIGHTS memfd translated to a native shm object id; -1 none.
 * flags bit0: stream close (client socket closed). */
#define WL_FRAG_MAGIC 0x574c4652u /* "WLFR" */
#define WL_FRAG_DATA_MAX 40
#define WL_FRAG_FLAG_CLOSE 1u
typedef struct {
    uint32_t magic;
    uint32_t flags;
    int32_t shm_id;
    uint32_t len; /* valid bytes in data[] */
    uint8_t data[WL_FRAG_DATA_MAX];
} wl_fragment_t;
_Static_assert(sizeof(wl_fragment_t) == 56,
               "fragment must fit one IPC payload");

enum wl_action_type {
    WL_ACT_MAP = 1,    /* first buffer commit: create the window */
    WL_ACT_PRESENT,    /* buffer commit while mapped: redraw */
    WL_ACT_UNMAP,      /* commit without buffer / toplevel gone */
    WL_ACT_TITLE       /* set_title (also before map) */
};

typedef struct {
    int type; /* enum wl_action_type */
    char title[64];
    int32_t w, h;
    int32_t stride;    /* pixels per row in the pool */
    uint32_t offset;   /* byte offset of buffer in pool */
    uint32_t format;   /* wl_shm format: 0 ARGB8888, 1 XRGB8888 */
    int64_t shm_id;    /* native shm object backing the pool */
} wl_action_t;

typedef struct {
    void *user;
    /* Wire bytes for the client. */
    void (*send)(void *user, const uint8_t *data, uint32_t len);
    /* Window action for the host WM. Return 0 on success; on
     * failure the server sends a protocol error and dies. */
    int (*action)(void *user, const wl_action_t *act);
} wl_host_t;

#define WL_MAX_OBJECTS 64
#define WL_INBUF_MAX 8192

typedef struct {
    uint32_t id;
    uint8_t type;
    uint8_t used;
    /* pool */
    int64_t shm_id;
    int32_t pool_size;
    /* buffer */
    uint32_t pool_id;
    uint32_t offset;
    int32_t w, h, stride;
    uint32_t format;
    /* surface */
    uint32_t pending_buffer; /* 0 = none, 0xffffffff = null attach */
    uint32_t current_buffer;
    uint32_t frame_cb;
    uint32_t xdg_surface_id;
    /* xdg_surface */
    uint32_t surface_id;
    uint32_t toplevel_id;
    uint32_t configure_serial; /* pending ack, 0 = none */
    /* toplevel */
    char title[64];
} wl_object_t;

typedef struct {
    wl_host_t host;
    wl_object_t objs[WL_MAX_OBJECTS];
    uint8_t inbuf[WL_INBUF_MAX];
    uint32_t inlen;
    int64_t fd_queue[4]; /* shm ids from SCM_RIGHTS, FIFO */
    int fd_head, fd_count;
    uint32_t serial;
    int dead;            /* protocol error / closed: host drops us */
    int mapped;
    uint32_t toplevel_id;
    uint32_t surface_id;
    uint32_t pointer_id, keyboard_id;
    uint32_t pending_frame_cb;   /* completed by wl_server_presented */
    uint32_t pending_release;    /* buffer released on presented */
    int32_t default_w, default_h; /* initial configure size */
    int32_t cfg_w, cfg_h;         /* last configure sent */
    uint32_t ping_serial;
} wl_server_t;

void wl_server_init(wl_server_t *s, const wl_host_t *host);
/* Suggested initial window size for the first configure. */
void wl_server_set_default_size(wl_server_t *s, int32_t w, int32_t h);
/* Queue one SCM_RIGHTS memfd (as native shm id) ahead of the bytes
 * of the sendmsg that carried it. */
void wl_server_feed_fd(wl_server_t *s, int64_t shm_id);
/* Feed raw wire bytes from the client. */
void wl_server_feed(wl_server_t *s, const uint8_t *data, uint32_t len);
int wl_server_dead(const wl_server_t *s);
int wl_server_mapped(const wl_server_t *s);
/* Host composited the committed buffer: complete the frame
 * callback and release the buffer. time_ms is the callback arg. */
void wl_server_presented(wl_server_t *s, uint32_t time_ms);
/* Host WM resize / initial configure (w,h > 0). */
void wl_server_configure(wl_server_t *s, int32_t w, int32_t h);
/* Host WM close button: xdg_toplevel.close. */
void wl_server_close_request(wl_server_t *s);
/* Periodic liveness: xdg_wm_base.ping (pong is accepted, not
 * enforced in this subset). */
void wl_server_ping(wl_server_t *s);
/* Input from the host WM. Coordinates are surface-local, fixed
 * point is computed here. Button/key codes are evdev codes. */
void wl_server_pointer_enter(wl_server_t *s, int32_t x, int32_t y,
                             uint32_t time_ms);
void wl_server_pointer_leave(wl_server_t *s, uint32_t time_ms);
void wl_server_pointer_motion(wl_server_t *s, int32_t x, int32_t y,
                              uint32_t time_ms);
void wl_server_pointer_button(wl_server_t *s, uint32_t button,
                              int down, uint32_t time_ms);
void wl_server_keyboard_enter(wl_server_t *s, uint32_t time_ms);
void wl_server_keyboard_leave(wl_server_t *s, uint32_t time_ms);
void wl_server_keyboard_key(wl_server_t *s, uint32_t evdev_code,
                            int down, uint32_t time_ms);
void wl_server_keyboard_modifiers(wl_server_t *s, uint32_t depressed,
                                  uint32_t latched, uint32_t locked,
                                  uint32_t group);

#endif /* TUSHI_WAYLAND_H */

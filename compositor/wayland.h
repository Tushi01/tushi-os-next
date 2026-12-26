/* Wayland subset server (SWARM track F + WAYLAND2). See
 * docs/WAYLAND.md for the design, the implemented subset and
 * the declared deviations.
 *
 * Pure protocol state machine: no kernel/desktop dependencies, so
 * it is host-tested (tests/host/test_wayland.c) and hosted by the
 * ring-3 desktop compositor (apps/desktop.c hook). The host feeds
 * raw wire bytes (plus fd tokens translated from SCM_RIGHTS by
 * the kernel transport) and receives wire bytes to send back plus
 * window actions to apply on its own window manager. A real
 * libwayland-client (vendored, tests/compat/linux/wayland-client)
 * speaks to this server in the boot test. */
#ifndef TUSHI_WAYLAND_H
#define TUSHI_WAYLAND_H

#include <stdint.h>

/* Transport fragment shared by kernel (kernel/syscall.c), desktop
 * and this header: the client<->desktop byte stream is fragmented
 * over the native 56-byte IPC mailbox. shm_id carries one
 * SCM_RIGHTS fd translated by the kernel: a native shm object id
 * when flags has WL_FRAG_FLAG_FD_SHM, an encoded pipe fd when
 * WL_FRAG_FLAG_FD_PIPE; -1 and no FD flag = no fd. The fd flag
 * rides the first fragment of the message that carries the fd
 * argument. flags bit0: stream close (client socket closed);
 * desktop->kernel FD_PIPE|CLOSE releases a pipe fd the desktop
 * could not deliver (selection owner gone). */
#define WL_FRAG_MAGIC 0x574c4652u /* "WLFR" */
#define WL_FRAG_DATA_MAX 40
#define WL_FRAG_FLAG_CLOSE 1u
#define WL_FRAG_FLAG_FD_SHM 2u
#define WL_FRAG_FLAG_FD_PIPE 4u
typedef struct {
    uint32_t magic;
    uint32_t flags;
    int32_t shm_id;
    uint32_t len; /* valid bytes in data[] */
    uint8_t data[WL_FRAG_DATA_MAX];
} wl_fragment_t;
_Static_assert(sizeof(wl_fragment_t) == 56,
               "fragment must fit one IPC payload");

/* fd token kinds (wl_server_feed_fd_kind / host send_fd). */
enum wl_fd_kind {
    WL_FD_SHM = 1,  /* token = native shm object id (memfd) */
    WL_FD_PIPE = 2  /* token = encoded pipe fd (clipboard) */
};

enum wl_action_type {
    WL_ACT_MAP = 1,    /* first buffer commit: create the window */
    WL_ACT_PRESENT,    /* buffer commit while mapped: redraw */
    WL_ACT_UNMAP,      /* commit without buffer / toplevel gone */
    WL_ACT_TITLE,      /* set_title (also before map) */
    WL_ACT_MAXIMIZE    /* set/unset_maximized: w = 1 maximize,
                          0 restore; host answers with a configure
                          resize through its WM geometry */
};

typedef struct {
    int type; /* enum wl_action_type */
    char title[64];
    int32_t w, h;
    int32_t stride;    /* pixels per row in the pool */
    uint32_t offset;   /* byte offset of buffer in pool */
    uint32_t format;   /* wl_shm format: 0 ARGB8888, 1 XRGB8888 */
    int64_t shm_id;    /* native shm object backing the pool */
    /* The one subsurface (WAYLAND2), composited over the parent
     * at (sub_x, sub_y) when has_sub. Same field meanings. */
    int has_sub;
    int32_t sub_x, sub_y, sub_w, sub_h, sub_stride;
    uint32_t sub_offset, sub_format;
    int64_t sub_shm_id;
} wl_action_t;

typedef struct {
    void *user;
    /* Wire bytes for the client. */
    void (*send)(void *user, const uint8_t *data, uint32_t len);
    /* Wire bytes whose message carries one fd argument
     * (wl_keyboard.keymap, wl_data_source.send): token/kind are
     * delivered to the client as SCM_RIGHTS ancillary data on
     * the same stream. NULL = fd events are not sent (declared:
     * no keymap, clipboard transfer unavailable). */
    void (*send_fd)(void *user, const uint8_t *data, uint32_t len,
                    int kind, int64_t token);
    /* Window action for the host WM. Return 0 on success; on
     * failure the server sends a protocol error and dies. */
    int (*action)(void *user, const wl_action_t *act);
    /* Create an fd token holding the keymap text (a shm object
     * the client mmaps read-only). 0 on success. NULL = no
     * wl_keyboard.keymap event (declared deviation). */
    int (*keymap_fd)(void *user, const char *text, uint32_t len,
                     int64_t *token_out);
    /* This client set (n_mimes > 0) or cleared (0) the
     * selection. The host relays it to other clients with
     * wl_server_remote_selection. NULL = selection is visible
     * to this client only. */
    void (*selection_changed)(void *user,
                              const char *const *mimes, int n_mimes);
    /* A remote selection offer was asked to receive: the host
     * routes (mime, kind, token) to the owner client with
     * wl_server_selection_send. Return 0 if routed. NULL =
     * remote clipboard transfer unavailable. */
    int (*selection_receive)(void *user, const char *mime,
                             int kind, int64_t token);
} wl_host_t;

#define WL_MAX_OBJECTS 64
#define WL_INBUF_MAX 8192
#define WL_MAX_MIMES 4

typedef struct {
    uint32_t id;
    uint8_t type;
    uint8_t used;
    uint32_t version; /* bound version (globals) / seat version */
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
    uint32_t subsurface_id;  /* role object, 0 = none */
    uint32_t parent_surface; /* subsurface role: parent surface */
    int32_t sub_x, sub_y;           /* pending position */
    int32_t sub_applied_x, sub_applied_y;
    int sub_sync;                   /* sync mode (default) */
    uint32_t sub_pending_applied;   /* sync: buffer awaiting
                                       parent commit, 0xffffffff
                                       = null attach */
    uint32_t sub_pending_cb;        /* sync: frame cb awaiting */
    /* xdg_surface */
    uint32_t surface_id;
    uint32_t toplevel_id;
    uint32_t configure_serial; /* pending ack, 0 = none */
    /* toplevel */
    char title[64];
    /* subsurface role */
    /* (surface_id/parent in surface fields of the surface obj;
     *  here surface_id = the subsurface's surface) */
    uint32_t offer_source; /* data offer: own source id, 0=remote */
    /* data source / data offer mime types */
    char mimes[WL_MAX_MIMES][48];
    int n_mimes;
} wl_object_t;

typedef struct {
    wl_host_t host;
    wl_object_t objs[WL_MAX_OBJECTS];
    uint8_t inbuf[WL_INBUF_MAX];
    uint32_t inlen;
    struct { int64_t token; int kind; } fd_queue[4];
    int fd_head, fd_count;
    uint32_t serial;
    int dead;            /* protocol error / closed: host drops us */
    uint32_t err_object, err_code; /* last wl_display.error */
    char err_msg[48];
    int mapped;
    uint32_t toplevel_id;
    uint32_t surface_id;
    uint32_t pointer_id, keyboard_id;
    uint32_t output_id;          /* bound wl_output, 0 = none */
    int32_t output_w, output_h;  /* host framebuffer size */
    uint32_t sub_surface_id;     /* the one subsurface surface */
    uint32_t data_device_id;
    uint32_t selection_source_id; /* own wl_data_source or 0 */
    uint32_t remote_offer_id;     /* wl_data_offer for a remote
                                     selection; server-allocated
                                     id >= 0xff000000, announced
                                     via wl_data_device.data_offer */
    uint32_t next_server_id;
    char remote_mimes[WL_MAX_MIMES][48];
    int n_remote_mimes;   /* pending remote selection, -1 = none */
    uint32_t pending_cbs[8];      /* frame callbacks awaiting
                                     present */
    int n_pending_cbs;
    uint32_t pending_releases[8]; /* buffers awaiting release */
    int n_pending_releases;
    int32_t default_w, default_h; /* initial configure size */
    int32_t cfg_w, cfg_h;         /* last configure sent */
    uint32_t cfg_states;          /* xdg state bitmask (1<<state) */
    uint32_t ping_serial;
} wl_server_t;

void wl_server_init(wl_server_t *s, const wl_host_t *host);
/* Suggested initial window size for the first configure. */
void wl_server_set_default_size(wl_server_t *s, int32_t w, int32_t h);
/* Framebuffer size reported by wl_output. */
void wl_server_set_output_size(wl_server_t *s, int32_t w, int32_t h);
/* Queue one SCM_RIGHTS fd token ahead of the bytes of the
 * sendmsg that carried it. wl_server_feed_fd = shm token. */
void wl_server_feed_fd(wl_server_t *s, int64_t shm_id);
void wl_server_feed_fd_kind(wl_server_t *s, int64_t token, int kind);
/* Feed raw wire bytes from the client. */
void wl_server_feed(wl_server_t *s, const uint8_t *data, uint32_t len);
int wl_server_dead(const wl_server_t *s);
/* Last protocol error as "obj=<id> code=<n> <msg>" (static buf). */
const char *wl_server_last_error(const wl_server_t *s);
int wl_server_mapped(const wl_server_t *s);
/* Host composited the committed buffer(s): complete frame
 * callbacks and release buffers. time_ms is the callback arg. */
void wl_server_presented(wl_server_t *s, uint32_t time_ms);
/* Host WM resize / initial configure (w,h > 0). States variant
 * takes an xdg_toplevel.state bitmask (maximized=1<<1,
 * resizing=1<<3, activated=1<<4); plain configure = activated. */
void wl_server_configure(wl_server_t *s, int32_t w, int32_t h);
void wl_server_configure_states(wl_server_t *s, int32_t w,
                                int32_t h, uint32_t states_mask);
/* Host WM close button: xdg_toplevel.close. */
void wl_server_close_request(wl_server_t *s);
/* Periodic liveness: xdg_wm_base.ping (pong is accepted, not
 * enforced in this subset). */
void wl_server_ping(wl_server_t *s);
/* Clipboard relay (host-coordinated, see wl_host_t): another
 * client owns the selection with these mimes (n=0 clears);
 * this client's data device gets data_offer/offer/selection.
 * wl_server_selection_send: a receiver asked for the selection
 * this client owns; emit wl_data_source.send(mime, fd).
 * wl_server_selection_cancelled: another client replaced this
 * client's selection; emit wl_data_source.cancelled. */
void wl_server_remote_selection(wl_server_t *s,
                                const char *const *mimes, int n_mimes);
void wl_server_selection_send(wl_server_t *s, const char *mime,
                              int kind, int64_t token);
void wl_server_selection_cancelled(wl_server_t *s);
/* The xkb keymap text sent with wl_keyboard.keymap (format
 * xkb_v1). Exposed for host tests. */
const char *wl_server_keymap_text(uint32_t *len_out);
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

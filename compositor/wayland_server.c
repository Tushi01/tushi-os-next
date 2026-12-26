/* Wayland subset server: see compositor/wayland.h + docs/WAYLAND.md.
 * Real Wayland wire format and opcodes for the declared subset;
 * anything outside it is a protocol error, never a fake success.
 * WAYLAND2 extensions: wl_output, wl_subcompositor (one
 * subsurface), wl_data_device_manager clipboard (selection +
 * fd transfer), wl_keyboard keymap (xkb_v1), xdg maximize
 * configure resize. A real libwayland-client is the boot proof. */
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
    OBJ_CALLBACK,
    OBJ_OUTPUT,
    OBJ_SUBCOMPOSITOR,
    OBJ_SUBSURFACE,
    OBJ_DATA_MANAGER,
    OBJ_DATA_SOURCE,
    OBJ_DATA_DEVICE,
    OBJ_DATA_OFFER
};

/* Globals: name, interface, advertised version. Versions are
 * the subset actually implemented (events are gated on the
 * bound version where the protocol requires it). */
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
    {4, "wl_seat", 7, OBJ_SEAT},
    {5, "wl_output", 4, OBJ_OUTPUT},
    {6, "wl_subcompositor", 1, OBJ_SUBCOMPOSITOR},
    {7, "wl_data_device_manager", 3, OBJ_DATA_MANAGER},
};
#define N_GLOBALS (sizeof(g_globals) / sizeof(g_globals[0]))

/* Minimal honest xkb keymap (xkb_v1): evdev keycodes + 8,
 * US symbols for the keys the PS/2 driver can produce
 * (letters, digits, space, enter, esc, backspace, tab,
 * shift/ctrl/alt/caps, F1-F10, arrows, home, delete).
 * Validated by compiling it with xkbcomp on the host;
 * xkbcommon itself is not vendored (NOT TESTED in guest).
 * Modifier indices match the wl_keyboard.modifiers mask the
 * desktop sends: Shift=1, Lock=2, Control=4, Mod1(Alt)=8. */
static const char g_keymap[] =
    "xkb_keymap {\n"
    "xkb_keycodes \"tushi\" {\n"
    "    minimum = 8;\n"
    "    maximum = 255;\n"
    "    <ESC> = 9;\n"
    "    <AE01> = 10; <AE02> = 11; <AE03> = 12; <AE04> = 13;\n"
    "    <AE05> = 14; <AE06> = 15; <AE07> = 16; <AE08> = 17;\n"
    "    <AE09> = 18; <AE10> = 19; <AE11> = 20; <AE12> = 21;\n"
    "    <BKSP> = 22;\n"
    "    <TAB> = 23;\n"
    "    <AD01> = 24; <AD02> = 25; <AD03> = 26; <AD04> = 27;\n"
    "    <AD05> = 28; <AD06> = 29; <AD07> = 30; <AD08> = 31;\n"
    "    <AD09> = 32; <AD10> = 33; <AD11> = 34; <AD12> = 35;\n"
    "    <RTRN> = 36;\n"
    "    <LCTL> = 37;\n"
    "    <AC01> = 38; <AC02> = 39; <AC03> = 40; <AC04> = 41;\n"
    "    <AC05> = 42; <AC06> = 43; <AC07> = 44; <AC08> = 45;\n"
    "    <AC09> = 46; <AC10> = 47; <AC11> = 48;\n"
    "    <LFSH> = 50;\n"
    "    <AB01> = 52; <AB02> = 53; <AB03> = 54; <AB04> = 55;\n"
    "    <AB05> = 56; <AB06> = 57; <AB07> = 58; <AB08> = 59;\n"
    "    <AB09> = 60; <AB10> = 61;\n"
    "    <SPCE> = 65;\n"
    "    <CAPS> = 66;\n"
    "    <FK01> = 67; <FK02> = 68; <FK03> = 69; <FK04> = 70;\n"
    "    <FK05> = 71; <FK06> = 72; <FK07> = 73; <FK08> = 74;\n"
    "    <FK09> = 75; <FK10> = 76;\n"
    "    <LALT> = 64;\n"
    "    <UP> = 111; <LEFT> = 113; <RGHT> = 114; <DOWN> = 116;\n"
    "    <HOME> = 110; <DELE> = 119;\n"
    "    indicator 1 = \"Caps Lock\";\n"
    "};\n"
    "xkb_types \"tushi\" {\n"
    "    virtual_modifiers Alt,Meta,Super,Hyper;\n"
    "    type \"ONE_LEVEL\" {\n"
    "        modifiers = none;\n"
    "        level_name[Level1] = \"Any\";\n"
    "    };\n"
    "    type \"ALPHABETIC\" {\n"
    "        modifiers = Shift+Lock;\n"
    "        map[Shift] = Level2;\n"
    "        map[Lock] = Level2;\n"
    "        level_name[Level1] = \"Base\";\n"
    "        level_name[Level2] = \"Caps\";\n"
    "    };\n"
    "    type \"TWO_LEVEL\" {\n"
    "        modifiers = Shift;\n"
    "        map[Shift] = Level2;\n"
    "        level_name[Level1] = \"Base\";\n"
    "        level_name[Level2] = \"Shift\";\n"
    "    };\n"
    "};\n"
    "xkb_compat \"tushi\" {\n"
    "    virtual_modifiers Alt,Meta,Super,Hyper;\n"
    "    interpret.useModMapMods = AnyLevel;\n"
    "    interpret.repeat = False;\n"
    "    interpret Shift_L+AnyOfOrNone(all) {\n"
    "        action = SetMods(modifiers=Shift, clearLocks);\n"
    "    };\n"
    "    interpret Shift_R+AnyOfOrNone(all) {\n"
    "        action = SetMods(modifiers=Shift, clearLocks);\n"
    "    };\n"
    "    interpret Caps_Lock+AnyOfOrNone(all) {\n"
    "        action = LockMods(modifiers=Lock);\n"
    "    };\n"
    "    interpret Control_L+AnyOfOrNone(all) {\n"
    "        action = SetMods(modifiers=Control, clearLocks);\n"
    "    };\n"
    "    interpret Alt_L+AnyOfOrNone(all) {\n"
    "        virtualModifier = Alt;\n"
    "        action = SetMods(modifiers=modMapMods, clearLocks);\n"
    "    };\n"
    "    indicator \"Caps Lock\" {\n"
    "        modifiers = Lock;\n"
    "    };\n"
    "};\n"
    "xkb_symbols \"tushi\" {\n"
    "    name[Group1] = \"Tushi (US, minimal)\";\n"
    "    key <ESC>  { [ Escape ] };\n"
    "    key <AE01> { type = \"TWO_LEVEL\", [ 1, exclam ] };\n"
    "    key <AE02> { type = \"TWO_LEVEL\", [ 2, at ] };\n"
    "    key <AE03> { type = \"TWO_LEVEL\", [ 3, numbersign ] };\n"
    "    key <AE04> { type = \"TWO_LEVEL\", [ 4, dollar ] };\n"
    "    key <AE05> { type = \"TWO_LEVEL\", [ 5, percent ] };\n"
    "    key <AE06> { type = \"TWO_LEVEL\", [ 6, asciicircum ] };\n"
    "    key <AE07> { type = \"TWO_LEVEL\", [ 7, ampersand ] };\n"
    "    key <AE08> { type = \"TWO_LEVEL\", [ 8, asterisk ] };\n"
    "    key <AE09> { type = \"TWO_LEVEL\", [ 9, parenleft ] };\n"
    "    key <AE10> { type = \"TWO_LEVEL\", [ 0, parenright ] };\n"
    "    key <AE11> { type = \"TWO_LEVEL\", [ minus, underscore ] };\n"
    "    key <AE12> { type = \"TWO_LEVEL\", [ equal, plus ] };\n"
    "    key <BKSP> { [ BackSpace ] };\n"
    "    key <TAB>  { [ Tab, ISO_Left_Tab ] };\n"
    "    key <AD01> { type = \"ALPHABETIC\", [ q, Q ] };\n"
    "    key <AD02> { type = \"ALPHABETIC\", [ w, W ] };\n"
    "    key <AD03> { type = \"ALPHABETIC\", [ e, E ] };\n"
    "    key <AD04> { type = \"ALPHABETIC\", [ r, R ] };\n"
    "    key <AD05> { type = \"ALPHABETIC\", [ t, T ] };\n"
    "    key <AD06> { type = \"ALPHABETIC\", [ y, Y ] };\n"
    "    key <AD07> { type = \"ALPHABETIC\", [ u, U ] };\n"
    "    key <AD08> { type = \"ALPHABETIC\", [ i, I ] };\n"
    "    key <AD09> { type = \"ALPHABETIC\", [ o, O ] };\n"
    "    key <AD10> { type = \"ALPHABETIC\", [ p, P ] };\n"
    "    key <AD11> { type = \"TWO_LEVEL\", [ bracketleft, braceleft ] };\n"
    "    key <AD12> { type = \"TWO_LEVEL\", [ bracketright, braceright ] };\n"
    "    key <RTRN> { [ Return ] };\n"
    "    key <LCTL> { [ Control_L ] };\n"
    "    key <AC01> { type = \"ALPHABETIC\", [ a, A ] };\n"
    "    key <AC02> { type = \"ALPHABETIC\", [ s, S ] };\n"
    "    key <AC03> { type = \"ALPHABETIC\", [ d, D ] };\n"
    "    key <AC04> { type = \"ALPHABETIC\", [ f, F ] };\n"
    "    key <AC05> { type = \"ALPHABETIC\", [ g, G ] };\n"
    "    key <AC06> { type = \"ALPHABETIC\", [ h, H ] };\n"
    "    key <AC07> { type = \"ALPHABETIC\", [ j, J ] };\n"
    "    key <AC08> { type = \"ALPHABETIC\", [ k, K ] };\n"
    "    key <AC09> { type = \"ALPHABETIC\", [ l, L ] };\n"
    "    key <AC10> { type = \"TWO_LEVEL\", [ semicolon, colon ] };\n"
    "    key <AC11> { type = \"TWO_LEVEL\", [ apostrophe, quotedbl ] };\n"
    "    key <LFSH> { [ Shift_L ] };\n"
    "    key <AB01> { type = \"ALPHABETIC\", [ z, Z ] };\n"
    "    key <AB02> { type = \"ALPHABETIC\", [ x, X ] };\n"
    "    key <AB03> { type = \"ALPHABETIC\", [ c, C ] };\n"
    "    key <AB04> { type = \"ALPHABETIC\", [ v, V ] };\n"
    "    key <AB05> { type = \"ALPHABETIC\", [ b, B ] };\n"
    "    key <AB06> { type = \"ALPHABETIC\", [ n, N ] };\n"
    "    key <AB07> { type = \"ALPHABETIC\", [ m, M ] };\n"
    "    key <AB08> { type = \"TWO_LEVEL\", [ comma, less ] };\n"
    "    key <AB09> { type = \"TWO_LEVEL\", [ period, greater ] };\n"
    "    key <AB10> { type = \"TWO_LEVEL\", [ slash, question ] };\n"
    "    key <SPCE> { [ space ] };\n"
    "    key <CAPS> { [ Caps_Lock ] };\n"
    "    key <FK01> { [ F1 ] }; key <FK02> { [ F2 ] };\n"
    "    key <FK03> { [ F3 ] }; key <FK04> { [ F4 ] };\n"
    "    key <FK05> { [ F5 ] }; key <FK06> { [ F6 ] };\n"
    "    key <FK07> { [ F7 ] }; key <FK08> { [ F8 ] };\n"
    "    key <FK09> { [ F9 ] }; key <FK10> { [ F10 ] };\n"
    "    key <LALT> { [ Alt_L, Meta_L ] };\n"
    "    key <UP>   { [ Up ] };\n"
    "    key <LEFT> { [ Left ] };\n"
    "    key <RGHT> { [ Right ] };\n"
    "    key <DOWN> { [ Down ] };\n"
    "    key <HOME> { [ Home ] };\n"
    "    key <DELE> { [ Delete ] };\n"
    "    modifier_map Shift { Shift_L };\n"
    "    modifier_map Lock { Caps_Lock };\n"
    "    modifier_map Control { Control_L };\n"
    "    modifier_map Mod1 { Alt_L, Meta_L };\n"
    "};\n"
    "};\n"
    ;
const char *wl_server_keymap_text(uint32_t *len_out)
{
    if (len_out)
        *len_out = (uint32_t)sizeof(g_keymap); /* incl. NUL */
    return g_keymap;
}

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
    if (!s) { /* null string */
        out_u32(m, 0);
        return;
    }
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
static void out_finish(out_msg_t *m)
{
    uint32_t hdr2 = ((uint32_t)m->len << 16) | m->opcode;
    memcpy(m->buf, &m->id, 4);
    memcpy(m->buf + 4, &hdr2, 4);
}
static void out_send(wl_server_t *s, out_msg_t *m)
{
    out_finish(m);
    if (s->host.send)
        s->host.send(s->host.user, m->buf, m->len);
}
/* Message carrying one fd argument (ancillary, not wire). */
static void out_send_fd(wl_server_t *s, out_msg_t *m, int kind,
                        int64_t token)
{
    out_finish(m);
    if (s->host.send_fd)
        s->host.send_fd(s->host.user, m->buf, m->len, kind, token);
    else if (s->host.send)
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
    s->err_object = object;
    s->err_code = code;
    uint32_t i = 0;
    while (message[i] && i + 1 < sizeof(s->err_msg)) {
        s->err_msg[i] = message[i];
        i++;
    }
    s->err_msg[i] = 0;
}
const char *wl_server_last_error(const wl_server_t *s)
{
    return s->err_msg;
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

/* ---------------- object table ---------------- */

static wl_object_t *obj_find(wl_server_t *s, uint32_t id)
{
    for (int i = 0; i < WL_MAX_OBJECTS; i++)
        if (s->objs[i].used && s->objs[i].id == id)
            return &s->objs[i];
    return NULL;
}
static wl_object_t *obj_alloc(wl_server_t *s, uint32_t id,
                              uint8_t type)
{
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
static wl_object_t *obj_new(wl_server_t *s, uint32_t id, uint8_t type)
{
    if (id == 0 || id >= 0xff000000u || obj_find(s, id))
        return NULL;
    return obj_alloc(s, id, type);
}
/* Server-allocated ids (wl_data_offer): >= 0xff000000. */
static wl_object_t *obj_new_server(wl_server_t *s, uint8_t type)
{
    uint32_t id = s->next_server_id++;
    if (obj_find(s, id))
        return NULL;
    return obj_alloc(s, id, type);
}
static void queue_cb(wl_server_t *s, uint32_t id);
static void queue_release(wl_server_t *s, uint32_t id);
static void complete_callback(wl_server_t *s, uint32_t id,
                              uint32_t time_ms)
{
    out_msg_t m;
    out_begin(&m, id, 0); /* wl_callback.done */
    out_u32(&m, time_ms);
    out_send(s, &m);
    send_delete_id(s, id);
}
static void queue_cb(wl_server_t *s, uint32_t id)
{
    if (!id)
        return;
    if (s->n_pending_cbs >= 8) { /* complete oldest now */
        uint32_t old = s->pending_cbs[0];
        memmove(&s->pending_cbs[0], &s->pending_cbs[1],
                7 * sizeof(uint32_t));
        s->n_pending_cbs--;
        wl_object_t *cb = obj_find(s, old);
        if (cb) {
            cb->used = 0;
            cb->id = 0;
            cb->type = OBJ_NONE;
        }
        complete_callback(s, old, 0);
    }
    s->pending_cbs[s->n_pending_cbs++] = id;
}
static void queue_release(wl_server_t *s, uint32_t id)
{
    if (!id)
        return;
    for (int i = 0; i < s->n_pending_releases; i++)
        if (s->pending_releases[i] == id)
            return; /* already queued */
    if (s->n_pending_releases >= 8) {
        out_msg_t m;
        out_begin(&m, s->pending_releases[0], 0);
        out_send(s, &m);
        memmove(&s->pending_releases[0], &s->pending_releases[1],
                7 * sizeof(uint32_t));
        s->n_pending_releases--;
    }
    s->pending_releases[s->n_pending_releases++] = id;
}
static void send_surface_enter_leave(wl_server_t *s, int enter)
{
    if (!s->output_id || !s->surface_id)
        return;
    out_msg_t m;
    out_begin(&m, s->surface_id, enter ? 0 : 1);
    out_u32(&m, s->output_id);
    out_send(s, &m);
}
static void obj_destroy(wl_server_t *s, wl_object_t *o)
{
    if (o->id == s->pointer_id)
        s->pointer_id = 0;
    if (o->id == s->keyboard_id)
        s->keyboard_id = 0;
    if (o->id == s->output_id)
        s->output_id = 0;
    if (o->id == s->data_device_id)
        s->data_device_id = 0;
    if (o->id == s->remote_offer_id)
        s->remote_offer_id = 0;
    if (o->id == s->selection_source_id) {
        s->selection_source_id = 0;
        if (s->host.selection_changed)
            s->host.selection_changed(s->host.user, NULL, 0);
    }
    if (o->type == OBJ_BUFFER) {
        for (int i = 0; i < s->n_pending_releases; i++)
            if (s->pending_releases[i] == o->id) {
                memmove(&s->pending_releases[i],
                        &s->pending_releases[i + 1],
                        (uint32_t)(s->n_pending_releases - i - 1) *
                            sizeof(uint32_t));
                s->n_pending_releases--;
                break;
            }
    }
    if (o->id == s->toplevel_id) {
        s->toplevel_id = 0;
        if (s->mapped) {
            s->mapped = 0;
            send_surface_enter_leave(s, 0);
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
/* Copy a wire string into dst (truncated); returns 0 ok.
 * *is_null (if given) reports a null string. */
static int rd_string_ex(reader_t *r, char *dst, uint32_t dst_max,
                        int *is_null)
{
    uint32_t n = rd_u32(r);
    if (!r->ok)
        return -1;
    if (is_null)
        *is_null = n == 0;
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
static int rd_string(reader_t *r, char *dst, uint32_t dst_max)
{
    return rd_string_ex(r, dst, dst_max, NULL);
}
/* Pop one fd token of the expected kind; 0 ok. */
static int pop_fd(wl_server_t *s, int kind, int64_t *token_out)
{
    if (s->fd_count == 0)
        return -1;
    if (s->fd_queue[s->fd_head].kind != kind)
        return -1;
    *token_out = s->fd_queue[s->fd_head].token;
    s->fd_head = (s->fd_head + 1) & 3;
    s->fd_count--;
    return 0;
}

/* ---------------- configure / present ---------------- */

void wl_server_configure_states(wl_server_t *s, int32_t w, int32_t h,
                                uint32_t states_mask)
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
    s->cfg_states = states_mask;
    uint32_t states[4];
    int n_states = 0;
    for (uint32_t st = 1; st <= 4; st++)
        if (states_mask & (1u << st))
            states[n_states++] = st;
    out_msg_t m;
    out_begin(&m, s->toplevel_id, 0); /* xdg_toplevel.configure */
    out_u32(&m, (uint32_t)w);
    out_u32(&m, (uint32_t)h);
    out_array(&m, states, (uint32_t)n_states * 4);
    out_send(s, &m);
    uint32_t serial = next_serial(s);
    xs->configure_serial = serial;
    out_begin(&m, xs->id, 0); /* xdg_surface.configure */
    out_u32(&m, serial);
    out_send(s, &m);
}
void wl_server_configure(wl_server_t *s, int32_t w, int32_t h)
{
    wl_server_configure_states(s, w, h, 1u << 4); /* activated */
}

void wl_server_presented(wl_server_t *s, uint32_t time_ms)
{
    for (int i = 0; i < s->n_pending_releases; i++) {
        out_msg_t m;
        out_begin(&m, s->pending_releases[i], 0); /* release */
        out_send(s, &m);
    }
    s->n_pending_releases = 0;
    for (int i = 0; i < s->n_pending_cbs; i++) {
        uint32_t id = s->pending_cbs[i];
        wl_object_t *cb = obj_find(s, id);
        if (cb) {
            cb->used = 0;
            cb->id = 0;
            cb->type = OBJ_NONE;
        }
        complete_callback(s, id, time_ms);
    }
    s->n_pending_cbs = 0;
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
static void pointer_frame(wl_server_t *s)
{
    wl_object_t *p = s->pointer_id ? obj_find(s, s->pointer_id)
                                   : NULL;
    if (!p || p->version < 5)
        return; /* wl_pointer.frame is since v5 */
    out_msg_t m;
    out_begin(&m, s->pointer_id, 5);
    out_send(s, &m);
}

void wl_server_pointer_enter(wl_server_t *s, int32_t x, int32_t y,
                             uint32_t time_ms)
{
    (void)time_ms;
    if (s->dead || !s->pointer_id || !s->surface_id)
        return;
    out_msg_t m;
    out_begin(&m, s->pointer_id, 0); /* wl_pointer.enter */
    out_u32(&m, next_serial(s));
    out_u32(&m, s->surface_id);
    out_u32(&m, (uint32_t)to_fixed(x));
    out_u32(&m, (uint32_t)to_fixed(y));
    out_send(s, &m);
    pointer_frame(s);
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
    pointer_frame(s);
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
    pointer_frame(s);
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
    pointer_frame(s);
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
    wl_server_keyboard_modifiers(s, 0, 0, 0, 0);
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

/* ---------------- clipboard (selection) ---------------- */

/* Announce the current selection (own source wins over a
 * remote one) to this client's data device, if any. */
static void announce_selection(wl_server_t *s)
{
    if (s->dead || !s->data_device_id)
        return;
    const char (*mimes)[48] = NULL;
    int n_mimes = 0;
    uint32_t source_id = 0;
    wl_object_t *src = s->selection_source_id
                           ? obj_find(s, s->selection_source_id)
                           : NULL;
    if (src && src->type == OBJ_DATA_SOURCE) {
        mimes = src->mimes;
        n_mimes = src->n_mimes;
        source_id = src->id;
    } else if (s->n_remote_mimes > 0) {
        mimes = s->remote_mimes;
        n_mimes = s->n_remote_mimes;
    }
    out_msg_t m;
    if (n_mimes == 0) {
        out_begin(&m, s->data_device_id, 5); /* selection(null) */
        out_u32(&m, 0);
        out_send(s, &m);
        return;
    }
    wl_object_t *offer = obj_new_server(s, OBJ_DATA_OFFER);
    if (!offer)
        return;
    offer->offer_source = source_id;
    offer->n_mimes = n_mimes;
    for (int i = 0; i < n_mimes; i++)
        memcpy(offer->mimes[i], mimes[i], 48);
    s->remote_offer_id = offer->id;
    out_begin(&m, s->data_device_id, 0); /* data_offer(new_id) */
    out_u32(&m, offer->id);
    out_send(s, &m);
    for (int i = 0; i < n_mimes; i++) {
        out_begin(&m, offer->id, 0); /* wl_data_offer.offer */
        out_string(&m, offer->mimes[i]);
        out_send(s, &m);
    }
    out_begin(&m, s->data_device_id, 5); /* selection(offer) */
    out_u32(&m, offer->id);
    out_send(s, &m);
}

void wl_server_remote_selection(wl_server_t *s,
                                const char *const *mimes, int n_mimes)
{
    if (s->dead)
        return;
    if (n_mimes > WL_MAX_MIMES)
        n_mimes = WL_MAX_MIMES;
    s->n_remote_mimes = n_mimes > 0 ? n_mimes : 0;
    for (int i = 0; i < s->n_remote_mimes; i++) {
        uint32_t j = 0;
        while (mimes[i][j] && j < 47) {
            s->remote_mimes[i][j] = mimes[i][j];
            j++;
        }
        s->remote_mimes[i][j] = '\0';
    }
    announce_selection(s);
}
void wl_server_selection_send(wl_server_t *s, const char *mime,
                              int kind, int64_t token)
{
    if (s->dead || !s->selection_source_id)
        return;
    out_msg_t m;
    out_begin(&m, s->selection_source_id, 1); /* data_source.send */
    out_string(&m, mime);
    out_send_fd(s, &m, kind, token);
}
void wl_server_selection_cancelled(wl_server_t *s)
{
    if (s->dead || !s->selection_source_id)
        return;
    out_msg_t m;
    out_begin(&m, s->selection_source_id, 2); /* cancelled */
    out_send(s, &m);
    s->selection_source_id = 0;
    announce_selection(s);
}

/* ---------------- commit / subsurface ---------------- */

/* Fill an action with the parent surface's current buffer and
 * the subsurface state. Returns 0, or -1 if buffers are gone. */
static int fill_action(wl_server_t *s, wl_action_t *act, int type)
{
    memset(act, 0, sizeof(*act));
    act->type = type;
    wl_object_t *top = s->toplevel_id
                           ? obj_find(s, s->toplevel_id) : NULL;
    if (top)
        memcpy(act->title, top->title, sizeof(act->title));
    wl_object_t *surf = s->surface_id
                            ? obj_find(s, s->surface_id) : NULL;
    if (!surf || !surf->current_buffer)
        return -1;
    wl_object_t *buf = obj_find(s, surf->current_buffer);
    wl_object_t *pool = buf ? obj_find(s, buf->pool_id) : NULL;
    if (!buf || buf->type != OBJ_BUFFER || !pool ||
        pool->type != OBJ_POOL)
        return -1;
    act->w = buf->w;
    act->h = buf->h;
    act->stride = buf->stride;
    act->offset = buf->offset;
    act->format = buf->format;
    act->shm_id = pool->shm_id;
    wl_object_t *sub = s->sub_surface_id
                           ? obj_find(s, s->sub_surface_id) : NULL;
    if (sub && sub->current_buffer &&
        sub->current_buffer != 0xffffffffu) {
        wl_object_t *sbuf = obj_find(s, sub->current_buffer);
        wl_object_t *spool = sbuf ? obj_find(s, sbuf->pool_id)
                                  : NULL;
        if (sbuf && sbuf->type == OBJ_BUFFER && spool &&
            spool->type == OBJ_POOL) {
            act->has_sub = 1;
            act->sub_x = sub->sub_applied_x;
            act->sub_y = sub->sub_applied_y;
            act->sub_w = sbuf->w;
            act->sub_h = sbuf->h;
            act->sub_stride = sbuf->stride;
            act->sub_offset = sbuf->offset;
            act->sub_format = sbuf->format;
            act->sub_shm_id = spool->shm_id;
        }
    }
    return 0;
}
/* Present the current parent+sub state to the host. */
static int present_action(wl_server_t *s, int type)
{
    wl_action_t act;
    if (fill_action(s, &act, type) != 0)
        return -1;
    return s->host.action ? s->host.action(s->host.user, &act) : 0;
}
static void complete_cb_now(wl_server_t *s, uint32_t cb_id)
{
    if (!cb_id)
        return;
    wl_object_t *cb = obj_find(s, cb_id);
    if (cb) {
        cb->used = 0;
        cb->id = 0;
        cb->type = OBJ_NONE;
    }
    complete_callback(s, cb_id, 0);
}
static void release_buffer_now(wl_server_t *s, uint32_t buf_id)
{
    if (!buf_id || buf_id == 0xffffffffu)
        return;
    out_msg_t m;
    out_begin(&m, buf_id, 0); /* wl_buffer.release */
    out_send(s, &m);
}

/* Apply a sync subsurface's stashed commit (parent commit). */
static void apply_sync_subsurface(wl_server_t *s)
{
    wl_object_t *sub = s->sub_surface_id
                           ? obj_find(s, s->sub_surface_id) : NULL;
    if (!sub || !sub->sub_sync || sub->sub_pending_applied == 0)
        return;
    uint32_t buf_id = sub->sub_pending_applied;
    sub->sub_pending_applied = 0;
    sub->current_buffer = buf_id == 0xffffffffu ? 0 : buf_id;
    sub->sub_applied_x = sub->sub_x;
    sub->sub_applied_y = sub->sub_y;
    if (buf_id != 0xffffffffu)
        queue_release(s, buf_id);
    queue_cb(s, sub->sub_pending_cb);
    sub->sub_pending_cb = 0;
}

static void handle_commit(wl_server_t *s, wl_object_t *surf)
{
    int is_toplevel_surface = surf->id == s->surface_id &&
                              s->toplevel_id != 0;
    int is_subsurface = surf->id == s->sub_surface_id &&
                        surf->subsurface_id != 0;
    uint32_t buf_id = surf->pending_buffer;
    surf->pending_buffer = 0;
    uint32_t frame_cb = surf->frame_cb;
    surf->frame_cb = 0;

    if (is_subsurface) {
        if (buf_id != 0 && buf_id != 0xffffffffu) {
            wl_object_t *buf = obj_find(s, buf_id);
            if (!buf || buf->type != OBJ_BUFFER) {
                ERR_OBJECT(s, surf->id);
                return;
            }
        }
        if (surf->sub_sync && s->mapped) {
            /* Applied on the next parent commit. A second sync
             * commit replaces the stash; the replaced buffer is
             * released and its callback completed (declared). */
            if (surf->sub_pending_applied &&
                surf->sub_pending_applied != 0xffffffffu)
                release_buffer_now(s, surf->sub_pending_applied);
            complete_cb_now(s, surf->sub_pending_cb);
            surf->sub_pending_applied =
                buf_id ? buf_id : 0xffffffffu;
            surf->sub_pending_cb = frame_cb;
            return;
        }
        if (buf_id)
            surf->current_buffer =
                buf_id == 0xffffffffu ? 0 : buf_id;
        surf->sub_applied_x = surf->sub_x;
        surf->sub_applied_y = surf->sub_y;
        if (!s->mapped) {
            if (buf_id && buf_id != 0xffffffffu)
                release_buffer_now(s, buf_id);
            complete_cb_now(s, frame_cb);
            return;
        }
        if (buf_id && buf_id != 0xffffffffu)
            queue_release(s, buf_id);
        queue_cb(s, frame_cb);
        if (present_action(s, WL_ACT_PRESENT) != 0)
            ERR_IMPL(s, surf->id, "host refused subsurface");
        return;
    }

    if (buf_id == 0xffffffffu) { /* null attach: unmap */
        surf->current_buffer = 0;
        if (is_toplevel_surface && s->mapped) {
            s->mapped = 0;
            send_surface_enter_leave(s, 0);
            wl_action_t act;
            memset(&act, 0, sizeof(act));
            act.type = WL_ACT_UNMAP;
            if (s->host.action)
                s->host.action(s->host.user, &act);
        }
        complete_cb_now(s, frame_cb);
        return;
    }
    if (buf_id == 0) {
        /* Commit with no new buffer: damage-only or the initial
         * commit that triggers configure. A sync subsurface
         * stash still applies on this parent commit. */
        if (is_toplevel_surface && s->mapped) {
            apply_sync_subsurface(s);
            queue_cb(s, frame_cb);
            if (present_action(s, WL_ACT_PRESENT) != 0)
                ERR_IMPL(s, surf->id, "host refused window");
            return;
        }
        if (frame_cb) {
            queue_cb(s, frame_cb);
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
    if (!is_toplevel_surface) {
        /* Plain surface with no role: accepted, not composited,
         * declared in docs/WAYLAND.md. */
        surf->current_buffer = buf_id;
        complete_cb_now(s, frame_cb);
        release_buffer_now(s, buf_id);
        return;
    }
    /* xdg-shell: a configure must be acked before committing a
     * buffer for the toplevel surface. */
    if (surf->xdg_surface_id) {
        wl_object_t *xs = obj_find(s, surf->xdg_surface_id);
        if (xs && xs->configure_serial != 0) {
            ERR_IMPL(s, surf->id, "commit before ack_configure");
            return;
        }
    }
    surf->current_buffer = buf_id;
    apply_sync_subsurface(s);
    int was_mapped = s->mapped;
    if (present_action(s, was_mapped ? WL_ACT_PRESENT
                                     : WL_ACT_MAP) != 0) {
        ERR_IMPL(s, surf->id, "host refused window");
        return;
    }
    s->mapped = 1;
    if (!was_mapped)
        send_surface_enter_leave(s, 1);
    queue_cb(s, frame_cb);
    queue_release(s, buf_id);
}

/* ---------------- request handling ---------------- */

static void send_output_events(wl_server_t *s, wl_object_t *o)
{
    out_msg_t m;
    out_begin(&m, o->id, 0); /* wl_output.geometry */
    out_u32(&m, 0);          /* x */
    out_u32(&m, 0);          /* y */
    out_u32(&m, 0);          /* physical width mm: unknown */
    out_u32(&m, 0);          /* physical height mm: unknown */
    out_u32(&m, 0);          /* subpixel unknown */
    out_string(&m, "Tushi");
    out_string(&m, "fb");
    out_u32(&m, 0); /* transform normal */
    out_send(s, &m);
    out_begin(&m, o->id, 1); /* wl_output.mode */
    out_u32(&m, 1 | 2);      /* current | preferred */
    out_u32(&m, (uint32_t)s->output_w);
    out_u32(&m, (uint32_t)s->output_h);
    out_u32(&m, 60000); /* refresh mHz: nominal, not measured */
    out_send(s, &m);
    if (o->version >= 2) {
        out_begin(&m, o->id, 3); /* scale */
        out_u32(&m, 1);
        out_send(s, &m);
    }
    if (o->version >= 4) {
        out_begin(&m, o->id, 4); /* name */
        out_string(&m, "Tushi-1");
        out_send(s, &m);
        out_begin(&m, o->id, 5); /* description */
        out_string(&m, "Tushi framebuffer output");
        out_send(s, &m);
    }
    if (o->version >= 2) {
        out_begin(&m, o->id, 2); /* done */
        out_send(s, &m);
    }
    if (s->mapped)
        send_surface_enter_leave(s, 1);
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
            cb->used = 0;
            cb->id = 0;
            cb->type = OBJ_NONE;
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
            wl_object_t *bound = obj_new(s, new_id, g->type);
            if (!bound) {
                ERR_METHOD(s, id);
                return;
            }
            bound->version = version;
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
                if (version >= 2) {
                    out_begin(&m, new_id, 1); /* wl_seat.name */
                    out_string(&m, "seat0");
                    out_send(s, &m);
                }
            } else if (g->type == OBJ_OUTPUT) {
                s->output_id = new_id;
                send_output_events(s, bound);
            }
        }
        break;
    case OBJ_OUTPUT:
        if (opcode == 0) /* release (v3+) */
            obj_destroy(s, o);
        else
            ERR_METHOD(s, id);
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
            int64_t shm_id;
            if (pop_fd(s, WL_FD_SHM, &shm_id) != 0) {
                ERR_IMPL(s, id, "create_pool without fd");
                return;
            }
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
        if (opcode == 0) /* destroy */
            obj_destroy(s, o);
        else
            ERR_METHOD(s, id);
        break;
    case OBJ_SURFACE:
        switch (opcode) {
        case 0: /* destroy */
            if (o->id == s->sub_surface_id) {
                s->sub_surface_id = 0;
                if (s->mapped &&
                    present_action(s, WL_ACT_PRESENT) != 0) {
                    ERR_IMPL(s, id, "host refused window");
                    return;
                }
            }
            if (o->id == s->surface_id && s->mapped) {
                s->mapped = 0;
                send_surface_enter_leave(s, 0);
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
    case OBJ_SUBCOMPOSITOR:
        if (opcode == 0) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 1) { /* get_subsurface(id, surf,
                                      parent) */
            uint32_t sub_id = rd_u32(&r);
            uint32_t surf_id = rd_u32(&r);
            uint32_t parent_id = rd_u32(&r);
            wl_object_t *surf = obj_find(s, surf_id);
            if (!r.ok || !surf || surf->type != OBJ_SURFACE ||
                surf->xdg_surface_id != 0 ||
                surf->subsurface_id != 0 ||
                parent_id != s->surface_id ||
                s->sub_surface_id != 0) {
                ERR_IMPL(s, id,
                         "one subsurface of the toplevel only");
                return;
            }
            wl_object_t *sub = obj_new(s, sub_id, OBJ_SUBSURFACE);
            if (!sub) {
                ERR_METHOD(s, id);
                return;
            }
            sub->surface_id = surf_id;
            surf->subsurface_id = sub_id;
            surf->parent_surface = parent_id;
            surf->sub_sync = 1; /* protocol default */
            surf->sub_x = surf->sub_y = 0;
            surf->sub_applied_x = surf->sub_applied_y = 0;
            s->sub_surface_id = surf_id;
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_SUBSURFACE: {
        wl_object_t *surf = obj_find(s, o->surface_id);
        if (opcode == 0) { /* destroy: surface loses the role */
            if (surf) {
                surf->subsurface_id = 0;
                surf->parent_surface = 0;
                surf->current_buffer = 0;
            }
            if (s->sub_surface_id == o->surface_id)
                s->sub_surface_id = 0;
            obj_destroy(s, o);
            if (s->mapped &&
                present_action(s, WL_ACT_PRESENT) != 0)
                ERR_IMPL(s, id, "host refused window");
        } else if (opcode == 1) { /* set_position(x, y): applied
                                      on subsurface commit
                                      (desync) or parent commit
                                      (sync), declared */
            int32_t x = rd_i32(&r);
            int32_t y = rd_i32(&r);
            if (!r.ok || !surf) {
                ERR_METHOD(s, id);
                return;
            }
            surf->sub_x = x;
            surf->sub_y = y;
        } else if (opcode == 2 || opcode == 3) {
            /* place_above/below(sibling): with one subsurface
             * the only valid siblings are the parent and the
             * subsurface itself; stacking is fixed (declared). */
            uint32_t sibling = rd_u32(&r);
            if (!r.ok || !surf ||
                (sibling != surf->parent_surface &&
                 sibling != o->surface_id))
                ERR_IMPL(s, id, "bad subsurface sibling");
        } else if (opcode == 4) { /* set_sync */
            if (surf)
                surf->sub_sync = 1;
        } else if (opcode == 5) { /* set_desync */
            if (surf)
                surf->sub_sync = 0;
        } else {
            ERR_METHOD(s, id);
        }
        break;
    }
    case OBJ_XDG_WM:
        if (opcode == 0) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 1) { /* create_positioner: popup
                                      unsupported, declared */
            ERR_IMPL(s, id, "popup/positioner not supported");
        } else if (opcode == 2) { /* get_xdg_surface(new_id, surf) */
            uint32_t xs_id = rd_u32(&r);
            uint32_t surf_id = rd_u32(&r);
            wl_object_t *surf = obj_find(s, surf_id);
            if (!r.ok || !surf || surf->type != OBJ_SURFACE ||
                surf->xdg_surface_id != 0 ||
                surf->subsurface_id != 0) {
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
        } else if (opcode == 3) { /* pong(serial) */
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
        case 7: /* set_max_size(w,h) */
        case 8: /* set_min_size(w,h): WM clamps natively */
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
        case 9:  /* set_maximized: honored by the host WM, which
                    answers with a configure resize */
        case 10: { /* unset_maximized */
            wl_action_t act;
            memset(&act, 0, sizeof(act));
            act.type = WL_ACT_MAXIMIZE;
            act.w = opcode == 9 ? 1 : 0;
            if (s->host.action &&
                s->host.action(s->host.user, &act) != 0)
                ERR_IMPL(s, id, "host refused maximize");
            break;
        }
        case 11: /* set_fullscreen(output|null): no-op declared */
            (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
            break;
        case 12: /* unset_fullscreen */
        case 13: /* set_minimized: no-op declared */
            break;
        default:
            ERR_METHOD(s, id);
            break;
        }
        break;
    case OBJ_SEAT:
        if (opcode == 0 || opcode == 1) { /* get_pointer/keyboard */
            uint32_t dev_id = rd_u32(&r);
            wl_object_t *dev = r.ok
                ? obj_new(s, dev_id,
                          opcode == 0 ? OBJ_POINTER : OBJ_KEYBOARD)
                : NULL;
            if (!dev) {
                ERR_METHOD(s, id);
                return;
            }
            dev->version = o->version;
            if (opcode == 0) {
                s->pointer_id = dev_id;
            } else {
                s->keyboard_id = dev_id;
                /* wl_keyboard.keymap first (xkb_v1), when the
                 * host can create the fd; then repeat_info. */
                if (s->host.keymap_fd && s->host.send_fd) {
                    uint32_t klen;
                    const char *ktext =
                        wl_server_keymap_text(&klen);
                    int64_t token;
                    if (s->host.keymap_fd(s->host.user, ktext,
                                          klen, &token) == 0) {
                        out_msg_t m;
                        out_begin(&m, dev_id, 0); /* keymap */
                        out_u32(&m, 1); /* format xkb_v1 */
                        out_u32(&m, klen);
                        out_send_fd(s, &m, WL_FD_SHM, token);
                    }
                }
                if (o->version >= 4) {
                    out_msg_t m;
                    out_begin(&m, dev_id, 5); /* repeat_info */
                    out_u32(&m, 25);  /* rate keys/s, nominal */
                    out_u32(&m, 400); /* delay ms, nominal */
                    out_send(s, &m);
                }
            }
        } else if (opcode == 3) { /* release (v5+) */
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
    case OBJ_DATA_MANAGER:
        if (opcode == 0) { /* create_data_source(new_id) */
            uint32_t src_id = rd_u32(&r);
            wl_object_t *src = r.ok
                ? obj_new(s, src_id, OBJ_DATA_SOURCE) : NULL;
            if (!src) {
                ERR_METHOD(s, id);
                return;
            }
            src->version = o->version;
        } else if (opcode == 1) { /* get_data_device(id, seat) */
            uint32_t dev_id = rd_u32(&r);
            uint32_t seat_id = rd_u32(&r);
            wl_object_t *seat = obj_find(s, seat_id);
            if (!r.ok || !seat || seat->type != OBJ_SEAT ||
                s->data_device_id != 0) {
                ERR_IMPL(s, id, "one data device per client");
                return;
            }
            wl_object_t *dev = obj_new(s, dev_id, OBJ_DATA_DEVICE);
            if (!dev) {
                ERR_METHOD(s, id);
                return;
            }
            dev->version = o->version;
            s->data_device_id = dev_id;
            announce_selection(s);
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_DATA_SOURCE:
        if (opcode == 0) { /* offer(mime) */
            char mime[48];
            int is_null = 0;
            if (rd_string_ex(&r, mime, sizeof(mime), &is_null) != 0 ||
                is_null || mime[0] == '\0') {
                ERR_METHOD(s, id);
                return;
            }
            if (id == s->selection_source_id) {
                ERR_IMPL(s, id, "offer after set_selection");
                return;
            }
            if (o->n_mimes < WL_MAX_MIMES) {
                memcpy(o->mimes[o->n_mimes], mime, 48);
                o->n_mimes++;
            } /* extra mimes dropped, declared */
        } else if (opcode == 1) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 2) { /* set_actions: dnd, no-op
                                     declared */
            (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_DATA_DEVICE:
        if (opcode == 0) { /* start_drag: not supported */
            ERR_IMPL(s, id, "drag and drop not supported");
        } else if (opcode == 1) { /* set_selection(source, serial):
                                      serial not checked, declared
                                      (no focus serial tracking) */
            uint32_t src_id = rd_u32(&r);
            (void)rd_u32(&r); /* serial */
            wl_object_t *src = src_id ? obj_find(s, src_id) : NULL;
            if (!r.ok || (src_id && (!src ||
                                     src->type != OBJ_DATA_SOURCE))) {
                ERR_OBJECT(s, id);
                return;
            }
            if (s->selection_source_id &&
                s->selection_source_id != src_id) {
                out_msg_t m;
                out_begin(&m, s->selection_source_id, 2);
                out_send(s, &m); /* cancelled */
            }
            s->selection_source_id = src_id;
            if (s->host.selection_changed) {
                const char *mimes[WL_MAX_MIMES];
                int n = src ? src->n_mimes : 0;
                for (int i = 0; i < n; i++)
                    mimes[i] = src->mimes[i];
                s->host.selection_changed(s->host.user, mimes, n);
            }
            announce_selection(s);
        } else if (opcode == 2) { /* release (v2+) */
            obj_destroy(s, o);
        } else {
            ERR_METHOD(s, id);
        }
        break;
    case OBJ_DATA_OFFER:
        if (opcode == 0) { /* accept(serial, mime|null): dnd
                              only, no-op declared */
            (void)rd_u32(&r);
            char mime[48];
            if (rd_string(&r, mime, sizeof(mime)) != 0)
                ERR_METHOD(s, id);
        } else if (opcode == 1) { /* receive(mime, fd) */
            char mime[48];
            if (rd_string(&r, mime, sizeof(mime)) != 0) {
                ERR_METHOD(s, id);
                return;
            }
            int known = 0;
            for (int i = 0; i < o->n_mimes; i++)
                if (strcmp(o->mimes[i], mime) == 0)
                    known = 1;
            int64_t token;
            if (!known || pop_fd(s, WL_FD_PIPE, &token) != 0) {
                ERR_IMPL(s, id, "receive: bad mime or no fd");
                return;
            }
            if (o->offer_source) {
                /* Own selection: source writes to the fd. */
                out_msg_t m;
                out_begin(&m, o->offer_source, 1); /* send */
                out_string(&m, mime);
                out_send_fd(s, &m, WL_FD_PIPE, token);
            } else if (!s->host.selection_receive ||
                       s->host.selection_receive(s->host.user, mime,
                                                 WL_FD_PIPE,
                                                 token) != 0) {
                ERR_IMPL(s, id, "selection owner gone");
            }
        } else if (opcode == 2) { /* destroy */
            obj_destroy(s, o);
        } else if (opcode == 3) { /* finish: dnd, no-op declared */
        } else if (opcode == 4) { /* set_actions: dnd, no-op */
            (void)rd_u32(&r);
            (void)rd_u32(&r);
            if (!r.ok)
                ERR_METHOD(s, id);
        } else {
            ERR_METHOD(s, id);
        }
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
    s->output_w = 1280;
    s->output_h = 800;
    s->next_server_id = 0xff000000u;
    s->cfg_states = 1u << 4; /* activated */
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
void wl_server_set_output_size(wl_server_t *s, int32_t w, int32_t h)
{
    if (w > 0 && h > 0) {
        s->output_w = w;
        s->output_h = h;
    }
}
void wl_server_feed_fd_kind(wl_server_t *s, int64_t token, int kind)
{
    if (s->fd_count >= 4) {
        ERR_IMPL(s, 1, "too many fds in flight");
        return;
    }
    int slot = (s->fd_head + s->fd_count) & 3;
    s->fd_queue[slot].token = token;
    s->fd_queue[slot].kind = kind;
    s->fd_count++;
}
void wl_server_feed_fd(wl_server_t *s, int64_t shm_id)
{
    wl_server_feed_fd_kind(s, shm_id, WL_FD_SHM);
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

/* Host tests for the M7 graphics library + PS/2 scancode map +
 * GUI protocol size. Pure code over RAM buffers, ASan/UBSan. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include "gfx.h"
#include "ps2_keys.h"
#include "tushi/gui.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

static uint32_t px(gfx_surface_t *s, int x, int y)
{
    return s->pixels[y * s->stride + x] & 0x00FFFFFFu;
}

int main(void)
{
    /* Blending */
    CHECK("blend-opaque", gfx_blend(0x112233, GFX_RGB(0xAA, 0xBB, 0xCC)) == 0xAABBCC);
    CHECK("blend-transparent", gfx_blend(0x112233, GFX_RGBA(0xAA, 0xBB, 0xCC, 0)) == 0x112233);
    uint32_t half = gfx_blend(0x000000, GFX_RGBA(255, 255, 255, 128));
    CHECK("blend-half", half >= 0x7E7E7E && half <= 0x828282);
    CHECK("mix-ends", gfx_mix(0xFF000000u, 0xFFFFFFFFu, 0) == 0x000000u &&
          gfx_mix(0xFF000000u, 0xFFFFFFFFu, 255) == 0xFFFFFFu);
    uint32_t mid = gfx_mix(GFX_RGB(0, 0, 0), GFX_RGB(255, 255, 255), 128);
    CHECK("mix-mid", (mid & 0xFF) >= 0x7E && (mid & 0xFF) <= 0x82);

    /* Surface ops with clipping (hostile coordinates included) */
    static uint32_t buf[64 * 48];
    gfx_surface_t s = {buf, 64, 48, 64};
    gfx_fill(&s, GFX_RGB(10, 20, 30));
    CHECK("fill", px(&s, 0, 0) == 0x0A141E && px(&s, 63, 47) == 0x0A141E);
    gfx_fill_rect(&s, -10, -10, 20, 20, GFX_RGB(255, 0, 0));
    CHECK("clip-neg", px(&s, 0, 0) == 0xFF0000 && px(&s, 9, 9) == 0xFF0000 &&
          px(&s, 10, 10) == 0x0A141E);
    gfx_fill_rect(&s, 60, 44, 100, 100, GFX_RGB(0, 255, 0));
    CHECK("clip-pos", px(&s, 63, 47) == 0x00FF00 && px(&s, 59, 47) == 0x0A141E);
    gfx_fill_rect(&s, 0, 0, -5, -5, GFX_RGB(1, 2, 3)); /* no-op */
    gfx_fill_rect(&s, 1000, 1000, 10, 10, GFX_RGB(1, 2, 3));
    CHECK("clip-noop", px(&s, 0, 0) == 0xFF0000);

    /* Rounded rect: corners stay background, centre filled */
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_rounded_rect(&s, 8, 8, 40, 28, 10, GFX_RGB(255, 255, 255));
    CHECK("rounded-centre", px(&s, 28, 22) == 0xFFFFFF);
    CHECK("rounded-corner", px(&s, 8, 8) == 0x000000);
    CHECK("rounded-edge", px(&s, 28, 9) == 0xFFFFFF && px(&s, 28, 8) > 0x404040);
    gfx_rounded_border(&s, 8, 8, 40, 28, 10, GFX_RGB(255, 0, 0));
    CHECK("border-top", ((px(&s, 28, 9) >> 16) & 0xFF) > 0xC0);

    /* Gradient endpoints + monotonic */
    gfx_gradient_v(&s, 0, 0, 64, 48, GFX_RGB(0, 0, 0), GFX_RGB(255, 255, 255));
    CHECK("grad-top", px(&s, 32, 0) <= 0x050505);
    CHECK("grad-bottom", px(&s, 32, 47) >= 0xFAFAFA);
    CHECK("grad-mid", px(&s, 32, 24) > px(&s, 32, 4) &&
          px(&s, 32, 40) > px(&s, 32, 24));

    /* Line + circle + ring */
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_line(&s, 0, 0, 63, 47, GFX_RGB(255, 255, 255));
    CHECK("line-ends", px(&s, 0, 0) == 0xFFFFFF && px(&s, 63, 47) == 0xFFFFFF);
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_circle(&s, 32, 24, 8, GFX_RGB(0, 255, 255));
    CHECK("circle-centre", px(&s, 32, 24) == 0x00FFFF);
    CHECK("circle-outside", px(&s, 32, 10) == 0x000000);
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_ring(&s, 32, 24, 10, 2, GFX_RGB(255, 255, 0));
    CHECK("ring-edge", px(&s, 42, 24) == 0xFFFF00);
    CHECK("ring-hole", px(&s, 32, 24) == 0x000000);

    /* Shadow darkens but does not paint opaque */
    gfx_fill(&s, GFX_RGB(200, 200, 200));
    gfx_shadow(&s, 16, 12, 32, 24, 8, 10, 120);
    CHECK("shadow-darkens", px(&s, 32, 24) < 0xC8C8C8 &&
          px(&s, 32, 24) > 0x202020);

    /* Blit opaque/alpha/clipped */
    static uint32_t srcbuf[16 * 16];
    gfx_surface_t src = {srcbuf, 16, 16, 16};
    gfx_fill(&src, GFX_RGB(255, 0, 255));
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_blit(&s, &src, 4, 4, 255);
    CHECK("blit-opaque", px(&s, 10, 10) == 0xFF00FF && px(&s, 2, 2) == 0);
    gfx_blit(&s, &src, -8, -8, 255);
    CHECK("blit-clipped", px(&s, 0, 0) == 0xFF00FF);
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_blit(&s, &src, 0, 0, 128);
    uint32_t b = px(&s, 8, 8);
    CHECK("blit-alpha", ((b >> 16) & 0xFF) > 0x70 && ((b >> 16) & 0xFF) < 0x90);
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_blit_rounded(&s, &src, 0, 0, 6);
    CHECK("blit-rounded-corner", px(&s, 0, 0) == 0);
    CHECK("blit-rounded-centre", px(&s, 8, 8) == 0xFF00FF);

    /* Text metrics + rendering changes pixels, lowercase distinct */
    CHECK("text-width", gfx_text_width("Hello", 2) > gfx_text_width("Hi", 2) &&
          gfx_text_width("", 2) == 0);
    CHECK("text-height", gfx_text_height(2) > gfx_text_height(1));
    gfx_fill(&s, GFX_RGB(0, 0, 0));
    gfx_draw_text(&s, 2, 2, "Tushi", GFX_RGB(255, 255, 255), 2);
    int lit = 0;
    for (int i = 0; i < 64 * 48; i++)
        if (buf[i] & 0x00FFFFFFu)
            lit++;
    CHECK("text-draws", lit > 50);
    int32_t wfit = gfx_draw_text_fit(&s, 0, 30, "una stringa molto lunga",
                                     GFX_RGB(255, 255, 255), 2, 60);
    CHECK("text-fit", wfit <= 60);

    /* Dirty-rect math */
    gfx_rect_t u = gfx_rect_union((gfx_rect_t){10, 10, 20, 20},
                                  (gfx_rect_t){25, 5, 20, 20});
    CHECK("rect-union", u.x == 10 && u.y == 5 && u.w == 35 && u.h == 25);
    gfx_rect_t e = gfx_rect_union((gfx_rect_t){0, 0, 0, 0},
                                  (gfx_rect_t){5, 5, 10, 10});
    CHECK("rect-union-empty", e.x == 5 && e.w == 10);
    gfx_rect_t c = gfx_rect_clip((gfx_rect_t){-5, -5, 100, 100}, 64, 48);
    CHECK("rect-clip", c.x == 0 && c.y == 0 && c.w == 64 && c.h == 48);
    gfx_rect_t c2 = gfx_rect_clip((gfx_rect_t){100, 100, 10, 10}, 64, 48);
    CHECK("rect-clip-out", c2.w <= 0 || c2.h <= 0);
    CHECK("rect-contains", gfx_rect_contains((gfx_rect_t){10, 10, 20, 20}, 15, 15) &&
          !gfx_rect_contains((gfx_rect_t){10, 10, 20, 20}, 30, 15));

    /* PS/2 scancode translation */
    CHECK("key-a", ps2_scancode_to_key(0x1E, 0, 0, 0) == 'a');
    CHECK("key-shift-a", ps2_scancode_to_key(0x1E, 0, 1, 0) == 'A');
    CHECK("key-caps-a", ps2_scancode_to_key(0x1E, 0, 0, 1) == 'A');
    CHECK("key-caps-shift-a", ps2_scancode_to_key(0x1E, 0, 1, 1) == 'a');
    CHECK("key-7", ps2_scancode_to_key(0x08, 0, 0, 0) == '7');
    CHECK("key-shift-7", ps2_scancode_to_key(0x08, 0, 1, 0) == '&');
    CHECK("key-f2", ps2_scancode_to_key(0x3C, 0, 0, 0) == TUSHI_KEY_F1 + 1);
    CHECK("key-f12", ps2_scancode_to_key(0x58, 0, 0, 0) == TUSHI_KEY_F1 + 11);
    CHECK("key-enter", ps2_scancode_to_key(0x1C, 0, 0, 0) == TUSHI_KEY_ENTER);
    CHECK("key-space", ps2_scancode_to_key(0x39, 0, 0, 0) == ' ');
    CHECK("key-up-ext", ps2_scancode_to_key(0x48, 1, 0, 0) == TUSHI_KEY_UP);
    CHECK("key-delete-ext", ps2_scancode_to_key(0x53, 1, 0, 0) == TUSHI_KEY_DELETE);
    CHECK("key-unknown", ps2_scancode_to_key(0x5A, 0, 0, 0) == 0);
    CHECK("keypad-7", ps2_scancode_to_key(0x47, 0, 0, 0) == '7');
    CHECK("keypad-plus", ps2_scancode_to_key(0x4E, 0, 0, 0) == '+');

    /* GUI protocol fits the 56-byte IPC payload exactly */
    CHECK("gui-msg-size", sizeof(tushi_gui_msg_t) == 56);

    printf("GFX-HOST PASS=%d FAIL=%d\n", passed, failed);
    return failed ? 1 : 0;
}

/* Tushi native graphics library (M7) — pure software rendering
 * over caller-owned 32-bit surfaces, host-testable. Colors are
 * 0xAARRGGBB; surfaces store 0x00RRGGBB words (the compositor
 * converts to the framebuffer wire format on present).
 * No syscalls in here: the same code draws window surfaces in
 * clients and the composited desktop in the display server. */
#ifndef TUSHI_SDK_GFX_H
#define TUSHI_SDK_GFX_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint32_t *pixels;
    int32_t w, h;
    int32_t stride; /* pixels per row */
} gfx_surface_t;

typedef struct { int32_t x, y, w, h; } gfx_rect_t;

#define GFX_RGB(r, g, b) \
    (0xFF000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (b))
#define GFX_RGBA(r, g, b, a) \
    (((uint32_t)(a) << 24) | ((uint32_t)(r) << 16) | \
     ((uint32_t)(g) << 8) | (b))

/* Alpha-blend fg (0xAARRGGBB) over bg (0x00RRGGBB) -> 0x00RRGGBB. */
uint32_t gfx_blend(uint32_t bg, uint32_t fg);
uint32_t gfx_mix(uint32_t a, uint32_t b, int32_t t255);

void gfx_fill(gfx_surface_t *s, uint32_t color);
void gfx_fill_rect(gfx_surface_t *s, int32_t x, int32_t y,
                   int32_t w, int32_t h, uint32_t color);
void gfx_rounded_rect(gfx_surface_t *s, int32_t x, int32_t y,
                      int32_t w, int32_t h, int32_t radius,
                      uint32_t color);
void gfx_rounded_border(gfx_surface_t *s, int32_t x, int32_t y,
                        int32_t w, int32_t h, int32_t radius,
                        uint32_t color);
void gfx_gradient_v(gfx_surface_t *s, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t top, uint32_t bottom);
void gfx_gradient_diag(gfx_surface_t *s, uint32_t top_left,
                       uint32_t bottom_right);
void gfx_line(gfx_surface_t *s, int32_t x0, int32_t y0,
              int32_t x1, int32_t y1, uint32_t color);
void gfx_circle(gfx_surface_t *s, int32_t cx, int32_t cy, int32_t r,
                uint32_t color);
void gfx_ring(gfx_surface_t *s, int32_t cx, int32_t cy, int32_t r,
              int32_t thickness, uint32_t color);
/* Soft drop shadow: rounded rect with alpha falloff. */
void gfx_shadow(gfx_surface_t *s, int32_t x, int32_t y,
                int32_t w, int32_t h, int32_t radius, int32_t blur,
                uint8_t alpha);

/* Blit src rect into dst at (dx,dy), clipped; alpha=255 opaque. */
void gfx_blit(gfx_surface_t *dst, const gfx_surface_t *src,
              int32_t dx, int32_t dy, uint8_t alpha);
/* Blit with rounded-corner mask (window content). */
void gfx_blit_rounded(gfx_surface_t *dst, const gfx_surface_t *src,
                      int32_t dx, int32_t dy, int32_t radius);

/* Text: 5x7 hand-drawn font, bilinear-smoothed. scale 2 => glyph
 * cell 12x16 px. Returns pixel width. */
int32_t gfx_text_width(const char *text, int32_t scale);
int32_t gfx_text_height(int32_t scale);
int32_t gfx_draw_text(gfx_surface_t *s, int32_t x, int32_t y,
                      const char *text, uint32_t color, int32_t scale);
/* Truncate with ".." to fit max_w; returns width drawn. */
int32_t gfx_draw_text_fit(gfx_surface_t *s, int32_t x, int32_t y,
                          const char *text, uint32_t color,
                          int32_t scale, int32_t max_w);

/* Dirty-rect union (empty rect has w<=0). */
gfx_rect_t gfx_rect_union(gfx_rect_t a, gfx_rect_t b);
gfx_rect_t gfx_rect_clip(gfx_rect_t r, int32_t w, int32_t h);
int gfx_rect_contains(gfx_rect_t r, int32_t x, int32_t y);

#endif /* TUSHI_SDK_GFX_H */

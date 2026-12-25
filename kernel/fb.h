/* Software framebuffer drawing on a linear 32-bit GOP framebuffer.
 * Pure logic over a caller-supplied buffer, so host tests can exercise it
 * on RAM. Colors are 0x00RRGGBB; fb_put_pixel converts to the wire format. */
#ifndef TUSHI_KERNEL_FB_H
#define TUSHI_KERNEL_FB_H

#include <stdint.h>
#include "tushi/boot_info.h"
#include "font5x7.h"

typedef struct {
    volatile uint32_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t stride; /* pixels per scan line */
    uint32_t format; /* TUSHI_PIXEL_* */
} framebuffer;

static inline uint32_t fb_encode(const framebuffer *fb, uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    if (fb->format == TUSHI_PIXEL_BGRX)
        return (r << 16) | (g << 8) | b;
    return (b << 16) | (g << 8) | r; /* RGBX in memory */
}

static inline void fb_put_pixel(const framebuffer *fb, int32_t x, int32_t y,
                                uint32_t rgb)
{
    if (x < 0 || y < 0 || (uint32_t)x >= fb->width || (uint32_t)y >= fb->height)
        return;
    fb->pixels[(uint64_t)(uint32_t)y * fb->stride + (uint32_t)x] = fb_encode(fb, rgb);
}

static inline void fb_fill_rect(const framebuffer *fb, int32_t x, int32_t y,
                                int32_t w, int32_t h, uint32_t rgb)
{
    for (int32_t j = 0; j < h; j++)
        for (int32_t i = 0; i < w; i++)
            fb_put_pixel(fb, x + i, y + j, rgb);
}

/* Vertical gradient from top_rgb to bottom_rgb. */
static inline void fb_gradient(const framebuffer *fb, uint32_t top_rgb,
                               uint32_t bottom_rgb)
{
    if (fb->height == 0) return;
    for (uint32_t y = 0; y < fb->height; y++) {
        uint32_t t = fb->height > 1 ? (y * 255) / (fb->height - 1) : 0;
        uint32_t r = (((top_rgb >> 16) & 0xff) * (255 - t) +
                      ((bottom_rgb >> 16) & 0xff) * t) / 255;
        uint32_t g = (((top_rgb >> 8) & 0xff) * (255 - t) +
                      ((bottom_rgb >> 8) & 0xff) * t) / 255;
        uint32_t b = ((top_rgb & 0xff) * (255 - t) +
                      (bottom_rgb & 0xff) * t) / 255;
        uint32_t enc = fb_encode(fb, (r << 16) | (g << 8) | b);
        volatile uint32_t *row = fb->pixels + (uint64_t)y * fb->stride;
        for (uint32_t x = 0; x < fb->width; x++) row[x] = enc;
    }
}

/* Draw text with the 5x7 font scaled by `scale` (>=1). Returns width used. */
static inline int32_t fb_draw_text(const framebuffer *fb, int32_t x, int32_t y,
                                   const char *text, uint32_t rgb, int32_t scale)
{
    if (scale < 1) scale = 1;
    int32_t cx = x;
    for (const char *p = text; *p; p++) {
        const glyph5x7 *g = font5x7_find(*p);
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (g->rows[row] & (0x10 >> col))
                    fb_fill_rect(fb, cx + col * scale, y + row * scale,
                                 scale, scale, rgb);
        cx += 6 * scale;
    }
    return cx - x;
}

static inline int32_t fb_text_width(const char *text, int32_t scale)
{
    if (scale < 1) scale = 1;
    int32_t n = 0;
    while (text[n]) n++;
    return n * 6 * scale;
}

#endif

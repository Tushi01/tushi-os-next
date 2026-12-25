/* Tushi native graphics library (M7). See gfx.h. */
#include "gfx.h"
#include "gfx_font.h"

static int32_t imin(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t imax(int32_t a, int32_t b) { return a > b ? a : b; }
static int32_t iabs(int32_t a) { return a < 0 ? -a : a; }

uint32_t gfx_blend(uint32_t bg, uint32_t fg)
{
    uint32_t a = fg >> 24;
    if (a == 0)
        return bg & 0x00FFFFFFu;
    if (a == 255)
        return fg & 0x00FFFFFFu;
    uint32_t ia = 255 - a;
    uint32_t r = (((fg >> 16) & 0xFF) * a + ((bg >> 16) & 0xFF) * ia) / 255;
    uint32_t g = (((fg >> 8) & 0xFF) * a + ((bg >> 8) & 0xFF) * ia) / 255;
    uint32_t b = ((fg & 0xFF) * a + (bg & 0xFF) * ia) / 255;
    return (r << 16) | (g << 8) | b;
}

uint32_t gfx_mix(uint32_t a, uint32_t b, int32_t t255)
{
    if (t255 < 0) t255 = 0;
    if (t255 > 255) t255 = 255;
    return gfx_blend(a, (b & 0x00FFFFFFu) | ((uint32_t)t255 << 24));
}

static inline void put_px(gfx_surface_t *s, int32_t x, int32_t y,
                          uint32_t color)
{
    if (x < 0 || y < 0 || x >= s->w || y >= s->h)
        return;
    uint32_t *p = &s->pixels[y * s->stride + x];
    *p = (color >> 24) == 255 ? (color & 0x00FFFFFFu)
                              : gfx_blend(*p, color);
}

void gfx_fill(gfx_surface_t *s, uint32_t color)
{
    gfx_fill_rect(s, 0, 0, s->w, s->h, color);
}

void gfx_fill_rect(gfx_surface_t *s, int32_t x, int32_t y,
                   int32_t w, int32_t h, uint32_t color)
{
    int32_t x0 = imax(x, 0), y0 = imax(y, 0);
    int32_t x1 = imin(x + w, s->w), y1 = imin(y + h, s->h);
    if (x1 <= x0 || y1 <= y0)
        return;
    if ((color >> 24) == 255) {
        uint32_t c = color & 0x00FFFFFFu;
        for (int32_t j = y0; j < y1; j++) {
            uint32_t *row = &s->pixels[j * s->stride];
            for (int32_t i = x0; i < x1; i++)
                row[i] = c;
        }
    } else {
        for (int32_t j = y0; j < y1; j++)
            for (int32_t i = x0; i < x1; i++) {
                uint32_t *p = &s->pixels[j * s->stride + i];
                *p = gfx_blend(*p, color);
            }
    }
}

/* Distance-based rounded rect: inside when the point is within
 * radius of the inner rectangle. Alpha falls off over 1px at the
 * edge for anti-aliasing. */
static int32_t rounded_alpha(int32_t x, int32_t y, int32_t rx,
                             int32_t ry, int32_t w, int32_t h,
                             int32_t radius)
{
    if (radius <= 0)
        return (x >= rx && x < rx + w && y >= ry && y < ry + h)
                   ? 255 : 0;
    int32_t cx = x < rx + radius ? rx + radius
                 : x >= rx + w - radius ? rx + w - radius - 1 : x;
    int32_t cy = y < ry + radius ? ry + radius
                 : y >= ry + h - radius ? ry + h - radius - 1 : y;
    int32_t dx = x - cx, dy = y - cy;
    int32_t d2 = dx * dx + dy * dy;
    int32_t r = radius;
    if (d2 <= (r - 1) * (r - 1))
        return 255;
    if (d2 >= (r + 1) * (r + 1))
        return 0;
    /* linear falloff between r-1 and r+1 (approx via d2) */
    int32_t span = (r + 1) * (r + 1) - (r - 1) * (r - 1);
    if (span <= 0)
        return 0;
    return 255 - (d2 - (r - 1) * (r - 1)) * 255 / span;
}

void gfx_rounded_rect(gfx_surface_t *s, int32_t x, int32_t y,
                      int32_t w, int32_t h, int32_t radius,
                      uint32_t color)
{
    if (w <= 0 || h <= 0)
        return;
    if (radius > w / 2) radius = w / 2;
    if (radius > h / 2) radius = h / 2;
    uint32_t base_a = color >> 24;
    int32_t x0 = imax(x, 0), y0 = imax(y, 0);
    int32_t x1 = imin(x + w, s->w), y1 = imin(y + h, s->h);
    for (int32_t j = y0; j < y1; j++)
        for (int32_t i = x0; i < x1; i++) {
            int32_t a = rounded_alpha(i, j, x, y, w, h, radius);
            if (!a)
                continue;
            uint32_t c = (color & 0x00FFFFFFu) |
                         ((uint32_t)(a * (int32_t)base_a / 255) << 24);
            uint32_t *p = &s->pixels[j * s->stride + i];
            *p = gfx_blend(*p, c);
        }
}

void gfx_rounded_border(gfx_surface_t *s, int32_t x, int32_t y,
                        int32_t w, int32_t h, int32_t radius,
                        uint32_t color)
{
    /* Border = outer rounded alpha minus inner (inset 1) alpha. */
    uint32_t base_a = color >> 24;
    int32_t x0 = imax(x, 0), y0 = imax(y, 0);
    int32_t x1 = imin(x + w, s->w), y1 = imin(y + h, s->h);
    for (int32_t j = y0; j < y1; j++)
        for (int32_t i = x0; i < x1; i++) {
            int32_t outer = rounded_alpha(i, j, x, y, w, h, radius);
            int32_t inner = rounded_alpha(i, j, x + 1, y + 1, w - 2,
                                          h - 2, radius > 0 ? radius - 1 : 0);
            int32_t a = outer - inner;
            if (a <= 0)
                continue;
            if (a > 255) a = 255;
            uint32_t c = (color & 0x00FFFFFFu) |
                         ((uint32_t)(a * (int32_t)base_a / 255) << 24);
            uint32_t *p = &s->pixels[j * s->stride + i];
            *p = gfx_blend(*p, c);
        }
}

void gfx_gradient_v(gfx_surface_t *s, int32_t x, int32_t y,
                    int32_t w, int32_t h, uint32_t top, uint32_t bottom)
{
    if (h <= 0)
        return;
    for (int32_t j = 0; j < h; j++) {
        int32_t t = h > 1 ? j * 255 / (h - 1) : 0;
        gfx_fill_rect(s, x, y + j, w, 1, gfx_mix(top, bottom, t) |
                                         0xFF000000u);
    }
}

void gfx_gradient_diag(gfx_surface_t *s, uint32_t top_left,
                       uint32_t bottom_right)
{
    for (int32_t j = 0; j < s->h; j++) {
        uint32_t *row = &s->pixels[j * s->stride];
        for (int32_t i = 0; i < s->w; i++) {
            int32_t t = (s->w + s->h > 2)
                            ? (i + j) * 255 / (s->w + s->h - 2) : 0;
            row[i] = gfx_mix(top_left, bottom_right, t);
        }
    }
}

void gfx_line(gfx_surface_t *s, int32_t x0, int32_t y0,
              int32_t x1, int32_t y1, uint32_t color)
{
    int32_t dx = iabs(x1 - x0), dy = -iabs(y1 - y0);
    int32_t sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        put_px(s, x0, y0, color);
        if (x0 == x1 && y0 == y1)
            break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void gfx_circle(gfx_surface_t *s, int32_t cx, int32_t cy, int32_t r,
                uint32_t color)
{
    uint32_t base_a = color >> 24;
    for (int32_t j = cy - r - 1; j <= cy + r + 1; j++)
        for (int32_t i = cx - r - 1; i <= cx + r + 1; i++) {
            int32_t dx = i - cx, dy = j - cy;
            int32_t d2 = dx * dx + dy * dy;
            int32_t a;
            if (d2 <= (r - 1) * (r - 1))
                a = 255;
            else if (d2 >= (r + 1) * (r + 1))
                continue;
            else {
                int32_t span = (r + 1) * (r + 1) - (r - 1) * (r - 1);
                a = span > 0 ? 255 - (d2 - (r - 1) * (r - 1)) * 255 / span
                             : 0;
            }
            uint32_t c = (color & 0x00FFFFFFu) |
                         ((uint32_t)(a * (int32_t)base_a / 255) << 24);
            put_px(s, i, j, c);
        }
}

void gfx_ring(gfx_surface_t *s, int32_t cx, int32_t cy, int32_t r,
              int32_t thickness, uint32_t color)
{
    for (int32_t j = cy - r - 1; j <= cy + r + 1; j++)
        for (int32_t i = cx - r - 1; i <= cx + r + 1; i++) {
            int32_t dx = i - cx, dy = j - cy;
            int32_t d2 = dx * dx + dy * dy;
            int32_t ri = r - thickness;
            if (d2 <= r * r && (ri <= 0 || d2 >= ri * ri))
                put_px(s, i, j, color);
        }
}

void gfx_shadow(gfx_surface_t *s, int32_t x, int32_t y,
                int32_t w, int32_t h, int32_t radius, int32_t blur,
                uint8_t alpha)
{
    if (blur < 1) blur = 1;
    for (int32_t j = y - blur; j < y + h + blur; j++)
        for (int32_t i = x - blur; i < x + w + blur; i++) {
            /* distance outside the rounded rect, approx */
            int32_t cx = i < x + radius ? x + radius
                         : i >= x + w - radius ? x + w - radius - 1 : i;
            int32_t cy = j < y + radius ? y + radius
                         : j >= y + h - radius ? y + h - radius - 1 : j;
            int32_t dx = i - cx, dy = j - cy;
            int32_t d2 = dx * dx + dy * dy;
            int32_t rr = radius + blur;
            if (d2 >= rr * rr)
                continue;
            int32_t a;
            if (d2 <= radius * radius)
                a = alpha;
            else
                a = alpha * (rr * rr - d2) / (rr * rr - radius * radius);
            if (a <= 0)
                continue;
            put_px(s, i, j, ((uint32_t)a << 24) | 0x000000u);
        }
}

void gfx_blit(gfx_surface_t *dst, const gfx_surface_t *src,
              int32_t dx, int32_t dy, uint8_t alpha)
{
    int32_t x0 = imax(dx, 0), y0 = imax(dy, 0);
    int32_t x1 = imin(dx + src->w, dst->w);
    int32_t y1 = imin(dy + src->h, dst->h);
    for (int32_t j = y0; j < y1; j++) {
        const uint32_t *srow = &src->pixels[(j - dy) * src->stride];
        uint32_t *drow = &dst->pixels[j * dst->stride];
        if (alpha == 255) {
            for (int32_t i = x0; i < x1; i++)
                drow[i] = srow[i - dx] & 0x00FFFFFFu;
        } else if (alpha > 0) {
            for (int32_t i = x0; i < x1; i++)
                drow[i] = gfx_blend(drow[i],
                                    (srow[i - dx] & 0x00FFFFFFu) |
                                        ((uint32_t)alpha << 24));
        }
    }
}

void gfx_blit_rounded(gfx_surface_t *dst, const gfx_surface_t *src,
                      int32_t dx, int32_t dy, int32_t radius)
{
    int32_t x0 = imax(dx, 0), y0 = imax(dy, 0);
    int32_t x1 = imin(dx + src->w, dst->w);
    int32_t y1 = imin(dy + src->h, dst->h);
    for (int32_t j = y0; j < y1; j++)
        for (int32_t i = x0; i < x1; i++) {
            int32_t a = rounded_alpha(i, j, dx, dy, src->w, src->h,
                                      radius);
            if (!a)
                continue;
            uint32_t sp = src->pixels[(j - dy) * src->stride + (i - dx)];
            uint32_t *dp = &dst->pixels[j * dst->stride + i];
            *dp = a == 255 ? (sp & 0x00FFFFFFu)
                           : gfx_blend(*dp, (sp & 0x00FFFFFFu) |
                                                ((uint32_t)a << 24));
        }
}

/* ---- text ---- */

int32_t gfx_text_width(const char *text, int32_t scale)
{
    if (scale < 1) scale = 1;
    int32_t n = 0;
    while (text[n])
        n++;
    return n ? n * 6 * scale - scale : 0;
}
int32_t gfx_text_height(int32_t scale)
{
    if (scale < 1) scale = 1;
    return 7 * scale;
}

static int glyph_px(const gfx_glyph_t *g, int32_t col, int32_t row)
{
    if (col < 0 || col > 4 || row < 0 || row > 6)
        return 0;
    return (g->rows[row] & (0x10 >> col)) ? 255 : 0;
}

int32_t gfx_draw_text(gfx_surface_t *s, int32_t x, int32_t y,
                      const char *text, uint32_t color, int32_t scale)
{
    if (scale < 1) scale = 1;
    uint32_t base_a = color >> 24;
    int32_t cx = x;
    for (const char *p = text; *p; p++) {
        const gfx_glyph_t *g = gfx_font_find(*p);
        int32_t gw = 5 * scale, gh = 7 * scale;
        for (int32_t j = 0; j < gh; j++) {
            /* bilinear sample in glyph space (fixed point x256) */
            int32_t gy = (j * 256 / scale) - 128;
            int32_t row0 = gy >> 8;
            int32_t fy = gy & 255;
            for (int32_t i = 0; i < gw; i++) {
                int32_t gx = (i * 256 / scale) - 128;
                int32_t col0 = gx >> 8;
                int32_t fx = gx & 255;
                int32_t v00 = glyph_px(g, col0, row0);
                int32_t v10 = glyph_px(g, col0 + 1, row0);
                int32_t v01 = glyph_px(g, col0, row0 + 1);
                int32_t v11 = glyph_px(g, col0 + 1, row0 + 1);
                int32_t top = v00 + (v10 - v00) * fx / 256;
                int32_t bot = v01 + (v11 - v01) * fx / 256;
                int32_t a = top + (bot - top) * fy / 256;
                if (a < 24)
                    continue;
                /* slight gamma so strokes stay solid */
                a = a + (255 - a) * a / 512;
                if (a > 255) a = 255;
                uint32_t c = (color & 0x00FFFFFFu) |
                             ((uint32_t)(a * (int32_t)base_a / 255) << 24);
                put_px(s, cx + i, y + j, c);
            }
        }
        cx += 6 * scale;
    }
    return cx - x - (text[0] ? scale : 0);
}

int32_t gfx_draw_text_fit(gfx_surface_t *s, int32_t x, int32_t y,
                          const char *text, uint32_t color,
                          int32_t scale, int32_t max_w)
{
    if (gfx_text_width(text, scale) <= max_w)
        return gfx_draw_text(s, x, y, text, color, scale);
    char buf[96];
    int32_t n = 0;
    while (text[n] && n < 90) {
        buf[n] = text[n];
        n++;
        buf[n] = '\0';
        if (gfx_text_width(buf, scale) +
                gfx_text_width("..", scale) > max_w) {
            n--;
            break;
        }
    }
    if (n < 0) n = 0;
    buf[n] = '.';
    buf[n + 1] = '.';
    buf[n + 2] = '\0';
    return gfx_draw_text(s, x, y, buf, color, scale);
}

/* ---- rects ---- */

gfx_rect_t gfx_rect_union(gfx_rect_t a, gfx_rect_t b)
{
    if (a.w <= 0 || a.h <= 0)
        return b;
    if (b.w <= 0 || b.h <= 0)
        return a;
    int32_t x0 = imin(a.x, b.x), y0 = imin(a.y, b.y);
    int32_t x1 = imax(a.x + a.w, b.x + b.w);
    int32_t y1 = imax(a.y + a.h, b.y + b.h);
    gfx_rect_t r = {x0, y0, x1 - x0, y1 - y0};
    return r;
}

gfx_rect_t gfx_rect_clip(gfx_rect_t r, int32_t w, int32_t h)
{
    int32_t x0 = imax(r.x, 0), y0 = imax(r.y, 0);
    int32_t x1 = imin(r.x + r.w, w), y1 = imin(r.y + r.h, h);
    gfx_rect_t out = {x0, y0, x1 - x0, y1 - y0};
    if (out.w < 0) out.w = 0;
    if (out.h < 0) out.h = 0;
    return out;
}

int gfx_rect_contains(gfx_rect_t r, int32_t x, int32_t y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

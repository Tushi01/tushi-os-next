/* Cairo/fontconfig stack test (SWARM3 track C, GTK-prep):
 * real upstream cairo 1.16.0 + pixman 0.42.2 + fontconfig
 * 2.15.0 + freetype 2.13.3 + expat 2.6.4 + libpng 1.6.43 +
 * zlib 1.3.1, all musl-static, pinned+sha256-fetched and
 * built by build-cairo.sh in this directory (nothing
 * third-party committed; licences in docs/THIRD-PARTY.md).
 *
 * In-guest proof, named app only (/bin/cairo-test):
 *  - fontconfig parses /etc/fonts/fonts.conf (expat), scans
 *    /usr/share/fonts (real DejaVuSans.ttf 2.37), matches
 *    "DejaVu Sans" to that exact file and builds/uses its
 *    on-disk cache under /home/.cache/fontconfig;
 *  - cairo image surface (pixman) draws filled shapes, a
 *    gradient and real text through cairo-ft/fontconfig;
 *  - exact pixels are asserted in memory, the surface is
 *    written as PNG to TushiFS (/home/cairo-test.png),
 *    re-opened through cairo/libpng, dimensions and pixels
 *    re-asserted, and a second render+PNG write must be
 *    byte-identical (deterministic hash printed).
 * Success prints CAIRO-APP-OK, exit 55. Any failure prints
 * CAIRO-FAIL <what> and exits 1. No GTK claim: this is the
 * graphics/font stack GTK would sit on, image surface only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cairo.h>
#include <cairo-ft.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <pixman.h>
#include <png.h>
#include <zlib.h>
#include <expat.h>

#define W 320
#define H 200
#define PNG_PATH "/home/cairo-test.png"
#define PNG2_PATH "/home/cairo-test-2.png"
#define FONT_PATH "/usr/share/fonts/DejaVuSans.ttf"

static void fail(const char *what)
{
    printf("CAIRO-FAIL %s\n", what);
    fflush(stdout);
    exit(1);
}

static uint32_t pixel(cairo_surface_t *s, int x, int y)
{
    unsigned char *data = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    uint32_t v;
    memcpy(&v, data + y * stride + x * 4, 4);
    return v; /* ARGB32 premultiplied, native endian */
}

static uint64_t fnv1a(const unsigned char *p, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t surface_hash(cairo_surface_t *s)
{
    unsigned char *data = cairo_image_surface_get_data(s);
    int stride = cairo_image_surface_get_stride(s);
    uint64_t h = 1469598103934665603ULL;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W * 4; x++) {
            h ^= data[y * stride + x];
            h *= 1099511628211ULL;
        }
    return h;
}

static long file_hash(const char *path, uint64_t *hash)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    unsigned char buf[4096];
    size_t n;
    long total = 0;
    uint64_t h = 1469598103934665603ULL;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h ^= buf[i];
            h *= 1099511628211ULL;
        }
        total += (long)n;
    }
    fclose(f);
    *hash = h;
    return total;
}

static cairo_surface_t *render(FcPattern *match)
{
    cairo_surface_t *s =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS)
        fail("image-surface-create");
    cairo_t *cr = cairo_create(s);

    /* White background. */
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    /* Red filled rectangle. */
    cairo_set_source_rgb(cr, 1, 0, 0);
    cairo_rectangle(cr, 10, 10, 100, 50);
    cairo_fill(cr);
    /* Blue filled circle. */
    cairo_set_source_rgb(cr, 0, 0, 1);
    cairo_arc(cr, 240, 60, 40, 0, 2 * 3.141592653589793);
    cairo_fill(cr);
    /* Green stroked line. */
    cairo_set_source_rgb(cr, 0, 0.6, 0);
    cairo_set_line_width(cr, 6);
    cairo_move_to(cr, 10, 100);
    cairo_line_to(cr, 310, 100);
    cairo_stroke(cr);
    /* Linear gradient band (black -> white) at the bottom. */
    cairo_pattern_t *grad =
        cairo_pattern_create_linear(0, 170, W, 170);
    cairo_pattern_add_color_stop_rgb(grad, 0, 0, 0, 0);
    cairo_pattern_add_color_stop_rgb(grad, 1, 1, 1, 1);
    cairo_set_source(cr, grad);
    cairo_rectangle(cr, 0, 170, W, 30);
    cairo_fill(cr);
    cairo_pattern_destroy(grad);

    /* Real text via fontconfig-matched FreeType face. */
    cairo_font_face_t *face =
        cairo_ft_font_face_create_for_pattern(match);
    if (cairo_font_face_status(face) != CAIRO_STATUS_SUCCESS)
        fail("ft-font-face");
    cairo_set_font_face(cr, face);
    cairo_set_font_size(cr, 32);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, "Tushi", &ext);
    if (ext.width < 50 || ext.height < 15)
        fail("text-extents");
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_move_to(cr, 20, 155);
    cairo_show_text(cr, "Tushi");
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS)
        fail("cairo-status");
    cairo_font_face_destroy(face);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

static void check_pixels(cairo_surface_t *s)
{
    if (cairo_image_surface_get_width(s) != W ||
        cairo_image_surface_get_height(s) != H)
        fail("dimensions");
    if (pixel(s, 5, 5) != 0xffffffffu)
        fail("pixel-white");
    if (pixel(s, 60, 35) != 0xffff0000u)
        fail("pixel-red-rect");
    if (pixel(s, 240, 60) != 0xff0000ffu)
        fail("pixel-blue-circle");
    /* Gradient: dark at left edge, bright at right edge. */
    uint32_t gl = pixel(s, 2, 185), gr = pixel(s, W - 3, 185);
    if ((gl & 0xff) > 16 || (gr & 0xff) < 240)
        fail("pixel-gradient");
    /* Text: a real glyph run leaves many dark pixels in its
     * band (y 120..160, x 15..160) over the white ground. */
    int dark = 0;
    for (int y = 120; y < 160; y++)
        for (int x = 15; x < 160; x++) {
            uint32_t v = pixel(s, x, y);
            if ((v & 0xff) < 80 && ((v >> 8) & 0xff) < 80 &&
                ((v >> 16) & 0xff) < 80)
                dark++;
        }
    if (dark < 200)
        fail("pixel-text-dark-count");
    printf("CAIRO-PIXEL-OK dark=%d\n", dark);
}

int main(void)
{
    /* fontconfig config/cache locations are ours, declared:
     * /etc/fonts/fonts.conf (committed, see fonts.conf here),
     * cache under the writable home (uid 1000). */
    setenv("FONTCONFIG_FILE", "/etc/fonts/fonts.conf", 1);
    if (!getenv("HOME"))
        setenv("HOME", "/home", 1);
    mkdir("/home/.cache", 0755);
    mkdir("/home/.cache/fontconfig", 0755);

    FT_Library ft;
    if (FT_Init_FreeType(&ft) != 0)
        fail("freetype-init");
    FT_Int fmaj, fmin, fpat;
    FT_Library_Version(ft, &fmaj, &fmin, &fpat);
    printf("cairo %s pixman %s fontconfig %d freetype %d.%d.%d "
           "libpng %s zlib %s expat %s\n",
           cairo_version_string(), pixman_version_string(),
           FcGetVersion(), fmaj, fmin, fpat, png_libpng_ver,
           zlibVersion(), XML_ExpatVersion());
    if (strcmp(cairo_version_string(), "1.16.0") != 0 ||
        strcmp(pixman_version_string(), "0.42.2") != 0 ||
        FcGetVersion() != 21500 ||
        fmaj != 2 || fmin != 13 || fpat != 3 ||
        strcmp(png_libpng_ver, "1.6.43") != 0 ||
        strcmp(zlibVersion(), "1.3.1") != 0)
        fail("version-pin");
    FT_Done_FreeType(ft);

    if (!FcInit())
        fail("fcinit");
    FcPattern *pat = FcPatternCreate();
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)"DejaVu Sans");
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern *match = FcFontMatch(NULL, pat, &res);
    if (!match)
        fail("fcfontmatch-null");
    FcChar8 *file = NULL, *family = NULL;
    if (FcPatternGetString(match, FC_FILE, 0, &file) != FcResultMatch ||
        FcPatternGetString(match, FC_FAMILY, 0, &family) != FcResultMatch)
        fail("fcpattern-get");
    printf("fontconfig match family=%s file=%s\n", family, file);
    if (strcmp((const char *)file, FONT_PATH) != 0 ||
        strstr((const char *)family, "DejaVu Sans") == NULL)
        fail("fc-match-not-dejavu");
    /* The system font set really contains the scanned font. */
    FcFontSet *set = FcConfigGetFonts(NULL, FcSetSystem);
    if (!set || set->nfont < 1)
        fail("fc-fontset-empty");
    printf("CAIRO-FONTCONFIG-OK fonts=%d\n", set->nfont);

    cairo_surface_t *s = render(match);
    check_pixels(s);
    uint64_t hash1 = surface_hash(s);
    if (cairo_surface_write_to_png(s, PNG_PATH) !=
        CAIRO_STATUS_SUCCESS)
        fail("png-write");
    cairo_surface_destroy(s);

    /* Determinism: a second identical render hashes the same
     * in memory and produces a byte-identical PNG file. */
    cairo_surface_t *s2 = render(match);
    if (surface_hash(s2) != hash1)
        fail("render-not-deterministic");
    if (cairo_surface_write_to_png(s2, PNG2_PATH) !=
        CAIRO_STATUS_SUCCESS)
        fail("png2-write");
    cairo_surface_destroy(s2);
    uint64_t ph1, ph2;
    long sz1 = file_hash(PNG_PATH, &ph1);
    long sz2 = file_hash(PNG2_PATH, &ph2);
    if (sz1 < 1000 || sz1 != sz2 || ph1 != ph2)
        fail("png-not-deterministic");
    unlink(PNG2_PATH);

    /* Re-open the PNG from TushiFS through cairo/libpng. */
    cairo_surface_t *back = cairo_image_surface_create_from_png(PNG_PATH);
    if (cairo_surface_status(back) != CAIRO_STATUS_SUCCESS)
        fail("png-reopen");
    check_pixels(back);
    if (surface_hash(back) != hash1)
        fail("png-roundtrip-hash");
    cairo_surface_destroy(back);
    printf("CAIRO-PNG-OK size=%ld pnghash=%016llx surfhash=%016llx\n",
           sz1, (unsigned long long)ph1,
           (unsigned long long)hash1);
    (void)fnv1a;

    FcPatternDestroy(match);
    FcPatternDestroy(pat);
    FcFini();
    printf("CAIRO-APP-OK\n");
    fflush(stdout);
    return 55;
}

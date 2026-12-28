/* Colibri Lite -- drawing (see gfx.h) */
#include "kernel.h"
#include "font_data.h"

int screen_w, screen_h;          /* size in points (what everyone else uses) */
int gfx_scale = 1;              /* Retina: 2 = every point is 2 x 2 pixels */
static int phys_w, phys_h;      /* real pixels of the screen */
static u32 *gfx_back;           /* drawing happens here */
static volatile u32 *gfx_fb;        /* the real framebuffer */
static int gfx_fb_pitch, gfx_fb_bgr;
static int gfx_dirty_x0, gfx_dirty_y0, gfx_dirty_x1, gfx_dirty_y1;  /* changed area, not shown yet */
static int gfx_clip_x0, gfx_clip_y0, gfx_clip_x1, gfx_clip_y1;      /* only draw inside this rectangle ("clip") */
static u32 *gfx_blur_buf;           /* scratch area for the blur */

static void pgfx_clip(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) { gfx_clip_x0 = 0; gfx_clip_y0 = 0; gfx_clip_x1 = phys_w; gfx_clip_y1 = phys_h; return; }
    gfx_clip_x0 = x < 0 ? 0 : x;
    gfx_clip_y0 = y < 0 ? 0 : y;
    gfx_clip_x1 = x + w > phys_w ? phys_w : x + w;
    gfx_clip_y1 = y + h > phys_h ? phys_h : y + h;
}

static inline u32 gfx_blend(u32 d, u32 s, u32 a) {
    u32 rb, g;
    if (a >= 255) return s;
    if (a == 0) return d;
    rb = (s & 0xFF00FF) * a + (d & 0xFF00FF) * (255 - a);
    rb = ((rb + 0x800080 + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF;
    g = (s & 0xFF00) * a + (d & 0xFF00) * (255 - a);
    g = ((g + 0x8000 + ((g >> 8) & 0xFF00)) >> 8) & 0xFF00;
    return rb | g;
}

static void gfx_mark_dirty(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (gfx_dirty_x1 <= gfx_dirty_x0) { gfx_dirty_x0 = x; gfx_dirty_y0 = y; gfx_dirty_x1 = x + w; gfx_dirty_y1 = y + h; return; }
    if (x < gfx_dirty_x0) gfx_dirty_x0 = x;
    if (y < gfx_dirty_y0) gfx_dirty_y0 = y;
    if (x + w > gfx_dirty_x1) gfx_dirty_x1 = x + w;
    if (y + h > gfx_dirty_y1) gfx_dirty_y1 = y + h;
}

/* Trim to the clip rectangle; 0 = nothing left */
static int gfx_clip_rect(int *x, int *y, int *w, int *h) {
    if (*x < gfx_clip_x0) { *w -= gfx_clip_x0 - *x; *x = gfx_clip_x0; }
    if (*y < gfx_clip_y0) { *h -= gfx_clip_y0 - *y; *y = gfx_clip_y0; }
    if (*x + *w > gfx_clip_x1) *w = gfx_clip_x1 - *x;
    if (*y + *h > gfx_clip_y1) *h = gfx_clip_y1 - *y;
    return *w > 0 && *h > 0;
}

void gfx_init(int width, int height, int pitch, u64 fb_addr, int bgr) {
    phys_w = width;
    phys_h = height;
    /* Retina: a big screen (from 2560 x 1440) is drawn twice as fine --
       same size on screen, but 4 times as many pixels for text and shapes */
    gfx_scale = width >= 2560 && height >= 1440 ? 2 : 1;
    screen_w = width / gfx_scale;
    screen_h = height / gfx_scale;
    gfx_fb = (volatile u32 *)fb_addr;
    gfx_fb_pitch = pitch;
    gfx_fb_bgr = bgr;
    gfx_back = kmalloc((u64)width * height * 4);
    gfx_blur_buf = kmalloc((u64)width * height * 4);
    pgfx_clip(0, 0, 0, 0);
}

static void pgfx_fill(int x, int y, int w, int h, Color col) {
    int i, j;
    u32 a = col >> 24, c = col & 0xFFFFFF;
    if (!gfx_clip_rect(&x, &y, &w, &h)) return;
    gfx_mark_dirty(x, y, w, h);
    for (j = y; j < y + h; j++) {
        u32 *row = gfx_back + (u64)j * phys_w + x;
        if (a == 255) for (i = 0; i < w; i++) row[i] = c;
        else for (i = 0; i < w; i++) row[i] = gfx_blend(row[i], c, a);
    }
}

/* How much of pixel (px,py) lies inside the circle around (cx,cy) with radius r?
   Exact: distance from the pixel centre to the edge, in 1/256 pixel.
   Result 0..256 (256 = fully inside) -- smooth edges with 256 steps. */
static u32 isqrt64(u64 n) {
    u64 r = 0, b = 1ull << 62;
    while (b > n) b >>= 2;
    while (b) {
        if (n >= r + b) { n -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return (u32)r;
}

static int circle_coverage(int px, int py, int cx, int cy, int r) {
    i64 dx = (i64)px * 256 + 128 - (i64)cx * 256, dy = (i64)py * 256 + 128 - (i64)cy * 256;
    i64 d = (i64)r * 256 - isqrt64((u64)(dx * dx + dy * dy)) + 128;
    return d <= 0 ? 0 : d >= 256 ? 256 : (int)d;
}

static void gfx_plot(int x, int y, u32 c, u32 a) {
    if (x < gfx_clip_x0 || y < gfx_clip_y0 || x >= gfx_clip_x1 || y >= gfx_clip_y1 || a == 0) return;
    u32 *p = gfx_back + (u64)y * phys_w + x;
    *p = gfx_blend(*p, c, a);
}

/* Rounded rectangle with smooth corners */
static void pgfx_round_rect(int x, int y, int w, int h, int r, Color col) {
    int j, i;
    u32 a = col >> 24, c = col & 0xFFFFFF;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { pgfx_fill(x, y, w, h, col); return; }
    pgfx_fill(x, y + r, w, h - 2 * r, col);
    for (j = 0; j < r; j++) {
        int ty = y + j, by = y + h - 1 - j;
        pgfx_fill(x + r, ty, w - 2 * r, 1, col);
        pgfx_fill(x + r, by, w - 2 * r, 1, col);
        for (i = 0; i < r; i++) {
            int d = circle_coverage(i, j, r, r, r);
            u32 aa = a * d / 256;
            gfx_plot(x + i, ty, c, aa);
            gfx_plot(x + w - 1 - i, ty, c, aa);
            gfx_plot(x + i, by, c, aa);
            gfx_plot(x + w - 1 - i, by, c, aa);
        }
    }
    gfx_mark_dirty(x, y, w, h);
}

/* Thin outline (1 pixel) with round corners */
static void pgfx_round_outline(int x, int y, int w, int h, int r, Color col) {
    int j, i;
    u32 a = col >> 24, c = col & 0xFFFFFF;
    pgfx_fill(x + r, y, w - 2 * r, 1, col);
    pgfx_fill(x + r, y + h - 1, w - 2 * r, 1, col);
    pgfx_fill(x, y + r, 1, h - 2 * r, col);
    pgfx_fill(x + w - 1, y + r, 1, h - 2 * r, col);
    for (j = 0; j < r; j++)
        for (i = 0; i < r; i++) {
            int d = circle_coverage(i, j, r, r, r) - circle_coverage(i, j, r, r, r - 1);
            u32 aa = a * (d < 0 ? 0 : d) / 256;
            gfx_plot(x + i, y + j, c, aa);
            gfx_plot(x + w - 1 - i, y + j, c, aa);
            gfx_plot(x + i, y + h - 1 - j, c, aa);
            gfx_plot(x + w - 1 - i, y + h - 1 - j, c, aa);
        }
}

/* A grey picture (0..255 = how much) in one colour, e.g. the dead hummingbird */
static void pgfx_mask(int x, int y, int w, int h, const u8 *a, Color c) {
    int i, j;
    for (j = 0; j < h; j++) {
        int py = y + j;
        if (py < gfx_clip_y0 || py >= gfx_clip_y1) continue;
        for (i = 0; i < w; i++) {
            int px = x + i;
            u32 al = a[j * w + i];
            if (!al || px < gfx_clip_x0 || px >= gfx_clip_x1) continue;
            gfx_back[(u64)py * phys_w + px] = gfx_blend(gfx_back[(u64)py * phys_w + px], c, al);
        }
    }
    gfx_mark_dirty(x, y, w, h);
}

/* --- Text -------------------------------------------------------------- */
static int utf8_next(const char **s) {
    const u8 *p = (const u8 *)*s;
    int c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) { c = ((c & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && p[0] && p[1]) { c = ((c & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p[0]) { c = ((c & 31) << 6) | (p[0] & 63); p += 1; }
    *s = (const char *)p;
    return c;
}

static int glyph_index(int c) {
    int i;
    if (c >= 32 && c < 127) return c - 32;
    for (i = 95; i < CHAR_COUNT; i++)
        if ((int)char_list[i] == c) return i;
    return '?' - 32;
}

static int p_text_width(const char *t, int font) {
    int w = 0;
    while (*t) w += fonts[font].g[glyph_index(utf8_next(&t))].adv;
    return w;
}

static int pgfx_text(int x, int y, const char *t, int font, Color col) {
    const Font *fn = &fonts[font];
    int start = x, baseline = y + fn->ascent;
    u32 a = col >> 24, c = col & 0xFFFFFF;
    while (*t) {
        const Glyph *g = &fn->g[glyph_index(utf8_next(&t))];
        int gx = x + g->x0, gy = baseline + g->y0, i, j;
        for (j = 0; j < g->h; j++) {
            int py = gy + j;
            if (py < gfx_clip_y0 || py >= gfx_clip_y1) continue;
            const u8 *q = fn->a + g->pos + j * g->w;
            u32 *row = gfx_back + (u64)py * phys_w;
            for (i = 0; i < g->w; i++) {
                int px = gx + i;
                if (q[i] && px >= gfx_clip_x0 && px < gfx_clip_x1) row[px] = gfx_blend(row[px], c, q[i] * a / 255);
            }
        }
        x += g->adv;
    }
    gfx_mark_dirty(start, y, x - start + 4, fn->height + 2);
    return x - start;
}

/* --- Putting it on the screen ------------------------------------------ */
static void present_line(int y, int x0, int x1) {
    u32 *q = gfx_back + (u64)y * phys_w;
    volatile u32 *d = gfx_fb + (u64)y * gfx_fb_pitch;
    int x;
    if (gfx_fb_bgr) {
        for (x = x0; x < x1; x++) d[x] = q[x];
    } else {
        for (x = x0; x < x1; x++) {
            u32 p = q[x];
            d[x] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
        }
    }
}

static void present_area(int x0, int y0, int x1, int y1) {
    int y;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > phys_w) x1 = phys_w;
    if (y1 > phys_h) y1 = phys_h;
    for (y = y0; y < y1; y++) present_line(y, x0, x1);
}

void gfx_present(void) {
    if (gfx_dirty_x1 <= gfx_dirty_x0) return;
    present_area(gfx_dirty_x0, gfx_dirty_y0, gfx_dirty_x1, gfx_dirty_y1);
    gfx_dirty_x0 = gfx_dirty_x1 = 0;
}

void gfx_invalidate_all(void) { gfx_mark_dirty(0, 0, phys_w, phys_h); }

/* --- Pixel look (crash screen, emergency console) ------------------------
   Between begin and end everything is drawn on a small screen (about 850-960
   pixels wide, plain 1x fonts) in the top left corner; end blows it up with
   big square pixels until it covers the whole screen. */
static int pix_k, pix_scale, pix_sw, pix_sh;
void gfx_pixel_begin(void) {
    int k = (phys_w + 300) / 860;              /* 2560 wide: 3 x 3 pixels per dot, 1920: 2 x 2 */
    if (k < 1) k = 1;
    pix_k = k; pix_scale = gfx_scale; pix_sw = screen_w; pix_sh = screen_h;
    gfx_scale = 1;
    screen_w = phys_w / k;
    screen_h = phys_h / k;
}
void gfx_pixel_end(void) {
    int k = pix_k, x, y;
    if (k > 1)                                  /* backwards, so nothing is overwritten before it is read */
        for (y = phys_h - 1; y >= 0; y--) {
            int sy = y / k < screen_h ? y / k : screen_h - 1;            /* the last few rows/columns: */
            u32 *d = gfx_back + (u64)y * phys_w, *s = gfx_back + (u64)sy * phys_w;   /* (2560 / 3 is not even) */
            for (x = phys_w - 1; x >= 0; x--) d[x] = s[x / k < screen_w ? x / k : screen_w - 1];
        }
    gfx_scale = pix_scale; screen_w = pix_sw; screen_h = pix_sh;
    pgfx_clip(0, 0, 0, 0);
}

/* --- The public functions: everything in points --------------------------
   Everyone outside this file thinks in points (screen_w x screen_h). Here
   they become real pixels: times gfx_scale. Text uses the double-size font,
   so it is really sharp, not just enlarged. */
#define S gfx_scale
static int hires(int font) { return S == 2 ? font + FONT_HIRES : font; }

void gfx_clip(int x, int y, int w, int h) { pgfx_clip(x * S, y * S, w * S, h * S); }
void gfx_fill(int x, int y, int w, int h, Color c) { pgfx_fill(x * S, y * S, w * S, h * S, c); }
void gfx_round_rect(int x, int y, int w, int h, int r, Color c) { pgfx_round_rect(x * S, y * S, w * S, h * S, r * S, c); }
void gfx_round_outline(int x, int y, int w, int h, int r, Color c) {
    pgfx_round_outline(x * S, y * S, w * S, h * S, r * S, c);
    if (S == 2) pgfx_round_outline(x * S + 1, y * S + 1, w * S - 2, h * S - 2, r * S - 1, c);   /* keep it 1 point thick */
}
int gfx_text(int x, int y, const char *t, int font, Color c) { return (pgfx_text(x * S, y * S, t, hires(font), c) + S - 1) / S; }
int text_width(const char *t, int font) { return (p_text_width(t, hires(font)) + S - 1) / S; }
int font_height(int font) { return fonts[hires(font)].height / S; }
/* a1 is the picture for normal screens (w1 x h1 points), a2 the one twice as fine */
void gfx_mask(int x, int y, int w1, int h1, const u8 *a1, int w2, int h2, const u8 *a2, Color c) {
    if (S == 2 && a2) pgfx_mask(x * 2, y * 2, w2, h2, a2, c);
    else pgfx_mask(x * S, y * S, w1, h1, a1, c);
}
#undef S

/* Movies without the PS1 screen memory (native renderer), included by mdec.c. The game feeds the decoder one whole movie frame per
   command (depth 24 bit) and copies the result to the screen memory in strips of one block (16 pixels = 24 words). Here the
   frame is worked out once more from the same coefficients, into a picture of its own: no rounding to 9 bits between
   the steps, and the colour, stored at half size, is blended between its samples (the PS1 repeats each one over 2 x 2
   pixels). The strips then only say which buffer the picture is for; they are not stored (gpu.c). host_common.c shows it.
   RUGRATS_NATIVEMOVIE=0 = off, RUGRATS_MDECLOG=1 = log */
#include <math.h>
#include "game.h"
#define MV_MB 1200   /* blocks: 640 x 480 */
static float mv_y[MV_MB][256], mv_cb[MV_MB][64], mv_cr[MV_MB][64];
static int mv_nmb, mv_fresh, mv_cols, mv_rows, mv_col, mv_slot;
static struct { int x, y, w, h, ok; uint8_t *px; size_t cap; } mv_pic[4];   /* x: in words */

static int mv_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVEMOVIE"); on = e ? atoi(e) != 0 : 1; }
    return on && opt.native_rooms;
}
/* coefficients (natural order, 11 bit) -> samples around 0. The tables the game loads are the usual cosines; here exact ones */
static void mv_idct(const int32_t c[64], float *o, int stride) {
    static float k[8][8];
    if (k[0][0] == 0) for (int x = 0; x < 8; x++) for (int u = 0; u < 8; u++) k[x][u] = (float)((u ? 0.5 : sqrt(0.125)) * cos((2 * x + 1) * u * 3.14159265358979323846 / 16));
    float t[64];
    for (int v = 0; v < 8; v++) for (int x = 0; x < 8; x++) {
        float s = 0;
        for (int u = 0; u < 8; u++) s += k[x][u] * (float)c[v * 8 + u];
        t[v * 8 + x] = s;
    }
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
        float s = 0;
        for (int v = 0; v < 8; v++) s += k[y][v] * t[v * 8 + x];
        o[y * stride + x] = s;
    }
}
static void mv_begin(void) { mv_nmb = 0; mv_fresh = 0; mv_cols = mv_col = 0; }
static void mv_block(int b, const int32_t c[64]) {   /* b: 0 Cr, 1 Cb, 2..5 Y */
    if (mv_nmb >= MV_MB) return;
    if (b < 2) mv_idct(c, b ? mv_cb[mv_nmb] : mv_cr[mv_nmb], 8);
    else mv_idct(c, mv_y[mv_nmb] + ((b - 2) & 1) * 8 + ((b - 2) >> 1) * 128, 16);
}
static uint8_t mv_byte(float v) { return v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f); }
static float mv_c(float (*p)[64], int x, int y) {   /* colour sample of the whole picture */
    const int w = mv_cols * 8, h = mv_rows * 8;
    x = x < 0 ? 0 : x >= w ? w - 1 : x; y = y < 0 ? 0 : y >= h ? h - 1 : y;
    return p[(x >> 3) * mv_rows + (y >> 3)][(y & 7) * 8 + (x & 7)];
}
static void mv_build(int s) {
    const int w = mv_cols * 16, h = mv_rows * 16;
    if (mv_pic[s].cap < (size_t)w * h * 3) {
        uint8_t *n = realloc(mv_pic[s].px, (size_t)w * h * 3);
        if (!n) { mv_pic[s].ok = 0; return; }
        mv_pic[s].px = n; mv_pic[s].cap = (size_t)w * h * 3;
    }
    mv_pic[s].w = w; mv_pic[s].h = h;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const float Y = mv_y[(x >> 4) * mv_rows + (y >> 4)][(y & 15) * 16 + (x & 15)] + 128;
        /* a colour sample sits between its four pixels: 3/4 of the nearest and 1/4 of the next, each way */
        const int cx = x >> 1, cy = y >> 1, nx = cx + (x & 1 ? 1 : -1), ny = cy + (y & 1 ? 1 : -1);
        const float cr = (mv_c(mv_cr, cx, cy) * 9 + (mv_c(mv_cr, nx, cy) + mv_c(mv_cr, cx, ny)) * 3 + mv_c(mv_cr, nx, ny)) / 16;
        const float cb = (mv_c(mv_cb, cx, cy) * 9 + (mv_c(mv_cb, nx, cy) + mv_c(mv_cb, cx, ny)) * 3 + mv_c(mv_cb, nx, ny)) / 16;
        uint8_t *o = mv_pic[s].px + ((size_t)y * w + x) * 3;
        o[0] = mv_byte(Y + 1.402f * cr); o[1] = mv_byte(Y - 0.3437f * cb - 0.7143f * cr); o[2] = mv_byte(Y + 1.772f * cb);
    }
}
/* the screen memory at x0..x1, y0..y1 gets something else: a picture there is no longer what it shows */
void movie_drop(int x0, int y0, int x1, int y1) {
    for (int i = 0; i < 4; i++) if (mv_pic[i].ok && mv_pic[i].x <= x1 && mv_pic[i].x + mv_pic[i].w * 3 / 2 > x0 && mv_pic[i].y <= y1 && mv_pic[i].y + mv_pic[i].h > y0) mv_pic[i].ok = 0;
}
/* gpu.c: an upload begins. 1 = a strip of the frame just decoded: nothing to store */
int movie_strip(int x, int y, int w, int h) {
    if (!mv_nmb || w != 24 || !mv_on()) return 0;
    if (mv_fresh) {
        const int rows = (h + 15) / 16;
        mv_fresh = 0;
        if (rows <= 0 || mv_nmb % rows || h & 15) { rt_logf("movie: %d blocks in strips of %d lines: left to the game\n", mv_nmb, h); mv_nmb = 0; return 0; }
        mv_rows = rows; mv_cols = mv_nmb / rows; mv_col = 0;
        movie_drop(x, y, x + mv_cols * 24 - 1, y + h - 1);
        for (mv_slot = 0; mv_slot < 3 && mv_pic[mv_slot].ok; mv_slot++) { }
        mv_pic[mv_slot].x = x; mv_pic[mv_slot].y = y; mv_pic[mv_slot].ok = 1;
        mv_build(mv_slot);
        if (logon > 0) rt_logf("movie: picture %d x %d for %d,%d\n", mv_cols * 16, mv_rows * 16, x, y);
    }
    if (!mv_pic[mv_slot].ok || x != mv_pic[mv_slot].x + mv_col * 24 || y != mv_pic[mv_slot].y || h != mv_rows * 16) return 0;
    if (++mv_col == mv_cols) mv_nmb = 0;
    return 1;
}
/* host_common.c: put the pictures that belong to this part of the screen memory over fb (w x h, shown from x, y) */
void movie_show(uint32_t *fb, int x, int y, int w, int h) {
    if (!mv_on()) return;
    for (int i = 0; i < 4; i++) {
        if (!mv_pic[i].ok) continue;
        const int ox = (mv_pic[i].x - x) * 2 / 3, oy = mv_pic[i].y - y;
        for (int yy = oy < 0 ? -oy : 0; yy < mv_pic[i].h && oy + yy < h; yy++)
            for (int xx = ox < 0 ? -ox : 0; xx < mv_pic[i].w && ox + xx < w; xx++) {
                const uint8_t *p = mv_pic[i].px + ((size_t)yy * mv_pic[i].w + xx) * 3;
                fb[(size_t)(oy + yy) * w + ox + xx] = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            }
    }
}

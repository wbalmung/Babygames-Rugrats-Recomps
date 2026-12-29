/* Included by gpu.c only, in place: uses its static state.
   Which part of the picture memory is on screen (native renderer): the game keeps that in a DISPENV (library structure: x, y, w, h, the
   place on the TV, interlace, 24 bit) and shows it with PutDispEnv (8009ca94), which makes the GPU commands 05 08 06 07 out of it.
   Here the structure is used itself. The library's copy of the last one is kept as it does: other code and save states read it, and
   the steps take the same time. RUGRATS_NATIVEDISP=0 = the commands, 2 = the commands, each compared with the structure */
#define DP_DEBUG GAME_AT(0x800BCC02u, 0x800C3EBAu)   /* the library's debug level */
#define DP_LAST (DP_DEBUG + 0x6A)    /* its copy of the last DISPENV */
#define DP_PAL GAME_AT(0x800BCBA0u, 0x800C32C8u)       /* video mode: 1 = 50 Hz */
#define DP_CMD GAME_AT(0x800E8250u, 0x800F4868u)     /* its last value of each display command */
typedef struct { int x, y, mode, h1, h2, v1, v2; } DispSet;
static DispSet dp_want; static int dp_cmp;
static int dp_mode(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVEDISP"); on = e ? atoi(e) : 1; }
    return on && gpu_pic_on() && mem_r8(DP_DEBUG) < 2 ? on : 0;
}
static int dp_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int dp_s16(uint32_t a) { return (int16_t)mem_r16(a); }
static DispSet dp_read(uint32_t p) {
    const int w = dp_s16(p + 4), h = dp_s16(p + 6), pal = (int)(mem_r32(DP_PAL) & 255);
    const int k = w < 281 ? 0 : w < 353 ? 1 : w < 401 ? 2 : w < 561 ? 3 : 4;
    static const uint8_t width[5] = { 0, 1, 0x40, 2, 3 };
    DispSet d;
    d.x = mem_r16(p) & 0x3FF; d.y = mem_r16(p + 2) & 0x3FF;
    d.mode = width[k] | (pal == 1 ? 8 : 0) | (mem_r8(p + 0x11) ? 0x10 : 0) | (mem_r8(p + 0x10) ? 0x20 : 0) |
             (mem_r8(DP_DEBUG + 1) ? 0x80 : 0) | (h > (pal ? 288 : 256) ? 0x24 : 0);
    const int dot = mem_r8(DP_DEBUG + 0xFA + (uint32_t)k), sw = dp_s16(p + 12), sh = dp_s16(p + 14);
    const uint32_t range = DP_DEBUG + 0xD2 + 4u * (uint32_t)(pal * 5 + k);
    const int left = mem_r16(range), wide = mem_r16(range + 2) - left;
    int x0 = left + dp_s16(p + 8) * dot, x1 = x0 + (sw ? wide * sw >> 8 : wide);
    int y0 = dp_s16(p + 10) + (pal ? 0x13 : 0x10), y1 = y0 + (sh ? sh : 240);
    x0 = pal ? dp_clamp(x0, 540, 3220) : dp_clamp(x0, 500, 3250);
    x1 = x1 < x0 + dot * 4 ? x0 + dot * 4 : x1 > (pal ? 3260 : 3290) ? (pal ? 3260 : 3290) : x1;
    y0 = pal ? dp_clamp(y0, 19, 303) : dp_clamp(y0, 16, 257);
    y1 = y1 < y0 + 2 ? y0 + 2 : y1 > (pal ? 305 : 258) ? (pal ? 305 : 258) : y1;
    d.h1 = x0 & 0xFFF; d.h2 = x1 & 0xFFF; d.v1 = y0 & 0x3FF; d.v2 = y1 & 0x3FF;
    return d;
}
static void disp_start(int nx, int ny) {
    if (nx != g.disp_x || ny != g.disp_y) {
        if (glass_n) gpu_glass_flush();
        gpu_flips++;
        if (subpx_byflip()) { subpx_gen++; subpx_noflip = 0; }
        static int fl = -1;
        if (fl < 0) fl = getenv("RUGRATS_FLIPLOG") != NULL;
        unsigned hooks_frame(void);
        if (fl) rt_logf("flip vbl %u to %d,%d cyc %u ra %08x\n", hooks_frame(), nx, ny, (unsigned)cpu.cycles, cpu.r[31]);
    }
    g.disp_x = nx; g.disp_y = ny;
}
/* RUGRATS_NATIVEDISP=2: a display command came (gpu_gp1) */
static void dp_compare(uint32_t v) {
    static unsigned c, bad;
    const DispSet *d = &dp_want;
    const uint32_t op = v >> 24, mine = op << 24 | (op == 5 ? (uint32_t)(d->x | d->y << 10) : op == 6 ? (uint32_t)(d->h1 | d->h2 << 12) :
                                                    op == 7 ? (uint32_t)(d->v1 | d->v2 << 10) : (uint32_t)d->mode);
    if (op < 5 || op > 8) return;
    if (v != mine && ++bad <= 20) rt_logf("display settings: %08x, from the structure %08x\n", v, mine);
    if (++c % 1000 == 0) rt_logf("display settings: %u compared, %u differ\n", c, bad);
}
int GAME_HOOK(8009ca94, 8009f030)(void) {   /* PutDispEnv(a0) */
    const uint32_t p = cpu.r[4];
    const int on = dp_mode();
    dp_cmp = 0;
    if (!on) return 0;
    if (on == 2) { dp_want = dp_read(p); dp_cmp = 1; return 0; }
    RT_ENTER();
    const DispSet d = dp_read(p);
    RT_ENTER();
    disp_start(d.x & 0x3FE, d.y & 0x1FF);
    mem_w8(DP_CMD + 5, (uint32_t)d.x & 255);
    int same = mem_r32(DP_LAST + 16) == mem_r32(p + 16);
    for (uint32_t i = 0; i < 8; i += 2) same &= mem_r16(DP_LAST + i) == mem_r16(p + i);
    if (!same) {
        RT_ENTER(); RT_ENTER();
        g.mode = d.mode;
        mem_w8(DP_CMD + 8, (uint32_t)d.mode);
        mem_w8(p + 0x12, 8);
    }
    same = mem_r8(p + 0x12) != 8;
    for (uint32_t i = 8; i < 16; i += 2) same &= mem_r16(DP_LAST + i) == mem_r16(p + i);
    if (!same) {
        RT_ENTER();
        mem_w8(p + 0x12, mem_r32(DP_PAL) & 255);
        RT_ENTER();
        g.h1 = d.h1; g.h2 = d.h2;
        mem_w8(DP_CMD + 6, (uint32_t)d.h1 & 255);
        RT_ENTER();
        g.v1 = d.v1; g.v2 = d.v2;
        mem_w8(DP_CMD + 7, (uint32_t)d.v1 & 255);
    }
    RT_ENTER();
    /* Studio Tour's 800b3964 is written in two parts: regions.py moves every 0x800..... for the European Reptar discs, and
       theirs have nothing at that place */
    for (uint32_t i = 0; i < 20; i++) { mem_w8(DP_LAST + i, mem_r8(p + i)); if (i < 19) RT_POLL(GAME_AT(0x800b10f8u, 0x80000000u + 0xb3964u)); }
    cpu.r[2] = p;
    return 1;
}
int GAME_HOOK(8009c1cc, 8009e768)(void) {   /* SetDispMask(a0): 0 = black screen */
    const uint32_t show = cpu.r[4];
    if (dp_mode() != 1) return 0;
    RT_ENTER();
    if (!show) {
        RT_ENTER();
        for (uint32_t i = 0; i < 20; i++) { mem_w8(DP_LAST + i, 0xFF); if (i < 19) RT_POLL(GAME_AT(0x8009eed8u, 0x800a1474u)); }
    }
    RT_ENTER();
    g.disp_off = !show;
    mem_w8(DP_CMD + 3, !show);
    cpu.r[2] = 3;
    return 1;
}

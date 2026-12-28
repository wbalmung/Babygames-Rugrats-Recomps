/* Included by gpu.c only, in place: uses its static state.
   How a layer is drawn (native renderer): the game keeps that in a DRAWENV per layer and picture (library structure: area x, y, w, h,
   offset, texture window, page, dither, clear + colour), and the library turns it into the PS1 commands E3 E4 E5 E1 E2 E6 (02) behind it,
   which the layer's list starts with. Here the structure itself is read. RUGRATS_NATIVEENV=0 = the commands, 2 = both, differences logged */
typedef struct { int x0, y0, x1, y1, ox, oy, twmx, twmy, twox, twoy; uint32_t page; int clear, w, h; uint32_t col; } LayerEnv;
static int le_clamp(int v, int max) { return v < 0 ? 0 : v > max ? max : v; }
static LayerEnv le_read(uint32_t p) {
    LayerEnv e;
    int s[10];
    for (int i = 0; i < 10; i++) s[i] = (int16_t)mem_r16(p + 2u * (uint32_t)i);
    e.x0 = le_clamp(s[0], 1023); e.y0 = le_clamp(s[1], 511);
    e.x1 = le_clamp(s[0] + s[2] - 1, 1023); e.y1 = le_clamp(s[1] + s[3] - 1, 511);
    e.ox = s[4]; e.oy = s[5];
    e.twox = (s[6] & 255) >> 3; e.twoy = (s[7] & 255) >> 3; e.twmx = (-s[8] & 255) >> 3; e.twmy = (-s[9] & 255) >> 3;
    e.page = (mem_r16(p + 0x14) & 0x9FFu) | (mem_r8(p + 0x16) ? 0x200u : 0) | (mem_r8(p + 0x17) ? 0x400u : 0);
    e.clear = mem_r8(p + 0x18) != 0;
    e.w = le_clamp(s[2], 1023); e.h = le_clamp(s[3], 511);
    e.col = mem_r8(p + 0x19) | (uint32_t)mem_r8(p + 0x1A) << 8 | (uint32_t)mem_r8(p + 0x1B) << 16;
    return e;
}
static void le_compare(const LayerEnv *e, uint32_t pkt, int n) {
    static unsigned c, bad;
    const uint32_t mine[9] = { 0xE3000000u | (uint32_t)(e->x0 | e->y0 << 10), 0xE4000000u | (uint32_t)(e->x1 | e->y1 << 10),
        0xE5000000u | ((uint32_t)e->ox & 0x7FF) | ((uint32_t)e->oy & 0x7FF) << 11, 0xE1000000u | e->page,
        0xE2000000u | (uint32_t)(e->twmx | e->twmy << 5 | e->twox << 10 | e->twoy << 15), 0xE6000000u,
        0x02000000u | e->col, (uint32_t)e->x0 | (uint32_t)e->y0 << 16, (uint32_t)e->w | (uint32_t)e->h << 16 };
    for (int i = 0; i < n; i++) {
        const uint32_t w = mem_r32(pkt + 4 + 4u * (uint32_t)i);
        if (w != mine[i] && ++bad <= 20) rt_logf("layer settings: %06x word %d is %08x, from the structure %08x\n", pkt & 0xFFFFFF, i, w, mine[i]);
    }
    if (++c % 3000 == 0) rt_logf("layer settings: %u compared, %u words differ\n", c, bad);
}
/* a layer starts: its settings packet at pkt, n words (hw.c). 1 = taken */
int gpu_layer_env(uint32_t pkt, int n) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVEENV"); on = e ? atoi(e) : 1; }
    if (!on || !gpu_pic_on() || g.xfer || g.fifo_n) return 0;
    const LayerEnv e = le_read(0x80000000u | (pkt - 0x1C));
    if (n != (e.clear ? 9 : 6) || (e.clear && ((e.x0 | e.w) & 63))) return 0;   /* (a clear not in steps of 64 is a polygon) */
    if (on == 2) le_compare(&e, 0x80000000u | pkt, n);
    if (glass_n) gpu_glass_flush();
    lens_n = 0; dup_gen++; hud_3d = 0;
    g.dx1 = e.x0; g.dy1 = e.y0; g.dx2 = e.x1; g.dy2 = e.y1;
    g.offx = sext11((uint32_t)e.ox); g.offy = sext11((uint32_t)e.oy);
    set_texpage(e.page);
    g.twmx = e.twmx; g.twmy = e.twmy; g.twox = e.twox; g.twoy = e.twoy;
    g.mask_set = g.mask_check = 0;
    if (e.clear) {
        const uint32_t f = 0x02000000u;   /* for the bars beside a 4:3 picture: a clear */
        gpu_src_addr = pkt + 4;
        sq_set(&f, 0);
        fill_area(e.col, e.x0, e.y0, e.w, e.h);
        sq_set(&f, 1);
        sq_on = 0;
    }
    return 1;
}

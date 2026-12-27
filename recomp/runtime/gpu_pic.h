/* Included by gpu.c only, in place: uses its static state. */
/* 2D (native renderer): text letters, HUD / menu pictures, wallpaper, fades, lines, dots. The packet stays in the game's list as an
   empty one that names a slot; the slot holds the piece, drawn when its turn comes in the list, in the drawing area, offset and drawing
   mode set by then. RUGRATS_NATIVE2D=0 = off, RUGRATS_NATIVE2DLOG=1 = how many were made and drawn, and the packets left alone. */
#define PIC_WORD 0xDC0000u
#define PIC_SLOTS 8192
enum { PIC_RECT, PIC_POLY, PIC_LINE };
typedef struct { uint32_t addr, f[9]; int kind, n, x[4], y[4], w, h, cx, cy, tp; uint8_t u[4], v[4], c[4][3], tex, raw, semi, gour, flat; } Pic;
static Pic pic_q[PIC_SLOTS];
static unsigned pic_wr, pic_made, pic_drawn;
static int pic_lg;
int gpu_pic_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVE2D"); on = e ? atoi(e) != 0 : 1; pic_lg = getenv("RUGRATS_NATIVE2DLOG") != NULL; }
    return on && opt.native_rooms && hw_s && hw_room_on();
}
/* a linked packet made a native piece in place. A drawing mode word (E1) before it stays. Polygons only when none of their corners is
   a point the GTE projected. 0 = left alone */
int gpu_pic_put(uint32_t pkt) {
    if (!gpu_pic_on()) return 0;
    uint32_t n = mem_r32(pkt) >> 24, a = pkt + 4;
    if (n > 1 && mem_r32(a) >> 24 == 0xE1) { a += 4; n--; }
    if (n > 1 && mem_r32(a) >> 24 == 0x05) { a += 4; n--; }   /* the fade: two packets made one, the header of the second is still there (no command) */
    const uint32_t c = mem_r32(a), op = c >> 24;
    if (n && (c & 0xFFFF0000u) == PIC_WORD && (c & 0xFFFFu) < PIC_SLOTS && pic_q[c & 0xFFFFu].addr == (a & 0x7FFFFC)) {   /* linked again, not built anew */
        const Pic q = pic_q[c & 0xFFFFu];
        pic_q[pic_wr % PIC_SLOTS] = q;
        mem_w32(a, PIC_WORD | pic_wr++ % PIC_SLOTS);
        return 1;
    }
    if (n < 2 || n > 12 || op < 0x20 || op > 0x7F) return 0;
    Pic q = { 0 };
    uint32_t f[12];
    for (uint32_t i = 0; i < n; i++) f[i] = mem_r32(a + 4 * i);
    memcpy(q.f, f, (n < 9 ? n : 9) * 4);   /* hud_like and sq_veil tell a piece by its words */
    q.addr = a & 0x7FFFFC; q.semi = (op & 2) != 0;
    if (op >= 0x60) {
        q.kind = PIC_RECT; q.tex = (op & 4) != 0; q.raw = q.tex && op & 1;
        const int sz = op >> 3 & 3;
        if (n != 2u + q.tex + !sz) return 0;
        q.x[0] = sext11(f[1]); q.y[0] = sext11(f[1] >> 16);
        if (q.tex) { q.u[0] = f[2] & 255; q.v[0] = f[2] >> 8 & 255; q.cx = (int)(f[2] >> 16 & 63) * 16; q.cy = (int)(f[2] >> 22 & 511); }
        q.w = sz == 0 ? (int)(f[n - 1] & 0x3FF) : sz == 1 ? 1 : 8 * (sz - 1); q.h = sz == 0 ? (int)(f[n - 1] >> 16 & 0x1FF) : q.w;
        for (int j = 0; j < 3; j++) q.c[0][j] = q.raw ? 128 : c >> (8 * j) & 255;
    } else {
        q.kind = op < 0x40 ? PIC_POLY : PIC_LINE;
        if (q.kind == PIC_LINE && op & 8) return 0;   /* chains of lines: not used by the game */
        q.n = q.kind == PIC_LINE ? 2 : op & 8 ? 4 : 3; q.tex = q.kind == PIC_POLY && op & 4; q.gour = (op & 16) != 0; q.raw = q.tex && op & 1;
        if (n != 1u + (uint32_t)q.n * (1u + q.tex) + (q.gour ? (uint32_t)q.n - 1 : 0)) return 0;
        uint32_t i = 0, col = c, known = 0;
        for (int k = 0; k < q.n; k++) {
            if (!k) i = 1;
            else if (q.gour) col = f[i++];
            for (int j = 0; j < 3; j++) q.c[k][j] = q.raw && !q.gour ? 128 : col >> (8 * j) & 255;
            if (q.kind == PIC_POLY) {
                int fx, fy;
                if (subpx_tag_get(a + 4 * i, f[i], &fx, &fy) >= 0) return 0;
                known += subpx_find(f[i]) >= 0;
            }
            q.x[k] = sext11(f[i]); q.y[k] = sext11(f[i] >> 16); i++;
            if (q.tex) {
                q.u[k] = f[i] & 255; q.v[k] = f[i] >> 8 & 255;
                if (k == 0) { q.cx = (int)(f[i] >> 16 & 63) * 16; q.cy = (int)(f[i] >> 22 & 511); }
                if (k == 1) q.tp = (int)(f[i] >> 16);
                i++;
            }
        }
        q.flat = q.n == 4 && q.x[0] == q.x[2] && q.x[1] == q.x[3] && q.y[0] == q.y[1] && q.y[2] == q.y[3];
        if (known && !(q.flat && q.tex)) return 0;   /* an untagged copy of a projected point: a piece of the world */
    }
    pic_q[pic_wr % PIC_SLOTS] = q;
    mem_w32(a, PIC_WORD | pic_wr++ % PIC_SLOTS);
    for (uint32_t i = 1; i < n; i++) mem_w32(a + 4 * i, 0);
    pic_made++;
    return 1;
}
/* every packet of a chain (a1 first, a2 last; the text of a screen, the wallpaper) */
void gpu_pic_chain(uint32_t p, uint32_t last) {
    if (!gpu_pic_on()) return;
    for (int n = 0; n < 4096; n++) {
        gpu_pic_put(p);
        const uint32_t next = mem_r32(p) & 0xFFFFFF;
        if (((p ^ last) & 0x7FFFFF) == 0 || next == 0 || next == 0xFFFFFF) break;
        p = 0x80000000u | next;
    }
}
static void pic_mark(uint32_t w) {
    const unsigned i = w & 0xFFFFu;
    if (!hw_s || i >= PIC_SLOTS || pic_q[i].addr != gpu_src_addr) return;
    const Pic *q = &pic_q[i];
    pic_drawn++;
    if (pic_lg && pic_drawn % 5000 == 0) rt_logf("native 2D: %u made, %u drawn\n", pic_made, pic_drawn);
    if (gpu_cmdlog) rt_logf("gp0: native 2D %d,%d code %02x, packet %06x\n", q->x[0], q->y[0], q->f[0] >> 24, gpu_src_addr);
    if (glass_n) gpu_glass_flush();   /* see-through polygons further back: under it */
    sq_set(q->f, 0);
    if (q->kind == PIC_RECT) {
        rect(q->x[0] + g.offx, q->y[0] + g.offy, q->w, q->h, q->c[0][0], q->c[0][1], q->c[0][2], q->tex, q->semi, q->raw, q->u[0], q->v[0], q->cx, q->cy);
        sq_on = 0;
        return;
    }
    if (q->tex) {   /* it leaves its texture page set, as any polygon */
        g.tpx = (q->tp & 15) * 64; g.tpy = (q->tp >> 4 & 1) * 256; g.semi = q->tp >> 5 & 3; g.tdepth = (q->tp >> 7 & 3) > 2 ? 2 : q->tp >> 7 & 3;
    }
    static const int vi[4] = { 1, 3, 5, 7 };
    const int hud = q->tex && q->flat && !q->gour && !q->semi && opt.depthfix && gpu_world_frame && hud_3d >= 64 && hud_like(q->f, vi, 4, 1);
    Vtx v[4];
    memset(v, 0, sizeof v);
    poly_seq++;
    for (int k = 0; k < q->n; k++) {
        v[k].x = q->x[k] + g.offx; v[k].y = q->y[k] + g.offy;
        v[k].r = q->c[k][0]; v[k].g = q->c[k][1]; v[k].b = q->c[k][2];
        v[k].u = q->u[k]; v[k].v = q->v[k];
        v[k].dm = hud ? DM_HUD : DM_NONE; v[k].seq = poly_seq;
    }
    if (q->kind == PIC_LINE) line(v[0], v[1], q->gour, q->semi);
    else for (int t = 0; t < q->n - 2; t++) tri(v[t], v[t + 1], v[t + 2], q->tex, q->gour, q->semi, q->raw, q->cx, q->cy, g.tpx, g.tpy, g.tdepth);
    sq_on = 0;
}

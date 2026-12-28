/* Included by gpu.c only, in place: uses its static state.
   A flat, textured or shaded polygon, line or dot as the game asks for it, before it is a piece of the picture: from its drawing library
   (shapelib.h) or read out of a packet it built */
typedef struct {
    int nv;                  /* 1 = a dot, 2 = a line, 3, 4 */
    uint8_t tex, gour, raw, semi;
    uint32_t xy[4], at[4];   /* places on the screen, and where they were read (their camera-space points: subpx_tag_get); ~0 = nowhere */
    uint32_t col[4], uv[4];  /* uv: also the palette (0) and the page (1) in their upper halves */
} Shape;
static int shape_words(const Shape *s) { return s->nv == 1 ? 2 : 1 + s->nv * (1 + s->tex) + (s->gour ? s->nv - 1 : 0); }
/* a polygon packet, its first command word at a, n words; 0 = it is none */
static int shape_packet(Shape *s, uint32_t a, uint32_t n) {
    const uint32_t c = mem_r32(a), op = c >> 24;
    if (op < 0x20 || op > 0x5F || (op >= 0x40 && op & 8)) return 0;   /* chains of lines: not used by the game */
    s->nv = op >= 0x40 ? 2 : op & 8 ? 4 : 3; s->tex = op < 0x40 && op & 4; s->gour = (op & 16) != 0; s->raw = s->tex && op & 1; s->semi = (op & 2) != 0;
    if ((int)n != shape_words(s)) return 0;
    uint32_t col = c;
    a += 4;
    for (int k = 0; k < s->nv; k++) {
        if (k && s->gour) { col = mem_r32(a); a += 4; }
        s->col[k] = col & 0xFFFFFF; s->at[k] = a; s->xy[k] = mem_r32(a); a += 4;
        s->uv[k] = 0;
        if (s->tex) { s->uv[k] = mem_r32(a); a += 4; }
    }
    return 1;
}
/* a polygon of the world: p = its corners in camera space, NULL = those that go with its places. The slot's word, 0 = not known */
static uint32_t loose_make(const Shape *s, const double (*p)[3], float nearer, uint32_t addr) {
    const int nv = s->nv, tex = s->tex, raw = s->raw;
    HwRoomVert c[4] = { 0 };
    for (int k = 0; k < nv; k++) {
        const uint32_t col = s->col[k];
        double P[3];
        if (p) memcpy(P, p[k], sizeof P);
        else {
            int fx, fy;
            if (subpx_tag_get(s->at[k], s->xy[k], &fx, &fy) < 0 || !tp_out.ok || tag_mid) return 0;
            for (int j = 0; j < 3; j++) P[j] = tp_out.p[j];
        }
        if (nearer < 0 && P[2] < 65) return 0;   /* in front of the near plane, which the console has not */
        c[k].x = (float)P[0]; c[k].y = (float)P[1]; c[k].z = (float)P[2];
        c[k].r = raw ? 128 : (float)(col & 255); c[k].g = raw ? 128 : (float)(col >> 8 & 255); c[k].b = raw ? 128 : (float)(col >> 16 & 255);
        if (tex) { c[k].u = (float)(s->uv[k] & 255); c[k].v = (float)(s->uv[k] >> 8 & 255); }
    }
    const unsigned k = loose_wr++ % LOOSE_SLOTS;
    const uint32_t tp = s->uv[1] >> 16, dp = (tp >> 7 & 3) > 2 ? 2 : tp >> 7 & 3;
    uint32_t lo[2] = { 255, 255 }, hi[2] = { 0, 0 };
    for (int j = 0; j < nv; j++) for (int i = 0; i < 2; i++) { const uint32_t t = s->uv[j] >> (8 * i) & 255; if (t < lo[i]) lo[i] = t; if (t > hi[i]) hi[i] = t; }
    loose_q[k].addr = addr; loose_q[k].tp = tp; loose_q[k].tex = (uint8_t)tex; loose_q[k].semi = s->semi; loose_q[k].nearer = nearer;
    loose_q[k].cx = (int)(s->uv[0] >> 16 & 63) * 16; loose_q[k].cy = (int)(s->uv[0] >> 22 & 511); loose_q[k].n = nv == 4 ? 6 : 3;
    for (int j = 0; j < nv; j++) {
        c[j].a[0] = tex ? (uint32_t)loose_q[k].cx | (uint32_t)loose_q[k].cy << 16 : 0;
        c[j].a[1] = tex ? (tp & 31) : 0;
        c[j].a[2] = (tex ? dp | HWF_TEX : 0) | (s->semi ? HWF_SEMI : 0);
        c[j].a[3] = tex ? lo[0] | lo[1] << 8 | hi[0] << 16 | hi[1] << 24 : 0;
    }
    static const uint8_t ord[6] = { 0, 1, 2, 1, 3, 2 };
    for (int j = 0; j < loose_q[k].n; j++) loose_q[k].v[j] = c[ord[j]];
    double ox, oy, h, w;
    gte_proj_params(&ox, &oy, &h, &w);
    const float m[12] = { (float)(h * w), 0, (float)ox, 0, 0, (float)h, (float)oy, 0, 0, 0, 1, 0 };
    memcpy(loose_q[k].m, m, sizeof m);
    return LOOSE_WORD | k;
}
int gpu_loose_poly(uint32_t pkt, const double (*p)[3], float nearer) {
    Shape s;
    const uint32_t n = mem_r32(pkt) >> 24;
    if (!hw_s || !shape_packet(&s, pkt + 4, n) || s.nv < 3) return 0;
    const uint32_t w = loose_make(&s, p, nearer, (pkt + 4) & 0x7FFFFC);
    if (!w) return 0;
    mem_w32(pkt + 4, w);
    for (uint32_t i = 2; i <= n; i++) mem_w32(pkt + 4 * i, 0);
    return 1;
}

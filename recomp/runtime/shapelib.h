/* Included by gpu.c only, in place: uses its static state.
   The game's drawing library (native renderer): 80022xxx, one routine each for a dot, line, triangle or quad, plain, textured, shaded, or
   both, grey or coloured. a0 what it is (0x1000000 texture as it is, 0x2000000 see-through and 0x600000 how, 0x7000 which corner's depth
   counts, 0x8000 a bit nearer), a1 the numbers of its corners, a2 the points (8 bytes: place, depth), then the numbers of its colours, the
   colours, the texture. The game makes a PS1 packet of it; here it goes straight into the draw list. One we cannot take (a corner that is
   a world point we lost, a list that is off) is left to the game. Also the fade. RUGRATS_NATIVESHAPE=0 = off, RUGRATS_NATIVESHAPELOG=1 */
extern int gte_dcls;
static unsigned sh_made, sh_left;
static int sh_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVESHAPE"); on = e ? atoi(e) != 0 : 1; }
    return on && dl_on();
}
static int sh_loose_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVELOOSE"); on = e ? atoi(e) != 0 : 1; }
    return on && opt.depthfix;
}
/* the shadow under a character (gte_project_shadow): p = its corners in camera space, just under the feet that stand on it */
int gpu_shadow(int key, const double p[4][3], uint32_t col, const uint32_t uv[4]) {
    if (!sh_on() || !sh_loose_on() || dl_n >= DL_POOL) return 0;
    Shape s = { 0 };
    s.nv = 4; s.tex = s.semi = 1;
    for (int k = 0; k < 4; k++) { s.at[k] = ~0u; s.col[k] = col; s.uv[k] = uv[k]; }
    const uint32_t tk = dl_token(), w = loose_make(&s, p, 0.5f, tk);
    return w && dl_put(key < 0 ? 0 : key >= DL_KEYS ? DL_KEYS - 1 : key, w, tk, 9);
}
static int sh_lib(int nv, int tex, int gour, int coloured) {
    if (!sh_on() || (gte_dcls != DCLS_NONE && gte_dcls != DCLS_OBJ) || dl_n + 2 > DL_POOL) return 0;
    const uint32_t *r = cpu.r, how = r[4], ix = r[5], pts = r[6], sp = r[29], tx = coloured ? tex ? mem_r32(sp + 0x14) : 0 : r[7];
    const uint32_t pal = coloured ? mem_r32(sp + 0x10) : 0;
    /* only two of them hand on which world point a corner is; of the others such a corner is known by its place, and they are the game's */
    const int points = nv == 4 && coloured && tex != gour;
    Shape s = { 0 };
    s.nv = nv; s.tex = (uint8_t)tex; s.gour = (uint8_t)gour; s.semi = (how & 0x2000000) != 0; s.raw = tex && how & 0x1000000;
    int z = 0;
    const int by = nv == 1 ? 0 : how >> 12 & 7;
    unsigned cyc = 12;
    for (int k = 0; k < nv; k++) {
        const uint32_t at = pts + 8u * mem_r8(ix + (uint32_t)k);
        const int d = mem_r16(at + 4);
        s.xy[k] = mem_r32(at); s.at[k] = points ? at : ~0u;
        s.col[k] = coloured ? mem_r32(pal + 4u * mem_r8(r[7] + (uint32_t)(gour ? k : 0))) & 0xFFFFFF : 0x808080;
        if (!k) z = d;
        else if (by == 2) z += d;
        else if (by == 3 ? d < z : by == 4 ? d > z : by == 1) z = d;
    }
    if (nv > 1) {
        if (by == 2) z /= nv;
        if (how & 0x8000 && z >= 64) z -= 64;
        cyc += 4 + 8u * (unsigned)(by == 2 ? nv - 1 : by == 3 || by == 4 ? nv - 2 : 0);
    }
    if (tex) {
        const uint32_t t = mem_r32(tx + 8);
        s.uv[0] = mem_r32(tx); s.uv[1] = mem_r32(tx + 4) | (how & 0x600000); s.uv[2] = t & 0xFFFF; s.uv[3] = t >> 16;
    }
    const int key = z >> 3;
    if (key >= DL_KEYS) return 0;
    const uint32_t tk = dl_token();
    uint32_t w = nv >= 3 && sh_loose_on() ? loose_make(&s, NULL, gte_dcls == DCLS_OBJ ? 0.0f : -1.0f, tk) : 0;
    if (!w && gte_dcls == DCLS_NONE) w = pic_make(&s, tk);   /* (the sky, the golf arrow: of the world, drawn in list order) */
    static int lg = -1;
    if (lg < 0) lg = getenv("RUGRATS_NATIVESHAPELOG") != NULL;
    if (w) sh_made++; else sh_left++;
    if (lg && (sh_made + sh_left) % 1000 == 0) rt_logf("shapes: %u straight into the list, %u left to the game\n", sh_made, sh_left);
    if (lg && !w && sh_left <= 20) rt_logf("shapes: left to the game: %d corners, texture %d, shaded %d, class %d, ra %08x\n", nv, tex, gour, gte_dcls, r[31]);
    if (!w) return 0;
    dl_put(key, w, tk, shape_words(&s));
    if (s.semi && !tex) { dl_mode(key, 0xE1000200u | (how >> 16 & 0x60)); cyc += 12; }   /* how it is see-through, drawn before it */
    cpu.cycles += cyc;
    return 1;
}
int rt_hook_8002242c(void) { return sh_lib(1, 0, 0, 0); }
int rt_hook_800224c8(void) { return sh_lib(1, 0, 0, 1); }
int rt_hook_80022598(void) { return sh_lib(2, 0, 0, 0); }
int rt_hook_80022664(void) { return sh_lib(2, 0, 0, 1); }
int rt_hook_80022764(void) { return sh_lib(2, 0, 1, 1); }
int rt_hook_80022880(void) { return sh_lib(3, 0, 0, 0); }
int rt_hook_80022964(void) { return sh_lib(3, 0, 0, 1); }
int rt_hook_80022a7c(void) { return sh_lib(3, 0, 1, 1); }
int rt_hook_80022bc4(void) { return sh_lib(3, 1, 0, 0); }
int rt_hook_80022cbc(void) { return sh_lib(3, 1, 0, 1); }
int rt_hook_80022de8(void) { return sh_lib(3, 1, 1, 1); }
int rt_hook_80022f44(void) { return sh_lib(4, 0, 0, 0); }
int rt_hook_8002303c(void) { return sh_lib(4, 0, 0, 1); }
int rt_hook_80023168(void) { return sh_lib(4, 0, 1, 1); }
int rt_hook_800232dc(void) { return sh_lib(4, 1, 0, 0); }
int rt_hook_800233f4(void) { return sh_lib(4, 1, 0, 1); }
int rt_hook_80023540(void) { return sh_lib(4, 1, 1, 1); }
/* the fade (8001cf2c): a see-through grey a1 over the whole picture, in front of the list a0 points at */
int gpu_fade(uint32_t list, uint32_t grey) {
    if (!sh_on()) return 0;
    Shape s = { 0 };
    static const int16_t x[4] = { -256, 256, -256, 256 }, y[4] = { -120, -120, 120, 120 };
    s.nv = 4; s.semi = 1;
    for (int k = 0; k < 4; k++) { s.xy[k] = (uint16_t)x[k] | (uint32_t)(uint16_t)y[k] << 16; s.at[k] = ~0u; s.col[k] = (grey & 255) * 0x10101u; }
    const uint32_t tk = dl_token(), w = pic_make(&s, tk);
    if (!w) return 0;
    const DlItem it = { tk & 0x7FFFFCu, w, 0xE1000640u, 0, 0, 7, 1 };
    unsigned n = 0;
    dl_emit(dl_out, DL_OUT - 1, &n, 1, &it);
    mem_w32(list, dl_node(mem_r32(list), n));
    cpu.cycles += 8;
    return 1;
}
/* Text: 8002e67c draws one text object (a0: +0 font, +2 gap, +4 colour, +8 place, 0x14 the letters) and 8002ecd0 puts all of them since
   the last time into the table at a0. The letters wait here instead of as a chain of packets; how many is still counted for the game */
#define TEXT_WAIT 8192
#define TEXT_COUNT (cpu.r[28] + 0xC20)
#define TEXT_CHAIN (cpu.r[28] + 0xF0)   /* the game's own chain: first, last */
#define TEXT_PAGE 0xE100021Fu
static DlItem text_q[TEXT_WAIT]; static int text_n;
static void text_drop(void) { text_n = 0; }   /* a state was loaded */
int32_t rt_step_8002e73c(int32_t), rt_step_8002e750(int32_t), rt_step_8002e818(int32_t);
int gpu_text(void) {
    const uint32_t *r = cpu.r, t = r[4], str = mem_r32(t + 0x14);
    const int font = (int16_t)mem_r16(t), gap = mem_r16(t + 2);
    if (!sh_on() || mem_r8(r[28] + 0xF8) || !str || (int16_t)mem_r16(t + 0x18) == 1 || font < 0 || font > 2) return 0;
    if (!mem_r32(TEXT_COUNT)) text_n = 0;
    uint32_t len = 0;
    while (len < TEXT_WAIT && mem_r8(str + len)) len++;
    if (text_n + (int)len + 1 > TEXT_WAIT) return 0;
    static const uint8_t high[3] = { 16, 24, 12 };
    const int size = high[font], first = font == 0 ? 0 : font == 1 ? rt_step_8002e73c(91) : rt_step_8002e750(182);
    const uint32_t glyphs = 0x800B0000u + (uint32_t)rt_step_8002e818(30920), pal = 0x800C3F7Cu + 2u * (uint32_t)font;
    const uint32_t col = (mem_r32(t + 4) & 0xFFFFFF) | 0x64000000u;
    mem_w32(t + 4, col);
    const DlItem page = { 0, DL_MODE, TEXT_PAGE, 0, 0, 1, 1 };
    text_q[text_n++] = page;
    uint16_t x = mem_r16(t + 8), y = mem_r16(t + 10);
    uint32_t made = 0;
    for (uint32_t i = 0; i < len; i++) {
        const uint32_t ch = mem_r8(str + i);
        if (ch == 10) { x = mem_r16(t + 8); y = (uint16_t)(y + size); continue; }
        if (ch == 32) { x = (uint16_t)(x + size / 2); continue; }
        const uint32_t g4 = mem_r32(glyphs + 4 * ((ch - 32 & 0xFF) + (uint32_t)first)), w = g4 >> 16 & 255;
        const uint32_t uv = (g4 & 0xFFFF) | (uint32_t)mem_r16(pal) << 16, tk = dl_token();
        const uint16_t ly = (uint16_t)(y + (g4 >> 24));
        Pic q = { 0 };
        q.addr = tk; q.kind = PIC_RECT; q.tex = 1;
        q.f[0] = col; q.f[1] = x | (uint32_t)ly << 16; q.f[2] = uv; q.f[3] = w | (uint32_t)size << 16;
        q.x[0] = sext11(x); q.y[0] = sext11(ly); q.w = (int)w; q.h = size;
        q.u[0] = uv & 255; q.v[0] = uv >> 8 & 255; q.cx = (int)(uv >> 16 & 63) * 16; q.cy = (int)(uv >> 22 & 511);
        for (int j = 0; j < 3; j++) q.c[0][j] = col >> (8 * j) & 255;
        pic_q[pic_wr % PIC_SLOTS] = q;
        const DlItem it = { tk, PIC_WORD | pic_wr++ % PIC_SLOTS, 0, 0, 0, 4, 0 };
        text_q[text_n++] = it;
        pic_made++; made++;
        x = (uint16_t)(x + w + gap);
    }
    mem_w32(TEXT_COUNT, mem_r32(TEXT_COUNT) + made);
    cpu.r[2] = (uint32_t)(int32_t)(int16_t)(y - mem_r16(t + 10));
    cpu.cycles += 4 + (len ? 8 * (len - 1) : 0);
    return 1;
}
int rt_hook_8002ecd0(void) {
    const uint32_t count = mem_r32(TEXT_COUNT), theirs = mem_r32(TEXT_CHAIN);
    const int32_t at = (int32_t)cpu.r[4];
    const int key = at < 0 ? 0 : at >= DL_KEYS ? DL_KEYS - 1 : at;
    if (count && text_n && sh_on() && dl_n + text_n < DL_POOL) {
        while (text_n) dl_add(key, text_q[--text_n]);
        if (theirs) return 0;   /* some of them are the game's packets (the renderer was changed in between) */
        dl_mode(key, TEXT_PAGE);
        cpu.cycles += 8;
    } else {
        text_n = 0;
        if (theirs || !count) return 0;   /* (a count without a chain: letters of ours that are gone) */
    }
    cpu.r[2] = count;
    mem_w32(TEXT_COUNT, 0); mem_w32(TEXT_CHAIN, 0); mem_w32(TEXT_CHAIN + 4, 0);
    return 1;
}

/* Included by gpu.c only, in place: uses its static state.
   The game's drawing library (native renderer; the same in both games): 80022xxx, one routine each for a dot, line, triangle or quad, plain, textured, shaded, or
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
/* a piece of the world if its corners are known there, else of the picture. 0 = neither */
static uint32_t sh_piece(const Shape *s, uint32_t tk) {
    uint32_t w = s->nv >= 3 && sh_loose_on() ? loose_make(s, NULL, gte_dcls == DCLS_OBJ ? 0.0f : -1.0f, tk) : 0;
    if (!w && (gte_dcls == DCLS_NONE || GAME_AT(0, 1))) w = pic_make(s, tk);   /* (the sky, the golf arrow: of the world, drawn in list order) */
    return w;
}
#ifdef GAME_STUDIO
extern int in_arrow;   /* studio_render.c: the golf arrows get a place of their own as they are linked */
#else
enum { in_arrow = 0 };
#endif
static int sh_lib(int nv, int tex, int gour, int coloured) {
    if (in_arrow || !sh_on() || (gte_dcls != DCLS_NONE && gte_dcls != DCLS_OBJ) || dl_n + 2 > DL_POOL) return 0;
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
    const uint32_t tk = dl_token(), w = sh_piece(&s, tk);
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
int GAME_HOOK(8002242c, 800234dc)(void) { return sh_lib(1, 0, 0, 0); }
int GAME_HOOK(800224c8, 80023578)(void) { return sh_lib(1, 0, 0, 1); }
int GAME_HOOK(80022598, 80023648)(void) { return sh_lib(2, 0, 0, 0); }
int GAME_HOOK(80022664, 80023714)(void) { return sh_lib(2, 0, 0, 1); }
int GAME_HOOK(80022764, 80023814)(void) { return sh_lib(2, 0, 1, 1); }
int GAME_HOOK(80022880, 80023930)(void) { return sh_lib(3, 0, 0, 0); }
int GAME_HOOK(80022964, 80023a14)(void) { return sh_lib(3, 0, 0, 1); }
int GAME_HOOK(80022a7c, 80023b2c)(void) { return sh_lib(3, 0, 1, 1); }
int GAME_HOOK(80022bc4, 80023c74)(void) { return sh_lib(3, 1, 0, 0); }
int GAME_HOOK(80022cbc, 80023d6c)(void) { return sh_lib(3, 1, 0, 1); }
int GAME_HOOK(80022de8, 80023e98)(void) { return sh_lib(3, 1, 1, 1); }
int GAME_HOOK(80022f44, 80023ff4)(void) { return sh_lib(4, 0, 0, 0); }
int GAME_HOOK(8002303c, 800240ec)(void) { return sh_lib(4, 0, 0, 1); }
int GAME_HOOK(80023168, 80024218)(void) { return sh_lib(4, 0, 1, 1); }
int GAME_HOOK(800232dc, 8002438c)(void) { return sh_lib(4, 1, 0, 0); }
int GAME_HOOK(800233f4, 800244a4)(void) { return sh_lib(4, 1, 0, 1); }
int GAME_HOOK(80023540, 800245f0)(void) { return sh_lib(4, 1, 1, 1); }
#ifndef GAME_STUDIO   /* Studio Tour's own ways to do these are packets, taken as they are linked (gpu_pic_put) */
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
/* one shape by itself at key, as the game links one (80021f78). 0 = not taken */
static int sh_put(int key, const Shape *s) {
    if (dl_n + 1 > DL_POOL || (gte_dcls != DCLS_NONE && gte_dcls != DCLS_OBJ)) return 0;
    const uint32_t tk = dl_token(), w = sh_piece(s, tk);
    return w && dl_put(key < 0 ? 0 : key >= DL_KEYS ? DL_KEYS - 1 : key, w, tk, shape_words(s));
}
/* a textured face of the world (project.h: water, bits flying about): at = where its corners' places are, with their points in camera space */
int gpu_face(int key, int nv, const uint32_t *at, uint32_t col, const uint32_t *uv, int semi) {
    if (!sh_on() || !sh_loose_on()) return 0;
    Shape s = { 0 };
    s.nv = nv; s.tex = 1; s.semi = (uint8_t)semi;
    for (int k = 0; k < nv; k++) { s.at[k] = at[k]; s.xy[k] = mem_r32(at[k]); s.col[k] = col; s.uv[k] = uv[k]; }
    return sh_put(key, &s);
}
/* a line of the world (gte_project_trail), one pixel of the console wide: a face as thin as that, with depth */
int gpu_thin(int key, const uint32_t at[2], uint32_t col) {
    if (!sh_on() || !sh_loose_on() || dl_n + 1 > DL_POOL) return 0;
    double e[2][3], c[4][3], ox, oy, h, w, x[2], y[2];
    gte_proj_params(&ox, &oy, &h, &w);
    for (int k = 0; k < 2; k++) {
        int fx, fy;
        if (subpx_tag_get(at[k], mem_r32(at[k]), &fx, &fy) < 0 || !tp_out.ok || tag_mid || tp_out.p[2] <= 0) return 0;
        for (int j = 0; j < 3; j++) e[k][j] = tp_out.p[j];
        x[k] = h * w * e[k][0] / e[k][2]; y[k] = h * e[k][1] / e[k][2];
    }
    double dx = x[1] - x[0], dy = y[1] - y[0], l = sqrt(dx * dx + dy * dy);
    if (l < 1e-3) { dx = 1; dy = 0; l = 1; }
    Shape s = { 0 };
    s.nv = 4;
    for (int k = 0; k < 4; k++) {
        const double *p = e[k >> 1], by = k & 1 ? 0.5 : -0.5;
        c[k][0] = p[0] - by * dy / l * p[2] / (h * w); c[k][1] = p[1] + by * dx / l * p[2] / h; c[k][2] = p[2];
        s.at[k] = ~0u; s.col[k] = col;
    }
    const uint32_t tk = dl_token(), word = loose_make(&s, c, 0, tk);
    return word && dl_put(key < 0 ? 0 : key >= DL_KEYS ? DL_KEYS - 1 : key, word, tk, 3);
}
#else
static void text_drop(void) {}
#endif
/* The wallpaper of the menus and the pause: two squares side by side over the whole picture, filled with a 128 x 128 piece of the
   texture sheet over and over (a texture window), then the window off again. x, y: which piece; it is also which palette */
static void sh_wall(int key, uint32_t page, uint32_t x, uint32_t y, uint32_t grey, int semi) {
    const DlItem off = { 0, DL_WINDOW, 0xE1000000u | page, 0, 0, 2, 1 };
    dl_add(key, off);
    for (int i = 1; i >= 0; i--) {   /* the newest is drawn first */
        Shape s = { 0 };
        s.nv = 4; s.tex = 1; s.semi = (uint8_t)semi;
        for (int k = 0; k < 4; k++) {
            const int px = (k & 1 ? 256 : 0) - 256 * i, py = k & 2 ? 128 : -128;
            s.at[k] = ~0u; s.xy[k] = (uint16_t)px | (uint32_t)(uint16_t)py << 16;
            s.col[k] = grey & 0xFFFFFF; s.uv[k] = (k & 1 ? 0xFFu : 0) | (k & 2 ? 0xFF00u : 0);
        }
        s.uv[0] |= ((GAME_AT(0x1FF, 0x1C1) - (x + 3 * y)) << 6 | GAME_AT(0x2B, 0x1C)) << 16;
        s.uv[1] |= page << 16;
        const uint32_t tk = dl_token();
        dl_put(key, pic_make(&s, tk), tk, 9);
    }
    const DlItem on = { 16 | 16 << 5 | (x << 7 & 255) >> 3 << 10 | (y << 7 & 255) >> 3 << 15, DL_WINDOW, 0xE1000000u | page, 0, 0, 2, 1 };
    dl_add(key, on);
    cpu.cycles += 48;
}
static int sh_wall_on(void) { return sh_on() && gte_dcls == DCLS_NONE && dl_n + 8 < DL_POOL; }
int GAME_HOOK(8003528c, 80043920)(void) {   /* the one behind */
    if (!sh_wall_on()) return 0;
    const uint32_t gp = cpu.r[28], x = mem_r32(gp + GAME_AT(0x1EC, 0x230)), grey = gp + GAME_AT(0x20C, 0x224);
    sh_wall(0x1F5, GAME_AT(0x19, 0x14) + (x == 2), x, mem_r32(gp + GAME_AT(0x1F0, 0x234)), ((uint32_t)mem_r8(grey + 1) - mem_r8(grey)) * 0x10101u, 0);
    return 1;
}
void f_8003528c(void); void f_80043920(void);
int GAME_HOOK(80034fdc, 80043670)(void) {   /* it, and the one coming in over it */
    if (!sh_wall_on()) return 0;
    const uint32_t gp = cpu.r[28], x = mem_r32(gp + GAME_AT(0x1E4, 0x228)), ra = cpu.r[31];
    cpu.r[31] = GAME_AT(0x8003500Cu, 0x800436A0u); GAME_AT(f_8003528c, f_80043920)(); cpu.r[31] = ra;
    sh_wall(0x1F4, GAME_AT(0x39, 0x34) + (x == 2), x, mem_r32(gp + GAME_AT(0x1E8, 0x22C)), mem_r8(gp + GAME_AT(0x20C, 0x224)) * 0x10101u, 1);
    return 1;
}
#ifndef GAME_STUDIO
/* two pictures of the menus */
int rt_hook_8003f0f0(void) {   /* always the same one, 20 x 6 */
    static const uint32_t xy[4] = { 0xFFB500D2u, 0xFFB500E6u, 0xFFBB00D2u, 0xFFBB00E6u }, uv[4] = { 0x64FB94C0u, 0x001E94D4u, 0xA0C0u, 0xA0D4u };
    if (!sh_on()) return 0;
    Shape s = { 0 };
    s.nv = 4; s.tex = s.raw = 1;
    for (int k = 0; k < 4; k++) { s.at[k] = ~0u; s.xy[k] = xy[k]; s.uv[k] = uv[k]; }
    if (!sh_put(1, &s)) return 0;
    cpu.cycles += 12;
    return 1;
}
void f_80089fa4(void);
int rt_hook_80095140(void) {   /* at a0, a1: a place, margins and a length of its own from gp+0x834 on */
    if (!sh_on()) return 0;
    const Cpu was = cpu;
    const uint32_t gp = cpu.r[28], x = cpu.r[4], y = cpu.r[5];
    const int len = (int16_t)mem_r16(gp + 0x834);
    const uint32_t l = mem_r16(gp + 0x840) + x - mem_r16(gp + 0x83C), r = mem_r16(gp + 0x840) + mem_r16(gp + 0x83C) + x + (uint32_t)(len * 512 / 320);
    const uint32_t t = mem_r16(gp + 0x842) + y - mem_r16(gp + 0x83E), b = mem_r16(gp + 0x842) + mem_r16(gp + 0x83E) + y + (uint32_t)len;
    cpu.r[4] = 0x1AB; cpu.r[31] = 0x80095164u;
    cpu.cycles += 4;
    f_80089fa4();   /* where a picture of this number is in the texture sheet */
    const uint32_t tex = cpu.r[2];
    Shape s = { 0 };
    s.nv = 4; s.tex = 1;
    for (int k = 0; k < 4; k++) { s.at[k] = ~0u; s.xy[k] = ((k & 1 ? r : l) & 0xFFFF) | ((k & 2 ? b : t) & 0xFFFF) << 16; s.col[k] = 0xFFFF; }
    s.uv[0] = mem_r32(tex); s.uv[1] = mem_r32(tex + 4); s.uv[2] = mem_r16(tex + 8); s.uv[3] = mem_r16(tex + 10);
    if (!sh_put(1, &s)) { cpu = was; return 0; }
    cpu.r[31] = was.r[31];
    cpu.cycles += 8;
    return 1;
}
/* a picture at its own size: a0 which, a1, a2 where, a3 and on the stack its size, colour, place in the list */
int rt_hook_800306ac(void) {
    if (!sh_on()) return 0;
    const uint32_t *r = cpu.r, tex = r[4], sp = r[29], w = r[7], h = mem_r32(sp + 0x10);
    Shape s = { 0 };
    s.nv = 4; s.tex = 1;
    for (int k = 0; k < 4; k++) {
        s.at[k] = ~0u; s.xy[k] = ((r[5] + (k & 1 ? w : 0)) & 0xFFFF) | (r[6] + (k & 2 ? h : 0)) << 16;
        s.col[k] = mem_r32(sp + 0x14) & 0xFFFFFF;
    }
    s.uv[0] = mem_r32(tex); s.uv[1] = mem_r32(tex + 4); s.uv[2] = mem_r16(tex + 8); s.uv[3] = mem_r16(tex + 10);
    for (int k = 1; k < 4; k += 2) s.uv[k] = (s.uv[k] & ~0xFFu) | ((s.uv[k] + 1) & 0xFF);
    if (!sh_put((int32_t)mem_r32(sp + 0x18), &s)) return 0;
    cpu.cycles += 12;
    return 1;
}
/* a still picture of 65536 colours (the legal screen): a0 where in the texture sheet, a1 its middle on the screen, a2 a colour, a3 place in
   the list. In squares of 32, each a pixel larger than that */
int rt_hook_8002f5d8(void) {
    const uint32_t *r = cpu.r;
    const int w = (int16_t)mem_r16(0x800C4A04u), h = (int16_t)mem_r16(0x800C4A06u), key = (int32_t)r[7];
    if (!sh_on() || gte_dcls != DCLS_NONE || w <= 0 || w > 1024 || dl_n + (w / 32 + 1) * 8 >= DL_POOL) return 0;
    const uint32_t from = mem_r16(r[4]), col = mem_r32(r[6]) & 0xFFFFFF;
    int y = (int16_t)mem_r16(r[5] + 2) - (h >> 1), ty = (int16_t)mem_r16(r[4] + 2);
    cpu.cycles += 4;
    int lh = h < 241 ? h : 240;
    do {
        int x = (int16_t)mem_r16(r[5]) - (w >> 1), lw = w;
        uint32_t tx = from & 0x3C0, u = from & 0x3F;
        do {
            const int dw = lw < 33 ? lw + 1 : 33, dh = lh < 33 ? lh + 1 : 33;
            Shape s = { 0 };
            s.nv = 4; s.tex = 1;
            for (int k = 0; k < 4; k++) {
                s.at[k] = ~0u; s.xy[k] = (uint16_t)(x + (k & 1 ? dw : 0)) | (uint32_t)(uint16_t)(y + (k & 2 ? dh : 0)) << 16; s.col[k] = col;
                s.uv[k] = ((u + (k & 1 ? (uint32_t)dw : 0)) & 0xFF) | ((uint32_t)(ty + (k & 2 ? dh : 0)) & 0xFF) << 8;
            }
            s.uv[1] |= (0x100u | ((uint32_t)ty & 0x100) >> 4 | (tx & 0x3FF) >> 6 | ((uint32_t)ty & 0x200) << 2) << 16;
            sh_put(key, &s);
            lw -= 32; x += 32; tx += 32; u = tx & 0x3F;
            cpu.cycles += 16;
        } while (lw > 0);
        lh -= 32; y += 32; ty += 32;
    } while (lh > 0);
    return 1;
}
/* the sprite on a character (a1) that asks for it (bit 0x400 at +0x188, once): around the point +0x210, in front of everything */
void f_8001ee84(void); void f_8009fd88(void);
int rt_hook_80031db8(void) {
    uint32_t *r = cpu.r;
    const uint32_t who = r[5], f = mem_r32(who + 0x188), sp = r[29], ra = r[31], gp = r[28];
    if (!(f & 0x400) || !sh_on() || dl_n + 1 > DL_POOL) return 0;
    const uint32_t fp = sp - 0x48;
    mem_w32(who + 0x188, f & ~0x400u);
    cpu.cycles += 4;
    r[29] = fp; r[5] = who + 0x210; r[6] = 0x1000; r[31] = 0x80031DF4u; f_8001ee84();
    mem_w16(fp + 0x28, 0); mem_w16(fp + 0x2A, 0); mem_w16(fp + 0x2C, 0);
    r[4] = fp + 0x28; r[5] = fp + 0x20; r[6] = fp + 0x30; r[7] = fp + 0x34; r[31] = 0x80031E14u; f_8009fd88();
    r[29] = sp; r[31] = ra;
    const uint32_t own = mem_r32(0x800C4484u), tex = own ? own + 0x13F8 : 0x800B9BA4u;
    const int x = (int16_t)mem_r16(fp + 0x20), y = (int16_t)mem_r16(fp + 0x22);
    const int w = ((int)mem_r8(tex + 4) - mem_r8(tex)) / 2, h = ((int)mem_r8(tex + 9) - mem_r8(tex + 1)) / 2;
    Shape s = { 0 };
    s.nv = 4; s.tex = 1; s.semi = mem_r32(gp + 0x1A0) != 0; s.raw = mem_r32(gp + 0x1A4) != 0;
    for (int k = 0; k < 4; k++) {
        s.at[k] = ~0u; s.xy[k] = (uint16_t)(k & 1 ? x + w - 1 : x - w) | (uint32_t)(uint16_t)(k & 2 ? y + h - 1 : y - h) << 16;
        s.col[k] = mem_r8(gp + 0x1AC) | (uint32_t)mem_r8(gp + 0x1B0) << 8 | (uint32_t)mem_r8(gp + 0x1B4) << 16;
    }
    s.uv[0] = mem_r32(tex); s.uv[1] = mem_r32(tex + 4) | (mem_r32(gp + 0x1A8) & 3) << 21; s.uv[2] = mem_r16(tex + 8); s.uv[3] = mem_r16(tex + 10);
    const uint32_t tk = dl_token();
    dl_put(0, pic_make(&s, tk), tk, 9);
    cpu.cycles += 8;
    return 1;
}
#endif

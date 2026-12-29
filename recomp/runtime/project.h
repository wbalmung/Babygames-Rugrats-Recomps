/* Included by gte.c only, in place: uses its static state. */
/* The last points the native renderer had the PS1's geometry chip put on the screen, as plain arithmetic: the sky and the frames of the
   HUD (8002407c), the blob shadow under a character (8003414c), pickup sprites (8008a954). What is drawn comes from the points in camera
   space that go with them (subpx_tag_p3); the game itself needs the places on the screen to leave out what is not in the picture and
   for its packets. Straight from the full numbers here, where the chip cuts to whole units first and divides by table: so close
   to the camera a place can be some pixels off the chip's, and closer to the truth. The game's clock goes on as before.
   RUGRATS_NATIVEPROJ=0 = off, 2 = every point also by the chip, compared (log). RUGRATS_EXACTSPRITE=0 = pickup sprites in whole units */
static int pj_mode(void) {
    static int m = -1;
    if (m < 0) { const char *e = getenv("RUGRATS_NATIVEPROJ"); m = e ? atoi(e) : 1; }
    return m;
}
extern uint32_t tag_ld[32];
int subpx_tag_get(uint32_t addr, uint32_t val, int *fx, int *fy);
int gte_native_on(void) { return opt.native_rooms && pj_mode(); }
static void pj_compare(uint32_t v, int sx, int sy, uint32_t sz) {
    static unsigned n, far_n, off1, off, zbad; static int worst;
    const int s0 = sf, l0 = lm; const uint32_t f0 = FLAG;
    gte_write(0, mem_r32(v)); gte_write(1, mem_r32(v + 4));
    sf = 1; lm = 0;
    rtp(0, 0);
    sf = s0; lm = l0; FLAG = f0;
    int d = abs(SXY[2][0] - sx); if (abs(SXY[2][1] - sy) > d) d = abs(SXY[2][1] - sy);
    n++;
    if (SZ[3] != sz) zbad++;
    if (SZ[3] >= 1024) { far_n++; if (d == 1) off1++; else if (d > 1) off++; }
    if (d > worst) worst = d;
    if (n % 20000 == 0) rt_logf("project: %u points, depth differs %u; of %u not near the camera %u one pixel off, %u more; most anywhere %d\n", n, zbad, far_n, off1, off, worst);
}
/* The icons and frames of the HUD: the game moves them after, by whole pixels, so what counts there is the place itself. Whole units and
   a quotient of 16 bits first, for the same pixels as ever */
static int pj_whole;
/* the point at v (three 16-bit numbers) through the transform that is set: its place on the screen to out, the depth is returned */
static uint32_t pj_point(uint32_t v, uint32_t out) {
    const int16_t p[3] = { (int16_t)mem_r16(v), (int16_t)mem_r16(v + 2), (int16_t)mem_r16(v + 4) };
    double c[3];   /* camera space */
    for (int i = 0; i < 3; i++) c[i] = (double)((int64_t)TR[i] * 4096 + mm_dot(i, p)) / 4096;
    uint32_t sz = c[2] <= 0 ? 0 : c[2] >= 65535 ? 65535 : (uint32_t)c[2];
    const int near_ = (uint32_t)H >= sz * 2;   /* nearer than half the picture's distance: the chip goes no further than 2 */
    if (pj_whole) for (int i = 0; i < 3; i++) c[i] = floor(c[i]);
    const double k = near_ ? 131071.0 / 65536 : pj_whole ? floor(H * 65536.0 / sz + 0.5) / 65536 : (double)H / c[2], lim = 32767;
    double x = c[0], y = c[1] < -lim - 1 ? -lim - 1 : c[1] > lim ? lim : c[1];
    if (!opt.widescreen) x = x < -lim - 1 ? -lim - 1 : x > lim ? lim : x;
    else x = x * (double)ws_num / (double)ws_den;
    const double fx = k * x + OFX / 65536.0, fy = k * y + OFY / 65536.0;
    const int in = fx >= -0x400 && fx < 0x400 && fy >= -0x400 && fy < 0x400;
    const int sx = fx < -0x400 ? -0x400 : fx >= 0x400 ? 0x3FF : (int)floor(fx), sy = fy < -0x400 ? -0x400 : fy >= 0x400 ? 0x3FF : (int)floor(fy);
    const uint32_t xy = pack16((int16_t)sx, (int16_t)sy);
    if (pj_mode() == 2) pj_compare(v, sx, sy, sz);
    const int zmax = subpx_zmax();
    const int whole = c[2] > 0 && !near_ && in && fabs(c[0]) < 32768 && fabs(c[1]) < 32768;
    const int precise = opt.subpixel && whole && (opt.subpixel == 2 || !zmax || (int)sz < zmax);
    const int dv = opt.depthfix && gte_dcls != DCLS_NONE && c[2] > 0 && !near_ && in;
    const float iz = c[2] > 0 ? (float)(4096.0 / c[2]) : -1.0f;
    const int qx = precise ? (int)floor((fx - sx) * 256 + 0.5) : 0, qy = precise ? (int)floor((fy - sy) * 256 + 0.5) : 0;
    if (dv && gte_dcls == DCLS_OBJ) model_oid();
    if (precise || dv) subpx_put(xy, precise, qx, qy, dv ? iz : -1.0f, dv ? gte_dcls : 0);
    if (precise) subpx_putg(xy, iz);
    if (!dv && opt.depthfix && gte_dcls != DCLS_NONE) subpx_world(xy);
    mem_w32(out, xy);
    if (opt.subpixel) {
        float q[3] = { (float)c[0], (float)c[1], (float)c[2] };
        if (xm_on()) for (int i = 0; i < 3; i++) q[i] = (float)((XM.r[3 * i] * p[0] + XM.r[3 * i + 1] * p[1] + XM.r[3 * i + 2] * p[2]) / 4096 + XM.t[i]);
        subpx_tag_z(iz); subpx_tag_p3(q); subpx_tag(out, xy, precise, qx, qy);
    }
    return gte_near_sort ? sz / 4 : sz;
}

/* 8002407c: a1 points at a2 (8 bytes each) on the screen, 8 bytes each at 0x1f800000 (from 120 up in a buffer of its own): place, depth
   / 4, and which sides of the box a0 (x, y, depth: least, most) it is outside of. In threes, as the game does. Returns where they are */
void gte_project_list(void) {
    uint32_t *r = cpu.r;
    const uint32_t box = r[4], src = r[6], out = r[5] < 0x78 ? 0x1F800000u : mem_r32(GAME_AT(0x800C3E84u, 0x800C713Cu));
    const int n = (int32_t)r[5], g = n > 0 ? (n + 2) / 3 : 0;
    const int x0 = (int16_t)mem_r16(box), x1 = (int16_t)mem_r16(box + 2), y0 = (int16_t)mem_r16(box + 4), y1 = (int16_t)mem_r16(box + 6);
    const uint32_t z0 = mem_r16(box + 8), z1 = mem_r16(box + 10);
    pj_whole = r[31] == GAME_AT(0x8008F720u, 0x80073A38u);
    for (uint32_t i = 0; i < 3 * (uint32_t)g; i++) {
        const uint32_t o = out + 8 * i, z = pj_point(src + 8 * i, o) >> 2, xy = mem_r32(o);
        const int x = (int16_t)xy, y = (int16_t)(xy >> 16);
        mem_w16(o + 4, (uint16_t)z);
        mem_w16(o + 6, (uint16_t)((x < x0) << 1 | (x1 < x) | (y < y0) << 2 | (y1 < y) << 3 | (z < z0) << 4 | (z1 < z) << 5));
    }
    pj_whole = 0;
    r[2] = out;
    cpu.cycles += 4 + (g ? 32 * (unsigned)g - 8 : 8);
}

#ifndef GAME_STUDIO   /* Studio Tour works out the places of these itself */
/* 8003414c: the shadow of a character: a0 camera, a1 the numbers of the bones it is made of, a2 the bones, a3 the height it lies at. A
   box around them on the ground, turned as the body is, is drawn as one textured face */
void f_8009f278(void); void f_8001eb4c(void); void f_80021f78(void); void gte_cam(double r[9], double t[3]);
int gpu_shadow(int key, const double p[4][3], uint32_t col, const uint32_t uv[4]);   /* shapelib.h */
void gte_project_shadow(void) {
    uint32_t *r = cpu.r;
    const uint32_t cam = r[4], who = r[5], bones = r[6], high = r[7], sp = r[29], ra = r[31], gp = r[28], fp = sp - 0xA0;
    cpu.cycles += 4;
    if (!mem_r8(gp + 0x144) || !bones) return;
    const uint32_t body = bones + 32 * mem_r8(who + 0x14), tx = mem_r32(body + 0x14), tz = mem_r32(body + 0x1C);
    r[29] = fp;
    if (abs((int16_t)mem_r16(body + 0xE)) < abs((int16_t)mem_r16(body + 8))) {
        mem_w32(fp + 0x20, (uint32_t)(int16_t)mem_r16(body + 0xC)); mem_w32(fp + 0x28, (uint32_t)(int16_t)mem_r16(body + 0x10));
    } else {
        mem_w32(fp + 0x20, 0u - (uint32_t)(int16_t)mem_r16(body + 6)); mem_w32(fp + 0x28, 0u - (uint32_t)(int16_t)mem_r16(body + 0xA));
    }
    mem_w32(fp + 0x24, 0);
    r[4] = r[5] = fp + 0x20; r[31] = 0x800342D8u; f_8009f278();   /* to length 1 */
    const int16_t nx = (int16_t)mem_r16(fp + 0x20), nz = (int16_t)mem_r16(fp + 0x28), m[9] = { nz, 0, (int16_t)-nx, 0, 0x1000, 0, nx, 0, nz };
    for (uint32_t i = 0; i < 9; i++) mem_w16(fp + 0x30 + 2 * i, (uint16_t)m[i]);
    mem_w32(fp + 0x44, tx); mem_w32(fp + 0x48, high); mem_w32(fp + 0x4C, tz);
    int lo[3] = { 0x7FFF, 0x7FFF, 0x7FFF }, hi[3] = { -0x8000, -0x8000, -0x8000 };
    for (uint32_t i = 0; i < 6; i++) {
        const uint32_t b = mem_r8(who + mem_r32(0x80012FF0u + 4 * i) + 0x14), at = bones + 32 * b;
        if (b == 0xFF) continue;
        const int16_t v[3] = { (int16_t)(mem_r16(at + 0x14) - tx), 0, (int16_t)(mem_r16(at + 0x1C) - tz) };
        for (int k = 0; k < 3; k++) {
            const int w = mm_s16(((int64_t)m[3 * k] * v[0] + (int64_t)m[3 * k + 1] * v[1] + (int64_t)m[3 * k + 2] * v[2]) >> 12);
            if (w < lo[k]) lo[k] = w;
            if (w > hi[k]) hi[k] = w;
        }
        cpu.cycles += 20;
    }
    if (lo[2] > -128) lo[2] = -128;
    if (hi[2] < 164) hi[2] = 164;
    r[4] = cam; r[5] = fp + 0x30; r[31] = 0x80034524u; f_8001eb4c();   /* camera x that: the transform */
    if (r[2]) {
        const uint32_t at = 0x1F800000u, xy = 0x1F800080u, ring = 0x800DE3B0u;
        uint32_t z = 0;
        for (uint32_t i = 0; i < 4; i++) {
            mem_w16(at + 8 * i, (uint16_t)(i & 1 ? hi[0] : lo[0])); mem_w16(at + 8 * i + 2, (uint16_t)lo[1]); mem_w16(at + 8 * i + 4, (uint16_t)(i & 2 ? lo[2] : hi[2]));
            const uint32_t d = pj_point(at + 8 * i, xy + 4 * i);
            if (i == 2) z = d >> 2;
        }
        cpu.cycles += 16;
        mem_w32(0x1F8000A0u, z);
        const uint32_t tex = mem_r32(0x800C4484u) ? mem_r32(0x800C4484u) + 0xC3C : 0x800B9BA4u;
        const uint32_t uv[4] = { mem_r32(tex), mem_r32(tex + 4) | 0x400000u, mem_r16(tex + 8), mem_r16(tex + 10) };
        double R[9], t[3], P[4][3];
        gte_cam(R, t);
        for (uint32_t k = 0; k < 4; k++) for (uint32_t j = 0; j < 3; j++)
            P[k][j] = (R[3 * j] * (int16_t)mem_r16(at + 8 * k) + R[3 * j + 1] * (int16_t)mem_r16(at + 8 * k + 2) + R[3 * j + 2] * (int16_t)mem_r16(at + 8 * k + 4)) / 4096 + t[j];
        if (gpu_shadow((int)(z >> 3) + 1, P, mem_r8(gp + 0x1E0) | (uint32_t)mem_r8(gp + 0x1E1) << 8 | (uint32_t)mem_r8(gp + 0x1E2) << 16, uv)) {
            cpu.cycles += 4;
            r[29] = sp; r[31] = ra;
            return;
        }
        if (mem_r32(ring + 8) < mem_r32(ring) + 0x28) mem_w32(ring, mem_r32(ring + 4));
        const uint32_t p = mem_r32(ring);
        mem_w8(p + 3, 9); mem_w8(p + 7, 0x2E);
        for (uint32_t i = 0; i < 3; i++) mem_w8(p + 4 + i, mem_r8(gp + 0x1E0 + i));
        for (uint32_t i = 0; i < 4; i++) { mem_w16(p + 8 + 8 * i, mem_r16(xy + 4 * i)); mem_w16(p + 10 + 8 * i, mem_r16(xy + 4 * i + 2)); }
        mem_w16(p + 0xC, mem_r16(tex)); mem_w16(p + 0xE, mem_r16(tex + 2));
        mem_w16(p + 0x14, mem_r16(tex + 4)); mem_w16(p + 0x16, mem_r16(tex + 6) | 0x40);
        mem_w16(p + 0x1C, mem_r16(tex + 8)); mem_w16(p + 0x24, mem_r16(tex + 10));
        r[4] = (z >> 3) + 1; r[5] = p; r[31] = 0x80034754u; f_80021f78();
        mem_w32(ring, mem_r32(ring) + 0x28);
    }
    r[29] = sp; r[31] = ra;
}

/* 8008a954: pickup sprites: a0 the camera's place, a1 camera, a2 the picture (+4 width, +6 height). 32 bytes each: place, angle, kind, half
   width and height, colour, texture. Returns how many are in the picture */
void f_8009f6f8(void); void f_8009f0a8(void); void f_8009efd8(void); void f_8001e0f4(void); void f_8009fc98(void); void f_8009fcc8(void); void f_8002390c(void);
void gte_project_sprites(void) {
    static int exact = -1;
    if (exact < 0) { const char *e = getenv("RUGRATS_EXACTSPRITE"); exact = e ? atoi(e) != 0 : 1; }
    uint32_t *r = cpu.r;
    const uint32_t from = r[4], cam = r[5], pic = r[6], sp = r[29], ra = r[31], gp = r[28], fp = sp - 0x90;
    const int lx = (int16_t)mem_r16(pic + 4) * 167 >> 7, ly = (int16_t)mem_r16(pic + 6) * 167 >> 7;
    const uint32_t list = mem_r32(gp + 0x720), v = 0x1F800000u, o = 0x1F800060u;
    const int n = (int32_t)mem_r32(gp + 0xEA0);
    const uint32_t at[3] = { mem_r32(from), mem_r32(from + 4), mem_r32(from + 8) };
    uint32_t shown = 0;
    r[29] = fp;
    cpu.cycles += 4;
    for (int k = 0; k < n; k++) {
        const uint32_t e = list + 32 * (uint32_t)k, m = fp + 0x28;
        if (k) RT_POLL(0x8008AA40u);
        int32_t d[3];
        for (uint32_t i = 0; i < 3; i++) { d[i] = (int32_t)(mem_r32(e + 4 * i) - at[i]); mem_w32(fp + 0x18 + 4 * i, (uint32_t)d[i]); }
        r[4] = cam + 0x20; r[5] = r[6] = fp + 0x18; r[31] = 0x8008AA88u; f_8009f6f8();
        if ((int16_t)mem_r16(fp + 0x22)) continue;   /* behind, or too far */
        r[4] = mem_r32(e + 12); r[31] = 0x8008AAA4u; f_8009f0a8();
        const int16_t c = (int16_t)r[2];
        r[4] = mem_r32(e + 12); r[31] = 0x8008AAB0u; f_8009efd8();
        const int16_t s = (int16_t)r[2], rot[9] = { c, (int16_t)-s, 0, s, c, 0, 0, 0, 0x1000 };
        for (uint32_t i = 0; i < 9; i++) mem_w16(m + 2 * i, (uint16_t)rot[i]);
        for (uint32_t i = 0; i < 3; i++) mem_w32(m + 0x14 + 4 * i, mem_r32(fp + 0x18 + 4 * i));
        r[4] = r[5] = m; r[31] = 0x8008AAECu; f_8001e0f4();   /* to the picture's proportions */
        r[4] = m; r[31] = 0x8008AAF4u; f_8009fc98();
        r[4] = m; r[31] = 0x8008AAFCu; f_8009fcc8();
        if (exact) {   /* the same without cutting to whole units */
            double R[9], t[3];
            const double by[3] = { (int16_t)mem_r16(0x800C4A14u) / 320.0, (int16_t)mem_r16(0x800C4A16u) / 240.0, 1 };
            for (uint32_t i = 0; i < 3; i++) {
                t[i] = 0;
                for (uint32_t j = 0; j < 3; j++) { R[3 * i + j] = rot[3 * i + j] * by[i]; t[i] += (double)(int16_t)mem_r16(cam + 0x20 + 6 * i + 2 * j) * d[j] / 4096; }
            }
            gte_exact(R, t);
        }
        const int16_t w = (int16_t)mem_r16(e + 0x14), h = (int16_t)mem_r16(e + 0x16);
        const uint32_t kind = mem_r32(e + 0x10), tex = mem_r32(e + 0x1C);
        /* corners, then (big ones, drawn in four) the middles of the sides and the middle */
        const int16_t q[9][2] = { { (int16_t)-w, (int16_t)-h }, { w, (int16_t)-h }, { (int16_t)-w, h }, { w, h }, { 0, (int16_t)-h }, { (int16_t)-w, 0 }, { w, 0 }, { 0, h }, { 0, 0 } };
        uint32_t z = 0; int in = 0;
        const uint32_t np = kind & 0x08000000u ? 9 : 4;
        for (uint32_t i = 0; i < np; i++) {
            if (i == 3 && !in) break;
            mem_w16(v + 8 * i, (uint16_t)q[i][0]); mem_w16(v + 8 * i + 2, (uint16_t)q[i][1]); mem_w16(v + 8 * i + 4, 0);
            const uint32_t dz = pj_point(v + 8 * i, o + 8 * i) >> 2;
            if (!i) z = dz;
            mem_w32(o + 8 * i + 4, z);
            const uint32_t xy = mem_r32(o + 8 * i);
            if (i < 3 && abs((int16_t)xy) < lx && abs((int16_t)(xy >> 16)) < ly) in = 1;
        }
        cpu.cycles += 8;
        if (!in) continue;
        cpu.cycles += np == 9 ? 16 : 8;
        shown++;
        for (uint32_t i = 0; i < (np == 9 ? 4u : 1u); i++) {
            r[4] = kind; r[5] = np == 9 ? 0x800B6D98u + 4 * i : 0x800C3F44u; r[6] = o; r[7] = 0x800C3F44u;
            mem_w32(fp + 0x10, e + 0x18); mem_w32(fp + 0x14, tex);
            r[31] = np == 4 || i == 3 ? 0x8008AEC4u : 0x8008ADFCu + 40 * i;
            f_8002390c();
        }
    }
    r[2] = shown; r[29] = sp; r[31] = ra;
}

/* 80030ce0: a water surface of a room: a0 it (+4 kind, +8 box: least x, y, z, most x, y, z), a1 the picture (x, y, w, h). A grid of points
   0x400 apart, two rows at a time in the scratchpad (12 bytes each, by threes), a textured face between every four */
void f_80032cf4(void); void f_8009fd08(void);
int gpu_face(int key, int nv, const uint32_t *at, uint32_t col, const uint32_t *uv, int semi); int gpu_thin(int key, const uint32_t at[2], uint32_t col);   /* shapelib.h */
/* one that cannot be taken (a corner not known in the world): the packet, as the game makes it. uv NULL = a line */
static void pj_packet(uint32_t key, uint32_t nv, const uint32_t *at, uint32_t col, const uint32_t *uv, int semi, uint32_t ra) {
    const uint32_t ring = 0x800DE3B0u, n = uv ? 1 + 2 * nv : 1 + nv, was = cpu.r[31];
    if (mem_r32(ring + 8) < mem_r32(ring) + 4 * n + 4) mem_w32(ring, mem_r32(ring + 4));
    const uint32_t p = mem_r32(ring);
    mem_w8(p + 3, (uint8_t)n); mem_w32(p + 4, col | (uv ? nv == 4 ? 0x2C000000u : 0x24000000u : 0x40000000u) | (semi ? 0x2000000u : 0));
    for (uint32_t k = 0, a = p + 8; k < nv; k++) { mem_w32(a, mem_r32(at[k])); a += 4; if (uv) { mem_w32(a, uv[k]); a += 4; } }
    cpu.r[4] = key; cpu.r[5] = p; cpu.r[31] = ra; f_80021f78(); cpu.r[31] = was;
    mem_w32(ring, mem_r32(ring) + 4 * n + 4);
}
void gte_project_water(void) {
    uint32_t *r = cpu.r;
    const uint32_t it = r[4], pic = r[5], box = it + 8, sp = r[29], ra = r[31], gp = r[28], fp = sp - 0x90;
    cpu.cycles += 4;
    r[29] = fp; r[4] = box; r[31] = 0x80030D20u; f_80032cf4();   /* in the picture at all? */
    const uint32_t kind = mem_r16(it + 4), how = mem_r32(0x800C469Cu) + 36 * kind;
    const uint32_t tex = r[2] && (int32_t)kind < (int32_t)mem_r32(0x800C46A0u) ? mem_r32(how + 0x20) : 0;
    if (!tex) { r[29] = sp; r[31] = ra; return; }
    const int x0 = (int16_t)mem_r16(box), z0 = (int16_t)mem_r16(box + 4), nx = ((int16_t)mem_r16(box + 8) - x0) / 1024, nz = ((int16_t)mem_r16(box + 12) - z0) / 1024;
    const int px = (int16_t)mem_r16(pic), py = (int16_t)mem_r16(pic + 2), pw = (int16_t)mem_r16(pic + 4), ph = (int16_t)mem_r16(pic + 6);
    const uint32_t other = mem_r32(0x800C3FACu), page = mem_r16(tex + 6) | (other ? mem_r16(gp + 0x16C) : mem_r16(how + 12)) << 5;
    const uint32_t col = other ? mem_r8(gp + 0x178) | (uint32_t)mem_r8(gp + 0x17C) << 8 | (uint32_t)mem_r8(gp + 0x180) << 16 : mem_r32(how + 8) & 0xFFFFFF;
    const uint32_t uv[4] = { mem_r32(tex), mem_r16(tex + 4) | page << 16, mem_r16(tex + 8), mem_r16(tex + 10) };
    const int semi = !(mem_r32(how) & 0x10), groups = nx < 0 ? 0 : nx / 3 + 1;
    uint32_t row[2] = { 0x1F800000u, 0x1F800000u + 36u * (uint32_t)groups };
    for (int j = 0; j <= nz || !j; j++) {
        const uint32_t to = row[j ? 1 : 0];
        for (int i = 0; i < 3 * groups; i++) {
            const uint32_t v = fp + 0x20 + 8u * (uint32_t)(i % 3), o = to + 12u * (uint32_t)i;
            mem_w16(v, (uint16_t)(x0 + 1024 * i)); mem_w16(v + 2, (uint16_t)(mem_r16(box + 2) + mem_r16(gp + 0x174))); mem_w16(v + 4, (uint16_t)(z0 + 1024 * j));
            const uint32_t z = pj_point(v, o) & 0xFFFF;
            r[31] = 0x80030ED4u; f_8009fd08();   /* how far the picture is */
            const int x = (int16_t)mem_r16(o), y = (int16_t)mem_r16(o + 2);
            mem_w32(o + 4, z);
            mem_w16(o + 6, (uint16_t)((x < px) | (px + pw < x) << 1 | (y < py) << 2 | (py + ph < y) << 3 | ((int32_t)z < (int32_t)r[2]) << 4 | (z > 0xFDE8) << 5));
            if (i % 3 == 2) cpu.cycles += 24;
        }
        if (!j) continue;
        for (int i = 0; i < nx; i++) {
            const uint32_t a = row[0] + 12u * (uint32_t)i, b = row[1] + 12u * (uint32_t)i, at[4] = { a, a + 12, b, b + 12 };
            cpu.cycles += 8;
            if (mem_r16(a + 6) & mem_r16(a + 18) & mem_r16(b + 6) & mem_r16(b + 18)) continue;   /* all beside it on one side */
            const uint32_t z = ((uint32_t)mem_r16(a + 4) + mem_r16(a + 16) + mem_r16(b + 4) + mem_r16(b + 16)) >> 4;
            if (z > 0x4000) continue;
            cpu.cycles += 4;
            if (gpu_face((int)(z >> 3), 4, at, col, uv, semi)) { cpu.cycles += 4; continue; }
            const uint32_t r17 = r[17], r18 = r[18];
            r[17] = a; r[18] = b;   /* where our link hook looks for the corners */
            pj_packet(z >> 3, 4, at, col, uv, semi, 0x800317A8u);
            r[17] = r17; r[18] = r18;
        }
        const uint32_t t = row[0]; row[0] = row[1]; row[1] = t;
        cpu.cycles += 8;
    }
    r[29] = sp; r[31] = ra;
}

/* 80034a98: the ten bits that fly about when something breaks (0x800E2788, 0x60 each: +0 1 = in use, 2 = squashed to a height, +1 how
   bright, +3 what, +8 where, +0x18 how it is turned, +0x20 its corners, +0x4c its texture). a0 = the camera */
void f_80020ee0(void); void f_8001ece4(void);
void gte_project_bits(void) {
    uint32_t *r = cpu.r;
    const uint32_t cam = r[4], sp = r[29], ra = r[31], fp = sp - 0x88, m = fp + 0x38;
    cpu.cycles += 4;
    r[29] = fp;
    for (uint32_t i = 0; i < 10; i++) {
        const uint32_t e = 0x800E2788u + 0x60 * i, how = mem_r8(e), kind = mem_r8(e + 3), nv = kind == 0x24 ? 3 : kind == 0x2C ? 4 : 0;
        if (i) RT_POLL(0x80034ADCu);
        if (!(how & 1)) continue;
        for (uint32_t k = 0; k < 3; k++) mem_w32(m + 0x14 + 4 * k, mem_r32(e + 8 + 4 * k));
        r[4] = e + 0x18; r[5] = m; r[31] = 0x80034B18u; f_80020ee0();
        r[4] = cam; r[5] = m;
        if (how & 2) { r[6] = mem_r32(e + 0x5C); r[7] = (uint32_t)(int32_t)(int16_t)mem_r16(e + 0x58); r[31] = 0x80034B3Cu; f_8001ece4(); }
        else { r[31] = 0x80034B4Cu; f_8001eb4c(); }
        if (!nv) continue;
        const uint32_t at[4] = { fp + 0x28, fp + 0x2C, fp + 0x30, fp + 0x34 };
        const uint32_t uv[4] = { mem_r32(e + 0x4C), mem_r32(e + 0x50), mem_r16(e + 0x54), mem_r16(e + 0x56) }, col = mem_r8(e + 1) * 0x10101u;
        uint32_t z = 0;
        for (uint32_t k = 0; k < nv; k++) z = pj_point(e + 0x20 + 8 * k, at[k]) >> 2;
        cpu.cycles += nv == 4 ? 24 : 16;
        if (gpu_face((int)(z >> 3), (int)nv, at, col, uv, 0)) cpu.cycles += 4;
        else pj_packet(z >> 3, nv, at, col, uv, 0, nv == 4 ? 0x80034E34u : 0x80034CA0u);
    }
    r[29] = sp; r[31] = ra;
}
/* 8006ccd4: lines in the world: the developers' views of what things bump into (gp+0x485..0x487) and of a path (gp+0x5c0), all off and
   never turned on by the game (gp+0x490, gp+0x494 of them, 28 bytes each: colour, from, to), a0 = from where they are
   seen, a1, a2 = how far to the side they still count. Three at a time. Returns how many were drawn */
void gte_project_trail(void) {
    uint32_t *r = cpu.r;
    const uint32_t gp = r[28], list = mem_r32(gp + 0x490), v = 0x1F800000u;
    const int32_t n = (int32_t)mem_r32(gp + 0x494), lx = (int32_t)r[5], ly = (int32_t)r[6], from[3] = { (int32_t)mem_r32(r[4]), (int32_t)mem_r32(r[4] + 4), (int32_t)mem_r32(r[4] + 8) };
    uint32_t shown = 0;
    cpu.cycles += 4;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t e = list + 28u * (uint32_t)i, at[2] = { v + 0x18, v + 0x20 };
        int32_t z[2];
        if (i && i % 3 == 0) RT_POLL(0x8006CD60u);
        for (uint32_t k = 0; k < 2; k++) {
            uint32_t far_ = 0;
            for (uint32_t j = 0; j < 3; j++) {
                const uint32_t d = mem_r32(e + 4 + 12 * k + 4 * j) - (uint32_t)from[j];
                mem_w16(v + 2 * j, (uint16_t)d); far_ |= (int32_t)d < 0 ? 0u - d : d;
            }
            z[k] = (int32_t)(pj_point(v, at[k]) >> 2);
            const uint32_t xy = mem_r32(at[k]);
            if ((int32_t)far_ >> 15 || abs((int16_t)xy) >= lx || abs((int16_t)(xy >> 16)) >= ly) z[k] = -1;
        }
        if (z[0] < 50 || z[1] < 50) continue;
        const uint32_t key = (uint32_t)(z[0] < z[1] ? z[0] : z[1]) >> 3, col = mem_r32(e) & 0xFFFFFF;
        shown++;
        if (gpu_thin((int)key, at, col)) cpu.cycles += 4;
        else pj_packet(key, 2, at, col, NULL, 0, 0x8006D464u);
    }
    r[2] = shown;
}

#endif
/* The library's own: a point (8009fd88), three (8009fdb8: the water) or four (8009fe78) on the screen, depth / 4 of the last returned.
   They also hand out the chip's depth cue and error flags, which nobody here reads */
static void pj_lib(const uint32_t *v, const uint32_t *out, int n, uint32_t cue, uint32_t flags) {
    uint32_t z[4] = { 0 };
    for (int i = 0; i < n; i++) z[i] = pj_point(v[i], out[i]);
    if (n >= 3) for (int i = 0; i < 3; i++) SZ[1 + i] = (uint16_t)z[n - 3 + i];   /* 8009fce8 reads them after */
    mem_w32(cue, 0); mem_w32(flags, 0);
    cpu.r[2] = z[n - 1] >> 2; cpu.r[3] = 0;
    cpu.cycles += n == 4 ? 20 : 12;
}
int GAME_HOOK(8009fd88, 800a2284)(void) {
    if (!gte_native_on()) return 0;
    pj_lib(&cpu.r[4], &cpu.r[5], 1, cpu.r[6], cpu.r[7]);
    return 1;
}
int GAME_HOOK(8009fdb8, 800a22b4)(void) {
    if (!gte_native_on()) return 0;
    const uint32_t sp = cpu.r[29], out[3] = { cpu.r[7], mem_r32(sp + 0x10), mem_r32(sp + 0x14) };
    pj_lib(&cpu.r[4], out, 3, mem_r32(sp + 0x18), mem_r32(sp + 0x1C));
    return 1;
}
int GAME_HOOK(8009fe78, 800a2374)(void) {
    if (!gte_native_on()) return 0;
    const uint32_t sp = cpu.r[29], out[4] = { mem_r32(sp + 0x10), mem_r32(sp + 0x14), mem_r32(sp + 0x18), mem_r32(sp + 0x1C) };
    pj_lib(&cpu.r[4], out, 4, mem_r32(sp + 0x20), mem_r32(sp + 0x24));
    return 1;
}
/* which way faces look, from places on the screen (val, stored at src: with its fraction when it is known) */
typedef struct { int16_t xy[3][2], f[3][2]; uint8_t has[3]; } PjFace;
static void pj_corner(PjFace *t, int k, uint32_t val, uint32_t src) {
    int fx = 0, fy = 0;
    const int g = opt.subpixel && src < 0xFFFFFF00u && tag_src(src) ? subpx_tag_get(src, val, &fx, &fy) : -1;
    t->xy[k][0] = (int16_t)val; t->xy[k][1] = (int16_t)(val >> 16);
    t->f[k][0] = (int16_t)fx; t->f[k][1] = (int16_t)fy; t->has[k] = g < 0 ? 0 : g ? 1 : 2;
}
static int32_t pj_face(uint32_t ix, uint32_t pts, int a, int b, int c) {   /* corners by number in a list of 8 bytes each */
    PjFace t;
    const int n[3] = { a, b, c };
    for (int k = 0; k < 3; k++) { const uint32_t at = pts + 8u * mem_r8(ix + (uint32_t)n[k]); pj_corner(&t, k, mem_r32(at), at); }
    return (int32_t)face_area(t.xy, t.has, t.f);
}
static uint32_t pj_side(int32_t a) { return a < 2 ? 1 : a > 0x1D4C0 ? 2 : 0; }   /* 1 = from behind, 2 = too big to be true */
int GAME_HOOK(800239e8, 80024a98)(void) {
    if (!gte_native_on()) return 0;
    const int32_t a = pj_face(cpu.r[4], cpu.r[5], 0, 1, 2);
    mem_w32(cpu.r[6], (uint32_t)a);
    cpu.r[2] = pj_side(a);
    cpu.cycles += 12;
    return 1;
}
int GAME_HOOK(80023a8c, 80024b3c)(void) {
    if (!gte_native_on()) return 0;
    const uint32_t a = 0u - (uint32_t)pj_face(cpu.r[4], cpu.r[5], 3, 1, 2);
    const int32_t b = pj_face(cpu.r[4], cpu.r[5], 0, 1, 2);
    mem_w32(cpu.r[6], a + (uint32_t)b);
    cpu.r[2] = pj_side((int32_t)a) | pj_side(b);
    cpu.cycles += 20;
    return 1;
}
int GAME_HOOK(8009fe48, 800a2344)(void) {
    if (!gte_native_on()) return 0;
    PjFace t;
    for (int k = 0; k < 3; k++) pj_corner(&t, k, cpu.r[4 + k], tag_ld[4 + k]);
    cpu.r[2] = (uint32_t)(int32_t)face_area(t.xy, t.has, t.f);
    cpu.cycles += 12;
    return 1;
}

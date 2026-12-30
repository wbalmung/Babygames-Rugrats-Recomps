/* Included by hooks.c (Search for Reptar) and studio/studio_native.h (Studio Tour), in place: uses their static state. The addresses
   and layouts that differ are GAME_* in game.h / studio_game.h. */
/* Native rooms (experiment, 2026-12-26, opt.native_rooms, F4): a room piece (a0) is not projected, culled, split and
   sorted face by face any more. Its mesh, read from the level data in RAM, goes to the GPU once (again only when its
   content changes: lamps change vertex colours, levels are loaded over each other) and the game's list gets one empty
   packet with the piece's transform (gpu.c room_mark) at the far end, so rooms are painted first, sorted by their own
   depth buffer, and objects are then tested against the room depth as before. Which rooms and pieces are drawn is still
   the game's choice (80033278, 80032cf4). Faces: {4 vertex numbers, u16 texture, u16 flags (0x200 = two-sided)}, groups
   96 = triangles, 97 = quads; textures: 12 bytes, uv0 clut uv1 page uv2 uv3 (table at a2 + 0x58). */
enum { ROOM_KEY = (GAME_FAR_ROOM >> 3) - 1, NROOM_N = 2048 };
static struct { uint32_t addr; uint64_t sum; int state, rd[4]; } nroom[NROOM_N];   /* state: 1 on the GPU, -1 left to the game */
static uint64_t nroom_mix(uint64_t h, uint32_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ h >> 29; }
#ifdef GAME_TEXMOVE
/* A face with moving texture: its palette field is a number in a table, whose entry gives the palette, the page and how far to shift.
   t = the three texture words, changed in place as the game does; 0 = no table: the game leaves the face out */
static int tex_move(uint32_t t[3], uint32_t entry, uint32_t keep) {
    if (!entry) return 0;
    const uint32_t a = mem_r32(entry), b = mem_r32(entry + 4), d = a & 0xffff;
    t[1] = ((t[1] & 0xffff) + ((b & 0xffff0000u) | d)) | keep;
    t[0] = (t[0] & 0xffff) + a;
    t[2] += d << 16 | d;
    return 1;
}
static int room_tex(uint32_t par, uint32_t t[3]) {
    if (!(t[1] >> 16 & 0x200)) return 1;
    const uint32_t tab = mem_r32(par + GAME_TEXMOVE);
    return tab && tex_move(t, mem_r32(tab + 4 * (t[0] >> 16)), 0);
}
static int obj_tex(uint32_t par, uint32_t fl, uint32_t t[3]) {
    if (!(fl & 0x400)) return 1;
    const uint32_t tab = mem_r32(par + GAME_TEXMOVE);
    return tab && tex_move(t, mem_r32(tab + 16 * (t[0] >> 16) + 8), t[1] & 0x600000u);
}
/* the brightness of an object (0 = as it is, else 4096ths) */
static uint32_t obj_tint(uint32_t rgb, uint32_t k) {
    if (!k) return rgb;
    uint32_t o = 0;
    for (int c = 0; c < 24; c += 8) { const uint32_t v = ((rgb >> c & 255) * k + 4 * (4096 - k)) >> 12; o |= (v > 255 ? 255 : v) << c; }
    return o;
}
#define OBJ_TINT(par) (mem_r32((par) + 0x64) & 0xfff)
#else
#define room_tex(par, t) 1
#define obj_tex(par, fl, t) 1
#define obj_tint(rgb, k) (rgb)
#define OBJ_TINT(par) 0u
#endif
static void room_layers(int id, HwRoomVert *v, int n, const int *own, int faces, const uint8_t *twice);
static int nroom_build(int id, uint32_t sec, uint32_t tex, uint32_t par) {
    (void)par;
    static HwRoomVert out[8192 * 3];
    static int own[8192];
    static uint8_t twice[4096];
    int face = 0;
    const int nv = (int16_t)mem_r16(sec + 0x14);
    int n = 0, *rd = nroom[id].rd;
    rd[0] = 1024; rd[1] = 512; rd[2] = rd[3] = -1;
    for (uint32_t p = sec + mem_r32(sec + 0x18);;) {
        const uint32_t h = mem_r32(p), type = h & 0xffff, cnt = h >> 16;
        if (type == 0xff) break;
        const int c = type == 97 ? 4 : 3;
        p += 4;
        for (uint32_t f = 0; f < cnt; f++, p += 8, face++) {
            const uint32_t t = tex + 12 * (uint32_t)mem_r16(p + 4);
            uint32_t tw[3] = { mem_r32(t), mem_r32(t + 4), mem_r32(t + 8) };
            twice[face] = mem_r16(p + 6) >> 9 & 1;
            if (!room_tex(par, tw)) continue;
            const uint32_t t0 = tw[0], t1 = tw[1], t2 = tw[2];
            const uint32_t uv[4] = { t0 & 0xffff, t1 & 0xffff, t2 & 0xffff, t2 >> 16 }, cl = t0 >> 16, pg = t1 >> 16;
            const uint32_t depth = (pg >> 7 & 3) > 2 ? 2 : pg >> 7 & 3;
            const int cx = (int)(cl & 63) * 16, cy = (int)(cl >> 6 & 511), tx = (int)(pg & 15) * 64, ty = (int)(pg >> 4 & 1) * 256;
            HwRoomVert v[4] = { 0 };
            uint32_t lo[2] = { 255, 255 }, hi[2] = { 0, 0 };
            for (int k = 0; k < c; k++) {
                const int i = mem_r8(p + (uint32_t)k);
                if (i >= nv) return 0;
                const uint32_t a = sec + 0x1c + 12 * (uint32_t)i, u = uv[k] & 255, w = uv[k] >> 8;
                v[k].x = (int16_t)mem_r16(a); v[k].y = (int16_t)mem_r16(a + 2); v[k].z = (int16_t)mem_r16(a + 4);
                v[k].r = mem_r8(a + 8); v[k].g = mem_r8(a + 9); v[k].b = mem_r8(a + 10);
                v[k].u = (float)u; v[k].v = (float)w;
                if (u < lo[0]) lo[0] = u; if (u > hi[0]) hi[0] = u;
                if (w < lo[1]) lo[1] = w; if (w > hi[1]) hi[1] = w;
            }
            for (int k = 0; k < c; k++) {
                v[k].a[0] = (uint32_t)cx | (uint32_t)cy << 16; v[k].a[1] = (uint32_t)(tx / 64) | (uint32_t)(ty / 256) << 4;
                v[k].a[2] = depth; v[k].a[3] = lo[0] | lo[1] << 8 | hi[0] << 16 | hi[1] << 24;
            }
            const int x1 = tx + (depth == 0 ? 64 : depth == 1 ? 128 : 256) - 1, c1 = cx + (depth == 0 ? 16 : 256) - 1;
            if (tx < rd[0]) rd[0] = tx; if (ty < rd[1]) rd[1] = ty; if (x1 > rd[2]) rd[2] = x1; if (ty + 255 > rd[3]) rd[3] = ty + 255;
            if (depth < 2) { if (cx < rd[0]) rd[0] = cx; if (cy < rd[1]) rd[1] = cy; if (c1 > rd[2]) rd[2] = c1; if (cy > rd[3]) rd[3] = cy; }
            static const uint8_t ord[2][6] = { { 0, 1, 2, 1, 3, 2 }, { 0, 2, 1, 1, 2, 3 } };
            for (int s = 0; s <= (mem_r16(p + 6) >> 9 & 1); s++) for (int k = 0; k < (c == 4 ? 6 : 3); k++) {
                if (n >= (int)(sizeof out / sizeof *out)) return 0;
                own[n / 3] = face;
                out[n++] = v[ord[s][k]];
            }
        }
    }
    if (n > 0) room_layers(id, out, n, own, face, twice);
    return n > 0 && hw_room_set(id, out, n, 0, 0);
}
static const uint16_t *rp_ix; static int rp_n, rp_sub, rp_e1;   /* room_packet: the see-through faces of an object instead (obj_glass) */
static void room_packet_at(int key, int id, const float m[12], int two, const int rd[4]) {   /* linked in as the game links a face (80011534, 800104b4) */
    if (dl_on() && cpu.r[5] == GAME_OT) {
        const uint32_t tk = dl_token();
        if (dl_put(key, rp_n + rp_sub ? gpu_glass_put(id, m, two, tk, rd, rp_ix, rp_n, rp_sub, rp_e1) : gpu_room_put(id, m, two, tk, rd), tk, 1)) return;
    }
    const uint32_t par = cpu.r[6], ot = cpu.r[5] + (uint32_t)key * 8u, used = cpu.r[7] + ((uint32_t)key >> 5) * 4u;
    uint32_t k = mem_r32(par);
    if ((int32_t)(k + 8) >= (int32_t)mem_r32(par + 8)) k = mem_r32(par + 4);
#ifdef GAME_PKT_WRAP
    if (k == mem_r32(par + 4)) { mem_w32(par + 8, mem_r32(par + 12)); mem_w32(GAME_PKT_WRAP, 1); }   /* as 80010510: the limit of the memory's first part */
#endif
    const uint32_t old = mem_r32(ot);
    mem_w32(k + 4, rp_n + rp_sub ? gpu_glass_put(id, m, two, k + 4, rd, rp_ix, rp_n, rp_sub, rp_e1) : gpu_room_put(id, m, two, k + 4, rd));
    mem_w32(k, 1u << 24 | (old & 0xFFFFFFu));
    mem_w32(ot, k);
    if (!old) { mem_w32(ot + 4, k); mem_w32(used, mem_r32(used) | 0x80000000u >> (key & 31)); }
    mem_w32(par, k + 8);
}
static void room_packet(int id, const float m[12], int two, const int rd[4]) { room_packet_at(ROOM_KEY, id, m, two, rd); }
#ifdef GAME_ROOM_AT
/* Studio Tour: where two rooms meet, both hold the wall between them: the same faces, each with its own light. The game shows the
   copy of the room it draws first (the same list slot: first in = on top). Here rounding chose, per pixel and per frame: the
   GTE rounds the place of each room to whole units. So: the place without rounding (Reptar: exact_mat in hooks.c), and each further
   room of a view 1/4096 of its distance further away. All of the matrix is scaled, so nothing moves on the screen.
   RUGRATS_ROOMTWINS=0 = off */
int gte_exact(const double r[9], const double t[3]);
static float room_twins(void) {
    static int on = -1, n;
    static uint32_t frame, cam, at;
    if (on < 0) { const char *e = getenv("RUGRATS_ROOMTWINS"); on = e ? atoi(e) != 0 : 1; }
    if (!on) return 1;
    const uint32_t c = GAME_ROOM_CAM, a = GAME_ROOM_AT;
    if (frame != present_count || cam != c) { frame = present_count; cam = c; at = a; n = 0; }
    else if (at != a) { at = a; n++; }
    double r[9], t[3] = { 0, 0, 0 };
    for (int i = 0; i < 9; i++) {
        r[i] = (int16_t)mem_r16(c + 0x20 + 2 * (uint32_t)i);
        t[i / 3] += r[i] * (int32_t)(mem_r32(a + 4 * (uint32_t)(i % 3)) - mem_r32(c + 0x14 + 4 * (uint32_t)(i % 3))) / 4096;
    }
    gte_exact(r, t);   /* (refused if it is not the transform in the GTE) */
    return 1 + (float)n / 4096;
}
#endif
static int room_native(void) {    /* 1 = done; args as 80010e14: a0 piece, a1 ordering table, a2 draw parameters, a3 its bits in use */
    const uint32_t sec = cpu.r[4], par = cpu.r[6];
    if (!opt.native_rooms || cpu.r[31] != GAME_ROOM_RA || !sec || !opt.depthfix || !gpu_hw_on() || !hw_room_on()) return 0;
    const int nv = (int16_t)mem_r16(sec + 0x14);
    const uint32_t faces = sec + mem_r32(sec + 0x18), tex = mem_r32(par + GAME_PAR + 0x58);
    if (nv <= 0 || nv > 256 || mem_r32(sec + 0x18) != 0x1cu + 12u * (uint32_t)nv) return 0;
    /* the brightness byte of each vertex, added once and cleared, as the original does */
    uint64_t sum = nroom_mix(tex, (uint32_t)nv);
    uint32_t bright[256];
    int lit = 0;
    for (int i = 0; i < nv; i++) {
        const uint32_t a = sec + 0x1c + 12 * (uint32_t)i;
        uint32_t c = mem_r32(a + 8);
        bright[i] = c;
        if (c >> 24) {
            const uint32_t d = c >> 24;
            uint32_t o = 0;
            for (int k = 0; k < 24; k += 8) { const uint32_t s = (c >> k & 255) + d; o |= (s > 255 ? 255 : s) << k; }
            mem_w32(a + 8, o); c = o; lit = 1;
        }
        sum = nroom_mix(nroom_mix(nroom_mix(sum, mem_r32(a)), mem_r32(a + 4)), c);
    }
    uint32_t p = faces;
    int total = 0;
    for (;;) {
        const uint32_t h = mem_r32(p), type = h & 0xffff, cnt = h >> 16;
        if (type == 0xff) break;
        if ((type != 96 && type != 97) || (total += (int)cnt) > 4096) { if (lit) for (int i = 0; i < nv; i++) mem_w32(sec + 0x24 + 12 * (uint32_t)i, bright[i]); return 0; }
        sum = nroom_mix(sum, h); p += 4;
        for (uint32_t f = 0; f < cnt; f++, p += 8) {
            const uint32_t t = tex + 12 * (uint32_t)mem_r16(p + 4);
            sum = nroom_mix(nroom_mix(sum, mem_r32(p)), mem_r32(p + 4));
            uint32_t tw[3] = { mem_r32(t), mem_r32(t + 4), mem_r32(t + 8) };
            if (!room_tex(par, tw)) tw[0] = ~0u;
            sum = nroom_mix(nroom_mix(nroom_mix(sum, tw[0]), tw[1]), tw[2]);
        }
    }
    int id = -1;
    for (uint32_t h = (sec * 2654435761u) >> 21, i = 0; i < 64 && id < 0; i++) {
        const uint32_t k = (h + i) & (NROOM_N - 1);
        if (nroom[k].addr == sec) id = (int)k;
        else if (!nroom[k].addr) { nroom[k].addr = sec; nroom[k].state = 0; id = (int)k; }
    }
    if (id < 0) { id = (int)((sec * 2654435761u) >> 21); nroom[id].addr = sec; nroom[id].state = 0; }   /* full: take one over */
    if ((!nroom[id].state || nroom[id].sum != sum)) {
        nroom[id].sum = sum;
        nroom[id].state = nroom_build(id, sec, tex, par) ? 1 : -1;
        if (nroom[id].state < 0) rt_logf("native rooms: piece %08x (%d vertices, %d faces) left to the game\n", sec, nv, total);
    }
    if (nroom[id].state < 0) {
        if (lit) for (int i = 0; i < nv; i++) mem_w32(sec + 0x24 + 12 * (uint32_t)i, bright[i]);   /* the game adds it itself */
        return 0;
    }
    gte_world_n += (uint32_t)nv;   /* still a frame that shows the 3D world (hw.c layer_note): else no object is depth tested */
    double ox, oy, h, w, r[9], t[3];
    float m[12];
#ifdef GAME_ROOM_AT
    const float further = room_twins();
#endif
    gte_proj_params(&ox, &oy, &h, &w); gte_cam(r, t);
    for (int j = 0; j < 4; j++) {
        const double x = j < 3 ? r[j] / 4096 : t[0], y = j < 3 ? r[3 + j] / 4096 : t[1], z = j < 3 ? r[6 + j] / 4096 : t[2];
        m[j] = (float)(h * w * x + ox * z); m[4 + j] = (float)(h * y + oy * z); m[8 + j] = (float)z;
    }
#ifdef GAME_ROOM_AT
    for (int j = 0; j < 12; j++) m[j] *= further;
#endif
    room_packet(id, m, gte_backface_frame == present_count, nroom[id].rd);
    return 1;
}
/* Native objects (with native rooms): a far, opaque prop of the room lists (80033a10) is drawn the same way: its model goes to
   the GPU once, each object that shows it is one empty packet with its transform. It is painted right after the rooms,
   sorted against them and other native objects by the exact depth buffer, and writes the room depth, so everything the game
   still sends as polygons (characters, near props, glass) is tested against it as against a wall. The game's own checks
   (distance, 80031834) came before. Characters too (8003205c): each bone has a rigid model of its own. Left to the game:
   polygons that belong to no model (loose_link).
   RUGRATS_NATIVEOBJ: 0 = off, 1 = all, more = only props at least that many camera units away. Faces: hooks.c pair_panel; colours at model + 0x18. */
enum { NOBJ_FIRST = 2048, NOBJ_N = HW_ROOMS - NOBJ_FIRST, NOBJ_FACES = 1024, NOBJ_OUT = -1 };   /* NOBJ_OUT: a clockwise face's (a - b) x (c - b) points into the model (y down, z away) */
static struct { uint32_t addr, mod, frame; uint64_t sum; int state, nv, r, rd[4], semi, solid, builds, layers, nt, nf; uint16_t *tri; uint8_t held; } nobj[NOBJ_N];   /* state: as nroom; r: furthest vertex; tri: face * 2 + half of each solid triangle, nf front ones of nt */
static int nobj_size(int type) { return type == 0x34 || type == 0x24 || type == 0x3c || type == 0x2c ? 0x18 : type == 0x30 || type == 0x20 || type == 0x28 || type == 0x38 ? 0x0c : 0; }
static double nobj_cross(const double a[2], const double b[2], const double c[2]) { return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]); }
static int nobj_flat(const HwRoomVert *A, const HwRoomVert *B) {   /* two triangles on one plane, facing the same way, that overlap */
    double p[2][3][3], n[2][3];
    for (int t = 0; t < 2; t++) {
        const HwRoomVert *q = t ? B : A;
        for (int i = 0; i < 3; i++) { p[t][i][0] = q[i].x; p[t][i][1] = q[i].y; p[t][i][2] = q[i].z; }
        double e[2][3];
        for (int c = 0; c < 3; c++) { e[0][c] = p[t][1][c] - p[t][0][c]; e[1][c] = p[t][2][c] - p[t][0][c]; }
        for (int c = 0; c < 3; c++) n[t][c] = e[0][(c + 1) % 3] * e[1][(c + 2) % 3] - e[0][(c + 2) % 3] * e[1][(c + 1) % 3];
        const double l = sqrt(n[t][0] * n[t][0] + n[t][1] * n[t][1] + n[t][2] * n[t][2]);
        if (l < 1) return 0;
        for (int c = 0; c < 3; c++) n[t][c] /= l;
    }
    if (n[0][0] * n[1][0] + n[0][1] * n[1][1] + n[0][2] * n[1][2] < 0.999) return 0;
    for (int i = 0; i < 3; i++) {
        double d = 0;
        for (int c = 0; c < 3; c++) d += n[0][c] * (p[1][i][c] - p[0][0][c]);
        if (fabs(d) > 2) return 0;
    }
    int ax = 0;
    for (int c = 1; c < 3; c++) if (fabs(n[0][c]) > fabs(n[0][ax])) ax = c;
    double q[2][3][2];
    for (int t = 0; t < 2; t++) for (int i = 0; i < 3; i++) { q[t][i][0] = p[t][i][(ax + 1) % 3]; q[t][i][1] = p[t][i][(ax + 2) % 3]; }
    for (int t = 0; t < 2; t++) {   /* an edge with the other triangle (but for 2 units) outside: apart */
        const double s = nobj_cross(q[t][0], q[t][1], q[t][2]) < 0 ? -1 : 1;
        for (int i = 0; i < 3; i++) {
            const double *a = q[t][i], *b = q[t][(i + 1) % 3], len = hypot(b[0] - a[0], b[1] - a[1]);
            int out = 1;
            for (int j = 0; j < 3 && out; j++) out = s * nobj_cross(a, b, q[!t][j]) <= 2 * len;
            if (out) return 0;
        }
    }
    return 1;
}
/* Details painted onto a model (eyes, badges, stripes) are faces in the plane of the face below. The game orders them by the
   face flags 8 (one step nearer) and 0x10 (one step further, 800104b4), else by chance of their average depth. Here each such
   face is lifted off the one below by 3 units: on top is the flagged one, else the smaller, else the first in the model.
   twice: both sides of the face are in the list; its size counts once (DiDi's eyes are the same triangles as her green glasses,
   but two-sided: counted double they went under). */
static double nobj_area(const HwRoomVert *q) {
    const double a[3] = { q[1].x - q[0].x, q[1].y - q[0].y, q[1].z - q[0].z }, b[3] = { q[2].x - q[0].x, q[2].y - q[0].y, q[2].z - q[0].z };
    const double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    return sqrt(x * x + y * y + z * z);
}
static int nobj_under(int a, int b, const int8_t *pri, const double *ar) {   /* face a lies under face b */
    if (pri[a] != pri[b]) return pri[a] < pri[b];
    if (fabs(ar[a] - ar[b]) > 0.02 * (ar[a] + ar[b])) return ar[a] > ar[b];
    return a > b;
}
static int nobj_layers(HwRoomVert *v, int n, const int *own, int faces, const int8_t *pri, const uint8_t *twice) {
    static double ar[NOBJ_FACES];
    static uint8_t lay[NOBJ_FACES];
    static struct { int a, b; } pr[8192];   /* a under b */
    int np = 0, top = 0;
    memset(ar, 0, (size_t)faces * sizeof *ar); memset(lay, 0, (size_t)faces);
    for (int i = 0; i < n; i += 3) ar[own[i / 3]] += nobj_area(v + i) / (1 + twice[own[i / 3]]);
    static float nm[NOBJ_FACES * 4][3];   /* directions first: nearly all pairs end there */
    for (int i = 0; i < n; i += 3) {
        const HwRoomVert *q = v + i;
        const double a[3] = { q[1].x - q[0].x, q[1].y - q[0].y, q[1].z - q[0].z }, b[3] = { q[2].x - q[0].x, q[2].y - q[0].y, q[2].z - q[0].z };
        const double c[3] = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }, d = sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        for (int j = 0; j < 3; j++) nm[i / 3][j] = d < 1 ? 0 : (float)(c[j] / d);
    }
    for (int a = 0; a < n; a += 3) for (int b = a + 3; b < n; b += 3) {
        const float *na = nm[a / 3], *nb = nm[b / 3];
        if (na[0] * nb[0] + na[1] * nb[1] + na[2] * nb[2] < 0.998f) continue;
        const int fa = own[a / 3], fb = own[b / 3];
        if (fa == fb || np >= 8192 || !nobj_flat(v + a, v + b)) continue;
        const int u = nobj_under(fa, fb, pri, ar);
        pr[np].a = u ? fa : fb; pr[np++].b = u ? fb : fa;
    }
    for (int ch = np > 0, it = 0; ch && it < 16; it++) {
        ch = 0;
        for (int i = 0; i < np; i++) if (lay[pr[i].b] <= lay[pr[i].a] && lay[pr[i].a] < 15) { lay[pr[i].b] = lay[pr[i].a] + 1; ch = 1; if (lay[pr[i].b] > top) top = lay[pr[i].b]; }
    }
    if (top) for (int i = 0; i < n; i += 3) {
        const double l = 3.0 * lay[own[i / 3]];
        HwRoomVert *q = v + i;
        const double a[3] = { q[1].x - q[0].x, q[1].y - q[0].y, q[1].z - q[0].z }, b[3] = { q[2].x - q[0].x, q[2].y - q[0].y, q[2].z - q[0].z };
        const double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0], d = sqrt(x * x + y * y + z * z);
        if (!l || d < 1) continue;
        for (int j = 0; j < 3; j++) { q[j].x += (float)(l * x / d * NOBJ_OUT); q[j].y += (float)(l * y / d * NOBJ_OUT); q[j].z += (float)(l * z / d * NOBJ_OUT); }
    }
    return top;
}
/* Rooms have such faces too (Studio Tour: planks on the wall of the barn, both exactly in one plane: they cut through each other).
   Colours change often (lamps), the shape does not: a piece without any is looked through once. RUGRATS_ROOMLAYERS=0 = off */
static void room_layers(int id, HwRoomVert *v, int n, const int *own, int faces, const uint8_t *twice) {
    static int on = -1;
    static uint64_t none[NROOM_N];   /* the shape that had none */
    static const int8_t pri[NOBJ_FACES];
    if (on < 0) { const char *e = getenv("RUGRATS_ROOMLAYERS"); on = e ? atoi(e) != 0 : 1; }
    if (!on || faces > NOBJ_FACES || n > NOBJ_FACES * 4 * 3) return;
    uint64_t h = nroom_mix(1, (uint32_t)n);
    for (int i = 0; i < n; i++) h = nroom_mix(nroom_mix(h, (uint32_t)(int32_t)v[i].x << 16 | ((uint32_t)(int32_t)v[i].y & 0xffff)), (uint32_t)(int32_t)v[i].z);
    if (none[id] == h) return;
    if (!nobj_layers(v, n, own, faces, pri, twice)) none[id] = h;
}
static int glass_native(void) {   /* see-through faces too (RUGRATS_NATIVEGLASS=0: the game draws them) */
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVEGLASS"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
/* The game can turn a whole model see-through as it draws it: +0x48 of the draw parameters goes into the code of its textured faces
   (0x02000000), +0x4c into their page (0x200000 = blend mode bits). mod: 4 = the first, 0..3 = the bits of the second */
static int nobj_glass(uint32_t fl, int tex, uint32_t mod) { return fl & 0x80 || tex && mod & 4; }
static const char *nobj_build(int k, uint32_t m, uint32_t par) {   /* NULL = on the GPU, else why not */
    static HwRoomVert fr[NOBJ_FACES * 12 + NOBJ_FACES * 12 + NOBJ_FACES * 6], bk[NOBJ_FACES * 12], gl[NOBJ_FACES * 6];
    static int own[NOBJ_FACES * 6], gown[NOBJ_FACES * 2];
    static uint16_t half[2][NOBJ_FACES * 4];   /* nobj[].tri: front, back */
    static int8_t pri[NOBJ_FACES];
    static uint8_t twice[NOBJ_FACES];
    nobj[k].semi = 0;
    const uint32_t tint = OBJ_TINT(par); (void)par; (void)tint;
    const uint32_t vt = mem_r32(m + 0x14), ct = mem_r32(m + 0x18);
    int n = 0, nb = 0, ng = 0, face = 0, *rd = nobj[k].rd;
    rd[0] = 1024; rd[1] = 512; rd[2] = rd[3] = -1;
    double rr = 0;
    for (int i = 0; i < nobj[k].nv; i++) {
        double d = 0;
        for (uint32_t c = 0; c < 6; c += 2) { const double v = (int16_t)mem_r16(vt + 8 * (uint32_t)i + c); d += v * v; }
        if (d > rr) rr = d;
    }
    nobj[k].r = (int)sqrt(rr) + 1;
    for (uint32_t p = mem_r32(m + 0x1c);;) {
        const uint32_t h = mem_r32(p);
        const int type = (int)(h & 0xffff), cnt = (int)(h >> 16), sz = nobj_size(type);
        if (type == 0xff) break;
        const int c = type & 8 ? 4 : 3, tex = type & 4, gour = type & 16;
        p += 4;
        for (int f = 0; f < cnt; f++, p += (uint32_t)sz, face++) {
            const uint32_t fl = mem_r32(p), ix = mem_r32(p + 4), col = mem_r32(p + 8);
            pri[face] = fl & 0x10 ? -1 : fl & 8 ? 1 : 0;
            const int glass = nobj_glass(fl, tex, nobj[k].mod);
            twice[face] = !glass && fl & 1;
            if (glass) { nobj[k].semi = 1; pri[face] += 3; if (!glass_native()) continue; }   /* those lie on top of solid ones in their plane */
            HwRoomVert v[4] = { 0 };
            uint32_t uv[4] = { 0 }, cl = 0, pg = 0, lo[2] = { 255, 255 }, hi[2] = { 0, 0 };
            if (tex) {
                uint32_t tw[3] = { mem_r32(p + 12), mem_r32(p + 16), mem_r32(p + 20) };
                if (!obj_tex(par, fl, tw)) continue;
                const uint32_t t0 = tw[0], t1 = tw[1], t2 = tw[2];
                uv[0] = t0 & 0xffff; uv[1] = t1 & 0xffff; uv[2] = t2 & 0xffff; uv[3] = t2 >> 16; cl = t0 >> 16; pg = t1 >> 16;
            }
            const uint32_t depth = (pg >> 7 & 3) > 2 ? 2 : pg >> 7 & 3;
            const int cx = (int)(cl & 63) * 16, cy = (int)(cl >> 6 & 511), tx = (int)(pg & 15) * 64, ty = (int)(pg >> 4 & 1) * 256;
            for (int j = 0; j < c; j++) {
                const uint32_t i = ix >> (8 * j) & 255, a = vt + 8 * i, rgb = obj_tint(gour ? mem_r32(ct + 4 * (col >> (8 * j) & 255)) : col, type == 0x34 ? 0 : tint);   /* (the game forgot 0x34) */
                if ((int)i >= nobj[k].nv) return "bad vertex number";
                const uint32_t u = uv[j] & 255, w = uv[j] >> 8;
                v[j].x = (int16_t)mem_r16(a); v[j].y = (int16_t)mem_r16(a + 2); v[j].z = (int16_t)mem_r16(a + 4);
                v[j].r = (float)(rgb & 255); v[j].g = (float)(rgb >> 8 & 255); v[j].b = (float)(rgb >> 16 & 255);
                v[j].u = (float)u; v[j].v = (float)w;
                if (u < lo[0]) lo[0] = u; if (u > hi[0]) hi[0] = u;
                if (w < lo[1]) lo[1] = w; if (w > hi[1]) hi[1] = w;
            }
            for (int j = 0; j < c; j++) {
                v[j].a[0] = tex ? (uint32_t)cx | (uint32_t)cy << 16 : 0; v[j].a[1] = tex ? (uint32_t)(tx / 64) | (uint32_t)(ty / 256) << 4 : 0;
                v[j].a[2] = (tex ? depth | HWF_TEX : 0) | (glass ? HWF_SEMI | (tex ? pg | nobj[k].mod << 5 : fl) & 0x60u : 0); v[j].a[3] = tex ? lo[0] | lo[1] << 8 | hi[0] << 16 | hi[1] << 24 : 0;
            }
            if (tex) {
                const int x1 = tx + (depth == 0 ? 64 : depth == 1 ? 128 : 256) - 1, c1 = cx + (depth == 0 ? 16 : 256) - 1;
                if (tx < rd[0]) rd[0] = tx; if (ty < rd[1]) rd[1] = ty; if (x1 > rd[2]) rd[2] = x1; if (ty + 255 > rd[3]) rd[3] = ty + 255;
                if (depth < 2) { if (cx < rd[0]) rd[0] = cx; if (cy < rd[1]) rd[1] = cy; if (c1 > rd[2]) rd[2] = c1; if (cy > rd[3]) rd[3] = cy; }
            }
            static const uint8_t ord[2][6] = { { 0, 1, 2, 1, 3, 2 }, { 0, 2, 1, 1, 2, 3 } };
            if (glass) {   /* one side; which way round and in what order: obj_glass */
                for (int j = 0; j < (c == 4 ? 6 : 3); j++) { gown[ng / 3] = face; gl[ng++] = v[ord[0][j]]; }
                continue;
            }
            /* a bent quad: the game looks at its first triangle only, and draws or drops both */
            float pl[4] = { 0 };
            if (c == 4 && !(fl & 1)) {
                double e[3][3], a[3], b[3];
                for (int j = 0; j < 3; j++) { e[j][0] = v[j + 1].x - v[0].x; e[j][1] = v[j + 1].y - v[0].y; e[j][2] = v[j + 1].z - v[0].z; }
                for (int j = 0; j < 3; j++) {
                    const int x = (j + 1) % 3, y = (j + 2) % 3;
                    a[j] = e[0][x] * e[1][y] - e[0][y] * e[1][x];
                    b[j] = (e[2][x] - e[0][x]) * (e[1][y] - e[0][y]) - (e[2][y] - e[0][y]) * (e[1][x] - e[0][x]);
                }
                const double la = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), lb = sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
                if (la >= 1 && lb >= 1 && a[0] * b[0] + a[1] * b[1] + a[2] * b[2] < 0.995 * la * lb) {
                    for (int j = 0; j < 3; j++) pl[j] = (float)(a[j] / la);
                    pl[3] = -(pl[0] * v[0].x + pl[1] * v[0].y + pl[2] * v[0].z);
                }
            }
            if (pl[0] != 0 || pl[1] != 0 || pl[2] != 0) {
                twice[face] = 1;
                for (int s = 0; s < 2; s++) for (int j = 0; j < 12; j++) {
                    HwRoomVert q = v[ord[j / 6][j % 6]];
                    for (int x = 0; x < 4; x++) q.pl[x] = s ? -pl[x] : pl[x];
                    half[s][(s ? nb : n) / 3] = (uint16_t)(face * 2 + j % 6 / 3);
                    if (s) bk[nb++] = q; else { own[n / 3] = face; fr[n++] = q; }
                }
                continue;
            }
            for (int s = 0; s < 2; s++) for (int j = 0; j < (c == 4 ? 6 : 3); j++) {
                if (!s || fl & 1) { half[0][n / 3] = (uint16_t)(face * 2 + j / 3); own[n / 3] = face; fr[n++] = v[ord[s][j]]; }
                else { half[1][nb / 3] = (uint16_t)(face * 2 + j / 3); bk[nb++] = v[ord[s][j]]; }
            }
        }
    }
    if (!n && !ng) return "no faces";
    memcpy(fr + n, gl, (size_t)ng * sizeof *gl);   /* (after the solid ones while the layers are worked out) */
    for (int i = 0; i < ng / 3; i++) own[n / 3 + i] = gown[i];
    /* on every change (models that move or are made anew keep their order too); only huge ones that keep changing are left out */
    if (n + ng <= 512 * 3 || nobj[k].builds < 8) { nobj[k].builds++; nobj[k].layers = nobj_layers(fr, n + ng, own, face, pri, twice); }
    if (rd[2] < 0) rd[0] = rd[1] = rd[2] = rd[3] = 0;
    memmove(fr + n + nb, fr + n, (size_t)ng * sizeof *gl);
    memcpy(fr + n, bk, (size_t)nb * sizeof *bk);
    nobj[k].solid = n > 0;
    nobj[k].nf = n / 3; nobj[k].nt = (n + nb) / 3;
    free(nobj[k].tri);
    if (!(nobj[k].tri = malloc((size_t)(nobj[k].nt + 1) * sizeof *nobj[k].tri))) return "no memory";
    memcpy(nobj[k].tri, half[0], (size_t)n / 3 * sizeof *nobj[k].tri);
    memcpy(nobj[k].tri + n / 3, half[1], (size_t)nb / 3 * sizeof *nobj[k].tri);
    return hw_room_set(NOBJ_FIRST + k, fr, n + nb, nb, ng) ? NULL : "no buffer";
}
static int near_pass;              /* (below) object at the lens the game never drew this close: its rules for single faces */
static int near_hide;              /* (below) and the camera is inside it: not drawn at all */
static int semi_only;              /* the game draws only the see-through faces of this model */
static int nr_clip(double (*in)[3], int n, double (*out)[3], double a0, double a1, double a2);
/* A triangle over the PS1's size limit (1023 x 511) that would fill much of the view: the PS1 GPU drops those, and at the
   camera that is what keeps a cupboard or bench beside it from covering everything (Stu's workshop from below). Such an
   object stays with the game this frame. Smaller ones are drawn: the lamp post at the edge of the wide view in Reptar 2010,
   which the limit hid. RUGRATS_NATIVEBLOCK = the part of the view in percent (default 20, 0 = never); once left to the game, an
   object comes back under 2/5 of that (was: held), so a turning camera does not flip it to and fro. */
static int nobj_blocks(uint32_t m, int nv, const double r[9], const double t[3], double ox, double oy, double h, double w, int was) {
    static int lim = -1;
    static double P[256][3];
    if (lim < 0) { const char *e = getenv("RUGRATS_NATIVEBLOCK"); lim = e ? atoi(e) : 20; }
    if (!lim || nv > 256) return 0;
    const uint32_t vt = mem_r32(m + 0x14);
    for (int i = 0; i < nv; i++) {
        const double x = (int16_t)mem_r16(vt + 8 * (uint32_t)i), y = (int16_t)mem_r16(vt + 8 * (uint32_t)i + 2), z = (int16_t)mem_r16(vt + 8 * (uint32_t)i + 4);
        for (int j = 0; j < 3; j++) P[i][j] = (r[3 * j] * x + r[3 * j + 1] * y + r[3 * j + 2] * z) / 4096 + t[j];
    }
    for (uint32_t p = mem_r32(m + 0x1c);;) {
        const uint32_t g = mem_r32(p);
        const int type = (int)(g & 0xffff), cnt = (int)(g >> 16), sz = nobj_size(type);
        if (type == 0xff || !sz) return 0;
        p += 4;
        for (int f = 0; f < cnt; f++, p += (uint32_t)sz) {
            const uint32_t fl = mem_r32(p), ix = mem_r32(p + 4);
            if (fl & 0x80) continue;
            for (int q = 0; q < (type & 8 ? 2 : 1); q++) {
                static const uint8_t ord[2][3] = { { 0, 1, 2 }, { 1, 3, 2 } };
                double a[12][3], b[12][3], x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
                int n = 3, lens = 0;
                for (int j = 0; j < 3; j++) {
                    memcpy(a[j], P[ix >> (8 * ord[q][j]) & 255], sizeof a[j]);
                    if (a[j][2] < 16) { lens = 1; continue; }
                    const double x = h * w * a[j][0] / a[j][2], y = h * a[j][1] / a[j][2];
                    if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y;
                }
                if (!lens && x1 - x0 <= 1023 && y1 - y0 <= 511) continue;
                if (!(fl & 1)) {
                    const double *A = a[0], *B = a[1], *C = a[2];
                    if (A[0] * (B[1] * C[2] - B[2] * C[1]) - A[1] * (B[0] * C[2] - B[2] * C[0]) + A[2] * (B[0] * C[1] - B[1] * C[0]) <= 0) continue;
                }
                n = nr_clip(a, n, b, 0, 0, 1);  for (int j = 0; j < n; j++) b[j][2] -= 16;
                n = nr_clip(b, n, a, 0, 0, 1);  for (int j = 0; j < n; j++) a[j][2] += 16;
                n = nr_clip(a, n, b, h * w, 0, ox + 256);   n = nr_clip(b, n, a, -h * w, 0, 256 - ox);
                n = nr_clip(a, n, b, 0, h, oy + 120);       n = nr_clip(b, n, a, 0, -h, 120 - oy);
                double area = 0;
                for (int j = 0; j < n; j++) {
                    const double *A = a[j], *B = a[(j + 1) % n];
                    if (A[2] > 0 && B[2] > 0) area += (A[0] * B[1] - B[0] * A[1]) * h * h * w / (A[2] * B[2]) / 2;
                }
                if ((area < 0 ? -area : area) * 100 > (was ? 0.4 : 1) * lim * 512.0 * 240) return 1;
            }
        }
    }
}
/* Which faces of an object at the camera are drawn, by the game's rules (near_face, gpu.c clamp_draw). A bit per half of each face
   in nobj_drop: 1, 2 = left out. near: it was let through the near cull (near_pass): a face with a corner nearer than 48 or pinned
   at the GTE's screen limit is left out, all of them once the camera is inside (near_hide; the counts for that go on). big: it
   would fill much of the view (nobj_blocks): a triangle over the PS1's size limit is left out if it covers the middle of the view,
   where the player stands, or has a corner nearer than 1000 with none pinned. cut: a cutscene runs (shots framed on the PS1) and the
   object reaches behind the camera: of a face with a corner back there and none pinned, every triangle over the size limit is left
   out, as on the PS1 (Toy Palace intro, first shot: a blue slab over Tommy; the same rule as behind_un in gpu.c,
   RUGRATS_BEHINDOBJ=1 = off). With a pinned one the rules of big stand (the blue box at the left edge of that shot).
   Returns 1 when something is left out. */
static uint8_t nobj_drop[NOBJ_FACES];
static void near_count(int lens, int kept);
static int nobj_middle(const double *A, const double *B, const double *C, double ox, double oy, double h, double w) {   /* the triangle covers the view centre or 60 lines below it */
    for (int c = 0; c < 2; c++) {
        const double d[3] = { -ox / (h * w), (60 * c - oy) / h, 1 };
        double s[3], sum = 0;
        for (int e = 0; e < 3; e++) {
            const double *a = e == 0 ? A : e == 1 ? B : C, *b = e == 0 ? B : e == 1 ? C : A;
            s[e] = d[0] * (a[1] * b[2] - a[2] * b[1]) + d[1] * (a[2] * b[0] - a[0] * b[2]) + d[2] * (a[0] * b[1] - a[1] * b[0]);
            sum += s[e];
        }
        if (!((s[0] >= 0 && s[1] >= 0 && s[2] >= 0) || (s[0] <= 0 && s[1] <= 0 && s[2] <= 0)) || sum == 0) continue;
        if ((s[0] * C[2] + s[1] * A[2] + s[2] * B[2]) / sum > 0) return 1;   /* in front of the camera */
    }
    return 0;
}
static int nobj_pick(uint32_t m, const double r[9], const double t[3], double ox, double oy, double h, double w, int near, int big, int cut) {
    const uint32_t vt = mem_r32(m + 0x14);
    int any = 0, face = 0, nl = 0, nk = 0;
    for (uint32_t p = mem_r32(m + 0x1c);;) {
        const uint32_t g = mem_r32(p);
        const int type = (int)(g & 0xffff), cnt = (int)(g >> 16), sz = nobj_size(type), nv = type & 8 ? 4 : 3;
        if (type == 0xff || !sz) break;
        p += 4;
        for (int f = 0; f < cnt && face < NOBJ_FACES; f++, p += (uint32_t)sz, face++) {
            const uint32_t ix = mem_r32(p + 4);
            double P[4][3];
            int sx[4], sy[4], pin[4], lens = 0, pins = 0, close = 0, behind = 0, limit = 0;
            for (int i = 0; i < nv; i++) {
                const uint32_t v = vt + 8 * (ix >> (8 * i) & 255);
                const double x = (int16_t)mem_r16(v), y = (int16_t)mem_r16(v + 2), z = (int16_t)mem_r16(v + 4);
                for (int j = 0; j < 3; j++) P[i][j] = (r[3 * j] * x + r[3 * j + 1] * y + r[3 * j + 2] * z) / 4096 + t[j];
                const double q = P[i][2] * 2 > h ? h / P[i][2] : 131071 / 65536.0;   /* the GTE's division stops at 2 */
                const double X = floor(P[i][0] * w * q + ox), Y = floor(P[i][1] * q + oy);
                sx[i] = X < -1024 ? -1024 : X > 1023 ? 1023 : (int)X; sy[i] = Y < -1024 ? -1024 : Y > 1023 ? 1023 : (int)Y;
                pin[i] = sx[i] <= -1024 || sx[i] >= 1023 || sy[i] <= -1024 || sy[i] >= 1023; limit |= pin[i];
                pin[i] |= P[i][2] < 1;
                pins |= pin[i]; lens |= pin[i] || P[i][2] < 48; close |= P[i][2] < 1000; behind |= P[i][2] < 1;
            }
            const int gone = cut && behind && !limit;
            int d = 0;
            if (near) {
                if (mem_r32(p) & 1 || (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]) > 0) { if (lens) nl++; else nk++; }
                if (lens || near_hide) d = 3;
            }
            for (int s = 0; (big || gone) && s < nv - 2; s++) {
                int x0 = sx[s], x1 = x0, y0 = sy[s], y1 = y0;
                for (int j = s + 1; j < s + 3; j++) {
                    if (sx[j] < x0) x0 = sx[j]; if (sx[j] > x1) x1 = sx[j];
                    if (sy[j] < y0) y0 = sy[j]; if (sy[j] > y1) y1 = sy[j];
                }
                if (x1 - x0 <= 1023 && y1 - y0 <= 511) continue;
                if (gone) { d |= 1 << s; continue; }
                const int mid = nobj_middle(P[s], P[s + 1], P[s + 2], ox, oy, h, w);
                if (pins ? (pin[s] | pin[s + 1] | pin[s + 2]) && mid : close || mid) d |= 1 << s;
            }
            if (nv == 3 && d & 1) d = 3;
            nobj_drop[face] = (uint8_t)d;
            any |= d;
        }
    }
    if (near) near_count(nl, nk);
    return any != 0;
}
/* the faces of object k that nobj_pick kept, as a list for the GPU (HWR_PICK): the front ones, then the back ones */
static int nobj_list(int k, int back) {
    static uint16_t ix[NOBJ_FACES * 24];
    int c[2] = { 0, 0 }, o = 0;
    for (int i = 0; i < nobj[k].nt; i++) {
        const int b = i >= nobj[k].nf, x = nobj[k].tri[i];
        if (b && !back || nobj_drop[x >> 1] >> (x & 1) & 1) continue;
        for (int j = 0; j < 3; j++) ix[o++] = (uint16_t)(3 * i + j);
        c[b] += 3;
    }
    rp_ix = ix; rp_n = c[0]; rp_sub = c[1]; rp_e1 = 0;
    return o;
}
/* Models drawn with no depth class: ov_group = over everything else, sorted by a depth of their own (first person: the held toy, the
   egg basket; vm_top_draw), one number per item; ov_flat = one see-through panel at its place in the list (dark_panel, its depth at 1/4).
   nobj_twin: the same model address holding another shape in the same frame (the egg mounds, EB_HEAP) */
static int ov_group, ov_flat, nobj_twin;
/* The logo of the loading card (two objects, 8008e...: its shape and its letters) after a level's intro: the level is still drawn
   under the card, so the logo went in with the rooms and the card's white covered it. Drawn like a menu icon instead: at its own
   place in the list, by a depth of its own. RUGRATS_NATIVECARD=0 = off */
static int card_logo;
static int card_ra(uint32_t ra) {
#ifdef GAME_STUDIO
    (void)ra; return 0;
#else
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVECARD"); on = e ? atoi(e) != 0 : 1; }
    return on && (ra == 0x8008eb48u || ra == 0x8008edacu || ra == 0x8008ee58u || ra == 0x8008f050u);
#endif
}
/* The see-through faces of a model, back to front as the game's ordering table has them: by its key (average depth of the first
   three corners / 8, flags 8 and 0x10 one step nearer / further), at the same key the later face first. They go in as one packet
   at their average key, so other see-through things (shadows, sprites) keep their place before or behind them. */
static void obj_glass(int k, uint32_t m, const double r[9], const double t[3], const float mt[12], int two, int pick) {
    static double P[256][3];
    static struct { int key, i, v, c, sub, e1; } f[NOBJ_FACES], x;
    static uint16_t ix[NOBJ_FACES * 6];
    const uint32_t vt = mem_r32(m + 0x14);
    const int zsf = (int32_t)gte_read(61);
    for (int i = 0; i < nobj[k].nv; i++) {
        const double a = (int16_t)mem_r16(vt + 8 * (uint32_t)i), b = (int16_t)mem_r16(vt + 8 * (uint32_t)i + 2), c = (int16_t)mem_r16(vt + 8 * (uint32_t)i + 4);
        for (int j = 0; j < 3; j++) P[i][j] = (r[3 * j] * a + r[3 * j + 1] * b + r[3 * j + 2] * c) / 4096 + t[j];
    }
    int n = 0, v = 0, face = 0;
    double sum = 0;
    for (uint32_t p = mem_r32(m + 0x1c);;) {
        const uint32_t h = mem_r32(p);
        const int type = (int)(h & 0xffff), cnt = (int)(h >> 16), sz = nobj_size(type), c = type & 8 ? 6 : 3;
        if (type == 0xff || !sz) break;
        p += 4;
        for (int q = 0; q < cnt; q++, p += (uint32_t)sz, face++) {
            const uint32_t fl = mem_r32(p), i = mem_r32(p + 4);
            if (!nobj_glass(fl, type & 4, nobj[k].mod)) continue;
            const double *A = P[i & 255], *B = P[i >> 8 & 255], *C = P[i >> 16 & 255];
            const int d = pick ? nobj_drop[face] : 0, at = v + (d == 1 ? 3 : 0);
            v += c;
            if (d == 3) continue;
            if (!(fl & 1) && !gte_obj_backface &&
                A[0] * (B[1] * C[2] - B[2] * C[1]) - A[1] * (B[0] * C[2] - B[2] * C[0]) + A[2] * (B[0] * C[1] - B[1] * C[0]) <= 0) continue;
            const uint32_t mode = (type & 4 ? mem_r32(p + 16) >> 21 | nobj[k].mod : fl >> 5) & 3;
            int key = (int)((A[2] + B[2] + C[2]) * zsf / 4096) >> (ov_flat ? 5 : 3);
            key += fl & 0x10 ? 1 : fl & 8 ? -1 : 0;
            f[n].key = key < 0 ? 0 : key > ROOM_KEY - 1 ? ROOM_KEY - 1 : key;
            f[n].i = face; f[n].v = at; f[n].c = d ? 3 : c; f[n].sub = mode == 2; f[n].e1 = (int)mode | (type & 4 ? 0 : 4);
            sum += f[n++].key;
        }
    }
    if (!n) return;
    for (int i = 1; i < n; i++) {   /* a handful of faces, nearly in order */
        int j = i;
        x = f[i];
        for (; j > 0 && (f[j - 1].key < x.key || f[j - 1].key == x.key && f[j - 1].i < x.i); j--) f[j] = f[j - 1];
        f[j] = x;
    }
    int c[2] = { 0, 0 }, o = 0;
    for (int s = 0; s < 2; s++) for (int i = 0; i < n; i++) if (f[i].sub == s) for (int j = 0; j < f[i].c; j++) { ix[o++] = (uint16_t)(f[i].v + j); c[s]++; }
    rp_ix = ix; rp_n = c[0]; rp_sub = c[1]; rp_e1 = f[n - 1].e1;
    room_packet_at((int)(sum / n), NOBJ_FIRST + k, mt, two, nobj[k].rd);
    rp_n = rp_sub = 0;
}
int gpu_rooms_shown(void);
static int obj_native(void) {     /* 1 = done; 2 = but for the see-through faces; args as 80010000: a0 model, a1 ordering table, a2 draw parameters, a3 its bits in use */
    static int nearest = -1, lg, lens;
    const uint32_t m = cpu.r[4], par = cpu.r[6];
    if (nearest < 0) { const char *e = getenv("RUGRATS_NATIVEOBJ"); nearest = e ? atoi(e) : 1; lg = getenv("RUGRATS_NATIVEOBJLOG") != NULL; e = getenv("RUGRATS_NATIVENEAR"); lens = e ? atoi(e) != 0 : 1; }
    /* near_pass: beside the camera, where the game never drew it; the GPU clips its faces, so no rules for those are needed (RUGRATS_NATIVENEAR=0: the game's) */
    if (!opt.native_rooms || !nearest || gte_dcls != DCLS_OBJ && !ov_group && !ov_flat || near_pass && !lens || !m || !opt.depthfix || !gpu_hw_on() || !hw_room_on()) return 0;
    /* the posed parents in the hub (Grandpa, DiDi, Stu: 4093..4095, Stu's legs 4092) and Stu's crate (4091): by true depth; his
       legs count as a prop, like the crate they hang in front of, and keep a rule of their own (HWR_LOW). RUGRATS_NATIVEPOSED=0 = the game's */
    static int posed = -1;
    if (posed < 0) { const char *e = getenv("RUGRATS_NATIVEPOSED"); posed = e ? atoi(e) != 0 : 1; }
    if (!posed && gte_oid_fixed >= 4091u && gte_oid_fixed <= 4095u) return 0;
    const int bone = cpu.r[31] == GAME_BONE_RA, icon = cpu.r[31] == GAME_ICON_RA || (card_logo && gpu_rooms_shown());
    if (bone && nearest > 1) return 0;
    double ox, oy, h, w, r[9], t[3];
    gte_proj_params(&ox, &oy, &h, &w); gte_cam(r, t);
    const uint32_t m48 = mem_r32(par + GAME_PAR + 0x48), m4c = mem_r32(par + GAME_PAR + 0x4c), mod = (m48 ? 4u : 0) | (m4c >> 21 & 3) | (uint32_t)nobj_twin << 3 | OBJ_TINT(par) << 4;
    if (nearest > 1 && t[2] < nearest || (m48 | m4c) && !glass_native() || m48 & ~0x02000000u || m4c & ~0x600000u) {
        if (lg) rt_logf("f%u native objects: %08x left to the game: parameters %08x %08x\n", present_count, m, m48, m4c);
        return 0;
    }
    /* One slot per model and look (mod: Studio Tour's brightness too, any of 4096 steps, so a level with animals walking in and out
       of the shade fills the table in half a minute). None free among 64: the one longest out of use. Taking a fixed one gave
       pieces drawn in the same frame each other's shape (Tommy with a chick for a head) or brightness */
    int k = -1, old = -1;
    for (uint32_t i = 0, a = (m ^ mod * 0x9E3779B1u) * 2654435761u >> 21; i < 64 && k < 0; i++) {
        const int j = (int)((a + i) & (NOBJ_N - 1));
        if (nobj[j].addr == m && nobj[j].mod == mod) k = j;
        else if (!nobj[j].addr) { old = j; break; }
        else if (old < 0 || present_count - nobj[j].frame > present_count - nobj[old].frame) old = j;
    }
    if (k < 0) {
        k = old;
        if (lg && nobj[k].addr && present_count - nobj[k].frame < 4) rt_logf("f%u native objects: %08x takes a slot in use\n", present_count, m);
        nobj[k].addr = m; nobj[k].mod = mod; nobj[k].state = 0; nobj[k].builds = 0; nobj[k].held = 0; nobj[k].frame = present_count - 1;
    }
    if (nobj[k].frame != present_count || !nobj[k].state) {   /* its content, once per frame */
        const int nv = (int16_t)mem_r16(m + GAME_MODEL_NV);
        const uint32_t vt = mem_r32(m + 0x14), ct = mem_r32(m + 0x18);
        const char *bad = nv <= 0 || nv > 256 ? "vertex count" : NULL;
        uint64_t sum = nroom_mix(nroom_mix(vt, ct), (uint32_t)nv);
        int total = 0;
        for (int i = 0; i < nv && !bad; i++) sum = nroom_mix(nroom_mix(sum, mem_r32(vt + 8 * (uint32_t)i)), mem_r16(vt + 8 * (uint32_t)i + 4));
        for (uint32_t p = mem_r32(m + 0x1c); !bad;) {
            const uint32_t g = mem_r32(p);
            const int type = (int)(g & 0xffff), cnt = (int)(g >> 16), sz = nobj_size(type);
            if (type == 0xff) break;
            if (!sz || !cnt || (total += cnt) > NOBJ_FACES) { bad = "face group"; break; }
            sum = nroom_mix(sum, g); p += 4;
            for (int f = 0; f < cnt; f++) for (int j = 0; j < sz; j += 4, p += 4) {
                const uint32_t x = mem_r32(p);
#ifdef GAME_TEXMOVE
                if (j == 0 && x & 0x400 && type & 4) {
                    uint32_t tw[3] = { mem_r32(p + 12), mem_r32(p + 16), mem_r32(p + 20) };
                    if (!obj_tex(par, x, tw)) tw[0] = ~0u;
                    sum = nroom_mix(nroom_mix(nroom_mix(sum, tw[0]), tw[1]), tw[2]);
                }
#endif
                sum = nroom_mix(sum, x);
                if (j == 8 && type & 16) for (int c = 0; c < (type & 8 ? 4 : 3); c++) sum = nroom_mix(sum, mem_r32(ct + 4 * (x >> (8 * c) & 255)));
            }
        }
        nobj[k].frame = present_count;
        if (!nobj[k].state || nobj[k].sum != sum) {
            nobj[k].sum = sum; nobj[k].nv = nv;
            if (!bad) bad = nobj_build(k, m, par);
            nobj[k].state = bad ? -1 : 1;
            if (lg) rt_logf("native objects: model %08x, %d vertices, %d faces: %s\n", m, nv, total, bad ? bad : nobj[k].semi ? "on the GPU but for see-through faces" : nobj[k].layers ? "on the GPU with layers" : "on the GPU");
        }
    }
    if (nobj[k].state < 0 || nearest > 1 && t[2] - nobj[k].r < nearest) {
        if (lg && present_count % 100 == 0) rt_logf("f%u native objects: %08x left to the game: %s, z %.0f, radius %d\n", present_count, m, nobj[k].state < 0 ? "not a mesh we know" : "near", t[2], nobj[k].r);
        return 0;
    }
    /* The game drops each face whose average depth is past 16000 (80010174), so an object on that line had holes. Here it is
       drawn whole, or not at all once all of it is past the line */
    if ((t[2] - nobj[k].r) * 3 * (int32_t)gte_read(61) / 4096 >= GAME_FAR_OBJ) return 1;
    nobj[k].held = !ov_group && !ov_flat && t[2] - nobj[k].r < 2048 && nobj_blocks(m, nobj[k].nv, r, t, ox, oy, h, w, nobj[k].held);
    static int behind_obj = -1;
    if (behind_obj < 0) { const char *e = getenv("RUGRATS_BEHINDOBJ"); behind_obj = e ? atoi(e) != 0 : 0; }
    const int cut = !behind_obj && !ov_group && !ov_flat && t[2] - nobj[k].r < 1 && hooks_cutscene_running();
    const int pick = (near_pass || nobj[k].held || cut) && nobj_pick(m, r, t, ox, oy, h, w, near_pass, nobj[k].held, cut);
    if (lg && pick && present_count % 100 == 0) rt_logf("f%u native objects: %08x at the lens%s%s, some faces left out\n", present_count, m, near_pass && near_hide ? ", hidden" : "", nobj[k].held ? ", would fill the view" : cut ? ", cutscene" : "");
    float mt[12];
    for (int j = 0; j < 4; j++) {
        const double x = j < 3 ? r[j] / 4096 : t[0], y = j < 3 ? r[3 + j] / 4096 : t[1], z = j < 3 ? r[6 + j] / 4096 : t[2];
        mt[j] = (float)(h * w * x + ox * z); mt[4 + j] = (float)(h * y + oy * z); mt[8 + j] = (float)z;
    }
    if (lg && t[2] - nobj[k].r < 160 && present_count % 100 == 0) rt_logf("f%u native objects: at the lens: %08x, centre %.0f %.0f %.0f, radius %d, %s, seen by the game at %08x\n", present_count, m, t[0], t[1], t[2], nobj[k].r, bone ? "bone" : "prop", cpu.r[16]);
    const int two = ov_flat ? HWR_OBJ | HWR_FLAT : ov_group ? HWR_OBJ | HWR_ICON | ov_group << 16 | (gte_obj_backface ? HWR_BACK : 0) : HWR_OBJ | (gte_obj_backface ? HWR_BACK : 0) | (t[2] - nobj[k].r < 16384 ? HWR_NEAR : 0) | (bone && gte_oid_fixed != 4092u ? HWR_ACTOR : 0) |
                    (gte_oid_fixed == 4093u ? HWR_BODY : gte_oid_fixed == 4092u ? HWR_LOW : 0);
    const int solid = nobj[k].solid && (!pick || nobj_list(k, gte_obj_backface)), as = pick ? two | HWR_PICK : two;
    if (lg && present_count % 100 == 0) rt_logf("f%u native objects: drew %08x, list %08x, class %d, centre %.0f %.0f %.0f, caller %08x, solid %d\n", present_count, m, cpu.r[5], gte_dcls, t[0], t[1], t[2], cpu.r[31], nobj[k].solid);
    if (ov_group && solid) room_packet_at(ROOM_KEY, NOBJ_FIRST + k, mt, as, nobj[k].rd);   /* the item has an emptied list */
    else if ((icon || !gpu_rooms_shown()) && solid) {   /* a HUD or menu icon, or no rooms (title screen): at its own place among the 2D packets, a step behind its see-through faces */
        const int key = (int)(t[2] * 3 * (int32_t)gte_read(61) / 4096) / 8 + 1;
        room_packet_at(key < 1 ? 1 : key > ROOM_KEY - 1 ? ROOM_KEY - 1 : key, NOBJ_FIRST + k, mt, icon ? (as & ~HWR_NEAR) | HWR_ICON : as, nobj[k].rd);
    } else if (solid) room_packet(NOBJ_FIRST + k, mt, as, nobj[k].rd);
    rp_n = rp_sub = 0;
    if (nobj[k].semi && glass_native()) { obj_glass(k, m, r, t, mt, two, pick); return 1; }
    return 1 + nobj[k].semi;
}

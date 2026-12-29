/* Included by gte.c only, in place: uses its static state. */
/* The game's matrix routines (PsyQ library, the same in both games: 8009f2d8 / 8009f398 normalize, 8009f488 / 8009f598 matrix x matrix, 8009f724 matrix x
   long vector, 8009fbe8 / 8009fc38 / 8009fc64 x short vector, 8009fe18 rotate + translate) as plain arithmetic. The game's own rules use the results, so they are the same to the
   last bit: products cut to 1/4096, 16-bit limits. The rotation register is still set, code after them counts on it. Same time on
   the game's clock (4 a routine, 8 a GTE command).
   Native renderer: the bones of a character once more without rounding, for exact_mat (hooks.c).
   RUGRATS_MATMATH=0 = off, 2 = both and compare (log). RUGRATS_EXACTBONE=0 = the game's bones */
void f_8009f2d8(void); void f_8009f398(void); void f_8009f488(void); void f_8009f598(void); void f_8009f724(void); void f_8009fe18(void); void f_8004a5dc(void);
void f_8009f9c8(void); void f_8009fad8(void); void f_8009fbe8(void); void f_8009fc38(void); void f_8009fc64(void);
static int mm_mode(void) {
    static int m = -1;
    if (m < 0) { const char *e = getenv("RUGRATS_MATMATH"); m = e ? atoi(e) : 1; }
    return m;
}
static int16_t mm_s16(int64_t v) { return (int16_t)(v < -0x8000 ? -0x8000 : v > 0x7FFF ? 0x7FFF : v); }
static void mm_rot(uint32_t a) { for (uint32_t i = 0; i < 9; i++) RT[i / 3][i % 3] = (int16_t)mem_r16(a + 2 * i); }
static int64_t mm_dot(int i, const int16_t v[3]) { return (int64_t)RT[i][0] * v[0] + (int64_t)RT[i][1] * v[1] + (int64_t)RT[i][2] * v[2]; }

/* (r8, r9, r10) to length 1 (4096): 1 / root out of the game's table (Studio Tour's address in two parts: see dispenv.h) */
static void mm_norm(void) {
    uint32_t *r = cpu.r;
    const int16_t v[3] = { (int16_t)r[8], (int16_t)r[9], (int16_t)r[10] };
    r[12] = (uint32_t)(v[1] * v[1]); r[13] = (uint32_t)(v[2] * v[2]);
    r[2] = (uint32_t)(v[0] * v[0]) + r[12] + r[13];
    const uint32_t x = (int32_t)r[2] < 0 ? ~r[2] : r[2];
    uint32_t n = 0;
    while (n < 32 && !(x & 0x80000000u >> n)) n++;
    r[1] = 0xFFFFFFFEu; r[3] = n & ~1u;
    r[14] = (uint32_t)((int32_t)(31 - r[3]) >> 1);
    r[11] = r[3] - 24;
    if ((int32_t)r[11] < 0) { r[11] = 24 - r[3]; r[12] = (uint32_t)((int32_t)r[2] >> (r[11] & 31)); }
    else r[12] = r[2] << (r[11] & 31);
    r[12] = (r[12] - 64) << 1;
    r[13] = (uint32_t)(int32_t)(int16_t)mem_r16(GAME_AT(0x800BD584u, 0x80000000u + 0xC483Cu) + r[12]);
    for (int i = 0; i < 3; i++) r[8 + i] = (uint32_t)((int32_t)v[i] * (int16_t)r[13] >> (r[14] & 31));
    cpu.cycles += 24;
}
/* rows a0, a0 + 6: the third is their cross product, then the first anew; each to length 1 */
static void mm_ortho(void) {
    uint32_t *r = cpu.r, out[9];
    int16_t a[3], b[3]; int32_t c[3], d[3];
    for (uint32_t i = 0; i < 3; i++) { a[i] = (int16_t)mem_r16(r[4] + 2 * i); b[i] = (int16_t)mem_r16(r[4] + 6 + 2 * i); }
    for (int i = 0; i < 3; i++) { const int j = (i + 1) % 3, k = (i + 2) % 3; c[i] = (int32_t)(((int64_t)a[j] * b[k] - (int64_t)a[k] * b[j]) >> 12); }
    int16_t cs[3];
    for (int i = 0; i < 3; i++) cs[i] = mm_s16(c[i]);
    for (int i = 0; i < 3; i++) { const int j = (i + 1) % 3, k = (i + 2) % 3; d[i] = (int32_t)(((int64_t)b[j] * cs[k] - (int64_t)b[k] * cs[j]) >> 12); }
    const uint32_t r2 = gte_read(32), r6 = gte_read(36);
    (void)r2;
    for (int s = 0; s < 3; s++) {
        for (int i = 0; i < 3; i++) r[8 + i] = (uint32_t)(s == 0 ? d[i] : s == 1 ? b[i] : c[i]);
        mm_norm();
        for (int i = 0; i < 3; i++) out[s * 3 + i] = r[8 + i];
    }
    for (uint32_t i = 0; i < 9; i++) mem_w16(r[5] + 2 * i, (uint16_t)out[i]);
    r[6] = r6; r[7] = r[31]; r[15] = (uint32_t)c[0]; r[24] = (uint32_t)c[1]; r[25] = (uint32_t)c[2];
    cpu.cycles += 4 + 16;
}
/* a2 = a0 x a1, rotations only (move: and the translation) */
static void mm_mul(int move) {
    uint32_t *r = cpu.r;
    int16_t m[3][3]; int32_t t[3] = { 0, 0, 0 };
    mm_rot(r[4]);
    for (uint32_t c = 0; c < 3; c++) {
        const int16_t v[3] = { (int16_t)mem_r16(r[5] + 2 * c), (int16_t)mem_r16(r[5] + 6 + 2 * c), (int16_t)mem_r16(r[5] + 12 + 2 * c) };
        for (int i = 0; i < 3; i++) m[i][c] = mm_s16((int32_t)(mm_dot(i, v) >> 12));
    }
    if (move) {
        const int16_t v[3] = { (int16_t)mem_r16(r[5] + 0x14), (int16_t)mem_r16(r[5] + 0x18), (int16_t)mem_r16(r[5] + 0x1C) };
        for (int i = 0; i < 3; i++) t[i] = (int32_t)((uint32_t)(int32_t)(mm_dot(i, v) >> 12) + mem_r32(r[4] + 0x14 + 4 * (uint32_t)i));
    }
    for (uint32_t i = 0; i < 4; i++) mem_w32(r[6] + 4 * i, pack16(m[(2 * i) / 3][(2 * i) % 3], m[(2 * i + 1) / 3][(2 * i + 1) % 3]));
    mem_w32(r[6] + 0x10, (uint32_t)(int32_t)m[2][2]);
    if (move) for (uint32_t i = 0; i < 3; i++) mem_w32(r[6] + 0x14 + 4 * i, (uint32_t)t[i]);
    r[2] = r[6];
    cpu.cycles += 4 + 8 * (3 + (unsigned)move);
}
static void mm_mul0(void) { mm_mul(0); }
static void mm_mul1(void) { mm_mul(1); }
static void mm_into(uint32_t to) { const uint32_t r6 = cpu.r[6]; cpu.r[6] = to; mm_mul(0); cpu.r[6] = r6; }   /* 8009f9c8 into a0, 8009fad8 into a1 */
static void mm_into0(void) { mm_into(cpu.r[4]); }
static void mm_into1(void) { mm_into(cpu.r[5]); }
/* a2 = rotation register x the long vector (r8, a1 + 4, a1 + 8): in two halves, as 15 bits each */
static void mm_long(void) {
    uint32_t *r = cpu.r;
    const int32_t in[3] = { (int32_t)r[8], (int32_t)mem_r32(r[5] + 4), (int32_t)mem_r32(r[5] + 8) };
    int16_t hi[3], lo[3];
    for (int i = 0; i < 3; i++) {
        const uint32_t a = in[i] < 0 ? 0u - (uint32_t)in[i] : (uint32_t)in[i];
        const int32_t h = (int32_t)a >> 15, l = (int32_t)(a & 0x7FFF);
        hi[i] = (int16_t)(in[i] < 0 ? -h : h); lo[i] = (int16_t)(in[i] < 0 ? -l : l);
    }
    for (int i = 0; i < 3; i++) {
        r[11 + i] = (uint32_t)(int32_t)mm_dot(i, hi) << 3;
        r[8 + i] = (uint32_t)(int32_t)(mm_dot(i, lo) >> 12) + r[11 + i];
    }
    for (uint32_t i = 0; i < 3; i++) mem_w32(r[6] + 4 * i, r[8 + i]);
    r[2] = r[6];
    cpu.cycles += 4 + 16;
}
/* a1 = rotation x (short vector a0) + translation; a2 = the GTE's error flags */
static void mm_rt(void) {
    uint32_t *r = cpu.r, fl = 0;
    const int16_t v[3] = { (int16_t)mem_r16(r[4]), (int16_t)mem_r16(r[4] + 2), (int16_t)mem_r16(r[4] + 4) };
    int32_t o[3];
    for (int i = 0; i < 3; i++) {
        const int64_t a = (int64_t)TR[i] * 4096 + mm_dot(i, v);
        if (a > 0x7FFFFFFFFFFLL) fl |= 1u << (30 - i); else if (a < -0x80000000000LL) fl |= 1u << (27 - i);
        o[i] = (int32_t)(((int64_t)((uint64_t)a << 20) >> 20) >> 12);
        if (o[i] != mm_s16(o[i])) fl |= 1u << (24 - i);
    }
    if (fl & 0x7F87E000u) fl |= 0x80000000u;
    for (uint32_t i = 0; i < 3; i++) mem_w32(r[5] + 4 * i, (uint32_t)o[i]);
    r[2] = fl;
    mem_w32(r[6], fl);
    cpu.cycles += 4 + 8;
}
/* a2 = matrix a0 x the short vector a1: 8009fbe8 whole numbers, 8009fc38 16-bit ones; 8009fc64 the rotation register and the vector's x, y are
   set already */
static void mm_words(void) { for (uint32_t i = 0; i < 5; i++) cpu.r[8 + i] = mem_r32(cpu.r[4] + 4 * i); mm_rot(cpu.r[4]); }
static void mm_short(int16_t x, int16_t y) {
    uint32_t *r = cpu.r;
    const int16_t v[3] = { x, y, (int16_t)mem_r16(r[5] + 4) };
    for (int i = 0; i < 3; i++) r[8 + i] = (uint32_t)(int32_t)mm_s16((int32_t)(mm_dot(i, v) >> 12));
    for (uint32_t i = 0; i < 3; i++) mem_w16(r[6] + 2 * i, (uint16_t)r[8 + i]);
    r[2] = r[6];
    cpu.cycles += 4 + 8 + 4;
}
static void mm_sv(void) {
    uint32_t *r = cpu.r;
    mm_words();
    const int16_t v[3] = { (int16_t)mem_r16(r[5]), (int16_t)mem_r16(r[5] + 2), (int16_t)mem_r16(r[5] + 4) };
    for (int i = 0; i < 3; i++) mem_w32(r[6] + 4 * (uint32_t)i, (uint32_t)(int32_t)(mm_dot(i, v) >> 12));
    r[2] = r[6];
    cpu.cycles += 4 + 8;
}
static void mm_ss(void) { mm_words(); cpu.cycles += 4; mm_short((int16_t)mem_r16(cpu.r[5]), (int16_t)mem_r16(cpu.r[5] + 2)); }
static void mm_ss2(void) { mm_short(V[0].x, V[0].y); }
/* n words written at out, n2 at out2; regs: a bit per register that has to agree */
static int mm_run(void (*mine)(void), void (*orig)(void), uint32_t out, int n, uint32_t out2, int n2, uint32_t regs) {
    static int in;
    if (in || !mm_mode()) return 0;
    if (mm_mode() != 2) { mine(); return 1; }
    static unsigned runs, bad, tick;
    uint32_t r0[32], r1[32], w0[8], w1[8], x0 = 0, x1 = 0;
    int16_t rt0[3][3], rt1[3][3];
    memcpy(r0, cpu.r, sizeof r0); memcpy(rt0, RT, sizeof RT);
    for (int i = 0; i < n; i++) w0[i] = mem_r32(out + 4 * (uint32_t)i);
    if (n2) x0 = mem_r32(out2);
    const uint32_t c0 = (uint32_t)cpu.cycles;
    mine();
    const uint32_t c1 = (uint32_t)cpu.cycles - c0;
    memcpy(r1, cpu.r, sizeof r1); memcpy(rt1, RT, sizeof RT);
    for (int i = 0; i < n; i++) { w1[i] = mem_r32(out + 4 * (uint32_t)i); mem_w32(out + 4 * (uint32_t)i, w0[i]); }
    if (n2) { x1 = mem_r32(out2); mem_w32(out2, x0); }
    memcpy(cpu.r, r0, sizeof r0); memcpy(RT, rt0, sizeof RT); cpu.cycles -= c1;
    const uint32_t c2 = (uint32_t)cpu.cycles;
    in = 1; orig(); in = 0;
    int e = memcmp(rt1, RT, sizeof RT) ? 1 : 0;
    for (int i = 0; i < n; i++) if (w1[i] != mem_r32(out + 4 * (uint32_t)i)) e |= 2;
    if (n2 && x1 != mem_r32(out2)) e |= 4;
    for (int i = 1; i < 32; i++) if (regs >> i & 1 && r1[i] != cpu.r[i]) e |= 8;
    if ((uint32_t)cpu.cycles - c2 > c1) tick++;   /* an interrupt came in the middle of the game's */
    else if ((uint32_t)cpu.cycles - c2 != c1) e |= 16;
    if (e && ++bad <= 40) rt_logf("matmath: differs (%d) at %08x, ra %08x, cycles %u against %u\n", e, out, r0[31], c1, (uint32_t)cpu.cycles - c2);
    if (++runs % 100000 == 0) rt_logf("matmath: %u compared, %u differ, %u with an interrupt\n", runs, bad, tick);
    return 1;
}
#define MM_HOOK(reptar, studio, ...) int GAME_HOOK(reptar, studio)(void) { return mm_run(__VA_ARGS__); }
void f_800a1904(void), f_800a19c4(void), f_800a1ab4(void), f_800a1d50(void), f_800a1ff4(void), f_800a2104(void), f_800a2154(void), f_800a2180(void), f_800a2314(void), f_800a1bc4(void);
#define MM_KEEP 0xFFFF00F4u   /* what a compiled caller counts on: r2, r4-r7, r16 up (r24, r25 among them, but they agree or are taken out) */
MM_HOOK(8009f2d8, 800a1904, mm_norm, GAME_AT(f_8009f2d8, f_800a1904), 0, 0, 0, 0, 0xFFFFFFFEu)
MM_HOOK(8009f398, 800a19c4, mm_ortho, GAME_AT(f_8009f398, f_800a19c4), cpu.r[5], 5, 0, 0, MM_KEEP)
MM_HOOK(8009f488, 800a1ab4, mm_mul0, GAME_AT(f_8009f488, f_800a1ab4), cpu.r[6], 5, 0, 0, MM_KEEP & ~(1u << 24))
MM_HOOK(8009f724, 800a1d50, mm_long, GAME_AT(f_8009f724, f_800a1d50), cpu.r[6], 3, 0, 0, 0xFFFFFFFEu)
#ifndef GAME_STUDIO   /* it has no such one */
int rt_hook_8009f9c8(void) { return mm_run(mm_into0, f_8009f9c8, cpu.r[4], 5, 0, 0, MM_KEEP & ~(1u << 24)); }
#endif
MM_HOOK(8009fad8, 800a1ff4, mm_into1, GAME_AT(f_8009fad8, f_800a1ff4), cpu.r[5], 5, 0, 0, MM_KEEP & ~(1u << 24))
MM_HOOK(8009fbe8, 800a2104, mm_sv, GAME_AT(f_8009fbe8, f_800a2104), cpu.r[6], 3, 0, 0, 0xFFFFFFFEu)
MM_HOOK(8009fc38, 800a2154, mm_ss, GAME_AT(f_8009fc38, f_800a2154), cpu.r[6], 2, 0, 0, 0xFFFFFFFEu)
MM_HOOK(8009fc64, 800a2180, mm_ss2, GAME_AT(f_8009fc64, f_800a2180), cpu.r[6], 2, 0, 0, 0xFFFFFFFEu)
MM_HOOK(8009fe18, 800a2314, mm_rt, GAME_AT(f_8009fe18, f_800a2314), cpu.r[5], 3, cpu.r[6], 1, 0xFFFFFFFEu)

/* ---- bones ------------------------------------------------------------ */
/* 8004a5dc (a0 character, a1 its bones: 32 bytes each) works out every bone from its parent in slots of 32 bytes at 0x1f800000 (one per
   step down the chain, 0 = the whole body), one multiplication per bone, whole units and 1/4096 each time, then turns the rotation over and adds the body's place. xb_s: the
   slots without that. xb: the bones of the last character drawn, with the game's numbers they go with */
#define XB_N 34
static struct { double r[9], t[3]; int ok; } xb_s[XB_N];
static struct { uint32_t at; double r[9], d[3]; int16_t m[9]; int ok; } xb[XB_N];   /* d: exact - the game's place */
static int xb_in, xb_n;
static int xb_slot(uint32_t a) { a -= 0x1F800000u; return a & 31 || a >= XB_N * 32u ? -1 : (int)(a / 32); }
int GAME_HOOK(8009f598, 800a1bc4)(void) {
    int p = -1, o = -1; double l[9], lt[3];
    if (xb_in && (p = xb_slot(cpu.r[4])) >= 0 && (o = xb_slot(cpu.r[6])) > 0) {
        for (uint32_t i = 0; i < 9; i++) l[i] = (int16_t)mem_r16(cpu.r[5] + 2 * i);
        for (uint32_t i = 0; i < 3; i++) lt[i] = (int16_t)mem_r16(cpu.r[5] + 0x14 + 4 * i);
        if (p == 0) {   /* the body: as the game has it */
            for (uint32_t i = 0; i < 9; i++) xb_s[0].r[i] = (int16_t)mem_r16(cpu.r[4] + 2 * i);
            for (uint32_t i = 0; i < 3; i++) xb_s[0].t[i] = (int32_t)mem_r32(cpu.r[4] + 0x14 + 4 * i);
            xb_s[0].ok = 1;
        }
        if ((xb_s[o].ok = xb_s[p].ok && p != o) != 0) for (int i = 0; i < 3; i++) {
            const double *R = xb_s[p].r + 3 * i;
            for (int j = 0; j < 3; j++) xb_s[o].r[3 * i + j] = (R[0] * l[j] + R[1] * l[3 + j] + R[2] * l[6 + j]) / 4096;
            xb_s[o].t[i] = (R[0] * lt[0] + R[1] * lt[1] + R[2] * lt[2]) / 4096 + xb_s[p].t[i];
        }
    }
    const uint32_t out = cpu.r[6];
    if (!mm_run(mm_mul1, GAME_AT(f_8009f598, f_800a1bc4), out, 8, 0, 0, MM_KEEP & ~(1u << 24))) return 0;
    if (xb_in && xb_n < XB_N) {   /* the next bone in line */
        const int b = xb_n++;
        if ((xb[b].ok = o > 0 && xb_s[o].ok) != 0) for (int i = 0; i < 9; i++) {
            xb[b].r[i] = xb_s[o].r[i % 3 * 3 + i / 3];
            if (i < 3) xb[b].d[i] = xb_s[o].t[i] - (int32_t)mem_r32(out + 0x14 + 4 * (uint32_t)i);
        }
    }
    return 1;
}
#ifndef GAME_STUDIO   /* its bones: as the game has them */
int rt_hook_8004a5dc(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_EXACTBONE"); on = e ? atoi(e) != 0 : 1; }
    if (xb_in || !on || !opt.native_rooms) return 0;
    const uint32_t obj = cpu.r[4], out = cpu.r[5];
    for (int i = 0; i < XB_N; i++) xb_s[i].ok = xb[i].ok = 0;
    xb_in = 1; xb_n = 0; f_8004a5dc(); xb_in = 0;
    if (cpu.r[2] || !out) { for (int i = 0; i < XB_N; i++) xb[i].ok = 0; return 1; }
    const int n = (int16_t)mem_r16(mem_r32(obj + 0x154));
    for (int b = 0; b < XB_N; b++) {
        xb[b].ok = xb[b].ok && b < n && b < xb_n;
        xb[b].at = out + 32 * (uint32_t)b;
        if (xb[b].ok) for (int i = 0; i < 9; i++) xb[b].m[i] = (int16_t)mem_r16(xb[b].at + 2 * (uint32_t)i);
    }
    return 1;
}
#endif
/* the bone whose matrix is at `at`: its rotation as the game keeps it (turned over), and what the game cut off its place. 0 = not known */
int gte_bone(uint32_t at, double r[9], double d[3]) {
    for (int b = 0; b < XB_N; b++) if (xb[b].ok && xb[b].at == at) {
        for (uint32_t i = 0; i < 9; i++) if ((int16_t)mem_r16(at + 2 * i) != xb[b].m[i]) return 0;
        memcpy(r, xb[b].r, sizeof xb[b].r); memcpy(d, xb[b].d, sizeof xb[b].d);
        return 1;
    }
    return 0;
}

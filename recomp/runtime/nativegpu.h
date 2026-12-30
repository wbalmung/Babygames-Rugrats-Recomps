/* Included by gpu_d3d11.c and gpu_sdl.c, in place: uses their static state (runs, segs, verts, vmat, insts, rooms, gidx, loose_v, later).
   The part of the native renderer that no graphics library is needed for: the numbers of the texture blocks and what they show in this
   batch (mat_work), and the native pieces put into the batch (hw_room_add, hw_glass_add, hw_loose_add). The including file has:
   ng_ready() set up; ng_depth() the native pieces' depth buffer is there; ng_room_buf(id, v, n) model id's vertices onto the GPU (0 = failed);
   ng_index_buf(), ng_loose_buf() the buffers for the batch's gidx and loose_v are there. */
static void tri_box(const HwVert *t, int n, float *b);
/* What the game uploads also belongs in the hi-res picture, as native pixels: a movie's frame, but also every texture, and those are
   hardly ever looked at there. The native renderer keeps such an upload waiting until something draws on it, copies it, shows it or
   reads the picture back. */
void gpu_blit(int x, int y, int w, int h);   /* gpu.c */
static void later_now(int x0, int y0, int x1, int y1) {   /* the waiting ones that touch this area */
    if (!nlater || later_busy) return;
    const int mesh = mesh_next;   /* (set off by a native piece: the picture is not one) */
    later_busy = 1; mesh_next = -1;
    for (int i = 0; i < nlater;) {
        if (later[i].x0 > x1 || later[i].x1 < x0 || later[i].y0 > y1 || later[i].y1 < y0) { i++; continue; }
        const int x = later[i].x0, y = later[i].y0, w = later[i].x1 - x + 1, h = later[i].y1 - y + 1;
        later[i] = later[--nlater];
        gpu_blit(x, y, w, h);
    }
    later_busy = 0; mesh_next = mesh;
}
void hw_blit_later(int x, int y, int w, int h) {
    if (y >= TH) return;   /* not in the target */
    if (!hw_native_on() || !st_on() || x < 0 || y < 0 || x + w > 1024 || y + h > 512) { gpu_blit(x, y, w, h); return; }
    for (int i = 0; i < nlater; i++) if (later[i].x0 <= x && later[i].y0 <= y && later[i].x1 >= x + w - 1 && later[i].y1 >= y + h - 1) return;
    if (nlater == LATER_MAX) later_now(0, 0, 1023, 511);
    later[nlater].x0 = x; later[nlater].y0 = y; later[nlater].x1 = x + w - 1; later[nlater++].y1 = y + h - 1;
}

static int mat_span(int a, int b, int *start) {   /* as texpack.c span */
    for (int p = 64; p <= 256; p <<= 1) if (a / p == b / p) { *start = a / p * p; return p; }
    return 0;
}
static int mat_miss;   /* a textured face got no number: VRAM is needed from then on */
static unsigned mat_key(uint32_t clut, uint32_t tp, uint32_t depth, int u0, int v0, int u1, int v1) {
    int bu, bv;
    const int pu = mat_span(u0, u1, &bu), pv = mat_span(v0, v1, &bv);
    if (depth == 3 || !pu || !pv) { mat_miss = 1; return 0; }
    const uint32_t box = (uint32_t)bu | (uint32_t)bv << 8 | (uint32_t)(bu + pu - 1) << 16 | (uint32_t)(bv + pv - 1) << 24;
    if (depth == 2) clut = 0;
    tp &= 31;
    uint32_t h = (clut * 2654435761u ^ (box + depth) * 2246822519u ^ tp * 3266489917u); h ^= h >> 15;
    for (;; h++) {
        const unsigned k = mat_hash[h % (MAT_MAX * 2)];
        if (!k) break;
        if (mats[k].clut == clut && mats[k].tp == tp && mats[k].lim == box && mats[k].depth == depth) return k;
    }
    if (nmat >= MAT_MAX) { static int once; if (!once++) rt_logf("hwgpu: too many texture blocks, the rest without texture packs\n"); mat_miss = 1; return 0; }
    mats[nmat].clut = clut; mats[nmat].tp = tp; mats[nmat].lim = box; mats[nmat].depth = (uint8_t)depth;
    mat_hash[h % (MAT_MAX * 2)] = (uint16_t)nmat;
    return (unsigned)nmat++;
}
static unsigned mat_of(const HwRoomVert *v) {
    const uint32_t lim = v->a[3];
    if (!lim && !(v->a[2] & HWF_TEX)) return 0;
    return mat_key(v->a[0], v->a[1], v->a[2] & 3, (int)(lim & 255), (int)(lim >> 8 & 255), (int)(lim >> 16 & 255), (int)(lim >> 24));
}
static unsigned mat_tri(const HwVert *t) {   /* a polygon's or sprite's triangle; its box as tex_tag has it */
    const uint32_t fl = t[0].flags, lim = t[0].uvlim, tp = t[0].tpage;
    if (!(fl & HWF_TEX) || fl >> 12 & 3) return 0;
    int u0 = (int)(lim & 255), v0 = (int)(lim >> 8 & 255), u1 = (int)(lim >> 16 & 255), v1 = (int)(lim >> 24);
    if (fl & HWF_RECT) {
        int w = 0, h = 0;
        for (int i = 0; i < 3; i++) { if ((int)t[i].u > w) w = (int)t[i].u; if ((int)t[i].v > h) h = (int)t[i].v; }
        u1 = fl & HWF_FLIPX ? u0 : u0 + w - 1; v1 = fl & HWF_FLIPY ? v0 : v0 + h - 1;
        if (fl & HWF_FLIPX) u0 = u0 - w + 1;
        if (fl & HWF_FLIPY) v0 = v0 - h + 1;
    }
    if (u0 < 0 || u1 > 255 || u0 > u1) { u0 = 0; u1 = 255; }   /* wraps around the page */
    if (v0 < 0 || v1 > 255 || v0 > v1) { v0 = 0; v1 = 255; }
    const int mx = (int)(tp >> 8 & 31), my = (int)(tp >> 13 & 31);   /* texture window */
    if (mx) { u0 = (int)(tp >> 18 & 31 & (uint32_t)mx) * 8; u1 = u0 | (~(mx * 8) & 255); }
    if (my) { v0 = (int)(tp >> 23 & 31 & (uint32_t)my) * 8; v1 = v0 | (~(my * 8) & 255); }
    return mat_key(t[0].clut, tp, fl & 3, u0, v0, u1, v1);
}
static int vr_need = 1, matb_new, st_over;   /* this batch reads the copy of VRAM; the table changed; the store ran full */
static void mat_tag(int k, int i, int nt) {   /* block k for run i's drawing area */
    if (mat_seen[k] == mat_batch) return;
    mat_seen[k] = mat_batch;
    HwVert t[3];
    memset(t, 0, sizeof t);
    if (tex_active()) {
        t[0].flags = HWF_TEX | mats[k].depth; t[0].clut = mats[k].clut; t[0].tpage = mats[k].tp; t[0].uvlim = mats[k].lim;
        tex_tag(t, runs[i].x0, runs[i].y0, runs[i].x1, runs[i].y1);
    }
    int64_t a = nt ? st_get((unsigned)k, runs[i].x0, runs[i].y0, runs[i].x1, runs[i].y1) : 0;
    if (a < 0) { st_over = 1; a = 0; }
    if (!a) vr_need = 1;
    const uint32_t solid = a && !t[0].rep && st_slot[st_mat[k].slot].solid;   /* gpu_sdl_native.h draws these apart */
    if (mat_val[k][0] != t[0].rep || mat_val[k][1] != t[0].rrect || mat_val[k][2] != (uint32_t)a || mat_val[k][3] != solid) matb_new = 1;
    mat_val[k][3] = solid;
    mat_val[k][0] = t[0].rep; mat_val[k][1] = t[0].rrect; mat_val[k][2] = (uint32_t)a;
}
/* before a batch is drawn: 1 = it has native pieces, so the vertex shader needs mat_val (matb_new: it changed) */
static int mat_work(void) {
    static int had;
    float had_b[4] = { 0 };
    const int nt = st_on() && st_init(), act = tex_active() || nt;
    int any = 0;
    vr_need = 1;
    if (!act && !had) return 0;
    for (int pass = 0; pass < 2; pass++) {   /* again from an empty store when it ran full */
        mat_batch++;
        any = st_over = 0; vr_need = !nt || mat_miss;
        for (int i = 0; i < nruns; i++) {
            const int in = runs[i].mesh;
            if (in < 0 || !insts[in].room) continue;
            any = 1;
            if (insts[in].flags[1] >> 8) vr_need = 1;   /* a texture window of its own: vs_room leaves the store alone */
            if ((insts[in].room - 1) & HWR_LOOSE) {
                for (int j = insts[in].gi; j < insts[in].gi + insts[in].gn; j += 3) if (loose_v[j].a[2] >> 16) mat_tag((int)(loose_v[j].a[2] >> 16), i, nt);
            } else for (int j = 0; j < rooms[insts[in].id].nmat; j++) mat_tag(rooms[insts[in].id].mat[j], i, nt);
        }
        for (int s = 0; nt && s < nsegs; s++)
            for (int t = segs[s].first; t < segs[s].first + segs[s].n; t += 3) {
                if (vmat[t / 3]) mat_tag(vmat[t / 3], segs[s].run, nt);
                else if ((verts[t].flags >> 12 & 3) == 2) {   /* a picture uploaded to the screen */
                    float b[4];
                    tri_box(verts + t, 3, b);
                    if (t == segs[s].first || memcmp(b, had_b, sizeof b))   /* once for its two triangles */
                        st_blit((int)(b[0] / (float)S), (int)(b[1] / (float)S), ((int)b[2] + S - 1) / S, ((int)b[3] + S - 1) / S);
                    memcpy(had_b, b, sizeof b);
                    for (int q = t; q < t + 3; q++) verts[q].tpage |= 1u << 28;
                }
            }
        if (!st_over || pass) break;
        st_clear();
    }
    if (nt) {
        for (int t = 0; t < nverts / 3; t++) {
            const uint32_t a = vmat[t] ? mat_val[vmat[t]][2] : 0;
            if (a) for (int q = 3 * t; q < 3 * t + 3; q++) { verts[q].clut = a; verts[q].tpage |= 1u << 28; }
        }
        st_vr += (uint32_t)vr_need;
        st_log();
    }
    had = act;
    return any;
}
int hw_room_set(int id, const HwRoomVert *v, int n, int nback, int nglass) {
    if (!ng_ready() || id < 0 || id >= HW_ROOMS || n + nglass <= 0) return 0;
    const int c = n + nglass;
    HwRoomVert *t = malloc((size_t)c * sizeof *t);
    uint16_t *mt = malloc((size_t)(c / 3 + 1) * sizeof *mt);
    if (!t || !mt) { free(t); free(mt); return 0; }
    memcpy(t, v, (size_t)c * sizeof *t);
    int nm = 0;
    mat_batch++;
    for (int j = 0; j + 2 < c; j += 3) {
        const unsigned k = mat_of(t + j);
        for (int q = 0; q < 3; q++) t[j + q].a[2] = (t[j + q].a[2] & 0xFFFFu) | k << 16;
        if (k && mat_seen[k] != mat_batch) { mat_seen[k] = mat_batch; mt[nm++] = (uint16_t)k; }
    }
    for (int i = 0; i < ninst; i++) if (insts[i].room && insts[i].id == id) { hw_flush(); break; }   /* queued with the old contents */
    const int ok = ng_room_buf(id, t, c);
    free(t);
    if (!ok) { free(mt); return 0; }
    free(rooms[id].mat); rooms[id].mat = mt; rooms[id].nmat = nm;
    rooms[id].n = n; rooms[id].nback = nback; rooms[id].nglass = nglass;
    return 1;
}
static void room_eye(const float m[12], float e[4]) {   /* the eye: where all three rows of the matrix are 0 */
    double d[4];
    for (int c = 0; c < 4; c++) {
        int q[3], n = 0;
        for (int j = 0; j < 4; j++) if (j != c) q[n++] = j;
        const float *A = m, *B = m + 4, *C = m + 8;
        d[c] = (double)A[q[0]] * ((double)B[q[1]] * C[q[2]] - (double)B[q[2]] * C[q[1]]) - (double)A[q[1]] * ((double)B[q[0]] * C[q[2]] - (double)B[q[2]] * C[q[0]])
             + (double)A[q[2]] * ((double)B[q[0]] * C[q[1]] - (double)B[q[1]] * C[q[0]]);
        if (!(c & 1)) d[c] = -d[c];
    }
    const double ad = d[3] < 0 ? -d[3] : d[3], s = ad > 1e-12 ? ad : 1;
    for (int c = 0; c < 4; c++) e[c] = (float)(d[c] / s);
}
extern float hw_pj[4];   /* vr.h */
static int glass_i, glass_c, glass_s;                  /* hw_glass_add -> hw_room_add */
void hw_room_add(int id, const float m[12], uint32_t flags, uint32_t tpw, int twosided, int cx0, int cy0, int cx1, int cy1) {
    if (!S || !ng_depth() || id < 0 || id >= HW_ROOMS || !rooms[id].b) return;
    if (ninst >= INST_MAX || nverts + 6 > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    for (int k = 0; k < 12; k++) insts[ninst].m[k] = m[k] * (k < 8 ? (float)S : 1.0f);
    insts[ninst].flags[0] = flags; insts[ninst].flags[1] = tpw; insts[ninst].id = id; insts[ninst].room = 1 + twosided;
    insts[ninst].fresh = zr_new; zr_new = 0; memcpy(insts[ninst].pj, hw_pj, sizeof hw_pj);
    insts[ninst].gi = glass_i; insts[ninst].gn = glass_c; insts[ninst].gsub = glass_s;
    room_eye(m, insts[ninst].eye);
    HwVert q[6];   /* cover: the whole drawing area (keeps the draws in order; never drawn itself) */
    memset(q, 0, sizeof q);
    static const uint8_t ix[6] = { 0, 1, 2, 1, 3, 2 };
    for (int k = 0; k < 6; k++) {
        q[k].x = (float)((ix[k] & 1 ? cx1 + 1 : cx0) * S); q[k].y = (float)((ix[k] & 2 ? cy1 + 1 : cy0) * S); q[k].z = 1;
    }
    mesh_next = ninst++;
    hw_add(q, 6, 0, twosided & HWR_GLASS ? HW_DM_NONE : HW_DM_WRITE, cx0, cy0, cx1, cy1);
    mesh_next = -1;
}
void hw_glass_add(int id, const float m[12], uint32_t flags, uint32_t tpw, int twosided, const uint16_t *ix, int n, int nsub, int cx0, int cy0, int cx1, int cy1) {
    if (!S || !ng_depth() || id < 0 || id >= HW_ROOMS || !rooms[id].b || n + nsub <= 0 || n + nsub > GIDX_MAX) return;
    if (!ng_index_buf()) return;
    const int pick = twosided & HWR_PICK, top = pick ? rooms[id].n : rooms[id].nglass;
    for (int i = 0; i < n + nsub; i++) if (ix[i] >= top) return;
    /* the batch is drawn here when anything is full, not inside hw_room_add: the numbers must be in the same one */
    if (ngidx + n + nsub > GIDX_MAX || ninst >= INST_MAX || nverts + 6 > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    memcpy(gidx + ngidx, ix, (size_t)(n + nsub) * sizeof *ix);
    glass_i = ngidx; glass_c = n; glass_s = nsub;
    ngidx += n + nsub;
    hw_room_add(id, m, flags, tpw, pick ? twosided : twosided | HWR_GLASS, cx0, cy0, cx1, cy1);
    glass_i = glass_c = glass_s = 0;
}
static void loose_put(const HwRoomVert *v, int n) {
    memcpy(loose_v + nloose, v, (size_t)n * sizeof *v);
    for (int j = 0; j < n; j++) { const unsigned k = mat_of(v + j / 3 * 3); loose_v[nloose + j].a[2] = (v[j].a[2] & 0xFFFFu) | k << 16; }
}
void hw_loose_add(const float m[12], uint32_t flags, uint32_t tpw, const HwRoomVert *v, int n, int solid, int sub, float nearer, int cx0, int cy0, int cx1, int cy1) {
    if (!S || !ng_depth() || n <= 0 || n > LOOSE_MAX) return;
    if (!ng_loose_buf()) return;
    if (nloose + n > LOOSE_MAX || ninst >= INST_MAX || nverts + 6 > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    const int room = 1 + (HWR_OBJ | HWR_NEAR | HWR_GLASS | HWR_LOOSE | (solid ? HWR_SOLID : 0) | (nearer < 0 ? HWR_FLAT : 0));
    float mm[12];
    for (int k = 0; k < 12; k++) mm[k] = m[k] * (k < 8 ? (float)S : 1.0f);
    const int l = nruns - 1;
    if (l >= 0 && runs[l].mesh == ninst - 1 && ninst > 0) {   /* right after one with the same state: together */
        const int in = ninst - 1;
        if (insts[in].room == room && insts[in].flags[0] == flags && insts[in].flags[1] == tpw && insts[in].gsub == sub && insts[in].nearer == nearer &&
            insts[in].gi + insts[in].gn == nloose && !memcmp(insts[in].m, mm, sizeof mm) &&
            runs[l].x0 == cx0 && runs[l].y0 == cy0 && runs[l].x1 == cx1 && runs[l].y1 == cy1) {
            loose_put(v, n);
            nloose += n; insts[in].gn += n;
            return;
        }
    }
    loose_put(v, n);
    memcpy(insts[ninst].m, mm, sizeof mm); memset(insts[ninst].eye, 0, sizeof insts[ninst].eye);
    insts[ninst].flags[0] = flags; insts[ninst].flags[1] = tpw; insts[ninst].id = -1; insts[ninst].room = room;
    insts[ninst].fresh = zr_new; zr_new = 0; memcpy(insts[ninst].pj, hw_pj, sizeof hw_pj);
    insts[ninst].gi = nloose; insts[ninst].gn = n; insts[ninst].gsub = sub; insts[ninst].nearer = nearer;
    nloose += n;
    HwVert q[6];
    memset(q, 0, sizeof q);
    static const uint8_t ix[6] = { 0, 1, 2, 1, 3, 2 };
    for (int k = 0; k < 6; k++) { q[k].x = (float)((ix[k] & 1 ? cx1 + 1 : cx0) * S); q[k].y = (float)((ix[k] & 2 ? cy1 + 1 : cy0) * S); q[k].z = 1; }
    mesh_next = ninst++;
    hw_add(q, 6, 0, HW_DM_NONE, cx0, cy0, cx1, cy1);
    mesh_next = -1;
}

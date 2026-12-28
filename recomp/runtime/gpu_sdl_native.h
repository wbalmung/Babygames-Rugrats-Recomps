/* Included by gpu_sdl.c only, in place: uses its static state.
   The native renderer ("GPU (native)": rooms, objects and characters drawn from their own meshes) on SDL_GPU. What goes into a batch is
   nativegpu.h and texstore.h, shared with gpu_d3d11.c; this file has their buffers and textures and draws the pieces, with the rules of
   gpu_d3d11.c draw_room / room_row / flush_pic (read the comments there). Differences:
   - a pass that draws native pieces has the target's colour and a depth buffer of their own (ztex, zrv in gpu_d3d11.c); a switch to it and
     back is a new render pass, so order_runs (gpu_sdl.c) keeps the pieces of a batch together and their object depth goes with the others';
   - forgetting that depth is a draw (nat_clear), not a clear of the whole: it need not end the pass, and does the half of the
     target (= the game's picture) the pieces are in. Which piece does it is worked out in the game's order (nat_plan), since the draws
     of the two pictures need not come in it;
   - see-through pieces are drawn twice (BL_SEMI, BL_MASK), as the polygons are: SDL_GPU has no dual-source blending. */

/* ---- uploads (models, textures): collected here, sent in the next batch's copy pass ---- */
static uint8_t *up_data;
static size_t up_n, up_cap;
static struct { SDL_GPUBuffer *b; int sl, x, y, w, h; uint32_t off, size; } *up_l;   /* b NULL: a rect of the texture store */
static int up_ln, up_lcap;
static SDL_GPUTransferBuffer *up_tb;
static uint32_t up_tbsize;
#define UP_MOST (32u << 20)
static void up_send(SDL_GPUCopyPass *cp);
static void up_now(void) {   /* on their own */
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    if (!cb) return;
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    up_send(cp);
    SDL_EndGPUCopyPass(cp);
    SDL_SubmitGPUCommandBuffer(cb);
}
static uint8_t *up_add(SDL_GPUBuffer *b, int sl, int x, int y, int w, int h, uint32_t size) {   /* where its data goes; NULL = no memory */
    if (up_n + size > UP_MOST && up_ln) up_now();
    const size_t need = up_n + ((size_t)size + 15 & ~(size_t)15);
    if (need > up_cap) {
        const size_t c = need > up_cap * 2 ? need : up_cap * 2;
        uint8_t *p = realloc(up_data, c);
        if (!p) return NULL;
        up_data = p; up_cap = c;
    }
    if (up_ln == up_lcap) {
        const int c = up_lcap ? up_lcap * 2 : 256;
        void *p = realloc(up_l, (size_t)c * sizeof *up_l);
        if (!p) return NULL;
        up_l = p; up_lcap = c;
    }
    up_l[up_ln].b = b; up_l[up_ln].sl = sl; up_l[up_ln].x = x; up_l[up_ln].y = y; up_l[up_ln].w = w; up_l[up_ln].h = h;
    up_l[up_ln].off = (uint32_t)up_n; up_l[up_ln++].size = size;
    uint8_t *d = up_data + up_n;
    up_n = need;
    return d;
}

/* ---- the texture store (texstore.h) ---- */
#define ST_DIM 1024
#define ST_SLICES 8
static SDL_GPUTexture *st_tex, *st_dummy;
static int st_init(void) {
    static int tried;
    if (tried) return st_tex != NULL;
    tried = 1;
    SDL_GPUTextureCreateInfo t = { 0 };
    t.type = SDL_GPU_TEXTURETYPE_2D_ARRAY; t.format = SDL_GPU_TEXTUREFORMAT_R16_UINT;
    t.usage = SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ;   /* (whole numbers are not for samplers) */
    t.width = t.height = ST_DIM; t.layer_count_or_depth = ST_SLICES + 1; t.num_levels = 1; t.sample_count = SDL_GPU_SAMPLECOUNT_1;
    if (SDL_GPUTextureSupportsFormat(dev, t.format, t.type, t.usage)) st_tex = SDL_CreateGPUTexture(dev, &t);
    if (!st_tex) rt_logf("sdlgpu: no native textures (%s)\n", SDL_GetError());
    return st_tex != NULL;
}
static void st_put(int slice, int x, int y, int w, int h, const uint16_t *px, int pitch) {
    uint8_t *d = up_add(NULL, slice, x, y, w, h, (uint32_t)w * (uint32_t)h * 2u);
    for (int j = 0; d && j < h; j++) memcpy(d + (size_t)j * (size_t)w * 2, px + (size_t)j * (size_t)pitch, (size_t)w * 2);
}
int hw_native_on(void), hw_native_want(void);
#include "texstore.h"
static void up_send(SDL_GPUCopyPass *cp) {
    if (!up_ln) return;
    if (!up_tb || up_tbsize < up_n) {
        if (up_tb) SDL_ReleaseGPUTransferBuffer(dev, up_tb);
        SDL_GPUTransferBufferCreateInfo t = { 0 };
        t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; t.size = (Uint32)(up_n < 1u << 20 ? 1u << 20 : up_n);
        up_tb = SDL_CreateGPUTransferBuffer(dev, &t);
        up_tbsize = up_tb ? t.size : 0;
    }
    uint8_t *m = up_tb ? SDL_MapGPUTransferBuffer(dev, up_tb, true) : NULL;
    if (m) {
        memcpy(m, up_data, up_n);
        SDL_UnmapGPUTransferBuffer(dev, up_tb);
        for (int i = 0; i < up_ln; i++) {
            if (up_l[i].b) {
                const SDL_GPUTransferBufferLocation src = { up_tb, up_l[i].off };
                const SDL_GPUBufferRegion dst = { up_l[i].b, 0, up_l[i].size };
                SDL_UploadToGPUBuffer(cp, &src, &dst, false);
            } else {
                const SDL_GPUTextureTransferInfo src = { up_tb, up_l[i].off, (Uint32)up_l[i].w, (Uint32)up_l[i].h };
                const SDL_GPUTextureRegion dst = { st_tex, 0, (Uint32)up_l[i].sl, (Uint32)up_l[i].x, (Uint32)up_l[i].y, 0, (Uint32)up_l[i].w, (Uint32)up_l[i].h, 1 };
                SDL_UploadToGPUTexture(cp, &src, &dst, false);
            }
        }
    } else rt_logf("sdlgpu: %d uploads lost (%s)\n", up_ln, SDL_GetError());
    up_ln = 0; up_n = 0;
    if (up_tbsize > 8u << 20) { SDL_ReleaseGPUTransferBuffer(dev, up_tb); up_tb = NULL; up_tbsize = 0; }   /* a level's models: once */
}

/* ---- the pieces of a batch (nativegpu.h) ---- */
static struct { SDL_GPUBuffer *b; int n, nback, nglass, nmat; uint16_t *mat; uint8_t plain; uint32_t f_or, f_and, win; } rooms[HW_ROOMS];   /* mat: the texture blocks it uses */
#define GIDX_MAX 65536
static uint16_t gidx[GIDX_MAX];                        /* the batch's see-through faces (hw_glass_add); insts gi, gn, gsub */
static int ngidx;
#define LOOSE_MAX 24576
static HwRoomVert loose_v[LOOSE_MAX];                  /* the batch's loose polygons (hw_loose_add); insts gi, gn, nearer */
static int nloose;
static SDL_GPUBuffer *gib, *lvb, *matb;                /* those two; the table of the texture blocks (mat_val) */
static SDL_GPUTransferBuffer *gup, *lup, *mup;
static SDL_GPUShader *vs_n;                            /* vs_room */
static int z_tried, zr_new;
static int zr_used, zr_need, zr_item;                  /* zr_used: halves (bits 0, 1) with depth in them; zr_need: to be cleared before use */
void hw_native_new(void) { zr_new = 1; }

static int nat_buf(SDL_GPUBuffer **b, SDL_GPUTransferBuffer **t, Uint32 usage, Uint32 size) {
    if (*b && *t) return 1;
    SDL_GPUBufferCreateInfo bi = { 0 };
    SDL_GPUTransferBufferCreateInfo ti = { 0 };
    bi.usage = usage; bi.size = size;
    ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; ti.size = size;
    if (!*b) *b = SDL_CreateGPUBuffer(dev, &bi);
    if (!*t) *t = SDL_CreateGPUTransferBuffer(dev, &ti);
    return *b && *t;
}
static int ng_ready(void) { return dev && inited > 0; }
static int ng_depth(void) { return ztex != NULL; }
static int ng_index_buf(void) { return nat_buf(&gib, &gup, SDL_GPU_BUFFERUSAGE_INDEX, sizeof gidx); }
static int ng_loose_buf(void) { return nat_buf(&lvb, &lup, SDL_GPU_BUFFERUSAGE_VERTEX, sizeof loose_v); }
static int ng_room_buf(int id, const HwRoomVert *v, int n) {
    SDL_GPUBufferCreateInfo bi = { 0 };
    bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX; bi.size = (Uint32)n * (Uint32)sizeof *v;
    SDL_GPUBuffer *b = SDL_CreateGPUBuffer(dev, &bi);
    if (!b) return 0;
    uint8_t *d = up_add(b, 0, 0, 0, 0, 0, bi.size);
    if (!d) { SDL_ReleaseGPUBuffer(dev, b); return 0; }
    memcpy(d, v, bi.size);
    rooms[id].f_or = rooms[id].win = 0; rooms[id].f_and = ~0u;   /* flags any / all triangles have, texture windows (nat_lean) */
    for (int i = 0; i < n; i += 3) { rooms[id].f_or |= v[i].a[2] & 0xFFFFu; rooms[id].f_and &= v[i].a[2]; rooms[id].win |= v[i].a[1] >> 8; }
    rooms[id].plain = 0;                               /* triangles without a texture block: 1 no texture, 2 with one */
    for (int i = 0; i < n; i += 3) if (!(v[i].a[2] >> 16)) rooms[id].plain |= v[i].a[2] & HWF_TEX ? 2 : 1;
    if (rooms[id].b) {
        for (int i = 0; i < up_ln; i++) if (up_l[i].b == rooms[id].b) { memmove(up_l + i, up_l + i + 1, (size_t)(up_ln - i - 1) * sizeof *up_l); up_ln--; i--; }   /* not sent yet */
        SDL_ReleaseGPUBuffer(dev, rooms[id].b);
    }
    rooms[id].b = b;
    return 1;
}
#include "nativegpu.h"

int hw_room_on(void) {
    if (!S || !dtex || inited <= 0 || !gpu_room_test() || !early_z() || !fs[SH_PW] || !fs[SH_TOE] || !fs[SH_OWE] || !fs[SH_OCE] || !fs[SH_OME] ||
        !vs_n || !fs[SH_NMAIN] || !fs[SH_NPW] || !fs[SH_NOBJC] || !fs[SH_NOWE] ||
        !fs[SH_NOMAIN] || !fs[SH_NODEP] || !fs[SH_NOPW] ||
        !fs[SH_NLEAN] || !fs[SH_NLEANH] || !fs[SH_NLPW] || !fs[SH_NLDEP] || !fs[SH_NLOBJC]) return 0;
    if (!ztex && !z_tried) {
        z_tried = 1;
        SDL_GPUTextureCreateInfo t = { 0 };
        t.type = SDL_GPU_TEXTURETYPE_2D; t.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT; t.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
        t.width = (Uint32)W; t.height = (Uint32)H; t.layer_count_or_depth = 1; t.num_levels = 1; t.sample_count = SDL_GPU_SAMPLECOUNT_1;
        if (nat_buf(&matb, &mup, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, sizeof mat_val)) {
            const int at = pic_at;
            int all = 1;
            for (int k = 0; k < NP; k++) { pic_use(k); all &= (ztex = SDL_CreateGPUTexture(dev, &t)) != NULL; }
            for (int k = 0; k < NP && !all; k++) { pic_use(k); if (ztex) SDL_ReleaseGPUTexture(dev, ztex); ztex = NULL; }
            pic_use(at);
        }
        zr_used = 0; zr_need = 3; matb_new = 1;
        rt_logf(ztex ? "hwgpu: native rooms on\n" : "sdlgpu: no memory for native rooms (%s)\n", SDL_GetError());
    }
    return ztex != NULL;
}

/* the batch's data into its buffers (hw_flush's copy pass); room_any: mat_work's answer */
static void nat_upload(SDL_GPUCopyPass *cp, int any) {
    up_send(cp);
    if (!any) return;
    const struct { SDL_GPUBuffer *b; SDL_GPUTransferBuffer *t; const void *d; size_t n; } u[3] = {
        { gib, gup, gidx, (size_t)ngidx * sizeof *gidx }, { lvb, lup, loose_v, (size_t)nloose * sizeof *loose_v },
        { matb, mup, mat_val, matb_new ? (size_t)nmat * sizeof *mat_val : 0 } };
    for (int k = 0; k < 3; k++) {
        if (!u[k].n || !u[k].b) continue;
        void *m = SDL_MapGPUTransferBuffer(dev, u[k].t, true);
        if (!m) continue;
        memcpy(m, u[k].d, u[k].n);
        SDL_UnmapGPUTransferBuffer(dev, u[k].t);
        const SDL_GPUTransferBufferLocation src = { u[k].t, 0 };
        const SDL_GPUBufferRegion dst = { u[k].b, 0, (Uint32)((u[k].n + 3) & ~(size_t)3) };
        SDL_UploadToGPUBuffer(cp, &src, &dst, true);
    }
    matb_new = 0;
}

/* ---- drawing ---- */
#define NATIVE(i) (runs[i].mesh >= 0 && insts[runs[i].mesh].room)
#define TWO(i) (insts[runs[i].mesh].room - 1)
static int f_ozon;                                      /* this batch stores object depth (hw_flush) */
static int deco_native(void) { static int on = -1; if (on < 0) { const char *e = getenv("RUGRATS_NATIVEDECO"); on = e ? atoi(e) != 0 : 1; } return on; }
/* a seasonal decoration that is drawn among the native pieces (gpu_sdl.c flush_pic: dn) */
#define DECO_IN(i) (runs[i].mesh >= 0 && !insts[runs[i].mesh].room && !f_ozon && deco_native())
static int na_halves;                                  /* where this batch's native pieces are */
static uint8_t na_clr[RUN_MAX], na_done[RUN_MAX];      /* halves to clear before run i; drawn already by its row */
static int na_row[RUN_MAX];                            /* a row starts here: its end (row_end) */
static uint8_t na_lean[INST_MAX];                       /* piece: ps_nlean and its like are enough */
static uint8_t na_kind[INST_MAX];                       /* piece: 1 has triangles without see-through texels, 2 with (or not known) */
static int nat_half(int i) {                           /* the halves of the target run i draws in */
    const int a = runs[i].x0 >= 512, b = runs[i].x1 >= 512;
    return 1 << a | 1 << b;
}
static int nat_next(int i) { return i + 1 < nruns && NATIVE(i + 1) && cl[i + 1] == cl[i] && nat_half(i + 1) == nat_half(i); }   /* its row goes on */
/* gpu_d3d11.c room_row: the end of the row that starts with run i, or i = nothing to do */
static int row_end(int i) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVESLOPE"); on = e ? atoi(e) != 0 : 1; }
    if (!on || gpu_depth_slope() <= 0) return i;
    int e = i, nr = 0;
    for (; e < nruns && NATIVE(e) && cl[e] == cl[i] && nat_half(e) == nat_half(i); e++) {
        if (TWO(e) & (HWR_GLASS | HWR_ICON) || (e > i && insts[runs[e].mesh].fresh)) break;
        nr += !(TWO(e) & HWR_OBJ);
    }
    return !nr || (nr == e - i && e == nruns) ? i : e;
}
static int solid_off(void) { static int off = -1; if (off < 0) { const char *e = getenv("RUGRATS_NATIVESOLID"); off = e && !atoi(e); } return off; }
/* 1 = no triangle of this piece needs shade(): no raw, see-through, repeating or unfound texture, no pack picture, whole colours */
static int nat_lean(int in, int two) {
    static int off = -1; if (off < 0) { const char *e = getenv("RUGRATS_NATIVELEAN"); off = e && !atoi(e); }
    if (off || two & (HWR_GLASS | HWR_LOOSE) || insts[in].flags[1] >> 8 || aniso_show()) return 0;
    const int id = insts[in].id;
    const uint32_t fl = insts[in].flags[0], any = rooms[id].f_or | fl;
    if (any & (HWF_RAW | HWF_SEMI | HWF_RECT | HWF_FILL | HWF_BLIT) || !((rooms[id].f_and | fl) & HWF_FULL) || rooms[id].win || rooms[id].plain & 2 || (fl & HWF_TEX && rooms[id].plain)) return 0;
    for (int j = 0; j < rooms[id].nmat; j++) if (!mat_val[rooms[id].mat[j]][2] || mat_val[rooms[id].mat[j]][0]) return 0;
    return 1;
}
static void nat_plan(void) {
    int rowe = 0;
    na_halves = 0;
    for (int i = 0; i < nruns; i++) {
        const int m = nat_half(i);
        if (runs[i].dm == HW_DM_CLEAR) { zr_need |= zr_used & m; zr_used &= ~m; }   /* a new frame's fill */
        na_clr[i] = na_done[i] = 0; na_row[i] = 0;
        if (!NATIVE(i) || cl[i] < 0) continue;
        const int in = runs[i].mesh, two = TWO(i);
        na_halves |= m;
        if (two & (HWR_GLASS | HWR_LOOSE | HWR_NEAR) || insts[in].flags[1] >> 8 || solid_off()) na_kind[in] = 2;
        else {
            const int id = insts[in].id;
            int k = insts[in].flags[0] & HWF_TEX && rooms[id].plain ? 2 : rooms[id].plain;
            for (int j = 0; j < rooms[id].nmat && k != 3; j++) k |= mat_val[rooms[id].mat[j]][3] ? 1 : 2;
            na_kind[in] = (uint8_t)k;
        }
        na_lean[in] = (uint8_t)nat_lean(in, two);
        const int icon = two & HWR_ICON, own = icon ? two >> 16 & 255 : 0;
        int clr = 0;
        if (i >= rowe && ((zr_used & m) != m || insts[in].fresh)) {
            rowe = row_end(i);
            if (rowe > i) { na_row[i] = rowe; insts[in].fresh = 0; clr = 1; }
        }
        if (insts[in].fresh || (icon && (!own || own != zr_item))) clr = 1;
        zr_item = own;
        na_done[i] = i < rowe && !(two & HWR_OBJ);
        na_clr[i] = (uint8_t)(clr ? m : zr_need & m);
        zr_need &= ~na_clr[i];
        if (!(two & HWR_FLAT)) zr_used |= m;
        else if (insts[in].fresh) zr_used &= ~m;       /* the sky: no depth */
    }
}

/* the open render pass (hw_flush) */
static SDL_GPUCommandBuffer *f_cb;
static SDL_GPURenderPass *f_rp;
static SDL_GPUGraphicsPipeline *f_pipe;
static SDL_GPUBuffer *f_vb;                            /* the vertex buffer bound */
static int f_on = -1;                                  /* 0 colour, 1 object depth, 2 colour with the native pieces' depth */
static int f_quad;                                     /* vbuf: a quad over the whole target with depth 0 */
static void set_pass(SDL_GPUCommandBuffer *cb, int pass, int af);
static SDL_GPUGraphicsPipeline *pipe(int sh, int bl, int ds, int bias);
static int last_pass, last_af;                         /* set_pass: pushed again after a render pass switch */
static void want_pass(int pass, int af) { if (last_pass != pass || last_af != af) set_pass(f_cb, pass, af); }
static int bind_pipe(SDL_GPUGraphicsPipeline *p, SDL_GPUBuffer *vb) {
    if (!p) return 0;
    if (p != f_pipe) { SDL_BindGPUGraphicsPipeline(f_rp, p); f_pipe = p; }
    if (vb != f_vb) { const SDL_GPUBufferBinding b = { vb, 0 }; SDL_BindGPUVertexBuffers(f_rp, 0, &b, 1); f_vb = vb; }
    return 1;
}
static void pass_end(void) { if (f_rp) SDL_EndGPURenderPass(f_rp); f_rp = NULL; f_on = -1; }
static int f_zclear;                                   /* the next pass 2 starts with depth 0 everywhere */
static void nat_scissor(int i) { const SDL_Rect r = pic_sc(&rs[i].sc); SDL_SetGPUScissor(f_rp, &r); }
static void nat_clear(int halves) {                    /* depth 0 = nothing there */
    halves &= PM;
    if (!halves || !bind_pipe(pipe(SH_NODEP, BL_NONE, DS_WRITE, 0), vbuf)) return;
    const SDL_Rect r = { NP > 1 || halves & 1 ? 0 : 512 * SI, 0, (halves == 3 ? 1024 : 512) * SI, H };
    SDL_SetGPUScissor(f_rp, &r);
    want_pass(0, 0);
    SDL_DrawGPUPrimitives(f_rp, 6, 1, (Uint32)f_quad, 0);
}
/* gpu_d3d11.c draw_room: run i's colour (z 0), shifted room depth (1), object depth (2), the darkening part of its glass (-1);
   pull: this many camera units nearer still */
static void nat_part(int i, int z, int bl, int ds, int bias, float pull, int part);
static void nat_draw(int i, int z, int bl, int ds, int bias, float pull) {
    const int k = z < 0 || z > 1 || bl > BL_OPAQUE && bl != BL_NONE ? 2 : na_kind[runs[i].mesh];
    if (k & 1) nat_part(i, z, bl, ds, bias, pull, k == 3 ? 1 : 3);   /* solid ones first: cheap */
    if (k & 2) nat_part(i, z, bl, ds, bias, pull, k == 3 ? 2 : 0);
}
static void nat_part(int i, int z, int bl, int ds, int bias, float pull, int part) {   /* part: 1 / 3 solid (3: all are), 2 / 0 the others (0: all) */
    const int in = runs[i].mesh, id = insts[in].id, two = TWO(i), loose = two & HWR_LOOSE;
    SDL_GPUBuffer *const b = loose ? lvb : rooms[id].b;
    if (!b) return;
    const int obj = two & HWR_OBJ, close = two & HWR_NEAR, nfr = loose ? 0 : rooms[id].n - rooms[id].nback;
    const float gap = 4096.0f * gpu_depth_k(), fo = obj && !close && z <= 0 ? -gap : 0, bo = fo + 4 * gap;
    static float ag = -1;   /* characters over props they touch (feet a little inside what they stand on) */
    if (ag < 0) { const char *e = getenv("RUGRATS_ACTORGAP"); ag = e ? (float)atof(e) : 24.0f; }
    const float nf[4] = { gap + (loose ? insts[in].nearer * ag : two & HWR_ACTOR ? ag : 0) + pull, 0, 0, 0 };
    insts[in].flags[3] = part == 3 ? 0 : (uint32_t)part;
    int sh = part & 1 ? z == 1 ? SH_NOPW : bl == BL_NONE ? SH_NODEP : SH_NOMAIN : z == 1 ? SH_NPW : z == 2 ? SH_NOWE : close ? SH_NOBJC : SH_NMAIN;
    if (na_lean[in]) sh = sh == SH_NOMAIN ? SH_NLEAN : sh == SH_NMAIN ? bl == BL_NONE ? SH_NLDEP : SH_NLEANH : sh == SH_NPW ? SH_NLPW : sh == SH_NOBJC ? SH_NLOBJC : sh;
    if (!bind_pipe(pipe(sh, bl, ds, (bias ? PIPE_ROOMB : PIPE_ROOM) + (two == HWR_BACK || (two & HWR_GLASS) != 0)), b)) return;
    if (sh == SH_NOBJC || sh == SH_NLOBJC) SDL_PushGPUFragmentUniformData(f_cb, 1, nf, sizeof nf);
#define NAT_PUSH(v) do { memcpy(&insts[in].flags[2], &(v), 4); \
        SDL_PushGPUVertexUniformData(f_cb, 1, insts[in].m, sizeof insts[in].m + sizeof insts[in].flags + sizeof insts[in].eye); } while (0)
    NAT_PUSH(fo);
    if (loose) { SDL_DrawGPUPrimitives(f_rp, (Uint32)insts[in].gn, 1, (Uint32)insts[in].gi, 0); return; }
    const int pick = two & HWR_PICK, back = obj && two & HWR_BACK && !(two & HWR_GLASS) && rooms[id].nback;
    if (two & (HWR_GLASS | HWR_PICK)) {
        const SDL_GPUBufferBinding ib = { gib, 0 };
        SDL_BindGPUIndexBuffer(f_rp, &ib, SDL_GPU_INDEXELEMENTSIZE_16BIT);
    }
    if (two & HWR_GLASS) {   /* sorted and turned by hooks.c glass_order */
        const int c = z ? insts[in].gsub : insts[in].gn;
        if (c) SDL_DrawGPUIndexedPrimitives(f_rp, (Uint32)c, 1, (Uint32)(insts[in].gi + (z ? insts[in].gn : 0)), rooms[id].n, 0);
    } else if (pick) {
        if (insts[in].gn) SDL_DrawGPUIndexedPrimitives(f_rp, (Uint32)insts[in].gn, 1, (Uint32)insts[in].gi, 0, 0);
    } else if (nfr) SDL_DrawGPUPrimitives(f_rp, (Uint32)nfr, 1, 0, 0);
    if (back) {
        NAT_PUSH(bo);
        if (!pick) SDL_DrawGPUPrimitives(f_rp, (Uint32)rooms[id].nback, 1, (Uint32)nfr, 0);
        else if (insts[in].gsub) SDL_DrawGPUIndexedPrimitives(f_rp, (Uint32)insts[in].gsub, 1, (Uint32)(insts[in].gi + insts[in].gn), 0, 0);
    }
#undef NAT_PUSH
}
/* run i in its place among the colour draws (gpu_d3d11.c flush_pic); the pass has the native pieces' depth */
/* the pass for run i. Nobody needs the depth in the target before it: it starts cleared, which costs nothing (loading it does) */
static void pass_open(int z);
static void nat_open(int i) {
    if (f_on != 2 && NP > 1 && na_clr[i] & PM) { f_zclear = 1; na_clr[i] &= (uint8_t)~PM; }
    else if (f_on != 2 && NP == 1 && na_clr[i] && na_clr[i] == na_halves) { f_zclear = 1; na_clr[i] = 0; zr_need |= 3 & ~na_halves; zr_used &= na_halves; }
    pass_open(2);
}
static int nat_body[32], nat_lowr[32], nat_nbody, nat_nlow;   /* posed parents (HWR_BODY, HWR_LOW) */
static void nat_colour(int i) {
    const int in = runs[i].mesh, two = TWO(i), gl = two & HWR_GLASS, ls = two & HWR_LOOSE, semi = gl && !(two & HWR_SOLID);
    const int ds = two & HWR_FLAT ? DS_OFF : semi ? DS_TEST : DS_PRE;
    nat_clear(na_clr[i]);
    want_pass(0, 0);
    for (int p = 0; na_row[i] && p < 2; p++) {         /* a row: its rooms, then their depth once more, pushed back by its own change */
        if (p) nat_clear(nat_half(i));
        for (int j = i; j < na_row[i]; j++) {
            if (TWO(j) & HWR_OBJ) continue;
            nat_scissor(j);
            nat_draw(j, 0, p ? BL_NONE : BL_OPAQUE, DS_PRE, p, 0);
        }
    }
    nat_scissor(i);
    if (!gl && two & HWR_BODY && nat_nbody < 32) nat_body[nat_nbody++] = i;
    if (na_done[i]) ;
    else if (!gl && two & HWR_LOW && nat_nlow < 32) nat_lowr[nat_nlow++] = i;   /* legs: after everything else of the row */
    else if (!gl || (ls ? !insts[in].gsub : insts[in].gn)) {
        if (semi) {
            want_pass(0, 1);
            nat_draw(i, 0, BL_SEMI, ds, 0, 0);
            want_pass(0, 0);
            nat_draw(i, 0, BL_MASK, ds, 0, 0);
        } else nat_draw(i, 0, BL_OPAQUE, ds, 0, 0);
    }
    if ((nat_nbody || nat_nlow) && (!nat_next(i) || TWO(i + 1) & HWR_GLASS)) {
        /* the body again, depth only and nearer (it has the character gap, the legs do not): it hides the legs' tops */
        for (int j = 0; nat_nlow && j < nat_nbody; j++) { nat_scissor(nat_body[j]); nat_draw(nat_body[j], 0, BL_NONE, DS_PRE, 0, 100 - 24); }
        for (int j = 0; j < nat_nlow; j++) { nat_scissor(nat_lowr[j]); nat_draw(nat_lowr[j], 0, BL_OPAQUE, DS_PRE, 0, 0); }
        nat_nbody = nat_nlow = 0;
        nat_scissor(i);
    }
    if (gl && insts[in].gsub) {                        /* as runs with sub: opaque texels, then back - front */
        want_pass(1, 0);
        nat_draw(i, -1, BL_OPAQUE, ds, 0, 0);
        want_pass(2, 0);
        nat_draw(i, -1, BL_SUB, ds, 0, 0);
    }
}

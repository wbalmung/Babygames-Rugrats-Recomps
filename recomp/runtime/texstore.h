/* Included by gpu_d3d11.c and gpu_sdl.c, in place: uses their static state. gpu_sdl.c has st_init and st_put before it.
   Native textures (native renderer; RUGRATS_NATIVETEX=0 = off, RUGRATS_NATIVETEXLOG=1 = what it does). The PS1 way to read a texel:
   page + colour depth -> a word of VRAM -> a few bits of it -> the palette's row of VRAM -> the colour. Here every texture block in use
   (mats[]: page, palette, depth, place in the page) is worked out once, palette included, into a plain texture of its own (st), and the
   shaders read that. A block is worked out again only when the game wrote to its texels or its palette (cell counters) and
   the result differs. What it is kept by is its content (st_slot), not where the game had it: the same texture in two places, or one that
   comes back (blinking eyes), is there once and not sent again. Pictures the game uploads to the screen get a slice of their own (st_blit).
   Nothing here needs the GPU's copy of VRAM (vtex); it is only made when something else asks for it (hw_flush).
   st holds the PS1's 15-bit colours + bit 15 as they are (0 = see-through, bit 15 = semi-transparent), so nothing changes in the picture. */
/* Texture packs on native models: their vertices stay on the GPU, while what a texture block shows, and so its picture, changes with
   VRAM. So each block (page, palette, colour depth, place in the page: as tex_tag cuts them) has a number, kept in the top half of
   the vertices' a[2], and the vertex shader looks its picture up in a table (matb), worked out before each batch. */
#define MAT_MAX 65536
static struct { uint32_t clut, tp, lim; uint8_t depth; } mats[MAT_MAX];   /* 0 = none */
static uint32_t mat_val[MAT_MAX][4], mat_seen[MAT_MAX], mat_batch;
static uint16_t mat_hash[MAT_MAX * 2];
static int nmat = 1;
#ifndef ST_DIM
#define ST_DIM 1024
#define ST_SLICES 8
#endif
#define ST_PAGES (ST_SLICES * 16)            /* 256 x 256 texels; each holds blocks of one size */
static struct { uint8_t w, h, used, n; } st_page[ST_PAGES];   /* block size and places in 64 texels */
static struct { uint32_t gen, addr; uint16_t slot, live; } st_mat[MAT_MAX];   /* slot: 0 = none; live: not worked out again while gen is the same */
#define ST_SLOTS (ST_PAGES * 16 + 1)
static struct { uint64_t sum; uint32_t last; uint16_t x, y, slice, w, h, refs, next; uint8_t solid; } st_slot[ST_SLOTS];   /* a texture; refs: blocks that are it now */
static uint16_t st_find[4096];               /* by content: first slot, then .next */
static int st_nslot = 1, st_npage;
static uint32_t st_cell[16][32], st_epoch = 1;                /* writes per 32 x 32 words of VRAM */
static uint32_t st_made, st_same, st_again, st_full, st_vr;             /* counters for the log */

static int st_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVETEX"); on = e ? atoi(e) != 0 : 1; }
    static int was;
    const int now = on && hw_native_want();   /* not hw_native_on: that says no until hw_begin is through */
    if (now != was) { was = now; st_epoch += 1u << 20; }     /* writes are not counted while it is off */
    return now;
}
/* native VRAM was, or is about to be, written here (inclusive) */
void hw_touch(int x0, int y0, int x1, int y1) {
    if (x0 < 0 || y0 < 0 || x1 > 1023 || y1 > 511) { st_epoch += 1u << 20; return; }
    for (int y = y0 >> 5; y <= y1 >> 5; y++) for (int x = x0 >> 5; x <= x1 >> 5; x++) st_cell[y][x]++;
}
static uint32_t st_gen(int x, int y, int w, int h) {   /* w words may pass the right edge (as the PS1 wraps) */
    uint32_t g = st_epoch;
    for (int cy = y >> 5; cy <= (y + h - 1) >> 5; cy++) for (int cx = x >> 5; cx <= (x + w - 1) >> 5; cx++) g += st_cell[cy & 15][cx & 31];
    return g;
}
#ifdef PLAT_D3D11
static ID3D11Texture2D *st_tex; static ID3D11ShaderResourceView *st_srv;
static int st_init(void) {
    static int tried;
    if (tried) return st_srv != NULL;
    tried = 1;
    D3D11_TEXTURE2D_DESC t = { 0 };
    t.Width = t.Height = ST_DIM; t.MipLevels = 1; t.ArraySize = ST_SLICES + 1; t.Format = DXGI_FORMAT_R16_UINT; t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &st_tex))) { st_tex = NULL; rt_logf("hwgpu: no native textures (no memory)\n"); return 0; }
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)st_tex, NULL, &st_srv);
    return st_srv != NULL;
}
/* w x h texels to x, y of a slice; pitch: texels from line to line */
static void st_put(int slice, int x, int y, int w, int h, const uint16_t *px, int pitch) {
    const D3D11_BOX b = { (UINT)x, (UINT)y, 0, (UINT)(x + w), (UINT)(y + h), 1 };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)st_tex, (UINT)slice, &b, px, (UINT)pitch * 2, 0);
}
#endif
static unsigned st_bucket(uint64_t sum) { return (unsigned)(sum ^ sum >> 32) & 4095u; }
static int st_oldest(int w, int h) {   /* the texture of this size that no block is any more, unused the longest; 0 = none */
    int o = 0;
    for (int i = 1; i < st_nslot; i++)
        if (!st_slot[i].refs && st_slot[i].w == w && st_slot[i].h == h && (!o || (int32_t)(st_slot[i].last - st_slot[o].last) < 0)) o = i;
    if (!o) return 0;
    uint16_t *q = &st_find[st_bucket(st_slot[o].sum)];
    while (*q != o) q = &st_slot[*q].next;
    *q = st_slot[o].next;
    return o;
}
static int st_place(int w, int h) {   /* a slot for a new texture; 0 = full */
    const int tw = w / 64, th = h / 64, per = (4 / tw) * (4 / th);
    int p = -1, o;
    for (int i = 0; i < ST_PAGES; i++) {
        if (st_page[i].used && st_page[i].w == tw && st_page[i].h == th && st_page[i].n < per) { p = i; break; }
        if (p < 0 && !st_page[i].used) p = i;
    }
    /* another page only while there are plenty: they are for the other sizes too */
    if ((p < 0 || (!st_page[p].used && st_npage >= ST_PAGES / 2)) && (o = st_oldest(w, h)) != 0) return o;
    if (p < 0) return 0;
    if (!st_page[p].used) { st_page[p].used = 1; st_page[p].w = (uint8_t)tw; st_page[p].h = (uint8_t)th; st_page[p].n = 0; st_npage++; }
    const int n = st_page[p].n++, cols = 4 / tw;
    o = st_nslot++;
    st_slot[o].slice = (uint16_t)(p / 16); st_slot[o].w = (uint16_t)w; st_slot[o].h = (uint16_t)h;
    st_slot[o].x = (uint16_t)((p & 3) * 256 + n % cols * w); st_slot[o].y = (uint16_t)((p >> 2 & 3) * 256 + n / cols * h);
    return o;
}
static void st_clear(void) {
    memset(st_page, 0, sizeof st_page); memset(st_mat, 0, sizeof st_mat); memset(st_slot, 0, sizeof st_slot); memset(st_find, 0, sizeof st_find);
    st_nslot = 1; st_npage = 0; st_full++;
}
/* a picture the game uploaded to the screen, in native pixels: into the last slice, at its place on the screen */
static void st_blit(int x0, int y0, int x1, int y1) {   /* x1, y1 exclusive */
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1024) x1 = 1024;
    if (y1 > 512) y1 = 512;
    for (int y = y0, e; x0 < x1 && y < y1; y = e) {   /* the lines of each half lie together (gpu_tex_row) */
        e = y < 256 && y1 > 256 ? 256 : y1;
        st_put(ST_SLICES, x0, y, x1 - x0, e - y, gpu_tex_row(y) + x0, 1024);
    }
}
/* block k for a draw with this drawing area: what the shaders find it by (never 0), -1 = the store is full */
static int64_t st_get(unsigned k, int dx0, int dy0, int dx1, int dy1) {
    const uint32_t lim = mats[k].lim, d = mats[k].depth;
    const int bu = (int)(lim & 255), bv = (int)(lim >> 8 & 255), w = (int)(lim >> 16 & 255) - bu + 1, h = (int)(lim >> 24) - bv + 1;
    const int per = d == 0 ? 4 : d == 1 ? 2 : 1, px = (int)(mats[k].tp & 15) * 64 + bu / per, py = (int)(mats[k].tp >> 4 & 1) * 256 + bv;
    const int ww = w / per, cx = (int)(mats[k].clut & 0xFFFF), cy = (int)(mats[k].clut >> 16) & 511, nc = d == 0 ? 16 : d == 1 ? 256 : 0;
    const int drawn = (px <= dx1 && px + ww > dx0 && py <= dy1 && py + h > dy0) || (px + ww > 1024 && px + ww - 1024 > dx0 && py <= dy1 && py + h > dy0);
    int flat = 0, live = 1;
    if (drawn) {   /* its texels are being drawn right now. With a palette of a single colour they don't matter: the game's mark for "no texture"
                      (page 0, palette 1008, 511: all green), e.g. the walls of the cut level Be Bad) */
        flat = nc && !(cx <= dx1 && cx + nc > dx0 && cy <= dy1 && cy >= dy0) && cx + nc <= 1024;
        const uint16_t *pal = gpu_tex_row(cy) + cx;
        for (int i = 1; flat && i < nc; i++) flat = pal[i] == pal[0];
        live = flat;   /* else worked out for every batch */
    }
    const uint32_t g = flat ? st_gen(cx, cy, nc, 1) ^ 1u << 31 : st_gen(px, py, ww, h) + (nc ? st_gen(cx, cy, nc, 1) : 0);
    if (live && st_mat[k].slot && st_mat[k].live && st_mat[k].gen == g) return st_mat[k].addr;
    static uint16_t out[256 * 256];
    uint64_t sum = 1469598103934665603ull;
    for (int y = 0; y < h; y++) {
        const uint16_t *row = gpu_tex_row(py + y), *pal = gpu_tex_row(cy);
        uint16_t *o = out + (size_t)y * (size_t)w;
        if (flat) for (int x = 0; x < w; x++) o[x] = pal[cx];
        else if (d == 0) for (int x = 0; x < w; x++) o[x] = pal[(cx + (row[(px + (x >> 2)) & 1023] >> ((x & 3) * 4) & 15)) & 1023];
        else if (d == 1) for (int x = 0; x < w; x++) o[x] = pal[(cx + (row[(px + (x >> 1)) & 1023] >> ((x & 1) * 8) & 255)) & 1023];
        else for (int x = 0; x < w; x++) o[x] = row[(px + x) & 1023];
        for (int x = 0; x < w; x += 4) { uint64_t q; memcpy(&q, o + x, 8); sum = (sum ^ q) * 1099511628211ull; sum ^= sum >> 29; }
    }
    int o = st_mat[k].slot;
    if (o && st_slot[o].sum == sum) st_same++;
    else {
        if (o) { st_slot[o].refs--; st_slot[o].last = mat_batch; st_mat[k].slot = 0; }
        uint16_t *q = &st_find[st_bucket(sum)];
        for (o = *q; o && !(st_slot[o].sum == sum && st_slot[o].w == w && st_slot[o].h == h); o = st_slot[o].next) ;
        if (o) st_again++;
        else {
            if (!(o = st_place(w, h))) return -1;
            st_put(st_slot[o].slice, st_slot[o].x, st_slot[o].y, w, h, out, w);
            int solid = 1;   /* no see-through texel (0) in it */
            for (int i = 0; i < w * h && solid; i++) solid = out[i] != 0;
            st_slot[o].solid = (uint8_t)solid;
            st_slot[o].sum = sum; st_slot[o].next = *q; *q = (uint16_t)o;
            st_made++;
        }
        st_slot[o].refs++;
        st_mat[k].slot = (uint16_t)o;
    }
    st_mat[k].gen = g; st_mat[k].live = (uint16_t)live;
    /* where texel 0, 0 of the page would be, + 256 (it can lie left of or above the place) */
    st_mat[k].addr = (uint32_t)(st_slot[o].x - bu + 256) | (uint32_t)(st_slot[o].y - bv + 256) << 11 | (uint32_t)st_slot[o].slice << 22;
    return st_mat[k].addr;
}
static void st_log(void) {   /* once a batch */
    static int on = -1; static unsigned n; static uint32_t made, same, again, vr;
    if (on < 0) on = getenv("RUGRATS_NATIVETEXLOG") != NULL;
    if (!on || ++n % 600) return;
    rt_logf("native textures: %d blocks known, %d textures, %d of %d pages, last 600 batches: %u made, %u found again, %u unchanged, %u needed VRAM; emptied %u times\n",
            nmat - 1, st_nslot - 1, st_npage, ST_PAGES, st_made - made, st_again - again, st_same - same, st_vr - vr, st_full);
    made = st_made; same = st_same; again = st_again; vr = st_vr;
}

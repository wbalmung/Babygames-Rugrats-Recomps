/* Included by gpu_d3d11.c only, in place: uses its static state.
   Native textures (native renderer; RUGRATS_NATIVETEX=0 = off, RUGRATS_NATIVETEXLOG=1 = what it does). The PS1 way to read a texel:
   page + colour depth -> a word of VRAM -> a few bits of it -> the palette's row of VRAM -> the colour. Here every texture block in use
   (mats[]: page, palette, depth, place in the page) is worked out once, palette included, into a plain texture of its own (st), and the
   shaders read that. A block is worked out again only when the game wrote to its texels or its palette (cell counters) and
   the result differs. The GPU's copy of VRAM (vtex) is then only for what shows VRAM itself: pictures the game uploads to the screen
   (movies), and textures drawn by the game a moment ago (in the drawing area).
   st holds the PS1's 15-bit colours + bit 15 as they are (0 = see-through, bit 15 = semi-transparent), so nothing changes in the picture. */
#define ST_DIM 1024
#define ST_SLICES 8
#define ST_PAGES (ST_SLICES * 16)            /* 256 x 256 texels; each holds blocks of one size */
static ID3D11Texture2D *st_tex; static ID3D11ShaderResourceView *st_srv;
static struct { uint8_t w, h, used, n; } st_page[ST_PAGES];   /* block size and places in 64 texels */
static struct { uint32_t gen, addr; uint64_t sum; uint16_t x, y, slice, have; } st_mat[MAT_MAX];
static uint32_t st_cell[16][32], st_epoch = 1;                /* writes per 32 x 32 words of VRAM */
static uint32_t st_made, st_same, st_full, st_vr;             /* counters for the log */

static int st_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVETEX"); on = e ? atoi(e) != 0 : 1; }
    static int was;
    const int now = on && hw_native_on();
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
static int st_init(void) {
    static int tried;
    if (tried) return st_srv != NULL;
    tried = 1;
    D3D11_TEXTURE2D_DESC t = { 0 };
    t.Width = t.Height = ST_DIM; t.MipLevels = 1; t.ArraySize = ST_SLICES; t.Format = DXGI_FORMAT_R16_UINT; t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &st_tex))) { st_tex = NULL; rt_logf("hwgpu: no native textures (no memory)\n"); return 0; }
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)st_tex, NULL, &st_srv);
    return st_srv != NULL;
}
static int st_place(unsigned k, int w, int h) {   /* a free place for block k; 0 = full */
    const int tw = w / 64, th = h / 64, per = (4 / tw) * (4 / th);
    int p = -1;
    for (int i = 0; i < ST_PAGES; i++) {
        if (st_page[i].used && st_page[i].w == tw && st_page[i].h == th && st_page[i].n < per) { p = i; break; }
        if (p < 0 && !st_page[i].used) p = i;
    }
    if (p < 0) return 0;
    if (!st_page[p].used) { st_page[p].used = 1; st_page[p].w = (uint8_t)tw; st_page[p].h = (uint8_t)th; st_page[p].n = 0; }
    const int n = st_page[p].n++, cols = 4 / tw;
    st_mat[k].slice = (uint16_t)(p / 16);
    st_mat[k].x = (uint16_t)((p & 3) * 256 + n % cols * w); st_mat[k].y = (uint16_t)((p >> 2 & 3) * 256 + n / cols * h);
    return 1;
}
static void st_clear(void) { memset(st_page, 0, sizeof st_page); memset(st_mat, 0, sizeof st_mat); st_full++; }
/* block k for a draw with this drawing area: what the shaders find it by (never 0), 0 = read it from VRAM, -1 = the store is full */
static int64_t st_get(unsigned k, int dx0, int dy0, int dx1, int dy1) {
    const uint32_t lim = mats[k].lim, d = mats[k].depth;
    const int bu = (int)(lim & 255), bv = (int)(lim >> 8 & 255), w = (int)(lim >> 16 & 255) - bu + 1, h = (int)(lim >> 24) - bv + 1;
    const int per = d == 0 ? 4 : d == 1 ? 2 : 1, px = (int)(mats[k].tp & 15) * 64 + bu / per, py = (int)(mats[k].tp >> 4 & 1) * 256 + bv;
    const int ww = w / per, cx = (int)(mats[k].clut & 0xFFFF), cy = (int)(mats[k].clut >> 16) & 511, nc = d == 0 ? 16 : d == 1 ? 256 : 0;
    const int drawn = (px <= dx1 && px + ww > dx0 && py <= dy1 && py + h > dy0) || (px + ww > 1024 && px + ww - 1024 > dx0 && py <= dy1 && py + h > dy0);
    int flat = 0;
    if (drawn) {   /* its texels are being drawn right now. With a palette of a single colour they don't matter: the game's mark for "no texture"
                      (page 0, palette 1008, 511: all green), e.g. the walls of the cut level Be Bad) */
        if (!nc || (cx <= dx1 && cx + nc > dx0 && cy <= dy1 && cy >= dy0) || cx + nc > 1024) return 0;
        const uint16_t *pal = gpu_tex_row(cy) + cx;
        for (int i = 1; i < nc; i++) if (pal[i] != pal[0]) return 0;
        flat = 1;
    }
    const uint32_t g = flat ? st_gen(cx, cy, nc, 1) ^ 1u << 31 : st_gen(px, py, ww, h) + (nc ? st_gen(cx, cy, nc, 1) : 0);
    if (st_mat[k].have && st_mat[k].gen == g) return st_mat[k].addr;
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
    if (!st_mat[k].have && !st_place(k, w, h)) return -1;
    if (!st_mat[k].have || st_mat[k].sum != sum) {
        const D3D11_BOX b = { st_mat[k].x, st_mat[k].y, 0, (UINT)st_mat[k].x + (UINT)w, (UINT)st_mat[k].y + (UINT)h, 1 };
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)st_tex, st_mat[k].slice, &b, out, (UINT)w * 2, 0);
        st_made++;
    } else st_same++;
    st_mat[k].have = 1; st_mat[k].gen = g; st_mat[k].sum = sum;
    /* where texel 0, 0 of the page would be, + 256 (it can lie left of or above the place) */
    st_mat[k].addr = (uint32_t)(st_mat[k].x - bu + 256) | (uint32_t)(st_mat[k].y - bv + 256) << 11 | (uint32_t)st_mat[k].slice << 22;
    return st_mat[k].addr;
}
static void st_log(void) {   /* once a batch */
    static int on = -1; static unsigned n; static uint32_t made, same, vr;
    if (on < 0) on = getenv("RUGRATS_NATIVETEXLOG") != NULL;
    if (!on || ++n % 600) return;
    int pg = 0;
    for (int i = 0; i < ST_PAGES; i++) pg += st_page[i].used;
    rt_logf("native textures: %d blocks known, %d of %d pages, last 600 batches: %u made, %u unchanged, %u needed VRAM; emptied %u times\n",
            nmat - 1, pg, ST_PAGES, st_made - made, st_same - same, st_vr - vr, st_full);
    made = st_made; same = st_same; vr = st_vr;
}

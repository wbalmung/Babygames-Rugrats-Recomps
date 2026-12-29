/* Included by gpu.c only, in place: uses its static state.
   The game's texture images without the PS1's video memory (native renderer; RUGRATS_NATIVEIMG=0 = off, RUGRATS_NATIVEIMGLOG=1 = counts).
   The game loads a level's texture sheets, its font and the characters' eyes with the library's LoadImage (8009db08). The image is taken
   whole from game memory into a sheet of our own (tx_sheet), which the native textures (texstore.h) and texture packs read; the transfer to
   the PS1's GPU that follows is only counted, so the game's timing stays the same. An image that is already there costs nothing more.
   vram[] then lacks these images. What still reads it (save states, another renderer, pieces drawn on the CPU, the GPU's copy of VRAM)
   calls gpu_tx_sync first; what writes to that half in another way calls tx_leave: vram[] counts again until the next image.
   Only the lower half (lines 256-511): the upper one holds the game's two pictures. */
#define TX_Y 256
static uint16_t tx_sheet[(512 - TX_Y) * 1024];
static int tx_live, tx_d0 = 512, tx_d1 = -1;          /* the sheet counts; its lines vram[] lacks */
static int tx_own, tx_new;                            /* the transfer now running is only counted; it changed something */
static uint32_t tx_src; static int tx_want[4], tx_noted;   /* LoadImage was called: from, and x, y, w, h */
static unsigned tx_took, tx_same, tx_syncs, tx_left;

/* the texture words of line y (0-511), wherever they are now */
const uint16_t *gpu_tex_row(int y) {
    y &= 511;
    return tx_live && y >= TX_Y ? tx_sheet + (size_t)(y - TX_Y) * 1024 : vram + (size_t)y * 1024;
}
static void tx_dirty(int y0, int y1) { if (y0 < tx_d0) tx_d0 = y0; if (y1 > tx_d1) tx_d1 = y1; }
void gpu_tx_sync(void) {
    if (!tx_live || tx_d0 > tx_d1) return;
    const int y0 = tx_d0, y1 = tx_d1;
    tx_d0 = 512; tx_d1 = -1;
    memcpy(vram + (size_t)y0 * 1024, tx_sheet + (size_t)(y0 - TX_Y) * 1024, (size_t)(y1 - y0 + 1) * 2048);
    if (hw_s) hw_mark(y0, y1);
    tx_syncs++;
}
static void tx_leave(void) {
    if (!tx_live) return;
    gpu_tx_sync();
    tx_live = 0; tx_left++;
}
static void tx_drop(void) { tx_live = tx_own = tx_noted = 0; tx_d0 = 512; tx_d1 = -1; }   /* a save state brought its own vram[] */

int GAME_HOOK(8009db08, 800a00a4)(void) {   /* LoadImage(a0 = x, y, w, h; a1 = pixels), right before it sends them */
    for (int i = 0; i < 4; i++) tx_want[i] = (int16_t)mem_r16(cpu.r[4] + 2u * (uint32_t)i);
    tx_src = cpu.r[5];
    tx_noted = 1;
    return 0;
}
/* a transfer to VRAM starts (g.xx ...): 1 = the image is ours already */
static int tx_take(void) {
    static int on = -1, lg;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVEIMG"); on = e ? atoi(e) != 0 : 1; lg = getenv("RUGRATS_NATIVEIMGLOG") != NULL; }
    const int x = g.xx, y = g.xy, w = g.xw, h = g.xh, noted = tx_noted;
    const uint32_t a = tx_src & 0x1FFFFFFFu, bytes = (uint32_t)w * (uint32_t)h * 2;
    tx_noted = 0;
    if (!on || !noted || y < TX_Y || x + w > 1024 || y + h > 512 || g.mask_set || g.mask_check || !gpu_pic_on() || hw_target_h() > TX_Y) return 0;
    if (x != tx_want[0] || y != tx_want[1] || w != tx_want[2] || h != tx_want[3]) return 0;
    if ((a & 3) || (w * h & 1) || a + bytes > 0x800000u) return 0;
    if (!tx_live) { memcpy(tx_sheet, vram + TX_Y * 1024, sizeof tx_sheet); tx_live = 1; tx_d0 = 512; tx_d1 = -1; }
    const uint8_t *src = ram + a;
    uint16_t *to = tx_sheet + (size_t)(y - TX_Y) * 1024 + x;
    tx_new = 0;
    for (int j = 0; j < h && !tx_new; j++) tx_new = memcmp(to + (size_t)j * 1024, src + (size_t)j * (size_t)w * 2, (size_t)w * 2) != 0;
    if (tx_new) {
        hw_guard(x, y, x + w - 1, y + h - 1);   /* what is waiting to be drawn with the old one goes first */
        for (int j = 0; j < h; j++) memcpy(to + (size_t)j * 1024, src + (size_t)j * (size_t)w * 2, (size_t)w * 2);
        tx_dirty(y, y + h - 1);
        late_touch(x, y, x + w - 1, y + h - 1);
        tx_took++;
    } else tx_same++;
    if (lg && (tx_took + tx_same) % 300 == 1)
        rt_logf("native images: %u taken, %u were there already; vram[] brought up to date %u times, counted again %u times\n", tx_took, tx_same, tx_syncs, tx_left);
    return tx_own = 1;
}
static void tx_done(void) {   /* the counted transfer is over */
    void night_upload(int, int, int, int), tex_upload(int, int, int, int);
    tx_own = 0;
    night_upload(g.xx, g.xy, g.xw, g.xh);
    if (tx_new) tex_upload(g.xx, g.xy, g.xw, g.xh);
}

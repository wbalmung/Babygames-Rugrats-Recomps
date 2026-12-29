/* Included by gpu.c only, in place: uses its static state. */
/* The draw list (native renderer) instead of the PS1's ordering table and its chains of packets in game memory. Every link hook
   (hooks.c, seasonal.c) puts its piece here; when the game chains its table into a layer's list (80021ed0) the pieces are put in
   order and that list gets one packet, which names the batch. A packet nobody could make native keeps its place among them: if one
   is in the game's own table, each piece knows which packet was the bucket's first when it came.
   Order: buckets from far (2047) to near (0), the newest piece of a bucket first; then the first-person item (dl_top).
   RUGRATS_NATIVELIST=0 = off, RUGRATS_NATIVELISTLOG=1 = counts, and the packets that are still the game's */
#define DL_WORD 0xDB0000u     /* + the batch: what the packet of a list holds (gpu_draw_list) */
#define DL_MODE 0xDA0000u     /* only a drawing mode (e1), before a text */
#define DL_WINDOW 0xD90000u   /* that and a texture window (addr) */
#define DL_KEYS 2048
#define DL_POOL 32768
#define DL_OUT (1u << 17)
#define DL_TOP 8192
#define DL_BATCH 256
#define DL_TAB GAME_OT    /* the game's table: first, last packet of each bucket */
#define DL_USED (GAME_OT - 0x100u)   /* a bit per used bucket */
typedef struct { uint32_t addr, word, e1, saved; int next; uint8_t n, has_e1; } DlItem;   /* word 0: a packet of the game at addr, n words */
static DlItem dl_pool[DL_POOL], dl_out[DL_OUT], dl_topv[DL_TOP];
static int dl_head[DL_KEYS], dl_n, dl_top_n;   /* head: index + 1 */
static uint32_t dl_used[DL_KEYS / 32];
static unsigned dl_wr, dl_bwr, dl_serial, dl_native, dl_game;
static struct { uint32_t addr; unsigned at; int n; } dl_batch[DL_BATCH];
static int dl_lg;

int dl_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVELIST"); on = e ? atoi(e) != 0 : 1; dl_lg = getenv("RUGRATS_NATIVELISTLOG") != NULL; }
    return on && gpu_pic_on();
}
static int dl_add(int key, DlItem it) {
    if (dl_n >= DL_POOL) return 0;
    it.saved = mem_r32(DL_TAB + 8u * (uint32_t)key) & 0xFFFFFFu;
    it.next = dl_head[key];
    dl_pool[dl_n++] = it;
    dl_head[key] = dl_n;
    dl_used[key >> 5] |= 0x80000000u >> (key & 31);
    return 1;
}
/* a piece that never was a packet: the address the slots check (room_q, mesh_q) is a number of its own */
uint32_t dl_token(void) { return ++dl_serial << 2 & 0x7FFFFCu; }
int dl_put(int key, uint32_t word, uint32_t token, int n) {   /* n = the words its packet would have: the time it takes to send */
    const DlItem it = { token & 0x7FFFFCu, word, 0, 0, 0, (uint8_t)n, 0 };
    return key >= 0 && key < DL_KEYS && dl_add(key, it);
}
static void dl_mode(int key, uint32_t e1) {   /* a drawing mode by itself */
    const DlItem it = { 0, DL_MODE, e1, 0, 0, 1, 1 };
    dl_add(key, it);
}
/* a packet: the native piece it names, else its words as they are when it is drawn */
static DlItem dl_packet(uint32_t p) {
    const uint32_t n = mem_r32(p) >> 24;
    DlItem it = { p & 0x7FFFFCu, 0, 0, 0, 0, (uint8_t)n, 0 };
    int bad = 0;
    for (uint32_t i = 1; i <= n && !bad; i++) {
        const uint32_t w = mem_r32(p + 4 * i), k = w & 0xFFFF0000u;
        if (k == PIC_WORD || k == LOOSE_WORD || k == ROOM_WORD || k == MESH_WORD) { if (it.word) bad = 1; else { it.word = w; it.addr = (p + 4 * i) & 0x7FFFFCu; } }
        else if (w >> 24 == 0xE1 && !it.word && !it.has_e1) { it.e1 = w; it.has_e1 = 1; }
        else if (w >> 24 != 0 && w >> 24 != 5) bad = 1;
    }
    if (!bad && !it.word && it.has_e1) it.word = DL_MODE;
    if (bad || !it.word) { it.addr = p & 0x7FFFFCu; it.word = 0; it.has_e1 = 0; }
    return it;
}
/* packets first..last, linked together by the game (one: first == last) */
int dl_link(int key, uint32_t first, uint32_t last) {
    static uint32_t at[8192];
    int n = 0;
    if (!dl_on() || key < 0 || key >= DL_KEYS) return 0;
    for (uint32_t p = first;;) {
        if (n >= (int)(sizeof at / sizeof *at)) return 0;
        at[n++] = p;
        if (((p ^ last) & 0x7FFFFF) == 0) break;
        const uint32_t next = mem_r32(p) & 0xFFFFFF;
        if (next == 0 || next == 0xFFFFFF) return 0;
        p = 0x80000000u | next;
    }
    if (dl_n + n > DL_POOL) return 0;
    while (n) {
        const DlItem it = dl_packet(at[--n]);
        if (dl_lg && !it.word) {
            static unsigned c;
            if (++c <= 20 || c % 1000 == 0) rt_logf("draw list: a packet of the game, %d words, first %08x, from %08x (#%u)\n", it.n, mem_r32(at[n] + 4), cpu.r[31], c);
        }
        dl_add(key, it);
    }
    return 1;
}
static void dl_emit(DlItem *out, unsigned mask, unsigned *n, unsigned max, const DlItem *it) {
    if (*n >= max) return;
    out[(dl_wr * (mask != 0) + *n) & (mask ? mask : ~0u)] = *it;
    ++*n;
    if (it->word) dl_native++; else dl_game++;
}
/* everything linked so far, in drawing order; the pool and the game's table are empty after it. Returns the time the game's loop takes */
static unsigned dl_flatten(DlItem *out, unsigned mask, unsigned *n, unsigned max) {
    unsigned cyc = 4 + 63 * 8;
    for (int w = DL_KEYS / 32 - 1; w >= 0; w--) {
        const uint32_t theirs = mem_r32(DL_USED + 4u * (uint32_t)w), bits = theirs | dl_used[w];
        if (!bits) continue;
        for (int b = 31, seen = 0; b >= 0; b--) {
            if (!(bits >> (31 - b) & 1)) continue;
            if (!seen) { seen = 1; cyc += 8 * (unsigned)b; }   /* it stops after the last one in use */
            const int key = w * 32 + b;
            const uint32_t e = DL_TAB + 8u * (uint32_t)key, tail = mem_r32(e + 4) & 0xFFFFFF;
            uint32_t p = mem_r32(e) & 0xFFFFFF;
            int i = dl_head[key], guard = 0;
            for (;;) {
                while (i && (dl_pool[i - 1].saved == p || !p)) { dl_emit(out, mask, n, max, &dl_pool[i - 1]); i = dl_pool[i - 1].next; }
                if (!p || p == 0xFFFFFF || ++guard > 0x40000) break;
                const DlItem it = dl_packet(0x80000000u | p);
                if (dl_lg && !it.word) {
                    static unsigned c;
                    if (++c <= 20 || c % 1000 == 0) rt_logf("draw list: a packet of the game in its table, bucket %d, %d words, first %08x (#%u)\n", key, it.n, mem_r32(0x80000004u | p), c);
                }
                dl_emit(out, mask, n, max, &it);
                p = p == tail ? 0 : mem_r32(0x80000000u | p) & 0xFFFFFF;
            }
            dl_head[key] = 0;
            mem_w32(e, 0);
        }
        dl_used[w] = 0;
        if (theirs) mem_w32(DL_USED + 4u * (uint32_t)w, 0);
    }
    dl_n = 0;
    return cyc;
}
void dl_clear(void) { memset(dl_head, 0, sizeof dl_head); memset(dl_used, 0, sizeof dl_used); dl_n = dl_top_n = 0; }
static void text_drop(void);
void dl_reset(void) { dl_clear(); text_drop(); memset(dl_batch, 0, sizeof dl_batch); }   /* a state was loaded */
/* what is linked between dl_top(0) and dl_top(1) is drawn after the rest of its layer (hooks.c vm_top_draw) */
int dl_top(int end) {
    static int head[DL_KEYS]; static uint32_t used[DL_KEYS / 32]; static int base;
    static DlItem *keep;
    if (!end) {
        if (!dl_on() || !keep && !(keep = malloc(sizeof dl_pool))) return 0;
        memcpy(head, dl_head, sizeof head); memcpy(used, dl_used, sizeof used); base = dl_n;
        memcpy(keep, dl_pool, (size_t)base * sizeof *keep);
        memset(dl_head, 0, sizeof dl_head); memset(dl_used, 0, sizeof dl_used); dl_n = 0;
        return 1;
    }
    unsigned n = 0;
    dl_flatten(dl_topv + dl_top_n, 0, &n, (unsigned)(DL_TOP - dl_top_n));
    dl_top_n += (int)n;
    memcpy(dl_head, head, sizeof head); memcpy(dl_used, used, sizeof used); dl_n = base;
    memcpy(dl_pool, keep, (size_t)base * sizeof *keep);
    return 1;
}
/* the last n pieces of dl_out as one packet in front of `list` */
static uint32_t dl_node(uint32_t list, unsigned n) {
    const unsigned b = dl_bwr++ % DL_BATCH;
    uint32_t p = mem_r32(GAME_PKT);   /* the game's packet memory, as 800220a8 takes it */
    if ((int32_t)mem_r32(GAME_PKT + 8) < (int32_t)(p + 8)) {
        p = mem_r32(GAME_PKT + 4);
#ifdef GAME_PKT_WRAP
        mem_w32(GAME_PKT + 8, mem_r32(GAME_PKT + 12)); mem_w32(GAME_PKT_WRAP, 1);   /* as nativemesh.h room_packet_at */
#endif
    }
    mem_w32(GAME_PKT, p + 8);
    mem_w32(p, 1u << 24 | (list & 0xFFFFFFu));
    mem_w32(p + 4, DL_WORD | b);
    dl_batch[b].addr = (p + 4) & 0x7FFFFCu; dl_batch[b].at = dl_wr; dl_batch[b].n = (int)n;
    dl_wr += n;
    return p;
}
/* the game chains its table in front of `list`: 0 = nothing of ours in it, else the new list */
uint32_t dl_merge(uint32_t list) {
    if (!dl_n && !dl_top_n) return 0;
    unsigned n = 0;
    cpu.cycles += dl_flatten(dl_out, DL_OUT - 1, &n, DL_OUT / 4);
    for (int i = 0; i < dl_top_n; i++) dl_emit(dl_out, DL_OUT - 1, &n, DL_OUT / 4, &dl_topv[i]);
    dl_top_n = 0;
    const uint32_t p = dl_node(list, n);
    if (dl_lg) {
        static unsigned c;
        if (++c % 600 == 0) rt_logf("draw list: batch %u: %u pieces; so far %u native, %u packets of the game\n", c, n, dl_native, dl_game);
    }
    return p;
}
/* a packet of a layer's list, n words (hw.c): 1 = it stood for a batch, now drawn */
int gpu_draw_list(uint32_t pkt, int n) {
    if (n != 1 || g.xfer || g.fifo_n) return 0;
    const uint32_t src = (pkt + 4) & 0x7FFFFCu, w = mem_r32(0x80000000u | src);
    const unsigned b = w & 0xFFFFu;
    if ((w & 0xFFFF0000u) != DL_WORD || b >= DL_BATCH || dl_batch[b].addr != src) return 0;
    if (dl_wr - dl_batch[b].at <= DL_OUT) for (int i = 0; i < dl_batch[b].n; i++) {
        const DlItem it = dl_out[(dl_batch[b].at + (unsigned)i) & (DL_OUT - 1)];
        cpu.cycles += it.n + 1u;   /* the time the list takes to send, as ever */
        gpu_src_addr = it.addr;
        if (it.has_e1) set_texpage(it.e1);
        switch (it.word & 0xFFFF0000u) {
        case ROOM_WORD: room_mark(it.word); break;
        case LOOSE_WORD: loose_mark(it.word); break;
        case PIC_WORD: pic_mark(it.word); break;
        case MESH_WORD: mesh_mark(it.word); break;
        case DL_MODE: break;
        case DL_WINDOW: set_window(it.addr); break;
        default:
            for (uint32_t j = 1; j <= it.n; j++) { gpu_src_addr = (it.addr + 4 * j) & 0x7FFFFCu; gpu_gp0(mem_r32(0x80000000u | gpu_src_addr)); }
        }
    }
    cpu.cycles -= 2;
    gpu_src_addr = src;
    return 1;
}

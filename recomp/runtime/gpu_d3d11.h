/* D3D11 hardware renderer for the hi-res picture (see gpu_d3d11.c). */
#pragma once
#include <stdint.h>

/* one vertex; positions in hi-res pixels (software coordinates), colours 0..255, uv in texels */
typedef struct {
    float x, y;
    float r, g, b;
    float u, v;
    uint32_t clut;   /* clutx | cluty << 16 (fill: the 15-bit colour) */
    uint32_t tpage;  /* tpx/64 | (tpy/256) << 4 | twmx << 8 | twmy << 13 | twox << 18 | twoy << 23 */
    uint32_t flags;  /* HWF_* */
    uint32_t uvlim;  /* umin | vmin << 8 | umax << 16 | vmax << 24; rects: u0 | v0 << 8 */
    float z;         /* depth check value (HW_DM_*): larger = nearer, 0 = nothing */
    float zn;        /* HW_DM_WNT room pieces: the near candidate depth (same scale as z) for room over object, else 0 */
    float pw;        /* perspective weight (1/z) for perspective-correct uv, 0 = affine (opt.perspective) */
    uint32_t rep;    /* texture pack (texpack.c tex_tag, set in hw_add): record id | region width << 16, 0 = none */
    uint32_t rrect;  /* region x | y << 10 | height << 19 (VRAM words) */
} HwVert;

void tex_tag(HwVert *tri, int dx0, int dy0, int dx1, int dy1);   /* texpack.c: rep / rrect of one triangle */
int tex_active(void);              /* texpack.c: a pack is in use or textures are dumped */
void tex_bind(void *ctx);          /* texpack.c: atlas (t2), records (t3), sampler (s0) */

/* depth check modes of a draw: none / write z always (room geometry, fills with z 0) / keep the pixel only where
   it is not more than the depth gap behind the stored depth (world objects; ps_test widens z per pixel) */
enum { HW_DM_NONE, HW_DM_WRITE, HW_DM_TEST, HW_DM_CLEAR, HW_DM_WNT, HW_DM_HUD, HW_DM_HTEST, HW_DM_TW };   /* CLEAR: fills (depth 0 = nothing);
   TW: object tested like TEST, then stores its own depth pushed back by (room gap - object gap) (opt.objsort);
   WNT: room piece with an unsure corner depth: writes depth like WRITE but is never hidden by the room test;
   HUD: 2D overlay drawn after the 3D scene, writes depth 1.0 (nothing later with 3D corners paints over it);
   HTEST: polygon with some 3D corners but no usable depth: hidden only on HUD pixels */

enum {
    HWF_DEPTH = 3, HWF_TEX = 4, HWF_RAW = 8, HWF_SEMI = 16, /* semi mode at bits 5-6 */
    HWF_DITHER = 128, HWF_MASK = 256, HWF_RECT = 512, HWF_FLIPX = 1024, HWF_FLIPY = 2048,
    HWF_FILL = 1 << 12, HWF_BLIT = 2 << 12,
    HWF_FULL = 1 << 14,  /* shaded colour kept at full precision (no 5-bit truncation; opt.dither 2) */
    HWF_BACK = 1 << 15   /* TW face that stores model id OID_BACKID in oz (gpu.c back_store; shader OZID) */
};

int hw_begin(int s);               /* create / resize the hi-res target at s x; 0 = not available */
void hw_end(void);
int hw_scale(void);
int hw_target_h(void);   /* lines of VRAM the target covers from the top: 512, native renderer 256 */                /* 0 when off */
int hw_samples_req(void);          /* MSAA samples asked for when the target was made (gpu_msaa then) */
int hw_samples(void);              /* MSAA samples in use (1 = off; lower than asked when not supported), 0 = no target */
/* add triangles (n multiple of 3) with the native drawing area clip (inclusive), sub = semi mode 2 pair,
   dm = depth mode (HW_DM_*) */
void hw_add(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1);
void hw_note_read(int x0, int y0, int x1, int y1); /* native area queued draws read (texture/CLUT/blit) */
void hw_guard(int x0, int y0, int x1, int y1);     /* native VRAM is about to be written here */
void hw_touch(int x0, int y0, int x1, int y1);     /* the same area for the native textures (texstore.h) */
void hw_blit_later(int x, int y, int w, int h);    /* an upload was written: it goes into the hi-res picture, if anything needs it there (gpu_blit) */
void gpu_blit(int x, int y, int w, int h);
int hw_native_on(void);                            /* gpu.c: the native renderer is on */
void hw_mark(int y0, int y1);                      /* native rows changed (upload before next draws) */
int hw_deco(void);   /* 1 = this renderer sorts OID_DECOR models (hw.h) in its depth buffer (gpu_sdl.c) */
/* models kept on the GPU (gpu_sdl.c, gpu_d3d11.c; seasonal.c hanging decorations): triangles with a flat colour each, uploaded once.
   m: native VRAM x * w, y * w and w (= camera z) from the model's x, y, z, 1. cover: screen triangles (as for hw_add)
   that hide at least everything the model paints; they only decide the order of the draws */
typedef struct { float x, y, z; uint8_t c[4]; } HwMeshVert;
int hw_mesh_on(void);              /* 1 = this renderer can */
int hw_mesh_set(int id, const HwMeshVert *v, int n);   /* id 0..HW_MESHES-1, clockwise on screen = front; 0 = failed */
void hw_mesh_add(int id, const float m[12], const HwVert *cover, int ncover, int dm, int cx0, int cy0, int cx1, int cy1);
#define HW_MESHES 32
/* native rooms (experiment, opt.native_rooms, D3D11 only): a piece of a room straight from the level's own mesh, in the
   piece's own units, textured from the VRAM copy with perspective, sorted by a real depth buffer of its own; it also
   writes the room depth the polygons (objects) are tested against. flags / tpw = bits or-ed into every vertex' a[2] / a[1] */
typedef struct { float x, y, z, r, g, b, u, v; uint32_t a[4]; float pl[4]; } HwRoomVert;   /* a: clut, tpage, flags, uvlim as in HwVert;
   pl: not 0 = drawn only while the eye is on the negative side of this plane (bent quads) */
int hw_room_on(void);
int hw_room_set(int id, const HwRoomVert *v, int n, int nback, int nglass);   /* id 0..HW_ROOMS-1, clockwise on screen = front; 0 = failed;
   nback: the last vertices are back faces, drawn only with twosided 3; nglass: after the n come this many of see-through faces */
void hw_room_add(int id, const float m[12], uint32_t flags, uint32_t tpw, int twosided, int cx0, int cy0, int cx1, int cy1);
/* twosided: 0 / 1 = a room piece; HWR_OBJ = a native object (hooks.c obj_native), nearer by the room gap when sorted against
   the rooms; HWR_BACK = with its back faces, four gaps further away (as gpu.c RUGRATS_BACKZ); HWR_NEAR = near the camera:
   that gap is worked out per pixel, and it is stored in the object depth (oz); HWR_ACTOR = a character: a little nearer still */
enum { HWR_BACK = 1, HWR_OBJ = 2, HWR_NEAR = 4, HWR_ACTOR = 8, HWR_GLASS = 16 /* set by hw_glass_add */, HWR_LOOSE = 32, HWR_SOLID = 64, HWR_FLAT = 128 /* and by hw_loose_add */,
       HWR_BODY = 256, HWR_LOW = 512 /* a posed parent's body, and their legs: hidden behind the body up to 100 units in front of it (gpu.c POSED_LOW_GAP) */,
       HWR_ICON = 1024 /* a 3D icon of the HUD or a menu: sorted within itself only; bits 16-23: pieces with the same number (not 0) are one item */,
       HWR_PICK = 2048 /* solid, but only the faces listed (hw_glass_add): n front ones, nsub back ones */ };
/* the see-through faces of a native object: n + nsub numbers of its glass vertices, back to front (the nsub last ones darken: semi mode 2) */
void hw_glass_add(int id, const float m[12], uint32_t flags, uint32_t tpw, int twosided, const uint16_t *ix, int n, int nsub, int cx0, int cy0, int cx1, int cy1);
/* loose polygons of the world (shadows, sprites, particles): corners in camera space, m = the projection. solid = no semi
   (writes the depth), sub = semi mode 2, nearer = camera units nearer than an object at the same depth, -1 = no depth at all (sky, overlays: over what is there) */
void hw_native_new(void);   /* the next native piece starts a new picture: forget their depth */
void hw_loose_add(const float m[12], uint32_t flags, uint32_t tpw, const HwRoomVert *v, int n, int solid, int sub, float nearer, int cx0, int cy0, int cx1, int cy1);
#define HW_ROOMS 4096
void hw_copy(int sx, int sy, int dx, int dy, int w, int h);
void hw_flush(void);
const uint16_t *hw_readback(void); /* whole hi-res VRAM as 15-bit (slow; menu / test shots) */
int hw_read_rgb32(int x, int y, int w, int h, uint32_t *out); /* a part of it (hi-res pixels) in full colour, 0x00RRGGBB; 0 = can't */
int hw_read_native(int x0, int y0, int x1, int y1, uint16_t *out); /* native rect of the target -> out (pitch 1024) */
void hw_present(int sx, int sy, int w, int h, int dx, int dy, int dw, int dh, int smooth, int sync, int tear);
/* occlusion boxes: triangles (x, y hi-res pixels, z room depth scale; other fields unused) tested against the room
   depth of the batch they are added in; hw_occl_hidden = newest result recent and hidden, none visible for `hold` presents */
void hw_occl_add(uint32_t id, const HwVert *v, int n, int cx0, int cy0, int cx1, int cy1);   /* id: any non-zero key */
int hw_occl_hidden(uint32_t id, int hold);
int hw_occl_seen(uint32_t id, int age);   /* newest result is visible and at most `age` presents old */
void hw_occl_reset(void);         /* forget every result (state load) */
double hw_gpu_ms(void);            /* recent GPU time of a frame's final batch + present draw (ms, averaged), 0 = unknown */

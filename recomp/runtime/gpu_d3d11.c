/* D3D11 hardware renderer for the hi-res picture.

   The native 1024x512 VRAM is still drawn exactly on the CPU (gpu.c): texture reads, VRAM copies and CPU
   readback come from it, as with the software shadow. This file replaces the software shadow: the hi-res
   VRAM is a GPU render target (RGBA8, 5-bit values / 31, mask bit in alpha) and every drawing command is
   drawn into it by a pixel shader that does the PS1's texel / CLUT / texture window / shading / dither
   logic, reading textures from a copy of the native VRAM (R16_UINT) that is re-uploaded (dirty rows) at
   each flush.

   Ordering: draws are batched. A native write into an area that batched draws still read (texture, CLUT,
   upload blit) flushes the batch first, so each draw sees the native VRAM as it was when it was queued
   (the same rule as the software shadow's guard_rect).

   Semi-transparency: modes 0, 1, 3 use dual-source blending (dest factor per pixel, so opaque texels in a
   semi-transparent primitive stay opaque). Mode 2 (subtract) is drawn twice: opaque texels with blending
   off, then semi texels with reverse subtract. The mask check bit (GP0 E6) is not emulated here. */
#include "plat.h"
#ifdef PLAT_D3D11   /* else gpu_none.c stands in (CPU renderer only) */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_d3d11.h"
#include "present_d3d11.h"

void rt_logf(const char *fmt, ...);
extern uint16_t vram[512 * 1024];
const uint16_t *gpu_tex_row(int y); void gpu_tx_sync(void);   /* teximg.h */

static const char hw_src[] =
    /* MS = the MSAA build of every shader here (ms_init). The single-sample build must stay token for token what
       it was: even an untaken branch changed its float code (2026-11-15, ~100 pixels per frame). */
    "#ifdef MS\n"
    "#define HP 0.0\n"
    "#else\n"
    "#define HP 0.5\n"
    "#endif\n"
    "cbuffer C : register(b0) { float4 rt; uint4 cfg; float4 ex; uint4 cf2; };\n" /* rt: 2/W, 2/H, 1/s, 0.5/s; cfg: s, pass; cf2.x: anisotropic taps (1 = off), cf2.y: bit 0 show them, from bit 1 the VRAM column the picture starts at */
    "struct VI { float2 p : POS; float3 c : COLOR0; float2 t : TEXCOORD0; uint4 a : ATTR0; float z : DEPTH0; float zn : DEPTH1; float pw : DEPTH2;\n"
    "            uint2 r : ATTR1; };\n"
    /* NR = the build for native rooms (vs_room): the GPU interpolates colour and texture position with perspective */
    "#ifdef NR\n"
    "#define NP\n"
    "#else\n"
    "#define NP noperspective\n"
    "#endif\n"
    "struct P { float4 p : SV_Position; NP float3 c : COLOR0; NP float3 tw : TEXCOORD0;\n"
    "           nointerpolation uint4 a : ATTR0; NP float zn : DEPTH1; nointerpolation uint2 r : ATTR1; };\n"
    /* +0.5: the pixel centre of hi-res pixel X lands on software coordinate X (same coverage and attributes) */
    /* MSAA (MS): HP 0 instead of +0.5, so screen-aligned edges (fills, sprites, HUD, frame border) cover whole
       pixels in every sample; shade() takes the texel position back to the old point instead */
    "P vs_main(VI i) { P o; o.p = float4((i.p.x + HP) * rt.x - 1, 1 - (i.p.y + HP) * rt.y, i.z, 1);\n"
    "  float w = i.pw > 0 ? i.pw : 1.0;\n" /* perspective: uv * w and w, divided per pixel (w 1 = affine, exact) */
    "  o.c = i.c; o.tw = float3(i.t * w, w); o.a = i.a; o.zn = i.zn; o.r = i.r; return o; }\n"
    /* models kept on the GPU (hw_mesh_*, as vs_mesh in gpu_sdl.hlsl): x * w, y * w, w = camera z from the model's
       position; the GPU divides and clips. z / w = 64 / camera z, the same depth value as the polygons' */
    "cbuffer M : register(b1) { float4 mx; float4 my; float4 mw; uint4 mf; float4 me; };\n"
    "struct MI { float3 p : POS; float4 c : COLOR0; };\n"
    "P vs_mesh(MI i) { float4 v = float4(i.p, 1); P o;\n"
    "  float w = dot(mw, v), x = dot(mx, v) + HP * w, y = dot(my, v) + HP * w;\n"
    "  o.p = float4(x * rt.x - w, w - y * rt.y, 64, w);\n"
    "  o.c = i.c.rgb * 255.0; o.tw = float3(0, 0, 1); o.a = uint4(0, 0, mf.x, 0); o.zn = 0; o.r = uint2(0, 0); return o; }\n"
    "struct RI { float3 p : POS; float3 c : COLOR0; float2 t : TEXCOORD0; uint4 a : ATTR0; float4 pl : PLANE0; };\n"
    "#ifdef NR\n"
    "Buffer<uint4> mb : register(t6);\n"   /* texture packs: rep, rrect of each texture block (mat_tag), its number in the top half of a.z */
    "#endif\n"
    "P vs_room(RI i) { float4 v = float4(i.p, 1); P o;\n"
    "  float w = dot(mw, v), x = dot(mx, v) + HP * w, y = dot(my, v) + HP * w;\n"
    "  o.p = float4(x * rt.x - w, w - y * rt.y, mf.z == 0u ? 64.0 : 64.0 * w / max(w + asfloat(mf.z), 1.0), w);\n"   /* mf.z: camera units further away */
    "  if (any(i.pl != 0) && dot(i.pl, me) >= 0) o.p = float4(0, 0, -1, 1);\n"   /* me: the eye in the model's space, times the matrix' determinant */
    "  o.c = i.c; o.tw = float3(i.t, 1); o.a = uint4(i.a.x, i.a.y | mf.y, (i.a.z & 0xFFFFu) | mf.x, i.a.w); o.zn = 0; o.r = uint2(0, 0);\n"
    "#ifdef NR\n"
    "  if (i.a.z >> 16) { uint4 m = mb.Load(int(i.a.z >> 16)); o.r = m.xy;\n"
    "    if (m.z != 0u && (mf.y >> 8) == 0u) { o.a.x = m.z; o.a.y |= 0x10000000u; } }\n"
    "#endif\n"
    "  return o; }\n"
    "Texture2D<uint> vr : register(t0);\n"
    /* texture packs (texpack.c): atlas slices, 2 float4 per record {atlas rect}, {slice, half texel} */
    "Texture2DArray<float4> ta : register(t2);\n"
    "Buffer<float4> rb : register(t3);\n"
    "SamplerState sl : register(s0);\n"
    "uint V(int x, int y) { return vr.Load(int3(x & 1023, y & 511, 0)); }\n"
    /* native textures (texstore.h): texel u, v of a page, palette included; a = where the block is (tpage bit 28 set) */
    "Texture2DArray<uint> st : register(t4);\n"
    "uint NT(int u, int v, uint a) { return st.Load(int4(int(a & 2047u) - 256 + u, int((a >> 11) & 2047u) - 256 + v, int(a >> 22), 0)); }\n"
    "float4 C15(uint c) { return float4(float(c & 31u), float((c >> 5) & 31u), float((c >> 10) & 31u),\n"
    "                                   float((c >> 15) & 1u) * 31.0) / 31.0; }\n"
    "static const int DT[16] = { -4, 0, -3, 1, 2, -2, 3, -1, -3, 1, -4, 0, 3, -1, 2, -2 };\n"
    "struct O { float4 c : SV_Target0; float4 f : SV_Target1; };\n"
    "O shade(P i);\n"
    "O ps_main(P i) { return shade(i); }\n"
    /* depth check testers (world objects): z = iz / 64; pass while the stored room depth <= iz / (1 - iz * k)
       (k = gap / 4096 in cfg.z), i.e. not more than the gap behind it */
    "struct OT { float4 c : SV_Target0; float4 f : SV_Target1; float d : SV_Depth; };\n"
    "OT ps_test(P i) {\n"
    "  O o = shade(i); OT t; t.c = o.c; t.f = o.f;\n"
    "  float iz = i.p.z * 64.0, k = iz * asfloat(cfg.z);\n"
    "  t.d = k >= 0.999 ? 1.0 : min(iz / (1.0 - k) / 64.0, 1.0);\n"
    "  return t;\n"
    "}\n"
    /* HUD protection (HTEST, and unsure room pieces): depth 0.999 fails only against HUD pixels (depth 1.0); real
       depths are iz / 64, far below. Tested, never written. */
    "OT ps_h(P i) {\n"
    "  O o = shade(i); OT t; t.c = o.c; t.f = o.f; t.d = 0.999;\n"
    "  return t;\n"
    "}\n"
    /* object sort fix (opt.objsort, gpu.c hr_oz): object depth in its own R32_FLOAT target `oz` (t1 while colour is
       drawn). Objects (TEST / TW) are also hidden where oz is nearer than iz / (1 - iz * k) (same gap rule). */
    /* MSAA (compiled with MS defined): oz is multi-sample and its readers run per sample (SV_SampleIndex) */
    "#ifdef MS\n"
    "#define SIP , uint si : SV_SampleIndex\n"
    "#define SI si\n"
    "Texture2DMS<float> oz : register(t1);\n"
    "float OZL(float2 p, uint s) { return oz.Load(int2(p), s); }\n"
    "#else\n"
    "#define SIP\n"
    "#define SI 0u\n"
    "Texture2D<float> oz : register(t1);\n"
    "float OZL(float2 p, uint s) { return oz.Load(int3(int2(p), 0)); }\n"
    "#endif\n"
    /* props in front of props (gpu.c gpu_propsort, cf2.z): a still prop's pixel (flag bit 29 + model id) stores its id
       with bit 12 like a character's, so a later still prop face of another model clearly behind it is hidden like
       one behind a character; its own model still matches (id | 0x1000) */
    "#define SAME(oi, id) ((id) != 0u && ((oi) == (id) || (cf2.z != 0u && (oi) == ((id) | 0x1000u))))\n"
    /* posed parents (hooks.c, model ids 4093..4095): stored with their own small gap (cf2.w = gpu_posed_k) */
    "float OZK(P i) { return ((i.a.z >> 16) & 0xFFFu) >= 4091u ? asfloat(cf2.w) : asfloat(cfg.w); }\n"
    /* back-facing faces (gpu.c back_store, flag HWF_BACK): the reserved id 4089 (OID_BACKID), only for room over object */
    "uint OZID(P i) { if ((i.a.z & 0x8000u) != 0u) return 4089u; uint id = (i.a.z >> 16) & 0x1FFFu;\n"
    "  return id | (cf2.z != 0u && id != 0u && (i.a.z & 0x20000000u) != 0u ? 0x1000u : 0u); }\n"
    /* MSAA: the oz readers shade once per pixel and test oz for every sample, writing the passing samples as
       SV_Coverage (ANDed with the raster coverage by the hardware). They used to run per sample (SV_SampleIndex),
       which made 4x MSAA shade objects and most room pixels 4 times: 9x + 4x MSAA 4.3 -> ~3 ms GPU (goose level,
       2026-11-15). Depth tests use the pixel centre's depth, like every other MS shader. */
    /* posed parent low parts (hooks.c: Stu's legs, id 4092) are hidden behind his body (4093) even when up to 100
       camera units in front of it (gpu.c POSED_LOW_GAP; 0.0244 = 100 / 4096) */
    /* ...and behind Stu's crate (id 4091) where it is nearer by true depth (gpu.c POSED_CRATE_GAP; 2 / 4096) */
    "bool lowhid(float iz, uint id, float o) {\n"
    "  if ((id & 0xFFFu) != 4092u || o <= 0) return false;\n"
    "  uint lo = asuint(o) & 0xFFFu;\n"
    "  float g = lo == 4093u ? 0.0244140625 : lo == 4091u ? 0.00048828125 : -1.0;\n"
    "  float k = iz * (asfloat(cfg.z) - g);\n"
    "  return g >= 0 && k < 0.999 && iz / (1.0 - k) < o;\n"
    "}\n"
    /* garlands and lights (hw.h OID_DECOR): not behind each other (GLD), but behind any other model, and those behind
       them (GLX) */
    "#define GLD(oi, id) (((oi) & 0xFFFu) == 4088u && ((id) & 0xFFFu) == 4088u)\n"
    "#define GLX(oi, id) ((((oi) & 0xFFFu) == 4088u) != (((id) & 0xFFFu) == 4088u) && (oi) != 0u && (oi) != 4089u && (id) != 0u)\n"
    "bool ohid(P i, float o) {\n"
    "  float iz = i.p.z * 64.0, k = iz * asfloat(cfg.z);\n"
    "  uint id = (i.a.z >> 16) & 0x1FFFu, oi = asuint(o) & 0x1FFFu;\n"
    "  if (lowhid(iz, id, o)) return true;\n"
    /* a shadow on the floor (gpu.c shadowfix: still prop bit, no model id) under a native character (4088 | 0x1000), which is
       painted before it: never over the feet, also where the soles are up to 48 units inside the floor */
    "  if (oi == 8184u && id == 0u && (i.a.z & 0x20000000u) != 0u) { float ks = iz * 24.0 / 4096.0; return ks < 0.999 && iz / (1.0 - ks) < o; }\n"
    "  if (o > 0 && k < 0.999 && iz / (1.0 - k) < o && !GLD(oi, id) &&\n"
    "      (SAME(oi, id) || GLX(oi, id) || ((oi & 0x1000u) != 0u && (i.a.z & 0x20000000u) != 0u) ||\n"
    "       (oi != 0u && oi != 4089u && (i.a.z & 0x80000000u) != 0u))) {\n"
    "    float kf = iz * (asfloat(cfg.z) + ex.w);\n"
    "    if (SAME(oi, id) || GLX(oi, id) || (i.a.z & 0x40000000u) == 0u || (kf < 0.999 && iz / (1.0 - kf) < o)) return true;\n"
    "  }\n"
    "  return false;\n"
    "}\n"
    "#ifdef MS\n"
    "struct OTM { float4 c : SV_Target0; float4 f : SV_Target1; float d : SV_Depth; uint m : SV_Coverage; };\n"
    "struct OM { float4 c : SV_Target0; float4 f : SV_Target1; uint m : SV_Coverage; };\n"
    "uint NSM() { uint w, h, n; oz.GetDimensions(w, h, n); return n; }\n"
    "OTM ps_to(P i) {\n"
    "  OT t = ps_test(i); uint m = 0u, n = NSM();\n"
    "  [loop] for (uint s = 0u; s < n; s++) if (!ohid(i, OZL(i.p.xy, s))) m |= 1u << s;\n"
    "  if (m == 0u) discard;\n"
    "  OTM r; r.c = t.c; r.f = t.f; r.d = t.d; r.m = m; return r;\n"
    "}\n"
    "#else\n"
    "OT ps_to(P i SIP) {\n"
    "  OT t = ps_test(i);\n"
    "  float iz = i.p.z * 64.0, k = iz * asfloat(cfg.z), o = OZL(i.p.xy, SI);\n"
    /* model id: faces of the same model hide each other; a character's pixel (bit 12, OID_ACTOR) also hides faces
       of still props (flag bit 29 = OID_STATIC of the polygon, gpu.c exec_poly) */
    "  uint id = (i.a.z >> 16) & 0x1FFFu, oi = asuint(o) & 0x1FFFu;\n"
    "  if (lowhid(iz, id, o)) discard;\n"
    "  if (o > 0 && k < 0.999 && iz / (1.0 - k) < o && !GLD(oi, id) &&\n"
    "      (SAME(oi, id) || GLX(oi, id) || ((oi & 0x1000u) != 0u && (i.a.z & 0x20000000u) != 0u) ||\n"
    /* glass drawn at the end of the list (bit 31, OID_GLASS, gpu.c glass_q): behind ANY stored model pixel */
    "       (oi != 0u && oi != 4089u && (i.a.z & 0x80000000u) != 0u))) {\n"
    /* floor-like still prop faces (bit 30, OID_FLOOR): only when also past the floor gap (ex.w = gpu_floor_k) */
    "    float kf = iz * (asfloat(cfg.z) + ex.w);\n"
    "    if (SAME(oi, id) || GLX(oi, id) || (i.a.z & 0x40000000u) == 0u || (kf < 0.999 && iz / (1.0 - kf) < o)) discard;\n"
    "  }\n"
    "  return t;\n"
    "}\n"
    "#endif\n"
    /* oz draws (render target = oz): TW store iz / (1 - iz * k2), k2 = (room gap - object gap) / 4096 in cfg.w (blend
       MAX); room pieces and fills clear it (0) where they paint. SV_Depth as in their colour draw (ps_test / ps_h). */
    "struct OZ { float o : SV_Target0; float d : SV_Depth; };\n"
    "OZ ps_ow(P i) {\n"
    "  OT t = ps_test(i); OZ z; z.d = t.d;\n"
    "  float iz = i.p.z * 64.0, k = iz * OZK(i);\n"
    "  z.o = asfloat((asuint(k >= 0.99 ? 1e29 : iz / (1.0 - k)) & ~0x1FFFu) | OZID(i));\n"
    "  return z;\n"
    "}\n"
    "OZ ps_oc(P i) { OT t = ps_test(i); OZ z; z.d = t.d; z.o = 0; return z; }\n"
    "OZ ps_och(P i) { O o = shade(i); OZ z; z.d = 0.999; z.o = 0; return z; }\n"
    /* room over object (gpu.c gpu_room_obj): a room pixel is left out where the stored object pixel is nearer than
       it (oz holds iz pushed by k2; ex.x = k2 - gap / 4096 takes that back; ex.y = 64 * s * slope: the room depth
       with its slope bias, as the depth buffer stores it) */
    /* zn > 0 (write-notest room pieces, gpu.c Vtx.izn): their near candidate depth instead of the stored far one */
    "float rzb(P i) { return (i.zn > 0 ? i.zn : i.p.z) * 64.0 - max(abs(ddx(i.p.z)), abs(ddy(i.p.z))) * ex.y; }\n"
    /* zlim: the room polygon's nearest corner + the room gap (flags bits 16-28, 512 steps per octave from 1/64).
       An object pixel nearer than that is nearer than the whole polygon: no sort tie, the game drew the polygon
       after it on purpose (gpu.c Vtx.zl) */
    "float zlim(P i) { return exp2(float((i.a.z >> 16) & 0x1FFFu) / 512.0 - 6.0); }\n"
    "bool rhid(P i, uint s) {\n"
    "  float o = OZL(i.p.xy, s), k = 1.0 + o * ex.x;\n"
    "  if (o <= 0 || (asuint(o) & 0x1FFFu) == 0u || k <= 0.001) return false;\n"   /* id 0 = a room mark */
    "  float ot = o / k;\n"
    "  return ot >= rzb(i) && (ex.z == 0.0 || ot <= zlim(i));\n"   /* ex.z: span condition on (gpu_room_obj_span) */
    "}\n"
    /* oz draws of a room run: marks = a depth as an object would have stored it, model id 0 (hides nothing: ps_to
       and rhid need an id). 1st, blend MAX, the room depth: replaces the object values behind this pixel, keeps the
       ones in front. 2nd (cfg.y == 3), blend MIN, zlim: replaces the ones too near to be kept by rhid. What is left
       are exactly the object values rhid kept. */
    "float rmark(P i) {\n"
    "  float rz = cfg.y == 3u ? zlim(i) : rzb(i), k = 1.0 - rz * ex.x;\n"
    "  return asfloat(asuint(rz <= 0 ? 0.0 : k <= 0.001 ? 1e29 : rz / k) & ~0x1FFFu);\n"
    "}\n"
    "OZ ps_om(P i) { OT t = ps_test(i); OZ z; z.d = t.d; z.o = rmark(i); return z; }\n"
    "OZ ps_omh(P i) { O o = shade(i); OZ z; z.d = 0.999; z.o = rmark(i); return z; }\n"
    "#ifdef MS\n"   /* per pixel + per-sample coverage (see ps_to); rzb's gradients are taken once, outside the loop */
    "bool rhidz(P i, float o, float rz) {\n"
    "  float k = 1.0 + o * ex.x;\n"
    "  if (o <= 0 || (asuint(o) & 0x1FFFu) == 0u || k <= 0.001) return false;\n"
    "  float ot = o / k;\n"
    "  return ot >= rz && (ex.z == 0.0 || ot <= zlim(i));\n"
    "}\n"
    "uint RM(P i) {\n"
    "  float rz = rzb(i); uint m = 0u, n = NSM();\n"
    "  [loop] for (uint s = 0u; s < n; s++) if (!rhidz(i, OZL(i.p.xy, s), rz)) m |= 1u << s;\n"
    "  if (m == 0u) discard;\n"
    "  return m;\n"
    "}\n"
    "OTM ps_rt(P i) { uint m = RM(i); OT t = ps_test(i); OTM r; r.c = t.c; r.f = t.f; r.d = t.d; r.m = m; return r; }\n"
    "OTM ps_rh(P i) { uint m = RM(i); OT t = ps_h(i); OTM r; r.c = t.c; r.f = t.f; r.d = t.d; r.m = m; return r; }\n"
    "OM ps_r(P i) { uint m = RM(i); O t = shade(i); OM r; r.c = t.c; r.f = t.f; r.m = m; return r; }\n"
    "#else\n"
    "OT ps_rt(P i SIP) { if (rhid(i, SI)) discard; return ps_test(i); }\n"
    "OT ps_rh(P i SIP) { if (rhid(i, SI)) discard; return ps_h(i); }\n"
    "O ps_r(P i SIP) { if (rhid(i, SI)) discard; return shade(i); }\n"
    "#endif\n"
    /* Early-Z depth check (2026-11-15, RUGRATS_EARLYZ, default 1; only with the room test pass): the testers above
       write SV_Depth = iz / (1 - iz k) / 64 (pushed nearer by the gap), which turns off the GPU's early depth test,
       so every hidden pixel (hedges behind a fence: GPU 3.6 ms looking up in Grandpa's Teeth) was fully shaded. The
       room depth pass instead stores S' = S / (1 + 64 S k) (ps_pw; same order, so "nearest wins" is unchanged) and
       the testers compare their plain depth: z / (1 - 64 z k) >= S  <=>  z >= S / (1 + 64 S k). Testers then need
       no SV_Depth: ps (for ps_test), ps_r (for ps_rt), ps_toe, and the oz draws ps_owe / ps_oce / ps_ome. The slope
       bias the rasterizer gave room writes (rs_w) is applied here, as rzb does (SV_Depth skips the rasterizer bias). */
    "float ps_pw(P i) : SV_Depth {\n"
    "  float zb = max(i.p.z - max(abs(ddx(i.p.z)), abs(ddy(i.p.z))) * ex.y / 64.0, 0.0);\n"
    "  O o = shade(i);\n"
    "  return zb / (1.0 + 64.0 * zb * asfloat(cfg.z));\n"
    "}\n"
    /* native objects near the camera: colour with the depth pulled nearer by mf.w camera units (exact per pixel) */
    "OT ps_objc(P i) {\n"
    "  O o = shade(i); OT t; t.c = o.c; t.f = o.f; float iz = i.p.z * 64.0, k = iz * asfloat(mf.w) / 4096.0;\n"
    "  t.d = k >= 0.999 ? 1.0 : min(iz / (1.0 - k) / 64.0, 1.0); return t;\n"
    "}\n"
    "#ifdef MS\n"
    "OM ps_toe(P i) {\n"
    "  O t = shade(i); uint m = 0u, n = NSM();\n"
    "  [loop] for (uint s = 0u; s < n; s++) if (!ohid(i, OZL(i.p.xy, s))) m |= 1u << s;\n"
    "  if (m == 0u) discard;\n"
    "  OM r; r.c = t.c; r.f = t.f; r.m = m; return r;\n"
    "}\n"
    "#else\n"
    "O ps_toe(P i) { O t = shade(i); if (ohid(i, OZL(i.p.xy, 0u))) discard; return t; }\n"
    "#endif\n"
    "float ps_owe(P i) : SV_Target0 {\n"
    "  O t = shade(i); float iz = i.p.z * 64.0, k = iz * OZK(i);\n"
    "  return asfloat((asuint(k >= 0.99 ? 1e29 : iz / (1.0 - k)) & ~0x1FFFu) | OZID(i));\n"
    "}\n"
    "float ps_oce(P i) : SV_Target0 { O t = shade(i); return 0; }\n"
    "float ps_ome(P i) : SV_Target0 { O t = shade(i); return rmark(i); }\n"
    /* contact shadows (hw_flush, xtex): the true depth of opaque faces that are tested but never stored */
    "float ps_xd(P i) : SV_Target0 { O t = shade(i); if (any(t.f)) discard; return min(i.p.z * 64.0, 4096.0); }\n"
    /* ... faces painted with no depth over the world (first-person corner item, text, world sprites): the shadows of
       what is behind them must not land on them. ps_xm marks their pixels, ps_xc (blend MIN) turns a mark into
       "nothing" where something with depth is painted later; real depths stay below both numbers */
    "float ps_xm(P i) : SV_Target0 { O t = shade(i); if (any(t.f)) discard; return 65000.0; }\n"
    "float ps_xc(P i) : SV_Target0 { O t = shade(i); if (any(t.f)) discard; return 5000.0; }\n"
    /* one triangle texel at texel position q, exactly as the centre lookup in shade (uv box clamp, texture window,
       4/8/15-bit, CLUT); for the anisotropic taps */
    "uint TX(float2 q, uint tp, uint lim, uint ca, uint depth) {\n"
    "  int u = clamp(int(floor(q.x + rt.w)), int(lim & 255u), int((lim >> 16) & 255u));\n"
    "  int v = clamp(int(floor(q.y + rt.w)), int((lim >> 8) & 255u), int(lim >> 24));\n"
    "  int twmx = int((tp >> 8) & 31u), twmy = int((tp >> 13) & 31u), twox = int((tp >> 18) & 31u), twoy = int((tp >> 23) & 31u);\n"
    "  u = ((u & ~(twmx * 8)) | ((twox & twmx) * 8)) & 255;\n"
    "  v = ((v & ~(twmy * 8)) | ((twoy & twmy) * 8)) & 255;\n"
    "  int tpx = int(tp & 15u) * 64, tpy = int((tp >> 4) & 1u) * 256, cx = int(ca & 0xFFFFu), cy = int(ca >> 16);\n"
    "  uint t;\n"
    "  if ((tp & 0x10000000u) != 0u) t = NT(u, v, ca);\n"
    "  else if (depth == 0u) { uint w = V(tpx + (u >> 2), tpy + v); t = V(cx + int((w >> ((u & 3) * 4)) & 15u), cy); }\n"
    "  else if (depth == 1u) { uint w = V(tpx + (u >> 1), tpy + v); t = V(cx + int((w >> ((u & 1) * 8)) & 255u), cy); }\n"
    "  else t = V(tpx + u, tpy + v);\n"
    "  return t;\n"
    "}\n"
    /* one sample of a texture pack picture (texpack.c) at texel position q, colour times alpha: kept half a sample
       inside the face's uv box, so nothing of the next tile shows at an edge. sc = its pixels per texel. */
    "float4 RS(float2 q, uint4 a, uint2 r, float kk, float2 sc, float lod, float4 ra, float4 rq) {\n"
    "  float2 lo = float2(float(a.w & 255u), float((a.w >> 8) & 255u)), hi = float2(float((a.w >> 16) & 255u), float(a.w >> 24)) + 1.0;\n"
    "  float2 m = min(0.5 * exp2(lod) / sc, (hi - lo) * 0.5);\n"
    "  q = clamp(q + rt.w, lo + m, hi - m);\n"
    "  int2 t = int2(floor(q)); q -= float2(t);\n"
    "  int2 tm = int2(int((a.y >> 8) & 31u), int((a.y >> 13) & 31u)), wo = int2(int((a.y >> 18) & 31u), int((a.y >> 23) & 31u));\n"
    "  t = ((t & ~(tm * 8)) | ((wo & tm) * 8)) & 255;\n"
    "  int2 tp = int2(int(a.y & 15u) * 64, int((a.y >> 4) & 1u) * 256);\n"
    "  float2 n = float2((float(tp.x) + (float(t.x) + q.x) / kk - float(r.y & 1023u)) / float(r.x >> 16),\n"
    "                    (float(tp.y + t.y) + q.y - float((r.y >> 10) & 511u)) / float((r.y >> 19) & 1023u));\n"
    "  float2 uv = clamp(ra.xy + saturate(n) * ra.zw, ra.xy + rq.yz, ra.xy + ra.zw - rq.yz);\n"
    "  float4 c = ta.SampleLevel(sl, float3(uv, rq.x), lod);\n"
    "  return float4(c.rgb * c.a, c.a);\n"
    "}\n"
    "O shade(P i) {\n"
    "  O o; o.f = float4(0, 0, 0, 0);\n"
    "  uint fl = i.a.z;\n"
    "  float2 tt = i.tw.xy / i.tw.z;\n"
    /* anisotropic filtering (cf2.x taps max): texels per hi-res pixel along the longer screen axis; where the
       texture is squeezed (> 1 texel per pixel) up to cf2.x taps spread along that axis are averaged. Gradients
       here, before any branch. an = 1: nothing changes (Off). */
    "  float2 gx = ddx(tt), gy = ddy(tt); float lx = dot(gx, gx), ly = dot(gy, gy);\n"
    /* MSAA: geometry is not shifted by +0.5 (vs_main); the texel position half a pixel up-left = where the
       single-sample path samples it, so texel choice stays the same */
    "#ifdef MS\n"
    "  tt -= 0.5 * (gx + gy);\n"
    "#endif\n"
    "  float2 ax = lx >= ly ? gx : gy;\n"
    "  uint an = cf2.x > 1u ? min(cf2.x, uint(max(ceil(sqrt(max(lx, ly)) - 0.05), 1.0))) : 1u;\n"
    "  float3 tav = float3(0, 0, 0); bool av = false;\n"   /* averaged texel colour (5-bit units) */
    "  int2 np = int2(uint2(i.p.xy) / cfg.x) + int2(int(cf2.y >> 1), 0);\n" /* native pixel (dither pattern, blits) */
    "  uint kind = (fl >> 12) & 3u;\n"
    "  if (kind == 1u) { o.c = C15(i.a.x); return o; }\n"
    "  if (kind == 2u) { o.c = C15((i.a.y & 0x10000000u) != 0u ? st.Load(int4(np, 8, 0)) : V(np.x, np.y)); return o; }\n"
    "  bool semi = (fl & 16u) != 0;\n"
    "  int r = int(floor(i.c.r + 0.5)), g = int(floor(i.c.g + 0.5)), b = int(floor(i.c.b + 0.5));\n"
    "  int d = (fl & 128u) != 0 ? DT[(np.y & 3) * 4 + (np.x & 3)] : 0;\n"
    "  uint px;\n"
    "  float3 fc = i.c.rgb;\n" /* full colour (HWF_FULL): unrounded 0..255 value, before 5-bit truncation */
    "  bool rep = i.r.x != 0u; float4 rc = float4(0, 0, 0, 0);\n" /* texture pack replacement (texpack.c) */
    "  if ((fl & 4u) != 0) {\n"
    "    int u, v; uint lim = i.a.w; float fu, fv;\n" /* fu, fv: position inside the texel (0..1), replacements only */
    "    if ((fl & 512u) != 0) {\n" /* sprite: texel = start +- native pixels from the corner */
    "      int ou = int(floor(tt.x + 0.25 * rt.z)), ov = int(floor(tt.y + 0.25 * rt.z));\n"
    "      u = int(lim & 255u) + ((fl & 1024u) != 0 ? -ou : ou);\n"
    "      v = int((lim >> 8) & 255u) + ((fl & 2048u) != 0 ? -ov : ov);\n"
    "      fu = saturate(tt.x - float(ou) + 0.5 * rt.z); fv = saturate(tt.y - float(ov) + 0.5 * rt.z);\n"
    "      if ((fl & 1024u) != 0) fu = 1.0 - fu;\n"
    "      if ((fl & 2048u) != 0) fv = 1.0 - fv;\n"
    "    } else {\n" /* rounding as the software renderer: one texel per native pixel step; stay inside the uv box */
    "      u = clamp(int(floor(tt.x + rt.w)), int(lim & 255u), int((lim >> 16) & 255u));\n"
    "      v = clamp(int(floor(tt.y + rt.w)), int((lim >> 8) & 255u), int(lim >> 24));\n"
    "      fu = frac(tt.x + rt.w); fv = frac(tt.y + rt.w);\n"
    "    }\n"
    "    uint tp = i.a.y;\n"
    "    int twmx = int((tp >> 8) & 31u), twmy = int((tp >> 13) & 31u), twox = int((tp >> 18) & 31u), twoy = int((tp >> 23) & 31u);\n"
    "    u = ((u & ~(twmx * 8)) | ((twox & twmx) * 8)) & 255;\n"
    "    v = ((v & ~(twmy * 8)) | ((twoy & twmy) * 8)) & 255;\n"
    "    int tpx = int(tp & 15u) * 64, tpy = int((tp >> 4) & 1u) * 256;\n"
    "    int cx = int(i.a.x & 0xFFFFu), cy = int(i.a.x >> 16);\n"
    "    uint depth = fl & 3u, t;\n"
    "    if ((tp & 0x10000000u) != 0u) t = NT(u, v, i.a.x);\n"
    "    else if (depth == 0u) { uint w = V(tpx + (u >> 2), tpy + v); t = V(cx + int((w >> ((u & 3) * 4)) & 15u), cy); }\n"
    "    else if (depth == 1u) { uint w = V(tpx + (u >> 1), tpy + v); t = V(cx + int((w >> ((u & 1) * 8)) & 255u), cy); }\n"
    "    else t = V(tpx + u, tpy + v);\n"
    /* replacement: the texel position inside the uploaded region -> the same spot of its picture in the atlas.
       Alpha < 0.5 = see-through; colour from the picture, semi-transparency bit from the original texel. */
    "    if (rep) {\n"
    "      uint id = i.r.x & 0xFFFFu; float kk = depth == 0u ? 4.0 : depth == 1u ? 2.0 : 1.0;\n"
    "      float rx = float(i.r.y & 1023u), ry = float((i.r.y >> 10) & 511u), rh = float((i.r.y >> 19) & 1023u), rw = float(i.r.x >> 16);\n"
    "      float2 n = float2((float(tpx) + (float(u) + fu) / kk - rx) / rw, (float(tpy + v) + fv - ry) / rh);\n"
    "      float4 ra = rb.Load(int(id * 2u)), rq = rb.Load(int(id * 2u + 1u));\n"
    /* its pixels per texel, and per screen pixel along the longer / shorter axis: the mip level follows the shorter
       one, taps along the longer one do the rest (as many as anisotropic filtering allows, else a smaller level) */
    "      float2 sc = 0.5 * ra.zw / (rq.yz * float2(rw * kk, rh));\n"
    "      float2 hx = gx * sc, hy = gy * sc; float la = max(length(hx), length(hy)), lb = min(length(hx), length(hy));\n"
    "      if ((fl & 512u) != 0) {\n"
    "        float2 uv = clamp(ra.xy + saturate(n) * ra.zw, ra.xy + rq.yz, ra.xy + ra.zw - rq.yz);\n"
    "        rc = ta.SampleLevel(sl, float3(uv, rq.x), log2(max(la, 1.0)));\n"
    "      } else {\n"
    "        uint nt = uint(clamp(ceil(la / max(lb, 1.0) - 0.05), 1.0, float(max(cf2.x, 1u))));\n"
    "        float lod = clamp(log2(max(la / float(nt), max(lb, 1.0))), 0.0, 2.0);\n"
    "        [loop] for (uint k = 0; k < nt; k++) rc += RS(tt + ax * ((float(k) + 0.5) / float(nt) - 0.5), i.a, i.r, kk, sc, lod, ra, rq);\n"
    "        rc = float4(rc.rgb / max(rc.a, 0.001), rc.a / float(nt));\n"
    "      }\n"
    "      if (rc.a < 0.5) discard;\n"
    "    } else if (t == 0u) discard;\n"
    /* anisotropic taps (triangles only, not sprites / replacements): average of the opaque taps; the centre
       texel keeps deciding see-through and the semi-transparency bit (same coverage as Off) */
    "    else if (an > 1u && (fl & 512u) == 0u) {\n"
    "      float3 acc = float3(0, 0, 0); float n = 0;\n"
    "      [loop] for (uint k = 0; k < an; k++) {\n"
    "        uint s = TX(tt + ax * ((float(k) + 0.5) / float(an) - 0.5), tp, lim, i.a.x, depth);\n"
    "        if (s != 0u) { acc += float3(float(s & 31u), float((s >> 5) & 31u), float((s >> 10) & 31u)); n += 1; }\n"
    "      }\n"
    "      if (n > 0) {\n"
    "        tav = acc / n; av = true;\n"
    "        t = (t & 0x8000u) | uint(tav.r + 0.5) | (uint(tav.g + 0.5) << 5) | (uint(tav.b + 0.5) << 10);\n"
    "      }\n"
    "      if ((cf2.y & 1u) != 0u) { t = (t & 0x8000u) | 31u; tav = float3(31, 0, 0); av = true; }\n"   /* RUGRATS_ANISOSHOW=1: red where taps run */
    "    }\n"
    "    semi = semi && (t & 0x8000u) != 0;\n"
    "    if ((fl & 8u) != 0) px = t;\n"
    "    else {\n"
    "      int R = clamp((((int(t & 31u) << 3) * r) >> 7) + d, 0, 255);\n"
    "      int G = clamp((((int((t >> 5) & 31u) << 3) * g) >> 7) + d, 0, 255);\n"
    "      int B = clamp((((int((t >> 10) & 31u) << 3) * b) >> 7) + d, 0, 255);\n"
    "      px = uint(R >> 3) | (uint(G >> 3) << 5) | (uint(B >> 3) << 10) | (t & 0x8000u);\n"
    "      fc = (av ? tav : float3(float(t & 31u), float((t >> 5) & 31u), float((t >> 10) & 31u))) * i.c.rgb * (8.0 / 128.0);\n"
    "    }\n"
    "  } else {\n"
    "    r = clamp(r + d, 0, 255); g = clamp(g + d, 0, 255); b = clamp(b + d, 0, 255);\n"
    "    px = uint(r >> 3) | (uint(g >> 3) << 5) | (uint(b >> 3) << 10);\n"
    "  }\n"
    "  if ((fl & 256u) != 0) px |= 0x8000u;\n"
    "  if (cfg.y == 1u && semi) discard;\n"  /* subtract mode, pass 1: opaque texels only */
    "  if (cfg.y == 2u && !semi) discard;\n" /* pass 2: semi texels, reverse subtract */
    "  o.c = C15(px);\n"
    /* the target stores 5-bit value / 31 = 8-bit value / 248 (present scales 1.0 back to 248/255) */
    "  if (rep) { float3 c8 = rc.rgb * 255.0; o.c.rgb = saturate(((fl & 8u) != 0 ? c8 : c8 * i.c.rgb / 128.0) / 248.0); }\n"
    "  else if ((fl & 16384u) != 0 && (fl & 8u) == 0) o.c.rgb = saturate(fc / 248.0);\n"
    "  if (cfg.y == 0u && semi) {\n"
    "    uint m = (fl >> 5) & 3u;\n"
    "    if (m == 0u) { o.c.rgb *= 0.5; o.f = float4(0.5, 0.5, 0.5, 0.5); }\n"
    "    else if (m == 3u) { o.c.rgb *= 0.25; o.f = float4(1, 1, 1, 1); }\n"
    "    else o.f = float4(1, 1, 1, 1);\n"
    "  }\n"
    "  return o;\n"
    "}\n";

/* MSAA helpers: resolve (average of a multi-sample target's samples, colour in linear light, alpha = mask bit as is)
   and per-sample copy (a VRAM copy between areas of a multi-sample target goes through a multi-sample scratch:
   D3D11 copies of multi-sample resources must be whole subresources). Full-screen triangle over the viewport;
   pixel position + off = source texel. */
static const char ms_src[] =
    "Texture2DMS<float4> ms : register(t0);\n"
    "cbuffer K : register(b0) { int4 off; };\n"
    "float4 vs_fs(uint id : SV_VertexID) : SV_Position {\n"
    "  float2 t = float2((id << 1) & 2, id & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    "float4 ps_res(float4 p : SV_Position) : SV_Target {\n"
    "  uint w, h, n; ms.GetDimensions(w, h, n);\n"
    "  float3 c = float3(0, 0, 0); float a = 0;\n"
    "  for (uint k = 0; k < n; k++) { float4 s = ms.Load(int2(p.xy) + off.xy, k); c += pow(max(s.rgb, 0.0), 2.2); a += s.a; }\n"
    "  return float4(pow(max(c / float(n), 0.0), 1.0 / 2.2), a / float(n)); }\n"
    "float4 ps_cpy(float4 p : SV_Position, uint si : SV_SampleIndex) : SV_Target { return ms.Load(int2(p.xy) + off.xy, si); }\n";

/* Contact shadows (opt.ao, "Ambient occlusion"): corners, and the places where things touch, get darker. A pass over
   the finished picture at present time (ao_view), so the game's own picture in rt is never changed.
   Depth: iz = 4096 / camera z of the nearest of the room (dtex), the object (otex) and the unstored faces (xtex) at a
   pixel, with their gaps taken back out. 1/z is linear on the screen for any flat face, so two samples on opposite
   sides of a pixel average to exactly the pixel's own value on a flat face at any angle: no normals are needed (object
   depth keeps only 10 bits next to the model id, too coarse for them). Where the average is nearer than the pixel, the
   spot is hollow; how much, against the distance to the samples, is the shadow. 2D drawn over the 3D has depth 1.0 and
   is left alone.
   ps_aod: that iz for the shown region, once; ps_ao: shadow + iz, at about 3x the PS1's resolution, with a 4 x 4 noise pattern; ps_aob: that pattern averaged out;
   ps_aoc: the shown region with it.
   Steady while the camera moves (2026-12-23): on a steep far floor one pixel spans hundreds of camera units and
   neighbouring pieces disagree by that much (vertex rounding, the slope bias of stored room depth), so the seams of a
   far carpet looked like creases that came and went from frame to frame: steps within the face's own slope over a
   quarter of a PS1 pixel are ignored, and shadows end with distance (e.z). (Taking the slope bias back out here instead
   made one-pixel slivers at seams flash.) Both later passes compare a neighbour's depth with where this pixel's own
   face would be there (iz is linear on it), not with the pixel's own depth, which left neighbours out on steep floors
   and let the noise through; the last pass blends between shadow pixels instead of showing them as 3 x 3 blocks; no
   sample leaves the shown region (the VRAM next to it is another picture); samples right next to the pixel do not
   blow up tiny depth steps; shadows only a few shadow pixels wide fade out. */
static const char ao_src[] =
    "cbuffer A : register(b0) { float4 a, b, e; int4 r, q; };\n"   /* a: room k, object k, radius x / y in hi-res pixels
                                                              per iz; b: radius (camera units), strength, longest radius
                                                              (pixels), show the shadows alone; e: -, slope tolerance (hi-res pixels), distance where the
                                                              shadows end (camera units; fade from half of it), -;
                                                              r: region x, y, hi-res pixels per shadow pixel, -;
                                                              q: region's width - 1, height - 1, - */
    "Texture2D<float2> sh : register(t3);\n"
    "Texture2D<float> xz : register(t4);\n"
    "Texture2D<float> zt : register(t5);\n"   /* ps_aod's result */
    "#ifdef MS\n"
    "Texture2DMS<float> dz : register(t1); Texture2DMS<float> oz : register(t2);\n"
    "#define LD(t, p) t.Load(p, 0)\n"
    "#else\n"
    "Texture2D<float> dz : register(t1); Texture2D<float> oz : register(t2);\n"
    "#define LD(t, p) t.Load(int3(p, 0))\n"
    "#endif\n"
    "Texture2D<float4> pic : register(t0);\n"
    "float4 vs_ao(uint id : SV_VertexID) : SV_Position {\n"
    "  float2 t = float2((id << 1) & 2, id & 2); return float4(t * float2(2, -2) + float2(-1, 1), 0, 1); }\n"
    /* change per step on this pixel's own face: the smaller of the two sides' (the other may be across an edge) */
    "float SL(float l, float z, float h) { float x = z - l, y = h - z; return abs(x) < abs(y) ? x : y; }\n"
    "float ps_aod(float4 p : SV_Position) : SV_Target {\n"   /* -1 = 2D, 0 = nothing there */
    "  int2 m = r.xy + int2(p.xy);\n"
    "  float d = LD(dz, m), o = LD(oz, m);\n"
    "  if (d > 0.998) return -1;\n"
    /* a model kept on the GPU (hw_mesh_*) stores its own depth in dz, without the gap: known by its id in oz
       (OID_DECOR), or with the object sort off by the same depth in xz */
    "  float x = xz.Load(int3(m, 0)), z = 64.0 * d;\n"
    "  if (x > 60000.0) return -1;\n"   /* painted with no depth over what is stored here (ps_xm): like 2D */
    "  if (x > 4500.0) x = 0;\n"        /* ... and painted over again (ps_xc) */
    "  bool own = (o > 0 && (asuint(o) & 0xFFFu) == 4088u) || (x > 0 && abs(x - z) < z * 0.002);\n"
    "  return max(max(own ? z : z / max(1.0 - z * a.x, 0.001), o / (1.0 + o * a.y)), x);\n"
    "}\n"
    /* p from here on = pixel of the shown region; -1 outside it */
    "float IZ(int2 p) { return any(p < 0) || any(p > q.xy) ? -1.0 : zt.Load(int3(p, 0)); }\n"
    "float2 GR(int2 m, float z) { return float2(SL(IZ(m - int2(1, 0)), z, IZ(m + int2(1, 0))), SL(IZ(m - int2(0, 1)), z, IZ(m + int2(0, 1)))); }\n"
    /* noise number of a shadow pixel, and the spot inside its r.z x r.z pixels where it is measured: a different one
       for each of the 16, so averaging the pattern also averages over the block (thin shadows along edges do not
       break up into dashes that crawl when the camera moves) */
    "uint NO(int2 c) { return (((uint(c.x) & 3u) * 4u + (uint(c.y) & 3u)) * 7u) & 15u; }\n"
    "int2 JP(int2 c) { uint n = NO(c); return c * r.z + int2(int(((n & 3u) * uint(r.z) + 1u) / 4u), int(((n >> 2) * uint(r.z) + 1u) / 4u)); }\n"
    "float2 ps_ao(float4 p : SV_Position) : SV_Target {\n"
    "  int2 c = int2(p.xy), m = min(JP(c), q.xy);\n"
    "  float z0 = IZ(m);\n"
    "  if (z0 <= 0 || z0 * e.z <= 4096.0) return float2(0, z0);\n"
    "  float cz = 4096.0 / z0, k = min(1.0, b.z / (a.w * z0)), rad = b.x * k, sum = 0, cnt = 0;\n"
    "  float2 px = a.zw * z0 * k;\n"
    "  uint n = NO(c);\n"
    "  float2 g = abs(GR(m, z0)); float tol = 1.0 + cz * (0.002 + e.y * max(g.x, g.y) / z0);\n"   /* depth steps up to this are no hollow */
    "  [loop] for (int i = 0; i < 8; i++) {\n"
    "    float f = (float(i) + (float(n) + 0.5) / 16.0) / 8.0, s, t;\n"
    "    sincos(float(i) * 2.399963 + float(n) * 0.196350, s, t);\n"
    "    int2 o = int2(round(float2(t, s) * px * f));\n"
    "    float u = IZ(m + o), v = IZ(m - o);\n"
    "    if (u < 0 || v < 0) continue;\n"
    "    cnt += 1.0;\n"
    "    if (u + v <= 0) continue;\n"
    "    float h = cz - 8192.0 / (u + v) - tol;\n"
    "    float w = saturate(2.0 - (cz - 4096.0 / max(max(u, v), 0.01)) / rad);\n"   /* something far in front casts nothing */
    "    sum += saturate(h / (rad * max(f, 0.2))) * w;\n"
    "  }\n"
    "  return float2(sum / max(cnt, 2.0) * saturate(px.y / float(r.z) * 0.2 - 0.4) * saturate(2.0 - 2.0 * cz / e.z), z0);\n"
    "}\n"
    /* how much a neighbour of depth z counts where the face would be at e */
    "float WT(float z, float e, float z0) { return z > 0 ? max(saturate(1.5 - abs(z - e) / z0 * 24.0), 0.001) : 0.0; }\n"
    "float2 SH(int2 p) { int2 m; sh.GetDimensions(m.x, m.y); return any(p < 0) || any(p >= m) ? float2(0, -1) : sh.Load(int3(p, 0)); }\n"
    /* 5 x 5 with half weight at the ends: every one of the 16 noise pixels counts the same */
    "float2 ps_aob(float4 p : SV_Position) : SV_Target {\n"
    "  int2 c = int2(p.xy), o = c * r.z + r.z / 2, m = min(o, q.xy); float z0 = IZ(m);\n"
    "  if (z0 <= 0) return float2(0, z0);\n"
    "  float2 g = GR(m, z0);\n"
    "  float s = 0, w = 0;\n"
    "  [loop] for (int y = -2; y <= 2; y++) [loop] for (int x = -2; x <= 2; x++) {\n"
    "    float2 t = SH(c + int2(x, y));\n"
    "    float k = WT(t.y, z0 + dot(g, float2(JP(c + int2(x, y)) - o)), z0) * (abs(x) == 2 ? 0.5 : 1.0) * (abs(y) == 2 ? 0.5 : 1.0);\n"
    "    s += t.x * k; w += k;\n"
    "  }\n"
    "  return float2(s / max(w, 0.0001), z0);\n"
    "}\n"
    "float4 ps_aoc(float4 p : SV_Position) : SV_Target {\n"
    "  int2 c = int2(p.xy), m = c;\n"
    "  float4 col = pic.Load(int3(r.xy + c, 0));\n"
    "  float z0 = IZ(m), s = 0, w = 0;\n"
    "  if (z0 > 0) {\n"
    "    float2 g = GR(m, z0);\n"
    "    float2 l = float2(c - r.z / 2) / float(r.z), f = frac(l); int2 h = int2(floor(l));\n"
    "    [unroll] for (int y = 0; y < 2; y++) [unroll] for (int x = 0; x < 2; x++) {\n"
    "      int2 j = h + int2(x, y); float2 t = SH(j);\n"
    "      float k = WT(t.y, z0 + dot(g, float2(j * r.z + r.z / 2 - c)), z0) * (x ? f.x : 1.0 - f.x) * (y ? f.y : 1.0 - f.y);\n"
    "      s += t.x * k; w += k;\n"
    "    }\n"
    "  }\n"
    "  float d = 1.0 - b.y * saturate(s / max(w, 0.00001));\n"
    "  if (b.w > 0) return float4(d, d, d, 1);\n"   /* RUGRATS_AOSHOW=1: the shadows alone */
    "  return float4(col.rgb * d, col.a);\n"
    "}\n";

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
/* MSAA (opt.msaa, gpu_msaa): NS samples in rt / dtex / otex; rt1 = single-sample resolve of rt (present, readback);
   with NS 1 rt1 is rt and nothing below is used */
static int NS = 1, ns_req = 1;
static ID3D11Texture2D *rt1;
static ID3D11RenderTargetView *rtv1;
static ID3D11ShaderResourceView *rsrv1;
static ID3D11Texture2D *scr_ms;          /* MS copy scratch */
static ID3D11RenderTargetView *scr_rtv;
static ID3D11ShaderResourceView *scr_srv;
static int scr_w, scr_h;
static ID3D11VertexShader *vs_fs;
static ID3D11PixelShader *ps_res, *ps_cpy;
static ID3D11Buffer *kcb;
/* every hw_src shader in a single-sample and an MSAA (MS) build; the active pointers (vs, ps, ps_t, ...) are set
   from these in hw_begin. Index 0 = vertex shader. */
#define NSH 21
static const char *const sh_name[NSH] = { "vs_main", "ps_main", "ps_test", "ps_h", "ps_to", "ps_ow", "ps_oc", "ps_och",
                                          "ps_rt", "ps_rh", "ps_r", "ps_om", "ps_omh",
                                          "ps_pw", "ps_toe", "ps_owe", "ps_oce", "ps_ome", "ps_xd", "ps_xm", "ps_xc" };
static void *sh_ss[NSH], *sh_ms[NSH];
static void **sh_slot(int k);
static int ms_shaders;                   /* 0 not tried, 1 ok, -1 failed */
int gpu_msaa(void);                      /* gpu.c: opt.msaa samples (1 = off) */
float gpu_ao(void);                      /* gpu.c: opt.ao as the darkest a contact shadow gets, 0 = off */
void gpu_display(int *x, int *y, int *w, int *h, int *is24, int *off);
void gte_proj_params(double *ox, double *oy, double *h, double *w);
static ID3D11VertexShader *vs;
static ID3D11PixelShader *ps, *ps_t;   /* ps_t: depth-check testers (writes SV_Depth with the gap) */
static ID3D11PixelShader *ps_h;         /* HUD protection test (SV_Depth 0.999) */
static ID3D11PixelShader *ps_to, *ps_ow, *ps_oc, *ps_och;   /* object sort fix: object tester / oz store / oz clear */
static ID3D11PixelShader *ps_rt, *ps_rh, *ps_r;   /* room over object: room testers that skip nearer object pixels */
static ID3D11PixelShader *ps_om, *ps_omh;         /* room over object: oz draw of a room run (room mark, MAX) */
static ID3D11PixelShader *ps_pw, *ps_toe, *ps_owe, *ps_oce, *ps_ome;   /* early-Z depth check (see ps_pw) */
static ID3D11PixelShader *ps_xm, *ps_xc;  /* ... painted without depth: marked / mark painted over */
static ID3D11PixelShader *ps_xd;         /* contact shadows: depth of tested, unstored faces (xtex) */
static int early_z(void) { static int z = -1; if (z < 0) { const char *e = getenv("RUGRATS_EARLYZ"); z = e ? atoi(e) != 0 : 1; } return z; }
int gpu_room_obj(void);
float gpu_room_obj_k(void);
float gpu_floor_k(void);
int gpu_propsort(void);
int gpu_aniso(void);                    /* gpu.c: opt.aniso, most anisotropic taps (1 = off) */
int gpu_room_obj_wnt(void);
int gpu_room_obj_span(void);
static ID3D11BlendState *bs_max;        /* oz store: keep the nearest */
static ID3D11BlendState *bs_min;        /* room mark 2 */
static ID3D11Texture2D *otex;           /* oz: object depth (R32_FLOAT, same size as rt), 0 = none */
static ID3D11RenderTargetView *ortv;
static ID3D11ShaderResourceView *osrv;
float gpu_depth_k(void);                /* gpu.c: depth gap / 4096 */
float gpu_objsort_k(void);              /* gpu.c: (room gap - object gap) / 4096 */
float gpu_posed_k(void);               /* gpu.c: the same for posed parents (ids 4093..4095) */
static ID3D11InputLayout *layout;
static ID3D11Buffer *vb, *cb;
static ID3D11BlendState *bs_dual, *bs_sub;
static ID3D11RasterizerState *rs;
static ID3D11RasterizerState *rs_w;     /* room depth writes: slope bias (gpu_depth_slope native pixels) */
static int rs_w_s;                      /* scale rs_w was made for */
float gpu_depth_slope(void);
static ID3D11DepthStencilState *ds_off, *ds_write, *ds_test, *ds_pre;   /* ds_pre: room depth pass (nearest wins) */
static ID3D11BlendState *bs_none;                                        /* no colour writes */
int gpu_room_test(void);
static ID3D11Texture2D *dtex;                /* depth for the depth check (opt.depthfix), D32_FLOAT, same size as rt */
static ID3D11DepthStencilView *dsv;
static ID3D11ShaderResourceView *dsrv;       /* the same depth for the contact shadows (ao_view), 0 = none */
/* contact shadows only (made when they are first on): iz of the opaque faces that dtex and otex know nothing of, because
   they are only tested, never stored (DM_TEST: a wall or prop piece with a corner behind the camera, clamp_draw).
   R16_FLOAT, single-sample, same size as rt. Without it such a wall got the shadows of the room behind it. */
static ID3D11Texture2D *xtex;
static ID3D11RenderTargetView *xrtv;
static ID3D11ShaderResourceView *xsrv;
static int x_tried;
static ID3D11Texture2D *vtex;                /* native VRAM copy, R16_UINT 1024x512 */
static ID3D11ShaderResourceView *vsrv;
static ID3D11Texture2D *rt;                  /* hi-res VRAM */
static ID3D11RenderTargetView *rtv;
static ID3D11ShaderResourceView *rsrv;
static ID3D11Texture2D *scratch, *staging;
static int scratch_w, scratch_h;
static uint16_t *rb_buf;
static int S, W, H, shaders_ok;
/* The native renderer has a target of its own for each of the game's two pictures, PW x 256 native pixels (pic_make). Everything else still
   speaks of columns 0..1023 of the PS1's video memory: picture k is columns k * PW .. k * PW + PW - 1. All the targets above are those of
   picture pic_at; pic_use changes over. One picture of 1024 (the other renderer, tall_need, RUGRATS_TWOPICS=0) = the shape of that memory. */
typedef struct {
    ID3D11Texture2D *rt, *rt1, *dtex, *otex, *xtex;
    ID3D11RenderTargetView *rtv, *rtv1, *ortv, *xrtv;
    ID3D11DepthStencilView *dsv;
    ID3D11ShaderResourceView *rsrv, *rsrv1, *dsrv, *osrv, *xsrv;
    int x_tried;
} Pic;
static Pic pics[2];
static int pic_at, PW = 1024, NP = 1;
#define PX (pic_at * PW)   /* its first column */
static void pic_use(int k) {
    if (k == pic_at) return;
    pics[pic_at] = (Pic){ rt, rt1, dtex, otex, xtex, rtv, rtv1, ortv, xrtv, dsv, rsrv, rsrv1, dsrv, osrv, xsrv, x_tried };
    const Pic *q = &pics[pic_at = k];
    rt = q->rt; rt1 = q->rt1; dtex = q->dtex; otex = q->otex; xtex = q->xtex;
    rtv = q->rtv; rtv1 = q->rtv1; ortv = q->ortv; xrtv = q->xrtv; dsv = q->dsv;
    rsrv = q->rsrv; rsrv1 = q->rsrv1; dsrv = q->dsrv; osrv = q->osrv; xsrv = q->xsrv; x_tried = q->x_tried;
}

#define VB_MAX (1 << 18)
#define RUN_MAX 16384
#define SEG_MAX 32768
static HwVert *verts;
static int nverts;
static uint16_t vmat[VB_MAX / 3 + 1];   /* the texture block of each triangle in verts (texstore.h), 0 = none */
static struct { int sub, dm, x0, y0, x1, y1, first, n, mesh; } runs[RUN_MAX];   /* mesh: index into insts, -1 = polygons */
static int nruns, nsegs;
#define LATER_MAX 64                        /* uploads not yet in the hi-res picture (hw_blit_later) */
static struct { int x0, y0, x1, y1; } later[LATER_MAX];
static int nlater, later_busy;
static void later_now(int x0, int y0, int x1, int y1);
static struct { int run, first, n, next; float x0, y0, x1, y1; } segs[SEG_MAX];   /* next: the run's next segment */
/* models kept on the GPU (gpu_d3d11.h, as in gpu_sdl.c): each is a run of its own; its `verts` are only the cover */
#define INST_MAX 2048
static ID3D11VertexShader *vs_mesh[2];                /* [1] = the MSAA build */
static ID3D11InputLayout *layout_m;
static ID3D11Buffer *cb_m;
static ID3D11RasterizerState *rs_m;                   /* back faces and what is nearer than 64 units are left out */
static struct { ID3D11Buffer *b; int n; } meshes[HW_MESHES];
static struct { float m[12]; uint32_t flags[4]; float eye[4]; int id, room, gi, gn, gsub; float nearer; int fresh; } insts[INST_MAX];   /* (m and flags = cbuffer M); room: 1 = native room, 2 = with back faces */
/* native rooms (hw_room_*). Colour is sorted by zr, a depth buffer of its own with the exact depth: dtex holds the depth
   shifted by the objects' gap, which would let room pieces up to the gap apart paint over each other in list order */
static ID3D11VertexShader *vs_room[2];                /* [1] = the MSAA build */
static ID3D11PixelShader *ps_room[2], *ps_roomz[2];   /* ps_main / ps_pw with NR */
static ID3D11PixelShader *ps_roomm;                   /* ps_xm with NR (x_draw) */
static ID3D11PixelShader *ps_objc[2], *ps_objo[2];    /* native objects near the camera: colour, object depth (ps_owe with NR) */
static ID3D11InputLayout *layout_r;
static ID3D11RasterizerState *rs_r[2];                /* [1]: back faces too */
static ID3D11RasterizerState *rs_rb[2]; static int rs_rb_s, room_bias;   /* the same with the slope bias of rs_w (room_row) */
static struct { ID3D11Buffer *b; int n, nback, nglass, nmat; uint16_t *mat; } rooms[HW_ROOMS];   /* mat: the texture blocks it uses */
/* Texture packs on native models: their vertices stay on the GPU, while what a texture block shows, and so its picture, changes with
   VRAM. So each block (page, palette, colour depth, place in the page: as tex_tag cuts them) has a number, kept in the top half of
   the vertices' a[2], and the vertex shader looks its picture up in a table (matb), worked out before each batch. */
#define MAT_MAX 65536
static struct { uint32_t clut, tp, lim; uint8_t depth; } mats[MAT_MAX];   /* 0 = none */
static uint32_t mat_val[MAT_MAX][4], mat_seen[MAT_MAX], mat_batch;
static uint16_t mat_hash[MAT_MAX * 2];
static int nmat = 1;
static ID3D11Buffer *matb; static ID3D11ShaderResourceView *matv;
int hw_native_on(void), hw_native_want(void);
#include "texstore.h"
#define GIDX_MAX 65536
static uint16_t gidx[GIDX_MAX];                        /* the batch's see-through faces (hw_glass_add); insts gi, gn, gsub */
static int ngidx;
static ID3D11Buffer *gib;
#define LOOSE_MAX 24576
static HwRoomVert loose_v[LOOSE_MAX];                  /* the batch's loose polygons (hw_loose_add); insts gi, gn, near */
static int nloose;
static ID3D11Buffer *lvb;
static ID3D11Texture2D *zrtex;
static ID3D11DepthStencilView *zrv;
static int zr_used, room_tried, zr_new, zr_pic;
void hw_native_new(void) { zr_new = 1; }   /* the next native piece starts a new picture (the title screen has no fill to tell) */
static int ninst, mesh_next = -1, mesh_tried;
uint64_t hw_prof_tests;
static int rd_x0 = 1 << 30, rd_y0, rd_x1 = -1, rd_y1; /* native area queued draws read */
static int dirty_y0 = 0, dirty_y1 = 511;              /* native rows to upload */

static int compile_src(pD3DCompile comp, const char *src, size_t len, const D3D_SHADER_MACRO *def, const char *entry,
                       const char *target, ID3DBlob **out) {
    ID3DBlob *err = NULL;
    HRESULT hr = comp(src, len, "hwgpu", def, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
    if (err) {
        rt_logf("hwgpu: shader %s%s: %s\n", entry, def ? " (MS)" : "", (const char *)ID3D10Blob_GetBufferPointer(err));
        ID3D10Blob_Release(err);
    }
    return SUCCEEDED(hr);
}

static int compile(pD3DCompile comp, const char *entry, const char *target, ID3DBlob **out) {
    ID3DBlob *err = NULL;
    HRESULT hr = comp(hw_src, sizeof hw_src - 1, "hwgpu", NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
    if (err) {
        rt_logf("hwgpu: shader %s: %s\n", entry, (const char *)ID3D10Blob_GetBufferPointer(err));
        ID3D10Blob_Release(err);
    }
    return SUCCEEDED(hr);
}

/* what the models need; anything missing = they stay polygons */
static void mesh_init(void) {
    static const D3D_SHADER_MACRO def[] = { { "MS", "1" }, { NULL, NULL } };
    static const D3D11_INPUT_ELEMENT_DESC el[2] = {
        { "POS", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    pD3DCompile comp = (pD3DCompile)d3d_compiler();
    if (mesh_tried || !comp) return;
    mesh_tried = 1;
    for (int k = 0; k < 2; k++) {
        ID3DBlob *b = NULL;
        if (!compile_src(comp, hw_src, sizeof hw_src - 1, k ? def : NULL, "vs_mesh", k ? "vs_4_1" : "vs_4_0", &b)) continue;
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_mesh[k]);
        if (!k) ID3D11Device_CreateInputLayout(dev, el, 2, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &layout_m);
        ID3D10Blob_Release(b);
    }
    D3D11_BUFFER_DESC cd = { sizeof insts[0].m + sizeof insts[0].flags + sizeof insts[0].eye, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    ID3D11Device_CreateBuffer(dev, &cd, NULL, &cb_m);
    D3D11_RASTERIZER_DESC r = { 0 };
    r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_BACK; r.ScissorEnable = TRUE; r.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(dev, &r, &rs_m);
}

static void room_init(void) {
    static const D3D_SHADER_MACRO def[2][3] = { { { "NR", "1" }, { NULL, NULL } }, { { "NR", "1" }, { "MS", "1" }, { NULL, NULL } } };
    static const D3D11_INPUT_ELEMENT_DESC el[5] = {
        { "POS", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "ATTR", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "PLANE", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    pD3DCompile comp = (pD3DCompile)d3d_compiler();
    if (room_tried || !comp) return;
    room_tried = 1;
    for (int k = 0; k < 2; k++) {
        ID3DBlob *b = NULL;
        if (compile_src(comp, hw_src, sizeof hw_src - 1, def[k], "vs_room", k ? "vs_4_1" : "vs_4_0", &b)) {
            ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_room[k]);
            if (!k) ID3D11Device_CreateInputLayout(dev, el, 5, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &layout_r);
            ID3D10Blob_Release(b);
        }
        b = NULL;
        if (compile_src(comp, hw_src, sizeof hw_src - 1, def[k], "ps_main", k ? "ps_4_1" : "ps_4_0", &b)) {
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps_room[k]);
            ID3D10Blob_Release(b);
        }
        b = NULL;
        if (compile_src(comp, hw_src, sizeof hw_src - 1, def[k], "ps_pw", k ? "ps_4_1" : "ps_4_0", &b)) {
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps_roomz[k]);
            ID3D10Blob_Release(b);
        }
        b = NULL;
        if (!k && compile_src(comp, hw_src, sizeof hw_src - 1, def[0], "ps_xm", "ps_4_0", &b)) {   /* (xtex has one sample) */
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps_roomm);
            ID3D10Blob_Release(b);
        }
        for (int o = 0; o < 2; o++) {
            b = NULL;
            if (!compile_src(comp, hw_src, sizeof hw_src - 1, def[k], o ? "ps_owe" : "ps_objc", k ? "ps_4_1" : "ps_4_0", &b)) continue;
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, o ? &ps_objo[k] : &ps_objc[k]);
            ID3D10Blob_Release(b);
        }
    }
    D3D11_RASTERIZER_DESC r = { 0 };
    r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_BACK; r.ScissorEnable = TRUE; r.DepthClipEnable = TRUE;
    ID3D11Device_CreateRasterizerState(dev, &r, &rs_r[0]);
    r.CullMode = D3D11_CULL_NONE;
    ID3D11Device_CreateRasterizerState(dev, &r, &rs_r[1]);
}

static int init_shared(void) {
    if (shaders_ok) return 1;
    dev = d3d_device();
    ctx = d3d_context();
    pD3DCompile comp = (pD3DCompile)d3d_compiler();
    if (!dev || !ctx || !comp) return 0;
    ID3DBlob *bv = NULL, *bp = NULL;
    if (!compile(comp, "vs_main", "vs_4_0", &bv) || !compile(comp, "ps_main", "ps_4_0", &bp)) return 0;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), NULL, &vs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), NULL, &ps);
    {
        ID3DBlob *bt = NULL;
        if (!compile(comp, "ps_test", "ps_4_0", &bt)) return 0;
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(bt), ID3D10Blob_GetBufferSize(bt), NULL, &ps_t);
        ID3D10Blob_Release(bt);
        bt = NULL;   /* missing ps_h: no HUD protection (draws as before) */
        if (compile(comp, "ps_h", "ps_4_0", &bt)) {
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(bt), ID3D10Blob_GetBufferSize(bt), NULL, &ps_h);
            ID3D10Blob_Release(bt);
        }
        /* object sort fix shaders; any missing: TW objects are only tested (no object sort fix) */
        const char *on[17] = { "ps_to", "ps_ow", "ps_oc", "ps_och", "ps_rt", "ps_rh", "ps_r", "ps_om", "ps_omh",
                               "ps_pw", "ps_toe", "ps_owe", "ps_oce", "ps_ome", "ps_xd", "ps_xm", "ps_xc" };
        ID3D11PixelShader **op[17] = { &ps_to, &ps_ow, &ps_oc, &ps_och, &ps_rt, &ps_rh, &ps_r, &ps_om, &ps_omh,
                                       &ps_pw, &ps_toe, &ps_owe, &ps_oce, &ps_ome, &ps_xd, &ps_xm, &ps_xc };
        for (int k = 0; k < 17; k++) {
            bt = NULL;
            if (compile(comp, on[k], "ps_4_0", &bt)) {
                ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(bt), ID3D10Blob_GetBufferSize(bt), NULL, op[k]);
                ID3D10Blob_Release(bt);
            }
        }
    }
    D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "ATTR", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "DEPTH", 0, DXGI_FORMAT_R32_FLOAT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "DEPTH", 1, DXGI_FORMAT_R32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "DEPTH", 2, DXGI_FORMAT_R32_FLOAT, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "ATTR", 1, DXGI_FORMAT_R32G32_UINT, 0, 56, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    ID3D11Device_CreateInputLayout(dev, el, 8, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), &layout);
    ID3D10Blob_Release(bv);
    ID3D10Blob_Release(bp);

    D3D11_BUFFER_DESC bd = { 0 };
    bd.ByteWidth = VB_MAX * sizeof(HwVert);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &vb);
    D3D11_BUFFER_DESC cd = { 64, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    ID3D11Device_CreateBuffer(dev, &cd, NULL, &cb);

    D3D11_BLEND_DESC b = { 0 };
    b.RenderTarget[0].BlendEnable = TRUE;
    b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    b.RenderTarget[0].DestBlend = D3D11_BLEND_SRC1_ALPHA;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(dev, &b, &bs_dual);
    b.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_REV_SUBTRACT;
    ID3D11Device_CreateBlendState(dev, &b, &bs_sub);
    b.RenderTarget[0].BlendEnable = FALSE;
    b.RenderTarget[0].RenderTargetWriteMask = 0;
    ID3D11Device_CreateBlendState(dev, &b, &bs_none);
    b.RenderTarget[0].BlendEnable = TRUE;   /* oz store: max(stored, new) */
    b.RenderTarget[0].SrcBlend = b.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_MAX;
    b.RenderTarget[0].SrcBlendAlpha = b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_MAX;
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(dev, &b, &bs_max);
    b.RenderTarget[0].BlendOp = b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_MIN;
    ID3D11Device_CreateBlendState(dev, &b, &bs_min);

    D3D11_RASTERIZER_DESC r = { 0 };
    r.FillMode = D3D11_FILL_SOLID;
    r.CullMode = D3D11_CULL_NONE;
    r.ScissorEnable = TRUE;
    r.DepthClipEnable = FALSE;
    ID3D11Device_CreateRasterizerState(dev, &r, &rs);

    D3D11_DEPTH_STENCIL_DESC d = { 0 };
    ID3D11Device_CreateDepthStencilState(dev, &d, &ds_off);
    d.DepthEnable = TRUE;
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    ID3D11Device_CreateDepthStencilState(dev, &d, &ds_write);
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
    ID3D11Device_CreateDepthStencilState(dev, &d, &ds_test);
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ID3D11Device_CreateDepthStencilState(dev, &d, &ds_pre);

    verts = malloc(VB_MAX * sizeof(HwVert));
    shaders_ok = vs && ps && layout && vb && cb && bs_dual && bs_sub && rs && verts && ds_off && ds_write && ds_test && ds_pre && bs_none;
    if (!shaders_ok) rt_logf("hwgpu: setup failed\n");
    for (int k = 0; k < NSH; k++) sh_ss[k] = *sh_slot(k);
    if (shaders_ok) mesh_init();
    return shaders_ok;
}

static void rel(void **p) {
    if (*p) { IUnknown_Release((IUnknown *)*p); *p = NULL; }
}

static void **sh_slot(int k) {
    static void **const s[NSH] = { (void **)&vs, (void **)&ps, (void **)&ps_t, (void **)&ps_h, (void **)&ps_to, (void **)&ps_ow,
                                   (void **)&ps_oc, (void **)&ps_och, (void **)&ps_rt, (void **)&ps_rh, (void **)&ps_r,
                                   (void **)&ps_om, (void **)&ps_omh, (void **)&ps_pw, (void **)&ps_toe, (void **)&ps_owe,
                                   (void **)&ps_oce, (void **)&ps_ome, (void **)&ps_xd, (void **)&ps_xm, (void **)&ps_xc };
    return s[k];
}

/* MSAA shaders (once): the MS build of every hw_src shader (4_1: per-sample oz readers), resolve, copy. 1 = usable
   (every shader that exists single-sample must exist as MS too). */
static int ms_init(void) {
    if (ms_shaders) return ms_shaders > 0;
    ms_shaders = -1;
    pD3DCompile comp = (pD3DCompile)d3d_compiler();
    if (!comp) return 0;
    static const D3D_SHADER_MACRO def[] = { { "MS", "1" }, { NULL, NULL } };
    int all = 1;
    for (int k = 0; k < NSH; k++) {
        if (!sh_ss[k]) continue;
        ID3DBlob *b = NULL;
        if (compile_src(comp, hw_src, sizeof hw_src - 1, def, sh_name[k], k ? "ps_4_1" : "vs_4_1", &b)) {
            if (k) ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, (ID3D11PixelShader **)&sh_ms[k]);
            else ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, (ID3D11VertexShader **)&sh_ms[k]);
            ID3D10Blob_Release(b);
        }
        if (!sh_ms[k]) all = 0;
    }
    ID3DBlob *a = NULL, *b = NULL, *c = NULL;
    if (compile_src(comp, ms_src, sizeof ms_src - 1, NULL, "vs_fs", "vs_4_1", &a) &&
        compile_src(comp, ms_src, sizeof ms_src - 1, NULL, "ps_res", "ps_4_1", &b) &&
        compile_src(comp, ms_src, sizeof ms_src - 1, NULL, "ps_cpy", "ps_4_1", &c)) {
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(a), ID3D10Blob_GetBufferSize(a), NULL, &vs_fs);
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps_res);
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(c), ID3D10Blob_GetBufferSize(c), NULL, &ps_cpy);
    }
    if (a) ID3D10Blob_Release(a);
    if (b) ID3D10Blob_Release(b);
    if (c) ID3D10Blob_Release(c);
    D3D11_BUFFER_DESC kd = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    ID3D11Device_CreateBuffer(dev, &kd, NULL, &kcb);
    const int ok = all && vs_fs && ps_res && ps_cpy && kcb;
    if (!ok) rt_logf("hwgpu: MSAA shaders not available (needs D3D 10.1), MSAA off\n");
    ms_shaders = ok ? 1 : -1;
    return ok;
}

/* full-screen triangle draw of src (multi-sample SRV) into dst over (x, y, w, h); source texel = pixel + (ox, oy).
   ps_res averages the samples (resolve), ps_cpy copies sample by sample. */
static void ms_draw(ID3D11PixelShader *p, ID3D11ShaderResourceView *src, ID3D11RenderTargetView *dst, int x, int y, int w, int h,
                    int ox, int oy) {
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &dst, NULL);
    D3D11_VIEWPORT vp = { (float)x, (float)y, (float)w, (float)h, 0, 1 };
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, rs);
    D3D11_RECT sc = { x, y, x + w, y + h };
    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs_fs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, p, NULL, 0);
    const int32_t k[4] = { ox, oy, 0, 0 };
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)kcb, 0, NULL, k, 0, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &kcb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &src);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
}

/* rt region (hi-res pixels) -> rt1 (single sample) */
static void resolve(int x, int y, int w, int h) { if (NS > 1 && w > 0 && h > 0) ms_draw(ps_res, rsrv, rtv1, x, y, w, h, 0, 0); }

static void ao_free(void);
static void free_target(void) {
    rel((void **)&zrv); rel((void **)&zrtex); zr_used = 0;
    rel((void **)&scr_rtv); rel((void **)&scr_srv); rel((void **)&scr_ms);
    scr_w = scr_h = 0;
    ao_free();
    for (int k = 1; k >= 0; k--) {
        pic_use(k);
        rel((void **)&rtv1); rel((void **)&rsrv1); rel((void **)&rt1);
        rel((void **)&rtv); rel((void **)&rsrv); rel((void **)&rt);
        rel((void **)&dsv); rel((void **)&dsrv); rel((void **)&dtex);
        rel((void **)&xrtv); rel((void **)&xsrv); rel((void **)&xtex);
        x_tried = 0;
        rel((void **)&ortv); rel((void **)&osrv); rel((void **)&otex);
    }
    rel((void **)&staging); rel((void **)&scratch);
    scratch_w = scratch_h = 0;
    free(rb_buf); rb_buf = NULL;
}

int hw_scale(void) { return S; }
/* The target is shaped like the PS1's video memory, 1024 x 512. The game draws and shows its two pictures side by side in lines 0 to
   239; below are textures, which the native renderer keeps in a store of its own (texstore.h). So there the target is the upper half:
   half the graphics memory. Anything drawn or shown further down after all brings the whole height back (tall_need).
   RUGRATS_HALFTARGET=0 = always the whole height; tests: 2 = the whole height comes back after RUGRATS_HALFTARGETAT (200) pictures, 3 = and there is no
   memory for it */
static int TH = 512, tall_need, tall_no, th_test;
int hw_target_h(void) { return S ? TH : 512; }
static int th_want(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_HALFTARGET"); th_test = e ? atoi(e) : 1; on = th_test != 0; }
    return on && (!tall_need || tall_no) && st_on() ? 256 : 512;
}
/* the two pictures apart? Only with the half height: when that is given up something does not fit the two pictures */
static int pw_want(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_TWOPICS"); on = e ? atoi(e) != 0 : 1; }
    return on && !tall_need && th_want() == 256 ? 512 : 1024;
}
void gpu_native_sync(void);
static void th_check(void) {   /* between frames: another height? */
    static int n, at;
    if (!at) { const char *e = getenv("RUGRATS_HALFTARGETAT"); at = e && atoi(e) > 0 ? atoi(e) : 200; }
    if (S && TH == 256 && th_test >= 2 && ++n == at) tall_need = 1;
    if (!S || (TH == th_want() && PW == pw_want())) return;
    const int s = S, was = TH;
    gpu_native_sync();   /* the new target starts as a copy of VRAM */
    hw_end();
    hw_mark(0, 511);
    if ((was == 256 && th_test == 3) || !hw_begin(s)) {   /* no memory for the whole height: stay with the half */
        rt_logf("hwgpu: no whole target, staying with the upper half\n");
        tall_no = 1;
        free_target();
        hw_begin(s);
    }
}
int hw_samples_req(void) { return ns_req; }
int hw_samples(void) { return S ? NS : 0; }

void hw_end(void) {
    if (!S) return;
    hw_flush();
    free_target();
    S = 0;
    nlater = 0;   /* a new picture starts as a copy of all of VRAM */
}

static void quad(HwVert *o, float x0, float y0, float x1, float y1, uint32_t a0, uint32_t fl) {
    HwVert c[4];
    memset(c, 0, sizeof c);
    for (int k = 0; k < 4; k++) {
        c[k].x = (k & 1) ? x1 : x0; c[k].y = (k & 2) ? y1 : y0;
        c[k].clut = a0; c[k].flags = fl;
    }
    o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = c[1]; o[4] = c[3]; o[5] = c[2];
}

/* the targets of the picture in use, n samples; 1 = made, 0 = no, -1 = not with MSAA */
static int pic_make(int s, int n) {
    D3D11_TEXTURE2D_DESC t = { 0 };
    t.Width = (UINT)(PW * s); t.Height = (UINT)(TH * s); t.MipLevels = 1; t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t.SampleDesc.Count = (UINT)n;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = ID3D11Device_CreateTexture2D(dev, &t, NULL, &rt);
    if (FAILED(hr) && n > 1) { rt_logf("hwgpu: no %dx MSAA %dx%d target (%08lx), MSAA off\n", n, t.Width, t.Height, hr); return -1; }
    if (FAILED(hr)) { rt_logf("hwgpu: no %dx%d target (%08lx)\n", t.Width, t.Height, hr); return 0; }
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)rt, NULL, &rsrv);
    if (!rtv || !rsrv) return 0;
    t.Format = DXGI_FORMAT_R32_TYPELESS;   /* D32_FLOAT to draw, R32_FLOAT to read (ao_view) */
    t.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &dtex))) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dd = { DXGI_FORMAT_D32_FLOAT, n > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D };
        D3D11_SHADER_RESOURCE_VIEW_DESC sd = { DXGI_FORMAT_R32_FLOAT, n > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D };
        if (n == 1) sd.Texture2D.MipLevels = 1;
        ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)dtex, &dd, &dsv);
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)dtex, &sd, &dsrv);
    }
    if (dsv) ID3D11DeviceContext_ClearDepthStencilView(ctx, dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
    else { rel((void **)&dtex); rt_logf("hwgpu: no depth target, depth check off\n"); }
    if (dsv) {   /* object depth (object sort fix) */
        t.Format = DXGI_FORMAT_R32_FLOAT;
        t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &otex))) {
            ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)otex, NULL, &ortv);
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)otex, NULL, &osrv);
        }
        if (ortv && osrv) { const float zero[4] = { 0 }; ID3D11DeviceContext_ClearRenderTargetView(ctx, ortv, zero); }
        else { rel((void **)&ortv); rel((void **)&osrv); rel((void **)&otex); rt_logf("hwgpu: no object depth target, object sort fix off\n"); }
    }
    if (n > 1) {   /* single-sample resolve target; any missing multi-sample piece (memory) = MSAA off */
        t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        t.SampleDesc.Count = 1;
        t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &rt1))) {
            ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt1, NULL, &rtv1);
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)rt1, NULL, &rsrv1);
        }
        if (!rtv1 || !rsrv1 || !dsv || !ortv) {
            rt_logf("hwgpu: %dx MSAA targets incomplete (memory?), MSAA off\n", n);
            return -1;
        }
    }
    return 1;
}
int hw_begin(int s) {
    st_epoch += 1u << 20;   /* writes to video memory were not counted without a target */
    const int want = gpu_msaa();
    if (S == s && rt && ns_req == want) return 1;
    hw_end();
    if (!init_shared()) return 0;
    ns_req = want;
    int n = want;
    if (n > 1 && !ms_init()) n = 1;
    while (n > 1) {   /* every multi-sample format must support n samples */
        UINT q0 = 0, q1 = 0, q2 = 0;
        ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_R8G8B8A8_UNORM, (UINT)n, &q0);
        ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_D32_FLOAT, (UINT)n, &q1);
        ID3D11Device_CheckMultisampleQualityLevels(dev, DXGI_FORMAT_R32_FLOAT, (UINT)n, &q2);
        if (q0 && q1 && q2) break;
        rt_logf("hwgpu: %dx MSAA not supported, trying %dx\n", n, n / 2);
        n /= 2;
    }
again:
    TH = th_want(); PW = pw_want(); NP = 1024 / PW;
    for (int k = 0; k < NP; k++) {
        pic_use(k);
        const int ok = pic_make(s, n);
        if (ok > 0) continue;
        free_target();
        if (!ok) return 0;
        n = 1;
        goto again;
    }
    pic_use(0);
    NS = n;
    for (int k = 0; k < NSH; k++) *sh_slot(k) = NS > 1 ? sh_ms[k] : sh_ss[k];   /* MS builds with MSAA */
    S = s; W = PW * s; H = TH * s;
    nverts = nruns = nsegs = ninst = ngidx = nloose = 0;
    rd_x0 = 1 << 30; rd_x1 = -1;
    /* start as a nearest-neighbour copy of the native VRAM */
    dirty_y0 = 0; dirty_y1 = 511;
    HwVert q[6];
    quad(q, 0, 0, 1024.0f * (float)s, (float)H, 0, HWF_BLIT);
    hw_add(q, 6, 0, HW_DM_NONE, 0, 0, 1023, 511);
    hw_flush();
    if (NS > 1) rt_logf("hwgpu: D3D11 renderer at %dx (%s%dx%d), %dx MSAA\n", s, NP > 1 ? "2 x " : "", W, H, NS);
    else rt_logf("hwgpu: D3D11 renderer at %dx (%s%dx%d)\n", s, NP > 1 ? "2 x " : "", W, H);
    return 1;
}

int hw_deco(void) { return 0; }
/* Models kept on the GPU (2026-12-25; first in gpu_sdl.c): sorted by the depth buffer, which their colour draw also
   writes, so they need the early-Z room depth (hw_flush: ez). Without it seasonal.c sends polygons. */
int hw_mesh_on(void) {
    return S && dsv && vs_mesh[NS > 1] && layout_m && cb_m && rs_m && gpu_room_test() && early_z() && ps_pw && ps_toe && ps_owe && ps_oce && ps_ome;
}
int hw_mesh_set(int id, const HwMeshVert *v, int n) {
    if (!shaders_ok || id < 0 || id >= HW_MESHES || n <= 0) return 0;
    D3D11_BUFFER_DESC d = { (UINT)n * (UINT)sizeof *v, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA sd = { v, 0, 0 };
    ID3D11Buffer *b = NULL;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &d, &sd, &b))) { rt_logf("hwgpu: model %d: no buffer\n", id); return 0; }
    if (meshes[id].b) ID3D11Buffer_Release(meshes[id].b);
    meshes[id].b = b; meshes[id].n = n;
    return 1;
}
void hw_mesh_add(int id, const float m[12], const HwVert *cover, int ncover, int dm, int cx0, int cy0, int cx1, int cy1) {
    if (!S || id < 0 || id >= HW_MESHES || !meshes[id].b || ncover <= 0) return;
    if (ninst >= INST_MAX || nverts + ncover > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    for (int k = 0; k < 12; k++) insts[ninst].m[k] = m[k] * (k < 8 ? (float)S : 1.0f);
    insts[ninst].flags[0] = cover[0].flags; insts[ninst].id = id; insts[ninst].room = 0;
    mesh_next = ninst++;
    hw_add(cover, ncover, 0, dm, cx0, cy0, cx1, cy1);
    mesh_next = -1;
}
int hw_room_on(void) {
    if (!S || !dsv || !shaders_ok || !gpu_room_test() || !early_z() || !ps_pw || !ps_toe || !ps_owe || !ps_oce || !ps_ome) return 0;
    if (!room_tried) room_init();
    const int k = NS > 1;
    if (!vs_room[k] || !ps_room[k] || !ps_roomz[k] || !ps_objc[k] || !ps_objo[k] || !layout_r || !cb_m || !rs_r[0] || !rs_r[1]) return 0;
    if (!zrv) {
        D3D11_TEXTURE2D_DESC t = { 0 };
        t.Width = (UINT)W; t.Height = (UINT)H; t.MipLevels = 1; t.ArraySize = 1;
        t.Format = DXGI_FORMAT_D32_FLOAT; t.SampleDesc.Count = (UINT)NS;
        t.Usage = D3D11_USAGE_DEFAULT; t.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &zrtex))) { zrtex = NULL; return 0; }
        ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)zrtex, NULL, &zrv);
        if (!zrv) { rel((void **)&zrtex); return 0; }
        ID3D11DeviceContext_ClearDepthStencilView(ctx, zrv, D3D11_CLEAR_DEPTH, 0.0f, 0);
        zr_used = 0;
        rt_logf("hwgpu: native rooms on\n");
    }
    return 1;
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
    if (mat_val[k][0] != t[0].rep || mat_val[k][1] != t[0].rrect || mat_val[k][2] != (uint32_t)a) matb_new = 1;
    mat_val[k][0] = t[0].rep; mat_val[k][1] = t[0].rrect; mat_val[k][2] = (uint32_t)a;
}
static void tri_box(const HwVert *t, int n, float *b);
static void mat_update(void) {   /* before a batch is drawn */
    static int had;
    float had_b[4] = { 0 };
    const int nt = st_on() && st_init(), act = tex_active() || nt;
    int any = 0;
    vr_need = 1;
    if (!act && !had) return;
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
        ID3D11DeviceContext_PSSetShaderResources(ctx, 4, 1, &st_srv);
        st_vr += (uint32_t)vr_need;
        st_log();
    }
    had = act;
    if (!any) return;
    if (!matb) {
        D3D11_BUFFER_DESC d = { sizeof mat_val, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0 };
        D3D11_SUBRESOURCE_DATA sd0 = { mat_val, 0, 0 };
        if (FAILED(ID3D11Device_CreateBuffer(dev, &d, &sd0, &matb))) { matb = NULL; vr_need = 1; return; }
        D3D11_SHADER_RESOURCE_VIEW_DESC sd; memset(&sd, 0, sizeof sd);
        sd.Format = DXGI_FORMAT_R32G32B32A32_UINT; sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; sd.Buffer.NumElements = MAT_MAX;
        ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)matb, &sd, &matv);
        matb_new = 0;
    }
    if (matb_new) {
        const D3D11_BOX b = { 0, 0, 0, (UINT)nmat * sizeof mat_val[0], 1, 1 };
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)matb, 0, &b, mat_val, 0, 0);
        matb_new = 0;
    }
    ID3D11DeviceContext_VSSetShaderResources(ctx, 6, 1, &matv);
}
static int hw_room_buf(int id, const HwRoomVert *v, int n, int nback, int nglass);
int hw_room_set(int id, const HwRoomVert *v, int n, int nback, int nglass) {
    if (!shaders_ok || id < 0 || id >= HW_ROOMS || n + nglass <= 0) return 0;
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
    const int ok = hw_room_buf(id, t, n, nback, nglass);
    free(t);
    if (!ok) { free(mt); return 0; }
    free(rooms[id].mat); rooms[id].mat = mt; rooms[id].nmat = nm;
    return 1;
}
static int hw_room_buf(int id, const HwRoomVert *v, int n, int nback, int nglass) {
    for (int i = 0; i < ninst; i++) if (insts[i].room && insts[i].id == id) { hw_flush(); break; }   /* queued with the old contents */
    D3D11_BUFFER_DESC d = { (UINT)(n + nglass) * (UINT)sizeof *v, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0 };
    D3D11_SUBRESOURCE_DATA sd = { v, 0, 0 };
    ID3D11Buffer *b = NULL;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &d, &sd, &b))) return 0;
    if (rooms[id].b) ID3D11Buffer_Release(rooms[id].b);
    rooms[id].b = b; rooms[id].n = n; rooms[id].nback = nback; rooms[id].nglass = nglass;
    return 1;
}
static int glass_i, glass_c, glass_s;                  /* hw_glass_add -> hw_room_add */
void hw_room_add(int id, const float m[12], uint32_t flags, uint32_t tpw, int twosided, int cx0, int cy0, int cx1, int cy1) {
    if (!S || !zrv || id < 0 || id >= HW_ROOMS || !rooms[id].b) return;
    if (ninst >= INST_MAX || nverts + 6 > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    for (int k = 0; k < 12; k++) insts[ninst].m[k] = m[k] * (k < 8 ? (float)S : 1.0f);
    insts[ninst].flags[0] = flags; insts[ninst].flags[1] = tpw; insts[ninst].id = id; insts[ninst].room = 1 + twosided;
    insts[ninst].fresh = zr_new; zr_new = 0;
    insts[ninst].gi = glass_i; insts[ninst].gn = glass_c; insts[ninst].gsub = glass_s;
    {   /* the eye: where all three rows of the matrix are 0 */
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
        for (int c = 0; c < 4; c++) insts[ninst].eye[c] = (float)(d[c] / s);
    }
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
    if (!S || !zrv || id < 0 || id >= HW_ROOMS || !rooms[id].b || n + nsub <= 0 || n + nsub > GIDX_MAX) return;
    if (!gib) {
        D3D11_BUFFER_DESC d = { sizeof gidx, D3D11_USAGE_DYNAMIC, D3D11_BIND_INDEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
        if (FAILED(ID3D11Device_CreateBuffer(dev, &d, NULL, &gib))) { gib = NULL; return; }
    }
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
    if (!S || !zrv || n <= 0 || n > LOOSE_MAX) return;
    if (!lvb) {
        D3D11_BUFFER_DESC d = { sizeof loose_v, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
        if (FAILED(ID3D11Device_CreateBuffer(dev, &d, NULL, &lvb))) { lvb = NULL; return; }
    }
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
    insts[ninst].fresh = zr_new; zr_new = 0;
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
/* native room of run i: its colour (z = 0), the shifted depth for the objects' tests (1) or its object depth (2). Leaves the polygons' vertex
   states behind; the caller sets pixel shader, target, blend and depth states again */
static float room_pull;   /* draw_room: this many camera units nearer still */
static void draw_room(int i, int z) {
    const int in = runs[i].mesh, id = insts[in].id, k = NS > 1;
    const int loose = (insts[in].room - 1) & HWR_LOOSE;
    if (loose ? !lvb : !rooms[id].b) return;
    UINT stride = sizeof(HwRoomVert), off = 0;
    /* objects (room 3, 4): the colour is sorted with the rooms' exact depth, so they get the gap there; the shifted depth has it already */
    const int two = insts[in].room - 1, obj = two & HWR_OBJ, close = two & HWR_NEAR, nfr = loose ? 0 : rooms[id].n - rooms[id].nback;
    const float gap = 4096.0f * gpu_depth_k(), fo = obj && !close && z <= 0 ? -gap : 0, bo = fo + 4 * gap;
    static float ag = -1;   /* characters over props they touch (feet a little inside what they stand on) */
    if (ag < 0) { const char *e = getenv("RUGRATS_ACTORGAP"); ag = e ? (float)atof(e) : 24.0f; }
    const float pg = gap + (loose ? insts[in].nearer * ag : two & HWR_ACTOR ? ag : 0) + room_pull;
    memcpy(&insts[in].flags[2], &fo, 4); memcpy(&insts[in].flags[3], &pg, 4);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb_m, 0, NULL, insts[in].m, 0, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, layout_r);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, loose ? &lvb : &rooms[id].b, &stride, &off);
    ID3D11DeviceContext_VSSetShader(ctx, vs_room[k], NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 1, 1, &cb_m);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 1, 1, &cb_m);
    ID3D11DeviceContext_PSSetShader(ctx, z == 1 ? ps_roomz[k] : z == 2 ? ps_objo[k] : z == 3 ? ps_roomm : close ? ps_objc[k] : ps_room[k], NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, (room_bias ? rs_rb : rs_r)[two == HWR_BACK || two & HWR_GLASS]);
    if (loose) ID3D11DeviceContext_Draw(ctx, (UINT)insts[in].gn, (UINT)insts[in].gi);
    else if (two & HWR_GLASS) {   /* sorted and turned by hooks.c glass_order; z = the part: 0 or the darkening one (-1) */
        const UINT c = (UINT)(z ? insts[in].gsub : insts[in].gn);
        ID3D11DeviceContext_IASetIndexBuffer(ctx, gib, DXGI_FORMAT_R16_UINT, 0);
        if (c) ID3D11DeviceContext_DrawIndexed(ctx, c, (UINT)(insts[in].gi + (z ? insts[in].gn : 0)), rooms[id].n);
    } else if (two & HWR_PICK) {
        ID3D11DeviceContext_IASetIndexBuffer(ctx, gib, DXGI_FORMAT_R16_UINT, 0);
        if (insts[in].gn) ID3D11DeviceContext_DrawIndexed(ctx, (UINT)insts[in].gn, (UINT)insts[in].gi, 0);
    } else if (nfr) ID3D11DeviceContext_Draw(ctx, (UINT)nfr, 0);
    if (obj && two & HWR_BACK && !(two & HWR_GLASS) && rooms[id].nback) {
        memcpy(&insts[in].flags[2], &bo, 4);
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb_m, 0, NULL, insts[in].m, 0, 0);
        if (!(two & HWR_PICK)) ID3D11DeviceContext_Draw(ctx, (UINT)rooms[id].nback, (UINT)nfr);
        else if (insts[in].gsub) ID3D11DeviceContext_DrawIndexed(ctx, (UINT)insts[in].gsub, (UINT)(insts[in].gi + insts[in].gn), 0);
    }
    stride = sizeof(HwVert);
    ID3D11DeviceContext_IASetInputLayout(ctx, layout);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, rs);
}
/* run i with the pixel shader, blend and depth states set by the caller */
static void draw_run(int i) {
    if (runs[i].mesh < 0) { ID3D11DeviceContext_Draw(ctx, (UINT)runs[i].n, (UINT)runs[i].first); return; }
    const int in = runs[i].mesh, id = insts[in].id;
    UINT stride = sizeof(HwMeshVert), off = 0;
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb_m, 0, NULL, insts[in].m, 0, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, layout_m);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &meshes[id].b, &stride, &off);
    ID3D11DeviceContext_VSSetShader(ctx, vs_mesh[NS > 1], NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 1, 1, &cb_m);
    ID3D11DeviceContext_RSSetState(ctx, rs_m);
    ID3D11DeviceContext_Draw(ctx, (UINT)meshes[id].n, 0);
    stride = sizeof(HwVert);   /* back to the polygons' */
    ID3D11DeviceContext_IASetInputLayout(ctx, layout);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_RSSetState(ctx, rs);
}
void hw_mark(int y0, int y1) {
    if (y1 > 511 || y0 < 0) { y0 = 0; y1 = 511; }
    if (dirty_y0 > dirty_y1) { dirty_y0 = y0; dirty_y1 = y1; return; }
    if (y0 < dirty_y0) dirty_y0 = y0;
    if (y1 > dirty_y1) dirty_y1 = y1;
}

void hw_note_read(int x0, int y0, int x1, int y1) {
    if (rd_x0 > rd_x1) { rd_x0 = x0; rd_x1 = x1; rd_y0 = y0; rd_y1 = y1; return; }
    if (x0 < rd_x0) rd_x0 = x0;
    if (x1 > rd_x1) rd_x1 = x1;
    if (y0 < rd_y0) rd_y0 = y0;
    if (y1 > rd_y1) rd_y1 = y1;
}

void hw_guard(int x0, int y0, int x1, int y1) {
    if (!S) return;
    if (x1 > 1023 || y1 > 511) { x0 = y0 = 0; x1 = 1023; y1 = 511; }
    if (rd_x0 <= rd_x1 && !(x1 < rd_x0 || x0 > rd_x1 || y1 < rd_y0 || y0 > rd_y1)) hw_flush();
    hw_mark(y0, y1);
    if (hw_native_on()) hw_touch(x0, y0, x1, y1);
}

/* 2D triangles a, b (3 vertices each): 1 when their interiors may overlap (separating axis test on the 6 edge
   normals). Triangles that only share an edge or a corner are separated (same float maths on the shared vertices,
   and D3D's top-left rule never gives one pixel to both); other near-touching pairs need a 1/128 px gap. Zero-area triangles draw
   nothing: separated. */
static int tri_overlap(const HwVert *a, const HwVert *b) {
    for (int t = 0; t < 2; t++) {
        const HwVert *p = t ? b : a;
        for (int e = 0; e < 3; e++) {
            float nx = p[(e + 1) % 3].y - p[e].y, ny = p[e].x - p[(e + 1) % 3].x;
            if (nx == 0 && ny == 0) continue;
            float a0 = a[0].x * nx + a[0].y * ny, a1 = a0, b0 = b[0].x * nx + b[0].y * ny, b1 = b0;
            for (int k = 1; k < 3; k++) {
                float d = a[k].x * nx + a[k].y * ny; if (d < a0) a0 = d; if (d > a1) a1 = d;
                d = b[k].x * nx + b[k].y * ny; if (d < b0) b0 = d; if (d > b1) b1 = d;
            }
            /* apart by a gap of 1/128 px (vertices snap to 1/256 px), or touching exactly (shared edge) */
            const float g2 = (nx * nx + ny * ny) * (1.0f / 16384.0f);
            if (a1 == b0 || b1 == a0 || (a1 < b0 && (b0 - a1) * (b0 - a1) >= g2) || (b1 < a0 && (a0 - b1) * (a0 - b1) >= g2)) return 0;
        }
    }
    return 1;
}

/* Run merging (RUGRATS_RUNMERGE, default 1; 0 = old behaviour: only a piece right after a run with the same state
   joins it, TW never). A new piece joins the latest run with the same state (sub, depth mode, clip) when none of its
   triangles can cover a pixel that a triangle of a later run covers: moving a draw past draws on other pixels
   changes nothing (every buffer here - colour, depth, oz - is read and written per pixel). TW runs also need their
   own triangles not to overlap (each stores its oz value after the whole run's colour draw; later triangles on the
   same pixels must see it). Why: the game draws objects (TW) and room pieces (WRITE) interleaved in its OT order, and
   every TW / room run costs a render target switch (colour -> oz -> colour) that stalls the GPU. The space station
   (db 7?) had ~1000 runs per frame -> ~4.7 ms of GPU time at any resolution (2026-11-12). Vertices stay in add order
   in `verts` (segments); hw_flush writes them to the vertex buffer grouped by run. */
#define LOOK_RUNS 24      /* how far back (in runs) a piece may look for a run with the same state */
#define LOOK_TRIS 2048    /* most triangles / segments checked for one piece (else it starts a new run) */
static int run_seg0[RUN_MAX], run_segl[RUN_MAX];   /* first / last segment of each run */
static float run_bb[RUN_MAX][4];                   /* each run's bounding box */
static int run_merge(void) { static int z = -1; if (z < 0) { const char *e = getenv("RUGRATS_RUNMERGE"); z = e ? atoi(e) : 1; } return z; }

static void tri_box(const HwVert *t, int n, float *b) {
    b[0] = b[2] = t[0].x; b[1] = b[3] = t[0].y;
    for (int k = 1; k < n; k++) {
        if (t[k].x < b[0]) b[0] = t[k].x; if (t[k].x > b[2]) b[2] = t[k].x;
        if (t[k].y < b[1]) b[1] = t[k].y; if (t[k].y > b[3]) b[3] = t[k].y;
    }
}

static int box_apart(const float *a, const float *b) { return a[2] <= b[0] || b[2] <= a[0] || a[3] <= b[1] || b[3] <= a[1]; }

/* 1 when the n new vertices v (box bb) may join run K: no overlap with any triangle of a later run (and of K itself
   when self) */
static int seg_clear(int K, int self, const HwVert *v, int n, const float *bb) {
    int budget = LOOK_TRIS;
    for (int r = self ? K : K + 1; r < nruns; r++) {
        if (box_apart(bb, run_bb[r])) continue;
        for (int s = run_seg0[r]; s >= 0; s = segs[s].next) {
            if (--budget < 0) return 0;
            const float sb[4] = { segs[s].x0, segs[s].y0, segs[s].x1, segs[s].y1 };
            if (box_apart(bb, sb)) continue;
            for (int t = 0; t + 3 <= segs[s].n; t += 3) {
                const HwVert *o = verts + segs[s].first + t;
                if (--budget < 0) return 0;
                float ob[4];
                tri_box(o, 3, ob);
                if (box_apart(bb, ob)) continue;
                for (int u = 0; u + 3 <= n; u += 3) {
                    float nb[4];
                    tri_box(v + u, 3, nb);
                    hw_prof_tests++;
                    if (!box_apart(nb, ob) && tri_overlap(v + u, o)) return 0;
                }
            }
        }
    }
    return 1;
}

/* What the game uploads also belongs in the hi-res picture, as native pixels: a movie's frame, but also every texture, and those are
   hardly ever looked at there. The native renderer keeps such an upload waiting until something draws on it, copies it, shows it or
   reads the picture back. */
void gpu_blit(int x, int y, int w, int h);   /* gpu.c */
static void later_now(int x0, int y0, int x1, int y1) {   /* the waiting ones that touch this area */
    if (!nlater || later_busy) return;
    later_busy = 1;
    for (int i = 0; i < nlater;) {
        if (later[i].x0 > x1 || later[i].x1 < x0 || later[i].y0 > y1 || later[i].y1 < y0) { i++; continue; }
        const int x = later[i].x0, y = later[i].y0, w = later[i].x1 - x + 1, h = later[i].y1 - y + 1;
        later[i] = later[--nlater];
        gpu_blit(x, y, w, h);
    }
    later_busy = 0;
}
void hw_blit_later(int x, int y, int w, int h) {
    if (y >= TH) return;   /* not in the target */
    if (!hw_native_on() || !st_on() || x < 0 || y < 0 || x + w > 1024 || y + h > 512) { gpu_blit(x, y, w, h); return; }
    for (int i = 0; i < nlater; i++) if (later[i].x0 <= x && later[i].y0 <= y && later[i].x1 >= x + w - 1 && later[i].y1 >= y + h - 1) return;
    if (nlater == LATER_MAX) later_now(0, 0, 1023, 511);
    later[nlater].x0 = x; later[nlater].y0 = y; later[nlater].x1 = x + w - 1; later[nlater++].y1 = y + h - 1;
}

void hw_add(const HwVert *v, int n, int sub, int dm, int cx0, int cy0, int cx1, int cy1) {
    if (!S || n <= 0) return;
    if (nlater && !later_busy) {
        float b[4];
        tri_box(v, n, b);
        const int x0 = (int)(b[0] / (float)S) - 1, y0 = (int)(b[1] / (float)S) - 1, x1 = (int)(b[2] / (float)S) + 1, y1 = (int)(b[3] / (float)S) + 1;
        later_now(x0 > cx0 ? x0 : cx0, y0 > cy0 ? y0 : cy0, x1 < cx1 ? x1 : cx1, y1 < cy1 ? y1 : cy1);
    }
    if (!dsv) dm = HW_DM_NONE;
    const int mesh = mesh_next;
    if (cy1 >= TH && !(v[0].flags & HWF_BLIT)) {
        float b[4];
        tri_box(v, n, b);
        if (mesh >= 0 ? cy0 >= TH : b[3] > (float)H + 1 && b[1] < (float)(cy1 + 1) * (float)S && dm != HW_DM_CLEAR) {
            if (!tall_need) rt_logf("hwgpu: drawn below line %d (area %d..%d): the whole target from the next picture on\n", TH, cy0, cy1);
            tall_need = 1;
        }
    }
    if (nverts + n > VB_MAX || nruns >= RUN_MAX || nsegs >= SEG_MAX) hw_flush();
    if (n > VB_MAX) return;
    int K = -1;
    for (int i = nruns - 1; mesh < 0 && i >= 0 && i >= nruns - LOOK_RUNS; i--)
        if (runs[i].mesh < 0 && runs[i].sub == sub && runs[i].dm == dm && runs[i].x0 == cx0 && runs[i].y0 == cy0 && runs[i].x1 == cx1 && runs[i].y1 == cy1) { K = i; break; }
        else if (!run_merge()) break;
    float bb[4];
    tri_box(v, n, bb);
    int join = K >= 0 && K == nruns - 1 && dm != HW_DM_TW;   /* old rule: right after a run with the same state */
    if (!join && K >= 0 && run_merge()) join = seg_clear(K, dm == HW_DM_TW, v, n, bb);
    memcpy(verts + nverts, v, (size_t)n * sizeof *v);
    for (int t = 0; t + 3 <= n; t += 3) tex_tag(verts + nverts + t, cx0, cy0, cx1, cy1);   /* texture packs; also clears rep for all */
    {
        const int nt = st_on();
        for (int t = 0; t + 3 <= n; t += 3) vmat[(nverts + t) / 3] = (uint16_t)(nt ? mat_tri(verts + nverts + t) : 0);
    }
    if (join) {
        runs[K].n += n;
        float *rb = run_bb[K];
        if (bb[0] < rb[0]) rb[0] = bb[0]; if (bb[1] < rb[1]) rb[1] = bb[1]; if (bb[2] > rb[2]) rb[2] = bb[2]; if (bb[3] > rb[3]) rb[3] = bb[3];
    } else {
        K = nruns++;
        runs[K].sub = sub; runs[K].dm = dm; runs[K].x0 = cx0; runs[K].y0 = cy0; runs[K].x1 = cx1; runs[K].y1 = cy1;
        runs[K].n = n; runs[K].mesh = mesh;
        run_seg0[K] = run_segl[K] = -1;
        memcpy(run_bb[K], bb, sizeof bb);
    }
    const int l = run_segl[K];
    if (l >= 0 && l == nsegs - 1 && segs[l].first + segs[l].n == nverts) {   /* extend the run's last segment */
        segs[l].n += n;
        if (bb[0] < segs[l].x0) segs[l].x0 = bb[0]; if (bb[2] > segs[l].x1) segs[l].x1 = bb[2];
        if (bb[1] < segs[l].y0) segs[l].y0 = bb[1]; if (bb[3] > segs[l].y1) segs[l].y1 = bb[3];
    } else {
        segs[nsegs].run = K; segs[nsegs].first = nverts; segs[nsegs].n = n; segs[nsegs].next = -1;
        segs[nsegs].x0 = bb[0]; segs[nsegs].y0 = bb[1]; segs[nsegs].x1 = bb[2]; segs[nsegs].y1 = bb[3];
        if (l >= 0) segs[l].next = nsegs; else run_seg0[K] = nsegs;
        run_segl[K] = nsegs++;
    }
    nverts += n;
}

/* RUGRATS_ANISOSHOW=1 (debug): pixels that take anisotropic taps are drawn red */
static int aniso_show(void) { static int z = -1; if (z < 0) z = getenv("RUGRATS_ANISOSHOW") != NULL; return z; }

/* an area of video memory in the picture in use, in its own hi-res pixels; empty = not in it */
static D3D11_RECT pic_rect(int x0, int y0, int x1, int y1) {
    x0 -= PX; x1 -= PX;
    if (x0 < 0) x0 = 0;
    if (x1 >= PW) x1 = PW - 1;
    return (D3D11_RECT){ x0 * S, y0 * S, (x1 + 1) * S, (y1 + 1) * S };
}
static D3D11_RECT run_rect(int i) {   /* where run i may draw in it */
    const float a = (float)(PX * S), b = a + (float)W;
    if (NP > 1 && runs[i].mesh < 0 && (run_bb[i][2] < a - 2 || run_bb[i][0] > b + 2)) return (D3D11_RECT){ 0, 0, 0, 0 };
    return pic_rect(runs[i].x0, runs[i].y0, runs[i].x1, runs[i].y1);
}
static int run_here(int i) { const D3D11_RECT c = run_rect(i); return c.right > c.left && c.bottom > c.top; }
static int run_next(int i) { return NP == 1 || run_here(i + 1); }   /* the one after it is in this picture too */

static void set_pass(int pass) {
    const int an = gpu_aniso();
    struct { float rt[4]; uint32_t cfg[4]; float ex[4]; uint32_t cf2[4]; } c = { { 2.0f / (1024 * S), 2.0f / (512 * S), 1.0f / S, 0.5f / S }, { (uint32_t)S, (uint32_t)pass, 0, 0 },
                                                                 { gpu_room_obj_k(), 64.0f * S * gpu_depth_slope(), (float)gpu_room_obj_span(), gpu_floor_k() },
                                                                 { (uint32_t)(an > 1 ? an : 1), (uint32_t)aniso_show() | (uint32_t)PX << 1, (uint32_t)gpu_propsort(), 0 } };
    { float pk = gpu_posed_k(); memcpy(&c.cf2[3], &pk, 4); }
    float k = gpu_depth_k(), k2 = gpu_objsort_k();
    memcpy(&c.cfg[2], &k, 4);
    memcpy(&c.cfg[3], &k2, 4);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, &c, 0, 0);
}

uint64_t hw_prof_flushes, hw_prof_verts, hw_prof_rows, hw_prof_runs, hw_prof_dm[8];

/* Occlusion boxes (2026-11-16, hooks.c low-wall rule): a room's box, as triangles with the room depth scale in z,
   drawn depth-only (no pixel shader, no depth write) inside an occlusion query right after the batch's room depth
   pass. The box is "visible" when any sample is not behind the stored room depth (the pass stores the gap-shifted
   depth, i.e. a little farther: errs to visible). Results come back a frame or more later (oc_read at present).
   hw_occl_hidden(id) = the newest result is recent and says hidden, and no visible result within `hold` presents.
   No result / old result / no depth pass = not hidden. RUGRATS_OCCLSYNC=1 waits for each result (tests: same
   one-frame delay in every run). */
#define OC_IDS 4096   /* hash slots (power of 2) */
#define OC_Q 512
#define OC_BOX 256
#define OC_V (OC_BOX * 72)
static struct { ID3D11Query *q; uint32_t id; int fly; uint32_t tick; } ocq[OC_Q];
static struct { uint32_t id; int first, n, x0, y0, x1, y1; } ocb[OC_BOX];
static HwVert ocv[OC_V];
static int oc_nb, oc_nv, oc_sync = -1;
static uint32_t oc_tick;
static struct { uint32_t key, res, vis; uint8_t have, hid, seen; } oci[OC_IDS];   /* by key (0 = free), linear probing */
static int oc_slot(uint32_t key, int make) {
    uint32_t h = (key * 2654435761u) >> 20;
    int old = -1;
    for (int i = 0; i < 16; i++) {
        const int k = (int)((h + (uint32_t)i) & (OC_IDS - 1));
        if (oci[k].key == key) return k;
        if (!oci[k].key || oc_tick - oci[k].res > 600) { if (old < 0) old = k; if (!oci[k].key) break; }
    }
    if (!make || old < 0) return -1;
    memset(&oci[old], 0, sizeof oci[old]); oci[old].key = key;
    return old;
}
void hw_occl_reset(void) { memset(oci, 0, sizeof oci); for (int k = 0; k < OC_Q; k++) ocq[k].id = 0; }
uint64_t hw_prof_occl, hw_prof_occl_hid, hw_prof_dmv[8];
void hw_occl_add(uint32_t id, const HwVert *v, int n, int cx0, int cy0, int cx1, int cy1) {
    if (!S || !id || n <= 0 || n > 72 || oc_nb >= OC_BOX || oc_nv + n > OC_V) return;
    memcpy(ocv + oc_nv, v, (size_t)n * sizeof *v);
    ocb[oc_nb].id = id; ocb[oc_nb].first = oc_nv; ocb[oc_nb].n = n;
    ocb[oc_nb].x0 = cx0; ocb[oc_nb].y0 = cy0; ocb[oc_nb].x1 = cx1; ocb[oc_nb].y1 = cy1;
    oc_nb++; oc_nv += n;
}
int hw_occl_hidden(uint32_t key, int hold) {
    const int id = S && key ? oc_slot(key, 0) : -1;
    if (id < 0 || !oci[id].have || !oci[id].hid) return 0;
    if (oc_tick - oci[id].res > 6) return 0;
    return !oci[id].seen || oc_tick - oci[id].vis > (uint32_t)hold;
}
/* a result not older than `age` presents says visible: the caller may skip re-testing for a few frames (a box that
   passes the depth test is the costly kind to draw; a hidden one is rejected early) */
int hw_occl_seen(uint32_t key, int age) {
    const int id = S && key ? oc_slot(key, 0) : -1;
    return id >= 0 && oci[id].have && !oci[id].hid && oc_tick - oci[id].res <= (uint32_t)age;
}
static void oc_read(void) {
    if (oc_sync < 0) { const char *e = getenv("RUGRATS_OCCLSYNC"); oc_sync = e ? atoi(e) != 0 : 0; }
    for (int k = 0; k < OC_Q; k++) {
        if (!ocq[k].fly) continue;
        UINT64 n = 0;
        HRESULT hr;
        int spin = 0;
        while ((hr = ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)ocq[k].q, &n, sizeof n, oc_sync ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE &&
               oc_sync && spin++ < 2000000) YieldProcessor();
        if (hr == S_FALSE) { if (oc_tick - ocq[k].tick > 30) ocq[k].fly = 0; continue; }
        ocq[k].fly = 0;
        if (hr != S_OK) continue;
        const int id = ocq[k].id ? oc_slot(ocq[k].id, 1) : -1;
        if (id < 0) continue;
        if (oci[id].have && (int32_t)(ocq[k].tick - oci[id].res) < 0) continue;   /* older than what we have */
        oci[id].have = 1; oci[id].res = ocq[k].tick; oci[id].hid = n == 0;
        if (n) { oci[id].seen = 1; oci[id].vis = ocq[k].tick; }
        hw_prof_occl++; hw_prof_occl_hid += n == 0;
    }
    oc_tick++;
}
/* in hw_flush, after the room depth pass; vertices are at `base` in the vertex buffer */
static void oc_draw(int base) {
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, dsv);
    ID3D11DeviceContext_PSSetShader(ctx, NULL, NULL, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_test, 0);
    ID3D11DeviceContext_RSSetState(ctx, rs);
    for (int b = 0; b < oc_nb; b++) {
        D3D11_RECT sc = pic_rect(ocb[b].x0, ocb[b].y0, ocb[b].x1, ocb[b].y1);
        if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
        int k = -1;
        for (int i = 0; i < OC_Q && k < 0; i++) if (!ocq[i].fly) k = i;
        if (k < 0) break;
        if (!ocq[k].q) {
            D3D11_QUERY_DESC qd = { D3D11_QUERY_OCCLUSION, 0 };
            if (FAILED(ID3D11Device_CreateQuery(dev, &qd, &ocq[k].q))) { ocq[k].q = NULL; break; }
        }
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
        ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)ocq[k].q);
        ID3D11DeviceContext_Draw(ctx, (UINT)ocb[b].n, (UINT)(base + ocb[b].first));
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)ocq[k].q);
        ocq[k].id = ocb[b].id; ocq[k].tick = oc_tick; ocq[k].fly = 1;
    }
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
}

static void gt_begin(void), gt_end(void);
/* A row of native pieces (solid ones in a run) that starts on empty depth: its rooms first, then their depth once more, pushed back
   by its own change over gpu_depth_slope() native pixels, as the old room depth has it (rs_w). So what stands against a wall seen
   from a sharp angle does not sink into it (the stair banister in "Let There Be Light"), while the rooms among themselves stay
   exact. Returns the end of the row: its rooms are done up to there. RUGRATS_NATIVESLOPE=0 = off */
static int room_row(int i) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("RUGRATS_NATIVESLOPE"); on = e ? atoi(e) != 0 : 1; }
    if (!on || gpu_depth_slope() <= 0) return i;
    int e = i, nr = 0;
    for (; e < nruns && runs[e].mesh >= 0 && insts[runs[e].mesh].room; e++) {
        const int two = insts[runs[e].mesh].room - 1;
        if (two & (HWR_GLASS | HWR_ICON) || e > i && insts[runs[e].mesh].fresh) break;
        nr += !(two & HWR_OBJ);
    }
    if (!nr || nr == e - i && e == nruns) return i;
    if (rs_rb_s != S) {
        D3D11_RASTERIZER_DESC r = { 0 };
        rel((void **)&rs_rb[0]); rel((void **)&rs_rb[1]);
        r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_BACK; r.ScissorEnable = TRUE; r.DepthClipEnable = TRUE;
        r.SlopeScaledDepthBias = -gpu_depth_slope() * (float)S;
        ID3D11Device_CreateRasterizerState(dev, &r, &rs_rb[0]);
        r.CullMode = D3D11_CULL_NONE;
        ID3D11Device_CreateRasterizerState(dev, &r, &rs_rb[1]);
        rs_rb_s = S;
    }
    if (!rs_rb[0] || !rs_rb[1]) return i;
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_pre, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, bs_dual, NULL, 0xFFFFFFFF);
    for (int p = 0; p < 2; p++) {
        ID3D11DeviceContext_OMSetRenderTargets(ctx, p ? 0 : 1, p ? NULL : &rtv, zrv);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, zrv, D3D11_CLEAR_DEPTH, 0.0f, 0);
        room_bias = p;
        for (int j = i; j < e; j++) {
            if ((insts[runs[j].mesh].room - 1) & HWR_OBJ) continue;
            D3D11_RECT sr = run_rect(j);
            if (sr.right <= sr.left || sr.bottom <= sr.top) continue;
            ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr);
            draw_room(j, 0);
        }
    }
    room_bias = 0;
    insts[runs[i].mesh].fresh = 0;
    return e;
}
/* end of hw_flush (vertices, constants and textures still bound): the batch's fills and unstored faces into xtex */
static void x_draw(void) {
    static int on = -1;   /* RUGRATS_AOFACES=0 = off (old) */
    if (on < 0) { const char *e = getenv("RUGRATS_AOFACES"); on = e ? atoi(e) != 0 : 1; }
    if (!on || gpu_ao() <= 0 || !ps_xd || !bs_max || !dsrv || !osrv) return;
    if (!xtex && !x_tried) {
        x_tried = 1;
        D3D11_TEXTURE2D_DESC t = { 0 };
        t.Width = (UINT)W; t.Height = (UINT)H; t.MipLevels = 1; t.ArraySize = 1;
        t.Format = DXGI_FORMAT_R16_FLOAT;
        t.SampleDesc.Count = 1;
        t.Usage = D3D11_USAGE_DEFAULT;
        t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &xtex))) {
            ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)xtex, NULL, &xrtv);
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)xtex, NULL, &xsrv);
        }
        if (xrtv && xsrv) { const float zero[4] = { 0 }; ID3D11DeviceContext_ClearRenderTargetView(ctx, xrtv, zero); }
        else { rel((void **)&xrtv); rel((void **)&xsrv); rel((void **)&xtex); rt_logf("hwgpu: ambient occlusion: no face depth target\n"); }
    }
    if (!xrtv) return;
    /* marks (ps_xm / ps_xc): RUGRATS_AOMARK=0 = off (old: AO of what is behind showed through). world: something with
       depth was drawn since the last picture-sized fill (before that there is nothing to keep off: the sky);
       mb: box of the marks made since then, only what touches it is drawn again to take marks off */
    static int mon = -1, worlds[2];
    static float mbs[2][4] = { { 1e9f, 1e9f, -1e9f, -1e9f }, { 1e9f, 1e9f, -1e9f, -1e9f } };
    int world = worlds[pic_at];
    float *const mb = mbs[pic_at];
    if (mon < 0) { const char *e = getenv("RUGRATS_AOMARK"); mon = e ? atoi(e) != 0 : 1; }
    const int marks = mon && ps_xm && ps_xc && bs_min;
    int set = 0;
    for (int i = 0; i < nruns; i++) {
        if (NP > 1 && !run_here(i)) continue;
        const int dm = runs[i].dm, clr = dm == HW_DM_CLEAR, room = runs[i].mesh >= 0 && insts[runs[i].mesh].room;
        const float *bb = run_bb[i];
        const int mark = marks && world && runs[i].mesh < 0 && (dm == HW_DM_NONE || dm == HW_DM_HTEST);
        int over = 0;
        if (clr && bb[2] - bb[0] >= 200.0f * S && bb[3] - bb[1] >= 150.0f * S) {
            world = 0; mb[0] = mb[1] = 1e9f; mb[2] = mb[3] = -1e9f;
        } else if (!clr && dm != HW_DM_NONE && dm != HW_DM_HTEST && dm != HW_DM_HUD) {
            world = 1;
            over = marks && !room && (runs[i].mesh >= 0 ? mb[2] > mb[0] : bb[0] < mb[2] && bb[2] > mb[0] && bb[1] < mb[3] && bb[3] > mb[1]);
        }
        if (room && marks && world && ps_roomm && (insts[runs[i].mesh].room - 1) & HWR_ICON && !((insts[runs[i].mesh].room - 1) & HWR_GLASS)) {   /* a native item over everything */
            D3D11_RECT sr = run_rect(i);
            if (sr.right <= sr.left || sr.bottom <= sr.top) continue;
            if (!set) {
                set = 1;
                set_pass(0);
                ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &xrtv, NULL);
                ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
            }
            ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr);
            ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
            draw_room(i, 3);
            sr.left += PX * S; sr.right += PX * S;
            if (sr.left < mb[0]) mb[0] = (float)sr.left; if (sr.top < mb[1]) mb[1] = (float)sr.top;
            if (sr.right > mb[2]) mb[2] = (float)sr.right; if (sr.bottom > mb[3]) mb[3] = (float)sr.bottom;
            continue;
        }
        if (runs[i].sub || room || (!clr && dm != HW_DM_TEST && !mark && !over)) continue;
        D3D11_RECT sc = run_rect(i);
        if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
        if (!set) {
            set = 1;
            set_pass(0);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &xrtv, NULL);
            ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
            ID3D11DeviceContext_RSSetState(ctx, rs);
        }
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
        if (over) {
            ID3D11DeviceContext_PSSetShader(ctx, ps_xc, NULL, 0);
            ID3D11DeviceContext_OMSetBlendState(ctx, bs_min, NULL, 0xFFFFFFFF);
            draw_run(i);
            if (dm != HW_DM_TEST) continue;
        }
        if (mark) {
            if (bb[0] < mb[0]) mb[0] = bb[0]; if (bb[1] < mb[1]) mb[1] = bb[1];
            if (bb[2] > mb[2]) mb[2] = bb[2]; if (bb[3] > mb[3]) mb[3] = bb[3];
        }
        ID3D11DeviceContext_PSSetShader(ctx, mark ? ps_xm : ps_xd, NULL, 0);
        ID3D11DeviceContext_OMSetBlendState(ctx, clr || mark ? NULL : bs_max, NULL, 0xFFFFFFFF);   /* fills have depth 0 */
        draw_run(i);
    }
    worlds[pic_at] = world;
    if (set) ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
}
static void flush_pic(void);
/* the GPU's copy of video memory: GPU (legacy) reads its textures there. The native renderer has its own (texstore.h) and never makes one,
   unless it runs out of something (a table or the store full, a texture window on a native model) */
static void vram_copy(void) {
    static int tried;
    if (tried) return;
    tried = 1;
    D3D11_TEXTURE2D_DESC t = { 0 };
    t.Width = 1024; t.Height = 512; t.MipLevels = 1; t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R16_UINT;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &t, NULL, &vtex);
    if (vtex) ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)vtex, NULL, &vsrv);
    rt_logf("hwgpu: %s\n", vsrv ? "a copy of video memory for the textures" : "no memory for a copy of video memory");
    hw_mark(0, 511);
}
void hw_flush(void) {
    rd_x0 = 1 << 30; rd_x1 = -1;
    if (!S || !nverts) { oc_nb = oc_nv = 0; return; }
    gt_begin();
    mat_update();
    if (vr_need) { vram_copy(); gpu_tx_sync(); }
    if (vr_need && vtex && dirty_y0 <= dirty_y1) {
        D3D11_BOX box = { 0, (UINT)dirty_y0, 0, 1024, (UINT)dirty_y1 + 1, 1 };
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)vtex, 0, &box, vram + dirty_y0 * 1024, 2048, 0);
        hw_prof_rows += (uint64_t)(dirty_y1 - dirty_y0 + 1);
        dirty_y0 = 1; dirty_y1 = 0;
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        nverts = nruns = nsegs = ninst = ngidx = nloose = 0;
        return;
    }
    {   /* runs get consecutive vertex ranges; segments keep their add order within a run */
        static int cur[RUN_MAX];
        int off = 0;
        for (int i = 0; i < nruns; i++) { runs[i].first = off; off += runs[i].n; cur[i] = 0; }
        HwVert *dst = (HwVert *)m.pData;
        for (int s = 0; s < nsegs; s++) {
            const int r = segs[s].run;
            memcpy(dst + runs[r].first + cur[r], verts + segs[s].first, (size_t)segs[s].n * sizeof(HwVert));
            cur[r] += segs[s].n;
        }
        if (oc_nv && nverts + oc_nv <= VB_MAX) memcpy(dst + nverts, ocv, (size_t)oc_nv * sizeof(HwVert));
        else oc_nb = oc_nv = 0;
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vb, 0);
    if (ngidx && gib && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)gib, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, gidx, (size_t)ngidx * sizeof *gidx);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)gib, 0);
    }
    if (nloose && lvb && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)lvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, loose_v, (size_t)nloose * sizeof *loose_v);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)lvb, 0);
    }
    hw_prof_flushes++;
    hw_prof_verts += (uint64_t)nverts;

    if (NP == 1) flush_pic();
    else {   /* each picture the batch draws in, the one it starts with first */
        int first = -1, in[2] = { 0, 0 };
        for (int k = 0; k < NP; k++) {
            pic_use(k);
            for (int i = 0; i < nruns; i++) if (run_here(i)) { in[k] = 1 + i; break; }
        }
        if (in[0] && in[1]) first = in[1] < in[0];
        else if (in[0] || in[1]) first = in[1] != 0;
        for (int k = 0; k < NP && first >= 0; k++) {
            const int q = first ^ k;
            if (!in[q]) continue;
            pic_use(q);
            if (zr_pic != q && zrv && zr_used) { ID3D11DeviceContext_ClearDepthStencilView(ctx, zrv, D3D11_CLEAR_DEPTH, 0.0f, 0); zr_used = 0; }
            zr_pic = q;   /* the native pieces' own depth is that of one picture at a time */
            flush_pic();
        }
    }
    oc_nb = oc_nv = 0;   /* boxes without a room depth pass in this batch get no result (= not hidden) */
    {   /* RUGRATS_RUNLOG=<n>: dump the run list of the first flush with at least n runs (debug) */
        static int at = -1, k;
        if (at < 0) { const char *e = getenv("RUGRATS_RUNLOG"); at = e ? atoi(e) : 0; }
        if (at && nruns >= at && !k++)
            for (int i = 0; i < nruns; i++)
                rt_logf("run %d dm %d sub %d n %d clip %d,%d-%d,%d\n", i, runs[i].dm, runs[i].sub, runs[i].n, runs[i].x0, runs[i].y0, runs[i].x1, runs[i].y1);
    }
    hw_prof_runs += (uint64_t)nruns;
    for (int i = 0; i < nruns; i++) { hw_prof_dm[runs[i].dm & 7]++; hw_prof_dmv[runs[i].dm & 7] += (uint64_t)runs[i].n; }
    nverts = nruns = nsegs = ninst = ngidx = nloose = 0;
    gt_end();
}
/* the batch into the picture in use */
static void flush_pic(void) {
    UINT stride = sizeof(HwVert), off = 0;
    ID3D11DeviceContext_IASetInputLayout(ctx, layout);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &off);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &vsrv);
    tex_bind(ctx);
    ID3D11DeviceContext_RSSetState(ctx, rs);
    D3D11_VIEWPORT vp = { (float)(-PX * S), 0, 1024.0f * (float)S, 512.0f * (float)S, 0, 1 };   /* all of video memory, whatever part the target is */
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
    if (rs_w_s != S) {   /* room depth writes: slope bias per hi-res pixel = slope * S native pixels */
        rel((void **)&rs_w);
        D3D11_RASTERIZER_DESC r = { 0 };
        r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_NONE; r.ScissorEnable = TRUE; r.DepthClipEnable = FALSE;
        r.SlopeScaledDepthBias = -gpu_depth_slope() * (float)S;
        if (SUCCEEDED(ID3D11Device_CreateRasterizerState(dev, &r, &rs_w))) rs_w_s = S;
    }
    /* room test: first a depth-only pass of this batch's room pieces and fills in order (room: nearest wins, fills:
       0), then the normal pass tests room pieces like objects (hidden only when more than the gap behind). Same
       rule as the CPU renderer, except a room piece can also be hidden by a nearer one drawn later in the batch
       (which paints over it anyway). Plain depth testing only. */
    const int rtest = gpu_room_test() && dsv && rs_w;
    /* early-Z depth check (see ps_pw in hw_src): only with the room test pass, which then writes the gap-shifted depth */
    const int ez = rtest && early_z() && ps_pw && ps_toe && ps_owe && ps_oce && ps_ome;
    if (rtest) {
        int any = 0;
        /* a fill alone counts too (2026-12-02): with the room test, fills clear depth only in this pass, so a frame of
           objects only (mini golf's last-hole ice cream mountain cutscene) kept the golf course's depth from the last
           gameplay frame and that stale "room" hid the mountain where the old ground was nearer (background green
           showed through until the camera pulled back). RUGRATS_FILLCLEAR=0 = old. */
        static int fc = -1;
        if (fc < 0) { const char *e = getenv("RUGRATS_FILLCLEAR"); fc = e ? atoi(e) != 0 : 1; }
        for (int i = 0; i < nruns && !any; i++)
            any = (NP == 1 || run_here(i)) && (runs[i].dm == HW_DM_WRITE || runs[i].dm == HW_DM_WNT || (fc && runs[i].dm == HW_DM_CLEAR));
        if (any) {
            set_pass(0);
            ID3D11DeviceContext_OMSetBlendState(ctx, bs_none, NULL, 0xFFFFFFFF);
            int pm = -1;
            for (int i = 0; i < nruns; i++) {
                int m = runs[i].dm == HW_DM_WNT ? HW_DM_WRITE : runs[i].dm;
                if (m != HW_DM_WRITE && m != HW_DM_CLEAR) continue;
                D3D11_RECT sc = run_rect(i);
                if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
                if (m != pm) {
                    pm = m;
                    ID3D11DeviceContext_OMSetDepthStencilState(ctx, m == HW_DM_WRITE ? ds_pre : ds_write, 0);
                    ID3D11DeviceContext_RSSetState(ctx, m == HW_DM_WRITE && !ez ? rs_w : rs);
                    if (ez) ID3D11DeviceContext_PSSetShader(ctx, m == HW_DM_WRITE ? ps_pw : ps, NULL, 0);
                }
                ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
                if (runs[i].mesh >= 0 && insts[runs[i].mesh].room) { draw_room(i, 1); pm = -1; continue; }
                ID3D11DeviceContext_Draw(ctx, (UINT)runs[i].n, (UINT)runs[i].first);
            }
            ID3D11DeviceContext_RSSetState(ctx, rs);
            ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
            if (ez && oc_nb) oc_draw(nverts);
        }
    }
    /* dmode -1: the first run always sets its states. HW_DM_NONE here left a batch that starts with a no-depth run
       drawing with the room pass's states (with early-Z its depth-only pixel shader: no colour). Studio Tour lost
       its sky at fps 60 / 120 with the 30 fps step: the present's flush split each frame after its clear, so the
       next batch began with the sky (2026-12-24). RUGRATS_RUNSTATEFIX=0 = old. */
    static int rsf = -1;
    if (rsf < 0) { const char *e = getenv("RUGRATS_RUNSTATEFIX"); rsf = e ? atoi(e) != 0 : 1; }
    int pass = -1, dmode = rsf ? -1 : HW_DM_NONE;
    /* object sort fix (oz, see ps_to): objects test it, TW stores into it, room pieces and fills clear it */
    const int ozon = ortv && osrv && ps_to && ps_ow && ps_oc && ps_och && bs_max;
    const int ro = ozon && ps_rt && ps_rh && ps_r && ps_om && ps_omh && bs_min && gpu_room_obj();   /* room over object */
    int oz0 = -1;
    if (ozon) ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &osrv);
    int body[32], lowr[32], nbody = 0, nlow = 0;   /* native posed parents (HWR_BODY, HWR_LOW) */
    int rowe = 0;                                  /* room_row: rooms before this run are drawn */
    for (int i = 0; i < nruns; i++) {
        const int mesh = runs[i].mesh >= 0;
        if (NP > 1 && !run_here(i)) continue;
        if (runs[i].dm == HW_DM_CLEAR && zr_used && zrv) {   /* a new frame's fill */
            ID3D11DeviceContext_ClearDepthStencilView(ctx, zrv, D3D11_CLEAR_DEPTH, 0.0f, 0);
            zr_used = 0;
        }
        if (mesh && insts[runs[i].mesh].room) {
            D3D11_RECT sr = run_rect(i);
            if (sr.right <= sr.left || sr.bottom <= sr.top || !zrv) continue;
            if (pass != 0) { set_pass(0); pass = 0; }
            if (i >= rowe && (!zr_used || insts[runs[i].mesh].fresh)) rowe = room_row(i);
            ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, zrv);
            const int gl = (insts[runs[i].mesh].room - 1) & HWR_GLASS;
            ID3D11DeviceContext_OMSetDepthStencilState(ctx, (insts[runs[i].mesh].room - 1) & HWR_FLAT ? ds_off : gl && !((insts[runs[i].mesh].room - 1) & HWR_SOLID) ? ds_test : ds_pre, 0);
            ID3D11DeviceContext_OMSetBlendState(ctx, bs_dual, NULL, 0xFFFFFFFF);
            const int ls = (insts[runs[i].mesh].room - 1) & HWR_LOOSE;
            static int item;   /* HWR_ICON: the one whose depth is in zrv */
            const int icon = (insts[runs[i].mesh].room - 1) & HWR_ICON, own = icon ? (insts[runs[i].mesh].room - 1) >> 16 & 255 : 0;
            if (insts[runs[i].mesh].fresh || icon && (!own || own != item)) ID3D11DeviceContext_ClearDepthStencilView(ctx, zrv, D3D11_CLEAR_DEPTH, 0.0f, 0);
            item = own;
            const int low = !gl && (insts[runs[i].mesh].room - 1) & HWR_LOW;
            if (!gl && (insts[runs[i].mesh].room - 1) & HWR_BODY && nbody < 32) body[nbody++] = i;
            if (i < rowe && !((insts[runs[i].mesh].room - 1) & HWR_OBJ)) ;   /* room_row drew it */
            else if (low && nlow < 32) lowr[nlow++] = i;   /* legs: after everything else of the row */
            else if (!gl || (ls ? !insts[runs[i].mesh].gsub : insts[runs[i].mesh].gn)) draw_room(i, 0);
            if ((nbody || nlow) && (i + 1 >= nruns || !run_next(i) || runs[i + 1].mesh < 0 || !insts[runs[i + 1].mesh].room || (insts[runs[i + 1].mesh].room - 1) & HWR_GLASS)) {
                if (nlow && nbody) {   /* the body again, depth only and nearer: it hides the legs' tops */
                    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, zrv);
                    room_pull = 100 - 24;   /* it has the character gap, the legs do not */
                    for (int j = 0; j < nbody; j++) draw_room(body[j], 0);
                    room_pull = 0;
                    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, zrv);
                }
                for (int j = 0; j < nlow; j++) draw_room(lowr[j], 0);
                nbody = nlow = 0;
            }
            if (gl && insts[runs[i].mesh].gsub) {   /* as runs with sub: opaque texels, then back - front */
                set_pass(1);
                ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
                draw_room(i, -1);
                set_pass(2);
                ID3D11DeviceContext_OMSetBlendState(ctx, bs_sub, NULL, 0xFFFFFFFF);
                draw_room(i, -1);
                pass = 2;
            }
            if ((insts[runs[i].mesh].room - 1) & HWR_FLAT) zr_used = zr_used && !insts[runs[i].mesh].fresh;   /* the sky: no depth */
            else zr_used = 1;
            dmode = -1;
            /* near objects also store object depth, together after the last native piece of the row (fewer target switches) */
            if (ozon && !gl && (insts[runs[i].mesh].room - 1) & HWR_NEAR) { if (oz0 < 0) oz0 = i; }
            if (oz0 >= 0 && (i + 1 >= nruns || !run_next(i) || runs[i + 1].mesh < 0 || !insts[runs[i + 1].mesh].room)) {
                if (pass != 0) { set_pass(0); pass = 0; }   /* a darkening shadow or glass before this */
                ID3D11ShaderResourceView *none = NULL;
                ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &none);
                ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &ortv, dsv);
                ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_test, 0);
                ID3D11DeviceContext_OMSetBlendState(ctx, bs_max, NULL, 0xFFFFFFFF);
                for (int j = oz0; j <= i; j++) if (((insts[runs[j].mesh].room - 1) & (HWR_NEAR | HWR_GLASS)) == HWR_NEAR) {
                    D3D11_RECT so = run_rect(j);
                    ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &so);
                    draw_room(j, 2);
                }
                oz0 = -1;
                ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
                ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &osrv);
            }
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
            continue;
        }
        if (runs[i].dm != dmode || mesh) {
            dmode = runs[i].dm;
            int tst = dmode == HW_DM_TEST || dmode == HW_DM_TW || (rtest && dmode == HW_DM_WRITE);   /* gap test, no depth write */
            int wr = !rtest && (dmode == HW_DM_WRITE || dmode == HW_DM_WNT || dmode == HW_DM_CLEAR);  /* (room test: done in the pass above) */
            /* HUD protection: overlays write 1.0; HTEST (and unsure room pieces after the room pass) skip HUD pixels */
            int hud = dmode == HW_DM_HUD, htst = ps_h && (dmode == HW_DM_HTEST || (rtest && dmode == HW_DM_WNT));
            ID3D11DeviceContext_OMSetDepthStencilState(ctx, mesh && ez ? ds_pre : tst || htst ? ds_test : wr || hud ? ds_write : ds_off, 0);
            const int obj = dmode == HW_DM_TEST || dmode == HW_DM_TW;
            const int room = ro && (dmode == HW_DM_WRITE || (dmode == HW_DM_WNT && gpu_room_obj_wnt()));   /* skips nearer object pixels */
            if (ez)   /* testers without SV_Depth: ps_test -> ps, ps_rt -> ps_r, ps_to -> ps_toe */
                ID3D11DeviceContext_PSSetShader(ctx, htst ? (room ? ps_rh : ps_h) : obj && ozon ? ps_toe : room ? ps_r : ps, NULL, 0);
            else
                ID3D11DeviceContext_PSSetShader(ctx, htst ? (room ? ps_rh : ps_h) : obj && ozon ? ps_to :
                                                     tst && ps_t ? (room ? ps_rt : ps_t) : room ? ps_r : ps, NULL, 0);
            ID3D11DeviceContext_RSSetState(ctx, wr && dmode != HW_DM_CLEAR ? rs_w : rs);
        }
        D3D11_RECT sc = run_rect(i);
        if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sc);
        if (!runs[i].sub) {
            if (pass != 0) { set_pass(0); pass = 0; }
            ID3D11DeviceContext_OMSetBlendState(ctx, bs_dual, NULL, 0xFFFFFFFF);
            draw_run(i);
            if (mesh) dmode = -1;   /* the next run sets its own states again */
        } else {
            set_pass(1); /* opaque texels */
            ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
            ID3D11DeviceContext_Draw(ctx, (UINT)runs[i].n, (UINT)runs[i].first);
            set_pass(2); /* semi texels: back - front */
            ID3D11DeviceContext_OMSetBlendState(ctx, bs_sub, NULL, 0xFFFFFFFF);
            ID3D11DeviceContext_Draw(ctx, (UINT)runs[i].n, (UINT)runs[i].first);
            pass = 2;
        }
        /* oz draw after the colour draw, with the same depth test: TW stores (MAX), room / fills clear (where painted;
           the oz check of ps_to is not repeated: a hidden TW pixel stores less than the oz that hid it) */
        const int m = runs[i].dm;
        if (ozon && !runs[i].sub && (m == HW_DM_TW || m == HW_DM_WRITE || m == HW_DM_WNT || m == HW_DM_CLEAR)) {
            const int rm = ro && (m == HW_DM_WRITE || (m == HW_DM_WNT && gpu_room_obj_wnt()));   /* room mark (MAX) instead of a clear */
            ID3D11PixelShader *zp = m == HW_DM_TW ? (ez ? ps_owe : ps_ow) : (m == HW_DM_WNT && rtest && ps_h) ? (rm ? ps_omh : ps_och) :
                                    rm ? (ez ? ps_ome : ps_om) : ez ? ps_oce : ps_oc;
            const int zt = m == HW_DM_TW || (rtest && (m == HW_DM_WRITE || (m == HW_DM_WNT && ps_h)));
            ID3D11ShaderResourceView *none = NULL;
            ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &none);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &ortv, dsv);
            ID3D11DeviceContext_OMSetDepthStencilState(ctx, zt ? ds_test : ds_off, 0);
            ID3D11DeviceContext_PSSetShader(ctx, zp, NULL, 0);
            ID3D11DeviceContext_OMSetBlendState(ctx, m == HW_DM_TW || rm ? bs_max : NULL, NULL, 0xFFFFFFFF);
            draw_run(i);
            if (rm && bs_min && gpu_room_obj_span()) {   /* second mark (MIN): object values nearer than the whole polygon */
                set_pass(3); pass = -1;
                ID3D11DeviceContext_OMSetBlendState(ctx, bs_min, NULL, 0xFFFFFFFF);
                ID3D11DeviceContext_Draw(ctx, (UINT)runs[i].n, (UINT)runs[i].first);
            }
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &osrv);
            dmode = -1;   /* states are set again for the next run */
        }
    }
    if (ozon) { ID3D11ShaderResourceView *none = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, 1, 1, &none); }
    x_draw();
}

static void copy_piece(int sx, int sy, int dx, int dy, int w, int h) {
    if (sx + w > 1024) { int a = 1024 - sx; copy_piece(sx, sy, dx, dy, a, h); copy_piece(0, sy, (dx + a) & 1023, dy, w - a, h); return; }
    if (dx + w > 1024) { int a = 1024 - dx; copy_piece(sx, sy, dx, dy, a, h); copy_piece((sx + a) & 1023, sy, 0, dy, w - a, h); return; }
    if (sy + h > 512) { int a = 512 - sy; copy_piece(sx, sy, dx, dy, w, a); copy_piece(sx, 0, dx, (dy + a) & 511, w, h - a); return; }
    if (dy + h > 512) { int a = 512 - dy; copy_piece(sx, sy, dx, dy, w, a); copy_piece(sx, (sy + a) & 511, dx, 0, w, h - a); return; }
    if (sx % PW + w > PW) { int a = PW - sx % PW; copy_piece(sx, sy, dx, dy, a, h); copy_piece(sx + a, sy, dx + a, dy, w - a, h); return; }
    if (dx % PW + w > PW) { int a = PW - dx % PW; copy_piece(sx, sy, dx, dy, a, h); copy_piece(sx + a, sy, dx + a, dy, w - a, h); return; }
    const int from = sx / PW, to = dx / PW;
    sx %= PW; dx %= PW;
    int pw = w * S, ph = h * S;
    if (NS > 1) {   /* multi-sample: rt -> MS scratch -> rt, sample by sample (ps_cpy) */
        if (!scr_ms || scr_w < pw || scr_h < ph) {
            rel((void **)&scr_rtv); rel((void **)&scr_srv); rel((void **)&scr_ms);
            int nw = pw > scr_w ? pw : scr_w, nh = ph > scr_h ? ph : scr_h;
            scr_w = scr_h = 0;
            D3D11_TEXTURE2D_DESC t = { 0 };
            t.Width = nw; t.Height = nh; t.MipLevels = 1; t.ArraySize = 1;
            t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            t.SampleDesc.Count = (UINT)NS;
            t.Usage = D3D11_USAGE_DEFAULT;
            t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &scr_ms))) return;
            ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)scr_ms, NULL, &scr_rtv);
            ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)scr_ms, NULL, &scr_srv);
            if (!scr_rtv || !scr_srv) return;
            scr_w = nw; scr_h = nh;
        }
        pic_use(from);
        ms_draw(ps_cpy, rsrv, scr_rtv, 0, 0, pw, ph, sx * S, sy * S);
        pic_use(to);
        ms_draw(ps_cpy, scr_srv, rtv, dx * S, dy * S, pw, ph, -dx * S, -dy * S);
        return;
    }
    if (!scratch || scratch_w < pw || scratch_h < ph) {
        rel((void **)&scratch);
        int nw = pw > scratch_w ? pw : scratch_w, nh = ph > scratch_h ? ph : scratch_h;
        D3D11_TEXTURE2D_DESC t = { 0 };
        t.Width = nw; t.Height = nh; t.MipLevels = 1; t.ArraySize = 1;
        t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        t.SampleDesc.Count = 1;
        t.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &scratch))) { scratch_w = scratch_h = 0; return; }
        scratch_w = nw; scratch_h = nh;
    }
    D3D11_BOX src = { (UINT)(sx * S), (UINT)(sy * S), 0, (UINT)(sx * S + pw), (UINT)(sy * S + ph), 1 };
    pic_use(from);
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)scratch, 0, 0, 0, 0, (ID3D11Resource *)rt, 0, &src);
    pic_use(to);
    D3D11_BOX back = { 0, 0, 0, (UINT)pw, (UINT)ph, 1 };
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)rt, 0, (UINT)(dx * S), (UINT)(dy * S), 0,
                                              (ID3D11Resource *)scratch, 0, &back);
}

/* VRAM -> VRAM copy of the detailed pixels (mask bits are not checked here) */
void hw_copy(int sx, int sy, int dx, int dy, int w, int h) {
    if (!S) return;
    if (sx + w > 1024 || sy + h > 512 || dx + w > 1024 || dy + h > 512) later_now(0, 0, 1023, 511);
    later_now(sx, sy, sx + w - 1, sy + h - 1); later_now(dx, dy, dx + w - 1, dy + h - 1);
    hw_flush();
    if (sy + h > TH || dy + h > TH) hw_blit_later(dx, dy, w, h);   /* part of it is not here: from VRAM, where gpu.c copies it now */
    else copy_piece(sx, sy, dx, dy, w, h);
    hw_mark(dy, dy + h - 1);
    hw_touch(dx, dy, dx + w - 1, dy + h - 1);
}

/* contact shadows (ao_src): draws the shown region (hi-res pixels) of the resolved picture with them into ao_out.
   0 = off, no depth or not available: show the picture as it is */
static ID3D11PixelShader *ps_aod[2], *ps_ao, *ps_aob, *ps_aoc;   /* [MSAA] */
static ID3D11VertexShader *vs_ao;
static ID3D11Buffer *ao_cb;
static ID3D11Texture2D *ao_tex, *ao_btex, *ao_ztex, *ao_out;
static ID3D11RenderTargetView *ao_rtv, *ao_brtv, *ao_zrtv, *ao_ortv;
static ID3D11ShaderResourceView *ao_srv, *ao_bsrv, *ao_zsrv, *ao_osrv;
static int ao_w, ao_h, ao_d;
static void ao_free(void) {
    rel((void **)&ao_rtv); rel((void **)&ao_srv); rel((void **)&ao_tex);
    rel((void **)&ao_brtv); rel((void **)&ao_bsrv); rel((void **)&ao_btex);
    rel((void **)&ao_zrtv); rel((void **)&ao_zsrv); rel((void **)&ao_ztex);
    rel((void **)&ao_ortv); rel((void **)&ao_osrv); rel((void **)&ao_out);
    ao_w = ao_h = 0;
}
static int ao_shader(int ms) {
    static int tried[2];
    if (!tried[ms]) {
        tried[ms] = 1;
        static const D3D_SHADER_MACRO def[] = { { "MS", "1" }, { NULL, NULL } };
        static const char *const name[4] = { "ps_aod", "ps_ao", "ps_aob", "ps_aoc" };
        ID3D11PixelShader **out[4] = { &ps_aod[ms], &ps_ao, &ps_aob, &ps_aoc };
        pD3DCompile comp = (pD3DCompile)d3d_compiler();
        for (int i = 0; i < 4 && comp; i++) {
            ID3DBlob *b = NULL;
            if (*out[i]) continue;   /* only ps_aod has two builds */
            if (!compile_src(comp, ao_src, sizeof ao_src - 1, ms ? def : NULL, name[i], "ps_4_1", &b)) continue;
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, out[i]);
            ID3D10Blob_Release(b);
        }
        ID3DBlob *b = NULL;
        if (!vs_ao && comp && compile_src(comp, ao_src, sizeof ao_src - 1, NULL, "vs_ao", "vs_4_1", &b)) {
            ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_ao);
            ID3D10Blob_Release(b);
        }
        D3D11_BUFFER_DESC d = { 80, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
        if (!ao_cb) ID3D11Device_CreateBuffer(dev, &d, NULL, &ao_cb);
        if (!ps_aod[ms] || !ps_ao || !ps_aob || !ps_aoc || !vs_ao || !ao_cb) rt_logf("hwgpu: ambient occlusion not available\n");
    }
    return ps_aod[ms] && ps_ao && ps_aob && ps_aoc && vs_ao && ao_cb;
}
static int ao_target(int w, int h, DXGI_FORMAT f, ID3D11Texture2D **t, ID3D11RenderTargetView **rv, ID3D11ShaderResourceView **sv) {
    D3D11_TEXTURE2D_DESC d = { 0 };
    d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = f;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, t))) return 0;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)*t, NULL, rv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)*t, NULL, sv);
    return *rv && *sv;
}
static int ao_view(int x, int y, int w, int h) {
    const int ms = NS > 1;
    const float dark = gpu_ao();
    if (dark <= 0 || !dsrv || !osrv || w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > W || y + h > H || !ao_shader(ms)) return 0;
    const int d = S >= 4 ? (S + 1) / 3 : 1;
    if (ao_w != w || ao_h != h || ao_d != d) {
        ao_free();
        if (!ao_target((w + d - 1) / d, (h + d - 1) / d, DXGI_FORMAT_R16G16_FLOAT, &ao_tex, &ao_rtv, &ao_srv) ||
            !ao_target((w + d - 1) / d, (h + d - 1) / d, DXGI_FORMAT_R16G16_FLOAT, &ao_btex, &ao_brtv, &ao_bsrv) ||
            !ao_target(w, h, DXGI_FORMAT_R32_FLOAT, &ao_ztex, &ao_zrtv, &ao_zsrv) ||
            !ao_target(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, &ao_out, &ao_ortv, &ao_osrv)) { ao_free(); return 0; }
        ao_w = w; ao_h = h; ao_d = d;
    }
    static float radius = -1;   /* camera units (a room block is 1024); RUGRATS_AORADIUS */
    if (radius < 0) { const char *e = getenv("RUGRATS_AORADIUS"); radius = e ? (float)atof(e) : 160.0f; }
    double ox, oy, fh, ws;
    gte_proj_params(&ox, &oy, &fh, &ws);
    const float py = radius * (float)fh * (float)S / 4096.0f;
    static float stol = -1;     /* RUGRATS_AOSLOPE: depth steps up to this many native pixels of the face's own slope are ignored */
    if (stol < 0) { const char *e = getenv("RUGRATS_AOSLOPE"); stol = e ? (float)atof(e) : 0.25f; }
    static float far_z = -1;    /* RUGRATS_AOFAR: no shadows beyond this (a few pixels wide there, and mostly depth error) */
    if (far_z < 0) { const char *e = getenv("RUGRATS_AOFAR"); far_z = e ? (float)atof(e) : 10000.0f; }
    const struct { float a[4], b[4], e[4]; int32_t r[4], q[4]; } c = {
        { gpu_room_test() && early_z() && ps_pw ? gpu_depth_k() : 0, gpu_objsort_k(), py * (float)ws, py },
        { radius, dark, 0.12f * (float)h, getenv("RUGRATS_AOSHOW") ? 1.0f : 0 },
        { 0, stol * (float)S, far_z, 0 }, { x, y, d, 0 }, { w - 1, h - 1, 0, 0 } };
    ID3D11ShaderResourceView *none[6] = { NULL }, *in[6] = { ms ? rsrv1 : rsrv, dsrv, osrv, NULL, xsrv, NULL };
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 6, none);
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)ao_cb, 0, NULL, &c, 0, 0);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds_off, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs_ao, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &ao_cb);
    ID3D11RenderTargetView *const to[4] = { ao_zrtv, ao_rtv, ao_brtv, ao_ortv };
    ID3D11PixelShader *const sha[4] = { ps_aod[ms], ps_ao, ps_aob, ps_aoc };
    for (int i = 0; i < 4; i++) {
        const int full = i == 0 || i == 3;
        D3D11_VIEWPORT vp = { 0, 0, (float)(full ? w : (w + d - 1) / d), (float)(full ? h : (h + d - 1) / d), 0, 1 };
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &to[i], NULL);
        in[3] = i == 2 ? ao_srv : i == 3 ? ao_bsrv : NULL;
        in[5] = i ? ao_zsrv : NULL;
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 6, in);
        ID3D11DeviceContext_PSSetShader(ctx, sha[i], NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 6, none);
    }
    return 1;
}

/* the whole hi-res picture, with the shown part as on the screen, for the CPU to read (unmap staging after) */
static int stage(void) {   /* all of what the targets cover, side by side */
    if (staging) return 1;
    D3D11_TEXTURE2D_DESC t = { 0 };
    t.Width = (UINT)(1024 * S); t.Height = (UINT)H; t.MipLevels = 1; t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_STAGING;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &staging));
}
/* native columns x0..x1, lines y0..y1 of the pictures into it */
static void stage_copy(int x0, int y0, int x1, int y1) {
    for (int k = x0 / PW; k <= x1 / PW; k++) {
        pic_use(k);
        const int a = x0 > PX ? x0 - PX : 0, b = x1 < PX + PW ? x1 - PX : PW - 1;
        const D3D11_BOX box = { (UINT)(a * S), (UINT)(y0 * S), 0, (UINT)((b + 1) * S), (UINT)((y1 + 1) * S), 1 };
        resolve(a * S, y0 * S, (b - a + 1) * S, (y1 - y0 + 1) * S);
        ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)staging, 0, (UINT)((PX + a) * S), (UINT)(y0 * S), 0,
                                                  (ID3D11Resource *)(NS > 1 ? rt1 : rt), 0, &box);
    }
}
static int map_picture(D3D11_MAPPED_SUBRESOURCE *m) {
    if (!S) return 0;
    later_now(0, 0, 1023, 511);
    hw_flush();
    if (!stage()) return 0;
    stage_copy(0, 0, 1023, TH - 1);
    int vx, vy, vw, vh, is24, off;   /* the shown part as on the screen (menu background, test shots) */
    gpu_display(&vx, &vy, &vw, &vh, &is24, &off);
    pic_use(vx >= 0 && vx < 1024 ? vx / PW : 0);
    if (ao_view((vx - PX) * S, vy * S, vw * S, vh * S))
        ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)staging, 0, (UINT)(vx * S), (UINT)(vy * S), 0,
                                                  (ID3D11Resource *)ao_out, 0, NULL);
    return SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, m));
}
int hw_read_rgb32(int x, int y, int w, int h, uint32_t *out) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (x < 0 || y < 0 || x + w > 1024 * S || y + h > H || !map_picture(&m)) return 0;
    for (int yy = 0; yy < h; yy++) {
        const uint8_t *s = (const uint8_t *)m.pData + (size_t)(y + yy) * m.RowPitch + (size_t)x * 4;
        for (int xx = 0; xx < w; xx++, s += 4)   /* 8-bit value / 248 in the target (ps_main) */
            *out++ = (s[0] * 248u + 127) / 255 << 16 | (s[1] * 248u + 127) / 255 << 8 | (s[2] * 248u + 127) / 255;
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)staging, 0);
    return 1;
}
const uint16_t *hw_readback(void) {
    if (!S) return NULL;
    const int W = 1024 * S;   /* both pictures */
    if (!rb_buf) rb_buf = malloc((size_t)W * 512 * (size_t)S * 2);   /* callers count on the whole height */
    D3D11_MAPPED_SUBRESOURCE m;
    if (!rb_buf || !map_picture(&m)) return NULL;
    for (int y = 0; y < H; y++) {
        const uint8_t *s = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
        uint16_t *d = rb_buf + (size_t)y * W;
        for (int x = 0; x < W; x++, s += 4) {
            unsigned r = (s[0] * 31u + 127) / 255, g = (s[1] * 31u + 127) / 255, b = (s[2] * 31u + 127) / 255;
            d[x] = (uint16_t)(r | g << 5 | b << 10 | (s[3] >= 128 ? 0x8000 : 0));
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)staging, 0);
    for (int y = H; y < 512 * S; y++) for (int x = 0; x < W; x++) rb_buf[(size_t)y * W + x] = vram[(size_t)(y / S) * 1024 + x / S];
    return rb_buf;
}

/* native rect x0..x1, y0..y1 of the hi-res target as native 15-bit pixels (the top-left hi-res pixel of each
   S x S block = the native pixel's centre rule), into out (row pitch 1024, indexed like native VRAM). Draws all
   batched work first and waits for the GPU (used rarely: save states, scale changes, first read of a GPU-only area). */
int hw_read_native(int x0, int y0, int x1, int y1, uint16_t *out) {
    if (!S || x0 > x1 || y0 > y1) return 0;
    if (y1 >= TH) {   /* never only here: as it is */
        gpu_tx_sync();
        for (int y = y0 > TH ? y0 : TH; y <= y1; y++) for (int x = x0; x <= x1; x++) out[y * 1024 + x] = vram[y * 1024 + x];
        if (y0 >= TH) return 1;
        y1 = TH - 1;
    }
    later_now(x0, y0, x1, y1);
    hw_flush();
    if (!stage()) return 0;
    stage_copy(x0, y0, x1, y1);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m))) return 0;
    for (int y = y0; y <= y1; y++) {
        const uint8_t *row = (const uint8_t *)m.pData + (size_t)(y * S) * m.RowPitch;
        for (int x = x0; x <= x1; x++) {
            const uint8_t *s = row + (size_t)(x * S) * 4;
            unsigned r = (s[0] * 31u + 127) / 255, g = (s[1] * 31u + 127) / 255, b = (s[2] * 31u + 127) / 255;
            out[y * 1024 + x] = (uint16_t)(r | g << 5 | b << 10 | (s[3] >= 128 ? 0x8000 : 0));
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)staging, 0);
    return 1;
}

/* GPU frame time for the frame-rate limiter (host_win32.c auto_rate, 2026-11-16): a pair of timestamp queries around
   every batch (hw_flush) and the MSAA resolve of a frame, summed; read back a few frames later without waiting (a
   frame whose slot is still in flight is not measured). Gaps between batches (the GPU idle while the CPU runs the
   game) and the wait for the display are not counted. hw_gpu_ms() = moving average in ms, 0 until known. */
#define GT_N 4
#define GT_P 16
static struct { ID3D11Query *dj, *t[2 * GT_P]; int np, state; } gt[GT_N];   /* state 0 free, 1 open, 2 in flight */
static int gt_i, gt_ok = -1, gt_pair;   /* gt_pair: a pair is open */
static double gt_avg;
double hw_gpu_ms(void) { return S ? gt_avg : 0; }
static void gt_init(void) {
    gt_ok = 1;
    for (int k = 0; k < GT_N && gt_ok; k++) {
        D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
        if (FAILED(ID3D11Device_CreateQuery(dev, &qd, &gt[k].dj))) gt_ok = 0;
        qd.Query = D3D11_QUERY_TIMESTAMP;
        for (int j = 0; j < 2 * GT_P && gt_ok; j++) if (FAILED(ID3D11Device_CreateQuery(dev, &qd, &gt[k].t[j]))) gt_ok = 0;
    }
    if (!gt_ok) rt_logf("hwgpu: no timestamp queries (frame-rate limiter uses CPU time only)\n");
}
static void gt_read(void) {
    for (int k = 0; k < GT_N; k++) {
        if (gt[k].state != 2) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)gt[k].dj, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        UINT64 sum = 0;
        int ok = 1;
        for (int j = 0; j < gt[k].np && ok; j++) {
            UINT64 a, b;
            if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)gt[k].t[2 * j], &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
                ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)gt[k].t[2 * j + 1], &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) ok = 0;
            else if (b > a) sum += b - a;
        }
        if (!ok) continue;
        gt[k].state = 0;
        if (dj.Disjoint || !dj.Frequency) continue;
        const double ms = (double)sum * 1000.0 / (double)dj.Frequency;
        gt_avg = gt_avg > 0 ? gt_avg * 0.9 + ms * 0.1 : ms;
    }
}
static void gt_begin(void) {
    if (gt_ok < 0) gt_init();
    if (!gt_ok || gt_pair) return;
    if (gt[gt_i].state == 0) { gt[gt_i].state = 1; gt[gt_i].np = 0; ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)gt[gt_i].dj); }
    if (gt[gt_i].state != 1 || gt[gt_i].np >= GT_P) return;
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)gt[gt_i].t[2 * gt[gt_i].np]);
    gt_pair = 1;
}
static void gt_end(void) {
    if (!gt_pair) return;
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)gt[gt_i].t[2 * gt[gt_i].np + 1]);
    gt[gt_i].np++;
    gt_pair = 0;
}
static void gt_frame_start(void) { if (gt_ok > 0) gt_read(); }
static void gt_frame_end(void) {
    if (gt_ok <= 0) return;
    gt_end();
    if (gt[gt_i].state == 1) {
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)gt[gt_i].dj);
        gt[gt_i].state = 2;
        gt_i = (gt_i + 1) % GT_N;
    }
}

void hw_present(int sx, int sy, int w, int h, int dx, int dy, int dw, int dh, int smooth, int sync, int tear) {
    if (!S) return;
    if (sy + h > TH && !tall_need) { tall_need = 1; rt_logf("hwgpu: shown below line %d (%d..%d): the whole target\n", TH, sy, sy + h - 1); }
    if (NP > 1 && !tall_need && (sx < 0 || sx % PW + w > PW)) { tall_need = 1; rt_logf("hwgpu: shown across both pictures (%d..%d): the whole target\n", sx, sx + w - 1); }
    th_check();
    if (!S) return;
    gt_frame_start();
    oc_read();
    if (sx + w > 1024 || sy + h > 512) later_now(0, 0, 1023, 511);
    later_now(sx - 2, sy - 2, sx + w + 2, sy + h + 2);
    hw_flush();
    pic_use(NP > 1 && sx >= 0 ? sx / PW % NP : 0);
    sx -= PX;
    if (NS > 1) {   /* resolve only the shown region (wraps at the VRAM edge: clamp, like the view) */
        int rx = sx * S - 2, ry = sy * S - 2, rw = w * S + 4, rh = h * S + 4;   /* + 2 px: filters read the border */
        if (rx < 0) { rw += rx; rx = 0; }
        if (ry < 0) { rh += ry; ry = 0; }
        if (rx + rw > W) rw = W - rx;
        if (ry + rh > H) rh = H - ry;
        gt_begin();
        resolve(rx, ry, rw, rh);
        gt_end();
    }
    gt_begin();
    const int ao = ao_view(sx * S, sy * S, w * S, h * S);
    gt_end();
    gt_frame_end();   /* before the present: a flip waiting for the display must not count as GPU work */
    if (ao) d3d_present_view(ao_osrv, w * S, h * S, 0, 0, w * S, h * S, dx, dy, dw, dh, smooth, sync, tear);
    else d3d_present_view(NS > 1 ? rsrv1 : rsrv, W, H, sx * S, sy * S, w * S, h * S, dx, dy, dw, dh, smooth, sync, tear);
    /* RUGRATS_GPUSYNC=1 (debug): wait until the GPU has finished the frame, so RUGRATS_PROF frame times include
       the GPU's drawing (with RUGRATS_NOPRESENT the work is otherwise only queued) */
    static int gsync = -1;
    static ID3D11Query *q;
    if (gsync < 0) {
        gsync = getenv("RUGRATS_GPUSYNC") != NULL;
        D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
        if (gsync) ID3D11Device_CreateQuery(dev, &qd, &q);
    }
    if (gsync && q) {
        static uint64_t n, spins;
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q);
        BOOL done = FALSE;
        while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q, &done, sizeof done, 0) == S_FALSE) { YieldProcessor(); spins++; }
        if (++n % 1000 == 0) {
            rt_logf("hwgpu: %llu presents, %.1f flushes and %.0f vertices per present, %.0f wait spins\n", (unsigned long long)n,
                    hw_prof_flushes / 1000.0, hw_prof_verts / 1000.0, spins / 1000.0);
            rt_logf("hwgpu: %.0f triangle tests per present\n", hw_prof_tests / 1000.0);
            hw_prof_tests = 0;
            rt_logf("hwgpu: runs per present %.0f (none %.0f write %.0f test %.0f clear %.0f wnt %.0f hud %.0f htest %.0f tw %.0f)\n",
                    hw_prof_runs / 1000.0, hw_prof_dm[0] / 1000.0, hw_prof_dm[1] / 1000.0, hw_prof_dm[2] / 1000.0, hw_prof_dm[3] / 1000.0,
                    hw_prof_dm[4] / 1000.0, hw_prof_dm[5] / 1000.0, hw_prof_dm[6] / 1000.0, hw_prof_dm[7] / 1000.0);
            rt_logf("hwgpu: occlusion boxes per present %.1f, hidden %.1f\n", hw_prof_occl / 1000.0, hw_prof_occl_hid / 1000.0);
            hw_prof_occl = hw_prof_occl_hid = 0;
            rt_logf("hwgpu: vertices per present: none %.0f write %.0f test %.0f clear %.0f wnt %.0f hud %.0f htest %.0f tw %.0f\n", hw_prof_dmv[0] / 1000.0, hw_prof_dmv[1] / 1000.0,
                    hw_prof_dmv[2] / 1000.0, hw_prof_dmv[3] / 1000.0, hw_prof_dmv[4] / 1000.0, hw_prof_dmv[5] / 1000.0, hw_prof_dmv[6] / 1000.0, hw_prof_dmv[7] / 1000.0);
            memset(hw_prof_dmv, 0, sizeof hw_prof_dmv);
            hw_prof_flushes = hw_prof_verts = spins = hw_prof_runs = 0;
            memset(hw_prof_dm, 0, sizeof hw_prof_dm);
        }
    }
}
#endif /* PLAT_D3D11 */

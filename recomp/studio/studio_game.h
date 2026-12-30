/* Rugrats: Studio Tour (USA, SLUS-00880): its values for the shared runtime's game.h (see there for each one).
   Built with -DGAME_STUDIO; gp = 0x800C7138. A 0 / "none" value turns that feature off until it is found in this
   game's program. */
#pragma once

#define GAME_HOOK(reptar, studio) rt_hook_##studio
#define GAME_AT(reptar, studio) studio

#define GAME_FILE "studiotour"
#define GAME_TITLE "Rugrats: Studio Tour"
#define GAME_SHORT "Rugrats: Studio Tour"
#define GAME_WNDCLASS "StudioTourNative"

/* layer draw environments (hw.c), measured 2026-12-24 with RUGRATS_LAYERLOG: 7 layers, not Reptar's 6, sent in the
   order 0..6 after a full-screen env at 0x800D110C. 0 = empty in play (title and still screens draw here), 1 = sky,
   3 = the 3D world, 5 = HUD / menu text; 2, 4, 6 never seen with content. */
#define GAME_LAYERS 7
#define GAME_LAYER_FIRST 0
#define GAME_LAYER_2D(k) ((k) == 5)
#define GAME_SQ_CLIP 1   /* the still screens' last tile column is a pixel too wide */
#define GAME_LAYER_ENV \
    { { 0x0D0ADCu, 0x0D0BC4u, 0x0D0C94u, 0x0D0D64u, 0x0D0E34u, 0x0D0F04u, 0x0D0FD4u }, \
      { 0x0D0B50u, 0x0D0C20u, 0x0D0CF0u, 0x0D0DC0u, 0x0D0E90u, 0x0D0F60u, 0x0D1030u } }
#define GAME_FULL_ENV 0x0D110Cu   /* the full-screen one before them: clears the picture */
/* XA cutscene audio (F1 Cutscenes volume): DATA/CINEMAT/CINEPAK*.BIN, 26 files in one run of the disc (LBA 70250 to
   150274, nothing else between). Their tracks are the in-engine scenes' and level flyovers' premixed sound; voice lines
   are DATA/AXA/SPEECH.ISF (Dialogue). Level music is libsnd (Music). */
#define GAME_CD_CUT(lba) ((lba) >= 70250u && (lba) < 150274u)
/* libsnd reserved voice byte (SsSetReservedVoice; Reptar's libsnd variables + 0xC618; reads 14 at boot) */
#define GAME_SPU_RESERVED 0x800F73A4u
/* MemAlloc failure break (in 800228fc, Reptar's 800218ac) and its message buffer */
#define GAME_MEMALLOC_BREAK 0x80022998u
#define GAME_MEMALLOC_MSG 0x800C8298u
/* save states: any call chain at the frame pacing call 8001d4bc (tables.py RESUME_ANY; savestate.c) */
#define GAME_RESUME_ANY 1
#define GAME_RESUME_PC 0x8001d4bcu
#define GAME_STATE_RA 0u   /* (Reptar's chain check only) */
/* nativemesh.h: see game.h. The model renderer 80010084 and the room renderer 800112a8 are Reptar's with one more word in the draw
   parameters (0x800E1D90) before +0x10, and a texture offset table at +0x60: rooms 0x800E23C0, a pointer each; objects 16 bytes each,
   the pointer at +8. A face whose page has GAME_TEXMOVE set gives its entry instead of a palette */
#define GAME_OT 0x800D1C18u
#define GAME_PKT 0x800E1D90u
#define GAME_ROOM_RA 0x80034AC8u
#define GAME_ROOM_CAM cpu.r[22]                                /* there (800348f4): the camera, */
#define GAME_ROOM_AT (mem_r32(0x800C7B5Cu) + cpu.r[19])        /* the room; its origin comes first */
#define GAME_BONE_RA 0x80032ACCu
#define GAME_ICON_RA 1u   /* not found yet */
#define GAME_PKT_WRAP 0x800112a4u
#define GAME_PAR 4u
#define GAME_MODEL_NV 8u
#define GAME_FAR_ROOM 13250
#define GAME_FAR_OBJ 13250
#define GAME_TEXMOVE 0x60u
/* Discord: no application of its own yet (ini [discord] client_id can give one) */
#define GAME_DISCORD_ID ""

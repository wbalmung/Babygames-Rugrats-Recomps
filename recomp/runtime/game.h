/* Which game this build is (tools/games.py). The device runtime in this folder is shared; the few places in it that
   name one game's program (addresses, file names, titles) take them from here. Without GAME_STUDIO these are Search
   for Reptar's values, exactly what those places held before (a Reptar build is unchanged by this file). Studio Tour's
   build (build.py, -DGAME_STUDIO -I recomp/studio) takes them from recomp/studio/studio_game.h instead. */
#pragma once

#ifdef GAME_STUDIO
#include "studio_game.h"
#else

/* a routine or address both games have: Search for Reptar's, Studio Tour's */
#define GAME_HOOK(reptar, studio) rt_hook_##reptar
#define GAME_AT(reptar, studio) reptar

#define GAME_FILE "rugrats"                          /* <GAME_FILE>.ini, <GAME_FILE>.log */
#define GAME_TITLE "Rugrats: Search for Reptar"      /* window title, Discord */
#define GAME_SHORT "Rugrats"                         /* message boxes */
#define GAME_WNDCLASS "RugratsNative"

/* hw.c: the game's draw environments of its 6 layers, 2 buffers (widescreen layer squeeze) */
#define GAME_LAYERS 6
#define GAME_LAYER_FIRST 4   /* the layer drawn first each frame (backdrop) */
#define GAME_LAYER_2D(k) ((k) == 2 || (k) == 3)   /* HUD / menu layers (Stretch 2D) */
#define GAME_SQ_CLIP 0   /* gpu.c hw_tri: clip a squeezed full 2D picture at its right edge */
#define GAME_LAYER_ENV \
    { { 0x800CDBF8u & RAM, 0x800CDCD4u & RAM, 0x800CDDA4u & RAM, 0x800CDE74u & RAM, 0x800CDF44u & RAM, 0x800CE014u & RAM }, \
      { 0x800CDC68u & RAM, 0x800CDD30u & RAM, 0x800CDE00u & RAM, 0x800CDED0u & RAM, 0x800CDFA0u & RAM, 0x800CE070u & RAM } }
/* cdrom.c / spu.c: XA sectors that are cutscene audio (own volume, opt.vol_cut); Reptar: none */
#define GAME_CD_CUT(lba) 0
/* spu.c: libsnd's reserved voice count byte (SsSetReservedVoice) */
#define GAME_SPU_RESERVED 0x800EAD8Cu
/* core.c: the break of the game's MemAlloc failure, and its message */
#define GAME_MEMALLOC_BREAK 0x80021948u
#define GAME_MEMALLOC_MSG 0x800C4E78u
/* savestate.c: return address of the frame pacing call (the safe point) */
#define GAME_STATE_RA 0x8001d0a8u
/* savestate.c: the function a loaded state resumes at (the frame pacing call) */
#define GAME_RESUME_PC 0x8001ceb4u
/* nativemesh.h: the ordering table, return addresses of the room draw's and the bones' calls, how much further the draw parameters
   from +0x10 on lie, the vertex count in a model, and the depths past which the game draws no room face / object face */
#define GAME_OT 0x800CE238u     /* ordering table: first, last packet of each of 2048 buckets; 0x100 before it a bit per used one */
#define GAME_PKT 0x800DE3B0u    /* packet memory: next free, start, limit */
#define GAME_ROOM_RA 0x800339A0u
#define GAME_BONE_RA 0x80032348u
#define GAME_ICON_RA 0x80094f3cu   /* HUD and menu icons */
#define GAME_PAR 0u
#define GAME_MODEL_NV 0x10u
#define GAME_FAR_ROOM 16250
#define GAME_FAR_OBJ 16000
/* discord.c: the project's own Discord application */
#define GAME_DISCORD_ID "1570819608427110562"

#endif

#pragma once

// DYNENV: dynamic level generation (Plan 4, not in the original game). Everything here is fixed by the game seed, so the server and every
// client build the same maps. The data comes from LevelShuffle.txt, LevelBiomes.txt, MazeLayouts.txt and LevelVariance.txt
// (DataTbls/EnvTbls.h).

#include <D2BasicTypes.h>
#include <D2Common.h>

struct D2DrlgStrc;
struct D2DrlgLevelStrc;
struct D2DrlgRoomStrc;

// LevelShuffle.txt: the side dungeons of one group trade entrances. Both ends of each warp are rewritten in the act's warp table, so the
// way out of a dungeon leads back to where its new entrance is. Called once the act's level connections exist.
void __fastcall DRLGDYN_ShuffleSideAreas(D2DrlgStrc* pDrlg);

// LevelVariance.txt SizeMin/SizeMax: a level's width or height for this game (a multiple of 8 tiles, at least 40).
int __fastcall DRLGDYN_ScaleLevelSize(D2DrlgStrc* pDrlg, int nLevelId, int nSize, BOOL bHeight);

// LevelBiomes.txt: the substitution type and theme an outdoor room of pLevel at tile (nX, nY) uses; left alone outside a biome band.
void __fastcall DRLGDYN_ApplyBiome(D2DrlgLevelStrc* pLevel, int nX, int nY, int* pSubType, int* pSubTheme);

// MazeLayouts.txt: grows the maze level's rooms over a cave map, up to the row's share of *pRooms. When the map holds fewer rooms,
// *pRooms is lowered to what was built, so that the original random growth does not add rooms outside the cave.
void __fastcall DRLGDYN_GrowMazeLayout(D2DrlgLevelStrc* pLevel, int* pRooms);

// LevelVariance.txt DensityMin/DensityMax: the level's monster density for this game, in percent (100 without a row).
D2COMMON_DLL_DECL int __stdcall DRLGDYN_GetDensityPercent(uint32_t nGameSeed, int nLevelId);

// LevelVariance.txt Weather: the weather profile picked for the level in this game, copied into szProfile. FALSE when the level has no
// list (keep its LevelEnv.txt profile). An empty string means "none": no weather.
D2COMMON_DLL_DECL BOOL __stdcall DRLGDYN_GetWeatherProfile(uint32_t nGameSeed, int nLevelId, char* szProfile, int nSize);

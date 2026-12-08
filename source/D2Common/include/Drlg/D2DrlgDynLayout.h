#pragma once

// DYNENV: the pure parts of the dynamic level generation (Plan 4): a hash-based random stream and the cellular-automaton cave map.
// No game state is used here, so the same input always gives the same output on every machine; tools/dynlevels tests exactly that.

#include <cstdint>

// A small deterministic random stream (SplitMix32-style). Integer maths only.
struct D2DynRandStrc
{
	uint32_t nState;
};

inline uint32_t DRLGDYN_Mix(uint32_t n)
{
	n ^= n >> 16;
	n *= 0x7FEB352Du;
	n ^= n >> 15;
	n *= 0x846CA68Bu;
	n ^= n >> 16;
	return n;
}

// A value fixed by the game seed and up to two keys (e.g. a level id and a purpose), never by anything else.
inline uint32_t DRLGDYN_Hash(uint32_t nSeed, uint32_t nKey1, uint32_t nKey2)
{
	return DRLGDYN_Mix(nSeed ^ DRLGDYN_Mix(nKey1 * 0x9E3779B9u + DRLGDYN_Mix(nKey2 + 0x632BE5ABu)));
}

inline void DRLGDYN_InitRand(D2DynRandStrc* pRand, uint32_t nSeed)
{
	pRand->nState = nSeed;
}

inline uint32_t DRLGDYN_Roll(D2DynRandStrc* pRand)
{
	pRand->nState += 0x9E3779B9u;
	return DRLGDYN_Mix(pRand->nState);
}

// 0 .. nMax-1; 0 when nMax <= 0.
inline int DRLGDYN_RollLimited(D2DynRandStrc* pRand, int nMax)
{
	return nMax > 0 ? (int)(DRLGDYN_Roll(pRand) % (uint32_t)nMax) : 0;
}

// nMin .. nMax inclusive, in either order.
inline int DRLGDYN_RollRange(D2DynRandStrc* pRand, int nMin, int nMax)
{
	if (nMax < nMin)
	{
		const int n = nMin;
		nMin = nMax;
		nMax = n;
	}
	return nMin + DRLGDYN_RollLimited(pRand, nMax - nMin + 1);
}

enum
{
	DRLGDYN_CAVE_MAX_SIZE = 33,
};

// Builds a nSize x nSize cave map in pCells (row-major, 1 = open) and returns the number of open cells. The centre cell
// (nSize / 2, nSize / 2) is always open, and every open cell is 4-connected to it. The border stays closed. Up to 16 maps are tried
// (each fixed by nSeed); the first with nMinOpen to nMaxOpen open cells is kept, else the nearest (a small one counting double).
//   nFill     percent of inner cells open before smoothing
//   nSteps    smoothing passes
//   nBirth    a closed cell opens with at least this many open neighbours (of 8)
//   nSurvive  an open cell stays open with at least this many
// nSize is clamped to 5 .. DRLGDYN_CAVE_MAX_SIZE.
int DRLGDYN_BuildCaveMap(uint32_t nSeed, int nSize, int nFill, int nSteps, int nBirth, int nSurvive, int nMinOpen, int nMaxOpen,
	uint8_t* pCells);

// The side length of the cave map for a level of nRooms rooms: room for about four times as many cells as rooms.
int DRLGDYN_GetCaveMapSize(int nRooms);

// DYNENV: the cellular-automaton cave map (Plan 4c). See Drlg/D2DrlgDynLayout.h.
#include "Drlg/D2DrlgDynLayout.h"

#include <cstring>

static int DRLGDYN_Clamp(int n, int nMin, int nMax)
{
	return n < nMin ? nMin : (n > nMax ? nMax : n);
}

int DRLGDYN_GetCaveMapSize(int nRooms)
{
	int nSize = 5;
	while (nSize < DRLGDYN_CAVE_MAX_SIZE && (nSize - 2) * (nSize - 2) < 4 * nRooms)
	{
		++nSize;
	}
	return nSize;
}

static int DRLGDYN_BuildCaveMapOnce(uint32_t nSeed, int nSize, int nFill, int nSteps, int nBirth, int nSurvive, uint8_t* pCells)
{
	nSize = DRLGDYN_Clamp(nSize, 5, DRLGDYN_CAVE_MAX_SIZE);
	nFill = DRLGDYN_Clamp(nFill, 0, 100);
	nSteps = DRLGDYN_Clamp(nSteps, 0, 16);
	nBirth = DRLGDYN_Clamp(nBirth, 0, 9);
	nSurvive = DRLGDYN_Clamp(nSurvive, 0, 9);

	const int nCenter = nSize / 2;
	uint8_t pNext[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];

	D2DynRandStrc rand;
	DRLGDYN_InitRand(&rand, nSeed);

	memset(pCells, 0, nSize * nSize);
	for (int y = 1; y < nSize - 1; ++y)
	{
		for (int x = 1; x < nSize - 1; ++x)
		{
			pCells[y * nSize + x] = DRLGDYN_RollLimited(&rand, 100) < nFill ? 1 : 0;
		}
	}

	for (int nStep = 0; nStep < nSteps; ++nStep)
	{
		memset(pNext, 0, nSize * nSize);
		for (int y = 1; y < nSize - 1; ++y)
		{
			for (int x = 1; x < nSize - 1; ++x)
			{
				int nOpen = 0;
				for (int dy = -1; dy <= 1; ++dy)
				{
					for (int dx = -1; dx <= 1; ++dx)
					{
						if ((dx || dy) && pCells[(y + dy) * nSize + x + dx])
						{
							++nOpen;
						}
					}
				}
				const bool bOpen = pCells[y * nSize + x] != 0;
				pNext[y * nSize + x] = (bOpen ? nOpen >= nSurvive : nOpen >= nBirth) ? 1 : 0;
			}
		}
		memcpy(pCells, pNext, nSize * nSize);
	}

	// The centre (where the level's first room stands) and its four neighbours are always open.
	pCells[nCenter * nSize + nCenter] = 1;
	pCells[(nCenter - 1) * nSize + nCenter] = 1;
	pCells[(nCenter + 1) * nSize + nCenter] = 1;
	pCells[nCenter * nSize + nCenter - 1] = 1;
	pCells[nCenter * nSize + nCenter + 1] = 1;

	// Keep only what the centre reaches (4-connected): value 2 marks reached cells.
	int pStack[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
	int nStack = 0;
	pStack[nStack++] = nCenter * nSize + nCenter;
	pCells[nCenter * nSize + nCenter] = 2;
	while (nStack)
	{
		const int nCell = pStack[--nStack];
		const int x = nCell % nSize;
		const int y = nCell / nSize;
		const int pNeighbours[4] = { nCell - 1, nCell - nSize, nCell + 1, nCell + nSize };
		const bool pInside[4] = { x > 0, y > 0, x < nSize - 1, y < nSize - 1 };
		for (int i = 0; i < 4; ++i)
		{
			if (pInside[i] && pCells[pNeighbours[i]] == 1)
			{
				pCells[pNeighbours[i]] = 2;
				pStack[nStack++] = pNeighbours[i];
			}
		}
	}

	int nCount = 0;
	for (int i = 0; i < nSize * nSize; ++i)
	{
		pCells[i] = pCells[i] == 2 ? 1 : 0;
		nCount += pCells[i];
	}
	return nCount;
}

int DRLGDYN_BuildCaveMap(uint32_t nSeed, int nSize, int nFill, int nSteps, int nBirth, int nSurvive, int nMinOpen, int nMaxOpen,
	uint8_t* pCells)
{
	enum { MAX_TRIES = 16 };

	nSize = DRLGDYN_Clamp(nSize, 5, DRLGDYN_CAVE_MAX_SIZE);

	// A map can collapse to a few cells or fill the whole grid: try further maps from the same seed and keep the first whose open area
	// is within nMinOpen .. nMaxOpen, else the one nearest to that range. Every try is fixed by the seed, so the result is too.
	uint8_t pBest[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
	int nBest = -1;
	int nBestMiss = 0x7FFFFFFF;
	for (int nTry = 0; nTry < MAX_TRIES; ++nTry)
	{
		const int nOpen = DRLGDYN_BuildCaveMapOnce(DRLGDYN_Hash(nSeed, 0x43415645u, nTry), nSize, nFill, nSteps, nBirth, nSurvive, pCells);
		const int nMiss = nOpen < nMinOpen ? 2 * (nMinOpen - nOpen) : (nOpen > nMaxOpen ? nOpen - nMaxOpen : 0);
		if (!nMiss)
		{
			return nOpen;
		}
		// Too small is worse than too large: the level would lack rooms.
		if (nMiss < nBestMiss)
		{
			nBest = nOpen;
			nBestMiss = nMiss;
			memcpy(pBest, pCells, nSize * nSize);
		}
	}

	memcpy(pCells, pBest, nSize * nSize);
	return nBest;
}

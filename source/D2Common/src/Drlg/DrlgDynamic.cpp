// DYNENV: dynamic level generation (Plan 4). See Drlg/D2DrlgDynamic.h.
#include "Drlg/D2DrlgDynamic.h"

#include <cstring>

#include "D2DataTbls.h"
#include "D2Seed.h"
#include "DataTbls/EnvTbls.h"
#include "DataTbls/LevelsTbls.h"
#include "Drlg/D2DrlgDrlg.h"
#include "Drlg/D2DrlgDynLayout.h"
#include "Drlg/D2DrlgMaze.h"
#include "Drlg/D2DrlgPreset.h"

// Keys that keep the random streams of the different features apart.
enum
{
	DRLGDYN_KEY_SHUFFLE = 0x53485546,
	DRLGDYN_KEY_SIZE = 0x53495A45,
	DRLGDYN_KEY_DENSITY = 0x44454E53,
	DRLGDYN_KEY_WEATHER = 0x57544852,
	DRLGDYN_KEY_BIOME = 0x42494F4D,
};

static BOOL DRLGDYN_IsLevelId(int nLevelId)
{
	return nLevelId > 0 && nLevelId < sgptDataTables->nLevelsTxtRecordCount;
}

// The first row of pTable whose Level column is nLevelId, or -1.
static int DRLGDYN_FindLevelRow(const D2EnvTsvStrc* pTable, int nLevelId, int nFirstRow = 0)
{
	const int nLevel = ENVTBLS_FindColumn(pTable, "Level");
	for (int nRow = nFirstRow; nRow < pTable->nRows; ++nRow)
	{
		if (ENVTBLS_GetInt(pTable, nRow, nLevel, 0) == nLevelId)
		{
			return nRow;
		}
	}
	return -1;
}

static BOOL DRLGDYN_StringsEqual(const char* a, const char* b)
{
	while (*a && *b && ((*a | 0x20) == (*b | 0x20)))
	{
		++a;
		++b;
	}
	return !*a && !*b;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// LevelShuffle.txt

struct D2DynShuffleEntryStrc
{
	int nOutside;
	int nInside;
	D2DrlgWarpStrc* pOutsideWarp;
	D2DrlgWarpStrc* pInsideWarp;
	int nOutsideSlot;		// pOutsideWarp->nVis[nOutsideSlot] == nInside
	int nInsideSlot;		// pInsideWarp->nVis[nInsideSlot] == nOutside
};

static int DRLGDYN_FindVisSlot(const D2DrlgWarpStrc* pWarp, int nLevelId, BOOL bNeedWarp)
{
	for (int i = 0; i < 8; ++i)
	{
		if (pWarp->nVis[i] == nLevelId && (!bNeedWarp || pWarp->nWarp[i] != -1))
		{
			return i;
		}
	}
	return -1;
}

void __fastcall DRLGDYN_ShuffleSideAreas(D2DrlgStrc* pDrlg)
{
	enum { MAX_ENTRIES = 32 };

	const D2EnvTsvStrc* pTable = ENVTBLS_GetTable(ENVTABLE_LEVELSHUFFLE);
	const int nGroup = ENVTBLS_FindColumn(pTable, "Group");
	const int nOutside = ENVTBLS_FindColumn(pTable, "Outside");
	const int nInside = ENVTBLS_FindColumn(pTable, "Inside");
	if (nGroup < 0 || nOutside < 0 || nInside < 0)
	{
		return;
	}

	for (int nGroupRow = 0; nGroupRow < pTable->nRows; ++nGroupRow)
	{
		const char* szGroup = ENVTBLS_GetString(pTable, nGroupRow, nGroup);

		// Each group once, at its first row.
		BOOL bSeen = FALSE;
		for (int nRow = 0; nRow < nGroupRow && !bSeen; ++nRow)
		{
			bSeen = DRLGDYN_StringsEqual(ENVTBLS_GetString(pTable, nRow, nGroup), szGroup);
		}
		if (bSeen)
		{
			continue;
		}

		D2DynShuffleEntryStrc pEntries[MAX_ENTRIES] = {};
		int nEntries = 0;
		for (int nRow = nGroupRow; nRow < pTable->nRows && nEntries < MAX_ENTRIES; ++nRow)
		{
			if (!DRLGDYN_StringsEqual(ENVTBLS_GetString(pTable, nRow, nGroup), szGroup))
			{
				continue;
			}

			D2DynShuffleEntryStrc* pEntry = &pEntries[nEntries];
			pEntry->nOutside = ENVTBLS_GetInt(pTable, nRow, nOutside, 0);
			pEntry->nInside = ENVTBLS_GetInt(pTable, nRow, nInside, 0);
			if (!DRLGDYN_IsLevelId(pEntry->nOutside) || !DRLGDYN_IsLevelId(pEntry->nInside)
				|| DRLG_GetActNoFromLevelId(pEntry->nOutside) != pDrlg->nAct || DRLG_GetActNoFromLevelId(pEntry->nInside) != pDrlg->nAct)
			{
				continue;
			}

			BOOL bDuplicate = FALSE;
			for (int i = 0; i < nEntries; ++i)
			{
				bDuplicate = bDuplicate || pEntries[i].nInside == pEntry->nInside;
			}
			if (bDuplicate)
			{
				continue;
			}

			pEntry->pOutsideWarp = DRLG_GetDrlgWarpFromLevelId(pDrlg, pEntry->nOutside);
			pEntry->pInsideWarp = DRLG_GetDrlgWarpFromLevelId(pDrlg, pEntry->nInside);
			pEntry->nOutsideSlot = DRLGDYN_FindVisSlot(pEntry->pOutsideWarp, pEntry->nInside, TRUE);
			pEntry->nInsideSlot = DRLGDYN_FindVisSlot(pEntry->pInsideWarp, pEntry->nOutside, FALSE);
			if (pEntry->nOutsideSlot >= 0 && pEntry->nInsideSlot >= 0)
			{
				++nEntries;
			}
		}

		if (nEntries < 2)
		{
			continue;
		}

		// Entrance i leads to dungeon pOrder[i] (Fisher-Yates).
		int pOrder[MAX_ENTRIES];
		for (int i = 0; i < nEntries; ++i)
		{
			pOrder[i] = i;
		}
		D2DynRandStrc rand;
		DRLGDYN_InitRand(&rand, DRLGDYN_Hash(pDrlg->dwGameLowSeed, DRLGDYN_KEY_SHUFFLE, nGroupRow));
		for (int i = nEntries - 1; i > 0; --i)
		{
			const int j = DRLGDYN_RollLimited(&rand, i + 1);
			const int n = pOrder[i];
			pOrder[i] = pOrder[j];
			pOrder[j] = n;
		}

		// Write all new values from the old ones: two entries can share one outside level's warp table.
		for (int i = 0; i < nEntries; ++i)
		{
			const D2DynShuffleEntryStrc* pEntrance = &pEntries[i];
			const D2DynShuffleEntryStrc* pDungeon = &pEntries[pOrder[i]];
			pEntrance->pOutsideWarp->nVis[pEntrance->nOutsideSlot] = pDungeon->nInside;
			pDungeon->pInsideWarp->nVis[pDungeon->nInsideSlot] = pEntrance->nOutside;
		}
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------
// LevelVariance.txt

static int DRLGDYN_RollVariancePercent(uint32_t nGameSeed, int nLevelId, uint32_t nKey, const char* szMin, const char* szMax)
{
	const D2EnvTsvStrc* pTable = ENVTBLS_GetTable(ENVTABLE_LEVELVARIANCE);
	const int nRow = DRLGDYN_FindLevelRow(pTable, nLevelId);
	if (nRow < 0)
	{
		return 100;
	}

	const int nMin = ENVTBLS_GetIntByName(pTable, nRow, szMin, 100);
	const int nMax = ENVTBLS_GetIntByName(pTable, nRow, szMax, nMin);
	D2DynRandStrc rand;
	DRLGDYN_InitRand(&rand, DRLGDYN_Hash(nGameSeed, nKey, nLevelId));
	const int nPercent = DRLGDYN_RollRange(&rand, nMin, nMax);
	return nPercent < 1 ? 1 : nPercent;
}

int __fastcall DRLGDYN_ScaleLevelSize(D2DrlgStrc* pDrlg, int nLevelId, int nSize, BOOL bHeight)
{
	(void)bHeight;		// one percent for both sides, so the level keeps its shape

	const int nPercent = DRLGDYN_RollVariancePercent(pDrlg->dwGameLowSeed, nLevelId, DRLGDYN_KEY_SIZE, "SizeMin", "SizeMax");
	if (nPercent == 100 || nSize < 40)
	{
		return nSize;
	}

	int nScaled = ((nSize * nPercent / 100 + 4) / 8) * 8;
	if (nScaled < 40)
	{
		nScaled = 40;
	}
	return nScaled;
}

int __stdcall DRLGDYN_GetDensityPercent(uint32_t nGameSeed, int nLevelId)
{
	return DRLGDYN_RollVariancePercent(nGameSeed, nLevelId, DRLGDYN_KEY_DENSITY, "DensityMin", "DensityMax");
}

BOOL __stdcall DRLGDYN_GetWeatherProfile(uint32_t nGameSeed, int nLevelId, char* szProfile, int nSize)
{
	if (!szProfile || nSize <= 0)
	{
		return FALSE;
	}
	szProfile[0] = '\0';

	const D2EnvTsvStrc* pTable = ENVTBLS_GetTable(ENVTABLE_LEVELVARIANCE);
	const int nRow = DRLGDYN_FindLevelRow(pTable, nLevelId);
	const char* szList = nRow >= 0 ? ENVTBLS_GetStringByName(pTable, nRow, "Weather") : "";
	if (!*szList)
	{
		return FALSE;
	}

	int nCount = 1;
	for (const char* sz = szList; *sz; ++sz)
	{
		nCount += *sz == ',';
	}

	D2DynRandStrc rand;
	DRLGDYN_InitRand(&rand, DRLGDYN_Hash(nGameSeed, DRLGDYN_KEY_WEATHER, nLevelId));
	int nPick = DRLGDYN_RollLimited(&rand, nCount);

	const char* szStart = szList;
	while (nPick > 0)
	{
		if (*szStart++ == ',')
		{
			--nPick;
		}
	}
	while (*szStart == ' ')
	{
		++szStart;
	}

	int nLength = 0;
	while (szStart[nLength] && szStart[nLength] != ',')
	{
		++nLength;
	}
	while (nLength > 0 && szStart[nLength - 1] == ' ')
	{
		--nLength;
	}
	if (nLength >= nSize)
	{
		nLength = nSize - 1;
	}
	memcpy(szProfile, szStart, nLength);
	szProfile[nLength] = '\0';

	if (DRLGDYN_StringsEqual(szProfile, "none"))
	{
		szProfile[0] = '\0';
	}
	return TRUE;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// LevelBiomes.txt

void __fastcall DRLGDYN_ApplyBiome(D2DrlgLevelStrc* pLevel, int nX, int nY, int* pSubType, int* pSubTheme)
{
	const D2EnvTsvStrc* pTable = ENVTBLS_GetTable(ENVTABLE_LEVELBIOMES);
	const int nWidth = pLevel->nWidth;
	const int nHeight = pLevel->nHeight;
	if (nWidth <= 0 || nHeight <= 0)
	{
		return;
	}

	// The room's centre, relative to the level (rooms are 8 x 8 tiles).
	const int nCenterX = nX + 4 - pLevel->nPosX;
	const int nCenterY = nY + 4 - pLevel->nPosY;

	for (int nRow = DRLGDYN_FindLevelRow(pTable, pLevel->nLevelId); nRow >= 0; nRow = DRLGDYN_FindLevelRow(pTable, pLevel->nLevelId, nRow + 1))
	{
		D2DynRandStrc rand;
		DRLGDYN_InitRand(&rand, DRLGDYN_Hash(pLevel->pDrlg->dwGameLowSeed, DRLGDYN_KEY_BIOME + nRow, pLevel->nLevelId));

		if (DRLGDYN_RollLimited(&rand, 100) >= ENVTBLS_GetIntByName(pTable, nRow, "Chance", 100))
		{
			continue;
		}

		const char* szSide = ENVTBLS_GetStringByName(pTable, nRow, "Side");
		int nSide = DRLGDYN_RollLimited(&rand, 4);
		static const char* const gszSides[4] = { "N", "E", "S", "W" };
		for (int i = 0; i < 4; ++i)
		{
			if (DRLGDYN_StringsEqual(szSide, gszSides[i]))
			{
				nSide = i;
			}
		}

		const int nDepth = ENVTBLS_GetIntByName(pTable, nRow, "Depth", 30);
		BOOL bInside = FALSE;
		switch (nSide)
		{
		case 0: bInside = nCenterY < nHeight * nDepth / 100; break;
		case 1: bInside = nCenterX >= nWidth - nWidth * nDepth / 100; break;
		case 2: bInside = nCenterY >= nHeight - nHeight * nDepth / 100; break;
		default: bInside = nCenterX < nWidth * nDepth / 100; break;
		}
		if (!bInside)
		{
			continue;
		}

		int nSubType = *pSubType;
		int nSubTheme = *pSubTheme;
		const int nSubFrom = ENVTBLS_GetIntByName(pTable, nRow, "SubFrom", 0);
		if (DRLGDYN_IsLevelId(nSubFrom))
		{
			const D2LevelDefBin* pDonor = DATATBLS_GetLevelDefRecord(nSubFrom);
			nSubType = pDonor->dwSubType;
			nSubTheme = pDonor->dwSubTheme;
		}
		nSubType = ENVTBLS_GetIntByName(pTable, nRow, "SubType", nSubType);
		nSubTheme = ENVTBLS_GetIntByName(pTable, nRow, "SubTheme", nSubTheme);

		// A substitution type outside lvlsub.txt would crash the lookup.
		const int nLastRecord = sgptDataTables->nLvlSubTxtRecordCount - 1;
		const int nMaxSubType = nLastRecord >= 0 ? (int)sgptDataTables->pLvlSubTxt[nLastRecord].dwType : -1;
		if (nSubType < -1 || nSubType > nMaxSubType || nSubTheme < -1 || nSubTheme > 4)
		{
			return;
		}
		*pSubType = nSubType;
		*pSubTheme = nSubTheme;
		return;
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------
// MazeLayouts.txt

void __fastcall DRLGDYN_GrowMazeLayout(D2DrlgLevelStrc* pLevel, int* pRooms)
{
	const D2EnvTsvStrc* pTable = ENVTBLS_GetTable(ENVTABLE_MAZELAYOUTS);
	const int nRow = DRLGDYN_FindLevelRow(pTable, pLevel->nLevelId);
	if (nRow < 0 || !pLevel->pMaze)
	{
		return;
	}

	const char* szStyle = ENVTBLS_GetStringByName(pTable, nRow, "Style");
	if (*szStyle && !DRLGDYN_StringsEqual(szStyle, "cave"))
	{
		return;
	}

	int nTarget = *pRooms * ENVTBLS_GetIntByName(pTable, nRow, "Rooms", 100) / 100;
	if (nTarget < 1)
	{
		nTarget = 1;
	}

	const int nRoomWidth = pLevel->pMaze->dwSizeX;
	const int nRoomHeight = pLevel->pMaze->dwSizeY;
	if (nRoomWidth <= 0 || nRoomHeight <= 0)
	{
		return;
	}

	// The map's centre cell is where DRLGMAZE_GenerateLevel puts the level's first room.
	const int nOriginX = pLevel->nPosX + (pLevel->nWidth - nRoomWidth) / 2;
	const int nOriginY = pLevel->nPosY + (pLevel->nHeight - nRoomHeight) / 2;

	const int nSize = DRLGDYN_GetCaveMapSize(nTarget);
	const int nCenter = nSize / 2;
	const uint32_t nSeed = (uint32_t)SEED_RollRandomNumber(&pLevel->pSeed);

	uint8_t pCells[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
	DRLGDYN_BuildCaveMap(nSeed, nSize, ENVTBLS_GetIntByName(pTable, nRow, "Fill", 55), ENVTBLS_GetIntByName(pTable, nRow, "Steps", 4),
		ENVTBLS_GetIntByName(pTable, nRow, "Birth", 5), ENVTBLS_GetIntByName(pTable, nRow, "Survive", 4), nTarget,
		nTarget * 3 / 2, pCells);

	D2DrlgRoomStrc* pGrid[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE] = {};
	int pQueue[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
	int nHead = 0;
	int nTail = 0;

	// The rooms already there (the first room, and the ring some levels start with) seed the growth.
	for (D2DrlgRoomStrc* pRoom = pLevel->pFirstRoomEx; pRoom; pRoom = pRoom->pDrlgRoomNext)
	{
		const int nDX = pRoom->nTileXPos - nOriginX;
		const int nDY = pRoom->nTileYPos - nOriginY;
		if (pRoom->nTileWidth != nRoomWidth || pRoom->nTileHeight != nRoomHeight || nDX % nRoomWidth || nDY % nRoomHeight)
		{
			continue;
		}

		const int nCellX = nCenter + nDX / nRoomWidth;
		const int nCellY = nCenter + nDY / nRoomHeight;
		if (nCellX < 0 || nCellY < 0 || nCellX >= nSize || nCellY >= nSize || pGrid[nCellY * nSize + nCellX])
		{
			continue;
		}

		pGrid[nCellY * nSize + nCellX] = pRoom;
		if (pCells[nCellY * nSize + nCellX] && !DRLGMAZE_HasMapDS1(pRoom))
		{
			pQueue[nTail++] = nCellY * nSize + nCellX;
		}
	}

	D2DynRandStrc rand;
	DRLGDYN_InitRand(&rand, nSeed ^ 0xA5A5A5A5u);

	// Breadth first over the open cells, so the cave fills out from its entrance; the map holds at most half as many cells again as the
	// level wants rooms, so its walls give the level its shape. Directions as DRLGMAZE_AddAdjacentMazeRoom's.
	static const int gnStepX[4] = { -1, 0, 1, 0 };
	static const int gnStepY[4] = { 0, -1, 0, 1 };
	while (nHead < nTail && pLevel->nRooms < nTarget)
	{
		const int nCell = pQueue[nHead++];
		const int nCellX = nCell % nSize;
		const int nCellY = nCell / nSize;
		const int nFirst = DRLGDYN_RollLimited(&rand, 4);

		for (int i = 0; i < 4 && pLevel->nRooms < nTarget; ++i)
		{
			const int nDirection = (nFirst + i) & 3;
			const int nNextX = nCellX + gnStepX[nDirection];
			const int nNextY = nCellY + gnStepY[nDirection];
			if (nNextX < 0 || nNextY < 0 || nNextX >= nSize || nNextY >= nSize)
			{
				continue;
			}

			const int nNext = nNextY * nSize + nNextX;
			if (!pCells[nNext] || pGrid[nNext])
			{
				continue;
			}

			D2DrlgRoomStrc* pNewRoom = DRLGMAZE_AddAdjacentMazeRoom(pGrid[nCell], nDirection, TRUE);
			if (pNewRoom)
			{
				pGrid[nNext] = pNewRoom;
				pQueue[nTail++] = nNext;
			}
		}
	}

	// Keep the cave's shape: the original random growth only tops up a level the map could not hold a sensible number of rooms in.
	if (pLevel->nRooms >= 4 && pLevel->nRooms < *pRooms)
	{
		*pRooms = pLevel->nRooms;
	}
}

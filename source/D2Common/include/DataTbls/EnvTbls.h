#pragma once

// DYNENV: dynamic-environment tables (not in the original game).
//
// Tab-separated tables in DATA\GLOBAL\EXCEL, each optional: when one is missing from the MPQs the stock copy compiled into
// D2Common is used instead (EnvDefaults.inc, written by D2Client's tools/gen_env_tables.py --d2moo).
//   EnvCycles.txt      the day/night cycle sets (replaces the original normal, act 4 and eclipse tables)
//   EnvLevelLight.txt  light per level or act (replaces the original act 4 intensities and the Rocky Summit override)
//   Weather.txt        weather profiles (shared with D2Client; read by D2Game)
//   LevelEnv.txt       which weather each level gets (shared with D2Client; read by D2Game)
//   LevelShuffle.txt   side dungeons whose entrances are shuffled per game (Plan 4, Drlg/D2DrlgDynamic.h)
//   LevelBiomes.txt    a band of a wilderness level that borrows another level's tile substitutions
//   MazeLayouts.txt    maze levels grown over a cellular-automaton cave map instead of a random walk
//   LevelVariance.txt  per-game ranges for a level's size and monster density, and its weather profile
//   WalkIn.txt         warps that take a player who walks into them, without a click (Plan 5, D2Game GAME/WorldDyn.h)
//   MapEdits.txt       collision changes (with an optional object) that triggers switch on and off during the game

#include <D2BasicTypes.h>
#include <Archive.h>
#include "D2Environment.h"

enum D2EnvTableId
{
	ENVTABLE_WEATHER,
	ENVTABLE_LEVELENV,
	ENVTABLE_CYCLES,
	ENVTABLE_LEVELLIGHT,
	ENVTABLE_LEVELSHUFFLE,
	ENVTABLE_LEVELBIOMES,
	ENVTABLE_MAZELAYOUTS,
	ENVTABLE_LEVELVARIANCE,
	ENVTABLE_WALKIN,
	ENVTABLE_MAPEDITS,
	NUM_ENVTABLES
};

// A parsed table: every cell is a NUL-terminated string inside pBuffer. Rows whose first cell is empty or "Expansion" are dropped.
struct D2EnvTsvStrc
{
	char* pBuffer;
	int32_t nColumns;
	int32_t nRows;
	char** ppHeaders;			// nColumns entries
	char** ppCells;				// nRows * nColumns entries
};

struct D2EnvCycleSetStrc
{
	char szName[32];
	D2EnvironmentCycleStrc pCycles[NUM_ENVIRONMENT_CYCLES];
	int32_t nTickSpeed[NUM_ENVIRONMENT_CYCLES];		// ticks added per environment update while the cycle is current
	int32_t nMonDensity[NUM_ENVIRONMENT_CYCLES];	// monster population in percent while the cycle is current
};

struct D2EnvLevelLightStrc
{
	int32_t nIntensity;			// > 0: fixed light level instead of the sun
	int32_t nMaxIntensity;		// cap on the sun's light level
	BOOL bLerp;					// move toward nIntensity one step per update
	BOOL bColor;				// replace the cycle colour with nRed/nGreen/nBlue
	uint8_t nRed;
	uint8_t nGreen;
	uint8_t nBlue;
	uint8_t pad;
};

void __fastcall ENVTBLS_Load(HD2ARCHIVE hArchive);
void __fastcall ENVTBLS_Unload();

// Never NULL: a missing table yields an empty one.
D2COMMON_DLL_DECL D2EnvTsvStrc* __stdcall ENVTBLS_GetTable(int nTable);
// Never NULL: falls back to the "normal" set, then to the original cycle.
const D2EnvCycleSetStrc* __fastcall ENVTBLS_GetCycleSet(int nAct, BOOL bEclipse);
// Never NULL: the level's row, else its act's row, else plain sunlight.
const D2EnvLevelLightStrc* __fastcall ENVTBLS_GetLevelLight(int nLevelId, int nAct);

inline int ENVTBLS_FindColumn(const D2EnvTsvStrc* pTable, const char* szName)
{
	for (int i = 0; pTable && i < pTable->nColumns; ++i)
	{
		const char* a = pTable->ppHeaders[i];
		const char* b = szName;
		while (*a && *b && ((*a | 0x20) == (*b | 0x20)))
		{
			++a;
			++b;
		}
		if (!*a && !*b)
		{
			return i;
		}
	}
	return -1;
}

inline const char* ENVTBLS_GetString(const D2EnvTsvStrc* pTable, int nRow, int nColumn)
{
	if (!pTable || nRow < 0 || nRow >= pTable->nRows || nColumn < 0 || nColumn >= pTable->nColumns)
	{
		return "";
	}
	return pTable->ppCells[nRow * pTable->nColumns + nColumn];
}

inline int ENVTBLS_GetInt(const D2EnvTsvStrc* pTable, int nRow, int nColumn, int nDefault)
{
	const char* sz = ENVTBLS_GetString(pTable, nRow, nColumn);
	if (!*sz)
	{
		return nDefault;
	}
	int nSign = 1;
	if (*sz == '-')
	{
		nSign = -1;
		++sz;
	}
	int nValue = 0;
	while (*sz >= '0' && *sz <= '9')
	{
		nValue = nValue * 10 + (*sz++ - '0');
	}
	return nSign * nValue;
}

inline const char* ENVTBLS_GetStringByName(const D2EnvTsvStrc* pTable, int nRow, const char* szColumn)
{
	return ENVTBLS_GetString(pTable, nRow, ENVTBLS_FindColumn(pTable, szColumn));
}

inline int ENVTBLS_GetIntByName(const D2EnvTsvStrc* pTable, int nRow, const char* szColumn, int nDefault)
{
	return ENVTBLS_GetInt(pTable, nRow, ENVTBLS_FindColumn(pTable, szColumn), nDefault);
}

// DYNENV: dynamic-environment tables (not in the original game). See DataTbls/EnvTbls.h.
#include "DataTbls/EnvTbls.h"

#include <cstdio>
#include <cstring>
#include <Fog.h>
#include <D2Constants.h>

#include "EnvDefaults.inc"

static const char* const gszEnvTableNames[NUM_ENVTABLES] = {
	"Weather", "LevelEnv", "EnvCycles", "EnvLevelLight", "LevelShuffle", "LevelBiomes", "MazeLayouts", "LevelVariance", "WalkIn", "MapEdits"
};
static const char* const gszEnvTableDefaults[NUM_ENVTABLES] =
{
	gszEnvDefaultWeatherTxt, gszEnvDefaultLevelEnvTxt, gszEnvDefaultEnvCyclesTxt, gszEnvDefaultEnvLevelLightTxt,
	gszEnvDefaultLevelShuffleTxt, gszEnvDefaultLevelBiomesTxt, gszEnvDefaultMazeLayoutsTxt, gszEnvDefaultLevelVarianceTxt,
	gszEnvDefaultWalkInTxt, gszEnvDefaultMapEditsTxt
};

// The original normal cycle, used when no table provides a set.
static const D2EnvCycleSetStrc gEnvFallbackCycleSet =
{
	"normal",
	{
		{ 320, ENVPERIOD_DAWN,  125, 144, 243, 0 },
		{ 340, ENVPERIOD_DAWN,  208, 184, 131, 0 },
		{   0, ENVPERIOD_DAY,   255, 255, 255, 0 },
		{ 160, ENVPERIOD_DUSK,  255, 255, 255, 0 },
		{ 180, ENVPERIOD_DUSK,  194, 152, 193, 0 },
		{ 200, ENVPERIOD_NIGHT, 125, 144, 243, 0 },
	},
	{ 1, 1, 1, 1, 1, 2 },
	{ 100, 100, 100, 100, 100, 100 },
};

static const D2EnvLevelLightStrc gEnvDefaultLevelLight = { 0, 255, FALSE, FALSE, 0, 0, 0, 0 };

static BOOL gbEnvTablesLoaded;
static D2EnvTsvStrc gEnvTables[NUM_ENVTABLES];

static D2EnvCycleSetStrc* gpEnvCycleSets;
static int gnEnvCycleSets;
static int gnEnvCycleSetForAct[NUM_ACTS][2];

static D2EnvLevelLightStrc gEnvActLight[NUM_ACTS];
static D2EnvLevelLightStrc* gpEnvLevelLight;		// indexed by level id
static BOOL* gpEnvLevelLightSet;
static int gnEnvLevelLightCount;

static void ENVTBLS_Parse(D2EnvTsvStrc* pTable, char* pBuffer, size_t nSize)
{
	memset(pTable, 0, sizeof(*pTable));
	pTable->pBuffer = pBuffer;
	pBuffer[nSize] = '\0';

	// Count lines and the columns of the header line.
	int nLines = 0;
	for (size_t i = 0; i < nSize; ++i)
	{
		if (pBuffer[i] == '\n')
		{
			++nLines;
		}
	}
	++nLines;

	int nColumns = 1;
	for (const char* p = pBuffer; *p && *p != '\n' && *p != '\r'; ++p)
	{
		if (*p == '\t')
		{
			++nColumns;
		}
	}

	pTable->nColumns = nColumns;
	pTable->ppHeaders = (char**)D2_ALLOC(sizeof(char*) * nColumns);
	pTable->ppCells = (char**)D2_ALLOC(sizeof(char*) * nColumns * (nLines > 1 ? nLines - 1 : 1));

	char* pLine = pBuffer;
	for (int nLine = 0; nLine < nLines && pLine; ++nLine)
	{
		char* pNext = strchr(pLine, '\n');
		if (pNext)
		{
			*pNext++ = '\0';
		}
		const size_t nLength = strlen(pLine);
		if (nLength && pLine[nLength - 1] == '\r')
		{
			pLine[nLength - 1] = '\0';
		}

		char** ppRow = nLine == 0 ? pTable->ppHeaders : &pTable->ppCells[pTable->nRows * nColumns];
		char* pCell = pLine;
		for (int nColumn = 0; nColumn < nColumns; ++nColumn)
		{
			ppRow[nColumn] = pCell;
			if (char* pTab = pCell ? strchr(pCell, '\t') : nullptr)
			{
				*pTab = '\0';
				pCell = pTab + 1;
			}
			else
			{
				// Short row: the remaining cells point at the empty string at the end of this line.
				pCell = pCell + strlen(pCell);
			}
		}

		if (nLine > 0 && ppRow[0][0] && strcmp(ppRow[0], "Expansion") != 0)
		{
			++pTable->nRows;
		}
		pLine = pNext;
	}
}

static void ENVTBLS_LoadTable(HD2ARCHIVE hArchive, int nTable)
{
	char szPath[260];
	sprintf(szPath, "%s\\%s.txt", "DATA\\GLOBAL\\EXCEL", gszEnvTableNames[nTable]);

	HSFILE hFile = nullptr;
	if (ARCHIVE_OpenFile(hArchive, szPath, &hFile, TRUE))
	{
		const uint32_t nSize = ARCHIVE_GetFileSize(hArchive, hFile, nullptr);
		char* pBuffer = (char*)D2_ALLOC(nSize + 1);
		ARCHIVE_ReadFileToBuffer(hArchive, hFile, pBuffer, nSize);
		ARCHIVE_CloseFile(hArchive, hFile);
		ENVTBLS_Parse(&gEnvTables[nTable], pBuffer, nSize);
		return;
	}

	const size_t nSize = strlen(gszEnvTableDefaults[nTable]);
	char* pBuffer = (char*)D2_ALLOC(nSize + 1);
	memcpy(pBuffer, gszEnvTableDefaults[nTable], nSize);
	ENVTBLS_Parse(&gEnvTables[nTable], pBuffer, nSize);
}

static int ENVTBLS_ParsePeriod(const char* szPeriod)
{
	static const char* const szNames[NUM_ENVIRONMENT_PERIODS_OF_DAY] = { "day", "dusk", "night", "dawn" };
	for (int i = 0; i < NUM_ENVIRONMENT_PERIODS_OF_DAY; ++i)
	{
		if (!_stricmp(szPeriod, szNames[i]))
		{
			return i;
		}
	}
	const int nPeriod = atoi(szPeriod);
	return nPeriod >= 0 && nPeriod < NUM_ENVIRONMENT_PERIODS_OF_DAY ? nPeriod : ENVPERIOD_DAY;
}

static int ENVTBLS_FindCycleSet(const char* szName)
{
	for (int i = 0; i < gnEnvCycleSets; ++i)
	{
		if (!_stricmp(gpEnvCycleSets[i].szName, szName))
		{
			return i;
		}
	}
	return -1;
}

static void ENVTBLS_BuildCycleSets()
{
	const D2EnvTsvStrc* pTable = &gEnvTables[ENVTABLE_CYCLES];
	const int nSet = ENVTBLS_FindColumn(pTable, "Set");
	const int nCycle = ENVTBLS_FindColumn(pTable, "Cycle");
	const int nTicksBegin = ENVTBLS_FindColumn(pTable, "TicksBegin");
	const int nPeriod = ENVTBLS_FindColumn(pTable, "Period");
	const int nRed = ENVTBLS_FindColumn(pTable, "Red");
	const int nGreen = ENVTBLS_FindColumn(pTable, "Green");
	const int nBlue = ENVTBLS_FindColumn(pTable, "Blue");
	const int nTickSpeed = ENVTBLS_FindColumn(pTable, "TickSpeed");
	const int nMonDensity = ENVTBLS_FindColumn(pTable, "MonDensity");

	gpEnvCycleSets = (D2EnvCycleSetStrc*)D2_ALLOC(sizeof(D2EnvCycleSetStrc) * (pTable->nRows + 1));
	gnEnvCycleSets = 0;

	for (int nRow = 0; nRow < pTable->nRows; ++nRow)
	{
		const char* szSet = ENVTBLS_GetString(pTable, nRow, nSet);
		const int nIndex = ENVTBLS_GetInt(pTable, nRow, nCycle, -1);
		if (!*szSet || nIndex < 0 || nIndex >= NUM_ENVIRONMENT_CYCLES)
		{
			continue;
		}

		int nSetIndex = ENVTBLS_FindCycleSet(szSet);
		if (nSetIndex < 0)
		{
			// A new set starts as a copy of the first one (or the original cycle), so that missing rows stay usable.
			nSetIndex = gnEnvCycleSets++;
			gpEnvCycleSets[nSetIndex] = nSetIndex ? gpEnvCycleSets[0] : gEnvFallbackCycleSet;
			strncpy(gpEnvCycleSets[nSetIndex].szName, szSet, sizeof(gpEnvCycleSets[nSetIndex].szName) - 1);
			gpEnvCycleSets[nSetIndex].szName[sizeof(gpEnvCycleSets[nSetIndex].szName) - 1] = '\0';
		}

		D2EnvCycleSetStrc* pSet = &gpEnvCycleSets[nSetIndex];
		D2EnvironmentCycleStrc* pCycle = &pSet->pCycles[nIndex];
		pCycle->nTicksBegin = ENVTBLS_GetInt(pTable, nRow, nTicksBegin, pCycle->nTicksBegin) % ENV_FULL_CIRCLE_DEGREES;
		pCycle->nPeriodOfDay = ENVTBLS_ParsePeriod(ENVTBLS_GetString(pTable, nRow, nPeriod));
		pCycle->nRed = (uint8_t)ENVTBLS_GetInt(pTable, nRow, nRed, pCycle->nRed);
		pCycle->nGreen = (uint8_t)ENVTBLS_GetInt(pTable, nRow, nGreen, pCycle->nGreen);
		pCycle->nBlue = (uint8_t)ENVTBLS_GetInt(pTable, nRow, nBlue, pCycle->nBlue);
		pSet->nTickSpeed[nIndex] = ENVTBLS_GetInt(pTable, nRow, nTickSpeed, 1);
		pSet->nMonDensity[nIndex] = ENVTBLS_GetInt(pTable, nRow, nMonDensity, 100);
		if (pSet->nTickSpeed[nIndex] < 0)
		{
			pSet->nTickSpeed[nIndex] = 0;
		}
		if (pSet->nMonDensity[nIndex] < 0)
		{
			pSet->nMonDensity[nIndex] = 0;
		}
	}

	if (!gnEnvCycleSets)
	{
		gpEnvCycleSets[gnEnvCycleSets++] = gEnvFallbackCycleSet;
	}

	int nNormal = ENVTBLS_FindCycleSet("normal");
	if (nNormal < 0)
	{
		nNormal = 0;
	}
	int nEclipse = ENVTBLS_FindCycleSet("eclipse");
	if (nEclipse < 0)
	{
		nEclipse = nNormal;
	}

	for (int nAct = 0; nAct < NUM_ACTS; ++nAct)
	{
		char szName[32];
		sprintf(szName, "act%d", nAct + 1);
		const int nActSet = ENVTBLS_FindCycleSet(szName);
		sprintf(szName, "act%declipse", nAct + 1);
		const int nActEclipseSet = ENVTBLS_FindCycleSet(szName);

		gnEnvCycleSetForAct[nAct][0] = nActSet >= 0 ? nActSet : nNormal;
		gnEnvCycleSetForAct[nAct][1] = nActEclipseSet >= 0 ? nActEclipseSet : nEclipse;
	}
}

static void ENVTBLS_ReadLevelLight(const D2EnvTsvStrc* pTable, int nRow, D2EnvLevelLightStrc* pLight)
{
	*pLight = gEnvDefaultLevelLight;
	pLight->nIntensity = ENVTBLS_GetIntByName(pTable, nRow, "Intensity", 0);
	pLight->nMaxIntensity = ENVTBLS_GetIntByName(pTable, nRow, "MaxIntensity", 255);
	pLight->bLerp = ENVTBLS_GetIntByName(pTable, nRow, "Lerp", 0) != 0;

	const int nRed = ENVTBLS_GetIntByName(pTable, nRow, "Red", -1);
	const int nGreen = ENVTBLS_GetIntByName(pTable, nRow, "Green", -1);
	const int nBlue = ENVTBLS_GetIntByName(pTable, nRow, "Blue", -1);
	if (nRed >= 0 || nGreen >= 0 || nBlue >= 0)
	{
		pLight->bColor = TRUE;
		pLight->nRed = (uint8_t)(nRed >= 0 ? nRed : 255);
		pLight->nGreen = (uint8_t)(nGreen >= 0 ? nGreen : 255);
		pLight->nBlue = (uint8_t)(nBlue >= 0 ? nBlue : 255);
	}
}

static void ENVTBLS_BuildLevelLight()
{
	const D2EnvTsvStrc* pTable = &gEnvTables[ENVTABLE_LEVELLIGHT];
	const int nLevel = ENVTBLS_FindColumn(pTable, "Level");
	const int nAct = ENVTBLS_FindColumn(pTable, "Act");

	for (int i = 0; i < NUM_ACTS; ++i)
	{
		gEnvActLight[i] = gEnvDefaultLevelLight;
	}

	gnEnvLevelLightCount = 0;
	for (int nRow = 0; nRow < pTable->nRows; ++nRow)
	{
		const int nLevelId = ENVTBLS_GetInt(pTable, nRow, nLevel, -1);
		if (nLevelId >= gnEnvLevelLightCount)
		{
			gnEnvLevelLightCount = nLevelId + 1;
		}
	}

	gpEnvLevelLight = gnEnvLevelLightCount ? (D2EnvLevelLightStrc*)D2_ALLOC(sizeof(D2EnvLevelLightStrc) * gnEnvLevelLightCount) : nullptr;
	gpEnvLevelLightSet = gnEnvLevelLightCount ? (BOOL*)D2_ALLOC(sizeof(BOOL) * gnEnvLevelLightCount) : nullptr;
	if (gpEnvLevelLightSet)
	{
		memset(gpEnvLevelLightSet, 0, sizeof(BOOL) * gnEnvLevelLightCount);
	}

	for (int nRow = 0; nRow < pTable->nRows; ++nRow)
	{
		const int nLevelId = ENVTBLS_GetInt(pTable, nRow, nLevel, -1);
		if (nLevelId >= 0)
		{
			ENVTBLS_ReadLevelLight(pTable, nRow, &gpEnvLevelLight[nLevelId]);
			gpEnvLevelLightSet[nLevelId] = TRUE;
			continue;
		}

		const int nActNo = ENVTBLS_GetInt(pTable, nRow, nAct, 0) - 1;
		if (nActNo >= 0 && nActNo < NUM_ACTS)
		{
			ENVTBLS_ReadLevelLight(pTable, nRow, &gEnvActLight[nActNo]);
		}
	}
}

void __fastcall ENVTBLS_Load(HD2ARCHIVE hArchive)
{
	if (gbEnvTablesLoaded)
	{
		ENVTBLS_Unload();
	}

	for (int i = 0; i < NUM_ENVTABLES; ++i)
	{
		ENVTBLS_LoadTable(hArchive, i);
	}

	ENVTBLS_BuildCycleSets();
	ENVTBLS_BuildLevelLight();
	gbEnvTablesLoaded = TRUE;
}

void __fastcall ENVTBLS_Unload()
{
	if (!gbEnvTablesLoaded)
	{
		return;
	}

	for (int i = 0; i < NUM_ENVTABLES; ++i)
	{
		D2EnvTsvStrc* pTable = &gEnvTables[i];
		if (pTable->pBuffer)
		{
			D2_FREE(pTable->pBuffer);
		}
		if (pTable->ppHeaders)
		{
			D2_FREE(pTable->ppHeaders);
		}
		if (pTable->ppCells)
		{
			D2_FREE(pTable->ppCells);
		}
		memset(pTable, 0, sizeof(*pTable));
	}

	if (gpEnvCycleSets)
	{
		D2_FREE(gpEnvCycleSets);
		gpEnvCycleSets = nullptr;
	}
	gnEnvCycleSets = 0;

	if (gpEnvLevelLight)
	{
		D2_FREE(gpEnvLevelLight);
		gpEnvLevelLight = nullptr;
	}
	if (gpEnvLevelLightSet)
	{
		D2_FREE(gpEnvLevelLightSet);
		gpEnvLevelLightSet = nullptr;
	}
	gnEnvLevelLightCount = 0;

	gbEnvTablesLoaded = FALSE;
}

// The tables are loaded with the other tables, but also on first use: under D2.Detours the original D2Common can run its own loader.
static void ENVTBLS_EnsureLoaded()
{
	if (!gbEnvTablesLoaded)
	{
		ENVTBLS_Load(nullptr);
	}
}

D2EnvTsvStrc* __stdcall ENVTBLS_GetTable(int nTable)
{
	static D2EnvTsvStrc gEmptyTable;

	ENVTBLS_EnsureLoaded();
	return nTable >= 0 && nTable < NUM_ENVTABLES ? &gEnvTables[nTable] : &gEmptyTable;
}

const D2EnvCycleSetStrc* __fastcall ENVTBLS_GetCycleSet(int nAct, BOOL bEclipse)
{
	ENVTBLS_EnsureLoaded();

	if (nAct < 0 || nAct >= NUM_ACTS)
	{
		nAct = 0;
	}
	return &gpEnvCycleSets[gnEnvCycleSetForAct[nAct][bEclipse ? 1 : 0]];
}

const D2EnvLevelLightStrc* __fastcall ENVTBLS_GetLevelLight(int nLevelId, int nAct)
{
	ENVTBLS_EnsureLoaded();

	if (nLevelId > 0 && nLevelId < gnEnvLevelLightCount && gpEnvLevelLightSet[nLevelId])
	{
		return &gpEnvLevelLight[nLevelId];
	}
	if (nAct >= 0 && nAct < NUM_ACTS)
	{
		return &gEnvActLight[nAct];
	}
	return &gEnvDefaultLevelLight;
}

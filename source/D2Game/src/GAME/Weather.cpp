// DYNENV: the server's weather (not in the original game). See GAME/Weather.h.
#include "GAME/Weather.h"

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <D2Constants.h>
#include <D2DataTbls.h>
#include <D2Dungeon.h>
#include <D2PacketDef.h>
#include <D2Seed.h>
#include <D2States.h>
#include <D2StatList.h>
#include <DataTbls/EnvTbls.h>
#include <DataTbls/LevelsTbls.h>
#include <Drlg/D2DrlgDynamic.h>
#include <Units/UnitFinds.h>
#include <Units/Units.h>
#include <UselessOrdinals.h>

#include "GAME/Clients.h"
#include "GAME/Event.h"
#include "GAME/Game.h"
#include "GAME/SCmd.h"
#include "MISSILES/MissMode.h"
#include "UNIT/SUnit.h"

namespace
{

constexpr int kNumStates = 4;
constexpr int kNumEffectStats = 4;
constexpr int kEffectInterval = 50;			// frames between refreshes of the players' weather stat lists
constexpr int kEffectDuration = 75;			// frames a refreshed stat list lasts
constexpr int kFramesPerMinute = 25 * 60;
constexpr int kDefaultEffectState = 111;	// STATE_111, unused by the original game
constexpr int kFullIntensity = 1024;

struct D2WeatherProfileStrc
{
	char szName[16];
	int32_t nPhaseMin[kNumStates];
	int32_t nPhaseRange[kNumStates];
	int32_t nEffectState;
	int32_t nStat[kNumEffectStats];			// -1: none
	int32_t nValue[kNumEffectStats];
	int32_t nStrikeRate;					// strikes per minute per level at full strength
	int32_t nStrikeRadius;					// subtiles around a random player
	int32_t nStrikeSize;					// subtiles hit around the point
	int32_t nStrikeMin;						// hit points
	int32_t nStrikeMax;
	int32_t nStrikeResistStat;				// -1: no resistance applies
	int32_t nStrikeMissile;					// -1: no visual
};

struct D2WeatherRuleStrc
{
	BOOL bValid;
	int32_t nProfile;						// -1: none
	int32_t nAltProfile;
	int32_t nChance;
	BOOL bForced;
	int32_t nFadeIn;
};

struct D2WeatherLevelStateStrc
{
	BOOL bInitialized;
	int32_t nProfile;
	int32_t nState;
	int32_t nFramesLeft;
	int32_t nFramesTotal;
};

struct D2WeatherClientStateStrc
{
	uint32_t dwClientId;
	int32_t nLevelId;
	int32_t nSentProfile;
	int32_t nSentState;
	int32_t nEffectProfile;					// profile whose stats the player's weather stat list holds; -1: none
	BOOL bSeen;
};

struct D2WeatherGameStrc
{
	D2SeedStrc pSeed;
	uint32_t nGameSeed;						// the map seed: fixes LevelVariance.txt's weather pick for the game
	std::vector<D2WeatherLevelStateStrc> levels;
	std::vector<D2WeatherClientStateStrc> clients;
};

std::mutex gWeatherMutex;
std::unordered_map<D2GameStrc*, D2WeatherGameStrc*> gWeatherGames;

std::once_flag gWeatherTablesOnce;
std::vector<D2WeatherProfileStrc> gWeatherProfiles;
std::vector<D2WeatherRuleStrc> gWeatherLevelRules;	// indexed by level id
D2WeatherRuleStrc gWeatherActRules[NUM_ACTS];

int WEATHER_FindProfile(const char* szName)
{
	if (!szName || !*szName)
	{
		return -1;
	}
	for (size_t i = 0; i < gWeatherProfiles.size(); ++i)
	{
		if (!_stricmp(gWeatherProfiles[i].szName, szName))
		{
			return (int)i;
		}
	}
	return -1;
}

bool WEATHER_IsNumber(const char* sz)
{
	if (*sz == '-')
	{
		++sz;
	}
	if (!*sz)
	{
		return false;
	}
	for (; *sz; ++sz)
	{
		if (*sz < '0' || *sz > '9')
		{
			return false;
		}
	}
	return true;
}

// A cell holding a row number, or a row name looked up in a D2 table's linker. nDefault when empty or not found.
int WEATHER_GetRowId(const char* szCell, D2TxtLinkStrc* pLinker, int nDefault)
{
	if (!szCell || !*szCell)
	{
		return nDefault;
	}
	if (WEATHER_IsNumber(szCell))
	{
		return atoi(szCell);
	}
	if (!pLinker)
	{
		return nDefault;
	}
	const int nRow = FOG_GetRowFromTxt(pLinker, (char*)szCell, 0);
	return nRow >= 0 ? nRow : nDefault;
}

int WEATHER_GetResistStat(const char* szElement)
{
	if (!_stricmp(szElement, "fire"))
	{
		return STAT_FIRERESIST;
	}
	if (!_stricmp(szElement, "ltng") || !_stricmp(szElement, "light") || !_stricmp(szElement, "lightning"))
	{
		return STAT_LIGHTRESIST;
	}
	if (!_stricmp(szElement, "cold"))
	{
		return STAT_COLDRESIST;
	}
	if (!_stricmp(szElement, "pois") || !_stricmp(szElement, "poison"))
	{
		return STAT_POISONRESIST;
	}
	if (!_stricmp(szElement, "mag") || !_stricmp(szElement, "magic"))
	{
		return STAT_MAGICRESIST;
	}
	return -1;
}

void WEATHER_LoadTables()
{
	const D2EnvTsvStrc* pWeather = ENVTBLS_GetTable(ENVTABLE_WEATHER);
	for (int nRow = 0; nRow < pWeather->nRows; ++nRow)
	{
		D2WeatherProfileStrc profile = {};
		strncpy(profile.szName, ENVTBLS_GetStringByName(pWeather, nRow, "Name"), sizeof(profile.szName) - 1);

		for (int i = 0; i < kNumStates; ++i)
		{
			char szColumn[32];
			sprintf(szColumn, "Phase%dMin", i);
			profile.nPhaseMin[i] = ENVTBLS_GetIntByName(pWeather, nRow, szColumn, 250);
			sprintf(szColumn, "Phase%dRange", i);
			profile.nPhaseRange[i] = ENVTBLS_GetIntByName(pWeather, nRow, szColumn, 0);
			if (profile.nPhaseMin[i] < 1)
			{
				profile.nPhaseMin[i] = 1;
			}
		}

		profile.nEffectState = WEATHER_GetRowId(ENVTBLS_GetStringByName(pWeather, nRow, "EffectState"), sgptDataTables->pStatesLinker, kDefaultEffectState);
		for (int i = 0; i < kNumEffectStats; ++i)
		{
			char szColumn[32];
			sprintf(szColumn, "Stat%d", i + 1);
			profile.nStat[i] = WEATHER_GetRowId(ENVTBLS_GetStringByName(pWeather, nRow, szColumn), sgptDataTables->pItemStatCostLinker, -1);
			sprintf(szColumn, "Value%d", i + 1);
			profile.nValue[i] = ENVTBLS_GetIntByName(pWeather, nRow, szColumn, 0);
			if (!profile.nValue[i])
			{
				profile.nStat[i] = -1;
			}
		}

		profile.nStrikeRate = ENVTBLS_GetIntByName(pWeather, nRow, "StrikeRate", 0);
		profile.nStrikeRadius = ENVTBLS_GetIntByName(pWeather, nRow, "StrikeRadius", 20);
		profile.nStrikeSize = ENVTBLS_GetIntByName(pWeather, nRow, "StrikeSize", 3);
		profile.nStrikeMin = ENVTBLS_GetIntByName(pWeather, nRow, "StrikeMin", 0);
		profile.nStrikeMax = ENVTBLS_GetIntByName(pWeather, nRow, "StrikeMax", profile.nStrikeMin);
		profile.nStrikeResistStat = WEATHER_GetResistStat(ENVTBLS_GetStringByName(pWeather, nRow, "StrikeElem"));
		profile.nStrikeMissile = WEATHER_GetRowId(ENVTBLS_GetStringByName(pWeather, nRow, "StrikeMissile"), sgptDataTables->pMissilesLinker, -1);
		if (profile.nStrikeMax < profile.nStrikeMin)
		{
			profile.nStrikeMax = profile.nStrikeMin;
		}

		gWeatherProfiles.push_back(profile);
	}

	const D2EnvTsvStrc* pLevels = ENVTBLS_GetTable(ENVTABLE_LEVELENV);
	for (int nRow = 0; nRow < pLevels->nRows; ++nRow)
	{
		D2WeatherRuleStrc rule = {};
		rule.bValid = TRUE;
		rule.nProfile = WEATHER_FindProfile(ENVTBLS_GetStringByName(pLevels, nRow, "Profile"));
		rule.nAltProfile = WEATHER_FindProfile(ENVTBLS_GetStringByName(pLevels, nRow, "AltProfile"));
		rule.nChance = ENVTBLS_GetIntByName(pLevels, nRow, "Chance", 100);
		rule.bForced = ENVTBLS_GetIntByName(pLevels, nRow, "Forced", 0) != 0;
		rule.nFadeIn = ENVTBLS_GetIntByName(pLevels, nRow, "FadeIn", 0);

		const int nLevelId = ENVTBLS_GetIntByName(pLevels, nRow, "Level", -1);
		if (nLevelId > 0)
		{
			if ((int)gWeatherLevelRules.size() <= nLevelId)
			{
				gWeatherLevelRules.resize(nLevelId + 1);
			}
			gWeatherLevelRules[nLevelId] = rule;
			continue;
		}

		const int nAct = ENVTBLS_GetIntByName(pLevels, nRow, "Act", 0) - 1;
		if (nAct >= 0 && nAct < NUM_ACTS)
		{
			gWeatherActRules[nAct] = rule;
		}
	}
}

// The level's own LevelEnv.txt row, else its act's default row for a levels.txt Rain level (as D2Client's ENVPROFILE_GetLevel).
const D2WeatherRuleStrc* WEATHER_GetRule(int nLevelId)
{
	if (nLevelId > 0 && nLevelId < (int)gWeatherLevelRules.size() && gWeatherLevelRules[nLevelId].bValid)
	{
		return &gWeatherLevelRules[nLevelId];
	}

	D2LevelsTxt* pLevelsTxtRecord = DATATBLS_GetLevelsTxtRecord(nLevelId);
	if (!pLevelsTxtRecord || !pLevelsTxtRecord->nRain || pLevelsTxtRecord->nAct >= NUM_ACTS)
	{
		return nullptr;
	}

	const D2WeatherRuleStrc* pRule = &gWeatherActRules[pLevelsTxtRecord->nAct];
	return pRule->bValid ? pRule : nullptr;
}

const D2WeatherProfileStrc* WEATHER_GetProfile(int nProfile)
{
	return nProfile >= 0 && nProfile < (int)gWeatherProfiles.size() ? &gWeatherProfiles[nProfile] : nullptr;
}

int WEATHER_RollProfile(D2WeatherGameStrc* pWeather, const D2WeatherRuleStrc* pRule, int nLevelId)
{
	if (pRule->nChance < 100 && (int)SEED_RollLimitedRandomNumber(&pWeather->pSeed, 100) >= pRule->nChance)
	{
		return pRule->nAltProfile;
	}

	// DYNENV: LevelVariance.txt can pick the level's profile for this game from a list.
	char szProfile[32];
	if (DRLGDYN_GetWeatherProfile(pWeather->nGameSeed, nLevelId, szProfile, sizeof(szProfile)))
	{
		return szProfile[0] ? WEATHER_FindProfile(szProfile) : -1;
	}
	return pRule->nProfile;
}

int WEATHER_RollDuration(D2WeatherGameStrc* pWeather, const D2WeatherProfileStrc* pProfile, int nState)
{
	if (!pProfile)
	{
		// No weather was rolled: stay clear for about as long as the original's rain stays away.
		return 7500 + SEED_RollLimitedRandomNumber(&pWeather->pSeed, 7500);
	}
	return pProfile->nPhaseMin[nState] + (pProfile->nPhaseRange[nState] > 0 ? SEED_RollLimitedRandomNumber(&pWeather->pSeed, pProfile->nPhaseRange[nState]) : 0);
}

int WEATHER_GetIntensity(const D2WeatherLevelStateStrc* pLevel)
{
	const int nTotal = pLevel->nFramesTotal > 0 ? pLevel->nFramesTotal : 1;
	switch (pLevel->nState)
	{
	case 1:
		return (int)((int64_t)(nTotal - pLevel->nFramesLeft) * kFullIntensity / nTotal);
	case 2:
		return kFullIntensity;
	case 3:
		return (int)((int64_t)pLevel->nFramesLeft * kFullIntensity / nTotal);
	default:
		return 0;
	}
}

D2WeatherGameStrc* WEATHER_GetGame(D2GameStrc* pGame, bool bCreate)
{
	std::lock_guard<std::mutex> lock(gWeatherMutex);

	auto it = gWeatherGames.find(pGame);
	if (it != gWeatherGames.end())
	{
		return it->second;
	}
	if (!bCreate)
	{
		return nullptr;
	}

	D2WeatherGameStrc* pWeather = new D2WeatherGameStrc();
	SEED_InitLowSeed(&pWeather->pSeed, (int)(pGame->nGameId * 7919u + GetTickCount()));
	pWeather->nGameSeed = pGame->dwInitSeed;
	gWeatherGames[pGame] = pWeather;
	return pWeather;
}

D2WeatherLevelStateStrc* WEATHER_GetLevelState(D2WeatherGameStrc* pWeather, int nLevelId)
{
	if (nLevelId <= 0)
	{
		return nullptr;
	}
	if ((int)pWeather->levels.size() <= nLevelId)
	{
		pWeather->levels.resize(nLevelId + 1);
	}
	return &pWeather->levels[nLevelId];
}

void WEATHER_InitLevel(D2WeatherGameStrc* pWeather, D2WeatherLevelStateStrc* pLevel, const D2WeatherRuleStrc* pRule, int nLevelId)
{
	pLevel->bInitialized = TRUE;
	pLevel->nProfile = WEATHER_RollProfile(pWeather, pRule, nLevelId);

	if (pRule->bForced && pLevel->nProfile >= 0)
	{
		pLevel->nState = 2;
		pLevel->nFramesTotal = pLevel->nFramesLeft = 0x7FFFFFFF;
		return;
	}

	// Start somewhere inside the clear phase, so that levels do not all start their weather together.
	pLevel->nState = 0;
	pLevel->nFramesTotal = WEATHER_RollDuration(pWeather, WEATHER_GetProfile(pLevel->nProfile), 0);
	pLevel->nFramesLeft = 1 + SEED_RollLimitedRandomNumber(&pWeather->pSeed, pLevel->nFramesTotal);
}

void WEATHER_AdvanceLevel(D2WeatherGameStrc* pWeather, D2WeatherLevelStateStrc* pLevel, const D2WeatherRuleStrc* pRule, int nLevelId)
{
	if (pRule->bForced && pLevel->nState == 2 && pLevel->nProfile >= 0)
	{
		return;
	}

	if (--pLevel->nFramesLeft > 0)
	{
		return;
	}

	pLevel->nState = (pLevel->nState + 1) % kNumStates;
	if (pLevel->nState == 1)
	{
		pLevel->nProfile = WEATHER_RollProfile(pWeather, pRule, nLevelId);
		if (pLevel->nProfile < 0)
		{
			pLevel->nState = 0;
		}
	}

	pLevel->nFramesTotal = pLevel->nFramesLeft = WEATHER_RollDuration(pWeather, WEATHER_GetProfile(pLevel->nProfile), pLevel->nState);
}

void WEATHER_SendState(D2ClientStrc* pClient, int nLevelId, const D2WeatherLevelStateStrc* pLevel, const D2WeatherRuleStrc* pRule)
{
	D2GSPacketSrv2D packet = {};
	packet.nHeader = 0x2D;
	packet.nLevelId = (uint16_t)nLevelId;

	const D2WeatherProfileStrc* pProfile = pLevel ? WEATHER_GetProfile(pLevel->nProfile) : nullptr;
	if (pProfile && pRule)
	{
		packet.nState = (uint8_t)pLevel->nState;
		packet.bForced = pRule->bForced ? 1 : 0;
		packet.nFadeIn = (uint8_t)pRule->nFadeIn;
		packet.nIntensity = (uint16_t)WEATHER_GetIntensity(pLevel);
		packet.nFramesLeft = pLevel->nFramesLeft;
		packet.nFramesTotal = pLevel->nFramesTotal;
		strncpy(packet.szProfile, pProfile->szName, sizeof(packet.szProfile));
	}

	D2GAME_PACKETS_SendPacket_6FC3C710(pClient, &packet, sizeof(packet));
}

D2WeatherClientStateStrc* WEATHER_GetClientState(D2WeatherGameStrc* pWeather, uint32_t dwClientId)
{
	for (D2WeatherClientStateStrc& client : pWeather->clients)
	{
		if (client.dwClientId == dwClientId)
		{
			return &client;
		}
	}

	D2WeatherClientStateStrc client = {};
	client.dwClientId = dwClientId;
	client.nLevelId = -1;
	client.nSentProfile = -2;
	client.nSentState = -1;
	client.nEffectProfile = -1;
	pWeather->clients.push_back(client);
	return &pWeather->clients.back();
}

// Keeps the player's weather stat list in step with the weather: refreshed while it is above half strength, ended early when the
// profile changes, left to expire otherwise.
void WEATHER_UpdatePlayerEffect(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2WeatherClientStateStrc* pClientState, const D2WeatherProfileStrc* pProfile, int nProfile)
{
	bool bHasStats = false;
	if (pProfile && pProfile->nEffectState > 0)
	{
		for (int i = 0; i < kNumEffectStats; ++i)
		{
			bHasStats = bHasStats || pProfile->nStat[i] >= 0;
		}
	}

	const D2WeatherProfileStrc* pOldProfile = WEATHER_GetProfile(pClientState->nEffectProfile);
	if (pOldProfile && pClientState->nEffectProfile != nProfile)
	{
		if (D2StatListStrc* pOldList = STATLIST_GetStatListFromUnitAndState(pPlayer, pOldProfile->nEffectState))
		{
			D2COMMON_10476(pOldList, pGame->dwGameFrame + 1);
			EVENT_SetEvent(pGame, pPlayer, EVENTTYPE_REMOVESTATE, pGame->dwGameFrame + 1, 0, 0);
		}
		// The new profile's list is made on the next refresh, once the old one is gone.
		pClientState->nEffectProfile = -1;
		return;
	}

	if (!bHasStats || SUNIT_IsDead(pPlayer))
	{
		return;
	}

	const int32_t nExpireFrame = pGame->dwGameFrame + kEffectDuration;
	D2StatListStrc* pStatList = STATLIST_GetStatListFromUnitAndState(pPlayer, pProfile->nEffectState);
	if (!pStatList)
	{
		pStatList = STATLIST_AllocStatList(pGame->pMemoryPool, 2u, nExpireFrame, pPlayer->dwUnitType, pPlayer->dwUnitId);
		if (!pStatList)
		{
			return;
		}

		STATES_ToggleState(pPlayer, pProfile->nEffectState, 1);
		STATLIST_SetState(pStatList, pProfile->nEffectState);
		STATLIST_SetStatRemoveCallback(pStatList, MISSMODE_ToggleStateOff);
		for (int i = 0; i < kNumEffectStats; ++i)
		{
			if (pProfile->nStat[i] >= 0)
			{
				STATLIST_SetStatIfListIsValid(pStatList, pProfile->nStat[i], pProfile->nValue[i], 0);
			}
		}
		D2COMMON_10475_PostStatToStatList(pPlayer, pStatList, 1);
	}

	D2COMMON_10476(pStatList, nExpireFrame);
	EVENT_SetEvent(pGame, pPlayer, EVENTTYPE_REMOVESTATE, nExpireFrame, 0, 0);
	pClientState->nEffectProfile = nProfile;
}

int32_t __fastcall WEATHER_IsLivingPlayerOrMonster(D2UnitStrc* pUnit, D2UnitFindArgStrc* pArg)
{
	return pUnit && (pUnit->dwUnitType == UNIT_PLAYER || pUnit->dwUnitType == UNIT_MONSTER) && !SUNIT_IsDead(pUnit);
}

// A strike near pTarget: damage to every living player and monster within StrikeSize, never below 1 hit point, then the visual to every
// client in the level.
void WEATHER_Strike(D2GameStrc* pGame, D2WeatherGameStrc* pWeather, D2UnitStrc* pTarget, int nLevelId, const D2WeatherProfileStrc* pProfile)
{
	D2ActiveRoomStrc* pRoom = UNITS_GetRoom(pTarget);
	if (!pRoom || DUNGEON_IsRoomInTown(pRoom))
	{
		return;
	}

	const int nRadius = pProfile->nStrikeRadius > 0 ? pProfile->nStrikeRadius : 0;
	const int nX = CLIENTS_GetUnitX(pTarget) + (nRadius ? (int)SEED_RollLimitedRandomNumber(&pWeather->pSeed, 2 * nRadius + 1) - nRadius : 0);
	const int nY = CLIENTS_GetUnitY(pTarget) + (nRadius ? (int)SEED_RollLimitedRandomNumber(&pWeather->pSeed, 2 * nRadius + 1) - nRadius : 0);

	if (pProfile->nStrikeMax > 0 && pProfile->nStrikeSize > 0)
	{
		D2UnitFindArgStrc unitFindArg = {};
		unitFindArg.nX = nX;
		unitFindArg.nY = nY;
		unitFindArg.nSize = pProfile->nStrikeSize;
		unitFindArg.nFlags = 0x583u;

		D2UnitFindDataStrc unitFindData = {};
		UNITFINDS_InitializeUnitFindData(pGame->pMemoryPool, &unitFindData, pRoom, nX, nY, pProfile->nStrikeSize, WEATHER_IsLivingPlayerOrMonster, &unitFindArg);
		UNITFINDS_FindAllMatchingUnitsInNeighboredRooms(&unitFindData);

		for (int32_t i = 0; i < unitFindData.nIndex; ++i)
		{
			D2UnitStrc* pUnit = unitFindData.pUnitsArray[i];
			if (!WEATHER_IsLivingPlayerOrMonster(pUnit, nullptr))
			{
				continue;
			}

			int nDamage = pProfile->nStrikeMin + (int)SEED_RollLimitedRandomNumber(&pWeather->pSeed, pProfile->nStrikeMax - pProfile->nStrikeMin + 1);
			if (pProfile->nStrikeResistStat >= 0)
			{
				int nResist = STATLIST_UnitGetStatValue(pUnit, pProfile->nStrikeResistStat, 0);
				nResist = nResist > 75 ? 75 : nResist;
				nDamage = nDamage * (100 - nResist) / 100;
			}

			const int32_t nHitpoints = STATLIST_UnitGetStatValue(pUnit, STAT_HITPOINTS, 0);
			int32_t nLoss = nDamage << 8;
			if (nLoss > nHitpoints - (1 << 8))
			{
				nLoss = nHitpoints - (1 << 8);
			}
			if (nLoss > 0)
			{
				STATLIST_AddUnitStat(pUnit, STAT_HITPOINTS, -nLoss, 0);
			}
		}

		UNITFINDS_FreeUnitFindData(&unitFindData);
	}

	D2GSPacketSrv2E packet = {};
	packet.nHeader = 0x2E;
	packet.nFlags = 1;
	packet.nMissileId = pProfile->nStrikeMissile >= 0 ? (uint16_t)pProfile->nStrikeMissile : 0xFFFF;
	packet.nX = (uint16_t)nX;
	packet.nY = (uint16_t)nY;
	packet.nLevelId = (uint16_t)nLevelId;

	for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
	{
		D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
		D2ActiveRoomStrc* pPlayerRoom = pPlayer ? UNITS_GetRoom(pPlayer) : nullptr;
		if (pClient->dwClientState == CLIENTSTATE_INGAME && pPlayerRoom && DUNGEON_GetLevelIdFromRoom(pPlayerRoom) == nLevelId)
		{
			D2GAME_PACKETS_SendPacket_6FC3C710(pClient, &packet, sizeof(packet));
		}
	}
}

}

void __fastcall WEATHER_Update(D2GameStrc* pGame)
{
	std::call_once(gWeatherTablesOnce, WEATHER_LoadTables);

	D2WeatherGameStrc* pWeather = WEATHER_GetGame(pGame, true);

	// Advance each level that has a player in it, once.
	std::vector<int> advanced;
	for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
	{
		D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
		D2ActiveRoomStrc* pRoom = pPlayer ? UNITS_GetRoom(pPlayer) : nullptr;
		if (!pRoom)
		{
			continue;
		}

		const int nLevelId = DUNGEON_GetLevelIdFromRoom(pRoom);
		const D2WeatherRuleStrc* pRule = WEATHER_GetRule(nLevelId);
		D2WeatherLevelStateStrc* pLevel = pRule ? WEATHER_GetLevelState(pWeather, nLevelId) : nullptr;
		if (!pLevel)
		{
			continue;
		}

		bool bDone = false;
		for (int nDone : advanced)
		{
			bDone = bDone || nDone == nLevelId;
		}
		if (bDone)
		{
			continue;
		}
		advanced.push_back(nLevelId);

		if (!pLevel->bInitialized)
		{
			WEATHER_InitLevel(pWeather, pLevel, pRule, nLevelId);
		}
		else
		{
			WEATHER_AdvanceLevel(pWeather, pLevel, pRule, nLevelId);
		}

		const D2WeatherProfileStrc* pProfile = WEATHER_GetProfile(pLevel->nProfile);
		if (pProfile && pLevel->nState == 2 && pProfile->nStrikeRate > 0
			&& (int)SEED_RollLimitedRandomNumber(&pWeather->pSeed, kFramesPerMinute) < pProfile->nStrikeRate)
		{
			WEATHER_Strike(pGame, pWeather, pPlayer, nLevelId, pProfile);
		}
	}

	// Tell each client about its level's weather when it changes, and keep the players' weather stats.
	for (D2WeatherClientStateStrc& client : pWeather->clients)
	{
		client.bSeen = FALSE;
	}

	const bool bRefreshEffects = pGame->dwGameFrame % kEffectInterval == 0;
	for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
	{
		D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
		D2ActiveRoomStrc* pRoom = pPlayer ? UNITS_GetRoom(pPlayer) : nullptr;
		if (!pRoom || pClient->dwClientState != CLIENTSTATE_INGAME)
		{
			continue;
		}

		D2WeatherClientStateStrc* pClientState = WEATHER_GetClientState(pWeather, pClient->dwClientId);
		pClientState->bSeen = TRUE;

		const int nLevelId = DUNGEON_GetLevelIdFromRoom(pRoom);
		const D2WeatherRuleStrc* pRule = WEATHER_GetRule(nLevelId);
		D2WeatherLevelStateStrc* pLevel = pRule ? WEATHER_GetLevelState(pWeather, nLevelId) : nullptr;
		const int nProfile = pLevel && pLevel->bInitialized ? pLevel->nProfile : -1;
		const int nState = pLevel && pLevel->bInitialized ? pLevel->nState : 0;

		if (pClientState->nLevelId != nLevelId || pClientState->nSentProfile != nProfile || pClientState->nSentState != nState)
		{
			WEATHER_SendState(pClient, nLevelId, pLevel && pLevel->bInitialized ? pLevel : nullptr, pRule);
			pClientState->nLevelId = nLevelId;
			pClientState->nSentProfile = nProfile;
			pClientState->nSentState = nState;
		}

		if (bRefreshEffects)
		{
			const bool bStrong = pLevel && pLevel->bInitialized && WEATHER_GetIntensity(pLevel) >= kFullIntensity / 2;
			const int nEffectProfile = bStrong ? nProfile : -1;
			WEATHER_UpdatePlayerEffect(pGame, pPlayer, pClientState, WEATHER_GetProfile(nEffectProfile), nEffectProfile);
		}
	}

	// Forget clients that left.
	for (size_t i = 0; i < pWeather->clients.size();)
	{
		if (!pWeather->clients[i].bSeen)
		{
			pWeather->clients[i] = pWeather->clients.back();
			pWeather->clients.pop_back();
		}
		else
		{
			++i;
		}
	}
}

void __fastcall WEATHER_FreeGame(D2GameStrc* pGame)
{
	std::lock_guard<std::mutex> lock(gWeatherMutex);

	auto it = gWeatherGames.find(pGame);
	if (it != gWeatherGames.end())
	{
		delete it->second;
		gWeatherGames.erase(it);
	}
}

int __fastcall WEATHER_GetStormState(D2GameStrc* pGame, int nLevelId)
{
	D2WeatherGameStrc* pWeather = WEATHER_GetGame(pGame, false);
	if (!pWeather || nLevelId <= 0 || nLevelId >= (int)pWeather->levels.size())
	{
		return -1;
	}

	const D2WeatherLevelStateStrc* pLevel = &pWeather->levels[nLevelId];
	return pLevel->bInitialized && pLevel->nProfile >= 0 ? pLevel->nState : -1;
}

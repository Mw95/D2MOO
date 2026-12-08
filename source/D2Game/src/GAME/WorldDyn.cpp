// DYNENV: the world changes during the game (Plan 5). See GAME/WorldDyn.h.
#include "GAME/WorldDyn.h"

#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <D2Collision.h>
#include <D2Dungeon.h>
#include <D2PacketDef.h>
#include <D2QuestRecord.h>
#include <D2Seed.h>
#include <DataTbls/EnvTbls.h>
#include <DataTbls/LevelsTbls.h>
#include <Drlg/D2DrlgDrlg.h>
#include <Units/Player.h>
#include <Units/Units.h>

#include "GAME/Clients.h"
#include "GAME/Game.h"
#include "GAME/SCmd.h"
#include "GAME/Weather.h"
#include "UNIT/SUnit.h"

namespace
{

enum
{
	kMaxEdits = 64,
	kMaxEditSize = 16,				// subtiles per side
	kEditInterval = 4,				// frames between edit updates
	kWalkInInterval = 2,			// frames between walk-in checks
	kObjectRemoveTimeout = 7500,	// frames a removed edit keeps looking for its object (it may sit in an unloaded room)
};

enum D2WorldEditAnchor
{
	ANCHOR_WARP,
	ANCHOR_OBJECT,
	ANCHOR_LEVEL,
};

enum D2WorldEditAction
{
	ACTION_NONE = 0,
	ACTION_BLOCK = 1,
	ACTION_OPEN = 2,
};

enum D2WorldEditTrigger
{
	TRIGGER_ALWAYS,
	TRIGGER_TIMER,
	TRIGGER_WEATHER,
	TRIGGER_QUEST,
};

struct D2WalkInRuleStrc
{
	int32_t nLevelId;
	int32_t nWarp;					// lvlwarp.txt row; -1: any
	int32_t nMargin;
};

struct D2WorldEditRuleStrc
{
	int32_t nLevelId;
	int32_t nAnchor;
	int32_t nAnchorId;				// -1: any
	int32_t nOffsetX;
	int32_t nOffsetY;
	int32_t nSizeX;
	int32_t nSizeY;
	int32_t nAction;
	uint16_t nMask;
	int32_t nObject;				// -1: none
	int32_t nObjMode;
	int32_t nTrigger;
	int32_t nPeriod;
	int32_t nDuration;
	int32_t nChance;
	int32_t nQuest;
	int32_t nQuestFlag;
	char szMessage[200];
};

struct D2WorldEditStateStrc
{
	BOOL bResolved;					// the anchor was found and nX/nY are set
	int32_t nX;						// top-left subtile
	int32_t nY;
	BOOL bActive;
	BOOL bApplied;					// some subtiles hold the edit
	int32_t nTimer;					// timer: frames to the next roll
	int32_t nActiveLeft;			// timer: frames the edit still holds
	BOOL bQuestDone;
	uint32_t dwObjectGUID;
	BOOL bHasObject;
	int32_t nObjectRemoveLeft;
	uint8_t pTaken[kMaxEditSize * kMaxEditSize];		// the subtile's changed bits are known
	uint16_t pChanged[kMaxEditSize * kMaxEditSize];		// the collision bits the edit set (block) or cleared (open)
};

struct D2WorldClientStateStrc
{
	uint32_t dwClientId;
	int32_t nLevelId;
	uint8_t pSent[kMaxEdits];		// last action sent per edit; 0xFF: unknown
	uint32_t dwPlayerGUID;
	BOOL bArmed;					// the player has been outside every walk-in box since the last warp
	BOOL bSeen;
};

struct D2WorldGameStrc
{
	D2SeedStrc pSeed;
	std::vector<D2WorldEditStateStrc> edits;
	std::vector<D2WorldClientStateStrc> clients;
};

std::once_flag gWorldTablesOnce;
std::vector<D2WalkInRuleStrc> gWalkInRules;
std::vector<D2WorldEditRuleStrc> gEditRules;

std::mutex gWorldMutex;
std::unordered_map<D2GameStrc*, D2WorldGameStrc*> gWorldGames;

bool WORLDDYN_StringsEqual(const char* a, const char* b)
{
	while (*a && *b && ((*a | 0x20) == (*b | 0x20)))
	{
		++a;
		++b;
	}
	return !*a && !*b;
}

int WORLDDYN_Clamp(int n, int nMin, int nMax)
{
	return n < nMin ? nMin : (n > nMax ? nMax : n);
}

void WORLDDYN_LoadTables()
{
	const D2EnvTsvStrc* pWalkIn = ENVTBLS_GetTable(ENVTABLE_WALKIN);
	for (int nRow = 0; nRow < pWalkIn->nRows; ++nRow)
	{
		D2WalkInRuleStrc rule = {};
		rule.nLevelId = ENVTBLS_GetIntByName(pWalkIn, nRow, "Level", 0);
		rule.nWarp = ENVTBLS_GetIntByName(pWalkIn, nRow, "Warp", -1);
		rule.nMargin = WORLDDYN_Clamp(ENVTBLS_GetIntByName(pWalkIn, nRow, "Margin", 0), -4, 8);
		if (rule.nLevelId > 0)
		{
			gWalkInRules.push_back(rule);
		}
	}

	const D2EnvTsvStrc* pEdits = ENVTBLS_GetTable(ENVTABLE_MAPEDITS);
	for (int nRow = 0; nRow < pEdits->nRows && (int)gEditRules.size() < kMaxEdits; ++nRow)
	{
		D2WorldEditRuleStrc rule = {};
		rule.nLevelId = ENVTBLS_GetIntByName(pEdits, nRow, "Level", 0);
		if (rule.nLevelId <= 0)
		{
			continue;
		}

		const char* szAnchor = ENVTBLS_GetStringByName(pEdits, nRow, "Anchor");
		rule.nAnchor = WORLDDYN_StringsEqual(szAnchor, "object") ? ANCHOR_OBJECT : (WORLDDYN_StringsEqual(szAnchor, "level") ? ANCHOR_LEVEL : ANCHOR_WARP);
		rule.nAnchorId = ENVTBLS_GetIntByName(pEdits, nRow, "AnchorId", -1);
		rule.nOffsetX = ENVTBLS_GetIntByName(pEdits, nRow, "OffsetX", 0);
		rule.nOffsetY = ENVTBLS_GetIntByName(pEdits, nRow, "OffsetY", 0);
		rule.nSizeX = WORLDDYN_Clamp(ENVTBLS_GetIntByName(pEdits, nRow, "SizeX", 4), 1, kMaxEditSize);
		rule.nSizeY = WORLDDYN_Clamp(ENVTBLS_GetIntByName(pEdits, nRow, "SizeY", rule.nSizeX), 1, kMaxEditSize);
		rule.nAction = WORLDDYN_StringsEqual(ENVTBLS_GetStringByName(pEdits, nRow, "Action"), "open") ? ACTION_OPEN : ACTION_BLOCK;
		rule.nMask = (uint16_t)ENVTBLS_GetIntByName(pEdits, nRow, "Mask", COLLIDE_WALL | COLLIDE_MISSILE_BARRIER | COLLIDE_NO_PATH);
		rule.nObject = ENVTBLS_GetIntByName(pEdits, nRow, "Object", -1);
		rule.nObjMode = ENVTBLS_GetIntByName(pEdits, nRow, "ObjMode", 0);

		const char* szTrigger = ENVTBLS_GetStringByName(pEdits, nRow, "Trigger");
		rule.nTrigger = WORLDDYN_StringsEqual(szTrigger, "timer") ? TRIGGER_TIMER
			: WORLDDYN_StringsEqual(szTrigger, "weather") ? TRIGGER_WEATHER
			: WORLDDYN_StringsEqual(szTrigger, "quest") ? TRIGGER_QUEST : TRIGGER_ALWAYS;
		rule.nPeriod = ENVTBLS_GetIntByName(pEdits, nRow, "Period", 0);
		rule.nDuration = ENVTBLS_GetIntByName(pEdits, nRow, "Duration", 0);
		rule.nChance = WORLDDYN_Clamp(ENVTBLS_GetIntByName(pEdits, nRow, "Chance", 100), 0, 100);
		rule.nQuest = ENVTBLS_GetIntByName(pEdits, nRow, "Quest", -1);
		rule.nQuestFlag = ENVTBLS_GetIntByName(pEdits, nRow, "QuestFlag", 0);
		strncpy(rule.szMessage, ENVTBLS_GetStringByName(pEdits, nRow, "Message"), sizeof(rule.szMessage) - 1);

		if (rule.nTrigger == TRIGGER_TIMER && (rule.nPeriod <= 0 || rule.nDuration <= 0))
		{
			continue;
		}
		if (rule.nTrigger == TRIGGER_QUEST && rule.nQuest < 0)
		{
			continue;
		}
		gEditRules.push_back(rule);
	}
}

D2WorldGameStrc* WORLDDYN_GetGame(D2GameStrc* pGame, bool bCreate)
{
	std::lock_guard<std::mutex> lock(gWorldMutex);

	auto it = gWorldGames.find(pGame);
	if (it != gWorldGames.end())
	{
		return it->second;
	}
	if (!bCreate)
	{
		return nullptr;
	}

	D2WorldGameStrc* pWorld = new D2WorldGameStrc();
	SEED_InitLowSeed(&pWorld->pSeed, (int)(pGame->dwInitSeed * 2654435761u + 0x5EED));
	pWorld->edits.resize(gEditRules.size());
	for (size_t i = 0; i < gEditRules.size(); ++i)
	{
		const D2WorldEditRuleStrc* pRule = &gEditRules[i];
		if (pRule->nTrigger == TRIGGER_TIMER)
		{
			// The first roll comes somewhere within the first period, so that the edits of a game do not all roll together.
			pWorld->edits[i].nTimer = 1 + SEED_RollLimitedRandomNumber(&pWorld->pSeed, pRule->nPeriod);
		}
	}
	gWorldGames[pGame] = pWorld;
	return pWorld;
}

D2WorldClientStateStrc* WORLDDYN_GetClientState(D2WorldGameStrc* pWorld, uint32_t dwClientId)
{
	for (D2WorldClientStateStrc& client : pWorld->clients)
	{
		if (client.dwClientId == dwClientId)
		{
			return &client;
		}
	}

	D2WorldClientStateStrc client = {};
	client.dwClientId = dwClientId;
	client.nLevelId = -1;
	memset(client.pSent, 0xFF, sizeof(client.pSent));
	pWorld->clients.push_back(client);
	return &pWorld->clients.back();
}

// The rooms around pRoom (its own included), as the game keeps them.
int WORLDDYN_GetNearRooms(D2ActiveRoomStrc* pRoom, D2ActiveRoomStrc** ppRooms, int nMaxRooms)
{
	D2ActiveRoomStrc** ppAdjacent = nullptr;
	int nAdjacent = 0;
	DUNGEON_GetAdjacentRoomsListFromRoom(pRoom, &ppAdjacent, &nAdjacent);

	int nRooms = 0;
	ppRooms[nRooms++] = pRoom;
	for (int i = 0; i < nAdjacent && nRooms < nMaxRooms; ++i)
	{
		if (ppAdjacent[i] && ppAdjacent[i] != pRoom)
		{
			ppRooms[nRooms++] = ppAdjacent[i];
		}
	}
	return nRooms;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Map edits

// Looks for the edit's anchor near a player in its level.
void WORLDDYN_ResolveEdit(const D2WorldEditRuleStrc* pRule, D2WorldEditStateStrc* pEdit, D2ActiveRoomStrc* pPlayerRoom)
{
	int nAnchorX = 0;
	int nAnchorY = 0;
	bool bFound = false;

	if (pRule->nAnchor == ANCHOR_LEVEL)
	{
		const D2DrlgLevelStrc* pLevel = pPlayerRoom->pDrlgRoom ? pPlayerRoom->pDrlgRoom->pLevel : nullptr;
		if (pLevel)
		{
			nAnchorX = pLevel->nPosX * 5;
			nAnchorY = pLevel->nPosY * 5;
			bFound = true;
		}
	}
	else
	{
		const int nType = pRule->nAnchor == ANCHOR_WARP ? UNIT_TILE : UNIT_OBJECT;
		D2ActiveRoomStrc* pRooms[32];
		const int nRooms = WORLDDYN_GetNearRooms(pPlayerRoom, pRooms, 32);
		for (int i = 0; i < nRooms && !bFound; ++i)
		{
			if (DUNGEON_GetLevelIdFromRoom(pRooms[i]) != pRule->nLevelId)
			{
				continue;
			}
			for (D2UnitStrc* pUnit = pRooms[i]->pUnitFirst; pUnit; pUnit = pUnit->pRoomNext)
			{
				if (pUnit->dwUnitType == nType && (pRule->nAnchorId < 0 || (int)pUnit->dwClassId == pRule->nAnchorId))
				{
					nAnchorX = CLIENTS_GetUnitX(pUnit);
					nAnchorY = CLIENTS_GetUnitY(pUnit);
					bFound = true;
					break;
				}
			}
		}
	}

	if (bFound)
	{
		pEdit->bResolved = TRUE;
		pEdit->nX = nAnchorX + pRule->nOffsetX - pRule->nSizeX / 2;
		pEdit->nY = nAnchorY + pRule->nOffsetY - pRule->nSizeY / 2;
	}
}

// Applies (bOn) or undoes the edit's collision in the rooms that are loaded.
void WORLDDYN_ApplyCollision(D2GameStrc* pGame, const D2WorldEditRuleStrc* pRule, D2WorldEditStateStrc* pEdit, BOOL bOn)
{
	const uint8_t nAct = DRLG_GetActNoFromLevelId(pRule->nLevelId);
	D2DrlgActStrc* pAct = nAct < 5 ? pGame->pAct[nAct] : nullptr;
	if (!pAct)
	{
		return;
	}

	for (int y = 0; y < pRule->nSizeY; ++y)
	{
		for (int x = 0; x < pRule->nSizeX; ++x)
		{
			const int nCell = y * kMaxEditSize + x;
			const int nX = pEdit->nX + x;
			const int nY = pEdit->nY + y;
			D2ActiveRoomStrc* pRoom = DUNGEON_FindRoomBySubtileCoordinates(pAct, nX, nY);

			if (!bOn)
			{
				// An unloaded room comes back as the map made it, so there is nothing to undo there.
				if (pRoom && pEdit->pTaken[nCell] && pEdit->pChanged[nCell])
				{
					if (pRule->nAction == ACTION_BLOCK)
					{
						COLLISION_ResetMaskWithSizeXY(pRoom, nX, nY, 1, 1, pEdit->pChanged[nCell]);
					}
					else
					{
						COLLISION_SetMaskWithSizeXY(pRoom, nX, nY, 1, 1, pEdit->pChanged[nCell]);
					}
				}
				pEdit->pTaken[nCell] = 0;
				continue;
			}

			if (!pRoom || DUNGEON_GetLevelIdFromRoom(pRoom) != pRule->nLevelId)
			{
				continue;
			}

			if (!pEdit->pTaken[nCell])
			{
				// The bits this edit changes: only those the map does not already have (block) or has (open).
				const uint16_t nCurrent = COLLISION_CheckMaskWithSizeXY(pRoom, nX, nY, 1, 1, 0xFFFF);
				pEdit->pChanged[nCell] = pRule->nAction == ACTION_BLOCK ? (uint16_t)(pRule->nMask & ~nCurrent) : (uint16_t)(pRule->nMask & nCurrent);
				pEdit->pTaken[nCell] = 1;
			}

			if (pEdit->pChanged[nCell])
			{
				if (pRule->nAction == ACTION_BLOCK)
				{
					COLLISION_SetMaskWithSizeXY(pRoom, nX, nY, 1, 1, pEdit->pChanged[nCell]);
				}
				else
				{
					COLLISION_ResetMaskWithSizeXY(pRoom, nX, nY, 1, 1, pEdit->pChanged[nCell]);
				}
			}
		}
	}
	pEdit->bApplied = bOn;
}

void WORLDDYN_UpdateObject(D2GameStrc* pGame, const D2WorldEditRuleStrc* pRule, D2WorldEditStateStrc* pEdit)
{
	if (pRule->nObject < 0)
	{
		return;
	}

	D2UnitStrc* pObject = pEdit->bHasObject ? SUNIT_GetServerUnit(pGame, UNIT_OBJECT, pEdit->dwObjectGUID) : nullptr;
	if (pEdit->bActive)
	{
		if (pObject)
		{
			return;
		}

		const int nX = pEdit->nX + pRule->nSizeX / 2;
		const int nY = pEdit->nY + pRule->nSizeY / 2;
		const uint8_t nAct = DRLG_GetActNoFromLevelId(pRule->nLevelId);
		D2ActiveRoomStrc* pRoom = nAct < 5 && pGame->pAct[nAct] ? DUNGEON_FindRoomBySubtileCoordinates(pGame->pAct[nAct], nX, nY) : nullptr;
		if (!pRoom)
		{
			return;
		}

		pObject = SUNIT_AllocUnitData(UNIT_OBJECT, pRule->nObject, nX, nY, pGame, pRoom, 1, pRule->nObjMode, 0);
		pEdit->bHasObject = pObject != nullptr;
		pEdit->dwObjectGUID = pObject ? pObject->dwUnitId : 0;
		return;
	}

	if (!pEdit->bHasObject)
	{
		return;
	}
	if (pObject)
	{
		SUNIT_RemoveUnit(pGame, pObject);
		pEdit->bHasObject = FALSE;
	}
	else if (--pEdit->nObjectRemoveLeft <= 0)
	{
		pEdit->bHasObject = FALSE;
	}
}

void WORLDDYN_SendMessage(D2ClientStrc* pClient, const char* szMessage)
{
	D2GSPacketSrv26 packet = {};
	packet.nHeader = 0x26;
	packet.nMessageType = 4;		// a system line
	packet.nMessageColor = 4;		// gold
	strncpy(packet.szMessage, szMessage, sizeof(packet.szMessage) - 1);
	D2GAME_PACKETS_SendPacket0x26_ServerMessage_6FC3DDF0(pClient, &packet);
}

void WORLDDYN_SendEdit(D2ClientStrc* pClient, int nEdit, const D2WorldEditRuleStrc* pRule, const D2WorldEditStateStrc* pEdit, uint8_t nAction)
{
	D2GSPacketSrv2F packet = {};
	packet.nHeader = 0x2F;
	packet.nAction = nAction;
	packet.nEditId = (uint8_t)nEdit;
	packet.nLevelId = (uint16_t)pRule->nLevelId;
	packet.nX = (uint16_t)pEdit->nX;
	packet.nY = (uint16_t)pEdit->nY;
	packet.nSizeX = (uint8_t)pRule->nSizeX;
	packet.nSizeY = (uint8_t)pRule->nSizeY;
	packet.nMask = pRule->nMask;
	D2GAME_PACKETS_SendPacket_6FC3C710(pClient, &packet, sizeof(packet));
}

bool WORLDDYN_AnyPlayerHasQuestFlag(D2GameStrc* pGame, int nQuest, int nFlag)
{
	for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
	{
		D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
		D2PlayerDataStrc* pPlayerData = pPlayer ? UNITS_GetPlayerData(pPlayer) : nullptr;
		if (pPlayerData && pPlayerData->pQuestData[pGame->nDifficulty] && QUESTRECORD_GetQuestState(pPlayerData->pQuestData[pGame->nDifficulty], nQuest, nFlag))
		{
			return true;
		}
	}
	return false;
}

void WORLDDYN_UpdateEdits(D2GameStrc* pGame, D2WorldGameStrc* pWorld)
{
	for (size_t i = 0; i < gEditRules.size(); ++i)
	{
		const D2WorldEditRuleStrc* pRule = &gEditRules[i];
		D2WorldEditStateStrc* pEdit = &pWorld->edits[i];

		bool bActive = false;
		switch (pRule->nTrigger)
		{
		case TRIGGER_TIMER:
			if (pEdit->nActiveLeft > 0)
			{
				pEdit->nActiveLeft -= kEditInterval;
				bActive = pEdit->nActiveLeft > 0;
			}
			else if ((pEdit->nTimer -= kEditInterval) <= 0)
			{
				pEdit->nTimer = pRule->nPeriod;
				if ((int)SEED_RollLimitedRandomNumber(&pWorld->pSeed, 100) < pRule->nChance)
				{
					pEdit->nActiveLeft = pRule->nDuration;
					bActive = true;
				}
			}
			break;

		case TRIGGER_WEATHER:
			bActive = WEATHER_GetStormState(pGame, pRule->nLevelId) == 2;
			break;

		case TRIGGER_QUEST:
			pEdit->bQuestDone = pEdit->bQuestDone || WORLDDYN_AnyPlayerHasQuestFlag(pGame, pRule->nQuest, pRule->nQuestFlag);
			bActive = pEdit->bQuestDone != FALSE;
			break;

		default:
			bActive = true;
			break;
		}

		if (!pEdit->bResolved)
		{
			pEdit->bActive = bActive;
			continue;
		}

		const bool bBegins = bActive && !pEdit->bActive;
		pEdit->bActive = bActive;

		if (bActive)
		{
			// Every update, so that rooms that load later get the edit too; subtiles that already hold it change nothing.
			WORLDDYN_ApplyCollision(pGame, pRule, pEdit, TRUE);
		}
		else if (pEdit->bApplied)
		{
			WORLDDYN_ApplyCollision(pGame, pRule, pEdit, FALSE);
			pEdit->nObjectRemoveLeft = kObjectRemoveTimeout / kEditInterval;
		}
		WORLDDYN_UpdateObject(pGame, pRule, pEdit);

		if (bBegins && pRule->szMessage[0])
		{
			for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
			{
				D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
				D2ActiveRoomStrc* pRoom = pPlayer ? UNITS_GetRoom(pPlayer) : nullptr;
				if (pRoom && DUNGEON_GetLevelIdFromRoom(pRoom) == pRule->nLevelId)
				{
					WORLDDYN_SendMessage(pClient, pRule->szMessage);
				}
			}
		}
	}
}

// Finds unresolved anchors near the players and tells each client the edits of its level.
void WORLDDYN_UpdateClients(D2GameStrc* pGame, D2WorldGameStrc* pWorld)
{
	for (D2WorldClientStateStrc& client : pWorld->clients)
	{
		client.bSeen = FALSE;
	}

	for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
	{
		D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
		D2ActiveRoomStrc* pRoom = pPlayer ? UNITS_GetRoom(pPlayer) : nullptr;
		if (!pRoom)
		{
			continue;
		}

		D2WorldClientStateStrc* pClientState = WORLDDYN_GetClientState(pWorld, pClient->dwClientId);
		pClientState->bSeen = TRUE;

		const int nLevelId = DUNGEON_GetLevelIdFromRoom(pRoom);
		if (nLevelId != pClientState->nLevelId)
		{
			// The client keeps the edits of the level it left; a new level's are all sent afresh, the inactive ones too.
			pClientState->nLevelId = nLevelId;
			memset(pClientState->pSent, 0xFF, sizeof(pClientState->pSent));
		}

		for (size_t i = 0; i < gEditRules.size(); ++i)
		{
			const D2WorldEditRuleStrc* pRule = &gEditRules[i];
			D2WorldEditStateStrc* pEdit = &pWorld->edits[i];
			if (pRule->nLevelId != nLevelId)
			{
				continue;
			}

			if (!pEdit->bResolved)
			{
				WORLDDYN_ResolveEdit(pRule, pEdit, pRoom);
				if (!pEdit->bResolved)
				{
					continue;
				}
			}

			const uint8_t nAction = pEdit->bActive ? (uint8_t)pRule->nAction : (uint8_t)ACTION_NONE;
			if (pClientState->pSent[i] != nAction)
			{
				WORLDDYN_SendEdit(pClient, (int)i, pRule, pEdit, nAction);
				pClientState->pSent[i] = nAction;
			}
		}
	}

	for (size_t i = 0; i < pWorld->clients.size();)
	{
		if (!pWorld->clients[i].bSeen)
		{
			pWorld->clients.erase(pWorld->clients.begin() + i);
		}
		else
		{
			++i;
		}
	}
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Walk-in warps

const D2WalkInRuleStrc* WORLDDYN_GetWalkInRule(int nLevelId, int nWarp)
{
	for (const D2WalkInRuleStrc& rule : gWalkInRules)
	{
		if (rule.nLevelId == nLevelId && (rule.nWarp < 0 || rule.nWarp == nWarp))
		{
			return &rule;
		}
	}
	return nullptr;
}

void WORLDDYN_UpdateWalkIn(D2GameStrc* pGame, D2WorldGameStrc* pWorld)
{
	if (gWalkInRules.empty())
	{
		return;
	}

	for (D2ClientStrc* pClient = pGame->pClientList; pClient; pClient = pClient->pNext)
	{
		D2UnitStrc* pPlayer = CLIENTS_GetPlayerFromClient(pClient, 0);
		D2ActiveRoomStrc* pRoom = pPlayer ? UNITS_GetRoom(pPlayer) : nullptr;
		if (!pRoom)
		{
			continue;
		}

		D2WorldClientStateStrc* pClientState = WORLDDYN_GetClientState(pWorld, pClient->dwClientId);
		if (pClientState->dwPlayerGUID != pPlayer->dwUnitId)
		{
			// A new player unit (a new game, or after loading): not armed until it has walked clear of every box.
			pClientState->dwPlayerGUID = pPlayer->dwUnitId;
			pClientState->bArmed = FALSE;
		}

		if (pPlayer->dwAnimMode == PLRMODE_DEATH || pPlayer->dwAnimMode == PLRMODE_DEAD)
		{
			continue;
		}

		const int nPlayerX = CLIENTS_GetUnitX(pPlayer);
		const int nPlayerY = CLIENTS_GetUnitY(pPlayer);

		D2UnitStrc* pInside = nullptr;
		D2ActiveRoomStrc* pRooms[32];
		const int nRooms = WORLDDYN_GetNearRooms(pRoom, pRooms, 32);
		for (int i = 0; i < nRooms && !pInside; ++i)
		{
			const int nLevelId = DUNGEON_GetLevelIdFromRoom(pRooms[i]);
			for (D2UnitStrc* pTile = pRooms[i]->pUnitFirst; pTile; pTile = pTile->pRoomNext)
			{
				if (pTile->dwUnitType != UNIT_TILE)
				{
					continue;
				}

				const D2WalkInRuleStrc* pRule = WORLDDYN_GetWalkInRule(nLevelId, (int)pTile->dwClassId);
				const D2LvlWarpTxt* pWarp = pRule ? DUNGEON_GetLvlWarpTxtRecordFromRoomAndUnit(pRooms[i], pTile) : nullptr;
				if (!pWarp)
				{
					continue;
				}

				// The warp's selection box (lvlwarp.txt SelectX/Y/DX/DY, subtiles from the tile), grown by the rule's margin.
				const int nX0 = CLIENTS_GetUnitX(pTile) + (int)pWarp->dwSelectX - pRule->nMargin;
				const int nY0 = CLIENTS_GetUnitY(pTile) + (int)pWarp->dwSelectY - pRule->nMargin;
				const int nX1 = nX0 + (int)pWarp->dwSelectDX + 2 * pRule->nMargin;
				const int nY1 = nY0 + (int)pWarp->dwSelectDY + 2 * pRule->nMargin;
				if (nPlayerX >= nX0 && nPlayerX < nX1 && nPlayerY >= nY0 && nPlayerY < nY1)
				{
					pInside = pTile;
					break;
				}
			}
		}

		if (!pInside)
		{
			pClientState->bArmed = TRUE;
			continue;
		}

		if (pClientState->bArmed && !WORLDDYN_IsWarpBlocked(pGame, pInside))
		{
			pClientState->bArmed = FALSE;
			SUNIT_WarpPlayer(pGame, pPlayer, pInside);
		}
	}
}

}

void __fastcall WORLDDYN_Update(D2GameStrc* pGame)
{
	std::call_once(gWorldTablesOnce, WORLDDYN_LoadTables);

	if (gEditRules.empty() && gWalkInRules.empty())
	{
		return;
	}

	D2WorldGameStrc* pWorld = WORLDDYN_GetGame(pGame, true);
	if (pGame->dwGameFrame % kEditInterval == 0)
	{
		WORLDDYN_UpdateEdits(pGame, pWorld);
		WORLDDYN_UpdateClients(pGame, pWorld);
	}
	if (pGame->dwGameFrame % kWalkInInterval == 0)
	{
		WORLDDYN_UpdateWalkIn(pGame, pWorld);
	}
}

void __fastcall WORLDDYN_FreeGame(D2GameStrc* pGame)
{
	std::lock_guard<std::mutex> lock(gWorldMutex);

	auto it = gWorldGames.find(pGame);
	if (it != gWorldGames.end())
	{
		delete it->second;
		gWorldGames.erase(it);
	}
}

int __fastcall WORLDDYN_IsWarpBlocked(D2GameStrc* pGame, D2UnitStrc* pTile)
{
	D2WorldGameStrc* pWorld = pTile ? WORLDDYN_GetGame(pGame, false) : nullptr;
	if (!pWorld)
	{
		return FALSE;
	}

	const int nX = CLIENTS_GetUnitX(pTile);
	const int nY = CLIENTS_GetUnitY(pTile);
	for (size_t i = 0; i < gEditRules.size() && i < pWorld->edits.size(); ++i)
	{
		const D2WorldEditRuleStrc* pRule = &gEditRules[i];
		const D2WorldEditStateStrc* pEdit = &pWorld->edits[i];
		if (pRule->nAction == ACTION_BLOCK && pEdit->bActive && pEdit->bResolved
			&& nX >= pEdit->nX && nX < pEdit->nX + pRule->nSizeX && nY >= pEdit->nY && nY < pEdit->nY + pRule->nSizeY)
		{
			return TRUE;
		}
	}
	return FALSE;
}

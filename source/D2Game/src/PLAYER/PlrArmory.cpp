#include "PLAYER/PlrArmory.h"

#ifdef D2_ARMORY

#include <algorithm>
#include <iterator>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

#include <D2Inventory.h>
#include <D2Skills.h>
#include <D2States.h>
#include <D2StatList.h>
#include <D2DataTbls.h>
#include <Units/Units.h>

#include <D2Dungeon.h>
#include <D2Items.h>
#include <DataTbls/MonsterIds.h>
#include <DataTbls/SkillsIds.h>
#include <climits>

#include "GAME/Clients.h"
#include "GAME/SCmd.h"
#include "ITEMS/ItemMode.h"
#include "ITEMS/Items.h"
#include "OBJECTS/ObjMode.h"
#include "PLAYER/PlrMsg.h"
#include "PLAYER/Player.h"
#include "PLAYER/PlayerPets.h"
#include "PLAYER/PlayerStats.h"
#include "PLAYER/PlrTrade.h"
#include "SKILLS/Skills.h"
#include "PLAYER/PlrSave2.h"
#include "UNIT/SUnit.h"


// The armories, by client. D2ClientStrc keeps the original's layout (its size is checked statically), so the armory
// lives beside it, from the save file's read until the client leaves the game. Games may run on several threads.
static std::mutex gArmoryMutex;
static std::unordered_map<const D2ClientStrc*, std::unique_ptr<D2ArmoryStrc>> gArmories;

static void PLRARMORY_ResetSlot(D2ArmorySlotStrc* pSlot)
{
    memset(pSlot, 0, sizeof(*pSlot));
    pSlot->nLeftSkillId = -1;
    pSlot->nRightSkillId = -1;
    pSlot->nSwitchLeftSkillId = -1;
    pSlot->nSwitchRightSkillId = -1;
    for (D2ArmoryHotkeyStrc& tHotkey : pSlot->tHotkeys)
    {
        tHotkey.nSkillId = -1;
        tHotkey.nHand = 0;
    }
}

D2ArmoryStrc* __fastcall PLRARMORY_GetArmory(D2ClientStrc* pClient, int32_t bCreate)
{
    if (!pClient)
    {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(gArmoryMutex);
    auto it = gArmories.find(pClient);
    if (it != gArmories.end())
    {
        return it->second.get();
    }

    if (!bCreate)
    {
        return nullptr;
    }

    std::unique_ptr<D2ArmoryStrc> pArmory = std::make_unique<D2ArmoryStrc>();
    pArmory->dwNextItemId = 0;
    pArmory->dwLastLoadTick = 0;
    for (D2ArmorySlotStrc& tSlot : pArmory->tSlots)
    {
        PLRARMORY_ResetSlot(&tSlot);
    }

    D2ArmoryStrc* pResult = pArmory.get();
    gArmories.emplace(pClient, std::move(pArmory));
    return pResult;
}

void __fastcall PLRARMORY_FreeArmory(D2ClientStrc* pClient)
{
    std::lock_guard<std::mutex> lock(gArmoryMutex);
    gArmories.erase(pClient);
}

// Section layout: 'A' 'R', version, slot count, next item id (4 bytes), then slot count D2ArmorySlotStrc.
constexpr int32_t ARMORY_SECTION_HEADER_SIZE = 2 + 1 + 1 + 4;

int32_t __fastcall PLRARMORY_WriteSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd)
{
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 0);
    if (!pArmory)
    {
        // Nothing saved yet: no section, the save stays as the original game writes it.
        return 0;
    }

    const int32_t nSize = ARMORY_SECTION_HEADER_SIZE + ARMORY_SLOT_COUNT * sizeof(D2ArmorySlotStrc);
    uint8_t* pSection = *ppSection;
    if (pSection + nSize > pEnd)
    {
        return 1;
    }

    pSection[0] = 'A';
    pSection[1] = 'R';
    pSection[2] = ARMORY_SAVE_VERSION;
    pSection[3] = ARMORY_SLOT_COUNT;
    memcpy(&pSection[4], &pArmory->dwNextItemId, sizeof(uint32_t));
    memcpy(&pSection[ARMORY_SECTION_HEADER_SIZE], pArmory->tSlots, ARMORY_SLOT_COUNT * sizeof(D2ArmorySlotStrc));

    *ppSection = pSection + nSize;
    return 0;
}

void __fastcall PLRARMORY_ReadSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd)
{
    uint8_t* pSection = *ppSection;
    if (!pClient || pSection + ARMORY_SECTION_HEADER_SIZE > pEnd || pSection[0] != 'A' || pSection[1] != 'R')
    {
        return;
    }

    const uint8_t nVersion = pSection[2];
    const int32_t nSlotCount = pSection[3];
    const int32_t nSize = ARMORY_SECTION_HEADER_SIZE + nSlotCount * sizeof(D2ArmorySlotStrc);
    if (nVersion != ARMORY_SAVE_VERSION || pSection + nSize > pEnd)
    {
        return;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 1);
    memcpy(&pArmory->dwNextItemId, &pSection[4], sizeof(uint32_t));

    const uint8_t* pSlots = &pSection[ARMORY_SECTION_HEADER_SIZE];
    for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
    {
        D2ArmorySlotStrc* pSlot = &pArmory->tSlots[i];
        if (i >= nSlotCount)
        {
            PLRARMORY_ResetSlot(pSlot);
            continue;
        }

        memcpy(pSlot, &pSlots[i * sizeof(D2ArmorySlotStrc)], sizeof(D2ArmorySlotStrc));
        pSlot->szName[ARMORY_NAME_LENGTH - 1] = '\0';
        pSlot->bUsed = pSlot->bUsed ? 1 : 0;
    }

    *ppSection = pSection + nSize;
}


//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Persistent item ids

// The property list the item serializer saves: state 0, flag 0x40 (ITEMS_SerializeItemComplete).
static D2StatListStrc* PLRARMORY_GetItemPropertyList(D2UnitStrc* pItem, int32_t bCreate)
{
    D2StatListStrc* pStatList = STATLIST_GetStatListFromUnitStateOrFlag(pItem, STATE_NONE, 0x40);
    if (!pStatList && bCreate)
    {
        // As ITEMS_DecodeItemBitstreamComplete does for STAT_QUESTITEMDIFFICULTY.
        pStatList = STATLIST_AllocStatList(pItem->pMemoryPool, 0x40, 0, UNIT_ITEM, pItem->dwUnitId);
        D2COMMON_10475_PostStatToStatList(pItem, pStatList, 1);
    }

    return pStatList;
}

uint32_t __fastcall PLRARMORY_GetItemId(D2UnitStrc* pItem)
{
    if (!pItem || pItem->dwUnitType != UNIT_ITEM)
    {
        return 0;
    }

    D2StatListStrc* pStatList = PLRARMORY_GetItemPropertyList(pItem, 0);
    return pStatList ? (uint32_t)STATLIST_GetStatValue(pStatList, STAT_ARMORY_ITEMID, 0) : 0;
}

// The loadout's reference to an item: its armory id (given one if it has none), its start seed and its class.
// An id is never changed once given, even when another item of the character has the same one (a trade can bring it):
// other loadouts may refer to either item, and the seed and the class tell them apart (D2ArmoryItemRefStrc).
static D2ArmoryItemRefStrc PLRARMORY_RememberItem(D2ArmoryStrc* pArmory, D2UnitStrc* pPlayer, D2UnitStrc* pItem)
{
    D2ArmoryItemRefStrc tRef = {};
    tRef.nId = PLRARMORY_GetItemId(pItem);
    tRef.nSeed = (uint32_t)ITEMS_GetItemStartSeed(pItem);
    tRef.nClassId = (uint16_t)pItem->dwClassId;
    if (tRef.nId)
    {
        return tRef;
    }

    if (!pArmory->dwNextItemId)
    {
        // A different start for every character, so ids from two characters rarely meet when items are traded.
        const uint32_t nSeed = (GetTickCount() ^ pPlayer->dwUnitId ^ (uint32_t)(uintptr_t)pArmory) * 2654435761u;
        pArmory->dwNextItemId = (nSeed & 0x7FFF0000u) | 1u;
    }

    const uint32_t nId = pArmory->dwNextItemId;
    pArmory->dwNextItemId = (pArmory->dwNextItemId + 1) & 0x7FFFFFFFu;
    if (!pArmory->dwNextItemId)
    {
        pArmory->dwNextItemId = 1;
    }

    D2StatListStrc* pStatList = PLRARMORY_GetItemPropertyList(pItem, 1);
    if (!pStatList)
    {
        // No id: the location is remembered as empty.
        return D2ArmoryItemRefStrc{};
    }

    STATLIST_SetStat(pStatList, STAT_ARMORY_ITEMID, (int32_t)nId, 0);
    tRef.nId = nId;
    return tRef;
}

// Whether pItem is the item the reference remembers.
static bool PLRARMORY_IsItem(D2UnitStrc* pItem, const D2ArmoryItemRefStrc& tRef)
{
    return pItem && tRef.nId && tRef.nId != ARMORY_MERC_NOT_SAVED
        && PLRARMORY_GetItemId(pItem) == tRef.nId
        && pItem->dwClassId == tRef.nClassId
        && (uint32_t)ITEMS_GetItemStartSeed(pItem) == tRef.nSeed;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Save, rename, clear

static void PLRARMORY_CopyName(D2ArmorySlotStrc* pSlot, int32_t nSlot, const char* szName)
{
    int32_t nLength = 0;
    if (szName)
    {
        for (; nLength < ARMORY_NAME_LENGTH - 1 && szName[nLength]; ++nLength)
        {
            const char c = szName[nLength];
            pSlot->szName[nLength] = (c >= ' ' && c <= '~') ? c : '?';
        }
    }

    if (!nLength)
    {
        nLength = wsprintfA(pSlot->szName, "Loadout %d", nSlot + 1);
    }

    pSlot->szName[nLength] = '\0';
}

static D2ArmorySlotStrc* PLRARMORY_GetSlot(D2UnitStrc* pPlayer, int32_t nSlot, int32_t bCreate)
{
    if (nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT || !pPlayer || pPlayer->dwUnitType != UNIT_PLAYER)
    {
        return nullptr;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), bCreate);
    return pArmory ? &pArmory->tSlots[nSlot] : nullptr;
}

static int16_t PLRARMORY_GetSkillIdOrNone(D2SkillStrc* pSkill)
{
    return pSkill ? (int16_t)SKILLS_GetSkillIdFromSkill(pSkill, __FILE__, __LINE__) : -1;
}

D2ArmoryResult __fastcall PLRARMORY_SaveSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, const char* szName)
{
    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 1);
    if (!pSlot || !pPlayer->pInventory)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 1);

    D2ArmorySlotStrc tSlot = {};
    tSlot.bUsed = 1;
    PLRARMORY_CopyName(&tSlot, nSlot, szName);

    // Equipment. A two-handed weapon answers for both hands: it is remembered in the right one only.
    for (int32_t i = 0; i < ARMORY_PLAYER_LOCS; ++i)
    {
        const int32_t nBodyLoc = BODYLOC_HEAD + i;
        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
        if ((nBodyLoc == BODYLOC_LARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_RARM))
            || (nBodyLoc == BODYLOC_SWLARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_SWRARM)))
        {
            pItem = nullptr;
        }

        tSlot.tPlayerItems[i] = pItem ? PLRARMORY_RememberItem(pArmory, pPlayer, pItem) : D2ArmoryItemRefStrc{};
    }

    constexpr int32_t nMercBodyLocs[ARMORY_MERC_LOCS] = { BODYLOC_HEAD, BODYLOC_TORSO, BODYLOC_RARM, BODYLOC_LARM };
    D2UnitStrc* pMerc = PLAYERPETS_GetFirstPetByType(pGame, pPlayer, 7, 0);
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        if (!pMerc || !pMerc->pInventory)
        {
            tSlot.tMercItems[i].nId = ARMORY_MERC_NOT_SAVED;
            continue;
        }

        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nMercBodyLocs[i]);
        if (nMercBodyLocs[i] == BODYLOC_LARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, BODYLOC_RARM))
        {
            pItem = nullptr;
        }

        tSlot.tMercItems[i] = pItem ? PLRARMORY_RememberItem(pArmory, pPlayer, pItem) : D2ArmoryItemRefStrc{};
    }

    // Stat points: what the base value holds above the class's starting value.
    D2CharStatsTxt* pCharStatsTxtRecord = PLRSAVE2_GetCharStatsTxtRecord(pPlayer->dwClassId);
    if (!pCharStatsTxtRecord)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    const int32_t nStatIds[ARMORY_STAT_COUNT] = { STAT_STRENGTH, STAT_DEXTERITY, STAT_VITALITY, STAT_ENERGY };
    const int32_t nStatBases[ARMORY_STAT_COUNT] = { pCharStatsTxtRecord->nStr, pCharStatsTxtRecord->nDex, pCharStatsTxtRecord->nVit, pCharStatsTxtRecord->nInt };
    for (int32_t i = 0; i < ARMORY_STAT_COUNT; ++i)
    {
        const int32_t nSpent = STATLIST_GetUnitBaseStat(pPlayer, nStatIds[i], 0) - nStatBases[i];
        tSlot.nStatPoints[i] = (uint16_t)std::max(0, nSpent);
    }

    // Hard skill levels, as PLRSAVE2_CreateSaveFile writes them.
    const int32_t nClassId = pPlayer->dwClassId;
    const int32_t nSkillCount = std::min(SKILLS_GetPlayerSkillCount(nClassId), ARMORY_SKILL_COUNT);
    for (int32_t i = 0; i < nSkillCount; ++i)
    {
        D2SkillStrc* pSkill = SKILLS_GetSkillById(pPlayer, SKILLS_GetClassSkillId(nClassId, i), -1);
        tSlot.nSkillPoints[i] = pSkill ? (uint8_t)SKILLS_GetSkillLevel(pPlayer, pSkill, 0) : 0;
    }

    // Bindings.
    tSlot.nLeftSkillId = PLRARMORY_GetSkillIdOrNone(UNITS_GetLeftSkill(pPlayer));
    tSlot.nRightSkillId = PLRARMORY_GetSkillIdOrNone(UNITS_GetRightSkill(pPlayer));

    int32_t nSwitchSkillId = -1;
    int32_t nSwitchOwnerGUID = -1;
    UNITS_GetSwitchLeftSkillData(pPlayer, &nSwitchSkillId, &nSwitchOwnerGUID);
    tSlot.nSwitchLeftSkillId = (int16_t)nSwitchSkillId;
    UNITS_GetSwitchRightSkillData(pPlayer, &nSwitchSkillId, &nSwitchOwnerGUID);
    tSlot.nSwitchRightSkillId = (int16_t)nSwitchSkillId;

    for (int32_t i = 0; i < ARMORY_HOTKEY_COUNT; ++i)
    {
        int32_t nSkillId = -1;
        int32_t nHand = 0;
        int32_t nItemGUID = -1;
        CLIENTS_GetSkillHotKey(pClient, i, &nSkillId, &nHand, &nItemGUID);
        tSlot.tHotkeys[i].nSkillId = (int16_t)nSkillId;
        tSlot.tHotkeys[i].nHand = nHand ? 1 : 0;
    }

    *pSlot = tSlot;
    return ARMORY_RESULT_OK;
}

D2ArmoryResult __fastcall PLRARMORY_RenameSlot(D2UnitStrc* pPlayer, int32_t nSlot, const char* szName)
{
    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0);
    if (!pSlot)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    if (!pSlot->bUsed)
    {
        return ARMORY_RESULT_EMPTY_SLOT;
    }

    PLRARMORY_CopyName(pSlot, nSlot, szName);
    return ARMORY_RESULT_OK;
}

D2ArmoryResult __fastcall PLRARMORY_ClearSlot(D2UnitStrc* pPlayer, int32_t nSlot)
{
    if (nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0);
    if (pSlot)
    {
        PLRARMORY_ResetSlot(pSlot);
    }

    return ARMORY_RESULT_OK;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Load: stat and skill points

static D2SkillsTxt* PLRARMORY_GetSkillsTxtRecord(int32_t nSkillId)
{
    if (nSkillId < 0 || nSkillId >= sgptDataTables->nSkillsTxtRecordCount)
    {
        return nullptr;
    }

    return &sgptDataTables->pSkillsTxt[nSkillId];
}

static int32_t PLRARMORY_GetHardSkillLevel(D2UnitStrc* pPlayer, int32_t nSkillId)
{
    D2SkillStrc* pSkill = SKILLS_GetSkillById(pPlayer, nSkillId, -1);
    return pSkill ? SKILLS_GetSkillLevel(pPlayer, pSkill, 0) : 0;
}

// Skill points a level of the skill costs, as SKILLS_TryIncreaseSkillLevel charges them (1 in the 1.10 data).
static int32_t PLRARMORY_GetSkillPointCost(D2UnitStrc* pPlayer, int32_t nSkillId, int32_t nLevel)
{
    D2SkillsTxt* pSkillsTxtRecord = PLRARMORY_GetSkillsTxtRecord(nSkillId);
    if (!pSkillsTxtRecord || pSkillsTxtRecord->dwSkPoints == (uint32_t)-1)
    {
        return 1;
    }

    return std::max(0, SKILLS_EvaluateSkillFormula(pPlayer, pSkillsTxtRecord->dwSkPoints, nSkillId, nLevel));
}

// Put Strength, Dexterity, Vitality and Energy back to the class's starting values and every point in STAT_STATPTS.
// Life, mana and stamina lose what PLAYERSTATS_SpendStatPoint gave for the points. Level and quest points alike come
// back, without reading the quest flags: they were either spent in these four or are still in STAT_STATPTS.
static void PLRARMORY_ResetStatPoints(D2UnitStrc* pPlayer, D2CharStatsTxt* pCharStatsTxtRecord)
{
    const int32_t nStatIds[ARMORY_STAT_COUNT] = { STAT_STRENGTH, STAT_DEXTERITY, STAT_VITALITY, STAT_ENERGY };
    const int32_t nStatBases[ARMORY_STAT_COUNT] = { pCharStatsTxtRecord->nStr, pCharStatsTxtRecord->nDex, pCharStatsTxtRecord->nVit, pCharStatsTxtRecord->nInt };

    int32_t nRefund = 0;
    for (int32_t i = 0; i < ARMORY_STAT_COUNT; ++i)
    {
        const int32_t nSpent = STATLIST_GetUnitBaseStat(pPlayer, nStatIds[i], 0) - nStatBases[i];
        if (nSpent <= 0)
        {
            continue;
        }

        STATLIST_SetUnitStat(pPlayer, nStatIds[i], nStatBases[i], 0);
        nRefund += nSpent;

        if (nStatIds[i] == STAT_VITALITY)
        {
            STATLIST_AddUnitStat(pPlayer, STAT_MAXHP, -nSpent * (pCharStatsTxtRecord->nLifePerVitality << 6), 0);
            STATLIST_AddUnitStat(pPlayer, STAT_MAXSTAMINA, -nSpent * (pCharStatsTxtRecord->nStaminaPerVitality << 6), 0);
        }
        else if (nStatIds[i] == STAT_ENERGY)
        {
            STATLIST_AddUnitStat(pPlayer, STAT_MAXMANA, -nSpent * (pCharStatsTxtRecord->nManaPerMagic << 6), 0);
        }
    }

    STATLIST_AddUnitStat(pPlayer, STAT_STATPTS, nRefund, 0);
}

// Spend the slot's stat points through PLAYERSTATS_SpendStatPoint, as the client's 0x3A does. Returns what could not be spent.
static int32_t PLRARMORY_SpendStatPoints(D2UnitStrc* pPlayer, const D2ArmorySlotStrc* pSlot)
{
    const int32_t nStatIds[ARMORY_STAT_COUNT] = { STAT_STRENGTH, STAT_DEXTERITY, STAT_VITALITY, STAT_ENERGY };

    int32_t nMissing = 0;
    for (int32_t i = 0; i < ARMORY_STAT_COUNT; ++i)
    {
        for (int32_t nPoint = 0; nPoint < pSlot->nStatPoints[i]; ++nPoint)
        {
            if (!PLAYERSTATS_SpendStatPoint(pPlayer, nStatIds[i]))
            {
                nMissing += pSlot->nStatPoints[i] - nPoint;
                break;
            }
        }
    }

    return nMissing;
}

// Put every class skill back to hard level 0 and every point in STAT_SKILLPTS. The skills stay in the skill list at
// level 0 (as a skill only given by items is), so selected skills and +skill items keep finding them.
static void PLRARMORY_ResetSkillPoints(D2UnitStrc* pPlayer, D2ClientStrc* pClient)
{
    const int32_t nClassId = pPlayer->dwClassId;
    const int32_t nSkillCount = SKILLS_GetPlayerSkillCount(nClassId);

    int32_t nRefund = 0;
    for (int32_t i = 0; i < nSkillCount; ++i)
    {
        const int32_t nSkillId = SKILLS_GetClassSkillId(nClassId, i);
        const int32_t nLevel = PLRARMORY_GetHardSkillLevel(pPlayer, nSkillId);
        if (nLevel <= 0)
        {
            continue;
        }

        for (int32_t nPreviousLevel = 0; nPreviousLevel < nLevel; ++nPreviousLevel)
        {
            nRefund += PLRARMORY_GetSkillPointCost(pPlayer, nSkillId, nPreviousLevel);
        }

        SKILLS_AssignSkill(pPlayer, nSkillId, 0, 0, __FILE__, __LINE__);

        const int16_t nPassiveState = SKILLS_GetPassiveState(nSkillId);
        if (nPassiveState)
        {
            STATES_ToggleState(pPlayer, nPassiveState, 0);
        }

        D2GAME_PACKETS_SendPacket0x21_UpdateSkills_6FC3DB50(pClient, pPlayer, (WORD)nSkillId, 0, 0);
    }

    STATLIST_AddUnitStat(pPlayer, STAT_SKILLPTS, nRefund, 0);
}

// Raise the class skills to the slot's levels a point at a time, with the checks of the client's 0x3B (class skill,
// required skills, required level, max level). Passes repeat until nothing moves, so prerequisites come first whatever
// their order in the class list. Returns the points the slot asked for and could not get.
static int32_t PLRARMORY_SpendSkillPoints(D2UnitStrc* pPlayer, const D2ArmorySlotStrc* pSlot)
{
    const int32_t nClassId = pPlayer->dwClassId;
    const int32_t nSkillCount = std::min(SKILLS_GetPlayerSkillCount(nClassId), ARMORY_SKILL_COUNT);

    int32_t bProgress = 1;
    while (bProgress)
    {
        bProgress = 0;
        for (int32_t i = 0; i < nSkillCount; ++i)
        {
            const int32_t nSkillId = SKILLS_GetClassSkillId(nClassId, i);
            D2SkillsTxt* pSkillsTxtRecord = PLRARMORY_GetSkillsTxtRecord(nSkillId);
            if (!pSkillsTxtRecord)
            {
                continue;
            }

            const int32_t nMaxLevel = pSkillsTxtRecord->wMaxLvl > 0 ? pSkillsTxtRecord->wMaxLvl : 20;
            const int32_t nTarget = std::min<int32_t>(pSlot->nSkillPoints[i], nMaxLevel);
            if (PLRARMORY_GetHardSkillLevel(pPlayer, nSkillId) >= nTarget)
            {
                continue;
            }

            if (!D2GAME_CheckSkillIfUnitsClassSkill_6FD11B50(pPlayer, nSkillId) || !SKILLS_CheckRequiredSkills(pPlayer, nSkillId) || !SKILLS_CheckRequiredAttributes(pPlayer, nSkillId))
            {
                continue;
            }

            if (SKILLS_TryIncreaseSkillLevel(pPlayer, nSkillId))
            {
                bProgress = 1;
            }
        }
    }

    int32_t nMissing = 0;
    for (int32_t i = 0; i < nSkillCount; ++i)
    {
        nMissing += std::max(0, pSlot->nSkillPoints[i] - PLRARMORY_GetHardSkillLevel(pPlayer, SKILLS_GetClassSkillId(nClassId, i)));
    }

    SKILLS_RefreshPassiveSkills(pPlayer);
    return nMissing;
}

// Current life, mana and stamina no higher than their new maximum, and life above 0 for a living character.
static void PLRARMORY_ClampVitals(D2UnitStrc* pPlayer)
{
    const int32_t nMaxHp = STATLIST_GetMaxLifeFromUnit(pPlayer);
    const int32_t nHp = STATLIST_UnitGetStatValue(pPlayer, STAT_HITPOINTS, 0);
    STATLIST_SetUnitStat(pPlayer, STAT_HITPOINTS, std::max(std::min(nHp, nMaxHp), std::min(nMaxHp, 256)), 0);

    const int32_t nMaxMana = STATLIST_GetMaxManaFromUnit(pPlayer);
    if (STATLIST_UnitGetStatValue(pPlayer, STAT_MANA, 0) > nMaxMana)
    {
        STATLIST_SetUnitStat(pPlayer, STAT_MANA, nMaxMana, 0);
    }

    const int32_t nMaxStamina = STATLIST_GetMaxStaminaFromUnit(pPlayer);
    if (STATLIST_UnitGetStatValue(pPlayer, STAT_STAMINA, 0) > nMaxStamina)
    {
        STATLIST_SetUnitStat(pPlayer, STAT_STAMINA, nMaxStamina, 0);
    }
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Load: equipment

constexpr uint8_t gnArmoryMercBodyLocs[ARMORY_MERC_LOCS] = { BODYLOC_HEAD, BODYLOC_TORSO, BODYLOC_RARM, BODYLOC_LARM };

// The remembered item among the player's items (body, inventory, cube, stash) or the mercenary's, and its owner.
static D2UnitStrc* PLRARMORY_FindItem(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryItemRefStrc& tRef, D2UnitStrc** ppOwner)
{
    *ppOwner = nullptr;
    if (!tRef.nId || tRef.nId == ARMORY_MERC_NOT_SAVED)
    {
        return nullptr;
    }

    D2UnitStrc* aOwners[2] = { pPlayer, PLAYERPETS_GetFirstPetByType(pGame, pPlayer, 7, 0) };
    for (D2UnitStrc* pOwner : aOwners)
    {
        if (!pOwner || !pOwner->pInventory)
        {
            continue;
        }

        for (D2UnitStrc* pEntry = INVENTORY_GetFirstItem(pOwner->pInventory); pEntry; pEntry = INVENTORY_GetNextItem(pEntry))
        {
            D2UnitStrc* pItem = INVENTORY_UnitIsItem(pEntry);
            if (pItem && (pItem->dwAnimMode == IMODE_STORED || pItem->dwAnimMode == IMODE_EQUIP) && PLRARMORY_IsItem(pItem, tRef))
            {
                *ppOwner = pOwner;
                return pItem;
            }
        }
    }

    return nullptr;
}

// Put the item on the player's cursor into the stash, else the inventory. False when neither has room.
static int32_t PLRARMORY_StoreCursorItem(D2GameStrc* pGame, D2UnitStrc* pPlayer)
{
    D2UnitStrc* pItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
    if (!pItem)
    {
        return 1;
    }

    return ITEMMODE_PlaceItemAtFreeInventoryPosition(pGame, pPlayer, pItem, 0, INVPAGE_STASH, __FILE__, __LINE__)
        || ITEMMODE_PlaceItemAtFreeInventoryPosition(pGame, pPlayer, pItem, 0, INVPAGE_INVENTORY, __FILE__, __LINE__);
}

// Take a stored item (inventory, cube or stash) to the player's cursor. ITEMMODE_RemoveStoredItem with nUpdateMode 1,
// without its check that the stash or cube is open: the armory moves items the player does not hold in a window.
static int32_t PLRARMORY_TakeStoredItemToCursor(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pItem)
{
    D2InventoryStrc* pInventory = pPlayer->pInventory;
    if (INVENTORY_GetCursorItem(pInventory) || pItem->dwAnimMode != IMODE_STORED)
    {
        return 0;
    }

    if (INVENTORY_RemoveItemFromInventory(pInventory, pItem) != pItem)
    {
        return 0;
    }

    D2GAME_ITEMS_UpdateTransferredProperties_6FC424E0(pGame, pItem, pPlayer, 0, 1);
    if (ITEMS_IsCharmUsable(pItem, pPlayer))
    {
        D2GAME_ITEMS_UpdateInventoryItems_6FC44A90(pGame, pPlayer, 0);
        UNITS_RefreshInventory(pPlayer, 1);
    }

    ITEMMODE_UpdateBookScrollSkillQuantity(pPlayer, pItem, 0);

    ITEMS_SetItemCell(pItem, ITEMS_GetInvPage(pItem));
    ITEMS_SetInvPage(pItem, INVPAGE_NULL);
    INVENTORY_SetCursorItem(pInventory, pItem);
    UNITS_ChangeAnimMode(pItem, IMODE_ONCURSOR);
    ITEMS_SetItemCMDFlag(pItem, 4, 1);
    INVENTORY_AddItemToCommandQueue(pInventory, pItem);
    UNITS_RefreshInventory(pPlayer, 1);
    return 1;
}

// Take what the player wears at nBodyLoc off (to the cursor), then into the stash or the inventory. When there is no
// room, it goes back where it was and the function fails.
static int32_t PLRARMORY_UnequipPlayerItem(D2GameStrc* pGame, D2UnitStrc* pPlayer, uint8_t nBodyLoc)
{
    D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
    if (!pItem)
    {
        return 1;
    }

    int32_t nItemStatus = 0;
    if (!ITEMMODE_UnequipBodyItem(pGame, pPlayer, nBodyLoc, 0, &nItemStatus))
    {
        return 0;
    }

    if (PLRARMORY_StoreCursorItem(pGame, pPlayer))
    {
        return 1;
    }

    D2UnitStrc* pCursorItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
    if (pCursorItem)
    {
        ITEMMODE_EquipCursorItem(pGame, pPlayer, pCursorItem->dwUnitId, nBodyLoc, 1, &nItemStatus);
    }

    return 0;
}

// As packet 0x61's pick-up branch: the mercenary's item at nBodyLoc becomes a copy on the player's cursor.
static D2UnitStrc* PLRARMORY_TakeMercItemToCursor(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, uint8_t nBodyLoc)
{
    if (INVENTORY_GetCursorItem(pPlayer->pInventory))
    {
        return nullptr;
    }

    D2UnitStrc* pEquippedItem = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nBodyLoc);
    if (!pEquippedItem || pEquippedItem->dwAnimMode != IMODE_EQUIP || INVENTORY_RemoveItemFromInventory(pMerc->pInventory, pEquippedItem) != pEquippedItem)
    {
        return nullptr;
    }

    D2GAME_ITEMS_UpdateTransferredProperties_6FC424E0(pGame, pEquippedItem, pMerc, 0, 0);
    ITEMS_SetItemCMDFlag(pEquippedItem, 16, 1);
    INVENTORY_AddItemToCommandQueue(pMerc->pInventory, pEquippedItem);
    UNITS_RefreshInventory(pMerc, 1);
    D2UnitStrc* pCursorItem = ITEMS_Duplicate(pGame, pEquippedItem, pPlayer, 1);
    INVENTORY_SetCursorItem(pPlayer->pInventory, pCursorItem);
    ITEMMODE_MarkItemOnCursor(pGame, pPlayer, pCursorItem);
    ITEMS_SetItemFlag(pEquippedItem, IFLAG_QUANTITY, 1);
    D2GAME_ITEMS_UpdateInventoryItems_6FC45050(pGame, pMerc, 0, 0);
    return pCursorItem;
}

// What packet 0x61 lets a mercenary wear, and its requirements.
static int32_t PLRARMORY_CanMercEquip(D2UnitStrc* pMerc, D2UnitStrc* pItem)
{
    if (ITEMS_IsQuestItem(pItem) || !ITEMS_CheckItemFlag(pItem, IFLAG_IDENTIFIED, __LINE__, __FILE__) || ITEMS_CheckItemFlag(pItem, IFLAG_BROKEN, __LINE__, __FILE__))
    {
        return 0;
    }

    int32_t bCanBeEquipped = 0;
    if (ITEMS_CheckItemTypeId(pItem, ITEMTYPE_ARMOR) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_HELM))
    {
        bCanBeEquipped = 1;
    }
    else
    {
        switch (pMerc->dwClassId)
        {
        case MONSTER_ROGUEHIRE:
            bCanBeEquipped = ITEMS_CheckItemTypeId(pItem, ITEMTYPE_BOW);
            break;
        case MONSTER_ACT2HIRE:
            bCanBeEquipped = ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SPEAR) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_POLEARM);
            break;
        case MONSTER_ACT3HIRE:
            bCanBeEquipped = ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SHIELD) || (ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SWORD) && !ITEMS_CheckWeaponIfTwoHanded(pItem));
            break;
        case MONSTER_ACT5HIRE1:
            bCanBeEquipped = (ITEMS_CheckItemTypeId(pItem, ITEMTYPE_AXE) && !ITEMS_CheckWeaponIfTwoHanded(pItem)) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_PRIMAL_HELM);
            break;
        case MONSTER_ACT5HIRE2:
            bCanBeEquipped = ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SWORD) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_PRIMAL_HELM);
            break;
        default:
            break;
        }
    }

    return bCanBeEquipped && ITEMS_CheckRequirements(pItem, pMerc, 0, nullptr, nullptr, nullptr);
}

// Take the mercenary's item at nBodyLoc off, into the player's stash or inventory. When there is no room it goes back.
static int32_t PLRARMORY_UnequipMercItem(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, uint8_t nBodyLoc)
{
    D2UnitStrc* pCursorItem = PLRARMORY_TakeMercItemToCursor(pGame, pPlayer, pMerc, nBodyLoc);
    if (!pCursorItem)
    {
        return INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nBodyLoc) == nullptr;
    }

    if (PLRARMORY_StoreCursorItem(pGame, pPlayer))
    {
        return 1;
    }

    D2GAME_MERCS_EquipItem_6FC88D10(pGame, pPlayer, pMerc, pCursorItem);
    return 0;
}

// Every item worn at the locations goes to the stash or the inventory, the loadout's own included (they are equipped
// again by PLRARMORY_EquipPlayerLocations).
// Locations nFirst..nLast of the player, against the loadout's ids for nFirstTarget.. (the switch set is handled
// swapped into the hands).
static void PLRARMORY_UnequipPlayerLocations(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryItemRefStrc* pTargets, uint8_t nFirst, uint8_t nLast, uint8_t* pStatus)
{
    for (uint8_t nBodyLoc = nFirst; nBodyLoc <= nLast; ++nBodyLoc)
    {
        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
        if (!pItem)
        {
            continue;
        }

        // A two-handed weapon is seen from both hands; it belongs to the right one.
        if (nBodyLoc == BODYLOC_LARM && pItem == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_RARM))
        {
            continue;
        }

        // The loadout's own item comes off too and is equipped again below, so everything it does on equip (auras,
        // skills, sets) starts afresh after the respec. Without room for it, it simply stays where the loadout wants it.
        const bool bWanted = PLRARMORY_IsItem(pItem, pTargets[nBodyLoc - nFirst]);
        if (!PLRARMORY_UnequipPlayerItem(pGame, pPlayer, nBodyLoc) && !bWanted)
        {
            pStatus[nBodyLoc - nFirst] = ARMORY_LOC_NO_ROOM;
        }
    }
}

// Equip the loadout's items at locations nFirst..nLast that are still empty. The items are found wherever the player
// keeps them; one the mercenary wears was moved to the player's stash by PLRARMORY_UnequipMerc first.
static void PLRARMORY_EquipPlayerLocations(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryItemRefStrc* pTargets, uint8_t nFirst, uint8_t nLast, uint8_t* pStatus)
{
    for (uint8_t nBodyLoc = nFirst; nBodyLoc <= nLast; ++nBodyLoc)
    {
        const D2ArmoryItemRefStrc& tTarget = pTargets[nBodyLoc - nFirst];
        if (!tTarget.nId || pStatus[nBodyLoc - nFirst] != ARMORY_LOC_OK)
        {
            continue;
        }

        D2UnitStrc* pCurrent = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
        if (PLRARMORY_IsItem(pCurrent, tTarget))
        {
            continue;
        }

        D2UnitStrc* pOwner = nullptr;
        D2UnitStrc* pItem = PLRARMORY_FindItem(pGame, pPlayer, tTarget, &pOwner);
        if (pItem && pOwner == pPlayer && pItem->dwAnimMode == IMODE_EQUIP)
        {
            // Worn at another location of the player (the other ring, the other weapon set): free it first.
            const uint8_t nOtherBodyLoc = ITEMS_GetBodyLocation(pItem);
            if (!PLRARMORY_UnequipPlayerItem(pGame, pPlayer, nOtherBodyLoc))
            {
                pStatus[nBodyLoc - nFirst] = ARMORY_LOC_NO_ROOM;
                continue;
            }

            pItem = PLRARMORY_FindItem(pGame, pPlayer, tTarget, &pOwner);
        }

        if (!pItem || pOwner != pPlayer || pItem->dwAnimMode != IMODE_STORED)
        {
            pStatus[nBodyLoc - nFirst] = ARMORY_LOC_MISSING;
            continue;
        }

        // ITEMMODE_EquipStoredItem asserts and exits when the item cannot go there: check body location, hands and
        // requirements first, as ITEMMODE_EquipCursorItem does.
        if (D2Common_10299(pPlayer, nBodyLoc, pItem, 0) != 1 || !ITEMMODE_EquipStoredItem(pGame, pPlayer, pItem->dwUnitId, nBodyLoc))
        {
            pStatus[nBodyLoc - nFirst] = ARMORY_LOC_REQUIREMENTS;
        }
    }
}

static void PLRARMORY_UnequipMerc(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, const D2ArmorySlotStrc* pSlot, uint8_t* pStatus)
{
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        const D2ArmoryItemRefStrc& tTarget = pSlot->tMercItems[i];
        if (tTarget.nId == ARMORY_MERC_NOT_SAVED)
        {
            continue;
        }

        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, gnArmoryMercBodyLocs[i]);
        if (!pItem || (gnArmoryMercBodyLocs[i] == BODYLOC_LARM && pItem == INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, BODYLOC_RARM)))
        {
            continue;
        }

        // As for the player: the loadout's own item comes off as well and is equipped again. Tested first: a failed
        // unequip puts a copy back on the mercenary (D2GAME_MERCS_EquipItem_6FC88D10), and pItem is gone.
        const bool bWanted = PLRARMORY_IsItem(pItem, tTarget);
        if (!PLRARMORY_UnequipMercItem(pGame, pPlayer, pMerc, gnArmoryMercBodyLocs[i]) && !bWanted)
        {
            pStatus[i] = ARMORY_LOC_NO_ROOM;
        }
    }
}

static void PLRARMORY_EquipMerc(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, const D2ArmorySlotStrc* pSlot, uint8_t* pStatus)
{
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        const D2ArmoryItemRefStrc& tTarget = pSlot->tMercItems[i];
        if (!tTarget.nId || tTarget.nId == ARMORY_MERC_NOT_SAVED || pStatus[i] != ARMORY_LOC_OK)
        {
            continue;
        }

        D2UnitStrc* pCurrent = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, gnArmoryMercBodyLocs[i]);
        if (PLRARMORY_IsItem(pCurrent, tTarget))
        {
            continue;
        }

        D2UnitStrc* pOwner = nullptr;
        D2UnitStrc* pItem = PLRARMORY_FindItem(pGame, pPlayer, tTarget, &pOwner);
        if (pItem && pOwner == pPlayer && pItem->dwAnimMode == IMODE_EQUIP)
        {
            // The player wears it (the player's equipment was set first): the loadout gives it to the mercenary.
            if (!PLRARMORY_UnequipPlayerItem(pGame, pPlayer, ITEMS_GetBodyLocation(pItem)))
            {
                pStatus[i] = ARMORY_LOC_NO_ROOM;
                continue;
            }

            pItem = PLRARMORY_FindItem(pGame, pPlayer, tTarget, &pOwner);
        }

        if (!pItem || pOwner != pPlayer || pItem->dwAnimMode != IMODE_STORED)
        {
            pStatus[i] = ARMORY_LOC_MISSING;
            continue;
        }

        if (!PLRARMORY_CanMercEquip(pMerc, pItem))
        {
            pStatus[i] = ARMORY_LOC_REQUIREMENTS;
            continue;
        }

        if (!PLRARMORY_TakeStoredItemToCursor(pGame, pPlayer, pItem))
        {
            pStatus[i] = ARMORY_LOC_MISSING;
            continue;
        }

        // Copies the item onto the mercenary and takes it off the player's cursor; what the mercenary wore there
        // comes back to the cursor.
        if (!D2GAME_MERCS_EquipItem_6FC88D10(pGame, pPlayer, pMerc, pItem))
        {
            pStatus[i] = ARMORY_LOC_REQUIREMENTS;
        }

        if (!PLRARMORY_StoreCursorItem(pGame, pPlayer))
        {
            // Nowhere to put what came back: the mercenary keeps the loadout's item, the other one stays on the
            // cursor, where the player can place it.
            pStatus[i] = ARMORY_LOC_NO_ROOM;
        }
    }
}

// Selected skills and hotkeys, for the skills the character has now.
static void PLRARMORY_ApplyBindings(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ClientStrc* pClient, const D2ArmorySlotStrc* pSlot)
{
    auto HasSkill = [pPlayer](int32_t nSkillId) {
        if (nSkillId < 0 || nSkillId >= sgptDataTables->nSkillsTxtRecordCount)
        {
            return false;
        }

        D2SkillStrc* pSkill = SKILLS_GetSkillById(pPlayer, nSkillId, -1);
        return pSkill && SKILLS_GetSkillLevel(pPlayer, pSkill, 1) > 0;
    };

    // As packet 0x3C.
    if (HasSkill(pSlot->nLeftSkillId))
    {
        D2GAME_AssignSkill_6FD13800(pPlayer, 1, pSlot->nLeftSkillId, -1);
        UNITS_InitLeftSkill(pPlayer);
    }

    if (HasSkill(pSlot->nRightSkillId))
    {
        D2GAME_AssignSkill_6FD13800(pPlayer, 0, pSlot->nRightSkillId, -1);
        UNITS_InitRightSkill(pPlayer);
    }

    if (HasSkill(pSlot->nSwitchLeftSkillId))
    {
        UNITS_SetSwitchLeftSkill(pPlayer, pSlot->nSwitchLeftSkillId, -1);
    }

    if (HasSkill(pSlot->nSwitchRightSkillId))
    {
        UNITS_SetSwitchRightSkill(pPlayer, pSlot->nSwitchRightSkillId, -1);
    }

    // As packet 0x51, then told to the client as on joining (CLIENTS_...: packet 0x7B).
    for (int32_t i = 0; i < ARMORY_HOTKEY_COUNT; ++i)
    {
        const int16_t nSkillId = HasSkill(pSlot->tHotkeys[i].nSkillId) ? pSlot->tHotkeys[i].nSkillId : -1;
        const uint8_t nHand = nSkillId >= 0 ? pSlot->tHotkeys[i].nHand : 0;
        PLAYER_SetSkillHotKey(pGame, pPlayer, i, nSkillId, nHand, -1);
        D2GAME_PACKETS_SendPacket0x7B_6FC3F720(pClient, (BYTE)i, nSkillId, nHand, -1);
    }
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Load

D2ArmoryResult __fastcall PLRARMORY_CanLoad(D2GameStrc* pGame, D2UnitStrc* pPlayer)
{
    if (!pGame->bExpansion)
    {
        return ARMORY_RESULT_NO_EXPANSION;
    }

    if (!DUNGEON_IsRoomInTown(UNITS_GetRoom(pPlayer)))
    {
        return ARMORY_RESULT_NOT_IN_TOWN;
    }

    if (SUNIT_IsDead(pPlayer) || UNITS_GetUsedSkill(pPlayer) || !pPlayer->pInventory || INVENTORY_GetCursorItem(pPlayer->pInventory)
        || D2GAME_PLRTRADE_IsInteractingWithPlayer(pGame, pPlayer))
    {
        return ARMORY_RESULT_BUSY;
    }

    // Not while a window of the game holds items or prices the player sees: an NPC (talk, shop, gamble, repair, hire) or the
    // stash. Both keep the unit the player interacts with. The armory object keeps none.
    int32_t nInteractType = 0;
    int32_t nInteractGUID = 0;
    D2PlayerDataStrc* pPlayerData = UNITS_GetPlayerData(pPlayer);
    if (SUNIT_GetInteractInfo(pPlayer, &nInteractType, &nInteractGUID) || !pPlayerData || pPlayerData->bBusy)
    {
        return ARMORY_RESULT_BUSY;
    }

    // Not shapeshifted: the skills are reset below, and the form would outlive the skill that holds it.
    if (STATES_IsUnitShapeShifted(pPlayer))
    {
        return ARMORY_RESULT_BUSY;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 0);
    if (pArmory && pArmory->dwLastLoadTick && GetTickCount() - pArmory->dwLastLoadTick < ARMORY_LOAD_COOLDOWN_MS)
    {
        return ARMORY_RESULT_COOLDOWN;
    }

    return ARMORY_RESULT_OK;
}

// The locations of the report that failed on requirements. With bRetry, they are marked OK again, for another pass.
static int32_t PLRARMORY_CountAndRetryRequirements(D2ArmoryLoadReportStrc* pReport, int32_t bRetry)
{
    int32_t nCount = 0;
    auto Visit = [&](uint8_t& nStatus) {
        if (nStatus == ARMORY_LOC_REQUIREMENTS)
        {
            ++nCount;
            if (bRetry)
            {
                nStatus = ARMORY_LOC_OK;
            }
        }
    };

    for (uint8_t& nStatus : pReport->nPlayerLocs)
    {
        Visit(nStatus);
    }

    for (uint8_t& nStatus : pReport->nMercLocs)
    {
        Visit(nStatus);
    }

    return nCount;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Load: effects of the player's own skills
//
// A load is a respec: what the player's skills did before it (buffs, auras, summons) was made at levels the player may
// no longer have, or by skills the player no longer has. All of it ends; the auras start again from the skills selected
// by the loadout.

// End every state on pUnit that a skill of pCaster put there: the caster's own buffs and auras, and the Battle Orders,
// auras and the like it gave other players and their pets.
static void PLRARMORY_RemoveSkillStatesFrom(D2UnitStrc* pUnit, D2UnitStrc* pCaster)
{
    if (!pUnit)
    {
        return;
    }

    for (int32_t nState = 0; nState < sgptDataTables->nStatesTxtRecordCount; ++nState)
    {
        if (!STATES_CheckState(pUnit, nState))
        {
            continue;
        }

        D2StatListStrc* pStatList = STATLIST_GetStatListFromUnitAndState(pUnit, nState);
        if (!pStatList || STATLIST_GetOwnerType(pStatList) != UNIT_PLAYER || STATLIST_GetOwnerGUID(pStatList) != (D2UnitGUID)pCaster->dwUnitId
            || STATLIST_GetSkillId(pStatList) <= 0)
        {
            continue;
        }

        // As the game cures a state (D2GAME_NPC_RemoveStates_6FCCAF30, SKILLS_RemoveStatesOnHit).
        D2Common_10474(pUnit, pStatList);
        STATLIST_FreeStatList(pStatList);
        STATES_ToggleState(pUnit, nState, 0);
    }
}

static void __fastcall PLRARMORY_PetIterate_RemoveSkillStates(D2GameStrc* pGame, D2UnitStrc* pOwner, D2UnitStrc* pPet, void* pCaster)
{
    PLRARMORY_RemoveSkillStatesFrom(pPet, (D2UnitStrc*)pCaster);
}

static void __fastcall PLRARMORY_PlayerIterate_RemoveSkillStates(D2GameStrc* pGame, D2UnitStrc* pPlayer, void* pCaster)
{
    PLRARMORY_RemoveSkillStatesFrom(pPlayer, (D2UnitStrc*)pCaster);
    PLAYERPETS_IteratePets(pGame, pPlayer, PLRARMORY_PetIterate_RemoveSkillStates, pCaster);
}

static void PLRARMORY_RemoveSkillStates(D2GameStrc* pGame, D2UnitStrc* pPlayer)
{
    SUNIT_IterateLivingPlayers(pGame, PLRARMORY_PlayerIterate_RemoveSkillStates, pPlayer);
}

// Dismiss the player's summons, all but the mercenary. An Iron Golem stays while the player still has the skill: its item
// would be lost with it (PLRSAVE2_WriteIronGolemSection saves the golem's item only then, as the original game does).
static void PLRARMORY_RemoveSummons(D2GameStrc* pGame, D2UnitStrc* pPlayer)
{
    D2PlayerDataStrc* pPlayerData = UNITS_GetPlayerData(pPlayer);
    if (!pPlayerData || !pPlayerData->pPlayerPets)
    {
        return;
    }

    D2UnitStrc* pIronGolem = PLAYERPETS_GetFirstPetByType(pGame, pPlayer, PETTYPE_GOLEM, 0);
    D2SkillStrc* pIronGolemSkill = SKILLS_GetSkillById(pPlayer, SKILL_IRONGOLEM, -1);
    const int32_t bKeepGolem = pIronGolem && pIronGolem->dwClassId == MONSTER_IRONGOLEM && pIronGolemSkill
        && SKILLS_GetSkillLevel(pPlayer, pIronGolemSkill, 0) > 0;

    for (int32_t nPetType = 1; nPetType < sgptDataTables->nPetTypeTxtRecordCount; ++nPetType)
    {
        if (nPetType == PETTYPE_HIREABLE || (nPetType == PETTYPE_GOLEM && bKeepGolem))
        {
            continue;
        }

        // As D2GAME_KillPlayerPets_6FC7CD10 does for every list but the mercenary's.
        D2PetListStrc* pPetList = PLAYERPETS_GetPetListFromPetType(pPlayerData->pPlayerPets, nPetType);
        if (pPetList)
        {
            PLAYERPETS_ClearPetList(pGame, pPlayer, pPetList, 0, 0);
        }
    }

    PLAYERPETS_UpdatePetLimits(pGame, pPlayer);
}

D2ArmoryResult __fastcall PLRARMORY_LoadSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, D2ArmoryLoadReportStrc* pReport)
{
    *pReport = {};

    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0);
    if (nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT)
    {
        pReport->nResult = ARMORY_RESULT_BAD_SLOT;
        return pReport->nResult;
    }

    if (!pSlot || !pSlot->bUsed)
    {
        pReport->nResult = ARMORY_RESULT_EMPTY_SLOT;
        return pReport->nResult;
    }

    pReport->nResult = PLRARMORY_CanLoad(pGame, pPlayer);
    if (pReport->nResult != ARMORY_RESULT_OK)
    {
        return pReport->nResult;
    }

    D2CharStatsTxt* pCharStatsTxtRecord = PLRSAVE2_GetCharStatsTxtRecord(pPlayer->dwClassId);
    if (!pCharStatsTxtRecord)
    {
        pReport->nResult = ARMORY_RESULT_BAD_SLOT;
        return pReport->nResult;
    }

    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 1);
    pArmory->dwLastLoadTick = GetTickCount();
    if (!pArmory->dwLastLoadTick)
    {
        pArmory->dwLastLoadTick = 1;
    }

    // The slot may be changed by nothing below, but work on a copy all the same.
    const D2ArmorySlotStrc tSlot = *pSlot;

    D2UnitStrc* pMerc = PLAYERPETS_GetFirstPetByType(pGame, pPlayer, 7, 0);
    int32_t bHasMercItems = 0;
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        bHasMercItems |= tSlot.tMercItems[i].nId != 0 && tSlot.tMercItems[i].nId != ARMORY_MERC_NOT_SAVED;
    }

    if (pMerc && SUNIT_IsDead(pMerc))
    {
        pMerc = nullptr;
    }

    if (pMerc && !pMerc->pInventory)
    {
        INVENTORY_AllocInventory(nullptr, pMerc);
    }

    // 0. End what the player's skills did before the respec (buffs and auras on everyone, summons below).
    PLRARMORY_RemoveSkillStates(pGame, pPlayer);

    // 1. Take everything off, the loadout's own items included, so that all of them are equipped again after the respec:
    //    the player's first set and other locations, the switch set (swapped into the hands, where its items take part
    //    in nothing until swapped back), then the mercenary (unless the loadout was saved without one).
    PLRARMORY_UnequipPlayerLocations(pGame, pPlayer, &tSlot.tPlayerItems[BODYLOC_HEAD - 1], BODYLOC_HEAD, BODYLOC_GLOVES, &pReport->nPlayerLocs[BODYLOC_HEAD - 1]);

    int32_t nItemStatus = 0;
    const int32_t bSwapped = ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus);
    if (bSwapped)
    {
        PLRARMORY_UnequipPlayerLocations(pGame, pPlayer, &tSlot.tPlayerItems[BODYLOC_SWRARM - 1], BODYLOC_RARM, BODYLOC_LARM, &pReport->nPlayerLocs[BODYLOC_SWRARM - 1]);
        ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus);
    }

    if (pMerc && pMerc->pInventory)
    {
        PLRARMORY_UnequipMerc(pGame, pPlayer, pMerc, &tSlot, pReport->nMercLocs);
    }

    // 2. Points, so the requirements of the items equipped next see the final attributes.
    PLRARMORY_ResetStatPoints(pPlayer, pCharStatsTxtRecord);
    PLRARMORY_ResetSkillPoints(pPlayer, pClient);
    pReport->nUnspentStatPoints = (uint16_t)PLRARMORY_SpendStatPoints(pPlayer, &tSlot);
    pReport->nUnspentSkillPoints = (uint16_t)PLRARMORY_SpendSkillPoints(pPlayer, &tSlot);
    PLRARMORY_RemoveSummons(pGame, pPlayer);

    // 3. Put on what the loadout wants: first set, switch set (swapped into the hands again), mercenary. An item can meet its
    //    requirements only through another item of the loadout (+Strength on a ring for the armor): what failed on its
    //    requirements is tried again while a pass puts anything on.
    int32_t nFailed = INT32_MAX;
    for (;;)
    {
        PLRARMORY_EquipPlayerLocations(pGame, pPlayer, &tSlot.tPlayerItems[BODYLOC_HEAD - 1], BODYLOC_HEAD, BODYLOC_GLOVES, &pReport->nPlayerLocs[BODYLOC_HEAD - 1]);
        if (bSwapped && ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus))
        {
            PLRARMORY_EquipPlayerLocations(pGame, pPlayer, &tSlot.tPlayerItems[BODYLOC_SWRARM - 1], BODYLOC_RARM, BODYLOC_LARM, &pReport->nPlayerLocs[BODYLOC_SWRARM - 1]);
            ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus);
        }

        if (pMerc && pMerc->pInventory)
        {
            PLRARMORY_EquipMerc(pGame, pPlayer, pMerc, &tSlot, pReport->nMercLocs);
        }

        const int32_t nNowFailed = PLRARMORY_CountAndRetryRequirements(pReport, 0);
        if (!nNowFailed || nNowFailed >= nFailed)
        {
            break;
        }

        nFailed = nNowFailed;
        PLRARMORY_CountAndRetryRequirements(pReport, 1);
    }

    if ((!pMerc || !pMerc->pInventory) && bHasMercItems)
    {
        for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
        {
            if (tSlot.tMercItems[i].nId != 0 && tSlot.tMercItems[i].nId != ARMORY_MERC_NOT_SAVED)
            {
                pReport->nMercLocs[i] = ARMORY_LOC_NO_MERC;
            }
        }
    }

    // 4. Skills to select and hotkeys, now that the skills and the weapons are what the loadout says.
    PLRARMORY_ApplyBindings(pGame, pPlayer, pClient, &tSlot);

    UNITS_RefreshInventory(pPlayer, 1);
    D2GAME_UpdatePlayerVitals_6FC4B240(pGame, pPlayer);
    PLRARMORY_ClampVitals(pPlayer);

    if (pReport->nUnspentStatPoints || pReport->nUnspentSkillPoints)
    {
        pReport->nResult = ARMORY_RESULT_PARTIAL;
    }

    for (uint8_t nStatus : pReport->nPlayerLocs)
    {
        if (nStatus != ARMORY_LOC_OK)
        {
            pReport->nResult = ARMORY_RESULT_PARTIAL;
        }
    }

    for (uint8_t nStatus : pReport->nMercLocs)
    {
        if (nStatus != ARMORY_LOC_OK)
        {
            pReport->nResult = ARMORY_RESULT_PARTIAL;
        }
    }

    return pReport->nResult;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Packets

static void PLRARMORY_SendPacket(D2ClientStrc* pClient, D2ArmoryPacketSrv12* pPacket)
{
    pPacket->nHeader = ARMORY_SERVER_PACKET;
    D2GAME_PACKETS_SendPacket_6FC3C710(pClient, pPacket, sizeof(*pPacket));
}

static uint16_t PLRARMORY_GetItemClassIdForPacket(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryItemRefStrc& tRef)
{
    if (tRef.nId == ARMORY_MERC_NOT_SAVED)
    {
        return ARMORY_MERC_ITEM_NOT_SAVED;
    }

    // The class only while the character still has the item: a gone item shows as an empty location.
    D2UnitStrc* pOwner = nullptr;
    return PLRARMORY_FindItem(pGame, pPlayer, tRef, &pOwner) ? tRef.nClassId : ARMORY_NO_ITEM;
}

void __fastcall PLRARMORY_SendSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot)
{
    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    if (!pClient || nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT)
    {
        return;
    }

    D2ArmorySlotStrc tSlot = {};
    if (D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0))
    {
        tSlot = *pSlot;
    }

    D2ArmoryPacketSrv12 tPacket = {};
    tPacket.nType = ARMORY_SRV_SLOT_HEADER;
    tPacket.nSlot = (uint8_t)nSlot;
    tPacket.tHeader.bUsed = tSlot.bUsed;
    memcpy(tPacket.tHeader.szName, tSlot.szName, sizeof(tPacket.tHeader.szName));
    memcpy(tPacket.tHeader.nStatPoints, tSlot.nStatPoints, sizeof(tPacket.tHeader.nStatPoints));
    PLRARMORY_SendPacket(pClient, &tPacket);

    if (!tSlot.bUsed)
    {
        return;
    }

    D2ArmoryItemRefStrc tRefs[ARMORY_PLAYER_LOCS + ARMORY_MERC_LOCS] = {};
    memcpy(tRefs, tSlot.tPlayerItems, sizeof(tSlot.tPlayerItems));
    memcpy(&tRefs[ARMORY_PLAYER_LOCS], tSlot.tMercItems, sizeof(tSlot.tMercItems));
    for (int32_t nPart = 0; nPart * ARMORY_ITEMS_PER_PACKET < (int32_t)std::size(tRefs); ++nPart)
    {
        tPacket = {};
        tPacket.nType = ARMORY_SRV_SLOT_ITEMS;
        tPacket.nSlot = (uint8_t)nSlot;
        tPacket.tItems.nPart = (uint8_t)nPart;
        for (int32_t i = 0; i < ARMORY_ITEMS_PER_PACKET; ++i)
        {
            const int32_t nIndex = nPart * ARMORY_ITEMS_PER_PACKET + i;
            tPacket.tItems.nItemClassIds[i] = ARMORY_NO_ITEM;
            if (nIndex < (int32_t)std::size(tRefs) && tRefs[nIndex].nId)
            {
                tPacket.tItems.nItemClassIds[i] = PLRARMORY_GetItemClassIdForPacket(pGame, pPlayer, tRefs[nIndex]);
            }
        }

        PLRARMORY_SendPacket(pClient, &tPacket);
    }

    for (int32_t nPart = 0; nPart * ARMORY_SKILLS_PER_PACKET < ARMORY_SKILL_COUNT; ++nPart)
    {
        tPacket = {};
        tPacket.nType = ARMORY_SRV_SLOT_SKILLS;
        tPacket.nSlot = (uint8_t)nSlot;
        tPacket.tSkills.nPart = (uint8_t)nPart;
        memcpy(tPacket.tSkills.nSkillPoints, &tSlot.nSkillPoints[nPart * ARMORY_SKILLS_PER_PACKET], ARMORY_SKILLS_PER_PACKET);
        PLRARMORY_SendPacket(pClient, &tPacket);
    }
}

int32_t __fastcall OBJECTS_OperateFunction74_Armory(D2ObjOperateFnStrc* pOp, int32_t nOperate)
{
    if (!pOp || !pOp->pObject || !pOp->pPlayer)
    {
        return 0;
    }

    // In town, the player and the object both, as the stash.
    D2ActiveRoomStrc* pPlayerRoom = UNITS_GetRoom(pOp->pPlayer);
    D2ActiveRoomStrc* pObjectRoom = UNITS_GetRoom(pOp->pObject);
    if (!pPlayerRoom || !DUNGEON_IsRoomInTown(pPlayerRoom) || !pObjectRoom || !DUNGEON_IsRoomInTown(pObjectRoom))
    {
        return 1;
    }

    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pOp->pPlayer, __FILE__, __LINE__);
    if (!pClient)
    {
        return 1;
    }

    // Unlike the stash, no interaction state is kept: the panel's commands do their own checks, and the player can walk away with
    // the panel open, as with the K key.
    D2ArmoryPacketSrv12 tPacket = {};
    tPacket.nType = ARMORY_SRV_OPEN_PANEL;
    PLRARMORY_SendPacket(pClient, &tPacket);
    return 1;
}

static void PLRARMORY_SendResult(D2UnitStrc* pPlayer, uint8_t nCommand, int32_t nSlot, const D2ArmoryLoadReportStrc* pReport)
{
    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    if (!pClient)
    {
        return;
    }

    D2ArmoryPacketSrv12 tPacket = {};
    tPacket.nType = ARMORY_SRV_RESULT;
    tPacket.nSlot = (uint8_t)nSlot;
    tPacket.tResult.nCommand = nCommand;
    tPacket.tResult.nResult = pReport->nResult;
    memcpy(tPacket.tResult.nPlayerLocs, pReport->nPlayerLocs, sizeof(tPacket.tResult.nPlayerLocs));
    memcpy(tPacket.tResult.nMercLocs, pReport->nMercLocs, sizeof(tPacket.tResult.nMercLocs));
    tPacket.tResult.nUnspentStatPoints = pReport->nUnspentStatPoints;
    tPacket.tResult.nUnspentSkillPoints = pReport->nUnspentSkillPoints;
    PLRARMORY_SendPacket(pClient, &tPacket);
}

int32_t __fastcall PLRARMORY_PacketCallback_Rcv0x65(D2GameStrc* pGame, D2UnitStrc* pUnit, void* pPacket, int32_t nSize)
{
    if (nSize != sizeof(D2ArmoryPacketClt65) || !pUnit || pUnit->dwUnitType != UNIT_PLAYER)
    {
        return 3;
    }

    const D2ArmoryPacketClt65* pPacket65 = (const D2ArmoryPacketClt65*)pPacket;
    const int32_t nSlot = pPacket65->nSlot;

    char szName[ARMORY_NAME_LENGTH] = {};
    memcpy(szName, pPacket65->szName, sizeof(szName));
    szName[ARMORY_NAME_LENGTH - 1] = '\0';

    D2ArmoryLoadReportStrc tReport = {};
    switch (pPacket65->nCommand)
    {
    case ARMORY_CMD_REQUEST_STATE:
        for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
        {
            PLRARMORY_SendSlot(pGame, pUnit, i);
        }
        return 0;

    case ARMORY_CMD_SAVE:
        tReport.nResult = PLRARMORY_SaveSlot(pGame, pUnit, nSlot, szName);
        break;

    case ARMORY_CMD_LOAD:
        PLRARMORY_LoadSlot(pGame, pUnit, nSlot, &tReport);
        break;

    case ARMORY_CMD_RENAME:
        tReport.nResult = PLRARMORY_RenameSlot(pUnit, nSlot, szName);
        break;

    case ARMORY_CMD_CLEAR:
        tReport.nResult = PLRARMORY_ClearSlot(pUnit, nSlot);
        break;

    default:
        return 3;
    }

    if (nSlot >= 0 && nSlot < ARMORY_SLOT_COUNT)
    {
        PLRARMORY_SendSlot(pGame, pUnit, nSlot);
    }

    PLRARMORY_SendResult(pUnit, pPacket65->nCommand, nSlot, &tReport);
    return 0;
}

#endif

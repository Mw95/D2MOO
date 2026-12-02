#include "PLAYER/PlrArmory.h"

#ifdef D2_ARMORY

#include <algorithm>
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

#include "GAME/Clients.h"
#include "PLAYER/PlayerPets.h"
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

// Calls pfCallback on every item of the player and of its mercenary, until it returns true; returns that item.
template<typename Callback>
static D2UnitStrc* PLRARMORY_FindOwnedItem(D2GameStrc* pGame, D2UnitStrc* pPlayer, Callback&& pfCallback)
{
    D2UnitStrc* aOwners[2] = { pPlayer, PLAYERPETS_GetFirstPetByType(pGame, pPlayer, 7, 1) };
    for (D2UnitStrc* pOwner : aOwners)
    {
        if (!pOwner || !pOwner->pInventory)
        {
            continue;
        }

        for (D2UnitStrc* pEntry = INVENTORY_GetFirstItem(pOwner->pInventory); pEntry; pEntry = INVENTORY_GetNextItem(pEntry))
        {
            D2UnitStrc* pItem = INVENTORY_UnitIsItem(pEntry);
            if (pItem && pfCallback(pItem))
            {
                return pItem;
            }
        }
    }

    return nullptr;
}

// The id of the item, given one if it has none, or a new one if another item of the character has the same.
static uint32_t PLRARMORY_AssignItemId(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, D2UnitStrc* pItem)
{
    uint32_t nId = PLRARMORY_GetItemId(pItem);
    if (nId)
    {
        D2UnitStrc* pTwin = PLRARMORY_FindOwnedItem(pGame, pPlayer, [&](D2UnitStrc* pOther) {
            return pOther != pItem && PLRARMORY_GetItemId(pOther) == nId;
        });

        if (!pTwin)
        {
            return nId;
        }
    }

    if (!pArmory->dwNextItemId)
    {
        // A different start for every character, so ids from two characters rarely meet when items are traded.
        const uint32_t nSeed = (GetTickCount() ^ pPlayer->dwUnitId ^ (uint32_t)(uintptr_t)pArmory) * 2654435761u;
        pArmory->dwNextItemId = (nSeed & 0x7FFF0000u) | 1u;
    }

    nId = pArmory->dwNextItemId;
    pArmory->dwNextItemId = (pArmory->dwNextItemId + 1) & 0x7FFFFFFFu;
    if (!pArmory->dwNextItemId)
    {
        pArmory->dwNextItemId = 1;
    }

    D2StatListStrc* pStatList = PLRARMORY_GetItemPropertyList(pItem, 1);
    if (!pStatList)
    {
        return 0;
    }

    STATLIST_SetStat(pStatList, STAT_ARMORY_ITEMID, (int32_t)nId, 0);
    return nId;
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

        tSlot.nPlayerItemIds[i] = pItem ? PLRARMORY_AssignItemId(pGame, pPlayer, pArmory, pItem) : 0;
    }

    constexpr int32_t nMercBodyLocs[ARMORY_MERC_LOCS] = { BODYLOC_HEAD, BODYLOC_TORSO, BODYLOC_RARM, BODYLOC_LARM };
    D2UnitStrc* pMerc = PLAYERPETS_GetFirstPetByType(pGame, pPlayer, 7, 0);
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        if (!pMerc || !pMerc->pInventory)
        {
            tSlot.nMercItemIds[i] = ARMORY_MERC_NOT_SAVED;
            continue;
        }

        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nMercBodyLocs[i]);
        if (nMercBodyLocs[i] == BODYLOC_LARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, BODYLOC_RARM))
        {
            pItem = nullptr;
        }

        tSlot.nMercItemIds[i] = pItem ? PLRARMORY_AssignItemId(pGame, pPlayer, pArmory, pItem) : 0;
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

#endif

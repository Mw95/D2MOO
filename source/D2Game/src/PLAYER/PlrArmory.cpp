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
#include "INVENTORY/InvMode.h"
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
    pSlot->nMercSlot = ARMORY_NO_SLOT;
    for (D2ArmoryHotkeyStrc& tHotkey : pSlot->tHotkeys)
    {
        tHotkey.nSkillId = -1;
        tHotkey.nHand = 0;
    }
}

static void PLRARMORY_ResetSlot(D2ArmoryMercSlotStrc* pMercSlot)
{
    memset(pMercSlot, 0, sizeof(*pMercSlot));
}

static void PLRARMORY_ResetArmory(D2ArmoryStrc* pArmory)
{
    pArmory->dwNextItemId = 0;
    pArmory->dwLastLoadTick = 0;
    pArmory->nActiveSlot = ARMORY_NO_ACTIVE_SLOT;
    pArmory->nActiveMercSlot = ARMORY_NO_ACTIVE_SLOT;
    pArmory->nObjectGUID = -1;
    memset(pArmory->dwSentItemHash, 0, sizeof(pArmory->dwSentItemHash));
    for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
    {
        PLRARMORY_ResetSlot(&pArmory->tSlots[i]);
        PLRARMORY_ResetSlot(&pArmory->tMercSlots[i]);
        for (D2ArmoryHeldItem& tHeld : pArmory->tHeld[i])
        {
            tHeld.clear();
        }
    }

    pArmory->tUnreadableSection.clear();
    pArmory->tDamaged.clear();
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
    PLRARMORY_ResetArmory(pArmory.get());

    D2ArmoryStrc* pResult = pArmory.get();
    gArmories.emplace(pClient, std::move(pArmory));
    return pResult;
}

void __fastcall PLRARMORY_FreeArmory(D2ClientStrc* pClient)
{
    std::lock_guard<std::mutex> lock(gArmoryMutex);
    gArmories.erase(pClient);
}

// Section layout (version 3):
//   'A' 'R', version, slot count, next item id (4 bytes), active player loadout, active mercenary loadout
//   (ARMORY_NO_ACTIVE_SLOT: none), then per slot: D2ArmorySlotStrc, D2ArmoryMercSlotStrc, the number of held items (1),
//   and per held item: location (1), length (2), bytes; then the damaged items Clear set aside: their number (2), and per
//   item: length (2), bytes.
constexpr int32_t ARMORY_SECTION_HEADER_SIZE = 2 + 1 + 1 + 4 + 1 + 1;

static int32_t PLRARMORY_GetSaveSectionSize(const D2ArmoryStrc* pArmory)
{
    int32_t nSize = ARMORY_SECTION_HEADER_SIZE;
    for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
    {
        nSize += sizeof(D2ArmorySlotStrc) + sizeof(D2ArmoryMercSlotStrc) + 1;
        for (const D2ArmoryHeldItem& tHeld : pArmory->tHeld[i])
        {
            if (!tHeld.empty())
            {
                nSize += 1 + 2 + (int32_t)tHeld.size();
            }
        }
    }

    nSize += 2;
    for (const D2ArmoryHeldItem& tDamaged : pArmory->tDamaged)
    {
        nSize += 2 + (int32_t)tDamaged.size();
    }

    return nSize;
}

int32_t __fastcall PLRARMORY_WriteSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd)
{
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 0);
    if (!pArmory)
    {
        // Nothing saved yet: no section.
        return 0;
    }

    uint8_t* pSection = *ppSection;
    if (!pArmory->tUnreadableSection.empty())
    {
        // Back as it was read: its items stay in the save.
        if (pSection + pArmory->tUnreadableSection.size() > pEnd)
        {
            return 1;
        }

        memcpy(pSection, pArmory->tUnreadableSection.data(), pArmory->tUnreadableSection.size());
        *ppSection = pSection + pArmory->tUnreadableSection.size();
        return 0;
    }

    // Too big for the save buffer: the save fails as for too many items, and the character keeps its last save. Never
    // written in part, which would drop held items.
    if (pSection + PLRARMORY_GetSaveSectionSize(pArmory) > pEnd)
    {
        return 1;
    }

    uint8_t* pData = pSection;
    *pData++ = 'A';
    *pData++ = 'R';
    *pData++ = ARMORY_SAVE_VERSION;
    *pData++ = ARMORY_SLOT_COUNT;
    memcpy(pData, &pArmory->dwNextItemId, sizeof(uint32_t));
    pData += sizeof(uint32_t);
    *pData++ = pArmory->nActiveSlot;
    *pData++ = pArmory->nActiveMercSlot;

    for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
    {
        memcpy(pData, &pArmory->tSlots[i], sizeof(D2ArmorySlotStrc));
        pData += sizeof(D2ArmorySlotStrc);
        memcpy(pData, &pArmory->tMercSlots[i], sizeof(D2ArmoryMercSlotStrc));
        pData += sizeof(D2ArmoryMercSlotStrc);

        uint8_t* pCount = pData++;
        *pCount = 0;
        for (int32_t nLoc = 0; nLoc < ARMORY_LOC_COUNT; ++nLoc)
        {
            const D2ArmoryHeldItem& tHeld = pArmory->tHeld[i][nLoc];
            if (tHeld.empty())
            {
                continue;
            }

            const uint16_t nLength = (uint16_t)tHeld.size();
            *pData++ = (uint8_t)nLoc;
            memcpy(pData, &nLength, sizeof(nLength));
            pData += sizeof(nLength);
            memcpy(pData, tHeld.data(), nLength);
            pData += nLength;
            ++*pCount;
        }
    }

    const uint16_t nDamagedCount = (uint16_t)pArmory->tDamaged.size();
    memcpy(pData, &nDamagedCount, sizeof(nDamagedCount));
    pData += sizeof(nDamagedCount);
    for (const D2ArmoryHeldItem& tDamaged : pArmory->tDamaged)
    {
        const uint16_t nLength = (uint16_t)tDamaged.size();
        memcpy(pData, &nLength, sizeof(nLength));
        pData += sizeof(nLength);
        memcpy(pData, tDamaged.data(), nLength);
        pData += nLength;
    }

    *ppSection = pData;
    return 0;
}

// Parses a version-3 section into pArmory. False when it is not one or is cut short.
static bool PLRARMORY_ParseSaveSection(D2ArmoryStrc* pArmory, const uint8_t* pSection, const uint8_t* pEnd, const uint8_t** ppSectionEnd)
{
    const uint8_t* pData = pSection;
    if (pData + ARMORY_SECTION_HEADER_SIZE > pEnd || pData[2] != ARMORY_SAVE_VERSION)
    {
        return false;
    }

    const int32_t nSlotCount = pData[3];
    memcpy(&pArmory->dwNextItemId, &pData[4], sizeof(uint32_t));
    pArmory->nActiveSlot = pData[8] < ARMORY_SLOT_COUNT ? pData[8] : ARMORY_NO_ACTIVE_SLOT;
    pArmory->nActiveMercSlot = pData[9] < ARMORY_SLOT_COUNT ? pData[9] : ARMORY_NO_ACTIVE_SLOT;
    pData += ARMORY_SECTION_HEADER_SIZE;

    for (int32_t i = 0; i < nSlotCount; ++i)
    {
        D2ArmorySlotStrc tSlot = {};
        D2ArmoryMercSlotStrc tMercSlot = {};
        if (pData + sizeof(D2ArmorySlotStrc) + sizeof(D2ArmoryMercSlotStrc) + 1 > pEnd)
        {
            return false;
        }

        memcpy(&tSlot, pData, sizeof(D2ArmorySlotStrc));
        pData += sizeof(D2ArmorySlotStrc);
        memcpy(&tMercSlot, pData, sizeof(D2ArmoryMercSlotStrc));
        pData += sizeof(D2ArmoryMercSlotStrc);

        const int32_t nHeldCount = *pData++;
        for (int32_t nHeld = 0; nHeld < nHeldCount; ++nHeld)
        {
            uint16_t nLength = 0;
            if (pData + 3 > pEnd)
            {
                return false;
            }

            const int32_t nLoc = pData[0];
            memcpy(&nLength, &pData[1], sizeof(nLength));
            pData += 3;
            if (pData + nLength > pEnd || nLoc >= ARMORY_LOC_COUNT || !nLength)
            {
                return false;
            }

            if (i < ARMORY_SLOT_COUNT)
            {
                pArmory->tHeld[i][nLoc].assign(pData, pData + nLength);
            }

            pData += nLength;
        }

        if (i < ARMORY_SLOT_COUNT)
        {
            tSlot.szName[ARMORY_NAME_LENGTH - 1] = '\0';
            tSlot.bUsed = tSlot.bUsed ? 1 : 0;
            if (tSlot.nMercSlot >= ARMORY_SLOT_COUNT)
            {
                tSlot.nMercSlot = ARMORY_NO_SLOT;
            }

            pArmory->tSlots[i] = tSlot;
            tMercSlot.szName[ARMORY_NAME_LENGTH - 1] = '\0';
            tMercSlot.bUsed = tMercSlot.bUsed ? 1 : 0;
            pArmory->tMercSlots[i] = tMercSlot;
        }
    }

    // The damaged items. A section that ends here has none (written before they were kept).
    if (pData < pEnd)
    {
        uint16_t nDamagedCount = 0;
        if (pData + sizeof(nDamagedCount) > pEnd)
        {
            return false;
        }

        memcpy(&nDamagedCount, pData, sizeof(nDamagedCount));
        pData += sizeof(nDamagedCount);
        for (int32_t i = 0; i < nDamagedCount; ++i)
        {
            uint16_t nLength = 0;
            if (pData + sizeof(nLength) > pEnd)
            {
                return false;
            }

            memcpy(&nLength, pData, sizeof(nLength));
            pData += sizeof(nLength);
            if (pData + nLength > pEnd || !nLength)
            {
                return false;
            }

            pArmory->tDamaged.emplace_back(pData, pData + nLength);
            pData += nLength;
        }
    }

    if (pArmory->nActiveSlot != ARMORY_NO_ACTIVE_SLOT && !pArmory->tSlots[pArmory->nActiveSlot].bUsed)
    {
        pArmory->nActiveSlot = ARMORY_NO_ACTIVE_SLOT;
    }

    if (pArmory->nActiveMercSlot != ARMORY_NO_ACTIVE_SLOT && !pArmory->tMercSlots[pArmory->nActiveMercSlot].bUsed)
    {
        pArmory->nActiveMercSlot = ARMORY_NO_ACTIVE_SLOT;
    }

    *ppSectionEnd = pData;
    return true;
}

void __fastcall PLRARMORY_ReadSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd)
{
    uint8_t* pSection = *ppSection;
    if (!pClient || pSection + 2 > pEnd || pSection[0] != 'A' || pSection[1] != 'R')
    {
        return;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 1);
    PLRARMORY_ResetArmory(pArmory);

    // Version 1 (references only, the armory before its storage) was never released: an empty armory. Version 2 (player
    // and mercenary in one loadout) was not released either; it is not converted: unreadable below, kept as it is.
    if (pSection + 3 <= pEnd && pSection[2] == 1)
    {
        *ppSection = (uint8_t*)pEnd;
        return;
    }

    const uint8_t* pSectionEnd = nullptr;
    if (PLRARMORY_ParseSaveSection(pArmory, pSection, pEnd, &pSectionEnd))
    {
        *ppSection = (uint8_t*)pSectionEnd;
        return;
    }

    // Unreadable (another version, or cut short): kept as it is, the rest of the save, and written back unchanged. The
    // section is the last of the save, so everything to its end is kept.
    PLRARMORY_ResetArmory(pArmory);
    pArmory->tUnreadableSection.assign((const uint8_t*)pSection, pEnd);
    *ppSection = (uint8_t*)pEnd;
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
    return pItem && tRef.nId
        && PLRARMORY_GetItemId(pItem) == tRef.nId
        && pItem->dwClassId == tRef.nClassId
        && (uint32_t)ITEMS_GetItemStartSeed(pItem) == tRef.nSeed;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Save, rename, clear

static void PLRARMORY_CopyName(char (&szDest)[ARMORY_NAME_LENGTH], int32_t nSlot, int32_t bMerc, const char* szName)
{
    int32_t nLength = 0;
    if (szName)
    {
        for (; nLength < ARMORY_NAME_LENGTH - 1 && szName[nLength]; ++nLength)
        {
            const char c = szName[nLength];
            szDest[nLength] = (c >= ' ' && c <= '~') ? c : '?';
        }
    }

    if (!nLength)
    {
        nLength = wsprintfA(szDest, bMerc ? "Mercenary %d" : "Loadout %d", nSlot + 1);
    }

    szDest[nLength] = '\0';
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

// Record pPlayer's stat and skill allocation and its skill bindings in pSlot: the plan of a loadout, without its items.
static bool PLRARMORY_RecordPlan(D2UnitStrc* pPlayer, D2ClientStrc* pClient, D2ArmorySlotStrc* pSlot)
{
    // Stat points: what the base value holds above the class's starting value.
    D2CharStatsTxt* pCharStatsTxtRecord = PLRSAVE2_GetCharStatsTxtRecord(pPlayer->dwClassId);
    if (!pCharStatsTxtRecord)
    {
        return false;
    }

    const int32_t nStatIds[ARMORY_STAT_COUNT] = { STAT_STRENGTH, STAT_DEXTERITY, STAT_VITALITY, STAT_ENERGY };
    const int32_t nStatBases[ARMORY_STAT_COUNT] = { pCharStatsTxtRecord->nStr, pCharStatsTxtRecord->nDex, pCharStatsTxtRecord->nVit, pCharStatsTxtRecord->nInt };
    for (int32_t i = 0; i < ARMORY_STAT_COUNT; ++i)
    {
        const int32_t nSpent = STATLIST_GetUnitBaseStat(pPlayer, nStatIds[i], 0) - nStatBases[i];
        pSlot->nStatPoints[i] = (uint16_t)std::max(0, nSpent);
    }

    // Hard skill levels, as PLRSAVE2_CreateSaveFile writes them.
    const int32_t nClassId = pPlayer->dwClassId;
    const int32_t nSkillCount = std::min(SKILLS_GetPlayerSkillCount(nClassId), ARMORY_SKILL_COUNT);
    memset(pSlot->nSkillPoints, 0, sizeof(pSlot->nSkillPoints));
    for (int32_t i = 0; i < nSkillCount; ++i)
    {
        D2SkillStrc* pSkill = SKILLS_GetSkillById(pPlayer, SKILLS_GetClassSkillId(nClassId, i), -1);
        pSlot->nSkillPoints[i] = pSkill ? (uint8_t)SKILLS_GetSkillLevel(pPlayer, pSkill, 0) : 0;
    }

    // Bindings.
    pSlot->nLeftSkillId = PLRARMORY_GetSkillIdOrNone(UNITS_GetLeftSkill(pPlayer));
    pSlot->nRightSkillId = PLRARMORY_GetSkillIdOrNone(UNITS_GetRightSkill(pPlayer));

    int32_t nSwitchSkillId = -1;
    int32_t nSwitchOwnerGUID = -1;
    UNITS_GetSwitchLeftSkillData(pPlayer, &nSwitchSkillId, &nSwitchOwnerGUID);
    pSlot->nSwitchLeftSkillId = (int16_t)nSwitchSkillId;
    UNITS_GetSwitchRightSkillData(pPlayer, &nSwitchSkillId, &nSwitchOwnerGUID);
    pSlot->nSwitchRightSkillId = (int16_t)nSwitchSkillId;

    for (int32_t i = 0; i < ARMORY_HOTKEY_COUNT; ++i)
    {
        int32_t nSkillId = -1;
        int32_t nHand = 0;
        int32_t nItemGUID = -1;
        CLIENTS_GetSkillHotKey(pClient, i, &nSkillId, &nHand, &nItemGUID);
        pSlot->tHotkeys[i].nSkillId = (int16_t)nSkillId;
        pSlot->tHotkeys[i].nHand = nHand ? 1 : 0;
    }

    return true;
}

D2ArmoryResult __fastcall PLRARMORY_RenameSlot(D2UnitStrc* pPlayer, int32_t nSlot, int32_t bMerc, const char* szName)
{
    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0);
    if (!pSlot)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 0);
    if (bMerc)
    {
        D2ArmoryMercSlotStrc* pMercSlot = &pArmory->tMercSlots[nSlot];
        if (!pMercSlot->bUsed)
        {
            return ARMORY_RESULT_EMPTY_SLOT;
        }

        PLRARMORY_CopyName(pMercSlot->szName, nSlot, 1, szName);
        return ARMORY_RESULT_OK;
    }

    if (!pSlot->bUsed)
    {
        return ARMORY_RESULT_EMPTY_SLOT;
    }

    PLRARMORY_CopyName(pSlot->szName, nSlot, 0, szName);
    return ARMORY_RESULT_OK;
}

D2ArmoryResult __fastcall PLRARMORY_LinkSlot(D2UnitStrc* pPlayer, int32_t nSlot, int32_t nMercSlot)
{
    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0);
    if (!pSlot || (nMercSlot != ARMORY_NO_SLOT && (nMercSlot < 0 || nMercSlot >= ARMORY_SLOT_COUNT)))
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    if (!pSlot->bUsed)
    {
        return ARMORY_RESULT_EMPTY_SLOT;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 0);
    if (nMercSlot != ARMORY_NO_SLOT && !pArmory->tMercSlots[nMercSlot].bUsed)
    {
        return ARMORY_RESULT_EMPTY_SLOT;
    }

    pSlot->nMercSlot = (uint8_t)nMercSlot;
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
// Items of the player and the mercenary

constexpr uint8_t gnArmoryMercBodyLocs[ARMORY_MERC_LOCS] = { BODYLOC_HEAD, BODYLOC_TORSO, BODYLOC_RARM, BODYLOC_LARM };

// The remembered item among the player's items (body, inventory, cube, stash) or the mercenary's, and its owner.
static D2UnitStrc* PLRARMORY_FindItem(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryItemRefStrc& tRef, D2UnitStrc** ppOwner)
{
    *ppOwner = nullptr;
    if (!tRef.nId)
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

// What packet 0x61 lets a mercenary of class nMercClass wear, without the requirements.
static bool PLRARMORY_MercClassTakes(int32_t nMercClass, D2UnitStrc* pItem)
{
    if (ITEMS_CheckItemTypeId(pItem, ITEMTYPE_ARMOR) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_HELM))
    {
        return true;
    }

    switch (nMercClass)
    {
    case MONSTER_ROGUEHIRE:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_BOW);
    case MONSTER_ACT2HIRE:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SPEAR) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_POLEARM);
    case MONSTER_ACT3HIRE:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SHIELD) || (ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SWORD) && !ITEMS_CheckWeaponIfTwoHanded(pItem));
    case MONSTER_ACT5HIRE1:
        return (ITEMS_CheckItemTypeId(pItem, ITEMTYPE_AXE) && !ITEMS_CheckWeaponIfTwoHanded(pItem)) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_PRIMAL_HELM);
    case MONSTER_ACT5HIRE2:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SWORD) || ITEMS_CheckItemTypeId(pItem, ITEMTYPE_PRIMAL_HELM);
    default:
        return false;
    }
}

// What packet 0x61 lets a mercenary wear, and its requirements.
static int32_t PLRARMORY_CanMercEquip(D2UnitStrc* pMerc, D2UnitStrc* pItem)
{
    if (ITEMS_IsQuestItem(pItem) || !ITEMS_CheckItemFlag(pItem, IFLAG_IDENTIFIED, __LINE__, __FILE__) || ITEMS_CheckItemFlag(pItem, IFLAG_BROKEN, __LINE__, __FILE__))
    {
        return 0;
    }

    return PLRARMORY_MercClassTakes(pMerc->dwClassId, pItem) && ITEMS_CheckRequirements(pItem, pMerc, 0, nullptr, nullptr, nullptr);
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// The dolls
//
// Every loadout has a doll: one place per location, 12 for a player loadout, 4 for a mercenary loadout. An item the armory holds
// is no unit of the game: it is kept as the bitstream the .d2s keeps for it, socketed items included, at the location of
// the one loadout that holds it, whose reference there is the item. Holding an item takes it off the cursor; giving it
// back builds the unit again, as ITEMS_Duplicate does, on the cursor. A location holds one item, and an item comes off
// into its own location, so the dolls never run out of room.

static bool PLRARMORY_HasItemIdStat()
{
    // Without the ItemStatCost.txt row no item can be told apart: nothing may be held.
    return sgptDataTables && sgptDataTables->nItemStatCostTxtRecordCount > STAT_ARMORY_ITEMID;
}

static bool PLRARMORY_SameRef(const D2ArmoryItemRefStrc& tLeft, const D2ArmoryItemRefStrc& tRight)
{
    return tLeft.nId
        && tLeft.nId == tRight.nId && tLeft.nSeed == tRight.nSeed && tLeft.nClassId == tRight.nClassId;
}

// The reference at location nLoc of page nSlot: player loadout nSlot's, or mercenary loadout nSlot's (ARMORY_LOC_COUNT).
static D2ArmoryItemRefStrc& PLRARMORY_GetLocRefMutable(D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    return PLRARMORY_IsMercLoc(nLoc) ? pArmory->tMercSlots[nSlot].tMercItems[nLoc - ARMORY_PLAYER_LOCS] : pArmory->tSlots[nSlot].tPlayerItems[nLoc];
}

static const D2ArmoryItemRefStrc& PLRARMORY_GetLocRef(const D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    return PLRARMORY_GetLocRefMutable((D2ArmoryStrc*)pArmory, nSlot, nLoc);
}

// Whether the loadout that location nLoc of page nSlot belongs to is used.
static bool PLRARMORY_IsLocSlotUsed(const D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    return PLRARMORY_IsMercLoc(nLoc) ? pArmory->tMercSlots[nSlot].bUsed != 0 : pArmory->tSlots[nSlot].bUsed != 0;
}

// The first and the end location of a page that belong to the player loadout (bMerc 0) or the mercenary loadout.
static int32_t PLRARMORY_FirstLoc(int32_t bMerc)
{
    return bMerc ? ARMORY_PLAYER_LOCS : 0;
}

static int32_t PLRARMORY_EndLoc(int32_t bMerc)
{
    return bMerc ? ARMORY_LOC_COUNT : ARMORY_PLAYER_LOCS;
}

// The doll that holds the item, if any.
static bool PLRARMORY_FindHeld(const D2ArmoryStrc* pArmory, const D2ArmoryItemRefStrc& tRef, int32_t* pSlot, int32_t* pLoc)
{
    for (int32_t nSlot = 0; nSlot < ARMORY_SLOT_COUNT; ++nSlot)
    {
        for (int32_t nLoc = 0; nLoc < ARMORY_LOC_COUNT; ++nLoc)
        {
            if (!pArmory->tHeld[nSlot][nLoc].empty() && PLRARMORY_SameRef(PLRARMORY_GetLocRef(pArmory, nSlot, nLoc), tRef))
            {
                *pSlot = nSlot;
                *pLoc = nLoc;
                return true;
            }
        }
    }

    return false;
}

// Build the unit of a held item, as ITEMS_Duplicate builds its copy: the item, then its socketed items into it. Nothing is
// sent to the client; the caller puts the item on the cursor. nullptr when the bitstream does not make an item.
static D2UnitStrc* PLRARMORY_CreateHeldItem(D2GameStrc* pGame, const D2ArmoryHeldItem& tHeld)
{
    std::vector<uint8_t> tBitstream(tHeld);
    uint8_t* pBitstream = tBitstream.data();
    uint32_t nRemainingSize = (uint32_t)tBitstream.size();

    D2ItemSaveStrc tItemSave = {};
    ITEMS_GetCompactItemDataFromBitstream(pBitstream, nRemainingSize, 1, &tItemSave);
    if (tItemSave.nClassId == -1)
    {
        return nullptr;
    }

    uint32_t nSize = 0;
    D2UnitStrc* pItem = ITEMS_CreateItemFromBitstream(pGame, nullptr, pBitstream, nRemainingSize, 1, &tItemSave, &nSize, ARMORY_D2S_BASE_VERSION);
    if (!pItem || nSize > nRemainingSize)
    {
        return nullptr;
    }

    pBitstream += nSize;
    nRemainingSize -= nSize;

    ITEMS_SetItemFlag(pItem, IFLAG_INIT, 1);
    ITEMS_SetItemFlag(pItem, IFLAG_INSTORE, 0);

    const int32_t nSocketedCount = tItemSave.nItemFileIndex;
    for (int32_t i = 0; i < nSocketedCount; ++i)
    {
        ITEMS_GetCompactItemDataFromBitstream(pBitstream, nRemainingSize, 1, &tItemSave);
        D2UnitStrc* pSocketed = ITEMS_CreateItemFromBitstream(pGame, nullptr, pBitstream, nRemainingSize, 1, &tItemSave, &nSize, ARMORY_D2S_BASE_VERSION);
        if (!pSocketed || nSize > nRemainingSize)
        {
            SUNIT_RemoveUnit(pGame, pItem);
            return nullptr;
        }

        pBitstream += nSize;
        nRemainingSize -= nSize;

        UNITS_ChangeAnimMode(pSocketed, IMODE_ONCURSOR);
        int32_t bPlaced = 0;
        if (!D2GAME_ITEMSOCKET_PlaceItem_6FC497E0(pGame, pItem, pSocketed->dwUnitId, pItem->dwUnitId, &bPlaced, 0, 1, 0))
        {
            SUNIT_RemoveUnit(pGame, pSocketed);
            SUNIT_RemoveUnit(pGame, pItem);
            return nullptr;
        }

        ITEMS_SetItemFlag(pSocketed, IFLAG_INIT, 1);
        ITEMS_SetItemFlag(pSocketed, IFLAG_INSTORE, 0);
        ITEMS_SetItemCMDFlag(pSocketed, 1, 0);
    }

    ITEMS_ScheduleDurabilityReplenishment(pGame, pItem);
    ITEMS_ScheduleQuantityReplenishment(pGame, pItem);
    D2GAME_ResetSomeItemFlags_6FC415F0(pGame, pItem);
    ITEMS_SetItemCMDFlag(pItem, 1, 0);
    return pItem;
}

// The item's bitstream, as the .d2s keeps it. False when it does not fit ARMORY_ITEM_MAX_BYTES.
static bool PLRARMORY_SerializeItem(D2UnitStrc* pItem, D2ArmoryHeldItem* pHeld)
{
    uint8_t aBitstream[ARMORY_ITEM_MAX_BYTES] = {};
    const size_t nSize = ITEMS_SerializeItemToBitstream(pItem, aBitstream, sizeof(aBitstream), 1, 1, 0);
    if (!nSize || nSize > sizeof(aBitstream))
    {
        return false;
    }

    pHeld->assign(aBitstream, aBitstream + nSize);
    return true;
}

// The item on the player's cursor goes into the doll of slot nSlot at nLoc, whose reference must be the item already.
// The unit is removed, as the mercenary's equip removes the cursor's item. False (nothing changed) when the doll holds
// something there or the item cannot be kept. A quest item is never kept: the quests look for it on the character, so it
// stays in the stash or inventory (the callers' fallback).
static bool PLRARMORY_HoldCursorItem(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    D2UnitStrc* pItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
    D2ArmoryHeldItem& tHeld = pArmory->tHeld[nSlot][nLoc];
    if (!pItem || !tHeld.empty() || ITEMS_IsQuestItem(pItem) || !PLRARMORY_IsItem(pItem, PLRARMORY_GetLocRef(pArmory, nSlot, nLoc)))
    {
        return false;
    }

    D2ArmoryHeldItem tBitstream;
    if (!PLRARMORY_SerializeItem(pItem, &tBitstream) || !D2GAME_RemoveItemIfOnCursor_6FC49760(pGame, pPlayer, pItem))
    {
        return false;
    }

    tHeld = std::move(tBitstream);
    return true;
}

// What the doll of slot nSlot holds at nLoc comes to the player's cursor (whose cursor must be empty). The doll keeps the
// item when its unit cannot be built.
static D2UnitStrc* PLRARMORY_GiveBackToCursor(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    D2ArmoryHeldItem& tHeld = pArmory->tHeld[nSlot][nLoc];
    if (tHeld.empty() || INVENTORY_GetCursorItem(pPlayer->pInventory))
    {
        return nullptr;
    }

    D2UnitStrc* pItem = PLRARMORY_CreateHeldItem(pGame, tHeld);
    if (!pItem)
    {
        return nullptr;
    }

    INVENTORY_SetCursorItem(pPlayer->pInventory, pItem);
    ITEMMODE_MarkItemOnCursor(pGame, pPlayer, pItem);
    tHeld.clear();
    return pItem;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// The active loadout follows what is worn

// The reference to what is worn at doll location nLoc: the player's 12, the mercenary's 4. A two-handed weapon answers for
// its right hand only. pItem receives the item.
static D2UnitStrc* PLRARMORY_GetWornItem(D2UnitStrc* pPlayer, D2UnitStrc* pMerc, int32_t nLoc)
{
    if (nLoc < ARMORY_PLAYER_LOCS)
    {
        const uint8_t nBodyLoc = (uint8_t)(BODYLOC_HEAD + nLoc);
        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
        if ((nBodyLoc == BODYLOC_LARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_RARM))
            || (nBodyLoc == BODYLOC_SWLARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_SWRARM)))
        {
            return nullptr;
        }

        return pItem;
    }

    if (!pMerc || !pMerc->pInventory)
    {
        return nullptr;
    }

    const uint8_t nBodyLoc = gnArmoryMercBodyLocs[nLoc - ARMORY_PLAYER_LOCS];
    D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nBodyLoc);
    if (nBodyLoc == BODYLOC_LARM && pItem && pItem == INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, BODYLOC_RARM))
    {
        return nullptr;
    }

    return pItem;
}

// The active mercenary loadout, when the living mercenary pMerc is of its type: only then does it follow what is worn.
static int32_t PLRARMORY_GetActiveMercSlot(const D2ArmoryStrc* pArmory, D2UnitStrc* pMerc)
{
    const int32_t nSlot = pArmory->nActiveMercSlot;
    if (!pMerc || nSlot >= ARMORY_SLOT_COUNT || !pArmory->tMercSlots[nSlot].bUsed || pArmory->tMercSlots[nSlot].nMercClass != pMerc->dwClassId)
    {
        return ARMORY_NO_ACTIVE_SLOT;
    }

    return nSlot;
}

// The active loadout of a kind that follows what is worn now: the player loadout, or the mercenary loadout (see above).
static int32_t PLRARMORY_GetFollowingSlot(const D2ArmoryStrc* pArmory, D2UnitStrc* pMerc, int32_t bMerc)
{
    if (bMerc)
    {
        return PLRARMORY_GetActiveMercSlot(pArmory, pMerc);
    }

    return pArmory->nActiveSlot < ARMORY_SLOT_COUNT ? pArmory->nActiveSlot : ARMORY_NO_ACTIVE_SLOT;
}

// Write what is worn into the active loadout of a kind (bMerc): its items only, its plan stays. A mercenary loadout
// follows only the living mercenary of its type. A location where nothing is worn keeps the item its doll holds (it was
// never worn). An item the doll holds where something else is now worn no longer belongs to the loadout: it goes to the
// stash, else the inventory. When there is no room, ARMORY_RESULT_NO_ROOM and the references are unchanged.
static D2ArmoryResult PLRARMORY_FollowWorn(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, D2ArmoryStrc* pArmory, int32_t bMerc)
{
    const int32_t nSlot = PLRARMORY_GetFollowingSlot(pArmory, pMerc, bMerc);
    if (nSlot >= ARMORY_SLOT_COUNT)
    {
        return ARMORY_RESULT_OK;
    }

    const int32_t nFirstLoc = PLRARMORY_FirstLoc(bMerc);
    const int32_t nLocCount = PLRARMORY_EndLoc(bMerc);

    D2ArmoryItemRefStrc tWorn[ARMORY_LOC_COUNT] = {};
    for (int32_t nLoc = nFirstLoc; nLoc < nLocCount; ++nLoc)
    {
        D2UnitStrc* pItem = PLRARMORY_GetWornItem(pPlayer, pMerc, nLoc);
        if (pItem)
        {
            tWorn[nLoc] = PLRARMORY_RememberItem(pArmory, pPlayer, pItem);
            if (!tWorn[nLoc].nId)
            {
                return ARMORY_RESULT_UNAVAILABLE;
            }
        }
    }

    // First what the doll gives back, so a full stash changes nothing.
    for (int32_t nLoc = nFirstLoc; nLoc < nLocCount; ++nLoc)
    {
        if (!tWorn[nLoc].nId || pArmory->tHeld[nSlot][nLoc].empty() || PLRARMORY_SameRef(PLRARMORY_GetLocRef(pArmory, nSlot, nLoc), tWorn[nLoc]))
        {
            continue;
        }

        if (!PLRARMORY_GiveBackToCursor(pGame, pPlayer, pArmory, nSlot, nLoc))
        {
            return ARMORY_RESULT_NO_ROOM;
        }

        if (!PLRARMORY_StoreCursorItem(pGame, pPlayer))
        {
            PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nLoc);
            return ARMORY_RESULT_NO_ROOM;
        }
    }

    for (int32_t nLoc = nFirstLoc; nLoc < nLocCount; ++nLoc)
    {
        if (tWorn[nLoc].nId || pArmory->tHeld[nSlot][nLoc].empty())
        {
            PLRARMORY_GetLocRefMutable(pArmory, nSlot, nLoc) = tWorn[nLoc];
        }
    }

    return ARMORY_RESULT_OK;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Load: stripping and dressing
//
// Strip: what is worn and not wanted by the loaded slot at that same location goes into the active loadout's doll, at its
// own location (the active loadout follows what is worn, so the location is its). Dress: every location of the loaded
// slot gets its item from the doll that holds it, else from the stash, cube or inventory. An item is equipped with its
// requirements checked, in passes while a pass helps; then forced (worn, inactive). What still cannot be worn is held by
// the loaded slot's doll. Nothing waits for room anywhere.

// Where an item for the loaded slot came from, to put it back when it cannot be worn this pass.
struct D2ArmoryOriginStrc
{
    int32_t nHeldSlot;          // -1: the player's stash, cube or inventory
    int32_t nHeldLoc;
};

// Bring the slot's item for a location to the cursor. ARMORY_LOC_MISSING when the character no longer has it.
static uint8_t PLRARMORY_FetchToCursor(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, const D2ArmoryItemRefStrc& tTarget, D2ArmoryOriginStrc* pOrigin)
{
    *pOrigin = { -1, -1 };

    int32_t nHeldSlot = 0;
    int32_t nHeldLoc = 0;
    if (PLRARMORY_FindHeld(pArmory, tTarget, &nHeldSlot, &nHeldLoc))
    {
        if (!PLRARMORY_GiveBackToCursor(pGame, pPlayer, pArmory, nHeldSlot, nHeldLoc))
        {
            return ARMORY_LOC_MISSING;
        }

        *pOrigin = { nHeldSlot, nHeldLoc };
        return ARMORY_LOC_OK;
    }

    D2UnitStrc* pOwner = nullptr;
    D2UnitStrc* pItem = PLRARMORY_FindItem(pGame, pPlayer, tTarget, &pOwner);
    if (!pItem || pOwner != pPlayer || pItem->dwAnimMode != IMODE_STORED || !PLRARMORY_TakeStoredItemToCursor(pGame, pPlayer, pItem))
    {
        return ARMORY_LOC_MISSING;
    }

    return ARMORY_LOC_OK;
}

// The cursor's item goes back where PLRARMORY_FetchToCursor took it from, else into the loaded slot's doll at nLoc.
static void PLRARMORY_ReturnFromCursor(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, const D2ArmoryOriginStrc& tOrigin, int32_t nSlot, int32_t nLoc)
{
    if (!INVENTORY_GetCursorItem(pPlayer->pInventory))
    {
        return;
    }

    if (tOrigin.nHeldSlot >= 0 && PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, tOrigin.nHeldSlot, tOrigin.nHeldLoc))
    {
        return;
    }

    if (tOrigin.nHeldSlot < 0 && PLRARMORY_StoreCursorItem(pGame, pPlayer))
    {
        return;
    }

    if (!PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nLoc))
    {
        // Never expected: the location of the loaded slot is free. The item stays on the cursor, where the player can
        // place it.
        PLRARMORY_StoreCursorItem(pGame, pPlayer);
    }
}

// Strip the player's locations nFirst..nLast (body locations of the hands in hand) into the active doll's nDollLoc + ...
static void PLRARMORY_StripPlayerLocs(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, const D2ArmorySlotStrc* pTarget, uint8_t nFirst, uint8_t nLast, int32_t nFirstLoc, uint8_t* pStatus)
{
    const int32_t nActive = pArmory->nActiveSlot;
    for (uint8_t nBodyLoc = nFirst; nBodyLoc <= nLast; ++nBodyLoc)
    {
        const int32_t nLoc = nFirstLoc + (nBodyLoc - nFirst);
        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
        if (!pItem || PLRARMORY_IsItem(pItem, pTarget->tPlayerItems[nLoc])
            || (nBodyLoc == BODYLOC_LARM && pItem == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_RARM)))
        {
            continue;
        }

        int32_t nItemStatus = 0;
        if (nActive >= ARMORY_SLOT_COUNT || !ITEMMODE_UnequipBodyItem(pGame, pPlayer, nBodyLoc, 0, &nItemStatus))
        {
            pStatus[nLoc] = ARMORY_LOC_NO_ROOM;
            continue;
        }

        // The active loadout's reference there is this item (it follows what is worn), and its doll has the place free.
        if (!PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nActive, nLoc) && !PLRARMORY_StoreCursorItem(pGame, pPlayer))
        {
            D2UnitStrc* pCursorItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
            if (pCursorItem)
            {
                ITEMMODE_EquipCursorItem(pGame, pPlayer, pCursorItem->dwUnitId, nBodyLoc, 1, &nItemStatus);
            }

            pStatus[nLoc] = ARMORY_LOC_NO_ROOM;
        }
    }
}

static void PLRARMORY_StripMercLocs(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, D2ArmoryStrc* pArmory, const D2ArmoryMercSlotStrc* pTarget, uint8_t* pStatus)
{
    const int32_t nActive = PLRARMORY_GetActiveMercSlot(pArmory, pMerc);
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        const D2ArmoryItemRefStrc& tTarget = pTarget->tMercItems[i];
        const uint8_t nBodyLoc = gnArmoryMercBodyLocs[i];
        D2UnitStrc* pItem = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nBodyLoc);
        if (!pItem || PLRARMORY_IsItem(pItem, tTarget)
            || (nBodyLoc == BODYLOC_LARM && pItem == INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, BODYLOC_RARM)))
        {
            continue;
        }

        if (nActive >= ARMORY_SLOT_COUNT || !PLRARMORY_TakeMercItemToCursor(pGame, pPlayer, pMerc, nBodyLoc))
        {
            pStatus[ARMORY_PLAYER_LOCS + i] = ARMORY_LOC_NO_ROOM;
            continue;
        }

        if (!PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nActive, ARMORY_PLAYER_LOCS + i) && !PLRARMORY_StoreCursorItem(pGame, pPlayer))
        {
            D2GAME_MERCS_EquipItem_6FC88D10(pGame, pPlayer, pMerc, INVENTORY_GetCursorItem(pPlayer->pInventory));
            pStatus[ARMORY_PLAYER_LOCS + i] = ARMORY_LOC_NO_ROOM;
        }
    }
}

// Dress one location of the player. bForce: the last pass, the requirements are skipped (worn, inactive, reported as
// ARMORY_LOC_REQUIREMENTS) and what still cannot be worn is held by the slot's doll (ARMORY_LOC_KEPT).
static void PLRARMORY_DressPlayerLoc(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, int32_t nSlot, const D2ArmoryItemRefStrc& tTarget, uint8_t nBodyLoc, int32_t nLoc, int32_t bForce, uint8_t* pStatus)
{
    if (!tTarget.nId || (bForce ? *pStatus != ARMORY_LOC_REQUIREMENTS : *pStatus != ARMORY_LOC_OK))
    {
        return;
    }

    int32_t nItemStatus = 0;
    D2UnitStrc* pWorn = INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, nBodyLoc);
    if (PLRARMORY_IsItem(pWorn, tTarget))
    {
        // In place: lifted and put back, so what it does on equip starts afresh after the respec. Not a belt: taking it off
        // moves the potions of its extra rows out.
        if (nBodyLoc == BODYLOC_BELT || !ITEMMODE_UnequipBodyItem(pGame, pPlayer, nBodyLoc, 0, &nItemStatus))
        {
            return;
        }

        D2UnitStrc* pCursorItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
        if (pCursorItem && !ITEMMODE_EquipCursorItem(pGame, pPlayer, pCursorItem->dwUnitId, nBodyLoc, 0, &nItemStatus))
        {
            ITEMMODE_EquipCursorItem(pGame, pPlayer, pCursorItem->dwUnitId, nBodyLoc, 1, &nItemStatus);
            *pStatus = ARMORY_LOC_REQUIREMENTS;
        }

        PLRARMORY_ReturnFromCursor(pGame, pPlayer, pArmory, { -1, -1 }, nSlot, nLoc);
        return;
    }

    if (pWorn && !(nBodyLoc == BODYLOC_LARM && pWorn == INVENTORY_GetItemFromBodyLoc(pPlayer->pInventory, BODYLOC_RARM)))
    {
        // Something the strip could not take off is still there (reported already).
        return;
    }

    D2ArmoryOriginStrc tOrigin = {};
    const uint8_t nFetched = PLRARMORY_FetchToCursor(pGame, pPlayer, pArmory, tTarget, &tOrigin);
    if (nFetched != ARMORY_LOC_OK)
    {
        *pStatus = nFetched;
        return;
    }

    D2UnitStrc* pCursorItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
    if (D2Common_10299(pPlayer, nBodyLoc, pCursorItem, bForce) == 1
        && ITEMMODE_EquipCursorItem(pGame, pPlayer, pCursorItem->dwUnitId, nBodyLoc, bForce, &nItemStatus)
        && !INVENTORY_GetCursorItem(pPlayer->pInventory))
    {
        // Forced: worn, but its requirements are not met. *pStatus stays ARMORY_LOC_REQUIREMENTS for the report.
        if (!bForce)
        {
            *pStatus = ARMORY_LOC_OK;
        }

        return;
    }

    if (!bForce)
    {
        // Tried again by the next pass, then forced.
        PLRARMORY_ReturnFromCursor(pGame, pPlayer, pArmory, tOrigin, nSlot, nLoc);
        *pStatus = ARMORY_LOC_REQUIREMENTS;
        return;
    }

    // Cannot be worn at all (hands in each other's way): the slot's own doll keeps it.
    if (!PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nLoc))
    {
        PLRARMORY_ReturnFromCursor(pGame, pPlayer, pArmory, tOrigin, nSlot, nLoc);
    }

    *pStatus = ARMORY_LOC_KEPT;
}

static void PLRARMORY_DressPlayerLocs(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, int32_t nSlot, const D2ArmorySlotStrc* pTarget, uint8_t nFirst, uint8_t nLast, int32_t nFirstLoc, int32_t bForce, uint8_t* pStatus)
{
    for (uint8_t nBodyLoc = nFirst; nBodyLoc <= nLast; ++nBodyLoc)
    {
        const int32_t nLoc = nFirstLoc + (nBodyLoc - nFirst);
        PLRARMORY_DressPlayerLoc(pGame, pPlayer, pArmory, nSlot, pTarget->tPlayerItems[nLoc], nBodyLoc, nLoc, bForce, &pStatus[nLoc]);
    }
}

// Dress one location of the mercenary. The mercenary's equip (packet 0x61's) checks the requirements itself and cannot be
// forced: what it cannot wear is held by the slot's doll on the last pass (ARMORY_LOC_KEPT).
static void PLRARMORY_DressMercLoc(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, D2ArmoryStrc* pArmory, int32_t nSlot, const D2ArmoryItemRefStrc& tTarget, int32_t nIndex, int32_t bForce, uint8_t* pStatus)
{
    if (!tTarget.nId || (bForce ? *pStatus != ARMORY_LOC_REQUIREMENTS : *pStatus != ARMORY_LOC_OK))
    {
        return;
    }

    const int32_t nLoc = ARMORY_PLAYER_LOCS + nIndex;
    const uint8_t nBodyLoc = gnArmoryMercBodyLocs[nIndex];
    D2UnitStrc* pWorn = INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nBodyLoc);
    if (PLRARMORY_IsItem(pWorn, tTarget))
    {
        if (!PLRARMORY_CanMercEquip(pMerc, pWorn))
        {
            *pStatus = ARMORY_LOC_REQUIREMENTS;
            return;
        }

        // Lifted and put back, as for the player.
        if (PLRARMORY_TakeMercItemToCursor(pGame, pPlayer, pMerc, nBodyLoc))
        {
            D2GAME_MERCS_EquipItem_6FC88D10(pGame, pPlayer, pMerc, INVENTORY_GetCursorItem(pPlayer->pInventory));
        }

        PLRARMORY_StoreCursorItem(pGame, pPlayer);
        return;
    }

    if (pWorn)
    {
        return;
    }

    D2ArmoryOriginStrc tOrigin = {};
    const uint8_t nFetched = PLRARMORY_FetchToCursor(pGame, pPlayer, pArmory, tTarget, &tOrigin);
    if (nFetched != ARMORY_LOC_OK)
    {
        *pStatus = nFetched;
        return;
    }

    D2UnitStrc* pCursorItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
    if (PLRARMORY_CanMercEquip(pMerc, pCursorItem) && D2GAME_MERCS_EquipItem_6FC88D10(pGame, pPlayer, pMerc, pCursorItem)
        && INVENTORY_GetItemFromBodyLoc(pMerc->pInventory, nBodyLoc))
    {
        // The equip copies the item onto the mercenary and removes the cursor's. The location was free: nothing comes back.
        *pStatus = ARMORY_LOC_OK;
        PLRARMORY_StoreCursorItem(pGame, pPlayer);
        return;
    }

    if (!bForce)
    {
        PLRARMORY_ReturnFromCursor(pGame, pPlayer, pArmory, tOrigin, nSlot, nLoc);
        *pStatus = ARMORY_LOC_REQUIREMENTS;
        return;
    }

    if (!PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nLoc))
    {
        PLRARMORY_ReturnFromCursor(pGame, pPlayer, pArmory, tOrigin, nSlot, nLoc);
    }

    *pStatus = ARMORY_LOC_KEPT;
}

// One dressing pass over every location of a player loadout: the first set and the other locations, then the switch set
// (swapped into the hands).
static void PLRARMORY_DressPlayerPass(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, int32_t nSlot, const D2ArmorySlotStrc* pTarget, int32_t bForce, uint8_t* pStatus)
{
    int32_t nItemStatus = 0;
    PLRARMORY_DressPlayerLocs(pGame, pPlayer, pArmory, nSlot, pTarget, BODYLOC_HEAD, BODYLOC_GLOVES, BODYLOC_HEAD - 1, bForce, pStatus);
    if (ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus))
    {
        PLRARMORY_DressPlayerLocs(pGame, pPlayer, pArmory, nSlot, pTarget, BODYLOC_RARM, BODYLOC_LARM, BODYLOC_SWRARM - 1, bForce, pStatus);
        ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus);
    }
}

// One dressing pass over the four locations of a mercenary loadout.
static void PLRARMORY_DressMercPass(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, D2ArmoryStrc* pArmory, int32_t nSlot, const D2ArmoryMercSlotStrc* pTarget, int32_t bForce, uint8_t* pStatus)
{
    for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
    {
        PLRARMORY_DressMercLoc(pGame, pPlayer, pMerc, pArmory, nSlot, pTarget->tMercItems[i], i, bForce, &pStatus[ARMORY_PLAYER_LOCS + i]);
    }
}

static int32_t PLRARMORY_CountStatus(const uint8_t* pStatus, uint8_t nStatus, int32_t bMerc)
{
    int32_t nCount = 0;
    for (int32_t nLoc = PLRARMORY_FirstLoc(bMerc); nLoc < PLRARMORY_EndLoc(bMerc); ++nLoc)
    {
        nCount += pStatus[nLoc] == nStatus;
    }

    return nCount;
}

// Whether something worn would have to come off for a loadout of a kind (its references at page locations nFirst..),
// where no active loadout of that kind can take it.
static bool PLRARMORY_NeedsActiveDoll(D2UnitStrc* pPlayer, D2UnitStrc* pMerc, const D2ArmoryItemRefStrc* pTargets, int32_t bMerc)
{
    const int32_t nFirstLoc = PLRARMORY_FirstLoc(bMerc);
    for (int32_t nLoc = nFirstLoc; nLoc < PLRARMORY_EndLoc(bMerc); ++nLoc)
    {
        D2UnitStrc* pItem = PLRARMORY_GetWornItem(pPlayer, pMerc, nLoc);
        if (pItem && !PLRARMORY_IsItem(pItem, pTargets[nLoc - nFirstLoc]))
        {
            return true;
        }
    }

    return false;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Save, clear

// Whether pPlayer's cursor is free and no trade holds its items: what moving items in and out of the dolls needs.
static bool PLRARMORY_CanMoveItems(D2GameStrc* pGame, D2UnitStrc* pPlayer)
{
    return pPlayer->pInventory && !INVENTORY_GetCursorItem(pPlayer->pInventory) && !D2GAME_PLRTRADE_IsInteractingWithPlayer(pGame, pPlayer)
        && !SUNIT_IsDead(pPlayer);
}

static D2UnitStrc* PLRARMORY_GetLivingMerc(D2GameStrc* pGame, D2UnitStrc* pPlayer)
{
    D2UnitStrc* pMerc = PLAYERPETS_GetFirstPetByType(pGame, pPlayer, PETTYPE_HIREABLE, 0);
    if (!pMerc || SUNIT_IsDead(pMerc))
    {
        return nullptr;
    }

    if (!pMerc->pInventory)
    {
        INVENTORY_AllocInventory(nullptr, pMerc);
    }

    return pMerc->pInventory ? pMerc : nullptr;
}

D2ArmoryResult __fastcall PLRARMORY_SaveSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, const char* szName)
{
    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 1);
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 1);
    if (!pSlot || !pArmory)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    if (!pArmory->tUnreadableSection.empty() || !PLRARMORY_HasItemIdStat())
    {
        return ARMORY_RESULT_UNAVAILABLE;
    }

    // Into an empty slot or the active one only: a loadout in use is emptied (Clear) first.
    if (pSlot->bUsed && nSlot != pArmory->nActiveSlot)
    {
        return ARMORY_RESULT_SLOT_IN_USE;
    }

    if (!PLRARMORY_CanMoveItems(pGame, pPlayer))
    {
        return ARMORY_RESULT_BUSY;
    }

    const D2ArmoryResult nResult = PLRARMORY_FollowWorn(pGame, pPlayer, nullptr, pArmory, 0);
    if (nResult != ARMORY_RESULT_OK)
    {
        return nResult;
    }

    D2ArmorySlotStrc tSlot = *pSlot;
    if (!PLRARMORY_RecordPlan(pPlayer, pClient, &tSlot))
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    PLRARMORY_CopyName(tSlot.szName, nSlot, 0, szName);
    if (nSlot != pArmory->nActiveSlot)
    {
        // A new loadout: what is worn (shared with the loadout active until now, which keeps referring to it), loading with
        // it the mercenary loadout active now, if any.
        for (int32_t nLoc = 0; nLoc < ARMORY_PLAYER_LOCS; ++nLoc)
        {
            D2UnitStrc* pItem = PLRARMORY_GetWornItem(pPlayer, nullptr, nLoc);
            tSlot.tPlayerItems[nLoc] = pItem ? PLRARMORY_RememberItem(pArmory, pPlayer, pItem) : D2ArmoryItemRefStrc{};
        }

        tSlot.nMercSlot = pArmory->nActiveMercSlot < ARMORY_SLOT_COUNT ? pArmory->nActiveMercSlot : ARMORY_NO_SLOT;
    }

    tSlot.bUsed = 1;
    *pSlot = tSlot;
    pArmory->nActiveSlot = (uint8_t)nSlot;
    return ARMORY_RESULT_OK;
}

D2ArmoryResult __fastcall PLRARMORY_SaveMercSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, const char* szName)
{
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 1);
    if (!pArmory || nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT || pPlayer->dwUnitType != UNIT_PLAYER)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    if (!pArmory->tUnreadableSection.empty() || !PLRARMORY_HasItemIdStat())
    {
        return ARMORY_RESULT_UNAVAILABLE;
    }

    D2UnitStrc* pMerc = PLRARMORY_GetLivingMerc(pGame, pPlayer);
    if (!pMerc)
    {
        return ARMORY_RESULT_NO_MERC;
    }

    // Into an empty slot or the active one, as the player's. The active one is the one following this mercenary.
    D2ArmoryMercSlotStrc* pMercSlot = &pArmory->tMercSlots[nSlot];
    const int32_t nActive = PLRARMORY_GetActiveMercSlot(pArmory, pMerc);
    if (pMercSlot->bUsed && nSlot != nActive)
    {
        return pMercSlot->nMercClass != pMerc->dwClassId ? ARMORY_RESULT_WRONG_MERC : ARMORY_RESULT_SLOT_IN_USE;
    }

    if (!PLRARMORY_CanMoveItems(pGame, pPlayer))
    {
        return ARMORY_RESULT_BUSY;
    }

    const D2ArmoryResult nResult = PLRARMORY_FollowWorn(pGame, pPlayer, pMerc, pArmory, 1);
    if (nResult != ARMORY_RESULT_OK)
    {
        return nResult;
    }

    D2ArmoryMercSlotStrc tMercSlot = *pMercSlot;
    PLRARMORY_CopyName(tMercSlot.szName, nSlot, 1, szName);
    if (nSlot != nActive)
    {
        for (int32_t i = 0; i < ARMORY_MERC_LOCS; ++i)
        {
            D2UnitStrc* pItem = PLRARMORY_GetWornItem(pPlayer, pMerc, ARMORY_PLAYER_LOCS + i);
            tMercSlot.tMercItems[i] = pItem ? PLRARMORY_RememberItem(pArmory, pPlayer, pItem) : D2ArmoryItemRefStrc{};
        }
    }

    tMercSlot.nMercClass = (uint16_t)pMerc->dwClassId;
    tMercSlot.bUsed = 1;
    *pMercSlot = tMercSlot;
    pArmory->nActiveMercSlot = (uint8_t)nSlot;
    return ARMORY_RESULT_OK;
}

D2ArmoryResult __fastcall PLRARMORY_ClearSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, int32_t bMerc)
{
    D2ArmorySlotStrc* pSlot = PLRARMORY_GetSlot(pPlayer, nSlot, 0);
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 0);
    if (nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    if (!pSlot || !pArmory)
    {
        return ARMORY_RESULT_OK;
    }

    if (!pArmory->tUnreadableSection.empty())
    {
        return ARMORY_RESULT_UNAVAILABLE;
    }

    if (!PLRARMORY_CanMoveItems(pGame, pPlayer))
    {
        return ARMORY_RESULT_BUSY;
    }

    // What the doll holds goes to the stash, else the inventory. When something does not fit, what went is taken back.
    // A held item that cannot be built again (the cursor is empty, so that is the only reason) is set aside, kept in the
    // save, so that it does not keep the loadout from being emptied.
    const int32_t nFirstLoc = PLRARMORY_FirstLoc(bMerc);
    const int32_t nEndLoc = PLRARMORY_EndLoc(bMerc);
    D2UnitStrc* pGivenBack[ARMORY_LOC_COUNT] = {};
    bool bDamaged[ARMORY_LOC_COUNT] = {};
    bool bAnyDamaged = false;
    for (int32_t nLoc = nFirstLoc; nLoc < nEndLoc; ++nLoc)
    {
        if (pArmory->tHeld[nSlot][nLoc].empty())
        {
            continue;
        }

        D2UnitStrc* pItem = PLRARMORY_GiveBackToCursor(pGame, pPlayer, pArmory, nSlot, nLoc);
        if (!pItem && !INVENTORY_GetCursorItem(pPlayer->pInventory))
        {
            bDamaged[nLoc] = true;
            bAnyDamaged = true;
            continue;
        }

        if (pItem && PLRARMORY_StoreCursorItem(pGame, pPlayer))
        {
            pGivenBack[nLoc] = pItem;
            continue;
        }

        if (pItem)
        {
            PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nLoc);
        }

        for (int32_t nBack = nFirstLoc; nBack < nLoc; ++nBack)
        {
            if (pGivenBack[nBack] && PLRARMORY_TakeStoredItemToCursor(pGame, pPlayer, pGivenBack[nBack]))
            {
                PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nBack);
            }
        }

        return ARMORY_RESULT_NO_ROOM;
    }

    for (int32_t nLoc = nFirstLoc; nLoc < nEndLoc; ++nLoc)
    {
        if (bDamaged[nLoc])
        {
            pArmory->tDamaged.push_back(std::move(pArmory->tHeld[nSlot][nLoc]));
            pArmory->tHeld[nSlot][nLoc].clear();
        }
    }

    if (bMerc)
    {
        PLRARMORY_ResetSlot(&pArmory->tMercSlots[nSlot]);
        if (pArmory->nActiveMercSlot == nSlot)
        {
            pArmory->nActiveMercSlot = ARMORY_NO_ACTIVE_SLOT;
        }

        // The player loadouts that loaded it with them no longer do.
        for (D2ArmorySlotStrc& tSlot : pArmory->tSlots)
        {
            if (tSlot.nMercSlot == nSlot)
            {
                tSlot.nMercSlot = ARMORY_NO_SLOT;
            }
        }
    }
    else
    {
        PLRARMORY_ResetSlot(pSlot);
        if (pArmory->nActiveSlot == nSlot)
        {
            pArmory->nActiveSlot = ARMORY_NO_ACTIVE_SLOT;
        }
    }

    return bAnyDamaged ? ARMORY_RESULT_CLEARED_DAMAGED : ARMORY_RESULT_OK;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Doll editing, at the armory object

constexpr int32_t ARMORY_OBJECT_REACH = 10;

static D2ArmoryResult PLRARMORY_CanEditDoll(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    if (nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT || nLoc < 0 || nLoc >= ARMORY_LOC_COUNT)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    if (!pArmory->tUnreadableSection.empty() || !PLRARMORY_HasItemIdStat())
    {
        return ARMORY_RESULT_UNAVAILABLE;
    }

    D2UnitStrc* pObject = pArmory->nObjectGUID >= 0 ? SUNIT_GetServerUnit(pGame, UNIT_OBJECT, pArmory->nObjectGUID) : nullptr;
    if (!pObject || !UNITS_GetRoom(pObject) || !UNITS_GetRoom(pPlayer)
        || DUNGEON_GetLevelIdFromRoom(UNITS_GetRoom(pObject)) != DUNGEON_GetLevelIdFromRoom(UNITS_GetRoom(pPlayer))
        || UNITS_GetDistanceToOtherUnit(pPlayer, pObject) > ARMORY_OBJECT_REACH)
    {
        return ARMORY_RESULT_NOT_AT_OBJECT;
    }

    if (PLRARMORY_IsMercLoc(nLoc) ? nSlot == pArmory->nActiveMercSlot : nSlot == pArmory->nActiveSlot)
    {
        return ARMORY_RESULT_ACTIVE_SLOT;
    }

    if (!pPlayer->pInventory || D2GAME_PLRTRADE_IsInteractingWithPlayer(pGame, pPlayer) || SUNIT_IsDead(pPlayer))
    {
        return ARMORY_RESULT_BUSY;
    }

    return ARMORY_RESULT_OK;
}

// What a mercenary of the loadout's type may wear at a location (the slot type and its class, not the requirements).
static bool PLRARMORY_FitsMercLoc(D2UnitStrc* pItem, uint8_t nBodyLoc, int32_t nMercClass)
{
    if (!ITEMS_CanBeEquipped(pItem) || !ITEMS_CheckBodyLocation(pItem, nBodyLoc) || !PLRARMORY_MercClassTakes(nMercClass, pItem))
    {
        return false;
    }

    switch (nBodyLoc)
    {
    case BODYLOC_HEAD:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_HELM);
    case BODYLOC_TORSO:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_ARMOR);
    case BODYLOC_RARM:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_WEAPON);
    case BODYLOC_LARM:
        return ITEMS_CheckItemTypeId(pItem, ITEMTYPE_SHIELD);
    default:
        return false;
    }
}

// Whether the item takes both hands, as the doll sees it: a two-handed weapon that is not a barbarian's one-or-two-handed
// sword. A bow and its quiver go together.
static bool PLRARMORY_IsTwoHandedClass(int32_t nClassId, int32_t nPlayerClass)
{
    D2ItemsTxt* pItemsTxtRecord = DATATBLS_GetItemsTxtRecord(nClassId);
    return pItemsTxtRecord && pItemsTxtRecord->n2Handed && !(pItemsTxtRecord->n1or2Handed && nPlayerClass == PCLASS_BARBARIAN);
}

static bool PLRARMORY_IsQuiverClass(int32_t nClassId)
{
    D2ItemsTxt* pItemsTxtRecord = DATATBLS_GetItemsTxtRecord(nClassId);
    return pItemsTxtRecord && (pItemsTxtRecord->wType[0] == ITEMTYPE_BOW_QUIVER || pItemsTxtRecord->wType[0] == ITEMTYPE_CROSSBOW_QUIVER);
}

// Whether the item may go into doll location nLoc of page nSlot: the slot type, and the other hand of the same set; for a
// mercenary loadout, what its type may wear (nMercClass).
static bool PLRARMORY_FitsDollLoc(D2UnitStrc* pPlayer, const D2ArmorySlotStrc* pSlot, int32_t nMercClass, D2UnitStrc* pItem, int32_t nLoc)
{
    if (PLRARMORY_IsMercLoc(nLoc))
    {
        return !ITEMS_IsQuestItem(pItem) && PLRARMORY_FitsMercLoc(pItem, gnArmoryMercBodyLocs[nLoc - ARMORY_PLAYER_LOCS], nMercClass);
    }

    const uint8_t nBodyLoc = (uint8_t)(BODYLOC_HEAD + nLoc);
    if (ITEMS_IsQuestItem(pItem) || !ITEMS_CanBeEquipped(pItem) || !ITEMS_CheckBodyLocation(pItem, nBodyLoc))
    {
        return false;
    }

    int32_t nOtherLoc = -1;
    switch (nBodyLoc)
    {
    case BODYLOC_RARM: nOtherLoc = BODYLOC_LARM - 1; break;
    case BODYLOC_LARM: nOtherLoc = BODYLOC_RARM - 1; break;
    case BODYLOC_SWRARM: nOtherLoc = BODYLOC_SWLARM - 1; break;
    case BODYLOC_SWLARM: nOtherLoc = BODYLOC_SWRARM - 1; break;
    default: return true;
    }

    const D2ArmoryItemRefStrc& tOther = pSlot->tPlayerItems[nOtherLoc];
    if (!tOther.nId)
    {
        return true;
    }

    const int32_t nPlayerClass = pPlayer->dwClassId;
    const bool bItemTwoHanded = PLRARMORY_IsTwoHandedClass(pItem->dwClassId, nPlayerClass);
    const bool bOtherTwoHanded = PLRARMORY_IsTwoHandedClass(tOther.nClassId, nPlayerClass);
    if (!bItemTwoHanded && !bOtherTwoHanded)
    {
        return true;
    }

    // A bow or crossbow with its quiver.
    return (bItemTwoHanded && PLRARMORY_IsQuiverClass(tOther.nClassId)) || (bOtherTwoHanded && PLRARMORY_IsQuiverClass(pItem->dwClassId));
}

D2ArmoryResult __fastcall PLRARMORY_DollPut(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, int32_t nLoc)
{
    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 1);
    if (!pArmory)
    {
        return ARMORY_RESULT_BAD_SLOT;
    }

    const D2ArmoryResult nResult = PLRARMORY_CanEditDoll(pGame, pPlayer, pArmory, nSlot, nLoc);
    if (nResult != ARMORY_RESULT_OK)
    {
        return nResult;
    }

    D2UnitStrc* pItem = INVENTORY_GetCursorItem(pPlayer->pInventory);
    D2ArmorySlotStrc* pSlot = &pArmory->tSlots[nSlot];
    D2ArmoryMercSlotStrc* pMercSlot = &pArmory->tMercSlots[nSlot];
    const bool bMerc = PLRARMORY_IsMercLoc(nLoc);

    // An empty mercenary loadout takes the type of the living mercenary.
    int32_t nMercClass = pMercSlot->nMercClass;
    if (bMerc && !pMercSlot->bUsed)
    {
        D2UnitStrc* pMerc = PLRARMORY_GetLivingMerc(pGame, pPlayer);
        if (!pMerc)
        {
            return ARMORY_RESULT_NO_MERC;
        }

        nMercClass = pMerc->dwClassId;
    }

    if (!pItem || !PLRARMORY_FitsDollLoc(pPlayer, pSlot, nMercClass, pItem, nLoc))
    {
        return ARMORY_RESULT_WRONG_LOCATION;
    }

    // An empty slot starts as a loadout with no items: a player loadout with the character's current plan, a mercenary
    // loadout for the living mercenary's type.
    if (bMerc && !pMercSlot->bUsed)
    {
        PLRARMORY_ResetSlot(pMercSlot);
        PLRARMORY_CopyName(pMercSlot->szName, nSlot, 1, nullptr);
        pMercSlot->nMercClass = (uint16_t)nMercClass;
        pMercSlot->bUsed = 1;
    }
    else if (!bMerc && !pSlot->bUsed)
    {
        D2ArmorySlotStrc tSlot = {};
        PLRARMORY_ResetSlot(&tSlot);
        if (!PLRARMORY_RecordPlan(pPlayer, pClient, &tSlot))
        {
            return ARMORY_RESULT_BAD_SLOT;
        }

        PLRARMORY_CopyName(tSlot.szName, nSlot, 0, nullptr);
        tSlot.bUsed = 1;
        *pSlot = tSlot;
    }

    // What the doll held there is built first: when it cannot be, nothing changes.
    D2UnitStrc* pPrevious = nullptr;
    D2ArmoryHeldItem& tHeld = pArmory->tHeld[nSlot][nLoc];
    if (!tHeld.empty())
    {
        pPrevious = PLRARMORY_CreateHeldItem(pGame, tHeld);
        if (!pPrevious)
        {
            return ARMORY_RESULT_DAMAGED_ITEM;
        }
    }

    D2ArmoryItemRefStrc& tRef = PLRARMORY_GetLocRefMutable(pArmory, nSlot, nLoc);
    const D2ArmoryItemRefStrc tPreviousRef = tRef;
    const D2ArmoryHeldItem tPreviousHeld = tHeld;
    tRef = PLRARMORY_RememberItem(pArmory, pPlayer, pItem);
    tHeld.clear();
    if (!tRef.nId || !PLRARMORY_HoldCursorItem(pGame, pPlayer, pArmory, nSlot, nLoc))
    {
        tRef = tPreviousRef;
        tHeld = tPreviousHeld;
        if (pPrevious)
        {
            SUNIT_RemoveUnit(pGame, pPrevious);
        }

        return ARMORY_RESULT_WRONG_LOCATION;
    }

    if (pPrevious)
    {
        INVENTORY_SetCursorItem(pPlayer->pInventory, pPrevious);
        ITEMMODE_MarkItemOnCursor(pGame, pPlayer, pPrevious);
    }

    // One item, one location of the loadout.
    for (int32_t nOtherLoc = PLRARMORY_FirstLoc(bMerc); nOtherLoc < PLRARMORY_EndLoc(bMerc); ++nOtherLoc)
    {
        D2ArmoryItemRefStrc& tOtherRef = PLRARMORY_GetLocRefMutable(pArmory, nSlot, nOtherLoc);
        if (nOtherLoc != nLoc && pArmory->tHeld[nSlot][nOtherLoc].empty() && PLRARMORY_SameRef(tOtherRef, tRef))
        {
            tOtherRef = {};
        }
    }

    return ARMORY_RESULT_OK;
}

D2ArmoryResult __fastcall PLRARMORY_DollTake(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, int32_t nLoc)
{
    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 0);
    if (!pArmory)
    {
        return ARMORY_RESULT_EMPTY_SLOT;
    }

    const D2ArmoryResult nResult = PLRARMORY_CanEditDoll(pGame, pPlayer, pArmory, nSlot, nLoc);
    if (nResult != ARMORY_RESULT_OK)
    {
        return nResult;
    }

    if (INVENTORY_GetCursorItem(pPlayer->pInventory))
    {
        return ARMORY_RESULT_BUSY;
    }

    if (pArmory->tHeld[nSlot][nLoc].empty())
    {
        return ARMORY_RESULT_EMPTY_SLOT;
    }

    // The cursor is empty: the held item cannot be built again.
    if (!PLRARMORY_GiveBackToCursor(pGame, pPlayer, pArmory, nSlot, nLoc))
    {
        return ARMORY_RESULT_DAMAGED_ITEM;
    }

    // Taken off the doll: the loadout no longer has an item there.
    PLRARMORY_GetLocRefMutable(pArmory, nSlot, nLoc) = {};
    return ARMORY_RESULT_OK;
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

// Whether mercenary loadout nSlot can be loaded onto pMerc now: ARMORY_RESULT_OK, or why not. What the active mercenary
// loadout follows is written into it (FollowWorn).
static D2ArmoryResult PLRARMORY_PrepareMercLoad(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, D2ArmoryStrc* pArmory, int32_t nSlot)
{
    const D2ArmoryMercSlotStrc* pMercSlot = &pArmory->tMercSlots[nSlot];
    if (!pMerc)
    {
        return ARMORY_RESULT_NO_MERC;
    }

    if (pMercSlot->nMercClass != pMerc->dwClassId)
    {
        return ARMORY_RESULT_WRONG_MERC;
    }

    // The active mercenary loadout takes what the mercenary wears now. Without one, nothing worn may have to come off.
    if (PLRARMORY_GetActiveMercSlot(pArmory, pMerc) >= ARMORY_SLOT_COUNT && PLRARMORY_NeedsActiveDoll(pPlayer, pMerc, pMercSlot->tMercItems, 1))
    {
        return ARMORY_RESULT_NO_ACTIVE_SLOT;
    }

    return PLRARMORY_FollowWorn(pGame, pPlayer, pMerc, pArmory, 1);
}

// Strip and dress the mercenary as mercenary loadout nSlot says (PLRARMORY_PrepareMercLoad said yes). pStatus: the page's 16.
static void PLRARMORY_LoadMercItems(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2UnitStrc* pMerc, D2ArmoryStrc* pArmory, int32_t nSlot, uint8_t* pStatus)
{
    // The references are read from a copy: the dolls change below, the slot's references do not.
    const D2ArmoryMercSlotStrc tMercSlot = pArmory->tMercSlots[nSlot];
    PLRARMORY_StripMercLocs(pGame, pPlayer, pMerc, pArmory, &tMercSlot, pStatus);

    int32_t nFailed = INT32_MAX;
    for (;;)
    {
        PLRARMORY_DressMercPass(pGame, pPlayer, pMerc, pArmory, nSlot, &tMercSlot, 0, pStatus);
        const int32_t nNowFailed = PLRARMORY_CountStatus(pStatus, ARMORY_LOC_REQUIREMENTS, 1);
        if (!nNowFailed || nNowFailed >= nFailed)
        {
            break;
        }

        nFailed = nNowFailed;
        for (int32_t nLoc = ARMORY_PLAYER_LOCS; nLoc < ARMORY_LOC_COUNT; ++nLoc)
        {
            if (pStatus[nLoc] == ARMORY_LOC_REQUIREMENTS)
            {
                pStatus[nLoc] = ARMORY_LOC_OK;
            }
        }
    }

    PLRARMORY_DressMercPass(pGame, pPlayer, pMerc, pArmory, nSlot, &tMercSlot, 1, pStatus);
    pArmory->nActiveMercSlot = (uint8_t)nSlot;
}

// The report's locations and result from the page's 16 statuses.
static void PLRARMORY_FinishReport(D2ArmoryLoadReportStrc* pReport, const uint8_t* pStatus)
{
    memcpy(pReport->nPlayerLocs, pStatus, ARMORY_PLAYER_LOCS);
    memcpy(pReport->nMercLocs, &pStatus[ARMORY_PLAYER_LOCS], ARMORY_MERC_LOCS);
    pReport->nResult = ARMORY_RESULT_OK;
    if (pReport->nUnspentStatPoints || pReport->nUnspentSkillPoints)
    {
        pReport->nResult = ARMORY_RESULT_PARTIAL;
    }

    for (int32_t nLoc = 0; nLoc < ARMORY_LOC_COUNT; ++nLoc)
    {
        if (pStatus[nLoc] != ARMORY_LOC_OK)
        {
            pReport->nResult = ARMORY_RESULT_PARTIAL;
        }
    }
}

static void PLRARMORY_StartLoadCooldown(D2ArmoryStrc* pArmory)
{
    pArmory->dwLastLoadTick = GetTickCount();
    if (!pArmory->dwLastLoadTick)
    {
        pArmory->dwLastLoadTick = 1;
    }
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
    if (!pArmory->tUnreadableSection.empty() || !PLRARMORY_HasItemIdStat())
    {
        pReport->nResult = ARMORY_RESULT_UNAVAILABLE;
        return pReport->nResult;
    }

    // The active loadout takes what is worn now. Without one, nothing worn may have to come off.
    if (pArmory->nActiveSlot >= ARMORY_SLOT_COUNT && PLRARMORY_NeedsActiveDoll(pPlayer, nullptr, pSlot->tPlayerItems, 0))
    {
        pReport->nResult = ARMORY_RESULT_NO_ACTIVE_SLOT;
        return pReport->nResult;
    }

    pReport->nResult = PLRARMORY_FollowWorn(pGame, pPlayer, nullptr, pArmory, 0);
    if (pReport->nResult != ARMORY_RESULT_OK)
    {
        return pReport->nResult;
    }

    PLRARMORY_StartLoadCooldown(pArmory);

    // The references are read from a copy: the dolls change below, the slot's references do not.
    const D2ArmorySlotStrc tSlot = *pSlot;
    uint8_t nStatus[ARMORY_LOC_COUNT] = {};

    // 0. End what the player's skills did before the respec (buffs and auras on everyone, summons below).
    PLRARMORY_RemoveSkillStates(pGame, pPlayer);

    // 1. Points, so the requirements of the items equipped next see the final attributes.
    PLRARMORY_ResetStatPoints(pPlayer, pCharStatsTxtRecord);
    PLRARMORY_ResetSkillPoints(pPlayer, pClient);
    pReport->nUnspentStatPoints = (uint16_t)PLRARMORY_SpendStatPoints(pPlayer, &tSlot);
    pReport->nUnspentSkillPoints = (uint16_t)PLRARMORY_SpendSkillPoints(pPlayer, &tSlot);
    PLRARMORY_RemoveSummons(pGame, pPlayer);

    // 2. Strip what the slot does not want where it is worn, into the active loadout's doll.
    int32_t nItemStatus = 0;
    PLRARMORY_StripPlayerLocs(pGame, pPlayer, pArmory, &tSlot, BODYLOC_HEAD, BODYLOC_GLOVES, BODYLOC_HEAD - 1, nStatus);
    if (ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus))
    {
        PLRARMORY_StripPlayerLocs(pGame, pPlayer, pArmory, &tSlot, BODYLOC_RARM, BODYLOC_LARM, BODYLOC_SWRARM - 1, nStatus);
        ITEMMODE_SwapWeaponSets(pGame, pPlayer, &nItemStatus);
    }

    // 3. Dress, in passes while a pass helps (an item's bonus can meet another's requirements), then forced.
    int32_t nFailed = INT32_MAX;
    for (;;)
    {
        PLRARMORY_DressPlayerPass(pGame, pPlayer, pArmory, nSlot, &tSlot, 0, nStatus);
        const int32_t nNowFailed = PLRARMORY_CountStatus(nStatus, ARMORY_LOC_REQUIREMENTS, 0);
        if (!nNowFailed || nNowFailed >= nFailed)
        {
            break;
        }

        nFailed = nNowFailed;
        for (int32_t nLoc = 0; nLoc < ARMORY_PLAYER_LOCS; ++nLoc)
        {
            if (nStatus[nLoc] == ARMORY_LOC_REQUIREMENTS)
            {
                nStatus[nLoc] = ARMORY_LOC_OK;
            }
        }
    }

    PLRARMORY_DressPlayerPass(pGame, pPlayer, pArmory, nSlot, &tSlot, 1, nStatus);
    pArmory->nActiveSlot = (uint8_t)nSlot;

    // 4. The linked mercenary loadout, when the mercenary is alive and of its type. Otherwise the mercenary is left as it
    // is, and its four locations say why.
    if (tSlot.nMercSlot < ARMORY_SLOT_COUNT && pArmory->tMercSlots[tSlot.nMercSlot].bUsed)
    {
        D2UnitStrc* pMerc = PLRARMORY_GetLivingMerc(pGame, pPlayer);
        uint8_t nSkipped = ARMORY_LOC_OK;
        switch (PLRARMORY_PrepareMercLoad(pGame, pPlayer, pMerc, pArmory, tSlot.nMercSlot))
        {
        case ARMORY_RESULT_OK:
            PLRARMORY_LoadMercItems(pGame, pPlayer, pMerc, pArmory, tSlot.nMercSlot, nStatus);
            break;
        case ARMORY_RESULT_NO_MERC: nSkipped = ARMORY_LOC_NO_MERC; break;
        case ARMORY_RESULT_WRONG_MERC: nSkipped = ARMORY_LOC_WRONG_MERC; break;
        case ARMORY_RESULT_NO_ACTIVE_SLOT: nSkipped = ARMORY_LOC_NO_ACTIVE; break;
        default: nSkipped = ARMORY_LOC_NO_ROOM; break;
        }

        if (nSkipped != ARMORY_LOC_OK)
        {
            memset(&nStatus[ARMORY_PLAYER_LOCS], nSkipped, ARMORY_MERC_LOCS);
        }
    }

    // 5. Skills to select and hotkeys, now that the skills and the weapons are what the loadout says.
    PLRARMORY_ApplyBindings(pGame, pPlayer, pClient, &tSlot);

    UNITS_RefreshInventory(pPlayer, 1);
    D2GAME_UpdatePlayerVitals_6FC4B240(pGame, pPlayer);
    PLRARMORY_ClampVitals(pPlayer);

    PLRARMORY_FinishReport(pReport, nStatus);
    return pReport->nResult;
}

D2ArmoryResult __fastcall PLRARMORY_LoadMercSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, D2ArmoryLoadReportStrc* pReport)
{
    *pReport = {};

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__), 0);
    if (nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT || pPlayer->dwUnitType != UNIT_PLAYER)
    {
        pReport->nResult = ARMORY_RESULT_BAD_SLOT;
        return pReport->nResult;
    }

    if (!pArmory || !pArmory->tMercSlots[nSlot].bUsed)
    {
        pReport->nResult = ARMORY_RESULT_EMPTY_SLOT;
        return pReport->nResult;
    }

    pReport->nResult = PLRARMORY_CanLoad(pGame, pPlayer);
    if (pReport->nResult != ARMORY_RESULT_OK)
    {
        return pReport->nResult;
    }

    if (!pArmory->tUnreadableSection.empty() || !PLRARMORY_HasItemIdStat())
    {
        pReport->nResult = ARMORY_RESULT_UNAVAILABLE;
        return pReport->nResult;
    }

    D2UnitStrc* pMerc = PLRARMORY_GetLivingMerc(pGame, pPlayer);
    pReport->nResult = PLRARMORY_PrepareMercLoad(pGame, pPlayer, pMerc, pArmory, nSlot);
    if (pReport->nResult != ARMORY_RESULT_OK)
    {
        return pReport->nResult;
    }

    PLRARMORY_StartLoadCooldown(pArmory);

    uint8_t nStatus[ARMORY_LOC_COUNT] = {};
    PLRARMORY_LoadMercItems(pGame, pPlayer, pMerc, pArmory, nSlot, nStatus);
    UNITS_RefreshInventory(pPlayer, 1);

    PLRARMORY_FinishReport(pReport, nStatus);
    return pReport->nResult;
}

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Packets

static void PLRARMORY_SendPacket(D2ClientStrc* pClient, D2ArmoryPacketSrv12* pPacket)
{
    pPacket->nHeader = ARMORY_SERVER_PACKET;
    D2GAME_PACKETS_SendPacket_6FC3C710(pClient, pPacket, sizeof(*pPacket));
}

// The active loadout is what is worn: its doll shows what it holds at a location, else the worn item there. False when the
// location is not shown that way (not the active loadout of its kind, or a mercenary loadout without a living mercenary
// of its type).
static bool PLRARMORY_GetActiveView(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc, D2UnitStrc** ppWorn)
{
    *ppWorn = nullptr;
    const int32_t bMerc = PLRARMORY_IsMercLoc(nLoc);
    D2UnitStrc* pMerc = bMerc ? PLRARMORY_GetLivingMerc(pGame, pPlayer) : nullptr;
    if (nSlot != PLRARMORY_GetFollowingSlot(pArmory, pMerc, bMerc) || !PLRARMORY_IsLocSlotUsed(pArmory, nSlot, nLoc))
    {
        return false;
    }

    *ppWorn = PLRARMORY_GetWornItem(pPlayer, pMerc, nLoc);
    return true;
}

// Where the item of slot nSlot's location nLoc is (D2ArmoryPlace, with the holding loadout in the high nibble).
static uint8_t PLRARMORY_GetPlace(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc)
{
    D2UnitStrc* pWorn = nullptr;
    if (PLRARMORY_GetActiveView(pGame, pPlayer, pArmory, nSlot, nLoc, &pWorn))
    {
        if (!pArmory->tHeld[nSlot][nLoc].empty())
        {
            return ARMORY_PLACE_HELD;
        }

        if (pWorn)
        {
            return nLoc < ARMORY_PLAYER_LOCS ? ARMORY_PLACE_WORN : ARMORY_PLACE_MERC_WORN;
        }

        return ARMORY_PLACE_EMPTY;
    }

    const D2ArmoryItemRefStrc& tRef = PLRARMORY_GetLocRef(pArmory, nSlot, nLoc);
    if (!tRef.nId || !PLRARMORY_IsLocSlotUsed(pArmory, nSlot, nLoc))
    {
        return ARMORY_PLACE_EMPTY;
    }

    if (!pArmory->tHeld[nSlot][nLoc].empty())
    {
        return ARMORY_PLACE_HELD;
    }

    int32_t nHolderSlot = 0;
    int32_t nHolderLoc = 0;
    if (PLRARMORY_FindHeld(pArmory, tRef, &nHolderSlot, &nHolderLoc))
    {
        return (uint8_t)((PLRARMORY_IsMercLoc(nHolderLoc) ? ARMORY_PLACE_OTHER_MERC_DOLL : ARMORY_PLACE_OTHER_DOLL) | (nHolderSlot << 4));
    }

    D2UnitStrc* pOwner = nullptr;
    D2UnitStrc* pItem = PLRARMORY_FindItem(pGame, pPlayer, tRef, &pOwner);
    if (!pItem)
    {
        return ARMORY_PLACE_MISSING;
    }

    if (pItem->dwAnimMode == IMODE_EQUIP)
    {
        return pOwner == pPlayer ? ARMORY_PLACE_WORN : ARMORY_PLACE_MERC_WORN;
    }

    return ARMORY_PLACE_STORED;
}

// The bitstream of the item slot nSlot's location nLoc refers to: held by a doll, or found on the character. Empty: none.
static void PLRARMORY_GetLocItemBitstream(D2GameStrc* pGame, D2UnitStrc* pPlayer, const D2ArmoryStrc* pArmory, int32_t nSlot, int32_t nLoc, D2ArmoryHeldItem* pBitstream)
{
    pBitstream->clear();

    D2UnitStrc* pWorn = nullptr;
    if (PLRARMORY_GetActiveView(pGame, pPlayer, pArmory, nSlot, nLoc, &pWorn))
    {
        if (!pArmory->tHeld[nSlot][nLoc].empty())
        {
            *pBitstream = pArmory->tHeld[nSlot][nLoc];
        }
        else if (pWorn)
        {
            PLRARMORY_SerializeItem(pWorn, pBitstream);
        }

        return;
    }

    const D2ArmoryItemRefStrc& tRef = PLRARMORY_GetLocRef(pArmory, nSlot, nLoc);
    if (!PLRARMORY_IsLocSlotUsed(pArmory, nSlot, nLoc) || !tRef.nId)
    {
        return;
    }

    int32_t nHeldSlot = 0;
    int32_t nHeldLoc = 0;
    if (PLRARMORY_FindHeld(pArmory, tRef, &nHeldSlot, &nHeldLoc))
    {
        *pBitstream = pArmory->tHeld[nHeldSlot][nHeldLoc];
        return;
    }

    D2UnitStrc* pOwner = nullptr;
    if (D2UnitStrc* pItem = PLRARMORY_FindItem(pGame, pPlayer, tRef, &pOwner))
    {
        PLRARMORY_SerializeItem(pItem, pBitstream);
    }
}

static uint32_t PLRARMORY_HashBitstream(const D2ArmoryHeldItem& tBitstream)
{
    if (tBitstream.empty())
    {
        return 0;
    }

    // FNV-1a; never 0 for a bitstream.
    uint32_t dwHash = 2166136261u;
    for (uint8_t nByte : tBitstream)
    {
        dwHash = (dwHash ^ nByte) * 16777619u;
    }

    return dwHash ? dwHash : 1;
}

// Packets ITEM_DATA for every location whose item is not what the client was last sent.
static void PLRARMORY_SendSlotItems(D2GameStrc* pGame, D2UnitStrc* pPlayer, D2ClientStrc* pClient, D2ArmoryStrc* pArmory, int32_t nSlot)
{
    D2ArmoryHeldItem tBitstream;
    for (int32_t nLoc = 0; nLoc < ARMORY_LOC_COUNT; ++nLoc)
    {
        PLRARMORY_GetLocItemBitstream(pGame, pPlayer, pArmory, nSlot, nLoc, &tBitstream);
        const uint32_t dwHash = PLRARMORY_HashBitstream(tBitstream);
        if (dwHash == pArmory->dwSentItemHash[nSlot][nLoc])
        {
            continue;
        }

        pArmory->dwSentItemHash[nSlot][nLoc] = dwHash;

        const int32_t nTotal = (int32_t)tBitstream.size();
        int32_t nOffset = 0;
        do
        {
            D2ArmoryPacketSrv12 tPacket = {};
            tPacket.nType = ARMORY_SRV_ITEM_DATA;
            tPacket.nSlot = (uint8_t)nSlot;
            tPacket.tItemData.nLoc = (uint8_t)nLoc;
            tPacket.tItemData.nOffset = (uint16_t)nOffset;
            tPacket.tItemData.nTotal = (uint16_t)nTotal;
            const int32_t nCount = std::min(nTotal - nOffset, ARMORY_ITEM_BYTES_PER_PACKET);
            if (nCount > 0)
            {
                memcpy(tPacket.tItemData.nBytes, tBitstream.data() + nOffset, nCount);
            }

            PLRARMORY_SendPacket(pClient, &tPacket);
            nOffset += std::max(nCount, 1);
        }
        while (nOffset < nTotal);
    }
}

void __fastcall PLRARMORY_SendSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot)
{
    D2ClientStrc* pClient = SUNIT_GetClientFromPlayer(pPlayer, __FILE__, __LINE__);
    if (!pClient || nSlot < 0 || nSlot >= ARMORY_SLOT_COUNT)
    {
        return;
    }

    D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(pClient, 0);
    D2ArmorySlotStrc tSlot = {};
    D2ArmoryMercSlotStrc tMercSlot = {};
    if (pArmory)
    {
        tSlot = pArmory->tSlots[nSlot];
        tMercSlot = pArmory->tMercSlots[nSlot];
    }

    // The player loadout; the linked mercenary loadout in the high nibble of bUsed.
    D2ArmoryPacketSrv12 tPacket = {};
    tPacket.nType = ARMORY_SRV_SLOT_HEADER;
    tPacket.nSlot = (uint8_t)nSlot;
    tPacket.tHeader.bUsed = tSlot.bUsed ? ARMORY_SLOT_USED : 0;
    if (tSlot.bUsed && pArmory->nActiveSlot == nSlot)
    {
        tPacket.tHeader.bUsed |= ARMORY_SLOT_ACTIVE;
    }

    if (tSlot.bUsed && tSlot.nMercSlot < ARMORY_SLOT_COUNT)
    {
        tPacket.tHeader.bUsed |= (uint8_t)((tSlot.nMercSlot + 1) << 4);
    }

    memcpy(tPacket.tHeader.szName, tSlot.szName, sizeof(tPacket.tHeader.szName));
    memcpy(tPacket.tHeader.nStatPoints, tSlot.nStatPoints, sizeof(tPacket.tHeader.nStatPoints));
    PLRARMORY_SendPacket(pClient, &tPacket);

    // The mercenary loadout.
    tPacket = {};
    tPacket.nType = ARMORY_SRV_MERC_HEADER;
    tPacket.nSlot = (uint8_t)nSlot;
    tPacket.tMercHeader.bUsed = tMercSlot.bUsed ? ARMORY_SLOT_USED : 0;
    if (tMercSlot.bUsed && pArmory->nActiveMercSlot == nSlot)
    {
        tPacket.tMercHeader.bUsed |= ARMORY_SLOT_ACTIVE;
    }

    memcpy(tPacket.tMercHeader.szName, tMercSlot.szName, sizeof(tPacket.tMercHeader.szName));
    tPacket.tMercHeader.nMercClass = tMercSlot.nMercClass;
    PLRARMORY_SendPacket(pClient, &tPacket);

    if (!pArmory)
    {
        return;
    }

    if (tSlot.bUsed || tMercSlot.bUsed)
    {
        tPacket = {};
        tPacket.nType = ARMORY_SRV_SLOT_LOCS;
        tPacket.nSlot = (uint8_t)nSlot;
        for (int32_t nLoc = 0; nLoc < ARMORY_LOC_COUNT; ++nLoc)
        {
            tPacket.tLocs.nPlaces[nLoc] = PLRARMORY_GetPlace(pGame, pPlayer, pArmory, nSlot, nLoc);
        }

        PLRARMORY_SendPacket(pClient, &tPacket);
    }

    if (tSlot.bUsed)
    {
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

    PLRARMORY_SendSlotItems(pGame, pPlayer, pClient, pArmory, nSlot);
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

    // No interaction state is kept, unlike the stash: the doll commands check that the player is still near this object, and
    // the player can walk away with the panel open, as with the K key.
    PLRARMORY_GetArmory(pClient, 1)->nObjectGUID = (int32_t)pOp->pObject->dwUnitId;

    D2ArmoryPacketSrv12 tPacket = {};
    tPacket.nType = ARMORY_SRV_OPEN_PANEL;
    tPacket.data[0] = 1;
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
    const int32_t bMerc = (pPacket65->nSlot & ARMORY_MERC_SLOT_FLAG) != 0;
    const int32_t nSlot = pPacket65->nSlot & ~ARMORY_MERC_SLOT_FLAG;

    char szName[ARMORY_NAME_LENGTH] = {};
    memcpy(szName, pPacket65->szName, sizeof(szName));
    szName[ARMORY_NAME_LENGTH - 1] = '\0';
    const int32_t nLoc = (uint8_t)pPacket65->szName[0];

    D2ArmoryLoadReportStrc tReport = {};
    switch (pPacket65->nCommand)
    {
    case ARMORY_CMD_REQUEST_STATE:
        // Everything again, item bitstreams included, as the client may have lost what it had (a new game); a refresh (the
        // worn equipment changed with the panel open) only what changed.
        if (D2ArmoryStrc* pArmory = PLRARMORY_GetArmory(SUNIT_GetClientFromPlayer(pUnit, __FILE__, __LINE__), 0))
        {
            if (pPacket65->szName[0] != ARMORY_STATE_REFRESH)
            {
                memset(pArmory->dwSentItemHash, 0, sizeof(pArmory->dwSentItemHash));
            }
        }

        for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
        {
            PLRARMORY_SendSlot(pGame, pUnit, i);
        }
        return 0;

    case ARMORY_CMD_SAVE:
        tReport.nResult = bMerc ? PLRARMORY_SaveMercSlot(pGame, pUnit, nSlot, szName) : PLRARMORY_SaveSlot(pGame, pUnit, nSlot, szName);
        break;

    case ARMORY_CMD_LOAD:
        if (bMerc)
        {
            PLRARMORY_LoadMercSlot(pGame, pUnit, nSlot, &tReport);
        }
        else
        {
            PLRARMORY_LoadSlot(pGame, pUnit, nSlot, &tReport);
        }
        break;

    case ARMORY_CMD_RENAME:
        tReport.nResult = PLRARMORY_RenameSlot(pUnit, nSlot, bMerc, szName);
        break;

    case ARMORY_CMD_CLEAR:
        tReport.nResult = PLRARMORY_ClearSlot(pGame, pUnit, nSlot, bMerc);
        break;

    case ARMORY_CMD_LINK:
        tReport.nResult = PLRARMORY_LinkSlot(pUnit, nSlot, nLoc ? nLoc - 1 : ARMORY_NO_SLOT);
        break;

    case ARMORY_CMD_DOLL_PUT:
        tReport.nResult = PLRARMORY_DollPut(pGame, pUnit, nSlot, nLoc);
        break;

    case ARMORY_CMD_DOLL_TAKE:
        tReport.nResult = PLRARMORY_DollTake(pGame, pUnit, nSlot, nLoc);
        break;

    default:
        return 3;
    }

    // Every slot: items move between the dolls, and a slot's ghosts show where the items of the others went.
    for (int32_t i = 0; i < ARMORY_SLOT_COUNT; ++i)
    {
        PLRARMORY_SendSlot(pGame, pUnit, i);
    }

    PLRARMORY_SendResult(pUnit, pPacket65->nCommand, pPacket65->nSlot, &tReport);
    return 0;
}

#endif

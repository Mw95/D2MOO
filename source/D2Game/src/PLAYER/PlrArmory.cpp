#include "PLAYER/PlrArmory.h"

#ifdef D2_ARMORY

#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "GAME/Clients.h"


// The armories, by client. D2ClientStrc keeps the original's layout (its size is checked statically), so the armory
// lives beside it, from the save file's read until the client leaves the game. Games may run on several threads.
static std::mutex gArmoryMutex;
static std::unordered_map<const D2ClientStrc*, std::unique_ptr<D2ArmoryStrc>> gArmories;

static void PLRARMORY_ClearSlot(D2ArmorySlotStrc* pSlot)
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
        PLRARMORY_ClearSlot(&tSlot);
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
            PLRARMORY_ClearSlot(pSlot);
            continue;
        }

        memcpy(pSlot, &pSlots[i * sizeof(D2ArmorySlotStrc)], sizeof(D2ArmorySlotStrc));
        pSlot->szName[ARMORY_NAME_LENGTH - 1] = '\0';
        pSlot->bUsed = pSlot->bUsed ? 1 : 0;
    }

    *ppSection = pSection + nSize;
}

#endif

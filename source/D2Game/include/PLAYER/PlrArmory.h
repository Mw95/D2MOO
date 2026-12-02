#pragma once

// The armory: five loadouts per character (equipment of the player and the mercenary, stat and skill allocation, skill
// bindings). Not part of the original game; compiled only with D2_ARMORY. See doc/Armory.md.

#ifdef D2_ARMORY

#include <cstdint>

struct D2ClientStrc;
struct D2GameStrc;
struct D2UnitStrc;

constexpr int32_t ARMORY_SLOT_COUNT = 5;
constexpr int32_t ARMORY_PLAYER_LOCS = 12;      // BODYLOC_HEAD .. BODYLOC_SWLARM, index = body location - 1
constexpr int32_t ARMORY_MERC_LOCS = 4;         // BODYLOC_HEAD, BODYLOC_TORSO, BODYLOC_RARM, BODYLOC_LARM
constexpr int32_t ARMORY_STAT_COUNT = 4;        // Strength, Dexterity, Vitality, Energy
constexpr int32_t ARMORY_SKILL_COUNT = 30;      // class skills, in the order SKILLS_GetClassSkillId gives them
constexpr int32_t ARMORY_HOTKEY_COUNT = 16;
constexpr int32_t ARMORY_NAME_LENGTH = 14;      // terminator included; what fits in client packet 0x65

constexpr uint8_t ARMORY_SAVE_VERSION = 1;

#pragma pack(push, 1)

struct D2ArmoryHotkeyStrc
{
	int16_t nSkillId;							// -1: none
	uint8_t nHand;								// 1: left
};

// One loadout. Packed: it is written to the .d2s as it is.
struct D2ArmorySlotStrc
{
	uint8_t bUsed;
	char szName[ARMORY_NAME_LENGTH];
	uint32_t nPlayerItemIds[ARMORY_PLAYER_LOCS];	// STAT_ARMORY_ITEMID of the item, 0: the location stays empty
	uint32_t nMercItemIds[ARMORY_MERC_LOCS];
	uint16_t nStatPoints[ARMORY_STAT_COUNT];		// points spent above the class's starting value
	uint8_t nSkillPoints[ARMORY_SKILL_COUNT];		// hard skill levels
	int16_t nLeftSkillId;
	int16_t nRightSkillId;
	int16_t nSwitchLeftSkillId;
	int16_t nSwitchRightSkillId;
	D2ArmoryHotkeyStrc tHotkeys[ARMORY_HOTKEY_COUNT];
};

#pragma pack(pop)

static_assert(sizeof(D2ArmorySlotStrc) == 173, "The .d2s section depends on this layout");

struct D2ArmoryStrc
{
	uint32_t dwNextItemId;						// next STAT_ARMORY_ITEMID to hand out, 0: not seeded yet
	uint32_t dwLastLoadTick;
	D2ArmorySlotStrc tSlots[ARMORY_SLOT_COUNT];
};

// The armory of a client, nullptr when it has none and bCreate is false.
D2ArmoryStrc* __fastcall PLRARMORY_GetArmory(D2ClientStrc* pClient, int32_t bCreate);
// Forget the client's armory. Called when the client leaves its game.
void __fastcall PLRARMORY_FreeArmory(D2ClientStrc* pClient);

// Append the armory section to a save file being written. Returns 0, or 1 when it does not fit (as the other writers).
int32_t __fastcall PLRARMORY_WriteSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd);
// Read the armory section if the save file has one. Never fails the load: a missing or unreadable section is an empty armory.
void __fastcall PLRARMORY_ReadSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd);

#endif

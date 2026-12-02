#pragma once

// The armory: five loadouts per character (equipment of the player and the mercenary, stat and skill allocation, skill
// bindings). Not part of the original game; compiled only with D2_ARMORY. See doc/Armory.md.

#ifdef D2_ARMORY

#include <cstdint>

struct D2ClientStrc;
struct D2GameStrc;
struct D2ObjOperateFnStrc;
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

// An item remembered by a loadout. The id alone is not enough: items move between characters (trades, drops, mules),
// so another character's item can carry the same id. A loadout takes an item only when all three match; two items that
// match all three are copies of one item, and either will do.
struct D2ArmoryItemRefStrc
{
	uint32_t nId;								// STAT_ARMORY_ITEMID, 0: the location stays empty
	uint32_t nSeed;								// the item's start seed (ITEMS_GetItemStartSeed), saved with every non-compact item
	uint16_t nClassId;							// the item's class (items.txt row)
};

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
	D2ArmoryItemRefStrc tPlayerItems[ARMORY_PLAYER_LOCS];
	D2ArmoryItemRefStrc tMercItems[ARMORY_MERC_LOCS];
	uint16_t nStatPoints[ARMORY_STAT_COUNT];		// points spent above the class's starting value
	uint8_t nSkillPoints[ARMORY_SKILL_COUNT];		// hard skill levels
	int16_t nLeftSkillId;
	int16_t nRightSkillId;
	int16_t nSwitchLeftSkillId;
	int16_t nSwitchRightSkillId;
	D2ArmoryHotkeyStrc tHotkeys[ARMORY_HOTKEY_COUNT];
};

#pragma pack(pop)

static_assert(sizeof(D2ArmoryItemRefStrc) == 10 && sizeof(D2ArmorySlotStrc) == 269, "The .d2s section depends on this layout");

struct D2ArmoryStrc
{
	uint32_t dwNextItemId;						// next STAT_ARMORY_ITEMID to hand out, 0: not seeded yet
	uint32_t dwLastLoadTick;
	D2ArmorySlotStrc tSlots[ARMORY_SLOT_COUNT];
};

// A merc item reference whose nId means "the mercenary was not there when the loadout was saved: leave its equipment alone".
constexpr uint32_t ARMORY_MERC_NOT_SAVED = 0xFFFFFFFFu;

enum D2ArmoryResult : uint8_t
{
	ARMORY_RESULT_OK = 0,
	ARMORY_RESULT_PARTIAL,				// loaded, but some items or points could not be applied (see the per-location report)
	ARMORY_RESULT_BAD_SLOT,
	ARMORY_RESULT_EMPTY_SLOT,
	ARMORY_RESULT_NOT_IN_TOWN,
	ARMORY_RESULT_BUSY,				// dead, casting, trading, or holding an item on the cursor
	ARMORY_RESULT_COOLDOWN,
	ARMORY_RESULT_NO_EXPANSION,
};

// Why a body location was not set as the loadout says. One byte per location in the load report.
enum D2ArmoryLocationStatus : uint8_t
{
	ARMORY_LOC_OK = 0,
	ARMORY_LOC_MISSING,					// the item is no longer the character's (sold, dropped, traded)
	ARMORY_LOC_REQUIREMENTS,				// the character (or mercenary) cannot use it
	ARMORY_LOC_NO_ROOM,					// what was worn there could not be put in the stash or the inventory
	ARMORY_LOC_NO_MERC,					// the loadout has mercenary items but there is no living mercenary
};

// What a load did, sent back to the client.
struct D2ArmoryLoadReportStrc
{
	D2ArmoryResult nResult;
	uint8_t nPlayerLocs[ARMORY_PLAYER_LOCS];	// D2ArmoryLocationStatus
	uint8_t nMercLocs[ARMORY_MERC_LOCS];		// D2ArmoryLocationStatus
	uint16_t nUnspentStatPoints;				// left unspent because the loadout asks for more than the character has
	uint16_t nUnspentSkillPoints;
};

constexpr uint32_t ARMORY_LOAD_COOLDOWN_MS = 2000;

//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Packets. The original D2Net.dll checks every packet's size, so the armory uses ids it already accepts that the game
// never sends: client 0x65 (17 bytes, a no-op in 1.10) and server 0x12 (26 bytes, declared, never sent).
// D2Client's armory.h has the same layouts.

constexpr uint8_t ARMORY_CLIENT_PACKET = 0x65;
constexpr uint8_t ARMORY_SERVER_PACKET = 0x12;

enum D2ArmoryCommand : uint8_t
{
	ARMORY_CMD_REQUEST_STATE = 0,		// send every slot
	ARMORY_CMD_SAVE,
	ARMORY_CMD_LOAD,
	ARMORY_CMD_RENAME,
	ARMORY_CMD_CLEAR,
};

enum D2ArmoryServerPacketType : uint8_t
{
	ARMORY_SRV_SLOT_HEADER = 0,		// used, name, stat points
	ARMORY_SRV_SLOT_ITEMS,			// item class ids, ARMORY_ITEMS_PER_PACKET a part
	ARMORY_SRV_SLOT_SKILLS,			// hard skill levels, ARMORY_SKILLS_PER_PACKET a part
	ARMORY_SRV_RESULT,				// the result of a command
	ARMORY_SRV_OPEN_PANEL,			// the player operated an armory object: open the panel (it asks for the slots itself)
};

constexpr int32_t ARMORY_ITEMS_PER_PACKET = 11;
constexpr int32_t ARMORY_SKILLS_PER_PACKET = 15;
constexpr uint16_t ARMORY_NO_ITEM = 0xFFFF;		// location empty, or the item is no longer the character's
constexpr uint16_t ARMORY_MERC_ITEM_NOT_SAVED = 0xFFFE;

#pragma pack(push, 1)

struct D2ArmoryPacketClt65
{
	uint8_t nHeader;							// ARMORY_CLIENT_PACKET
	uint8_t nCommand;							// D2ArmoryCommand
	uint8_t nSlot;
	char szName[ARMORY_NAME_LENGTH];			// ARMORY_CMD_SAVE, ARMORY_CMD_RENAME
};

struct D2ArmoryPacketSrv12
{
	uint8_t nHeader;							// ARMORY_SERVER_PACKET
	uint8_t nType;							// D2ArmoryServerPacketType
	uint8_t nSlot;
	union
	{
		struct
		{
			uint8_t bUsed;
			char szName[ARMORY_NAME_LENGTH];
			uint16_t nStatPoints[ARMORY_STAT_COUNT];
		} tHeader;

		struct
		{
			uint8_t nPart;					// items nPart * ARMORY_ITEMS_PER_PACKET ..: the player's 12 locations, then the mercenary's 4
			uint16_t nItemClassIds[ARMORY_ITEMS_PER_PACKET];
		} tItems;

		struct
		{
			uint8_t nPart;
			uint8_t nSkillPoints[ARMORY_SKILLS_PER_PACKET];
		} tSkills;

		struct
		{
			uint8_t nCommand;				// D2ArmoryCommand
			uint8_t nResult;				// D2ArmoryResult
			uint8_t nPlayerLocs[ARMORY_PLAYER_LOCS];
			uint8_t nMercLocs[ARMORY_MERC_LOCS];
			uint16_t nUnspentStatPoints;
			uint16_t nUnspentSkillPoints;
		} tResult;

		uint8_t data[23];
	};
};

#pragma pack(pop)

static_assert(sizeof(D2ArmoryPacketClt65) == 17, "D2Net's size for client packet 0x65");
static_assert(sizeof(D2ArmoryPacketSrv12) == 26, "D2Net's size for server packet 0x12");

// The armory of a client, nullptr when it has none and bCreate is false.
D2ArmoryStrc* __fastcall PLRARMORY_GetArmory(D2ClientStrc* pClient, int32_t bCreate);
// Forget the client's armory. Called when the client leaves its game.
void __fastcall PLRARMORY_FreeArmory(D2ClientStrc* pClient);

// Append the armory section to a save file being written. Returns 0, or 1 when it does not fit (as the other writers).
int32_t __fastcall PLRARMORY_WriteSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd);
// Read the armory section if the save file has one. Never fails the load: a missing or unreadable section is an empty armory.
void __fastcall PLRARMORY_ReadSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd);


// Remember what pPlayer wears, its stat and skill allocation and its skill bindings in slot nSlot, under szName.
D2ArmoryResult __fastcall PLRARMORY_SaveSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, const char* szName);
D2ArmoryResult __fastcall PLRARMORY_RenameSlot(D2UnitStrc* pPlayer, int32_t nSlot, const char* szName);
D2ArmoryResult __fastcall PLRARMORY_ClearSlot(D2UnitStrc* pPlayer, int32_t nSlot);

// Check that pPlayer may load a loadout now (town, alive, idle, cooldown).
D2ArmoryResult __fastcall PLRARMORY_CanLoad(D2GameStrc* pGame, D2UnitStrc* pPlayer);
// Load slot nSlot: equipment, stat and skill allocation, bindings. Best effort: pReport says what could not be done.
D2ArmoryResult __fastcall PLRARMORY_LoadSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, D2ArmoryLoadReportStrc* pReport);

// Packet 0x65's handler, in the table of D2GAME_PACKET_Handler_6FC89320. Returns 3 for a malformed packet, as the others.
int32_t __fastcall PLRARMORY_PacketCallback_Rcv0x65(D2GameStrc* pGame, D2UnitStrc* pUnit, void* pPacket, int32_t nSize);
// Send slot nSlot's description (packets 0x12 of the slot types).
void __fastcall PLRARMORY_SendSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot);

// The armory object: objects.txt rows with this OperateFn open the armory panel, as the stash opens the stash. 74 is the first
// free entry of gpObjOperateFnTable.
constexpr int32_t ARMORY_OPERATE_FN = 74;
// Operate function ARMORY_OPERATE_FN, in gpObjOperateFnTable. Like the stash's (OBJECTS_OperateFunction32_Bank): only in town.
int32_t __fastcall OBJECTS_OperateFunction74_Armory(D2ObjOperateFnStrc* pOp, int32_t nOperate);

// The persistent armory id of an item, 0 if it has none.
uint32_t __fastcall PLRARMORY_GetItemId(D2UnitStrc* pItem);

#endif

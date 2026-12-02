#pragma once

// The armory: five player loadouts per character (equipment, stat and skill allocation, skill bindings) and five
// mercenary loadouts (the mercenary's equipment), each with its own paper-doll storage for its items. They are saved and
// loaded independently; a player loadout may name a mercenary loadout to load with it. Not part of the original game; compiled only with
// D2_ARMORY. See doc/Armory.md and doc/ArmoryStorage.md.

#ifdef D2_ARMORY

#include <cstdint>
#include <vector>

struct D2ClientStrc;
struct D2GameStrc;
struct D2ObjOperateFnStrc;
struct D2UnitStrc;

constexpr int32_t ARMORY_SLOT_COUNT = 5;
constexpr int32_t ARMORY_PLAYER_LOCS = 12;      // BODYLOC_HEAD .. BODYLOC_SWLARM, index = body location - 1
constexpr int32_t ARMORY_MERC_LOCS = 4;         // BODYLOC_HEAD, BODYLOC_TORSO, BODYLOC_RARM, BODYLOC_LARM
// A doll page: player loadout i's 12 locations, then mercenary loadout i's 4. The two are separate loadouts that share an
// index for storage and packets only.
constexpr int32_t ARMORY_LOC_COUNT = ARMORY_PLAYER_LOCS + ARMORY_MERC_LOCS;
constexpr int32_t ARMORY_STAT_COUNT = 4;        // Strength, Dexterity, Vitality, Energy
constexpr int32_t ARMORY_SKILL_COUNT = 30;      // class skills, in the order SKILLS_GetClassSkillId gives them
constexpr int32_t ARMORY_HOTKEY_COUNT = 16;
constexpr int32_t ARMORY_NAME_LENGTH = 14;      // terminator included; what fits in client packet 0x65

constexpr uint8_t ARMORY_SAVE_VERSION = 3;
constexpr uint8_t ARMORY_NO_ACTIVE_SLOT = 0xFF;
constexpr uint8_t ARMORY_NO_SLOT = 0xFF;

// In packet 0x65's nSlot and packet 0x12's RESULT nSlot: the command is about mercenary loadout (nSlot & ~flag). The doll
// commands do not use it: their location says which loadout of the page it is.
constexpr uint8_t ARMORY_MERC_SLOT_FLAG = 0x80;

inline bool PLRARMORY_IsMercLoc(int32_t nLoc)
{
	return nLoc >= ARMORY_PLAYER_LOCS;
}

// The .d2s header version of a character with an armory section. Servers without the armory (and the original game) refuse
// it instead of loading the character and losing the items its loadouts hold on the next save. D2MOO reads it as
// ARMORY_D2S_BASE_VERSION for everything of the original format.
constexpr uint32_t ARMORY_D2S_VERSION = 97;
constexpr uint32_t ARMORY_D2S_BASE_VERSION = 96;
// The version the readers of the original format are given for a save of version nVersion.
inline uint32_t PLRARMORY_GetBaseSaveVersion(uint32_t nVersion)
{
	return nVersion == ARMORY_D2S_VERSION ? ARMORY_D2S_BASE_VERSION : nVersion;
}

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

// A player loadout. Packed: it is written to the .d2s as it is.
struct D2ArmorySlotStrc
{
	uint8_t bUsed;
	char szName[ARMORY_NAME_LENGTH];
	D2ArmoryItemRefStrc tPlayerItems[ARMORY_PLAYER_LOCS];
	uint16_t nStatPoints[ARMORY_STAT_COUNT];		// points spent above the class's starting value
	uint8_t nSkillPoints[ARMORY_SKILL_COUNT];		// hard skill levels
	int16_t nLeftSkillId;
	int16_t nRightSkillId;
	int16_t nSwitchLeftSkillId;
	int16_t nSwitchRightSkillId;
	D2ArmoryHotkeyStrc tHotkeys[ARMORY_HOTKEY_COUNT];
	uint8_t nMercSlot;							// the mercenary loadout loaded with this one, ARMORY_NO_SLOT: none
};

// A mercenary loadout, for one mercenary type: the monster class of the mercenary it was made with. Packed, as above.
struct D2ArmoryMercSlotStrc
{
	uint8_t bUsed;
	char szName[ARMORY_NAME_LENGTH];
	uint16_t nMercClass;						// MONSTER_ROGUEHIRE, MONSTER_ACT2HIRE, ...
	D2ArmoryItemRefStrc tMercItems[ARMORY_MERC_LOCS];
};

#pragma pack(pop)

static_assert(sizeof(D2ArmoryItemRefStrc) == 10 && sizeof(D2ArmorySlotStrc) == 230 && sizeof(D2ArmoryMercSlotStrc) == 57,
	"The .d2s section depends on this layout");

// An item a loadout's doll holds: the item as the .d2s keeps it, socketed items included (ITEMS_SerializeItemToBitstream
// with bServer and bSaveItemInv). Empty: the doll holds nothing there. Held at the location whose reference is the item.
using D2ArmoryHeldItem = std::vector<uint8_t>;

struct D2ArmoryStrc
{
	uint32_t dwNextItemId;						// next STAT_ARMORY_ITEMID to hand out, 0: not seeded yet
	uint32_t dwLastLoadTick;
	uint8_t nActiveSlot;						// the player loadout that follows what is worn, ARMORY_NO_ACTIVE_SLOT: none
	uint8_t nActiveMercSlot;					// the mercenary loadout that follows what the mercenary wears
	D2ArmorySlotStrc tSlots[ARMORY_SLOT_COUNT];
	D2ArmoryMercSlotStrc tMercSlots[ARMORY_SLOT_COUNT];
	// [i][0..11]: player loadout i's doll, [i][12..15]: mercenary loadout i's.
	D2ArmoryHeldItem tHeld[ARMORY_SLOT_COUNT][ARMORY_LOC_COUNT];
	// The armory object that opened the panel (doll editing is allowed near it), -1: none.
	int32_t nObjectGUID;
	// A hash of the item bitstream last sent for every location (packet ITEM_DATA), 0: none. Sent again only when it changes.
	uint32_t dwSentItemHash[ARMORY_SLOT_COUNT][ARMORY_LOC_COUNT];
	// A section of the save that could not be read, written back as it was so its items are not lost. The armory is
	// unavailable meanwhile.
	std::vector<uint8_t> tUnreadableSection;
	// Held items whose bitstream no longer makes an item, set aside by Clear so the loadout can be emptied. Kept in the
	// save, so they can be recovered by hand; the game never builds them.
	std::vector<D2ArmoryHeldItem> tDamaged;
};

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
	ARMORY_RESULT_NO_ROOM,				// clear, or the active loadout giving back an item: the stash and inventory are full
	ARMORY_RESULT_SLOT_IN_USE,			// save: only into an empty slot or the active one
	ARMORY_RESULT_NOT_AT_OBJECT,			// doll editing: only near the armory object that opened the panel
	ARMORY_RESULT_ACTIVE_SLOT,			// doll editing: the active loadout follows what is worn
	ARMORY_RESULT_WRONG_LOCATION,			// doll editing: the item does not go there
	ARMORY_RESULT_NO_ACTIVE_SLOT,			// load: something worn has no doll to go to; save it into a loadout first
	ARMORY_RESULT_UNAVAILABLE,			// the armory section of the save could not be read, or ItemStatCost.txt lacks the id row
	ARMORY_RESULT_DAMAGED_ITEM,			// doll editing: the item held there cannot be built again; Clear sets it aside
	ARMORY_RESULT_CLEARED_DAMAGED,			// clear: done, and damaged held items were set aside in the save
	ARMORY_RESULT_NO_MERC,				// a mercenary loadout: there is no living mercenary
	ARMORY_RESULT_WRONG_MERC,			// a mercenary loadout made for another mercenary type
};

// Why a body location was not set as the loadout says. One byte per location in the load report.
enum D2ArmoryLocationStatus : uint8_t
{
	ARMORY_LOC_OK = 0,
	ARMORY_LOC_MISSING,					// the item is no longer the character's (sold, dropped, traded)
	ARMORY_LOC_REQUIREMENTS,				// the character (or mercenary) cannot use it
	ARMORY_LOC_NO_ROOM,					// what was worn there could not be put in the stash or the inventory
	ARMORY_LOC_NO_MERC,					// the linked mercenary loadout was not loaded: there is no living mercenary
	ARMORY_LOC_KEPT,					// it cannot be worn there (hands in each other's way): the loadout's doll keeps it
	ARMORY_LOC_WRONG_MERC,				// the linked mercenary loadout is for another mercenary type
	ARMORY_LOC_NO_ACTIVE,				// the linked mercenary loadout was not loaded: no mercenary loadout is active to keep
										// what the mercenary wears
};

// Where the item of a doll location is, for the panel (packet SLOT_LOCS): the low nibble; the high nibble is the loadout
// for ARMORY_PLACE_OTHER_DOLL.
enum D2ArmoryPlace : uint8_t
{
	ARMORY_PLACE_EMPTY = 0,
	ARMORY_PLACE_HELD,					// in this loadout's doll
	ARMORY_PLACE_WORN,					// worn by the player
	ARMORY_PLACE_MERC_WORN,				// worn by the mercenary
	ARMORY_PLACE_OTHER_DOLL,				// in the doll of player loadout (high nibble)
	ARMORY_PLACE_STORED,					// in the player's stash, cube or inventory
	ARMORY_PLACE_MISSING,					// no longer the character's
	ARMORY_PLACE_OTHER_MERC_DOLL,			// in the doll of mercenary loadout (high nibble)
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
	ARMORY_CMD_REQUEST_STATE = 0,		// send every slot; szName[0] == ARMORY_STATE_REFRESH: only what changed
	ARMORY_CMD_SAVE,					// SAVE, LOAD, RENAME, CLEAR: nSlot with ARMORY_MERC_SLOT_FLAG for a mercenary loadout
	ARMORY_CMD_LOAD,
	ARMORY_CMD_RENAME,
	ARMORY_CMD_CLEAR,
	ARMORY_CMD_DOLL_PUT,				// the cursor's item into doll location szName[0] (swapped with what the doll holds there)
	ARMORY_CMD_DOLL_TAKE,				// what the doll holds at location szName[0] to the cursor
	ARMORY_CMD_LINK,					// player loadout nSlot loads mercenary loadout szName[0] - 1 with it (0: none)
};

// ARMORY_CMD_REQUEST_STATE's szName[0]: the client still has the item bitstreams it was sent (the worn equipment changed
// while the panel is open); otherwise all of them are sent again. The doll commands carry a counter in szName[1], so that
// the client's filter of repeated packets lets two equal commands in a row through; the server ignores it.
constexpr char ARMORY_STATE_REFRESH = 1;

enum D2ArmoryServerPacketType : uint8_t
{
	ARMORY_SRV_SLOT_HEADER = 0,		// used, name, stat points
	ARMORY_SRV_SLOT_LOCS,				// where each location's item is (D2ArmoryPlace)
	ARMORY_SRV_SLOT_SKILLS,			// hard skill levels, ARMORY_SKILLS_PER_PACKET a part
	ARMORY_SRV_RESULT,				// the result of a command
	ARMORY_SRV_OPEN_PANEL,			// the player operated an armory object: open the panel (it asks for the slots itself)
	ARMORY_SRV_ITEM_DATA,				// a part of the bitstream of a location's item
	ARMORY_SRV_MERC_HEADER,			// mercenary loadout nSlot: used, name, mercenary type
};

// SLOT_HEADER's and MERC_HEADER's bUsed. SLOT_HEADER's high nibble: the linked mercenary loadout + 1, 0: none.
constexpr uint8_t ARMORY_SLOT_USED = 1;
constexpr uint8_t ARMORY_SLOT_ACTIVE = 2;

constexpr int32_t ARMORY_SKILLS_PER_PACKET = 15;
constexpr int32_t ARMORY_ITEM_BYTES_PER_PACKET = 18;
constexpr int32_t ARMORY_ITEM_MAX_BYTES = 1024;	// as ITEMS_Duplicate's buffer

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
			uint8_t bUsed;
			char szName[ARMORY_NAME_LENGTH];
			uint16_t nMercClass;
		} tMercHeader;

		struct
		{
			uint8_t nPlaces[ARMORY_LOC_COUNT];	// D2ArmoryPlace, loadout in the high nibble
		} tLocs;

		struct
		{
			uint8_t nLoc;
			uint16_t nOffset;
			uint16_t nTotal;				// 0: the location shows no item
			uint8_t nBytes[ARMORY_ITEM_BYTES_PER_PACKET];
		} tItemData;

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

static_assert(sizeof(((D2ArmoryPacketSrv12*)nullptr)->tItemData) == 23, "ITEM_DATA fills the packet");

// The armory of a client, nullptr when it has none and bCreate is false.
D2ArmoryStrc* __fastcall PLRARMORY_GetArmory(D2ClientStrc* pClient, int32_t bCreate);
// Forget the client's armory. Called when the client leaves its game.
void __fastcall PLRARMORY_FreeArmory(D2ClientStrc* pClient);

// Append the armory section to a save file being written. Returns 0, or 1 when it does not fit (as the other writers).
int32_t __fastcall PLRARMORY_WriteSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd);
// Read the armory section if the save file has one. Never fails the load: a missing or unreadable section is an empty armory.
void __fastcall PLRARMORY_ReadSaveSection(D2ClientStrc* pClient, uint8_t** ppSection, const uint8_t* pEnd);


// Remember what pPlayer wears, its stat and skill allocation and its skill bindings in player loadout nSlot, under szName.
D2ArmoryResult __fastcall PLRARMORY_SaveSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, const char* szName);
// Remember what the living mercenary wears in mercenary loadout nSlot, for its type.
D2ArmoryResult __fastcall PLRARMORY_SaveMercSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, const char* szName);
D2ArmoryResult __fastcall PLRARMORY_RenameSlot(D2UnitStrc* pPlayer, int32_t nSlot, int32_t bMerc, const char* szName);
// Empty a loadout. The items its doll holds go to the stash, else the inventory; when they do not all fit, nothing changes.
D2ArmoryResult __fastcall PLRARMORY_ClearSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, int32_t bMerc);
// Player loadout nSlot loads mercenary loadout nMercSlot with it (ARMORY_NO_SLOT: none).
D2ArmoryResult __fastcall PLRARMORY_LinkSlot(D2UnitStrc* pPlayer, int32_t nSlot, int32_t nMercSlot);

// Doll editing, at the armory object only. Put: the cursor's item into slot nSlot's location nLoc (an index of the doll);
// what the doll held there comes to the cursor. Take: what the doll holds at nLoc comes to the cursor.
D2ArmoryResult __fastcall PLRARMORY_DollPut(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, int32_t nLoc);
D2ArmoryResult __fastcall PLRARMORY_DollTake(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, int32_t nLoc);

// Check that pPlayer may load a loadout now (town, alive, idle, cooldown).
D2ArmoryResult __fastcall PLRARMORY_CanLoad(D2GameStrc* pGame, D2UnitStrc* pPlayer);
// Load player loadout nSlot: equipment, stat and skill allocation, bindings, then its linked mercenary loadout if the
// mercenary is alive and of its type. Best effort: pReport says what could not be done. The worn items not in the loadout
// go into the active loadout's doll; the loadout's items come from the dolls or the player.
D2ArmoryResult __fastcall PLRARMORY_LoadSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, D2ArmoryLoadReportStrc* pReport);
// Load mercenary loadout nSlot onto the living mercenary of its type.
D2ArmoryResult __fastcall PLRARMORY_LoadMercSlot(D2GameStrc* pGame, D2UnitStrc* pPlayer, int32_t nSlot, D2ArmoryLoadReportStrc* pReport);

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

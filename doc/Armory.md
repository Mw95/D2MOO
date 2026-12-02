# Armory

Five loadouts per character, in the spirit of Diablo III's armory. A loadout remembers:

* the equipped items, weapon-switch set included,
* the mercenary's equipped items,
* the points spent in Strength, Dexterity, Vitality and Energy,
* the hard points spent in every class skill,
* the left and right skill, and the sixteen skill hotkeys.

Loading a loadout (in town only) gives back every stat and skill point the character earned, quest rewards included,
spends them again as the loadout says, moves the remembered items out of the stash, cube or inventory onto the
character and the mercenary, and puts what they wore before into the stash (or the inventory when the stash is full).
The items move through the cursor only: each item of the loadout is swapped with what is worn at its location, and
what comes off goes where the loadout's item came from (another location, the mercenary, or the stash or inventory space
it just left). So the loadout's own items never need free room: rings and weapons change places, and an item already in
place is lifted and put back, so what it does on equip (auras, granted skills, set bonuses) starts afresh after the
respec (a belt stays, so its potions stay). Only what the loadout does not want at all needs room in the stash or the
inventory; without it, it stays on and the location is reported. Nothing is created or copied: a remembered item that is gone (sold, dropped, traded) is skipped and reported.

A load is a respec, so it also ends what the character's skills did before it: its buffs and auras (on itself, on other
players and on their pets) and its summons, all but the mercenary and an Iron Golem whose skill the character keeps (the
golem's item would be lost). Auras start again from the skills the loadout selects. Loading is refused while dead,
casting, trading, holding an item, talking to an NPC or using the stash, and while shapeshifted.

Build with `-DD2MOO_WITH_ARMORY=ON` (the default on this branch). The option defines `D2_ARMORY` for every target.

## What it needs at run time

### D2MOO's D2Game

The armory is server code. With `D2_ARMORY`, `D2Game.patch.cpp` runs every export of D2Game from D2MOO instead of the
original DLL.

### The rewritten D2Client

The armory panel and the client half of its packets are in the D2Client rewrite (branch of the same name). Without it
the server half still works but nothing asks for it.

### One new row in ItemStatCost.txt

Every item remembered by a loadout carries a persistent id in a stat, `armoryitemid`, ID **359** (one past
`passive_mag_pierce`, the last 1.10 stat). Add this row at the end of `data/global/excel/ItemStatCost.txt` and rebuild
the `.bin` files (or let the game read the `.txt`). Every machine in a TCP/IP game needs the same file.

| column | value | why |
|---|---|---|
| Stat | `armoryitemid` | |
| ID | `359` | `STAT_ARMORY_ITEMID` |
| Send Other, Signed, Send Bits, Send Param Bits, UpdateAnimRate | empty / 0 | never sent as a unit stat |
| Saved, CSvSigned, CSvBits, CSvParam | empty / 0 | not a character stat |
| fCallback, fMin, MinAccr, Encode, Add, Multiply, Divide, ValShift | empty / 0 | stored as is |
| 1.09-Save Bits | `31` | |
| 1.09-Save Add | `0` | |
| Save Bits | `31` | the id is a positive 31-bit number |
| Save Add, Save Param Bits | `0` | |
| keepzero, op, op param, op base, op stat1..3, direct, maxstat, itemspecific, damagerelated, itemevent*, itemeventfunc* | empty / 0 | no effect on any computation |
| descpriority, descfunc, descval, descstrpos, descstrneg, descstr2, dgrp* | empty | never shown in a tooltip |

The stat lives in the item's property list (state 0, flag 0x40). `ITEMS_SerializeItemComplete` writes that list for
every non-compact item with `Save Bits` set and a non-zero value, and `ITEMS_DecodeItemBitstreamComplete` reads it
back, so the id survives save and load, the cube, the stash, the ground and the mercenary (`ITEMS_Duplicate` copies
the list). Compact items (gems, runes, potions) carry no stats, but they never go in a body location.

### Telling items apart

Ids are handed out per character and are not unique across characters: a trade, a drop or a mule can bring a
character an item whose id one of its own items already has. So a loadout remembers three things per location, the
id, the item's start seed (the 32-bit fingerprint saved with every non-compact item, `ITEMS_GetItemStartSeed`) and its
class, and takes an item only when all three match. Two items that match all three are copies of one item, and either
will do. An id, once given, is never changed. This needs no coordination between game servers, so it holds on a realm
as in single player.

An item that a cube recipe turns into a new item is a different item to the armory: the loadout reports it as gone.

### An armory object (optional)

Operate function **74** (`OBJECTS_OperateFunction74_Armory`, the first free entry of the operate table) opens the armory
panel, as operate function 32 opens the stash: only when the player and the object are both in town. Give an
`objects.txt` row `OperateFn` 74 (with `Selectable0` set and an `OperateRange`, as the stash's row has) and place the
object in town (a level preset, or a `.ds1` edit). Without one the panel still opens with the K key.

Unlike the stash, operating the object keeps no interaction state on the server: the panel's commands check what they
need themselves.

## Save file

The armory is a section appended after the iron golem section:

    'A' 'R'  version (1 byte)  slot count (1 byte)  next item id (4 bytes)  slot count x slot

A save without the section loads with an empty armory. The original game ignores the trailing bytes.

## Packets

The original `D2Net.dll` checks every packet's size, so the armory uses ids it already accepts and nothing else sends:

* client to server: **0x65**, 17 bytes (`D2GSPacketClt65`, handled by a no-op in 1.10): `{ 0x65, nCommand, nSlot, szName[14] }`.
* server to client: **0x12**, 26 bytes (declared but never sent in 1.10): `{ 0x12, nType, nSlot, ... }` chunks that
  describe a slot, the result of a command, and the order to open the panel (sent by the armory object). Hotkeys and the selected skills travel in the packets the game already
  has (0x7B and 0x23).

See `D2Game/include/PLAYER/PlrArmory.h` for the layouts.

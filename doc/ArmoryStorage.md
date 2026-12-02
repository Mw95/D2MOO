# Armory with its own storage

This branch replaces how the armory (see [Armory.md](Armory.md)) moves items. The armory keeps everything else from that
design: five loadouts, the respec of stat and skill points, the bindings, the end of old skill effects, the operate
function, the packets, and the panel's K key. What changes is where a loadout's items wait while they are not worn.

Before, a loadout only *remembered* items, and they waited in the stash or the inventory. A load had to find room there
for what came off, and could fail when there was none. It could also be blocked when a two-handed weapon or a
one-hander and shield had to change places.

Now every loadout has its own **paper doll**: body-shaped storage with one place per equipment location. That is the
player's 12 locations (switch weapons included) plus the mercenary's 4. A location holds at most one item, and an item
that comes off goes back to its own location, so room never runs out.

## Model

* A loadout location has a **reference** (armory item id, start seed and class, as before) or is empty.
* An item the armory holds is kept as the game's own item bitstream, the bytes the .d2s keeps for an item, socketed
  items included (`ITEMS_SerializeItemToBitstream(pItem, ..., bServer = 1, bSaveItemInv = 1, 0)`). A held item is no
  unit of the game. Taking it out builds the unit again, as `ITEMS_Duplicate` does, and puts it on the cursor.
* Every held item sits in the doll of exactly one loadout, at a location whose reference is that item. That loadout
  **holds** it.
* Loadouts may share items: two loadouts can refer to the same item. Only one of them holds it at a time; the item may
  also be worn, or lie in the stash, inventory or cube. The panel shows a shared item that is not in this loadout's doll
  ghosted, and its tooltip says where the item is.
* The armory knows which loadout is **active** (the one last loaded or saved), or none.

## Active loadout follows what you wear

Before every load and save, the worn items are written into the active loadout A, items only: A's stat, skill and
binding plan stays as saved. A's player locations become exactly what is worn. Its mercenary locations follow the
mercenary only while one is alive; without one, they stay as they are.

So every worn item belongs to A, and A's doll always has a free place for it.

One case needs care. A may hold an item at a location where something else is worn. This happens when an item of A
could not be equipped, for example because no mercenary was alive at the load, and the player then wore another item
there. The held item no longer belongs to A, so it goes to the stash, else the inventory. If there is no room for it,
the load or save is refused and nothing else changes.

## Load B (A active)

0. Checks as before: town, idle, cooldown. If no loadout is active and B does not want something that is worn, the load
   is refused: there is no doll to take it.
1. A follows what you wear (above).
2. End skill effects, give back and respend the points, dismiss summons, as before.
3. **Strip.** Every worn item that B does not want at that same location goes off the body into A's doll, at its own
   location. Mercenary items are stripped only when a mercenary is alive.
4. **Dress.** For every location of B that is not already set, the item is fetched:
   * from the doll that holds it (B's own, A's, or a third loadout's), built again onto the cursor;
   * else from the player's stash, cube or inventory;
   * else it is missing and reported.

   The item is equipped with its requirements checked, in passes while a pass helps (one item's bonus can meet another
   item's requirements). What still fails its requirements is equipped anyway, forced, so it is worn but inactive and
   red, as the game shows an item whose requirements stop being met. The report lists it. The mercenary's equip checks
   requirements itself and cannot be forced. Anything that still cannot be worn (the mercenary's requirements, no
   living mercenary, hands in each other's way) goes into B's doll at its own location.

   Items B wants at the same location stay worn, but they are lifted and put back, so their equip effects start afresh
   after the respec. The belt is the exception, so its potions stay in place.
5. Bindings, refresh, vitals. B is active.

Nothing ever waits for room. Strip puts items into A's doll, dress takes them from dolls or storage, and leftovers go
back to a doll location that is free by construction.

## Save into slot S

S must be empty or the active loadout, otherwise the save is refused. A loadout in use has to be cleared first.
First A follows what you wear. Then S gets the references of what is worn, and the stat, skill and binding plan. S
becomes active. Saving into an empty slot shares the worn items with A.

## Clear slot S

The items S holds go to the stash, else the inventory. If they do not all fit, nothing moves and Clear is refused.
Clearing the active loadout leaves none active.

A held item whose bitstream no longer makes an item (a damaged save, or an item type removed from the data tables) is
set aside: it moves to the armory's list of damaged items, which is kept in the save so it can be recovered by hand, and
Clear reports that it did so (`ARMORY_RESULT_CLEARED_DAMAGED`). Put on such a location and Take of it are refused with
`ARMORY_RESULT_DAMAGED_ITEM`, which points to Clear.

## Editing a doll by hand

At the armory object only: the server remembers which object opened the panel and checks the player is still within
reach of it. The K key opens the panel anywhere to look, and Load works anywhere in town. The active loadout's doll
cannot be edited: it follows what you wear.

* **Put**: the item on the cursor goes into the location. The check is the slot type only: the body location for the
  player (`ITEMS_CanItemBeEquipped`-like), and what the mercenary class may wear for its four locations. Stat
  requirements are not checked. Quest items are refused: the quests look for them on the character, so they never go
  into a doll, and a load leaves them where they are. A two-handed weapon and an item in the other hand of the same set are refused. If the
  location held an item, the two change places and the held one comes to the cursor. If the location only referred to
  an item held elsewhere, the reference is replaced.
* **Take**: the held item comes to the cursor, and the location becomes empty.
* A ghosted item does nothing when clicked.
* Put and Take carry a counter in szName[1], which the server ignores: the client drops a packet equal to the one it
  sent in the last 200 ms, which would swallow a second Put or Take of the same location.

## Save file

The section is "AR", version 2. It follows the iron golem section, as before:

```
'A' 'R'  version(2)  slot count  next item id (4)  active slot (1, 0xFF none)
per slot:  D2ArmorySlotStrc (269 bytes, references and plan)
           held count (1), then per held item: location (1), length (2), bytes
damaged items:  count (2), then per item: length (2), bytes
```

A section that ends before the damaged list has none (it was written before they were kept).

The .d2s header version becomes 97 (`ARMORY_D2S_VERSION`). D2MOO's reader takes 92..97 and treats 97 as 96 for
everything of the original format, so the item bitstreams decode as before. The original game and servers without the
armory refuse a 97 save ("not compatible") instead of loading it and dropping the held items on the next save.
Version-96 saves still load (no armory section, or a version-1 section, is an empty armory).

## Packets

The same two ids: client 0x65 (17 bytes) and server 0x12 (26 bytes).

New client commands: `ARMORY_CMD_DOLL_PUT` (slot, location in szName[0]) and `ARMORY_CMD_DOLL_TAKE`.

Server types:

* `SLOT_HEADER`: bUsed is a bit field: 1 used, 2 active.
* `SLOT_LOCS` replaces `SLOT_ITEMS`: one byte per location (16). The low nibble is where the item is (empty, held here,
  worn by the player, worn by the mercenary, held by loadout N, stash/inventory/cube, missing, mercenary not saved).
  The high nibble is N.
* `ITEM_DATA`: the bitstream of the item a location refers to (held, or found on the character), in chunks: location,
  offset (2), total length (2), up to 18 bytes. Sent for every location that has an item to show. The client decodes it
  with `ITEMS_DecodeItemFromBitstream(bCheckForHeader = 1, version 96)` into a unit of its own. That gives the real
  graphics and the game's own tooltip.
* `OPEN_PANEL`: data[0] is 1 when opened at an armory object (editing allowed).

`REQUEST_STATE` sends every slot again with every item bitstream; with szName[0] = `ARMORY_STATE_REFRESH` only the
bitstreams that changed. The client sends the refresh when the worn equipment changes while the panel is open.

The active loadout's doll shows what is worn now: per location, what the doll holds there, else the worn item (the
player's, or the living mercenary's; without one, the mercenary locations show the saved references as for any other
loadout). So it never shows a stale plan between saves and loads.

## Client

The panel sits in the left half of the screen, where the stash goes, and the inventory opens beside it, so items can
be carried between the two. It shows one doll page per loadout:

* the inventory's own equipment art and layout (`gpImgInvCharPanel` frames 4 and 5, `gInvBodyLocRects`), moved to the
  left half, with the empty-slot art; the band above the hands switches between the two weapon sets, as in the
  inventory;
* a row of tabs for the five loadouts (an asterisk marks the active one);
* a row with the mercenary's four locations;
* Save, Load, Rename and Clear for the shown loadout, and a report line.

Every item comes as `ITEM_DATA` and becomes a client item unit of its own, with ids no server unit uses (from
0xF0000000), socketed items in their parent's inventory. A further item unit, the holder, keeps the parents in its
inventory, so `INV_DrawItemDescription` shows the game's own tooltip for them. Held items are drawn normally. Items
held elsewhere are dimmed, and a line under the location says where they are. The active loadout's worn items are its
own and are not dimmed.

At the object, a click with an item on the cursor sends Put, and a click on a held item with an empty cursor sends
Take. Opened with K, the dolls can only be looked at. The active loadout's doll cannot be edited.

While the panel is open the client compares the item ids worn by the player and the mercenary each frame; when they
change it asks for a refresh (at most every 250 ms). The armory's item units are freed when the game ends, before the
client destroys all units, as freeing an item unlinks it from its parent's inventory.

# Set bonuses with one item less (proof of concept)

Branch `feature/rorg`, in this repository and in D2Client.

A new item stat, `item_setitems_reduction` (ID 359), lowers the number of pieces a set bonus needs, like Diablo III's
Ring of Royal Grandeur. Any item can carry it, through any property list (uniques, set items, runewords, affixes).

This is a proof of concept. The code has **not been compiled or run** yet: the session that wrote it had no Windows
toolchain.

## Rules

* The number of worn pieces of a set is raised by the wearer's `item_setitems_reduction` value. Several sources add up.
* The bonus applies only once **at least two real pieces** of the set are worn. One piece alone never activates a set
  bonus (Diablo III's rule: "to a minimum of 2").
* The raised count never goes past the set's size, so the full-set bonus is the most it can unlock.
* It affects the count-based bonuses:
  * `sets.txt`: the partial bonuses (`PCode2a`..`PCode5b`) and the full-set bonuses (`FCode1`..`FCode8`);
  * `setitems.txt` rows with `add func` = 2: the item's own green bonuses (`aprop1a`..`aprop5b`).
* It does **not** affect `setitems.txt` rows with `add func` = 1. Those bonuses depend on which specific other piece is
  worn, and an extra "virtual" piece is not any specific piece.

Example: with a 4-piece set and a value of 1, wearing 2 pieces grants the 2- and 3-piece bonuses, and wearing 3 pieces
grants everything, including the full-set bonus.

## Code changes

D2MOO (`D2Common`):

| File | Change |
|---|---|
| `source/D2Common/include/D2StatList.h` | `STAT_ITEM_SETITEMS_REDUCTION` (359), after `STAT_PASSIVE_MAG_PIERCE` |
| `source/D2Common/src/Items/Items.cpp` | `ITEMS_GetEffectiveSetItemCount`: the one place that applies the rules above |
| | `ITEMS_UpdateSetItemBonusStates`: the former body of `sub_6FDA4380` (add func 1/2 bonus states), taking the wearer; `sub_6FDA4380` now calls it without a wearer and behaves as before |
| | `ITEMS_UpdateSets` passes the wearer through |
| `source/D2Common/src/Items/ItemMods.cpp` | `ITEMMODS_UpdateFullSetBoni` uses the effective count |
| `D2.Detours.patches/1.10f/D2Common.patch.cpp` | `ITEMS_UpdateSets` (@10866) switched to `FunctionReplaceOriginalByPatch` |

D2Client (`mods.cpp`, `mods.h`): `MODS_AppendSetBonusText` counts the same way for the tooltip, through a local copy of
the rules (`MODS_GetEffectiveSetItemCount`). The client binds to D2Common by ordinal, so it cannot import a function
the original DLL does not export. The two copies must stay in agreement.

Two fixes go with this, because the D2MOO code was never run before (the original's `ITEMS_UpdateSets` was used):

* `ITEMMODS_UpdateFullSetBoni` capped its count to `nSetItems - 1` and then tested it against `nSetItems`, so the
  full-set bonus could never apply. The cap now goes to a separate variable used only for the partial bonuses.
* For an unequipped `add func` = 2 piece (no pieces worn), the loop that clears the bonus states started at index -1 of
  `gnItemSetStates`. It now starts at 0.

Without an `ItemStatCost.txt` row 359, every function returns the original count, so unmodded data behaves as before.

Only 1.10f is wired up. The 1.14d patches do not replace D2Common yet.

## Data setup

Edit the `.txt` files and rebuild the `.bin` files as usual for your mod (e.g. extract `data/global/excel` from the
MPQs and run the game with `-direct -txt`).

### ItemStatCost.txt

Add one row **directly after `passive_mag_pierce`** so that its ID is 359. Leave every column not listed here empty or 0.

| Column | Value | Why |
|---|---|---|
| `Stat` | `item_setitems_reduction` | |
| `ID` | `359` | must match `STAT_ITEM_SETITEMS_REDUCTION` |
| `Save Bits` | `3` | the stat is stored on the item (save files and the item packet the client receives); 3 bits allow 0..7 |
| `Save Add` | `0` | |
| `Send Bits` | `3` | |
| `descpriority` | e.g. `10` | position in the tooltip |
| `descfunc` | `3` | with `descval` 0: the string alone, without the value |
| `descval` | `0` | |
| `descstrpos` / `descstrneg` | `ModStrSetReduce` | see the string table |

The `Save Bits` matter: without them the stat is not written to the character file and the client never learns of it,
so the tooltip would disagree with the game. If you want values above 1 to show their number, use a `descfunc` that
prints the value (e.g. `descfunc` 1 with `descval` 1 and a string such as "fewer items needed for set bonuses").

### Properties.txt

Add one row:

| Column | Value |
|---|---|
| `code` | `setreduce` |
| `func1` | `1` |
| `stat1` | `item_setitems_reduction` |

### String table

Add the key `ModStrSetReduce`, e.g. "Set bonuses need one fewer item", to your mod's string table
(`patchstring.tbl` or your own `.tbl`).

### An item that carries it

For example, a unique ring in `UniqueItems.txt`: `code` = `rin`, `prop1` = `setreduce`, `min1` = `1`, `max1` = `1`.
Any other property list works the same way.

## Things to check when testing

* Equip 2 of a 3-piece set without the ring: the 2-piece bonus. Put the ring on: the full-set bonus applies (gold lines in
  the tooltip). Take it off: back to the 2-piece bonus.
* Equip 1 piece with the ring: no set bonus (the minimum of 2).
* An `add func` = 2 item shows one more green bonus line with the ring than without it, in the tooltip and in the stats.
* The server refreshes all equipped set items in `D2GAME_ITEMS_UpdateInventoryItems_6FC44A90` (D2Game) after any
  equipment change, and the client in `ITEM_RefreshActiveItems` (D2Client). Both read the stat from the player at that
  time, so equipping or removing the ring re-evaluates every set. Check that this also happens when the ring breaks or
  becomes unusable (requirements no longer met).
* Save and reload the character: the stat must survive on the ring.

## Known limits

* The piece list in the set item's tooltip (`INV_DrawSetItemDescription` in D2Client) still colours only the pieces
  actually worn. The "virtual" piece is not shown.
* The count is read from whichever unit wears the items, so it should work the same for a mercenary wearing set items.
  This is untested.

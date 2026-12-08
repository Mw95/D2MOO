#pragma once

// DYNENV: the world changes during the game (Plan 5, not in the original game).
//
// WalkIn.txt   warps that take a player who walks into them, without a click. The player must leave the warp's box before the next
//              walk-in warp takes them, so arriving next to the way back never bounces them.
// MapEdits.txt rectangles of collision that triggers block or open during the game (always, a timer, the level's weather, a quest),
//              with an optional object as their visible part. The server applies each edit to its rooms as they load, records the
//              collision bits it really changed in each subtile and restores exactly those when the edit ends, so walls the map
//              already had are never removed. Clients get each edit of their level in packet 0x2F and do the same with their rooms.
// Both tables are D2Common's (DataTbls/EnvTbls.h).

struct D2GameStrc;
struct D2UnitStrc;

// Once per game frame, after WEATHER_Update.
void __fastcall WORLDDYN_Update(D2GameStrc* pGame);
// Frees the game's state.
void __fastcall WORLDDYN_FreeGame(D2GameStrc* pGame);
// TRUE when an active MapEdits.txt block covers the warp tile pTile: the warp takes no one.
int __fastcall WORLDDYN_IsWarpBlocked(D2GameStrc* pGame, D2UnitStrc* pTile);

# Dynamic environment (Plans 2 to 5)

These branches make the day/night cycle, level light and weather data-driven, have the server run the weather (Plan 2), make
level generation vary per game (Plan 4), and let the world change while a game runs (Plan 5). Every change
from the original game is marked `DYNENV:` in the code.

The tables are tab-separated `.txt` files in `DATA\GLOBAL\EXCEL`. Each one is optional. When a table is missing from the MPQs, D2Common
uses the stock copy compiled into it (`source/D2Common/src/DataTbls/EnvDefaults.inc`). The stock copies are also in
`data/global/excel/`. All the tables, and the `.inc`, are written by D2Client's `tools/gen_env_tables.py --d2moo <D2MOO checkout>`.
Edit the rows there, not the outputs.

## Plan 2a: day/night cycle and level light (D2Common)

### EnvCycles.txt

| Column | Meaning |
|---|---|
| Set | name of the cycle set |
| Cycle | 0 sunrise, 1 morning, 2 noon, 3 afternoon, 4 sunset, 5 night |
| TicksBegin | where the cycle starts, in degrees of the 360-degree day |
| Period | `day`, `dusk`, `night` or `dawn` (or 0-3) |
| Red, Green, Blue | light colour; it blends into the next cycle's colour |
| TickSpeed | ticks added per environment update while the cycle is current |
| MonDensity | monster population in percent while the cycle is current (100 = unchanged) |

How a set is chosen for an act:

- During the Tainted Sun eclipse: `act<N>eclipse`, else `eclipse`.
- Otherwise: `act<N>`, else `normal`.

A set with missing rows takes them from the first set in the file.

The stock sets reproduce the original tables and speeds:

| Set | Replaces | Speeds | MonDensity |
|---|---|---|---|
| `normal` | the original normal cycle | 1; 2 at night | 125 at night (new) |
| `act3` | the original act 3 timing | 10 at night | 125 at night (new) |
| `act4` | the original act 4 colours | 16 always | 100 |
| `eclipse` | the original eclipse cycle | 1 | 150 (new) |

Changes from the original behaviour:

- Cycle transitions always use the current set. The original took the act 4 colours but the normal table's transition ticks, and
  some functions never used the act 4 table.
- With no room, the act that owns the environment is used, where the original used act I.

### EnvLevelLight.txt

| Column | Meaning |
|---|---|
| Name | label only |
| Level | levels.txt id; leave empty for an act default row |
| Act | 1-5, for act default rows |
| Intensity | > 0 fixes the light level instead of following the sun |
| MaxIntensity | cap on sunlight (default 255) |
| Lerp | 1: move toward Intensity one step per update |
| Red, Green, Blue | when set, replace the cycle colour |

A level uses its own row, else its act's row, else plain sunlight. The stock rows reproduce the original values:

- Act 4 darkness: 16.
- Act 4 level targets: Pandemonium Fortress 128, Outer Steppes 64, Plains of Despair 56, City of the Damned 48.
- The act 5 cap of 170.
- The Rocky Summit's fixed light (200) and colour (245, 240, 255).

The eclipse is now checked before the fixed intensities. The original checked act 4 first, but the eclipse only happens in act 2.

### New exports

| Ordinal | Function |
|---|---|
| 11400 | `ENVTBLS_GetTable(nTable)`: the parsed Weather, LevelEnv, EnvCycles or EnvLevelLight table; the accessors are inline in `DataTbls/EnvTbls.h` |
| 11401 | `ENVIRONMENT_GetMonsterDensityFromAct(pAct)` |
| 11402 | `DRLGDYN_GetDensityPercent(nGameSeed, nLevelId)` (Plan 4) |
| 11403 | `DRLGDYN_GetWeatherProfile(nGameSeed, nLevelId, szProfile, nSize)` (Plan 4) |

Under D2.Detours the original `DATATBLS_LoadAllTxts` is replaced, but `DATATBLS_UnloadAllBins` is not. The tables are therefore also
loaded on first use.

### Client side

The client must run the same D2Common for its colours and cycle speeds to match the server. With the original D2Common.dll, the client
keeps the original cycle. The server still corrects the cycle index and ticks with packet 0x53, but colours and speeds may then differ
from the server's.

## Plan 2b: the server runs the weather (D2Game)

`GAME/Weather.cpp` runs the weather of every level that has a player in it. `WEATHER_Update` is called once per frame from
`GAME_UpdateProgress`, and `WEATHER_FreeGame` from `GAME_FreeGame`. It uses the same Weather.txt and LevelEnv.txt as the client, read
through `ENVTBLS_GetTable`.

### How a level's weather runs

- The state machine is the client's: 0 clear, 1 fade-in, 2 full strength, 3 fade-out. Each state lasts the profile's `Phase<n>Min` plus a
  roll below `Phase<n>Range`, in frames.
- Entering state 1 rolls the level's profile: `Profile`, or `AltProfile` when a roll of 100 is not below `Chance`. Rolling no profile
  keeps the level clear.
- A `Forced` level stays at full strength.
- A level a player enters for the first time starts at a random point of its clear phase.
- A level stops advancing while no player is in it, and resumes where it left off.

### Gameplay columns of Weather.txt (ignored by the client)

| Column | Meaning |
|---|---|
| EffectState | states.txt row (name or number) of the players' weather stat list; empty: 111, unused by the original game |
| Stat1-4, Value1-4 | itemstatcost.txt stats (name or number) carried while the weather is above half strength |
| StrikeRate | strikes per minute per level at full strength; 0: none |
| StrikeRadius | subtiles from a random player in the level |
| StrikeSize | subtiles around the point that are hit |
| StrikeMin, StrikeMax | hit points of damage |
| StrikeElem | `fire`, `ltng`, `cold`, `pois`, `mag` or empty: the resistance applied (capped at 75) |
| StrikeMissile | missiles.txt row (name or number) the clients show; empty: only the flash |

The stat list is refreshed every 2 seconds and lasts 3. It ends within 3 seconds of the weather weakening or of the player leaving.
When the profile changes, the old list is ended before the new one is made.

Strikes hit living players and monsters, never in town, and never take a unit below 1 hit point. The damage is applied to the hit points
directly (as the Storm shrine does), so it causes no hit recovery and gives no experience.

The stock stats:

| Profile | Effect |
|---|---|
| Rain, RainLong, Storm | -5 % movement speed (mud) |
| JungleRain | -5 % movement speed (mud), -10 poison resistance |
| Snow, SnowTundra, SnowSummit | -10 % movement speed |
| Blizzard | -20 % movement speed, -20 cold resistance |
| Sandstorm | -10 % movement speed, -3 light radius |
| Ash | -10 fire resistance |
| Embers | -20 fire resistance |
| Fog | -4 light radius |
| Storm | in addition, 6 lightning strikes a minute for 15-45 lightning damage, shown as missile 232 (lightning strike) |

Fog's reduced vision is the player's light radius only. Monsters notice players as before.

### Night monster density

Outdoors (levels.txt `IsInside` = 0), `D2GAME_PopulateRoom_6FC67190` scales the level's monster density by the current cycle's
`MonDensity`. It applies to rooms populated from then on.

### Packets

Both packets are new; 0x2D and 0x2E are unused by the original game. D2Net's server packet size table and D2Client's command table know
their sizes.

| Id | Size | Contents |
|---|---|---|
| 0x2D | 32 | weather state: level, state, Forced, FadeIn, intensity (0-1024), frames left and total, profile name (16 chars; empty: no weather) |
| 0x2E | 10 | strike: flags (1: flash), missile id (0xFFFF: none), x, y, level |

The server sends 0x2D to a client when the client's level, or that level's profile or state, changes.

### Unverified

Nothing has been built with MSVC or run in game.

- The client must run D2MOO's D2Net.dll, not the original. The original's size table has 0 for 0x2D and 0x2E, and the client splits and
  checks every server packet with it. D2Client (branch `levels/plan-2`) handles both packets; an original D2Client ignores 0x2D and 0x2E,
  but only once D2Net knows their sizes.

- States.txt row 111 needs no special columns: the server sends the state's stat list to the client like any other state. A mod may
  want to give the state an icon or a description.
- The stock stats rely on itemstatcost.txt's send columns for the client to predict the slower movement.

## Plan 4: dynamic level generation (D2Common, D2Game)

Everything is fixed by the game's map seed (`D2DrlgStrc::dwGameLowSeed`), so the server and every client build the same maps, as they do
for the original levels. Each feature uses its own hash-based random stream (`Drlg/D2DrlgDynLayout.h`) and leaves the original's seeds
alone: a level that no table row names is generated exactly as before. The code is in `Drlg/DrlgDynamic.cpp` and `Drlg/DrlgDynLayout.cpp`.

### LevelShuffle.txt: side dungeons trade entrances

| Column | Meaning |
|---|---|
| `Group` | rows of one group trade among themselves; a group only works within one act |
| `Outside` | the level with the entrance, a warp (levels.txt Vis with a Warp) |
| `Inside` | the dungeon's first level |

When an act is built, `DRLGDYN_ShuffleSideAreas` permutes each group's dungeons over its entrances. It rewrites both ends in the act's warp
table (`D2DrlgWarpStrc::nVis`), so the way out of a dungeon leads back to the entrance it was reached from. The entrance keeps its look:
the Den of Evil's cave mouth in the Blood Moor may lead into the Hole. A row is ignored when either end of its warp is not found.

The stock groups hold only side areas. Quest levels on the main path, and every waypoint, keep their places.

| Act | Dungeons |
|---|---|
| 1 | Den of Evil, Cave, Hole, Forgotten Tower, Pit |
| 2 | Stony Tomb, Ancient Tunnels |
| 3 | Spider Cave, Swampy Pit, and the six Kurast temples |
| 5 | Drifter Cavern, Icy Cellar |

Act 5's red portals are objects, not warps, and are not shuffled.

### MazeLayouts.txt: cave-shaped mazes

| Column | Meaning |
|---|---|
| `Level` | a maze level |
| `Style` | `cave` (the only style) |
| `Fill`, `Steps`, `Birth`, `Survive` | the cellular automaton: percent open at the start, smoothing passes, and the open-neighbour counts (of 8) for a closed cell to open and for an open one to stay open |
| `Rooms` | percent of the level's lvlmaze.txt room count |

The original grows a maze by adding rooms next to random rooms. With a row, `DRLGDYN_GrowMazeLayout` first builds a cave map on a grid of
maze-room cells. The map is centred on the level's first room, connected, and holds between one and one and a half times the rooms
wanted. It then adds rooms breadth first from the entrance, only on open cells, through the original `DRLGMAZE_AddAdjacentMazeRoom`. The
original growth then only tops up a level the map could not fill. Special rooms (entrances, exits, bosses, chests) are placed afterwards
as before, so quests are unchanged.

This is a new layout algorithm, not a new levels.txt DrlgType: a new type would need its own room and tile code in every place that
switches on the type. The cave map reuses the maze's room presets, so it needs no new tiles.

`tools/dynlevels/run.sh` builds 8000 maps with the stock settings and checks that:

- two builds from one seed are identical;
- every open cell is connected to the centre, and the border is closed;
- different seeds give different maps;
- the map sizes stay in range;
- the checksum is unchanged, so the same maps come out with any compiler.

### LevelBiomes.txt: biome bands in the wilderness

| Column | Meaning |
|---|---|
| `Level` | an outdoor level; several rows may name it, and the first that applies wins |
| `Side`, `Depth` | the band along side `N`, `E`, `S` or `W` (`any`: rolled per game), `Depth` percent of the level deep |
| `Chance` | percent of games in which the band appears |
| `SubFrom` | a level whose levels.txt `SubType`/`SubTheme` the band uses |
| `SubType`, `SubTheme` | or these, directly |

Each 8x8 outdoor room in the band runs another level's tile substitutions (lvlsub.txt: patches of ground, plants, rocks), through
`DRLGOUTPLACE_CreateOutdoorRoomEx`. The donor must use the same tiles (levels.txt `LevelType`), because a substitution only replaces tiles
the level has loaded. The stock rows pair neighbouring wilderness levels of acts 1 and 2. Whether a pair looks clearly different
depends on the two levels' lvlsub.txt data, which this work does not change.

### LevelVariance.txt: size, density and weather per game

| Column | Meaning |
|---|---|
| `SizeMin`, `SizeMax` | percent of the level's size, one roll for both sides, rounded to 8 tiles (at least 40) |
| `DensityMin`, `DensityMax` | percent of the level's monster density |
| `Weather` | a comma list of Weather.txt profiles (`none`: no weather); one is picked per game in place of the LevelEnv.txt `Profile` |

Where each value is applied:

- **Size:** the act's level-link data (`DRLGOUTPLACE`, used by acts 1, 2, 4 and 5). Act 3's jungles have their own placement and keep
  their sizes.
- **Density:** the monster regions (`MONSTERREGION_InitializeAll`), seeded by the game's monster seed. The night scaling of Plan 2 comes
  on top.
- **Weather:** D2Game's weather rolls, seeded by the game's init seed; the client follows the server's 0x2D packet.

### Unverified

- Nothing has been built with MSVC or run in game.
- The shuffle has only been reasoned through: the warp code reads `nVis` from the per-act table in every place (`DRLGROOM_GetVisArrayFromLevelId`), but no game has
  walked through a shuffled entrance yet.
- Linkers of acts 1, 2, 4 and 5 place levels by their sizes; level sizes outside the original's were not tried in all of them.
- The stock biome pairs are guesses at good-looking combinations.

## Plan 5: the world changes during the game (D2Game)

The code is in `D2Game/src/GAME/WorldDyn.cpp`. It runs every frame after the weather, and its tables are D2Common's (`EnvTbls.h`).

### WalkIn.txt: walk-in warps

| Column | Meaning |
|---|---|
| `Level` | the level holding the warps |
| `Warp` | only warp tiles of this lvlwarp.txt row; empty: all of the level's |
| `Margin` | subtiles added around the warp's selection box (lvlwarp.txt `SelectX/Y/DX/DY`) |

Every second frame, the warp takes a player who stands in its box, exactly as a click would (`SUNIT_WarpPlayer`). The levels still
load separately: what changes is that walking down the cave mouth or stairs is enough.

A player is armed only once they have stood outside every walk-in box since their last warp. A player arriving next to the way back is
therefore not sent back at once. The original's exit walk (`ExitWalkX/Y`) moves them out of the box. The stock rows cover the
entrances and stairs of the shuffled side dungeons (Plan 4).

### MapEdits.txt: map changes and timed events

| Column | Meaning |
|---|---|
| `Level` | the level |
| `Anchor`, `AnchorId` | `warp` (a warp tile; `AnchorId`: its lvlwarp.txt row, empty: the first found), `object` (an object of objects.txt row `AnchorId`), or `level` (the level's top-left corner) |
| `OffsetX`, `OffsetY`, `SizeX`, `SizeY` | the rectangle, in subtiles, centred this far from the anchor (at most 16 x 16) |
| `Action`, `Mask` | `block` sets the collision bits `Mask` (default 0x1005: wall, missile barrier, no path); `open` clears them |
| `Object`, `ObjMode` | an optional object (objects.txt row) placed in the centre while the edit holds: its visible part |
| `Trigger` | `always`; `timer` (every `Period` frames, with `Chance` percent, for `Duration` frames); `weather` (while the level's weather is at full strength); `quest` (once a player in the game has flag `QuestFlag` of quest `Quest`; flag 0 means completed) |
| `Message` | a gold system line for the players in the level when the edit begins |

How an edit runs:

- **Anchor.** It is looked up near the players of the level until it is found, so a level nobody has visited is never touched.
- **Collision.** It is applied to the rooms that are loaded, every fourth frame, so a room that loads later gets it too. For each
  subtile the edit records once which bits it really changes: those the map does not have (block) or has (open). Ending the edit restores
  exactly those, so a cliff next to a blocked cave mouth stays a cliff.
- **Warps.** A blocked warp takes no one, whether clicked (`PlrMsg.cpp`) or walked into.
- **Object.** It is spawned when the edit begins and removed when it ends. If its room was unloaded, the edit keeps looking for it for
  five minutes.

Clients get each edit of their level in the new packet 0x2F (`D2GSPacketSrv2F`, 14 bytes, added to `D2Net`). Every edit of a level is
sent again when a player enters it, so a client never keeps a stale block.

The stock rows are three events:

- a cave-in that buries the Cold Plains cave mouth about once in 24 minutes, for 72 seconds;
- the same at the Tamoe Highland pit;
- a flood that closes a Black Marsh passage while its weather is at full strength.

They place no object: the stock objects.txt has no rubble object, and which object looks right is a matter for the mod's own data. The
message tells the player what happened.

### Unverified

- Nothing has been built with MSVC or run in game.
- The units of lvlwarp.txt's `SelectX/Y/DX/DY` were taken to be subtiles, like `ExitWalkX/Y`. If they are not, the walk-in boxes are
  the wrong size and `Margin` must make up for it.
- An object spawned with `SUNIT_AllocUnitData` was not tried with every objects.txt class.

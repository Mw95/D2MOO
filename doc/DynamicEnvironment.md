# Dynamic environment (Plan 2)

This branch makes the day/night cycle, level light and weather data-driven, and has the server run the weather. Every change
from the original game is marked `DYNENV:` in the code.

The tables are tab-separated `.txt` files in `DATA\GLOBAL\EXCEL`. Each one is optional. When a table is missing from the MPQs, D2Common
uses the stock copy compiled into it (`source/D2Common/src/DataTbls/EnvDefaults.inc`). The stock copies are also in
`data/global/excel/`. All four tables, and the `.inc`, are written by D2Client's `tools/gen_env_tables.py --d2moo <D2MOO checkout>`.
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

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

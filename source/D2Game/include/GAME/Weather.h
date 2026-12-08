#pragma once

// DYNENV: the server's weather (not in the original game).
//
// The server runs the weather of every level that has a player in it, from D2Common's copies of Weather.txt and LevelEnv.txt (see
// DataTbls/EnvTbls.h), and tells the clients with packet 0x2D. A level's state machine is the client's: 0 clear, 1 fade-in, 2 full
// strength, 3 fade-out, each state lasting the profile's Phase<n>Min + a roll below Phase<n>Range frames. Entering state 1 rolls the level's
// profile: Profile, or AltProfile if a roll of 100 is not below Chance. A Forced level stays at full strength.
//
// While the weather is above half strength, players in the level carry a timed stat list (Weather.txt EffectState, Stat1-4/Value1-4); a
// profile with a StrikeRate strikes the ground near players at full strength (packet 0x2E, damage that never kills).

struct D2GameStrc;

// Once per game frame, after GAME_UpdateEnvironment.
void __fastcall WEATHER_Update(D2GameStrc* pGame);
// Frees the game's weather state.
void __fastcall WEATHER_FreeGame(D2GameStrc* pGame);
// The weather state of a level (0 clear, 1 fade-in, 2 full strength, 3 fade-out), or -1 when it has no weather in this game.
int __fastcall WEATHER_GetStormState(D2GameStrc* pGame, int nLevelId);

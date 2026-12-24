#pragma once

#include <stdint.h>

// Creatures 2 music (Clean Specs/Creatures 2/33-SOUND-AND-MUSIC.md): Sounds/Music.mng, played by
// the same player as the other games, with the track named by the room in the middle of the
// view. Mood and threat stay at their starting values until there are creatures.
namespace C2Music {

void load();
// The player's upkeep, about every 100 ms of real time; call it every frame (C2-SND-051).
void update();
// Every 20th tick: the track for where the player is looking (C2-SND-054)
void choose_track();
// `musc`: 0 volume, 1 mood, 2 threat (0 to 255), 3 automatic update (C2-CMD-103)
int32_t setting(int32_t which);
void set_setting(int32_t which, int32_t value);

} // namespace C2Music

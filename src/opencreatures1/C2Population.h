#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

// The world's populations over time, for the Ecology Kit's graph (Clean Specs/Creatures 2 C2-BUG-211,
// C2-FIX-311): the original's kit never shows its population graph.
namespace C2Population {

constexpr size_t CATEGORIES = 6;
extern const char* const NAMES[CATEGORIES]; // Norns, Grendels, Ettins, plants, insects, animals

using Sample = std::array<int32_t, CATEGORIES>; // 32 bits each, not a byte: a thousand plants don't wrap

// Counts the world now and keeps it (the game calls this twice a second); an hour is kept
void sample();
// A new world starts again
void clear();
const std::deque<Sample>& history();

} // namespace C2Population

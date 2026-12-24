#pragma once

#include "PathManager.h"

#include <array>
#include <filesystem>
#include <stdint.h>
#include <string>
#include <vector>

// Not in the original: any number of Norn breeds, whatever slot digits they use.
//
// The original names body-part sprites <part><sex><age><slot>, so a game has ten breeds and a
// breed installed into a slot that's in use overwrites the one there. Here each breed is a
// folder in the engine's own data, Breeds/<name>/ with Images, Body Data and optionally
// Genetics, never merged into the game's folders. A breed is known by a key made from its
// files, so two breeds using the same slot are told apart. Its body parts are named like "A048@3f2a9c1e": the
// slot name, then the key, which the path lookup sends to the breed's folder.
//
// The breeds already in the game's Images folder are adopted: copied (never moved) into the
// library, so they survive another breed being installed over their slot.
//
// Creatures' breeds are numbers as before: 0-9 are the game's own Images folder, and
// FIRST_LIBRARY_BREED and up are library breeds (for this session only; files and saves
// use the key). The genome still holds a slot digit, so worlds, genomes and exports stay
// readable by the original game.
namespace BreedLibrary {

constexpr int32_t FIRST_LIBRARY_BREED = 10;

// Breeds/ in the session profile, or else in the engine's preferences folder
std::filesystem::path folder();
// For tests: a different folder, and the registry forgotten. Empty for the default.
void set_folder(const std::filesystem::path&);

// Takes in new, changed and removed breeds, and adopts the game's, at most every couple of
// seconds unless forced. Returns whether any breed was added or removed.
bool poll(bool force = false);

bool is_library(int32_t breed);
// the digit in the breed's file names; a game breed is its own digit
int32_t slot(int32_t breed);
// the breed's folder name, or "slot N"
std::string name(int32_t breed);
std::string key(int32_t breed);
std::vector<int32_t> library_breeds();

// The breed a body-part sprite name belongs to
int32_t breed_of_sprite(const std::string& name);
// A body-part sprite name, "<part><sex><age><slot>" or with "@<key>" for a library breed
std::string sprite_name(char part, int sex_digit, int age, int32_t breed);

// The breeds to try, in order, for a body part of the given breed when it has no sprite for
// it: the breed itself, then the game's breeds from its slot down, as before.
std::vector<int32_t> fallbacks(int32_t breed);

// The breeds that might have made a body part of a slot, most likely first: the library
// breed adopted from the game's current files for that slot, the other library breeds using
// it, then the game's own slot
std::vector<int32_t> candidates(int32_t slot);

// The breeds for a genome's four appearance slots (head, body, legs, arms; -1 for none).
// Each region keeps a hinted breed using its slot (the creature's own or its parents'), the
// same region's first; otherwise the most likely breed for the slot.
std::array<int32_t, 4> resolve(const std::array<int32_t, 4>& slots, const std::vector<std::array<int32_t, 4>>& hints);

// Of breeds a creature's sizes and body data can't tell apart, the one with the Genetics
// folder sharing the most of its genes, or -1 if that doesn't single one out
int32_t closest_genome(const std::vector<int32_t>& breeds, const std::vector<uint8_t>& genome);

// The breeds a creature was built from, kept in the library across worlds and sessions so
// its children and saves find them again. -1 where not known.
void remember(const std::string& moniker, const std::array<int32_t, 4>& breeds);
std::array<int32_t, 4> remembered(const std::string& moniker);

// For PathManager: the file for a library name ("a048@3f2a9c1e.spr", "...@2x.s32"), or empty
std::filesystem::path find(PathType, const std::string& name);

} // namespace BreedLibrary

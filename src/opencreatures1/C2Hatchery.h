#pragma once

#include <filesystem>
#include <stdint.h>
#include <string>
#include <vector>

// Creatures 2's Hatchery (Clean Specs/Creatures 2/19-EGGS-AND-EXPORTS.md section 9): the .egg
// files in the Eggs folder, and hatching one into the world beside the incubator.
namespace C2Hatchery {

struct Egg {
	std::filesystem::path file;
	std::string description, first, second;
	int32_t sex = 0, picture = 0;
	std::vector<uint8_t> first_genome, second_genome;
	bool used = false; // hatched, and not restocked since (C2-EGG-062)
};

// An egg file's contents (C2-EGG-050). Throws if it isn't an egg file.
Egg read_egg(const std::filesystem::path&);
// Every egg file in the Eggs folder, in name order, used ones too
std::vector<Egg> eggs();
// Marks an egg file used or available; kept with the engine's data, across worlds
void set_used(const Egg&, bool);
// Makes up to four used eggs, picked at random, available again (C2-EGG-066)
void restock();
// Writes its genomes, makes the egg object and marks it used (C2-EGG-063, C2-EGG-064). `slot`
// is its place in the window, 0 to 15, which sets where the egg lands.
// Returns false, doing nothing, at the limit of living Norns (C2-FIX-237).
bool hatch(const Egg&, int32_t slot);

} // namespace C2Hatchery

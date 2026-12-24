#include "CreatureSprites.h"

#include "BreedLibrary.h"
#include "EngineContext.h"
#include "PathManager.h"
#include "common/Exception.h"
#include "common/io/FileReader.h"
#include "common/endianlove.h"
#include "fileformats/sfc/CGallery.h"
#include "fileformats/attFile.h"
#include "fileformats/sfc/Body.h"
#include "fileformats/sfc/Creature.h"
#include "fileformats/sfc/Limb.h"

#include <algorithm>
#include <array>
#include <fmt/core.h>
#include <map>
#include <utility>

namespace {

constexpr std::array<char, 12> PART_LETTERS = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L'};

CreatureBodyRegion region_for_part(char part) {
	switch (part) {
		case 'A': return CreatureBodyRegion::HEAD;
		case 'B': return CreatureBodyRegion::BODY;
		case 'C':
		case 'D':
		case 'E':
		case 'F':
		case 'G':
		case 'H': return CreatureBodyRegion::LEGS;
		default: return CreatureBodyRegion::ARMS;
	}
}

using ImageSizes = std::vector<std::pair<int32_t, int32_t>>;

std::map<std::string, ImageSizes>& sprite_size_cache() {
	static std::map<std::string, ImageSizes> cache;
    static uint64_t generation = 0;
    if (generation != g_engine_context.generation()) { cache.clear(); generation = g_engine_context.generation(); }
	return cache;
}

// Reads just the header of a sprite file. Empty if the file doesn't exist.
const ImageSizes& sprite_sizes(const std::string& name) {
	auto& cache = sprite_size_cache();
	auto it = cache.find(name);
	if (it != cache.end()) {
		return it->second;
	}
	ImageSizes sizes;
	auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, name + ".spr");
	if (!path.empty()) {
		FileReader in(path);
		uint16_t count = read16le(in);
		for (uint16_t i = 0; i < count; ++i) {
			read32le(in); // offset
			int32_t width = read16le(in);
			int32_t height = read16le(in);
			sizes.emplace_back(width, height);
		}
	}
	return cache[name] = sizes;
}

// Whether a body part's body data is the saved creature's: what tells apart breeds whose
// sprites are the same sizes. `part` is the index in PART_LETTERS.
bool body_data_matches(const std::string& name, const sfc::CreatureV1& creature, size_t part) {
	static const std::array<std::pair<std::shared_ptr<sfc::LimbV1> sfc::CreatureV1::*, int>, 12> LIMBS = {{
		{&sfc::CreatureV1::head, 0}, {nullptr, 0}, {&sfc::CreatureV1::left_thigh, 0}, {&sfc::CreatureV1::left_thigh, 1},
		{&sfc::CreatureV1::left_thigh, 2}, {&sfc::CreatureV1::right_thigh, 0}, {&sfc::CreatureV1::right_thigh, 1},
		{&sfc::CreatureV1::right_thigh, 2}, {&sfc::CreatureV1::left_arm, 0}, {&sfc::CreatureV1::left_arm, 1},
		{&sfc::CreatureV1::right_arm, 0}, {&sfc::CreatureV1::right_arm, 1}}};
	auto path = g_engine_context.paths->find_path(PATH_TYPE_BODY_DATA, name + ".att");
	if (path.empty()) {
		return false;
	}
	FileReader in(path);
	const auto att = ReadAttFile(in);
	if (part == 1) {
		if (!creature.body) {
			return false;
		}
		for (size_t frame = 0; frame < 10; ++frame) {
			for (size_t p = 0; p < 6; ++p) {
				const auto& saved = creature.body->body_data[p][frame];
				if (saved.x != static_cast<int8_t>(att.attachments[frame][p * 2]) || saved.y != static_cast<int8_t>(att.attachments[frame][p * 2 + 1])) {
					return false;
				}
			}
		}
		return true;
	}
	const sfc::LimbV1* limb = (creature.*LIMBS[part].first).get();
	for (int i = 0; i < LIMBS[part].second && limb; ++i) {
		limb = limb->next.get();
	}
	if (!limb) {
		return false;
	}
	for (size_t frame = 0; frame < 10; ++frame) {
		const auto& saved = limb->limb_data[frame];
		const auto& a = att.attachments[frame];
		if (saved.startx != static_cast<uint8_t>(a[0]) || saved.starty != static_cast<uint8_t>(a[1]) ||
			saved.endx != static_cast<uint8_t>(a[2]) || saved.endy != static_cast<uint8_t>(a[3])) {
			return false;
		}
	}
	return true;
}

int sex_digit_for(const sfc::CreatureV1& creature) {
	// Male Norns use 0 and female Norns use 4, confirmed against saved creatures.
	// Assumption, not yet confirmed by a saved creature: Grendels (genus 2) use 1 and 5,
	// matching the "100" and "500" sprites shipped with the game.
	int digit = creature.sex == 2 ? 4 : 0;
	if (creature.genus == 2) {
		digit += 1;
	}
	return digit;
}

} // namespace

void refresh_creature_sprite_metadata() {
	// Imports are an explicit retry point after the player installs a breed.
	// Discard positive entries too: a newly installed breed can replace a slot.
	sprite_size_cache().clear();
}

std::string creature_body_part_sprite(char part, int sex_digit, int age, int breed) {
	for (int a = age; a >= 0; --a) {
		auto name = BreedLibrary::sprite_name(part, sex_digit, a, breed);
		if (!sprite_sizes(name).empty()) {
			return name;
		}
	}
	return {};
}

std::vector<std::string> creature_body_part_sprites_for_saved_gallery(const sfc::CreatureV1& creature, const std::vector<uint8_t>* genome) {
	if (!creature.gallery) {
		throw Exception(fmt::format("Creature {:?} has no gallery", creature.moniker));
	}
	const auto& saved = creature.gallery->images;
	const int sex_digit = sex_digit_for(creature);

	// The parts of each body region are next to each other in the gallery, so walk through
	// it one region at a time, finding the breeds whose sprites match the saved sizes and
	// whether their body data is the creature's too. Breeds made with the same tools can
	// share a region's sizes and body data, so the creature is matched as a whole: the breed
	// matching in the most regions, and if that's a tie the one it was built from, then the
	// one with its genes. A region takes the breed it was built from, then that breed, then
	// any that fits, so a child of two breeds keeps its mix.
	std::vector<int32_t> breeds;
	const auto known = BreedLibrary::remembered(creature.moniker);
	for (int32_t breed : known) {
		if (breed >= 0) {
			breeds.push_back(breed);
		}
	}
	for (int32_t slot = 0; slot <= 9; ++slot) {
		for (int32_t breed : BreedLibrary::candidates(slot)) {
			if (std::find(breeds.begin(), breeds.end(), breed) == breeds.end()) {
				breeds.push_back(breed);
			}
		}
	}
	struct Match {
		int32_t breed;
		std::vector<std::string> names;
		bool exact;
	};
	std::array<std::vector<Match>, 4> regions;
	std::map<int32_t, int> exact_regions;
	size_t pos = 0;
	size_t i = 0;
	size_t region_index = 0;
	while (i < PART_LETTERS.size()) {
		const auto region = region_for_part(PART_LETTERS[i]);
		size_t region_end = i;
		while (region_end < PART_LETTERS.size() && region_for_part(PART_LETTERS[region_end]) == region) {
			region_end++;
		}

		size_t next_pos = pos;
		for (int32_t breed : breeds) {
			std::vector<std::string> region_names;
			size_t region_pos = pos;
			bool matches = true;
			for (size_t j = i; j < region_end && matches; ++j) {
				auto name = creature_body_part_sprite(PART_LETTERS[j], sex_digit, creature.age, breed);
				const auto& sizes = sprite_sizes(name);
				matches = !name.empty() && region_pos + sizes.size() <= saved.size();
				for (size_t k = 0; k < sizes.size() && matches; ++k) {
					matches = saved[region_pos + k].width == sizes[k].first && saved[region_pos + k].height == sizes[k].second;
				}
				region_names.push_back(name);
				region_pos += sizes.size();
			}
			if (!matches) {
				continue;
			}
			bool exact = true;
			for (size_t j = i; j < region_end && exact; ++j) {
				exact = body_data_matches(region_names[j - i], creature, j);
			}
			exact_regions[breed] += exact;
			if (regions[region_index].empty()) {
				next_pos = region_pos;
			}
			regions[region_index].push_back({breed, std::move(region_names), exact});
		}
		if (regions[region_index].empty()) {
			throw Exception(fmt::format("Couldn't find body-part sprites matching the saved gallery of creature {:?} (body region {})",
				creature.moniker, static_cast<int>(region)));
		}
		pos = next_pos;
		i = region_end;
		region_index++;
	}

	int most = 0;
	for (const auto& [breed, count] : exact_regions) {
		most = std::max(most, count);
	}
	std::vector<int32_t> tied;
	for (int32_t breed : breeds) {
		if (exact_regions[breed] == most) {
			tied.push_back(breed);
		}
	}
	int32_t whole = tied.empty() ? -1 : tied.front();
	if (tied.size() > 1 && std::find(known.begin(), known.end(), whole) == known.end()) {
		std::vector<uint8_t> file;
		if (!genome) {
			if (auto path = g_engine_context.paths->find_path(PATH_TYPE_GENETICS, creature.moniker + ".gen"); !path.empty()) {
				FileReader in(path);
				file = in.read_to_end();
				genome = &file;
			}
		}
		if (genome) {
			if (int32_t closest = BreedLibrary::closest_genome(tied, *genome); closest >= 0) {
				whole = closest;
			}
		}
	}

	std::vector<std::string> names;
	for (size_t r = 0; r < regions.size(); ++r) {
		auto with = [&](int32_t breed, bool exact) {
			return std::find_if(regions[r].begin(), regions[r].end(), [&](const Match& m) { return m.breed == breed && (m.exact || !exact); });
		};
		auto chosen = with(known[r], true);
		if (chosen == regions[r].end()) {
			chosen = with(whole, true);
		}
		if (chosen == regions[r].end()) {
			chosen = std::find_if(regions[r].begin(), regions[r].end(), [](const Match& m) { return m.exact; });
		}
		if (chosen == regions[r].end()) {
			chosen = with(whole, false);
		}
		if (chosen == regions[r].end()) {
			chosen = regions[r].begin();
		}
		names.insert(names.end(), chosen->names.begin(), chosen->names.end());
	}
	if (pos != saved.size()) {
		throw Exception(fmt::format("Body-part sprites for creature {:?} have {} images, but its saved gallery has {}",
			creature.moniker, pos, saved.size()));
	}
	return names;
}

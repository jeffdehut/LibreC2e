#include "BreedLibrary.h"

#include "CreatureGenetics.h"
#include "CreatureSprites.h"
#include "EngineContext.h"
#include "GameVersion.h"
#include "PersistentFile.h"
#include "common/Ascii.h"
#include "common/SessionProfile.h"
#include "common/case_insensitive_filesystem.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <chrono>
#include <fmt/core.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace BreedLibrary {

namespace {

constexpr size_t KEY_LENGTH = 12;

struct Breed {
	std::string key;
	fs::path dir;
	int32_t slot = 0;
	bool present = false;
};

std::vector<Breed> s_breeds; // breed FIRST_LIBRARY_BREED + i
std::map<std::string, int32_t> s_by_key;
std::map<int32_t, std::string> s_current; // slot -> key of the game's current files for it
fs::path s_folder;
bool s_folder_set = false;
std::chrono::steady_clock::time_point s_last_poll;
bool s_polled = false;
// keys by the files' names, sizes and times, so unchanged breeds aren't read again
std::map<std::string, std::string> s_key_cache;
std::string s_game_signature;
std::string s_game_seen;
std::map<std::string, std::array<std::string, 4>> s_creatures;
std::map<std::string, std::set<std::vector<uint8_t>>> s_genes; // by key: its genomes' genes
bool s_creatures_loaded = false;

// "a048": a body-part sprite (part a-l, sex, age and slot digits). Monikers start with a digit.
bool is_body_part(const std::string& stem) {
	if (stem.size() != 4) {
		return false;
	}
	const char part = to_ascii_lowercase(stem[0]);
	return part >= 'a' && part <= 'l' && std::isdigit(static_cast<unsigned char>(stem[1])) &&
		std::isdigit(static_cast<unsigned char>(stem[2])) && std::isdigit(static_cast<unsigned char>(stem[3]));
}

// A breed folder's body-part sprites by slot: lower-case stem -> the file
std::map<int32_t, std::map<std::string, fs::path>> body_parts(const fs::path& images) {
	std::map<int32_t, std::map<std::string, fs::path>> slots;
	std::error_code err;
	if (images.empty() || !fs::is_directory(images, err)) {
		return slots;
	}
	for (const auto& entry : fs::directory_iterator(images, err)) {
		if (to_ascii_lowercase(entry.path().extension().string()) != ".spr") {
			continue;
		}
		const auto stem = to_ascii_lowercase(entry.path().stem().string());
		if (is_body_part(stem) && entry.is_regular_file(err)) {
			slots[stem[3] - '0'][stem] = entry.path();
		}
	}
	return slots;
}

fs::path subfolder(const fs::path& dir, const char* name) {
	std::error_code err;
	return case_insensitive_filesystem::canonical(dir / name, err);
}

fs::path find_file(const fs::path& folder, const std::string& name) {
	std::error_code err;
	return folder.empty() ? fs::path() : case_insensitive_filesystem::canonical(folder / name, err);
}

std::vector<uint8_t> read_bytes(const fs::path& path, size_t limit = SIZE_MAX) {
	std::ifstream in(path, std::ios::binary);
	std::vector<uint8_t> data;
	char buffer[4096];
	while (in && data.size() < limit) {
		in.read(buffer, static_cast<std::streamsize>(std::min(sizeof(buffer), limit - data.size())));
		data.insert(data.end(), buffer, buffer + in.gcount());
	}
	return data;
}

// What changes when a breed's files change: their names, sizes and times
std::string signature(const fs::path& dir, const std::map<std::string, fs::path>& sprites) {
	std::string s = dir.string();
	std::error_code err;
	for (const auto& [stem, path] : sprites) {
		s += fmt::format("|{}:{}:{}", stem, fs::file_size(path, err), fs::last_write_time(path, err).time_since_epoch().count());
	}
	return s;
}

// The key: a hash of the body data and the sprites' frame sizes, which is what tells breeds
// apart when matching a saved creature to them (FNV-1a, 64 bits)
std::string make_key(const fs::path& body_data, const std::map<std::string, fs::path>& sprites, const std::string& sig) {
	if (auto it = s_key_cache.find(sig); it != s_key_cache.end()) {
		return it->second;
	}
	uint64_t hash = 14695981039346656037ull;
	auto add = [&](const uint8_t* data, size_t size) {
		for (size_t i = 0; i < size; ++i) {
			hash = (hash ^ data[i]) * 1099511628211ull;
		}
	};
	for (const auto& [stem, path] : sprites) {
		add(reinterpret_cast<const uint8_t*>(stem.data()), stem.size());
		auto header = read_bytes(path, 2);
		const size_t count = header.size() == 2 ? header[0] | header[1] << 8 : 0;
		header = read_bytes(path, 2 + count * 8);
		add(header.data(), header.size());
		if (auto att = find_file(body_data, stem + ".att"); !att.empty()) {
			const auto bytes = read_bytes(att);
			add(bytes.data(), bytes.size());
		}
	}
	auto key = fmt::format("{:016x}", hash).substr(0, KEY_LENGTH);
	s_key_cache[sig] = key;
	return key;
}

const Breed* get(int32_t breed) {
	if (breed < FIRST_LIBRARY_BREED || breed - FIRST_LIBRARY_BREED >= static_cast<int32_t>(s_breeds.size())) {
		return nullptr;
	}
	return &s_breeds[static_cast<size_t>(breed - FIRST_LIBRARY_BREED)];
}

// Registers a breed found in the library; returns whether it's new or came back
bool add(const std::string& key, const fs::path& dir, int32_t slot, std::set<std::string>& seen) {
	if (!seen.insert(key).second) {
		return false; // the same breed in two folders
	}
	auto it = s_by_key.find(key);
	if (it == s_by_key.end()) {
		s_by_key[key] = FIRST_LIBRARY_BREED + static_cast<int32_t>(s_breeds.size());
		s_breeds.push_back({key, dir, slot, true});
		fmt::print("INFO [Breeds] Added breed {:?} (slot {}, key {})\n", dir.filename().string(), slot, key);
		return true;
	}
	auto& b = s_breeds[static_cast<size_t>(it->second - FIRST_LIBRARY_BREED)];
	const bool returned = !b.present;
	b.dir = dir;
	b.present = true;
	return returned;
}

// The library's folders, each with an Images and a Body Data folder
bool scan_library() {
	bool changed = false;
	std::set<std::string> seen;
	std::error_code err;
	const fs::path root = folder();
	if (!root.empty() && fs::is_directory(root, err)) {
		std::vector<fs::path> dirs;
		for (const auto& entry : fs::directory_iterator(root, err)) {
			if (entry.is_directory(err) && entry.path().filename().string().rfind('.', 0) != 0) {
				dirs.push_back(entry.path());
			}
		}
		std::sort(dirs.begin(), dirs.end());
		for (const auto& dir : dirs) {
			const auto body_data = subfolder(dir, "Body Data");
			for (const auto& [slot, sprites] : body_parts(subfolder(dir, "Images"))) {
				changed |= add(make_key(body_data, sprites, signature(dir, sprites)), dir, slot, seen);
			}
		}
	}
	for (auto& b : s_breeds) {
		if (b.present && !seen.count(b.key)) {
			fmt::print("INFO [Breeds] Breed {:?} (key {}) is no longer in the library\n", b.dir.filename().string(), b.key);
			b.present = false;
			changed = true;
		}
	}
	return changed;
}

// Copies the game's breeds into the library: each slot's body-part sprites, their body data
// and any higher-resolution sprites. The game's folders are only read.
bool adopt_game_breeds(bool force) {
	if (is_c2()) {
		return false;
	}
	fs::path images, body_data;
	try {
		images = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "Images");
		body_data = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "Body Data");
	} catch (...) {
		return false; // no game folder yet
	}
	const auto slots = body_parts(images);
	std::string game_signature;
	for (const auto& [slot, sprites] : slots) {
		game_signature += signature(images, sprites);
	}
	if (game_signature == s_game_signature) {
		return false;
	}
	// files still being copied in change between looks: wait until they're the same twice
	if (!force && game_signature != s_game_seen) {
		s_game_seen = game_signature;
		return false;
	}
	s_game_seen = s_game_signature = game_signature;
	bool changed = false;
	s_current.clear();
	for (const auto& [slot, sprites] : slots) {
		const auto key = make_key(body_data, sprites, signature(images, sprites));
		s_current[slot] = key;
		if (auto it = s_by_key.find(key); it != s_by_key.end() && get(it->second)->present) {
			continue;
		}
		const fs::path root = folder();
		if (root.empty()) {
			continue;
		}
		const fs::path target = root / fmt::format("Slot {} {}", slot, key);
		const fs::path temporary = root / fmt::format(".adopting {}", key);
		std::error_code err;
		fs::remove_all(temporary, err);
		fs::create_directories(temporary / "Images", err);
		fs::create_directories(temporary / "Body Data", err);
		bool ok = !err;
		for (const auto& [stem, path] : sprites) {
			ok = ok && fs::copy_file(path, temporary / "Images" / (stem + ".spr"), err);
			if (auto hd = find_file(images, stem + "@2x.s32"); ok && !hd.empty()) {
				ok = fs::copy_file(hd, temporary / "Images" / (stem + "@2x.s32"), err);
			}
			if (auto att = find_file(body_data, stem + ".att"); ok && !att.empty()) {
				ok = fs::copy_file(att, temporary / "Body Data" / (stem + ".att"), err);
			}
		}
		if (ok && !fs::exists(target, err)) {
			fs::rename(temporary, target, err);
			ok = !err;
		}
		if (!ok) {
			fmt::print("WARN [Breeds] Couldn't adopt the game's slot {} breed into {:?}: {}\n", slot, target.string(), err.message());
			fs::remove_all(temporary, err);
			continue;
		}
		fmt::print("INFO [Breeds] Adopted the game's slot {} breed ({} sprites)\n", slot, sprites.size());
		std::set<std::string> seen;
		changed |= add(key, target, slot, seen); // the copy has the same key
	}
	return changed;
}

fs::path creatures_file() {
	auto root = folder();
	return root.empty() ? fs::path() : root / "creatures.txt";
}

void load_creatures() {
	if (s_creatures_loaded) {
		return;
	}
	s_creatures_loaded = true;
	std::ifstream in(creatures_file());
	std::string line;
	while (std::getline(in, line)) {
		std::istringstream fields(line);
		std::string moniker;
		std::array<std::string, 4> keys;
		if (fields >> moniker >> keys[0] >> keys[1] >> keys[2] >> keys[3]) {
			s_creatures[moniker] = keys;
		}
	}
}

} // namespace

fs::path folder() {
	if (s_folder_set) {
		return s_folder;
	}
	if (auto profile = session_profile(); !profile.empty()) {
		return profile / "Breeds";
	}
	char* dir = SDL_GetPrefPath("openc2e", "opencreatures1");
	fs::path path = dir ? fs::path(dir) / "Breeds" : fs::path();
	SDL_free(dir);
	return path;
}

void set_folder(const fs::path& path) {
	s_folder = path;
	s_folder_set = !path.empty();
	s_breeds.clear();
	s_by_key.clear();
	s_current.clear();
	s_key_cache.clear();
	s_game_signature.clear();
	s_game_seen.clear();
	s_creatures.clear();
	s_genes.clear();
	s_creatures_loaded = false;
	s_polled = false;
}

bool poll(bool force) {
	const auto now = std::chrono::steady_clock::now();
	if (!force && s_polled && now - s_last_poll < std::chrono::seconds(2)) {
		return false;
	}
	s_polled = true;
	s_last_poll = now;
	bool changed = scan_library();
	changed |= adopt_game_breeds(force);
	if (changed) {
		refresh_creature_sprite_metadata();
	}
	return changed;
}

bool is_library(int32_t breed) {
	return get(breed) != nullptr;
}

int32_t slot(int32_t breed) {
	const auto* b = get(breed);
	return b ? b->slot : breed;
}

std::string name(int32_t breed) {
	const auto* b = get(breed);
	return b ? b->dir.filename().string() : fmt::format("slot {}", breed);
}

std::string key(int32_t breed) {
	const auto* b = get(breed);
	return b ? b->key : std::string();
}

std::vector<int32_t> library_breeds() {
	std::vector<int32_t> result;
	for (size_t i = 0; i < s_breeds.size(); ++i) {
		if (s_breeds[i].present) {
			result.push_back(FIRST_LIBRARY_BREED + static_cast<int32_t>(i));
		}
	}
	return result;
}

int32_t breed_of_sprite(const std::string& name) {
	if (auto at = name.find('@'); at != std::string::npos) {
		auto it = s_by_key.find(to_ascii_lowercase(name.substr(at + 1, KEY_LENGTH)));
		return it == s_by_key.end() ? -1 : it->second;
	}
	return name.size() >= 4 && std::isdigit(static_cast<unsigned char>(name[3])) ? name[3] - '0' : -1;
}

std::string sprite_name(char part, int sex_digit, int age, int32_t breed) {
	if (const auto* b = get(breed)) {
		return fmt::format("{}{}{}{}@{}", part, sex_digit, age, b->slot, b->key);
	}
	return fmt::format("{}{}{}{}", part, sex_digit, age, breed);
}

std::vector<int32_t> fallbacks(int32_t breed) {
	std::vector<int32_t> result;
	if (is_library(breed)) {
		result.push_back(breed);
	}
	for (int32_t b = std::clamp(slot(breed), 0, 9); b >= 0; --b) {
		result.push_back(b);
	}
	return result;
}

std::vector<int32_t> candidates(int32_t slot_digit) {
	std::vector<int32_t> result;
	if (auto it = s_current.find(slot_digit); it != s_current.end()) {
		if (auto k = s_by_key.find(it->second); k != s_by_key.end() && get(k->second)->present) {
			result.push_back(k->second);
		}
	}
	for (int32_t b : library_breeds()) {
		if (slot(b) == slot_digit && std::find(result.begin(), result.end(), b) == result.end()) {
			result.push_back(b);
		}
	}
	result.push_back(slot_digit);
	return result;
}

std::array<int32_t, 4> resolve(const std::array<int32_t, 4>& slots, const std::vector<std::array<int32_t, 4>>& hints) {
	std::array<int32_t, 4> result{-1, -1, -1, -1};
	for (size_t r = 0; r < 4; ++r) {
		if (slots[r] < 0) {
			continue;
		}
		auto hinted = [&](size_t region) {
			for (const auto& h : hints) {
				if (h[region] >= 0 && slot(h[region]) == slots[r] && (!is_library(h[region]) || get(h[region])->present)) {
					return h[region];
				}
			}
			return -1;
		};
		int32_t breed = hinted(r);
		for (size_t other = 0; other < 4 && breed < 0; ++other) {
			breed = hinted(other);
		}
		result[r] = breed >= 0 ? breed : candidates(slots[r]).front();
	}
	return result;
}

int32_t closest_genome(const std::vector<int32_t>& breeds, const std::vector<uint8_t>& genome) {
	const auto genes = split_genes(genome);
	int32_t best = -1;
	size_t best_score = 0;
	bool tied = false;
	for (int32_t breed : breeds) {
		const auto* b = get(breed);
		if (!b) {
			continue;
		}
		auto [known, fresh] = s_genes.try_emplace(b->key);
		std::error_code err;
		if (const auto folder = subfolder(b->dir, "Genetics"); fresh && !folder.empty()) {
			for (const auto& entry : fs::directory_iterator(folder, err)) {
				if (to_ascii_lowercase(entry.path().extension().string()) == ".gen") {
					for (auto& gene : split_genes(read_bytes(entry.path()))) {
						known->second.insert(std::move(gene));
					}
				}
			}
		}
		const auto score = static_cast<size_t>(std::count_if(genes.begin(), genes.end(), [&](const auto& g) { return known->second.count(g) != 0; }));
		tied = score == best_score && (tied || best >= 0);
		if (score > best_score) {
			best = breed;
			best_score = score;
			tied = false;
		}
	}
	return tied ? -1 : best;
}

void remember(const std::string& moniker, const std::array<int32_t, 4>& breeds) {
	// nothing to record until the game has opened the library (tests never touch it)
	if (!s_polled || moniker.empty() || creatures_file().empty()) {
		return;
	}
	load_creatures();
	std::array<std::string, 4> keys;
	for (size_t r = 0; r < 4; ++r) {
		keys[r] = is_library(breeds[r]) ? key(breeds[r]) : breeds[r] >= 0 ? std::to_string(breeds[r]) : "-";
	}
	auto& entry = s_creatures[moniker];
	if (entry == keys) {
		return;
	}
	entry = keys;
	std::string text;
	for (const auto& [m, k] : s_creatures) {
		text += fmt::format("{} {} {} {} {}\n", m, k[0], k[1], k[2], k[3]);
	}
	try {
		write_persistent_file(creatures_file(), reinterpret_cast<const uint8_t*>(text.data()), text.size());
	} catch (const std::exception& e) {
		fmt::print("WARN [Breeds] Couldn't record {}'s breeds: {}\n", moniker, e.what());
	}
}

std::array<int32_t, 4> remembered(const std::string& moniker) {
	std::array<int32_t, 4> result{-1, -1, -1, -1};
	if (!s_polled) {
		return result;
	}
	load_creatures();
	auto it = s_creatures.find(moniker);
	if (it == s_creatures.end()) {
		return result;
	}
	for (size_t r = 0; r < 4; ++r) {
		const auto& k = it->second[r];
		if (k.size() == 1 && std::isdigit(static_cast<unsigned char>(k[0]))) {
			result[r] = k[0] - '0';
		} else if (auto b = s_by_key.find(k); b != s_by_key.end()) {
			result[r] = b->second;
		}
	}
	return result;
}

fs::path find(PathType type, const std::string& name) {
	const auto at = name.find('@');
	if (at == std::string::npos || (type != PATH_TYPE_IMAGE && type != PATH_TYPE_BODY_DATA)) {
		return {};
	}
	auto it = s_by_key.find(to_ascii_lowercase(name.substr(at + 1, KEY_LENGTH)));
	if (it == s_by_key.end()) {
		return {};
	}
	const auto& b = *get(it->second);
	const auto file = name.substr(0, at) + name.substr(at + 1 + KEY_LENGTH);
	return find_file(subfolder(b.dir, type == PATH_TYPE_IMAGE ? "Images" : "Body Data"), file);
}

} // namespace BreedLibrary

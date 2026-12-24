#include "C2Hatchery.h"

#include "BreedLibrary.h"
#include "C2Creatures.h"
#include "C2Scripts.h"
#include "EngineContext.h"
#include "PathManager.h"
#include "PersistentFile.h"
#include "PointerManager.h"
#include "ViewportManager.h"
#include "common/Ascii.h"
#include "common/Exception.h"
#include "common/Random.h"
#include "common/io/FileReader.h"
#include "common/io/FileWriter.h"
#include "objects/ObjectManager.h"

#include <algorithm>
#include <fmt/core.h>
#include <fstream>
#include <set>

namespace fs = std::filesystem;

namespace C2Hatchery {

namespace {

uint32_t read_u32(const std::vector<uint8_t>& d, size_t at) {
	if (at + 4 > d.size()) {
		throw Exception("The egg file ends early");
	}
	return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | static_cast<uint32_t>(d[at + 3]) << 24;
}

std::vector<uint8_t> slice(const std::vector<uint8_t>& d, size_t at, size_t size) {
	if (at + size > d.size()) {
		throw Exception("The egg file ends early");
	}
	return {d.begin() + static_cast<ptrdiff_t>(at), d.begin() + static_cast<ptrdiff_t>(at + size)};
}

std::string moniker_at(const std::vector<uint8_t>& d, size_t at) {
	std::string m;
	for (size_t i = 0; i < 4 && d[at + i]; ++i) {
		m += static_cast<char>(d[at + i]);
	}
	return m;
}

fs::path used_file() {
	return BreedLibrary::folder().parent_path() / "hatchery-used.txt";
}

std::set<std::string> used_names() {
	std::set<std::string> names;
	std::ifstream in(used_file());
	std::string line;
	while (std::getline(in, line)) {
		names.insert(line);
	}
	return names;
}

void write_used(const std::set<std::string>& names) {
	std::string text;
	for (const auto& name : names) {
		text += name + "\n";
	}
	write_persistent_file(used_file(), text);
}

void write_genome(const std::string& moniker, const std::vector<uint8_t>& bytes) {
	auto out = g_engine_context.paths->create_file(PATH_TYPE_GENETICS, moniker + ".gen");
	out.write(bytes.data(), bytes.size());
	out.close();
}

} // namespace

Egg read_egg(const fs::path& path) {
	FileReader in(path);
	const auto d = in.read_to_end();
	if (d.size() < 26 || d[0] != 'e' || d[1] != 'g' || d[2] != 'g' || d[3] != 'f') {
		throw Exception(fmt::format("{:?} is not an egg file", path.filename().string()));
	}
	Egg egg;
	egg.file = path;
	egg.sex = d[4];
	egg.picture = d[5] % 17;
	egg.first = moniker_at(d, 14);
	egg.second = moniker_at(d, 18);
	const size_t description = read_u32(d, 22);
	const auto text = slice(d, 26, description);
	egg.description.assign(text.begin(), text.end());
	size_t at = 26 + description;
	const size_t first = read_u32(d, at);
	egg.first_genome = slice(d, at + 4, first);
	at += 4 + first;
	if (!egg.second.empty()) {
		egg.second_genome = slice(d, at + 4, read_u32(d, at));
	}
	return egg;
}

std::vector<Egg> eggs() {
	std::vector<Egg> found;
	const auto folder = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "Eggs");
	std::error_code err;
	if (folder.empty() || !fs::is_directory(folder, err)) {
		return found;
	}
	for (const auto& entry : fs::directory_iterator(folder, err)) {
		if (to_ascii_lowercase(entry.path().extension().string()) != ".egg") {
			continue;
		}
		try {
			found.push_back(read_egg(entry.path()));
		} catch (const std::exception& e) {
			fmt::print("WARN [C2Hatchery] {}\n", e.what());
		}
	}
	const auto used = used_names();
	for (auto& egg : found) {
		egg.used = used.count(egg.file.filename().string()) != 0;
	}
	std::sort(found.begin(), found.end(), [](const Egg& a, const Egg& b) { return a.file.filename() < b.file.filename(); });
	return found;
}

void set_used(const Egg& egg, bool used) {
	auto names = used_names();
	if (used) {
		names.insert(egg.file.filename().string());
	} else {
		names.erase(egg.file.filename().string());
	}
	write_used(names);
}

void restock() {
	const auto names = used_names();
	std::vector<std::string> present;
	for (const auto& egg : eggs()) {
		if (egg.used) {
			present.push_back(egg.file.filename().string());
		}
	}
	auto kept = names;
	for (int i = 0; i < 4 && !present.empty(); ++i) {
		const size_t pick = static_cast<size_t>(rand_int32(0, static_cast<int32_t>(present.size()) - 1));
		kept.erase(present[pick]);
		present.erase(present.begin() + static_cast<ptrdiff_t>(pick));
	}
	write_used(kept);
}

bool hatch(const Egg& egg, int32_t slot) {
	// C2-FIX-237: the Hatchery reads the same limit of living Norns as every other route
	if (C2Creatures::norn_limit_reached()) {
		C2Creatures::say_to_player(fmt::format("There are already {} Norns: this egg waits in the Hatchery.", C2Creatures::norn_limit()));
		return false;
	}
	set_used(egg, true);
	write_genome(egg.first, egg.first_genome);
	if (!egg.second.empty()) {
		write_genome(egg.second, egg.second_genome);
	}
	g_engine_context.viewport->set_scroll_position(4576, 646);
	const auto second = egg.second.empty() ? std::string("0") : "tokn " + egg.second;
	C2Scripts::run_text(fmt::format("inst,new: simp eggs 8 {} 2000 0,pose 3,setv cls2 2 5 2,setv attr 195,new: gene tokn {} {} obv0,setv obv1 {},tick 2400,mvto {} 735,setv grav 1,dde: hatc,endm",
							8 * egg.picture, egg.first, second, egg.sex, 4900 + 30 * slot),
		g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool));
	fmt::print("INFO [C2Hatchery] {} ({}) is by the incubator\n", egg.file.filename().string(), egg.description);
	return true;
}

} // namespace C2Hatchery

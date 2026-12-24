#include "C2History.h"

#include "C2Creatures.h"
#include "C2World.h"
#include "CreatureGenetics.h"
#include "PersistentFile.h"
#include "WorldSystems.h"
#include "common/Ascii.h"
#include "common/Exception.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "objects/Creature.h"

#include <ctime>
#include <fmt/core.h>
#include <fstream>
#include <iterator>
#include <set>

namespace fs = std::filesystem;

namespace C2History {

namespace {

uint32_t (*s_now)() = [] { return static_cast<uint32_t>(std::time(nullptr)); };
fs::path s_folder;
int32_t s_alive = 0;
// C2-FIX-233: the Chronicles figures come from the registers; kept until one is written
bool s_derived_valid = false;
int32_t s_derived_alive = 0, s_derived_deaths = 0;
size_t s_derived_files = 0;

void derive() {
	if (s_derived_valid) {
		return;
	}
	s_derived_alive = s_derived_deaths = 0;
	const auto registers = all();
	s_derived_files = registers.size();
	for (const auto& r : registers) {
		s_derived_alive += r.status == 0 && r.genus == 1;
		s_derived_deaths += r.status == 1;
	}
	s_derived_valid = true;
}

void put_u32(std::vector<uint8_t>& out, uint32_t v) {
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}

// MFC's string: a length byte (0xFF then 16 bits for longer ones) and the characters
void put_string(std::vector<uint8_t>& out, const std::string& s) {
	if (s.size() < 255) {
		out.push_back(static_cast<uint8_t>(s.size()));
	} else {
		out.push_back(0xFF);
		out.push_back(static_cast<uint8_t>(s.size()));
		out.push_back(static_cast<uint8_t>(s.size() >> 8));
	}
	out.insert(out.end(), s.begin(), s.end());
}

uint32_t packed(const std::string& moniker) {
	return moniker.size() == 4 ? static_cast<uint32_t>(moniker_to_integer(moniker)) : 0;
}

struct Reader {
	const std::vector<uint8_t>& d;
	size_t at = 0;
	uint8_t byte() {
		if (at >= d.size()) {
			throw Exception("The register is cut short");
		}
		return d[at++];
	}
	uint32_t u32() {
		uint32_t v = 0;
		for (int i = 0; i < 4; ++i) {
			v |= static_cast<uint32_t>(byte()) << (8 * i);
		}
		return v;
	}
	std::string string() {
		size_t n = byte();
		if (n == 0xFF) {
			n = byte();
			n |= static_cast<size_t>(byte()) << 8;
		}
		std::string s;
		for (size_t i = 0; i < n; ++i) {
			s += static_cast<char>(byte());
		}
		return s;
	}
	std::string moniker() {
		const uint32_t v = u32();
		return v ? moniker_from_integer(static_cast<int32_t>(v)) : std::string();
	}
};

fs::path file_of(const std::string& moniker) {
	return folder() / ("cr_" + moniker);
}

void write(const Register& reg) {
	std::error_code ignored;
	fs::create_directories(folder(), ignored);
	const auto bytes = file_bytes(reg);
	write_persistent_file(file_of(reg.moniker), bytes.data(), bytes.size());
	s_derived_valid = false;
}

void log(const std::string& moniker, const std::string& event) {
	std::error_code ignored;
	fs::create_directories(folder(), ignored);
	std::ofstream(folder() / "GameLog", std::ios::app) << fmt::format("{}|{}|{}|\n", moniker, s_now(), event);
}

// C2-HIST-020: the old file is read to compare names and stages. C2-FIX-230: a missing one
// (deleted, or a world copied without its History folder) counts as empty, and the new file is
// written from the creature's own register, so its record isn't lost for good.
void update(Creature& c, Register& reg) {
	Register old;
	if (!read(reg.moniker, old)) {
		fmt::print("INFO [C2History] no register file for {}; writing it from the creature's own (C2-FIX-230)\n", reg.moniker);
		old = Register{};
		old.moniker = reg.moniker;
		old.name = reg.name;
		old.stage = reg.stage;
	}
	write(reg);
	if (to_ascii_lowercase(old.name) != to_ascii_lowercase(reg.name)) {
		log(reg.moniker, "N" + reg.name);
	}
	if (reg.status == 0 && old.stage != reg.stage) {
		log(reg.moniker, fmt::format("A{}", reg.stage));
	}
	if (old.status != reg.status) {
		log(reg.moniker, reg.status == 1 ? "D" : reg.status == 2 ? "E" : "I");
	}
	(void)c;
}

uint32_t* world_counter(Counter which) {
	auto* world = C2World::loaded_mutable();
	return world && which < ALIVE ? &world->score[static_cast<size_t>(which)] : nullptr;
}

} // namespace

std::vector<uint8_t> file_bytes(const Register& r) {
	std::vector<uint8_t> out;
	put_u32(out, packed(r.moniker));
	put_string(out, r.name);
	put_u32(out, packed(r.mother));
	put_string(out, r.mother_name);
	put_u32(out, packed(r.father));
	put_string(out, r.father_name);
	put_string(out, r.birth_stamp);
	put_string(out, r.birthplace);
	for (const auto* s : {&r.owner, &r.homepage, &r.notes, &r.email}) {
		put_string(out, *s);
	}
	put_u32(out, r.status);
	put_u32(out, r.sex);
	put_u32(out, 0);
	put_string(out, r.epitaph);
	put_u32(out, static_cast<uint32_t>(r.photo));
	put_u32(out, r.death_time);
	put_u32(out, r.birth_time);
	put_u32(out, 0);
	put_u32(out, r.death_registered);
	put_u32(out, r.genus);
	put_u32(out, r.stage);
	out.insert(out.end(), r.chemicals.begin(), r.chemicals.end());
	out.resize(out.size() + 36, 0);
	return out;
}

Register parse(const std::vector<uint8_t>& d) {
	Reader in{d};
	Register r;
	r.moniker = in.moniker();
	r.name = in.string();
	r.mother = in.moniker();
	r.mother_name = in.string();
	r.father = in.moniker();
	r.father_name = in.string();
	r.birth_stamp = in.string();
	r.birthplace = in.string();
	for (auto* s : {&r.owner, &r.homepage, &r.notes, &r.email}) {
		*s = in.string();
	}
	r.status = in.u32();
	r.sex = in.u32();
	in.u32();
	r.epitaph = in.string();
	r.photo = static_cast<int32_t>(in.u32());
	r.death_time = in.u32();
	r.birth_time = in.u32();
	in.u32();
	r.death_registered = in.u32();
	r.genus = in.u32();
	r.stage = in.u32();
	for (auto& b : r.chemicals) {
		b = in.byte();
	}
	return r;
}

std::string stamp(uint32_t time) {
	static const char* MONTHS[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
	const std::time_t t = time;
	std::tm local{};
#ifdef _WIN32
	localtime_s(&local, &t);
#else
	localtime_r(&t, &local);
#endif
	return fmt::format("{:02}:{:02} {} {:02} {}", local.tm_hour, local.tm_min, MONTHS[local.tm_mon], local.tm_mday, local.tm_year + 1900);
}

fs::path folder() {
	return s_folder.empty() ? current_world_folder() / "History" : s_folder;
}

bool read(const std::string& moniker, Register& reg) {
	std::ifstream in(file_of(moniker), std::ios::binary);
	if (!in) {
		return false;
	}
	try {
		reg = parse({std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()});
		return true;
	} catch (const std::exception&) {
		return false;
	}
}

std::vector<Register> all() {
	std::vector<Register> found;
	std::error_code err;
	for (const auto& entry : fs::directory_iterator(folder(), err)) {
		const auto name = entry.path().filename().string();
		Register reg;
		if (name.size() == 7 && to_ascii_lowercase(name.substr(0, 3)) == "cr_" && read(name.substr(3), reg)) {
			found.push_back(reg);
		}
	}
	return found;
}

void born(Creature& c) {
	auto& reg = C2Creatures::history(c);
	reg = Register{};
	reg.moniker = c.moniker;
	reg.mother = c.mother;
	reg.father = c.father;
	// the parents' names at this moment, if they have files here (C2-HIST-021)
	for (auto [moniker, name] : {std::pair{&reg.mother, &reg.mother_name}, std::pair{&reg.father, &reg.father_name}}) {
		Register parent;
		if (!moniker->empty() && read(*moniker, parent)) {
			// C2-FIX-234: an unnamed parent is stored with an empty name; the placeholder is
			// looked up when it's shown (display_name), in the language then in use
			*name = is_unnamed(parent.name) ? std::string() : parent.name;
		}
	}
	reg.birth_time = s_now();
	reg.birth_stamp = stamp(reg.birth_time);
	reg.sex = c.sex == 1 ? 1 : 2;
	reg.genus = c.genus >= 1 && c.genus <= 3 ? c.genus : 0;
	write(reg);
	log(reg.moniker, "B");
}

void stage(Creature& c) {
	auto& reg = C2Creatures::history(c);
	if (reg.status == 0 && !reg.moniker.empty()) {
		reg.stage = static_cast<uint32_t>(std::clamp<int32_t>(c.age, 0, 7));
		update(c, reg);
	}
}

void died(Creature& c) {
	auto& reg = C2Creatures::history(c);
	if (reg.moniker.empty() || reg.status != 0) {
		return;
	}
	reg.status = 1;
	reg.death_time = s_now();
	reg.chemicals = C2Creatures::chemicals(c);
	update(c, reg);
}

void name(Creature& c, const std::string& name) {
	auto& reg = C2Creatures::history(c);
	reg.name = name;
	C2Creatures::teach_name(c, name); // C2-HIST-029 point 2
	if (!reg.moniker.empty()) {
		update(c, reg);
	}
}

void set_details(Creature& c, const Register& details) {
	auto& reg = C2Creatures::history(c);
	reg.owner = details.owner;
	reg.homepage = details.homepage;
	reg.notes = details.notes;
	reg.email = details.email;
	if (!reg.moniker.empty()) {
		update(c, reg);
	}
}

void exported(Creature& c) {
	auto& reg = C2Creatures::history(c);
	reg.status = 2;
	update(c, reg);
	if (c.genus == 1) {
		count(EXPORTS);
		count(ALIVE, -1);
	}
}

void imported(Creature& c) {
	auto& reg = C2Creatures::history(c);
	reg.moniker = c.moniker;
	reg.status = 0;
	write(reg);
	log(reg.moniker, "I");
	if (c.genus == 1) {
		count(IMPORTS);
		count(ALIVE);
	}
}

void write_register(const Register& reg) {
	write(reg);
}

int32_t tally(Counter which) {
	if (which == ALIVE) {
		return s_alive;
	}
	const auto* n = world_counter(which);
	return n ? static_cast<int32_t>(*n) : 0;
}

int32_t counter(Counter which) {
	if (which == ALIVE || which == DEATHS) {
		derive();
		if (s_derived_files > 0) {
			return which == ALIVE ? s_derived_alive : s_derived_deaths; // C2-FIX-233
		}
	}
	if (which == ALIVE) {
		return s_alive;
	}
	const auto* n = world_counter(which);
	return n ? static_cast<int32_t>(*n) : 0;
}

void count(Counter which, int32_t by) {
	if (which == ALIVE) {
		s_alive = std::max(0, s_alive + by); // never below 0 (C2-HIST-040)
	} else if (auto* n = world_counter(which)) {
		*n = static_cast<uint32_t>(std::max<int64_t>(0, static_cast<int64_t>(*n) + by));
	}
}

void set_clock(uint32_t (*now)()) {
	s_now = now;
}

void set_folder(const fs::path& path) {
	s_folder = path;
	s_derived_valid = false;
}

bool is_unnamed(const std::string& stored) {
	return stored.empty() || stored == "<UnNamed>" || stored == "<Un Named>";
}

std::string display_name(const std::string& stored) {
	return is_unnamed(stored) ? "<UnNamed>" : stored;
}

namespace {
fs::path renamed_file() {
	return folder() / "renamed-from.txt";
}
} // namespace

void note_renamed(const std::string& new_moniker, const std::string& old_moniker) {
	std::error_code ignored;
	fs::create_directories(folder(), ignored);
	std::ofstream(renamed_file(), std::ios::app) << new_moniker << " " << old_moniker << "\n";
}

std::vector<std::string> renamed_from(const std::string& moniker) {
	std::vector<std::string> olds;
	std::ifstream in(renamed_file());
	std::string now, was;
	while (in >> now >> was) {
		if (now == moniker) {
			olds.push_back(was);
		}
	}
	return olds;
}

void removed(Creature& c) {
	auto& reg = C2Creatures::history(c);
	if (reg.moniker.empty() || reg.status != 0) {
		return;
	}
	reg.status = 1; // C2-FIX-229: gone for good is a death in the records
	reg.death_time = s_now();
	reg.chemicals = C2Creatures::chemicals(c);
	update(c, reg);
}

int32_t correct_killed(const std::set<std::string>& living) {
	int32_t corrected = 0;
	for (auto reg : all()) {
		if (reg.status == 0 && !living.count(reg.moniker)) {
			reg.status = 1;
			reg.death_time = reg.death_time ? reg.death_time : s_now();
			write(reg);
			log(reg.moniker, "D");
			corrected++;
		}
	}
	return corrected;
}

} // namespace C2History

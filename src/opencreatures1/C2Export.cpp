#include "C2Export.h"

#include "C2History.h"

#include "C2Creatures.h"
#include "C2Genetics.h"
#include "EngineContext.h"
#include "PathManager.h"
#include "SaveAndShare.h"
#include "common/Exception.h"
#include "common/io/FileReader.h"
#include "common/io/FileWriter.h"
#include "objects/Creature.h"
#include "objects/ObjectManager.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fmt/core.h>
#include <map>

namespace C2Export {

namespace {

// The file's register and the history store's are the same fields (C2-HIST-011, C2-HIST-012)
Register from_history(const C2History::Register& h) {
	Register r;
	r.moniker = h.moniker;
	r.name = h.name;
	r.mother = h.mother;
	r.mother_name = h.mother_name;
	r.father = h.father;
	r.father_name = h.father_name;
	r.birth_stamp = h.birth_stamp;
	r.place = h.birthplace;
	r.owner = h.owner;
	r.homepage = h.homepage;
	r.notes = h.notes;
	r.email = h.email;
	r.status = h.status;
	r.sex = h.sex;
	r.epitaph = h.epitaph;
	r.photo = h.photo;
	r.death_time = h.death_time;
	r.birth_time = h.birth_time;
	r.death_registered = h.death_registered;
	r.genus = h.genus;
	r.stage = h.stage;
	r.chemicals = h.chemicals;
	return r;
}

C2History::Register to_history(const Register& r) {
	C2History::Register h;
	h.moniker = r.moniker;
	h.name = r.name;
	h.mother = r.mother;
	h.mother_name = r.mother_name;
	h.father = r.father;
	h.father_name = r.father_name;
	h.birth_stamp = r.birth_stamp;
	h.birthplace = r.place;
	h.owner = r.owner;
	h.homepage = r.homepage;
	h.notes = r.notes;
	h.email = r.email;
	h.status = r.status;
	h.sex = r.sex;
	h.epitaph = r.epitaph;
	h.photo = r.photo;
	h.death_time = r.death_time;
	h.birth_time = r.birth_time;
	h.death_registered = r.death_registered;
	h.genus = r.genus;
	h.stage = r.stage;
	h.chemicals = r.chemicals;
	return h;
}

std::string birth_stamp(std::time_t now) {
	char text[32];
	std::tm local{};
#ifdef _WIN32
	localtime_s(&local, &now);
#else
	localtime_r(&now, &local);
#endif
	std::strftime(text, sizeof(text), "%H:%M %b %d %Y", &local);
	return text;
}

bool genome_file(const std::string& moniker, std::vector<uint8_t>& bytes) {
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_GENETICS, moniker + ".gen");
	if (path.empty()) {
		return false;
	}
	FileReader in(path);
	bytes = in.read_to_end();
	return bytes.size() >= 4 && std::memcmp(bytes.data(), "dna2", 4) == 0;
}

bool living_has(const std::string& moniker) {
	for (auto* obj : *g_engine_context.objects) {
		if (auto* other = obj->as_creature(); other && other->moniker == moniker) {
			return true;
		}
	}
	return false;
}

// A moniker no genome file bears (C2-EXP-023), nor a history record
std::string unused_moniker() {
	for (int i = 0; i < 1000; ++i) {
		auto candidate = C2Genetics::new_free_moniker();
		C2History::Register existing;
		if (!living_has(candidate) && !C2History::read(candidate, existing)) {
			return candidate;
		}
	}
	throw Exception("Couldn't find a moniker that isn't in use");
}

void write_genome_file(const Genome& g) {
	auto out = g_engine_context.paths->create_file(PATH_TYPE_GENETICS, g.moniker + ".gen");
	out.write(reinterpret_cast<const uint8_t*>("dna2"), 4);
	out.write(g.bytes.data(), g.bytes.size());
	out.close();
}

} // namespace

std::vector<uint8_t> export_bytes(Creature& c) {
	Image im;
	std::vector<uint8_t> file;
	if (!genome_file(c.moniker, file)) {
		throw Exception(fmt::format("The genome {}.gen is missing", c.moniker));
	}
	im.genomes.push_back({c.moniker, c.sex, c.age, std::vector<uint8_t>(file.begin() + 4, file.end())});
	const auto child = C2Creatures::baby(c);
	if (child != 0) {
		const std::string child_moniker = unpack_moniker(static_cast<uint32_t>(child));
		if (!genome_file(child_moniker, file)) {
			throw Exception(fmt::format("The unborn child's genome {}.gen is missing", child_moniker));
		}
		im.genomes.push_back({child_moniker, 1, 0, std::vector<uint8_t>(file.begin() + 4, file.end())}); // sex 1 and stage 0 (C2-EXP-016)
	}
	C2Creatures::snapshot(c, im);

	// her register from the history store, with what the creature itself holds now; exporting
	// marks it, logs `E` and counts it (C2-HIST-024, C2-EXP-004)
	auto& history = C2Creatures::history(c);
	if (history.moniker.empty()) {
		const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
		history.moniker = c.moniker;
		history.birth_time = static_cast<uint32_t>(now);
		history.birth_stamp = birth_stamp(now);
	}
	auto reg = from_history(history);
	reg.moniker = im.reg.moniker;
	reg.name = im.reg.name;
	reg.mother = im.reg.mother;
	reg.father = im.reg.father;
	reg.sex = im.reg.sex;
	reg.genus = im.reg.genus;
	reg.stage = im.reg.stage;
	reg.status = 2;
	im.reg = reg;
	auto bytes = write(im);
	C2History::exported(c);
	return bytes;
}

namespace {

bool plain_moniker(const std::string& m) {
	return m.size() == 4 && std::all_of(m.begin(), m.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; });
}

// C2-FIX-238, 282: everything the world will rely on, checked before anything is written. An
// invalid file is refused with the importer's message and nothing changes.
void validate(const Image& im) {
	if (im.genomes.empty() || !plain_moniker(im.reg.moniker) || im.genomes[0].moniker != im.reg.moniker) {
		throw Exception(UNABLE_TO_IMPORT);
	}
	for (const auto& g : im.genomes) {
		if (!plain_moniker(g.moniker) || g.bytes.size() < 8) {
			throw Exception(UNABLE_TO_IMPORT);
		}
		std::vector<uint8_t> file{'d', 'n', 'a', '2'};
		file.insert(file.end(), g.bytes.begin(), g.bytes.end());
		if (C2Genetics::parse(file).empty()) {
			throw Exception(UNABLE_TO_IMPORT);
		}
	}
	// a pregnant creature carries her child's genome, under the moniker she names
	if (im.pregnant_by != 0 && (im.genomes.size() < 2 || !plain_moniker(unpack_moniker(im.pregnant_by)) || im.genomes[1].moniker != unpack_moniker(im.pregnant_by))) {
		throw Exception(UNABLE_TO_IMPORT);
	}
	// the brain: every dendrite names a neuron that exists
	const auto& lobes = im.body_state.mind.lobes;
	for (const auto& lobe : lobes) {
		for (const auto& neuron : lobe.neurons) {
			for (size_t type = 0; type < 2; ++type) {
				for (const auto& d : neuron.dendrites[type]) {
					const size_t from = lobe.types[type].source_lobe;
					if (from >= lobes.size() || d.source >= lobes[from].neurons.size()) {
						throw Exception(UNABLE_TO_IMPORT);
					}
				}
			}
		}
	}
	if (im.reg.stage > 6 || (im.reg.sex != 1 && im.reg.sex != 2 && im.genomes[0].sex != 1 && im.genomes[0].sex != 2)) {
		throw Exception(UNABLE_TO_IMPORT);
	}
}

// Whether a moniker is spoken for: a living creature, a register in the History folder, or a
// genome file with other contents (C2-FIX-238: the original overwrote those)
bool taken(const std::string& moniker, const std::vector<uint8_t>* contents) {
	C2History::Register existing;
	// a register that says exported is the creature coming home, not a clash
	if (living_has(moniker) || (C2History::read(moniker, existing) && existing.status != 2)) {
		return true;
	}
	std::vector<uint8_t> file;
	if (!genome_file(moniker, file)) {
		return false;
	}
	if (!contents) {
		return true;
	}
	std::vector<uint8_t> theirs{'d', 'n', 'a', '2'};
	theirs.insert(theirs.end(), contents->begin(), contents->end());
	return file != theirs;
}

} // namespace

Creature* import_bytes(const std::vector<uint8_t>& bytes, float x, float y) {
	Image im = read(bytes);
	validate(im);
	// C2-FIX-237: an import is a Norn too, and stops at the limit like every route
	if (im.reg.genus == 1 && C2Creatures::norn_limit_reached()) {
		throw Exception(fmt::format("There are already {} Norns in the world, so this one can't be imported yet. The file is kept.", C2Creatures::norn_limit()));
	}
	// a clash with a living creature's moniker, a register or a different genome file of that
	// name gives the newcomer a new one, her child too (C2-EXP-023, C2-FIX-238)
	const std::string original = im.reg.moniker;
	if (taken(im.reg.moniker, &im.genomes[0].bytes)) {
		const auto renamed = unused_moniker();
		fmt::print("INFO [C2Import] {} is already in use, so the import is {}\n", im.reg.moniker, renamed);
		im.reg.moniker = renamed;
		im.genomes[0].moniker = renamed;
	}
	if (im.pregnant_by != 0 && im.genomes.size() > 1 && taken(unpack_moniker(im.pregnant_by), &im.genomes[1].bytes)) {
		const auto renamed = unused_moniker();
		im.pregnant_by = pack_moniker(renamed);
		im.genomes[1].moniker = renamed;
	}
	// what's written is undone if the creature can't be made (C2-FIX-282): a genome file that
	// wasn't there is removed again, and one that was is left as it was (none is overwritten)
	std::vector<std::string> written;
	const auto undo = [&] {
		for (const auto& m : written) {
			std::error_code ignored;
			std::filesystem::remove(g_engine_context.paths->find_path(PATH_TYPE_GENETICS, m + ".gen"), ignored);
		}
	};
	Creature* c = nullptr;
	try {
		for (const auto& g : im.genomes) {
			std::vector<uint8_t> existing;
			if (!genome_file(g.moniker, existing)) {
				write_genome_file(g);
				written.push_back(g.moniker);
			}
		}
		c = C2Creatures::revive(im, x, y);
	} catch (const std::exception& e) {
		undo();
		fmt::print("WARN [C2Import] the import failed and nothing was changed: {}\n", e.what());
		throw Exception(UNABLE_TO_IMPORT);
	}
	// the register comes with her: status 0, written here, `I` logged and counted (C2-HIST-025)
	if (c) {
		C2Creatures::history(*c) = to_history(im.reg);
		C2Creatures::history(*c).moniker = c->moniker;
		if (c->moniker != original) {
			C2History::note_renamed(c->moniker, original); // C2-FIX-232
		}
		C2History::imported(*c);
	}
	return c;
}

void run_test_hooks(uint32_t tick) {
	const auto due = [tick](const char* name) -> const char* {
		const char* text = std::getenv(name);
		return text && std::atoi(text) == static_cast<int>(tick) && std::strchr(text, ':') ? std::strchr(text, ':') + 1 : nullptr;
	};
	for (const char* name : {"OPENC2_C2_IMPORT", "OPENC2_C2_IMPORT2"}) {
		if (const char* file = due(name)) {
			try {
				::import_creature(file, IMPORT_X, IMPORT_Y, false);
			} catch (const std::exception& e) {
				fmt::print("WARN [C2Import] {}\n", e.what());
			}
		}
	}
	// the second is a copy: the creature stays
	for (const char* name : {"OPENC2_C2_EXPORT_AT", "OPENC2_C2_EXPORT_AT2"}) {
		if (const char* file = due(name)) {
			const bool remove = std::strcmp(name, "OPENC2_C2_EXPORT_AT") == 0;
			for (auto* obj : *g_engine_context.objects) {
				if (auto* c = obj->as_creature(); c && c->genus == 1 && !c->dead) {
					try {
						::export_creature(*c, remove, file);
					} catch (const std::exception& e) {
						fmt::print("WARN [C2Export] {}\n", e.what());
					}
					break;
				}
			}
		}
	}
}

} // namespace C2Export

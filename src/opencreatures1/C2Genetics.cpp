#include "C2Genetics.h"

#include "C2World.h"
#include "EngineContext.h"
#include "PathManager.h"
#include "common/Random.h"
#include "common/io/FileReader.h"
#include "common/io/FileWriter.h"
#include "fileformats/sfc/SFCFileV2.h"

#include <cctype>
#include <algorithm>
#include <cmath>
#include <fmt/core.h>

namespace C2Genetics {

namespace {

bool tag_at(const std::vector<uint8_t>& data, size_t pos, const char* tag) {
	return pos + 4 <= data.size() && std::equal(tag, tag + 4, data.begin() + static_cast<ptrdiff_t>(pos));
}

bool same_gene(const Gene& a, const Gene& b) {
	return a[TYPE] == b[TYPE] && a[SUBTYPE] == b[SUBTYPE] && a[ID] == b[ID];
}

Gene mutated(Gene gene, MutationSettings settings, uint32_t& mutations) {
	if (!(gene[FLAGS] & MUTABLE)) {
		return gene;
	}
	const int32_t share = mutation_share(gene[WEIGHTING], settings.chance);
	const auto consider = [&](size_t i) {
		if (rand_int32(0, 32767) < share) {
			gene[i] ^= mutation_mask(rand_int32(0, 1 << 24) / static_cast<double>((1 << 24) + 1), settings.degree);
			mutations++;
		}
	};
	consider(SWITCH_ON);
	consider(WEIGHTING);
	for (size_t i = DATA; i < gene.size(); ++i) {
		consider(i);
	}
	return gene;
}

std::string free_moniker() {
	for (;;) {
		std::string m;
		m += static_cast<char>('0' + rand_int32(0, 9));
		for (int i = 0; i < 3; ++i) {
			m += static_cast<char>('A' + rand_int32(0, 25));
		}
		if (g_engine_context.paths->find_path(PATH_TYPE_GENETICS, m + ".gen").empty()) {
			return m;
		}
	}
}

// the mother's and father's monikers, over the eight bytes after the first gene's first data
// byte (C2-BREED-023)
void write_parents(Genome& genome, const std::string& mother, const std::string& father) {
	// C2-FIX-175: the genus gene (type 2, subtype 1) by identity, not the first gene; a genome
	// without one long enough keeps its bytes (nothing is overwritten)
	for (auto& gene : genome) {
		if (gene[TYPE] != 2 || gene[SUBTYPE] != 1 || gene.size() < DATA + 9) {
			continue;
		}
		for (size_t i = 0; i < 4; ++i) {
			gene[DATA + 1 + i] = i < mother.size() ? static_cast<uint8_t>(mother[i]) : 0;
			gene[DATA + 5 + i] = i < father.size() ? static_cast<uint8_t>(father[i]) : 0;
		}
		return;
	}
}

} // namespace

Genome parse(const std::vector<uint8_t>& file) {
	Genome genes;
	size_t pos = tag_at(file, 0, "dna2") ? 4 : 0;
	while (tag_at(file, pos, "gene")) {
		size_t next = pos + 4;
		while (next < file.size() && !tag_at(file, next, "gene") && !tag_at(file, next, "gend")) {
			next++;
		}
		if (next - pos >= DATA) {
			genes.emplace_back(file.begin() + static_cast<ptrdiff_t>(pos), file.begin() + static_cast<ptrdiff_t>(next));
		}
		pos = next;
	}
	return genes;
}

std::vector<uint8_t> file_bytes(const Genome& genome) {
	std::vector<uint8_t> file{'d', 'n', 'a', '2'};
	for (const auto& g : genome) {
		file.insert(file.end(), g.begin(), g.end());
	}
	file.insert(file.end(), {'g', 'e', 'n', 'd'});
	return file;
}

bool expressed(const Gene& gene, int32_t sex) {
	const uint8_t flags = gene[FLAGS];
	if (flags & DORMANT) {
		return false;
	}
	const bool male = flags & MALE_ONLY, female = flags & FEMALE_ONLY;
	return male == female || (male && sex == 1) || (female && sex == 2);
}

int32_t mutation_share(int32_t weighting, int32_t chance) {
	const int32_t k = 1 + (256 - weighting) * 4800 / 256 * (256 - chance) / 256;
	return 32767 / k + 1;
}

uint8_t mutation_mask(double fraction, int32_t degree) {
	const double power = 1 + (255 - degree) * 127 / 255.0;
	const auto mask = static_cast<int32_t>(std::pow(fraction, power) * 255);
	return static_cast<uint8_t>(mask == 0 ? 1 : mask);
}

Genome cross(const Genome& mother, const Genome& father, MutationSettings from_mother, MutationSettings from_father, uint32_t& mutations) {
	const std::array<const Genome*, 2> parents{&mother, &father};
	const std::array<MutationSettings, 2> settings{from_mother, from_father};
	std::array<size_t, 2> pos{0, 0};
	size_t current = static_cast<size_t>(rand_int32(0, 1));
	// C2-FIX-173: each gene is mutated with the settings of the parent that supplied it
	// (the original used the first parent's pair for the whole child, C2-BREED-008)
	Genome child;
	const Gene* last = nullptr;
	for (;;) {
		const Genome& from = *parents[current];
		const int32_t run = rand_int32(10, 100);
		for (int32_t n = 0; n < run && pos[current] < from.size(); ++n) {
			last = &from[pos[current]];
			child.push_back(mutated(from[pos[current]++], settings[current], mutations));
		}
		if (pos[current] >= from.size()) {
			return child;
		}
		const Gene& next = from[pos[current]];
		const Genome& partner = *parents[1 - current];
		const auto match = std::find_if(partner.begin(), partner.end(), [&](const Gene& g) { return same_gene(g, next); });
		if (match == partner.end() || (last && same_gene(next, *last))) {
			continue;
		}
		size_t entry = static_cast<size_t>(match - partner.begin());
		if (rand_int32(0, 32767) < 405) {
			if (rand_int32(0, 1) == 0) {
				if (next[FLAGS] & DUPLICABLE) {
					Gene copy = next;
					copy[GENERATION]++;
					child.push_back(mutated(std::move(copy), settings[current], mutations));
				}
			} else if (partner[entry][FLAGS] & DELETABLE) {
				entry++;
				if (entry >= partner.size()) {
					return child;
				}
			}
		}
		current = 1 - current;
		pos[current] = entry;
	}
}

std::string new_free_moniker() {
	return free_moniker();
}

Genome load(const std::string& moniker) {
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_GENETICS, moniker + ".gen");
	if (path.empty()) {
		return {};
	}
	FileReader in(path);
	return parse(in.read_to_end());
}

std::vector<uint8_t> read_file(const std::string& moniker) {
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_GENETICS, moniker + ".gen");
	if (path.empty()) {
		return {};
	}
	FileReader in(path);
	return in.read_to_end();
}

bool restore_file(const std::string& moniker, const std::vector<uint8_t>& bytes) {
	if (moniker.size() != 4 || bytes.size() < 4 || !g_engine_context.paths->find_path(PATH_TYPE_GENETICS, moniker + ".gen").empty()) {
		return false;
	}
	for (const char ch : moniker) {
		if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) {
			return false; // never a name that leaves the folder
		}
	}
	auto out = g_engine_context.paths->create_file(PATH_TYPE_GENETICS, moniker + ".gen");
	out.write(bytes.data(), bytes.size());
	out.close();
	return true;
}

std::string make_genome(const std::string& mother, const std::string& father, MutationSettings from_mother, MutationSettings from_father) {
	const Genome a = load(mother);
	if (a.empty()) {
		return {};
	}
	Genome child;
	if (father.empty()) {
		child = a; // a copy, as it is
	} else {
		const Genome b = load(father);
		if (b.empty()) {
			return {};
		}
		uint32_t mutations = 0;
		child = cross(a, b, from_mother, from_father, mutations);
		if (auto* world = C2World::loaded_mutable()) {
			world->mutations += mutations; // only a statistic (C2-BREED-025)
		}
	}
	write_parents(child, mother, father);
	const auto moniker = free_moniker();
	const auto bytes = file_bytes(child);
	auto out = g_engine_context.paths->create_file(PATH_TYPE_GENETICS, moniker + ".gen");
	out.write(bytes.data(), bytes.size());
	out.close();
	return moniker;
}

} // namespace C2Genetics

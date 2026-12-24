#pragma once

#include <array>
#include <stdint.h>
#include <string>
#include <vector>

// Creatures 2 genomes (Clean Specs/Creatures 2/07-GENOME-FORMAT.md and
// 08-CONCEPTION-AND-EXPRESSION.md): the file, crossing, mutation and monikers.
namespace C2Genetics {

// A gene's bytes: "gene", then type, subtype, id, generation, switch-on stage, flags, weighting
// and its data
using Gene = std::vector<uint8_t>;
using Genome = std::vector<Gene>;

constexpr size_t TYPE = 4, SUBTYPE = 5, ID = 6, GENERATION = 7, SWITCH_ON = 8, FLAGS = 9, WEIGHTING = 10, DATA = 11;
enum GeneFlags { MUTABLE = 1, DUPLICABLE = 2, DELETABLE = 4, MALE_ONLY = 8, FEMALE_ONLY = 16, DORMANT = 32 };

// A gene ends at the next "gene" or "gend" and the genome at the first "gend" (C2-BREED-001).
Genome parse(const std::vector<uint8_t>& file);
std::vector<uint8_t> file_bytes(const Genome&);

// Whether a creature of this sex (1 male, 2 female) reads the gene at all (C2-EXPR-005)
bool expressed(const Gene&, int32_t sex);

struct MutationSettings {
	int32_t chance = 0, degree = 0;
};

// The chance of one eligible byte mutating, out of 32,768 (C2-BREED-014)
int32_t mutation_share(int32_t weighting, int32_t chance);
// The mask for a mutation, from a random fraction: 1 to 254 (C2-BREED-015)
uint8_t mutation_mask(double fraction, int32_t degree);

// Crosses two genomes (C2-BREED-009), counting the mutated bytes.
Genome cross(const Genome& mother, const Genome& father, MutationSettings from_mother, MutationSettings from_father, uint32_t& mutations);

// A new genome file in the Genetics folder and its moniker, or empty if a parent's file is
// missing. No father makes an exact copy (C2-BREED-021). `new: gene` passes settings of 0.
std::string make_genome(const std::string& mother, const std::string& father, MutationSettings from_mother = {}, MutationSettings from_father = {});

// A moniker no genome file in the Genetics folder bears (C2-BREED-022)
std::string new_free_moniker();

// The genome file's own bytes, "dna2" included, empty if there's no file
std::vector<uint8_t> read_file(const std::string& moniker);
// C2-FIX-174, 286: puts a genome file back from the world's own copy, only if the Genetics folder
// has none (never over a file that is there); returns whether it wrote one
bool restore_file(const std::string& moniker, const std::vector<uint8_t>& bytes);
// The genome of a moniker, empty if there's no file
Genome load(const std::string& moniker);

} // namespace C2Genetics

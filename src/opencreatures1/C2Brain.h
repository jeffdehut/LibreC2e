#pragma once

#include "C2Save.h"

#include "C2Genetics.h"

#include <array>
#include <stdint.h>
#include <vector>

// A Creatures 2 brain (Clean Specs/Creatures 2/14-BRAIN.md): lobes of neurons, dendrites between
// them, and small rule programs that do everything that changes. No engine state.
namespace C2Brain {

// Up to 12 bytes: operand loads and operations (C2-BRAIN-033), and the last random value it drew
struct Rule {
	std::array<uint8_t, 12> bytes{};
	uint8_t scratch = 0;
};

// What a rule can read, by operand number (C2-BRAIN-033A)
using Operands = std::array<uint8_t, 30>;
uint8_t run_rule(Rule&, Operands&);

// The two decays, on the brain's step number (C2-BRAIN-034)
uint8_t plain_decay(uint8_t value, uint8_t code, uint32_t step);
uint8_t relax(uint8_t value, uint8_t target, uint8_t code, uint32_t step);

struct Dendrite {
	uint32_t source = 0;
	uint8_t source_x = 0, source_y = 0;
	uint8_t susceptibility = 0, stw = 0, ltw = 0, strength = 0;
};

struct Neuron {
	uint8_t x = 0, y = 0, state = 0, output = 0, flag = 0, tag = 0, back = 0, forward = 0;
	std::array<std::vector<Dendrite>, 2> dendrites;
};

struct DendriteType {
	uint8_t source_lobe = 0, minimum = 0, maximum = 0, shape = 0, reach = 0;
	uint8_t min_weight = 0, max_weight = 0, min_strength = 0, max_strength = 0, migration = 0;
	Rule gain, loss, susceptibility, boost, back, forward;
};

// Lobe control bytes, which receptors write by locus (C2-BRAIN-060)
enum Control {
	THRESHOLD = 0, LEAK = 1, REST = 2,
	SUSCEPTIBILITY_CODE = 3, STW_CODE = 4, LTW_PERIOD = 5, GAIN_PERIOD = 6, LOSS_PERIOD = 7, // type 1 is 5 on
	GENERAL = 13, // 13 to 18: operands 5 to 8, 25 and 26
};

// Not in the original (C2-FIX-227a, the proposed OHSS fix): each Decision neuron forgets by its
// own count of free slots, not the lobe's smallest. Off: in cared-for runs fewer Norns reached old
// age with it (C2-IMP-014).
inline bool per_neuron_forgetting = false;
constexpr int32_t MOST_FREE_SLOTS_FORGOTTEN_AT = 17; // C2-LEARN-011
// Not in the original (C2-FIX-226): an instinct naming fewer cells than a Concept neuron has
// dendrites uses that neuron, the others left dead
inline bool two_cell_instincts = false;
// Not in the original (C2-FIX-196, OPT-off): while the creature is unconscious its lobes still
// step but its dendrites neither learn, forget nor migrate (C2-BUG-096, C2-BRAIN-043)
inline bool freeze_learning_unconscious = false;

struct Lobe {
	uint8_t x = 0, y = 0, width = 1, height = 1, perception = 0, gain = 0;
	bool winner_takes_all = false;
	std::array<uint8_t, 19> control{};
	Rule rule;
	std::array<DendriteType, 2> types;
	std::vector<Neuron> neurons;
	bool actions = false; // the Decision lobe
	uint8_t activity = 0;
	std::array<uint8_t, 2> loosening{};
	std::vector<uint32_t> firing;
	std::array<int32_t, 2> last_rewired{-1, -1};

	bool has_dendrites() const;
	uint8_t code(size_t type, Control c) const { return control[c + type * 5]; }
};

struct Brain {
	std::vector<Lobe> lobes;
	std::vector<size_t> order;
	uint32_t steps = 0;
	// false for a step that mustn't change any dendrite (C2-FIX-196); not saved
	bool learning = true;

	// Lobes from the genes, generation 0 first, sized and wired (C2-BRAIN-002 to 021)
	void build(const C2Genetics::Genome&, int32_t sex);
	void build_order();
	// Runs every lobe in order
	void step();
	void step_lobe(Lobe&);

	// The bytes chemistry reaches (C2-BRAIN-060, C2-BRAIN-061); nullptr or 0 if there's no such
	uint8_t* receptor_byte(uint8_t tissue, size_t locus);
	uint8_t emitter_value(uint8_t tissue, size_t locus) const;
	void clear_emitter_source(uint8_t tissue, size_t locus);

	void migrate(Lobe&);

	// What changes as it lives, into a brain built from the same genome
	void save(C2Save::Writer&) const;
	void restore(C2Save::Reader&);

	// Wires an instinct in at once: a Concept neuron with as many dendrites as there are pairs
	// of lobe and cell joined to them, and the action's Decision neuron to it (C2-LEARN-014).
	void install_instinct(const std::array<uint8_t, 6>& pairs, uint8_t action, bool punishing, uint8_t level);
	// Which Perception neuron a lobe's cell lands on, or -1 (C2-BRAIN-009)
	int32_t perception_cell(size_t lobe, size_t cell) const;
};

// The lobes, by number
enum LobeNumber { PERCEPTION = 0, DRIVE = 1, SOURCE = 2, VERB = 3, NOUN = 4, GENERAL_SENSE = 5, DECISION = 6, ATTENTION = 7, CONCEPT = 8 };

} // namespace C2Brain

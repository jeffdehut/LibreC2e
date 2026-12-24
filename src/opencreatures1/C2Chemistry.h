#pragma once

#include "C2Brain.h"
#include "C2Genetics.h"

#include <array>
#include <stdint.h>
#include <vector>

// A Creatures 2 creature's chemistry and organs (Clean Specs/Creatures 2/10-BIOCHEMISTRY.md and
// 11-ORGANS.md). It holds no engine state, so the fixtures can drive it directly.
namespace C2Chemistry {

enum Chemical {
	PAIN = 1, INJURY_INCREASE = 31, INJURY_DECREASE = 48, LIFE = 76, GLYCOGEN = 72, ATP = 99, ADP = 100,
};

// Receptors write these, emitters read them (C2-CHEM-070)
enum TargetKind { KIND_BRAIN = 0, KIND_CREATURE = 1, KIND_ORGAN = 2 };

struct Receptor {
	uint8_t kind, tissue, locus, chemical, threshold, nominal, gain, flags;
};
struct Emitter {
	uint8_t kind, tissue, locus, chemical, threshold, rate, gain, flags;
};
struct Reaction {
	uint8_t quantity_a, a, quantity_b, b, quantity_c, c, quantity_d, d, rate;
};

// The decay of one concentration by a half-life code or reaction rate, on a pass or work count
// (C2-CHEM-021). Whether the class acts then, and what's left if it does.
bool decay_acts(uint8_t code, uint32_t count);
uint8_t decayed(uint8_t value, uint8_t code);

// Not in the original; each is a named switch of C2Fixes, set from the world's rules
// C2-FIX-183 and 185: a reaction's product stops at 255 instead of wrapping first (C2-CHEM-063)
inline bool cap_products = false;
// C2-FIX-241: a dead Uterus or Gonad clears the pregnancy and the ready and conception bytes
inline bool clear_dead_reproduction = false;
// C2-FIX-188: a Heart that can't pay for its work still works (it is how a creature recovers)
inline bool heart_works_unpaid = false;
constexpr uint32_t DEAD_REPRODUCTION_DELAY = 256; // chemistry passes

struct Organ {
	// the clock (C2-CHEM-030)
	uint8_t clock_rate = 0, clock_count = 0;
	uint32_t work_count = 0;
	// life force (C2-ORGAN-004), single precision as the original holds it
	float full_life = 1000000.f, current_life = 1000000.f, lasting_life = 1000000.f;
	uint8_t life_byte = 255;
	uint8_t damage_rate = 0, repair_rate = 0, injury = 0;
	float unpaid_damage = 0;
	bool paid = true;
	int32_t cost = 2;
	std::vector<Receptor> receptors;
	std::vector<Emitter> emitters;
	std::vector<Reaction> reactions;
	bool is_heart = false;

	bool alive() const { return lasting_life > 0.5f; }
	void add_receptor(const Receptor&);
	void add_emitter(const Emitter&);
	void add_reaction(const Reaction&);
	void update_cost();
};

// A creature's one bacterium (C2-HEALTH-015): state 0 none, 1 infecting, 2 established
struct Bacterium {
	uint8_t state = 0, antigen = 248, clearing = 180, first_sight = 80;
	std::array<uint8_t, 4> toxins{234, 235, 236, 237};
};
// A fresh one: random antigen 248 to 255 and toxins 234 to 239
Bacterium fresh_bacterium();
// The copy passed on: changed by the draw r (0 to 100), and infecting (C2-HEALTH-019)
Bacterium mutated(Bacterium, int32_t r);

// Whether a creature holds a gamete after a sense refresh (C2-REPRO-007)
inline bool holds_gamete(bool held, uint8_t ready) {
	return ready < 80 ? false : ready > 160 ? true : held;
}

struct Body {
	std::array<uint8_t, 256> chemicals{};
	std::array<uint8_t, 256> half_lives{};
	std::vector<Organ> organs; // the Body organ first
	Organ brain;
	uint32_t passes = 0;
	uint8_t heart_rate = 25;
	bool conscious = true;

	// creature loci that receptors write (C2-ORGAN-026)
	std::array<uint8_t, 7> stage_triggers{};
	std::array<uint8_t, 8> general{};
	std::array<uint8_t, 4> mating{0, 0, 127, 127}; // ready, conception, mutation chance, degree
	uint8_t die = 0;
	std::array<uint8_t, 24> reflexes{}; // 0 to 7 the reflexes, 8 + n gait n
	std::array<uint8_t, 17> drives{};
	// and that emitters read, kept up to date by the creature
	// C2-FIX-241: how long a reproductive organ has been dead, and the request to the creature
	uint32_t dead_reproduction_passes = 0;
	bool abort_pregnancy = false;
	uint8_t movement = 0, has_gamete = 0, pregnant = 0, dead_value = 0;
	std::array<uint8_t, 14> senses{}; // 0 constant 255, 1 asleep, 2 cold ... 13 wind from the left
	C2Brain::Brain mind;

	// Which organ the genes after each organ gene belong to, by the gene's place among them, so
	// a later stage's chemistry finds its owner (C2-GEN-021). -1 for an organ not made.
	std::vector<int32_t> organ_of_gene;

	// A receptor's or emitter's byte, or nullptr for one that doesn't exist (C2-CHEM-070)
	uint8_t* receptor_locus(Organ&, const Receptor&);
	uint8_t emitter_value(Organ&, const Emitter&);
	void clear_emitter_source(Organ&, const Emitter&);

	// Reads the genes for this stage (C2-EXPR-004), the organs being made at stage 0.
	void express(const C2Genetics::Genome&, int32_t sex, int32_t stage);

	// A chemistry pass: the organs, then decay, then the heart rate (C2-CHEM-004)
	void pass();
	// The brain object's step, every second pass, before the chemistry (C2-ORGAN-016). Returns
	// whether the creature is conscious.
	bool brain_step();

	void add_chemical(int32_t chemical, int32_t amount);

	Bacterium bacterium;
	// Every 128 ticks (C2-HEALTH-016)
	void bacterium_step();
	// `injr organ amount` (C2-HEALTH-002): organ 0 is the brain, then the organs in order; any
	// other number a random one
	void injure(int32_t organ, int32_t amount);

	// All of it, into a body whose brain was built from the same genome
	void save(C2Save::Writer&) const;
	void restore(C2Save::Reader&);

	// Any one work of an organ; public for the fixtures
	void work(Organ&);
	void run_chemistry(Organ&, uint32_t counter);
	void damage(Organ&, float amount);
};

} // namespace C2Chemistry

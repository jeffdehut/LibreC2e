#include "C2Chemistry.h"

#include "common/Random.h"

#include <algorithm>
#include <cmath>

using namespace C2Genetics;

namespace C2Chemistry {

namespace {

// what's kept of a concentration each time its class acts (C2-CHEM-021)
constexpr std::array<uint32_t, 8> KEPT = {0, 12965, 29149, 43707, 53520, 59224, 62300, 63897};

// a byte outside a field's range is folded into it (C2-GEN-016)
uint8_t fold(uint8_t byte, int32_t lowest, int32_t highest) {
	if (byte >= lowest && byte <= highest) {
		return byte;
	}
	return static_cast<uint8_t>(byte % (highest - lowest + 1) + lowest);
}

uint8_t add_clamped(uint8_t value, int32_t amount) {
	return static_cast<uint8_t>(std::clamp(value + amount, 0, 255));
}

bool same_target(const Receptor& a, const Receptor& b) {
	return a.kind == b.kind && a.tissue == b.tissue && a.locus == b.locus;
}

} // namespace

bool decay_acts(uint8_t code, uint32_t count) {
	const int32_t cls = code / 8;
	if (cls <= 7) {
		return true;
	}
	const uint32_t bits = cls == 31 ? 24 : static_cast<uint32_t>(cls - 7);
	const uint32_t mask = (1u << bits) - 1;
	return (count & mask) == mask;
}

uint8_t decayed(uint8_t value, uint8_t code) {
	const int32_t cls = code / 8;
	const uint32_t kept = cls == 31 ? 65535 : KEPT[static_cast<size_t>(std::min(cls, 7))];
	return static_cast<uint8_t>(value * kept / 65536);
}

void Organ::add_receptor(const Receptor& r) {
	if (receptors.size() < 128) {
		receptors.push_back(r);
	}
}

void Organ::add_emitter(const Emitter& e) {
	// the same target and chemical is the same emitter, its later settings replacing the
	// earlier ones in its place (C2-GEN-022)
	for (auto& existing : emitters) {
		if (existing.kind == e.kind && existing.tissue == e.tissue && existing.locus == e.locus && existing.chemical == e.chemical) {
			existing = e;
			return;
		}
	}
	if (emitters.size() < 128) {
		emitters.push_back(e);
	}
}

void Organ::add_reaction(const Reaction& r) {
	if (reactions.size() < 127) {
		reactions.push_back(r);
	}
}

void Organ::update_cost() {
	cost = static_cast<int32_t>(receptors.size() + emitters.size() + reactions.size()) / 10 + 2;
}

uint8_t* Body::receptor_locus(Organ& organ, const Receptor& r) {
	const size_t locus = r.locus;
	switch (r.kind) {
		case KIND_BRAIN:
			return mind.receptor_byte(r.tissue, locus);
		case KIND_CREATURE:
			switch (r.tissue) {
				case 0: return locus < stage_triggers.size() ? &stage_triggers[locus] : nullptr;
				case 1: return locus < general.size() ? &general[locus] : nullptr;
				case 2: return locus < mating.size() ? &mating[locus] : nullptr;
				case 3: return locus == 0 ? &die : nullptr;
				case 4: return locus < reflexes.size() ? &reflexes[locus] : nullptr;
				case 5: return locus < drives.size() ? &drives[locus] : nullptr;
				default: return nullptr;
			}
		default:
			return locus == 0 ? &organ.clock_rate : locus == 1 ? &organ.repair_rate : locus == 2 ? &organ.injury : nullptr;
	}
}

uint8_t Body::emitter_value(Organ& organ, const Emitter& e) {
	const size_t locus = e.locus;
	switch (e.kind) {
		case KIND_BRAIN:
			return mind.emitter_value(e.tissue, locus);
		case KIND_CREATURE:
			switch (e.tissue) {
				case 0: return locus == 0 ? movement : 0;
				case 1: return locus < general.size() ? general[locus] : 0;
				case 2: return locus == 0 ? has_gamete : locus == 1 ? pregnant : 0;
				case 3: return locus == 0 ? dead_value : 0;
				case 4: return locus < senses.size() ? senses[locus] : 0;
				case 5: return locus < drives.size() ? drives[locus] : 0;
				default: return 0;
			}
		default:
			return locus == 0 ? organ.clock_rate : locus == 1 ? organ.repair_rate : locus == 2 ? organ.life_byte : 0;
	}
}

void Body::clear_emitter_source(Organ& organ, const Emitter& e) {
	Receptor target{e.kind, e.tissue, e.locus, 0, 0, 0, 0, 0};
	if (e.kind == KIND_BRAIN) {
		mind.clear_emitter_source(e.tissue, e.locus);
		return;
	}
	if (e.kind == KIND_CREATURE && e.tissue == 0) {
		movement = 0;
	} else if (e.kind == KIND_CREATURE && e.tissue == 4 && e.locus < senses.size()) {
		senses[e.locus] = 0;
	} else if (auto* byte = receptor_locus(organ, target)) {
		*byte = 0;
	}
}

void Body::add_chemical(int32_t chemical, int32_t amount) {
	if (chemical >= 0 && chemical < 256) {
		auto& c = chemicals[static_cast<size_t>(chemical)];
		c = add_clamped(c, amount);
	}
}

void Body::run_chemistry(Organ& organ, uint32_t counter) {
	const uint32_t low = counter & 0xFF;
	// emitters (C2-CHEM-041)
	for (const auto& e : organ.emitters) {
		int32_t v = emitter_value(organ, e);
		if (e.flags & 4) {
			v = 255 - v;
		}
		const int32_t rate = e.rate ? e.rate : 1;
		if (v == 0 || low % static_cast<uint32_t>(rate) != 0 || v <= e.threshold) {
			continue;
		}
		if (e.chemical != 0) {
			add_chemical(e.chemical, e.flags & 2 ? e.gain : e.gain * (v - e.threshold) / 256);
		}
		if (e.flags & 1) {
			clear_emitter_source(organ, e);
		}
	}
	// receptors, one write per target, in the order each target first appears (C2-CHEM-051)
	for (size_t i = 0; i < organ.receptors.size(); ++i) {
		const auto& first = organ.receptors[i];
		if (std::any_of(organ.receptors.begin(), organ.receptors.begin() + static_cast<ptrdiff_t>(i), [&](const Receptor& r) { return same_target(r, first); })) {
			continue;
		}
		int32_t nominals = 0, counted = 0, positive = 0, positives = 0, negative = 0, negatives = 0;
		for (size_t j = i; j < organ.receptors.size(); ++j) {
			const auto& r = organ.receptors[j];
			if (!same_target(r, first) || r.chemical == 0) {
				continue;
			}
			counted++;
			nominals += r.nominal;
			const int32_t level = chemicals[r.chemical];
			const int32_t effect = level <= r.threshold ? 0 : r.flags & 2 ? r.gain : r.gain * (level - r.threshold) / 256;
			if (r.flags & 1) {
				negative += effect;
				negatives++;
			} else {
				positive += effect;
				positives++;
			}
		}
		int32_t value = counted ? nominals / counted : 0;
		if (positives) {
			value = std::min(255, value + positive / positives);
		}
		if (negatives) {
			value = std::max(0, value - negative / negatives);
		}
		if (auto* byte = receptor_locus(organ, first)) {
			*byte = static_cast<uint8_t>(value);
		}
	}
	// reactions (C2-CHEM-061); C2-FIX-186: the schedule sees the whole work count, not its low
	// byte, which no rate of 128 or more could ever match
	for (const auto& r : organ.reactions) {
		const int32_t qa = fold(r.quantity_a, 1, 16), qb = fold(r.quantity_b, 1, 16), qc = fold(r.quantity_c, 1, 16), qd = fold(r.quantity_d, 1, 16);
		const int32_t extent_a = r.a ? chemicals[r.a] / qa : 255, extent_b = r.b ? chemicals[r.b] / qb : 255;
		const int32_t extent = std::min(extent_a, extent_b);
		if (extent == 0 || !decay_acts(r.rate, counter)) {
			continue;
		}
		const int32_t d = extent - decayed(static_cast<uint8_t>(extent), r.rate);
		const auto apply = [&](uint8_t chemical, int32_t quantity, int32_t sign) {
			if (chemical) {
				// wraps (C2-CHEM-063) unless C2-FIX-183 and 185 stop it at 255
				chemicals[chemical] = add_clamped(chemicals[chemical], sign * (cap_products ? std::min(255, quantity * d) : ((quantity * d) & 0xFF)));
			}
		};
		apply(r.a, qa, -1);
		apply(r.b, qb, -1);
		apply(r.c, qc, 1);
		apply(r.d, qd, 1);
	}
}

Bacterium fresh_bacterium() {
	Bacterium b;
	b.antigen = static_cast<uint8_t>(rand_int32(248, 255));
	for (auto& toxin : b.toxins) {
		toxin = static_cast<uint8_t>(rand_int32(234, 239));
	}
	return b;
}

Bacterium mutated(Bacterium b, int32_t r) {
	// C2-FIX-277: the step is clamped before it is stored, so a level near 0 or 255 can't wrap
	const auto nudge = [](uint8_t level) { return static_cast<uint8_t>(std::clamp(level + rand_int32(-10, 10), 0, 255)); };
	if (r >= 51 && r <= 60) {
		b.antigen = static_cast<uint8_t>(rand_int32(248, 255));
	} else if (r >= 61 && r <= 70) {
		b.clearing = std::max<uint8_t>(130, nudge(b.clearing));
	} else if (r >= 71 && r <= 80) {
		b.first_sight = std::min<uint8_t>(130, nudge(b.first_sight));
	} else if (r >= 81) {
		// C2-FIX-277: a mutated slot stays among the toxins 234 to 239; the zero stays none
		const int32_t draw = rand_int32(0, 6);
		b.toxins[static_cast<size_t>(rand_int32(0, 3))] = static_cast<uint8_t>(draw == 0 ? 0 : 233 + draw);
	}
	b.state = 1;
	return b;
}

void Body::bacterium_step() {
	auto& b = bacterium;
	if (b.state == 0) {
		return;
	}
	const uint8_t antibody = chemicals[static_cast<uint8_t>(b.antigen - 8)];
	if (b.state == 1 && antibody < b.first_sight) {
		b.state = 2;
	}
	if (antibody > b.clearing) {
		b.state = 0;
		return;
	}
	chemicals[b.antigen] = static_cast<uint8_t>(std::min(255, chemicals[b.antigen] + 80));
	for (const uint8_t toxin : b.toxins) {
		if (toxin) {
			chemicals[toxin] = static_cast<uint8_t>(std::min(255, chemicals[toxin] + 30));
		}
	}
}

void Body::injure(int32_t which, int32_t amount) {
	const int32_t count = static_cast<int32_t>(organs.size()) + 1;
	if (which < 0 || which >= count) {
		which = rand_int32(0, count - 1);
	}
	Organ& organ = which == 0 ? brain : organs[static_cast<size_t>(which - 1)];
	damage(organ, std::floor(static_cast<float>(amount & 0xFF) / 255.f * 0.1f * organ.full_life));
}

void Body::damage(Organ& organ, float amount) {
	organ.current_life = std::max(0.f, organ.current_life - amount);
	organ.life_byte = static_cast<uint8_t>(organ.current_life * 255 / organ.full_life);
	add_chemical(INJURY_INCREASE, static_cast<int32_t>(amount * 255 / organ.full_life));
}

void Body::work(Organ& organ) {
	// the energy cost (C2-ORGAN-009)
	// C2-FIX-188 (off by default): the Heart works without paying when ATP is too low
	const bool rescued = heart_works_unpaid && organ.is_heart && organ.cost > chemicals[ATP];
	organ.paid = rescued || organ.cost <= chemicals[ATP];
	if (organ.paid) {
		if (!rescued) {
			chemicals[ATP] = static_cast<uint8_t>(chemicals[ATP] - organ.cost);
			chemicals[ADP] = add_clamped(chemicals[ADP], organ.cost);
		}
		run_chemistry(organ, organ.work_count);
	} else {
		// loses its life, and shows it, as any damage does (C2-ORGAN-010)
		damage(organ, organ.unpaid_damage);
	}
	// life force (C2-ORGAN-012)
	const float gap = organ.lasting_life - organ.current_life;
	organ.lasting_life -= gap * static_cast<float>(organ.damage_rate) / 255.f;
	if (organ.paid) {
		const float healed = gap * static_cast<float>(organ.repair_rate) / 255.f;
		organ.current_life += healed;
		add_chemical(INJURY_DECREASE, static_cast<int32_t>(healed * 255 / organ.full_life));
	}
	organ.life_byte = static_cast<uint8_t>(organ.current_life * 255 / organ.full_life);
	if (organ.injury) {
		damage(organ, std::floor(static_cast<float>(organ.injury) * organ.full_life / 255.f * 0.1f));
		organ.injury = 0;
	}
	organ.work_count++;
	if (organ.paid) {
		organ.current_life *= 1 - 0.00001f;
		organ.lasting_life *= 1 - 0.00001f;
		organ.life_byte = static_cast<uint8_t>(organ.current_life * 255 / organ.full_life);
	}
}

void Body::pass() {
	if (brain.alive()) {
		for (auto& organ : organs) {
			if (!organ.alive()) {
				continue;
			}
			const int32_t sum = organ.clock_rate + organ.clock_count;
			organ.clock_count = static_cast<uint8_t>(sum % 255);
			if (sum >= 255) {
				work(organ);
			}
		}
	}
	if (clear_dead_reproduction) {
		// C2-FIX-241: a dead organ holding the ready or conception byte leaves them stuck
		bool dead = false, uterus = false;
		for (const auto& organ : organs) {
			if (organ.alive()) {
				continue;
			}
			for (const auto& r : organ.receptors) {
				if (r.kind == KIND_CREATURE && r.tissue == 2 && r.locus <= 1) {
					dead = true;
					uterus = uterus || r.locus == 1;
				}
			}
		}
		dead_reproduction_passes = dead ? dead_reproduction_passes + 1 : 0;
		if (dead_reproduction_passes >= DEAD_REPRODUCTION_DELAY) {
			mating[0] = mating[1] = 0;
			abort_pregnancy = uterus;
		}
	}
	for (size_t i = 0; i < chemicals.size(); ++i) {
		if (chemicals[i] && decay_acts(half_lives[i], passes)) {
			chemicals[i] = decayed(chemicals[i], half_lives[i]);
		}
	}
	int32_t rates = 0, hearts = 0;
	for (const auto& organ : organs) {
		if (organ.is_heart) {
			rates += organ.clock_rate;
			hearts++;
		}
	}
	heart_rate = static_cast<uint8_t>(hearts ? rates / hearts : 25);
	passes++;
}

bool Body::brain_step() {
	if (brain.alive()) {
		const int32_t sum = brain.clock_rate + brain.clock_count;
		brain.clock_count = static_cast<uint8_t>(sum % 255);
		if (sum >= 255) {
			brain.repair_rate = static_cast<uint8_t>(std::min(255, brain.damage_rate * 2));
			work(brain);
		}
	}
	if (!brain.alive()) {
		die = 1; // C2-ORGAN-018
	} else {
		// unconscious or not (C2-BRAIN-043); C2-FIX-196 optionally stops learning meanwhile
		mind.learning = !(C2Brain::freeze_learning_unconscious && !brain.paid);
		mind.step();
	}
	conscious = brain.paid && brain.alive();
	return conscious;
}

namespace {
template <typename Bytes, typename Organ_>
void each_organ_value(Bytes& b, Organ_& o) {
	b.pod(o.clock_rate);
	b.pod(o.clock_count);
	b.pod(o.work_count);
	b.pod(o.full_life);
	b.pod(o.current_life);
	b.pod(o.lasting_life);
	b.pod(o.life_byte);
	b.pod(o.damage_rate);
	b.pod(o.repair_rate);
	b.pod(o.injury);
	b.pod(o.unpaid_damage);
	b.pod(o.paid);
	b.pod(o.cost);
	b.pod(o.is_heart);
	b.list(o.receptors);
	b.list(o.emitters);
	b.list(o.reactions);
}

template <typename Bytes, typename Body_>
void each_body_value(Bytes& b, Body_& body) {
	b.pod(body.chemicals);
	b.pod(body.half_lives);
	b.pod(body.passes);
	b.pod(body.heart_rate);
	b.pod(body.conscious);
	b.pod(body.stage_triggers);
	b.pod(body.general);
	b.pod(body.mating);
	b.pod(body.die);
	b.pod(body.reflexes);
	b.pod(body.drives);
	b.pod(body.movement);
	b.pod(body.has_gamete);
	b.pod(body.pregnant);
	b.pod(body.dead_value);
	b.pod(body.senses);
	b.list(body.organ_of_gene);
	each_organ_value(b, body.brain);
}
} // namespace

void Body::save(C2Save::Writer& w) const {
	each_body_value(w, *this);
	w.pod(static_cast<uint32_t>(organs.size()));
	for (const auto& organ : organs) {
		each_organ_value(w, organ);
	}
	mind.save(w);
}

void Body::restore(C2Save::Reader& r) {
	each_body_value(r, *this);
	organs.resize(r.count(1));
	for (auto& organ : organs) {
		each_organ_value(r, organ);
	}
	mind.restore(r);
}

void Body::express(const Genome& genome, int32_t sex, int32_t stage) {
	const auto make_organ = [](const Gene& g) {
		Organ o;
		const uint8_t* d = g.data() + DATA;
		o.clock_rate = d[0];
		o.damage_rate = d[1];
		o.full_life = o.current_life = o.lasting_life = static_cast<float>(d[2] ? d[2] : 1) * 1000000.f / 255.f;
		o.clock_count = d[3];
		o.unpaid_damage = std::floor(static_cast<float>(d[4] ? d[4] : 1) * o.full_life / 255.f);
		return o;
	};
	if (stage == 0) {
		mind.build(genome, sex); // before the body's look (C2-EXPR-004)
		organs.clear();
		Organ body; // always made, and with no genes of its own costs 2 (C2-CHEM-033)
		// clock rate 128, damage rate 10, life 128 x 1,000,000 / 255, so an unpaid step's hit of
		// 501,960 kills it (C2-ORGAN-002, 004)
		body.clock_rate = 128;
		body.damage_rate = 10;
		body.full_life = body.current_life = body.lasting_life = 128 * 1000000.f / 255.f;
		body.unpaid_damage = 501960.f;
		organs.push_back(body);
		brain = Organ{};
		brain.clock_rate = 255;
		brain.damage_rate = 32;
		brain.full_life = brain.current_life = brain.lasting_life = 128 * 1000000.f / 255.f;
		// organs in order of generation, each in file order (C2-GEN-015)
		std::vector<size_t> order;
		size_t gene_number = 0;
		std::vector<std::pair<uint8_t, size_t>> made;
		for (size_t i = 0; i < genome.size(); ++i) {
			const auto& g = genome[i];
			if (g[TYPE] == 0 && g[SUBTYPE] == 1 && g[SWITCH_ON] == 0 && expressed(g, sex) && g.size() >= DATA + 5) {
				brain = make_organ(g);
			}
			if (g[TYPE] == 3 && g.size() >= DATA + 5) {
				if (expressed(g, sex)) {
					made.emplace_back(g[GENERATION], gene_number);
				}
				gene_number++;
			}
		}
		organ_of_gene.assign(gene_number, -1);
		std::stable_sort(made.begin(), made.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		std::vector<Organ> built(gene_number);
		gene_number = 0;
		for (const auto& g : genome) {
			if (g[TYPE] == 3 && g.size() >= DATA + 5) {
				built[gene_number++] = make_organ(g);
			}
		}
		for (const auto& [generation, number] : made) {
			organ_of_gene[number] = static_cast<int32_t>(organs.size());
			organs.push_back(built[number]);
		}
		brain.cost = 2 + 2 * static_cast<int32_t>(mind.lobes.size());
		brain.unpaid_damage = std::floor(64 * brain.full_life / 255.f);
	}

	// chemistry: each gene goes to the closest organ gene before it (C2-GEN-021)
	int32_t owner = 0;
	int32_t gene_number = -1;
	for (const auto& g : genome) {
		if (g[TYPE] == 3) {
			gene_number++;
			owner = gene_number < static_cast<int32_t>(organ_of_gene.size()) ? organ_of_gene[static_cast<size_t>(gene_number)] : -1;
			continue;
		}
		if (g[TYPE] != 1 || g[SWITCH_ON] != stage || !expressed(g, sex)) {
			continue;
		}
		const uint8_t* d = g.data() + DATA;
		const size_t size = g.size() - DATA;
		if (g[SUBTYPE] == 3 && size >= 256) {
			std::copy_n(d, 256, half_lives.begin());
		} else if (g[SUBTYPE] == 4 && size >= 2 && stage == 0) {
			chemicals[d[0]] = d[1];
		}
		if (owner < 0) {
			continue;
		}
		auto& organ = organs[static_cast<size_t>(owner)];
		if (g[SUBTYPE] == 0 && size >= 8) {
			organ.add_receptor({fold(d[0], 0, 2), d[1], d[2], d[3], d[4], d[5], d[6], d[7]});
		} else if (g[SUBTYPE] == 1 && size >= 8) {
			organ.add_emitter({fold(d[0], 0, 2), d[1], d[2], d[3], d[4], d[5], d[6], d[7]});
		} else if (g[SUBTYPE] == 2 && size >= 9) {
			organ.add_reaction({d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8]});
		}
	}

	// every organ gets one step at once: no clock, no life test and no charge (C2-CHEM-036)
	for (auto& organ : organs) {
		organ.update_cost();
		organ.is_heart = std::any_of(organ.reactions.begin(), organ.reactions.end(), [](const Reaction& r) {
			return (r.a == ADP || r.b == ADP) && (r.c == ATP || r.d == ATP);
		});
		if (stage == 0) {
			// a locus takes its group's last nominal first (C2-ORGAN-023)
			for (const auto& r : organ.receptors) {
				if (auto* byte = receptor_locus(organ, r)) {
					*byte = r.nominal;
				}
			}
		}
		run_chemistry(organ, 0);
	}
}

} // namespace C2Chemistry

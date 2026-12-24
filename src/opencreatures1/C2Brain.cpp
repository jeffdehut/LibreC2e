#include "C2Brain.h"

#include "common/Random.h"

#include <algorithm>
#include <fmt/core.h>
#include <set>

using namespace C2Genetics;

namespace C2Brain {

namespace {

constexpr std::array<uint32_t, 8> FACTOR = {0, 12965, 29149, 43707, 53520, 59224, 62300, 63897};

uint32_t factor_of(int32_t cls) {
	return cls == 31 ? 65535 : FACTOR[static_cast<size_t>(std::min(cls, 7))];
}

bool applies(int32_t cls, uint32_t step) {
	if (cls <= 7) {
		return true;
	}
	const uint32_t bits = cls == 31 ? 24 : static_cast<uint32_t>(cls - 7);
	const uint32_t mask = (1u << bits) - 1;
	return (step & mask) == mask;
}

uint8_t operand(const Operands& ops, uint8_t n) {
	return n < ops.size() ? ops[n] : 0; // 30 and up read 0 (C2-BRAIN-033A)
}

void fold_rule(Rule& rule, const uint8_t* bytes) {
	for (size_t i = 0; i < 12; ++i) {
		rule.bytes[i] = static_cast<uint8_t>(bytes[i] % 41);
	}
}

void read_type(DendriteType& t, const uint8_t* d, std::array<uint8_t, 19>& control, size_t type) {
	t.source_lobe = d[0];
	t.minimum = d[1];
	t.maximum = std::max(d[1], d[2]);
	t.shape = d[3] % 4;
	t.reach = d[4] % 9;
	t.min_weight = d[5];
	t.max_weight = std::max(d[5], d[6]);
	t.min_strength = d[7];
	t.max_strength = std::max(d[7], d[8]);
	t.migration = d[9] % 3;
	control[SUSCEPTIBILITY_CODE + type * 5] = d[10];
	control[STW_CODE + type * 5] = d[11];
	control[LTW_PERIOD + type * 5] = d[12];
	control[GAIN_PERIOD + type * 5] = d[13];
	control[LOSS_PERIOD + type * 5] = d[26];
	fold_rule(t.gain, d + 14);
	fold_rule(t.loss, d + 27);
	fold_rule(t.susceptibility, d + 39);
	fold_rule(t.boost, d + 51);
	fold_rule(t.back, d + 63);
	fold_rule(t.forward, d + 75);
}

void size_lobe(Lobe& lobe) {
	if (static_cast<int32_t>(lobe.width) * lobe.height > 1024) {
		lobe.width = lobe.height = 32;
	}
}

// C2-FIX-172: a lobe lies inside the 64 by 64 grid, checked after any widening
void fit_grid(Lobe& lobe) {
	lobe.x = static_cast<uint8_t>(std::min<int32_t>(lobe.x, std::max(0, 64 - lobe.width)));
	lobe.y = static_cast<uint8_t>(std::min<int32_t>(lobe.y, std::max(0, 64 - lobe.height)));
}

uint8_t random_between(uint8_t low, uint8_t high) {
	return static_cast<uint8_t>(rand_int32(low, high));
}

Dendrite new_dendrite(const DendriteType& t, uint32_t source, const Lobe& from) {
	Dendrite d;
	d.source = source;
	d.source_x = from.neurons[source].x;
	d.source_y = from.neurons[source].y;
	d.stw = d.ltw = random_between(t.min_weight, t.max_weight);
	d.strength = random_between(t.min_strength, t.max_strength);
	return d;
}

int32_t count_for(const DendriteType& t) {
	const int32_t range = t.maximum - t.minimum;
	const int32_t u = rand_int32(0, range);
	if (t.shape == 2) {
		return t.minimum + std::abs(2 * u - range);
	}
	if (t.shape == 3) {
		return t.minimum + range - std::abs(2 * u - range);
	}
	return t.minimum + u;
}

void wire(Lobe& lobe, size_t type, const Lobe& from) {
	const auto& t = lobe.types[type];
	const uint32_t total = static_cast<uint32_t>(lobe.neurons.size()), sources = static_cast<uint32_t>(from.neurons.size());
	if (sources == 0) {
		return;
	}
	for (uint32_t i = 0; i < total; ++i) {
		auto& list = lobe.neurons[i].dendrites[type];
		const int32_t count = count_for(t);
		const uint32_t anchor = i * sources / total;
		const auto allowed = [&](uint32_t source) {
			const uint8_t tag = from.neurons[source].tag;
			return tag == 0 || std::none_of(list.begin(), list.end(), [&](const Dendrite& d) { return from.neurons[d.source].tag == tag; });
		};
		for (int32_t n = 0; n < count; ++n) {
			if (n == 0) {
				list.push_back(new_dendrite(t, anchor, from));
				continue;
			}
			const int32_t column = anchor % from.width, row = static_cast<int32_t>(anchor / from.width);
			uint32_t picked = anchor;
			for (int32_t tries = 0; tries < 2 * count + 2; ++tries) {
				const int32_t c = (column + rand_int32(-t.reach, t.reach) + from.width * 9) % from.width;
				const int32_t r = (row + rand_int32(-t.reach, t.reach) + from.height * 9) % from.height;
				picked = static_cast<uint32_t>(r * from.width + c);
				if (picked < sources && allowed(picked)) {
					break;
				}
				picked = std::min(picked, sources - 1);
			}
			list.push_back(new_dendrite(t, picked, from));
		}
	}
}

} // namespace

uint8_t run_rule(Rule& rule, Operands& ops) {
	ops[24] = rule.scratch;
	int32_t value = 0;
	const auto& b = rule.bytes;
	for (size_t i = 0; i < b.size();) {
		const uint8_t op = b[i++];
		const auto next = [&]() { return i < b.size() ? operand(ops, b[i++]) : uint8_t(0); };
		if (op == 0) {
			break;
		}
		if (op <= 29) {
			value = ops[op];
			continue;
		}
		switch (op) {
			case 30:
				if (value == 0) {
					return 0;
				}
				break;
			case 31: value = std::min(255, value + next()); break;
			case 32: value = std::max(0, value - next()); break;
			case 33: value = value * next() / 256; break;
			case 34: value = std::min(255, value + 1); break;
			case 35: value = std::max(0, value - 1); break;
			case 36:
				if (value != 0) {
					return 0;
				}
				break;
			case 37: value = std::min(255, value * next()); break;
			case 38: value = (value + next()) / 2; break;
			case 39: {
				const int32_t a = next(), weight = next();
				const int32_t product = (a - value) * weight;
				value += product >= 0 ? product / 256 : -((-product + 255) / 256);
				break;
			}
			case 40: {
				const int32_t a = next(), c = next();
				const int32_t r = a + rand_int32(0, std::max(0, c - a));
				value = std::min(255, value + r);
				rule.scratch = static_cast<uint8_t>(r);
				ops[24] = rule.scratch;
				break;
			}
			default: break;
		}
	}
	return static_cast<uint8_t>(value);
}

uint8_t plain_decay(uint8_t value, uint8_t code, uint32_t step) {
	const int32_t cls = code / 8;
	return applies(cls, step) ? static_cast<uint8_t>(value * factor_of(cls) / 65536) : value;
}

uint8_t relax(uint8_t value, uint8_t target, uint8_t code, uint32_t step) {
	const int32_t cls = code / 8;
	if (!applies(cls, step)) {
		return value;
	}
	const int32_t distance = std::abs(value - target);
	const int32_t left = static_cast<int32_t>(static_cast<uint32_t>(distance) * factor_of(cls) / 65536);
	return static_cast<uint8_t>(value > target ? target + left : target - left);
}

bool Lobe::has_dendrites() const {
	return std::any_of(neurons.begin(), neurons.end(), [](const Neuron& n) { return !n.dendrites[0].empty() || !n.dendrites[1].empty(); });
}

void Brain::build_order() {
	order.clear();
	for (size_t i = 1; i < lobes.size(); ++i) {
		if (!lobes[i].has_dendrites()) {
			order.push_back(i);
		}
	}
	if (!lobes.empty()) {
		order.push_back(0);
	}
	for (size_t i = 1; i < lobes.size(); ++i) {
		if (lobes[i].has_dendrites() && lobes[i].perception != 0) {
			order.push_back(i);
		}
	}
	for (size_t i = 1; i < lobes.size(); ++i) {
		if (lobes[i].has_dendrites() && lobes[i].perception == 0) {
			order.push_back(i);
		}
	}
}

namespace {

// A dendrite's source must lie inside the source lobe; one that doesn't is dead (C2-FIX-268)
bool source_ok(const Dendrite& d, const std::vector<Lobe>& lobes, const Lobe& lobe, size_t type) {
	const size_t from = lobe.types[type].source_lobe;
	return from < lobes.size() && d.source < lobes[from].neurons.size();
}

std::vector<Dendrite> checked(const std::vector<Dendrite>& list, const std::vector<Lobe>& lobes, const Lobe& lobe, size_t type, int32_t* dropped) {
	std::vector<Dendrite> out;
	out.reserve(list.size());
	for (const auto& d : list) {
		if (source_ok(d, lobes, lobe, type)) {
			out.push_back(d);
		} else {
			out.push_back(Dendrite{}); // treated as dead, strength 0
			if (dropped) {
				++*dropped;
			}
		}
	}
	return out;
}

} // namespace

void Brain::save(C2Save::Writer& w) const {
	w.pod(steps);
	w.pod(static_cast<uint32_t>(lobes.size()));
	for (const auto& lobe : lobes) {
		w.pod(lobe.control);
		w.pod(lobe.rule.scratch);
		for (const auto& t : lobe.types) {
			for (const Rule* rule : {&t.gain, &t.loss, &t.susceptibility, &t.boost, &t.back, &t.forward}) {
				w.pod(rule->scratch);
			}
		}
		w.pod(lobe.activity);
		w.pod(lobe.loosening);
		w.pod(lobe.last_rewired);
		w.list(lobe.firing);
		w.pod(static_cast<uint32_t>(lobe.neurons.size()));
		for (const auto& n : lobe.neurons) {
			for (const uint8_t byte : {n.x, n.y, n.state, n.output, n.flag, n.tag, n.back, n.forward}) {
				w.pod(byte);
			}
			// C2-FIX-268: only dendrites whose source is inside the source lobe are written as they are
			w.list(checked(n.dendrites[0], lobes, lobe, 0, nullptr));
			w.list(checked(n.dendrites[1], lobes, lobe, 1, nullptr));
		}
	}
}

void Brain::restore(C2Save::Reader& r) {
	// C2-FIX-126 and 268: the saved brain is read as found, then checked. A bad dendrite is
	// dropped (dead, strength 0); a brain that doesn't fit the genome at all is left as it was
	// built from the genome (so the creature is rebuilt, not killed). Never refuses the world.
	constexpr uint32_t MOST_LOBES = 16, MOST_NEURONS = 4096, MOST_DENDRITES = 255;
	uint32_t saved_steps = 0, count = 0;
	r.pod(saved_steps);
	r.pod(count);
	bool fits = count == lobes.size() && count <= MOST_LOBES;
	std::vector<Lobe> found;
	for (uint32_t i = 0; i < count; ++i) {
		Lobe lobe = i < lobes.size() ? lobes[i] : Lobe{};
		r.pod(lobe.control);
		r.pod(lobe.rule.scratch);
		for (auto& t : lobe.types) {
			for (Rule* rule : {&t.gain, &t.loss, &t.susceptibility, &t.boost, &t.back, &t.forward}) {
				r.pod(rule->scratch);
			}
		}
		r.pod(lobe.activity);
		r.pod(lobe.loosening);
		r.pod(lobe.last_rewired);
		r.list(lobe.firing);
		const uint32_t neurons = r.count(8);
		const size_t expected = i < lobes.size() ? lobes[i].neurons.size() : 0;
		if (neurons != expected || neurons > MOST_NEURONS) {
			fits = false;
		}
		lobe.neurons.assign(neurons, Neuron{});
		for (auto& n : lobe.neurons) {
			for (uint8_t* byte : {&n.x, &n.y, &n.state, &n.output, &n.flag, &n.tag, &n.back, &n.forward}) {
				r.pod(*byte);
			}
			r.list(n.dendrites[0]);
			r.list(n.dendrites[1]);
		}
		found.push_back(std::move(lobe));
	}
	if (!fits) {
		fmt::print("WARN [C2Brain] the saved brain doesn't fit its genome: rebuilt from the genome\n");
		return;
	}
	int32_t dropped = 0;
	for (size_t i = 0; i < found.size(); ++i) {
		auto& lobe = found[i];
		for (auto& n : lobe.neurons) {
			for (size_t type = 0; type < 2; ++type) {
				auto& list = n.dendrites[type];
				if (list.size() > MOST_DENDRITES) {
					dropped += static_cast<int32_t>(list.size() - MOST_DENDRITES);
					list.resize(MOST_DENDRITES);
				}
				list = checked(list, found, lobe, type, &dropped);
			}
		}
		std::erase_if(lobe.firing, [&](uint32_t f) { return f >= lobe.neurons.size(); });
		for (auto& rewired : lobe.last_rewired) {
			if (rewired < -1 || rewired >= static_cast<int32_t>(lobe.neurons.size())) {
				rewired = -1;
			}
		}
	}
	if (dropped) {
		fmt::print("WARN [C2Brain] {} bad dendrites of a saved brain dropped\n", dropped);
	}
	steps = saved_steps;
	lobes = std::move(found);
	build_order();
}

void Brain::build(const Genome& genome, int32_t sex) {
	static constexpr std::array<int32_t, 8> MINIMUM = {0, 17, 40, 16, 40, 32, 16, 40};
	lobes.clear();
	std::vector<const Gene*> genes;
	for (int32_t pass = 0; pass < 2; ++pass) {
		for (const auto& g : genome) {
			if (g[TYPE] == 0 && g[SUBTYPE] == 0 && g.size() >= DATA + 196 && expressed(g, sex) && (g[GENERATION] == 0) == (pass == 0)) {
				genes.push_back(&g);
			}
		}
	}
	for (size_t number = 0; number < genes.size() && number < 16; ++number) {
		const uint8_t* d = genes[number]->data() + DATA;
		Lobe lobe;
		lobe.x = d[0] % 64;
		lobe.y = d[1] % 64;
		lobe.width = static_cast<uint8_t>(d[2] >= 1 && d[2] <= 63 ? d[2] : d[2] % 63 + 1);
		lobe.height = static_cast<uint8_t>(d[3] >= 1 && d[3] <= 63 ? d[3] : d[3] % 63 + 1);
		lobe.perception = d[4] % 3;
		lobe.control[THRESHOLD] = d[5];
		lobe.control[LEAK] = d[6];
		lobe.control[REST] = d[7];
		lobe.gain = d[8];
		fold_rule(lobe.rule, d + 9);
		lobe.winner_takes_all = d[21] & 1;
		read_type(lobe.types[0], d + 22, lobe.control, 0);
		read_type(lobe.types[1], d + 109, lobe.control, 1);
		if (number >= 1 && number < MINIMUM.size()) {
			while (lobe.width * lobe.height < MINIMUM[number]) {
				lobe.width++;
			}
		}
		size_lobe(lobe);
		fit_grid(lobe);
		lobes.push_back(std::move(lobe));
	}
	if (lobes.empty()) {
		return;
	}
	// Perception grows to hold what's copied into it (C2-BRAIN-003)
	int32_t needed = 0;
	for (size_t i = 1; i < lobes.size(); ++i) {
		if (lobes[i].perception) {
			needed += lobes[i].width * lobes[i].height;
		}
	}
	// (C2-FIX-128: grown in one step, so a width byte can't wrap round for ever)
	if (lobes[0].width * lobes[0].height < needed) {
		lobes[0].width = static_cast<uint8_t>(std::min<int32_t>(255, (needed + lobes[0].height - 1) / lobes[0].height));
	}
	size_lobe(lobes[0]);
	fit_grid(lobes[0]);
	for (auto& lobe : lobes) {
		lobe.neurons.resize(static_cast<size_t>(lobe.width) * lobe.height);
		for (size_t i = 0; i < lobe.neurons.size(); ++i) {
			lobe.neurons[i].x = static_cast<uint8_t>(i % lobe.width);
			lobe.neurons[i].y = static_cast<uint8_t>(i / lobe.width);
		}
		for (auto& t : lobe.types) {
			t.source_lobe = static_cast<uint8_t>(t.source_lobe % lobes.size());
		}
	}
	// tags, for keeping a concept to one drive and one verb (C2-BRAIN-010)
	size_t position = 0;
	for (size_t i = 1; i < lobes.size(); ++i) {
		if (!lobes[i].perception) {
			continue;
		}
		for (size_t n = 0; n < lobes[i].neurons.size() && position < lobes[0].neurons.size(); ++n, ++position) {
			if (lobes[i].perception == 2) {
				lobes[0].neurons[position].tag = static_cast<uint8_t>(i);
			}
		}
	}
	for (auto& lobe : lobes) {
		for (size_t type = 0; type < 2; ++type) {
			if (lobe.types[type].maximum > 0) {
				wire(lobe, type, lobes[lobe.types[type].source_lobe]);
			}
		}
	}
	build_order();
	if (DECISION < lobes.size()) {
		lobes[DECISION].actions = true;
	}
}

void Brain::step_lobe(Lobe& lobe) {
	const bool dendrites = lobe.has_dendrites();
	if (dendrites) {
		lobe.loosening = {0, 0};
		for (size_t type = 0; type < 2; ++type) {
			if (lobe.types[type].migration == 1) {
				lobe.loosening[type] = 255;
			}
		}
	}
	lobe.firing.clear();
	Operands ops{};
	ops[2] = 1;
	ops[3] = 64;
	ops[4] = 255;
	ops[5] = lobe.control[13];
	ops[6] = lobe.control[14];
	ops[7] = lobe.control[15];
	ops[8] = lobe.control[16];
	ops[11] = lobe.control[THRESHOLD];
	ops[22] = 32;
	ops[23] = 128;
	ops[25] = lobe.control[17];
	ops[26] = lobe.control[18];
	for (uint32_t index = 0; index < lobe.neurons.size(); ++index) {
		auto& n = lobe.neurons[index];
		std::array<uint8_t, 2> input{}, all_active{};
		if (dendrites) {
			for (size_t type = 0; type < 2; ++type) {
				const auto& list = n.dendrites[type];
				const auto& from = lobes[lobe.types[type].source_lobe];
				int32_t sum = list.empty() ? 255 : 0;
				bool all = true;
				for (const auto& d : list) {
					const uint8_t source = from.neurons[d.source].state;
					if (source == 0) {
						all = false;
					} else {
						sum += d.stw * source / 256;
					}
				}
				input[type] = static_cast<uint8_t>(lobe.gain * std::min(sum, 255) / 256);
				all_active[type] = all ? input[type] : 0;
			}
		}
		ops[9] = n.output;
		ops[10] = n.state;
		ops[12] = input[0];
		ops[13] = input[1];
		ops[14] = all_active[0];
		ops[15] = all_active[1];
		ops[16] = ops[18] = ops[19] = ops[20] = ops[21] = ops[29] = 0;
		ops[27] = n.back;
		ops[28] = n.forward;
		const uint8_t result = run_rule(lobe.rule, ops);
		const int32_t threshold = lobe.control[THRESHOLD];
		const uint8_t before = n.state;
		n.output = result;
		n.state = static_cast<uint8_t>(std::max(0, result - threshold));
		if (n.state > 0) {
			lobe.firing.push_back(index);
		}
		if (n.output != lobe.control[REST]) {
			n.output = relax(n.output, lobe.control[REST], lobe.control[LEAK], steps);
		}
		if (!dendrites) {
			n.back = n.forward = 0;
			continue;
		}
		if (!learning) { // C2-FIX-196: the dendrites are left exactly as they are
			n.back = 0;
			continue;
		}
		ops[9] = result;
		ops[10] = before;
		for (size_t type = 0; type < 2; ++type) {
			auto& t = lobe.types[type];
			auto& from = lobes[t.source_lobe];
			int32_t dead = 0;
			const bool keeps = per_neuron_forgetting && lobe.actions && MOST_FREE_SLOTS_FORGOTTEN_AT < std::count_if(n.dendrites[type].begin(), n.dendrites[type].end(), [](const Dendrite& d) { return d.strength == 0; });
			for (auto& d : n.dendrites[type]) {
				auto& source = from.neurons[d.source];
				ops[16] = source.state;
				ops[18] = d.susceptibility;
				ops[19] = d.stw;
				ops[20] = d.ltw;
				ops[21] = d.strength;
				ops[29] = source.back;
				// C2-BRAIN-050
				const uint8_t s = run_rule(t.susceptibility, ops);
				d.susceptibility = s > d.susceptibility ? s : plain_decay(d.susceptibility, lobe.code(type, SUSCEPTIBILITY_CODE), steps);
				if (d.susceptibility != 0) {
					const int32_t x = run_rule(t.boost, ops) * d.susceptibility / 256;
					const int32_t above = d.stw - d.ltw;
					if (x != 0 && above < x) {
						d.stw = static_cast<uint8_t>(std::min(255, d.stw + ((x - above) & 0xFF)));
					}
				}
				if (d.stw != d.ltw) {
					d.stw = relax(d.stw, d.ltw, lobe.code(type, STW_CODE), steps);
				}
				const uint8_t ltw_period = lobe.code(type, LTW_PERIOD), gain_period = lobe.code(type, GAIN_PERIOD), loss_period = lobe.code(type, LOSS_PERIOD);
				if (d.stw != d.ltw && ltw_period != 0 && steps % ltw_period == 0) {
					d.ltw = static_cast<uint8_t>(d.ltw + (d.stw > d.ltw ? 1 : -1));
				}
				if (gain_period != 0 && d.strength != 255 && steps % gain_period == 0) {
					d.strength = std::max(d.strength, run_rule(t.gain, ops));
				}
				if (!keeps && loss_period != 0 && d.strength != 0 && steps % loss_period == 0) {
					const uint8_t l = run_rule(t.loss, ops);
					if (l != 0) {
						d.strength = static_cast<uint8_t>(std::max(0, d.strength - l));
						if (d.strength == 0) {
							d.susceptibility = d.stw = d.ltw = 0;
							n.state = n.output = 0;
						}
					}
				}
				source.back = run_rule(t.back, ops);
				n.forward = run_rule(t.forward, ops);
				dead += d.strength == 0;
			}
			if (t.migration == 1) {
				lobe.loosening[type] = static_cast<uint8_t>(std::min<int32_t>(lobe.loosening[type], dead));
			} else if (dead) {
				lobe.loosening[type] = static_cast<uint8_t>(std::min(255, lobe.loosening[type] + 1));
			}
		}
		n.back = 0;
	}
	lobe.activity = static_cast<uint8_t>(lobe.neurons.empty() ? 0 : std::min<size_t>(255, 256 * lobe.firing.size() / lobe.neurons.size()));
	if (lobe.winner_takes_all && !lobe.firing.empty()) {
		int32_t winner = -1;
		uint8_t best = 0;
		for (size_t i = 0; i < lobe.neurons.size(); ++i) {
			if (lobe.neurons[i].flag == 0 && lobe.neurons[i].state > best) {
				best = lobe.neurons[i].state;
				winner = static_cast<int32_t>(i);
			}
		}
		for (auto& n : lobe.neurons) {
			n.state = 0;
		}
		if (winner >= 0) {
			lobe.neurons[static_cast<size_t>(winner)].state = best;
		}
	}
	if (dendrites && learning) {
		migrate(lobe);
	}
}

void Brain::migrate(Lobe& lobe) {
	for (size_t type = 0; type < 2; ++type) {
		auto& t = lobe.types[type];
		const auto& from = lobes[t.source_lobe];
		if (t.migration == 1 && !from.firing.empty()) {
			// growth (C2-BRAIN-053)
			for (auto& n : lobe.neurons) {
				if (n.state == 0) {
					continue;
				}
				auto& list = n.dendrites[type];
				const auto dead = std::find_if(list.begin(), list.end(), [](const Dendrite& d) { return d.strength == 0; });
				if (dead == list.end()) {
					continue;
				}
				const uint32_t source = from.firing[static_cast<size_t>(rand_int32(0, static_cast<int32_t>(from.firing.size()) - 1))];
				if (std::any_of(list.begin(), list.end(), [&](const Dendrite& d) { return d.source == source; })) {
					continue;
				}
				// C2-FIX-195: the coordinates follow the new source (the original kept the old ones, C2-BRAIN-055)
				*dead = new_dendrite(t, source, from);
				if (lobe.loosening[type]) {
					lobe.loosening[type]--;
				}
			}
		} else if (t.migration == 2) {
			// rewiring: one neuron a step, working down from the top (C2-BRAIN-054)
			int32_t chosen = -1;
			const int32_t below = lobe.last_rewired[type] >= 0 ? lobe.last_rewired[type] : static_cast<int32_t>(lobe.neurons.size());
			for (int32_t i = below - 1; i >= 0; --i) {
				const auto& list = lobe.neurons[static_cast<size_t>(i)].dendrites[type];
				if (std::any_of(list.begin(), list.end(), [](const Dendrite& d) { return d.strength == 0; })) {
					chosen = i;
					break;
				}
			}
			lobe.last_rewired[type] = chosen;
			if (chosen < 0 || from.firing.size() < lobe.neurons[static_cast<size_t>(chosen)].dendrites[type].size()) {
				continue;
			}
			auto& list = lobe.neurons[static_cast<size_t>(chosen)].dendrites[type];
			for (int32_t tries = 0; tries < 50; ++tries) {
				std::vector<uint32_t> subset;
				std::set<uint8_t> tags;
				bool good = true;
				for (size_t k = 0; k < list.size() && good; ++k) {
					const uint32_t source = from.firing[static_cast<size_t>(rand_int32(0, static_cast<int32_t>(from.firing.size()) - 1))];
					const uint8_t tag = from.neurons[source].tag;
					good = std::find(subset.begin(), subset.end(), source) == subset.end() && (tag == 0 || tags.insert(tag).second);
					subset.push_back(source);
				}
				if (!good) {
					continue;
				}
				std::sort(subset.begin(), subset.end());
				const bool taken = std::any_of(lobe.firing.begin(), lobe.firing.end(), [&](uint32_t other) {
					const auto& theirs = lobe.neurons[other].dendrites[type];
					if (theirs.size() != subset.size()) {
						return false;
					}
					std::vector<uint32_t> sources;
					for (const auto& d : theirs) {
						sources.push_back(d.source);
					}
					std::sort(sources.begin(), sources.end());
					return sources == subset;
				});
				if (taken) {
					continue;
				}
				for (size_t k = 0; k < list.size(); ++k) {
					list[k] = new_dendrite(t, subset[k], from); // C2-FIX-195: new coordinates too
				}
				// a successful rewire lowers the loosening signal by 1, as growth does (C2-BRAIN-054)
				if (lobe.loosening[type]) {
					lobe.loosening[type]--;
				}
				break;
			}
		}
	}
}

void Brain::step() {
	for (size_t number : order) {
		if (number == 0) {
			// the perception lobes' states, laid end to end (C2-BRAIN-042)
			size_t j = 0;
			auto& perception = lobes[0].neurons;
			for (size_t i = 1; i < lobes.size(); ++i) {
				if (!lobes[i].perception) {
					continue;
				}
				for (const auto& n : lobes[i].neurons) {
					if (j < perception.size()) {
						perception[j].output = std::max(perception[j].output, n.state);
						j++;
					}
				}
			}
		}
		step_lobe(lobes[number]);
	}
	steps++;
}

int32_t Brain::perception_cell(size_t lobe, size_t cell) const {
	size_t position = 0;
	for (size_t i = 1; i < lobes.size(); ++i) {
		if (!lobes[i].perception) {
			continue;
		}
		if (i == lobe) {
			return cell < lobes[i].neurons.size() ? static_cast<int32_t>(position + cell) : -1;
		}
		position += lobes[i].neurons.size();
	}
	return -1;
}

void Brain::install_instinct(const std::array<uint8_t, 6>& pairs, uint8_t action, bool punishing, uint8_t level) {
	// C2-FIX-169: an instinct for a brain without the Concept (9th) lobe is ignored (the
	// check was for 8, one short of the lobe it then uses)
	if (lobes.size() <= CONCEPT) {
		return;
	}
	std::vector<uint32_t> cells;
	for (size_t i = 0; i < 6; i += 2) {
		size_t lobe = pairs[i];
		if (lobe == 0) {
			continue;
		}
		// a lobe not in Perception stands for the lobe it feeds, cell for cell
		if (lobe < lobes.size() && !lobes[lobe].perception) {
			size_t fed = 0;
			for (size_t l = 1; l < lobes.size() && !fed; ++l) {
				if (lobes[l].perception && lobes[l].neurons.size() == lobes[lobe].neurons.size() &&
					(lobes[l].types[0].source_lobe == lobe || lobes[l].types[1].source_lobe == lobe)) {
					fed = l;
				}
			}
			lobe = fed;
		}
		const int32_t cell = lobe ? perception_cell(lobe, pairs[i + 1]) : -1;
		if (cell >= 0) {
			cells.push_back(static_cast<uint32_t>(cell));
		}
	}
	if (cells.empty()) {
		return;
	}
	auto& ideas = lobes[CONCEPT];
	int32_t chosen = -1;
	for (int32_t limit = 0; limit <= 255 && chosen < 0; ++limit) {
		for (size_t i = 0; i < ideas.neurons.size(); ++i) {
			const auto& list = ideas.neurons[i].dendrites[0];
			if ((two_cell_instincts ? list.size() >= cells.size() : list.size() == cells.size()) && std::all_of(list.begin(), list.end(), [&](const Dendrite& d) { return d.strength <= limit; })) {
				chosen = static_cast<int32_t>(i);
				break;
			}
		}
	}
	if (chosen < 0) {
		return; // no neuron has that many dendrites: dropped (C2-LEARN-016)
	}
	auto& list = ideas.neurons[static_cast<size_t>(chosen)].dendrites[0];
	for (size_t k = 0; k < list.size(); ++k) {
		list[k] = k < cells.size() ? Dendrite{cells[k], lobes[0].neurons[cells[k]].x, lobes[0].neurons[cells[k]].y, 0, level, level, level} : Dendrite{};
	}
	auto& decision = lobes[DECISION];
	if (action >= decision.neurons.size()) {
		return;
	}
	auto& links = decision.neurons[action].dendrites[punishing ? 1 : 0];
	if (links.empty()) {
		return;
	}
	auto weakest = std::min_element(links.begin(), links.end(), [](const Dendrite& a, const Dendrite& b) { return a.strength < b.strength; });
	*weakest = Dendrite{static_cast<uint32_t>(chosen), ideas.neurons[static_cast<size_t>(chosen)].x, ideas.neurons[static_cast<size_t>(chosen)].y, 0, level, level, level};
}

uint8_t* Brain::receptor_byte(uint8_t tissue, size_t locus) {
	if (lobes.empty()) {
		return nullptr;
	}
	auto& lobe = lobes[tissue % lobes.size()];
	if (locus < lobe.control.size()) {
		return &lobe.control[locus];
	}
	return locus - 19 < lobe.neurons.size() ? &lobe.neurons[locus - 19].output : nullptr;
}

uint8_t Brain::emitter_value(uint8_t tissue, size_t locus) const {
	if (lobes.empty()) {
		return 0;
	}
	const auto& lobe = lobes[tissue % lobes.size()];
	if (locus == 0) {
		return lobe.activity;
	}
	if (locus <= 2) {
		return lobe.loosening[locus - 1];
	}
	return locus - 3 < lobe.neurons.size() ? lobe.neurons[locus - 3].state : 0;
}

void Brain::clear_emitter_source(uint8_t tissue, size_t locus) {
	if (lobes.empty()) {
		return;
	}
	auto& lobe = lobes[tissue % lobes.size()];
	if (locus == 0) {
		lobe.activity = 0;
	} else if (locus <= 2) {
		lobe.loosening[locus - 1] = 0;
	} else if (locus - 3 < lobe.neurons.size()) {
		lobe.neurons[locus - 3].state = 0;
	}
}

} // namespace C2Brain

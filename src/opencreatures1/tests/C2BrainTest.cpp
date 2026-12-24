#include "C2Brain.h"
#include "C2Chemistry.h"

#include "common/io/FileReader.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>
#include <fmt/core.h>
#include <initializer_list>

using namespace C2Brain;

// Clean Specs/Creatures 2/14-BRAIN.md section 18
static Rule rule(std::initializer_list<uint8_t> bytes) {
	Rule r;
	std::copy(bytes.begin(), bytes.end(), r.bytes.begin());
	return r;
}

static Lobe lobe_of(size_t neurons, Rule neuron_rule, uint8_t threshold, uint8_t leak, uint8_t rest, uint8_t gain = 255) {
	Lobe l;
	l.width = static_cast<uint8_t>(neurons);
	l.neurons.resize(neurons);
	l.rule = neuron_rule;
	l.gain = gain;
	l.control[THRESHOLD] = threshold;
	l.control[LEAK] = leak;
	l.control[REST] = rest;
	return l;
}

TEST(C2Brain, Decays) { // F5
	const auto series = [](uint8_t code) {
		std::vector<int> out;
		uint8_t v = 100;
		for (uint32_t step = 0; step < 4; ++step) {
			v = relax(v, 0, code, step);
			out.push_back(v);
		}
		return out;
	};
	EXPECT_EQ(series(8), (std::vector<int>{19, 3, 0, 0}));
	EXPECT_EQ(series(16), (std::vector<int>{44, 19, 8, 3}));
	EXPECT_EQ(series(24), (std::vector<int>{66, 44, 29, 19}));
	EXPECT_EQ(series(40), (std::vector<int>{90, 81, 73, 65}));
	EXPECT_EQ(series(64), (std::vector<int>{100, 97, 97, 94}));
	EXPECT_EQ(series(80), (std::vector<int>{100, 100, 100, 100}));
}

TEST(C2Brain, Regulator) { // F1
	Brain b;
	b.lobes.push_back(lobe_of(1, rule({9}), 10, 40, 0, 1));
	b.lobes[0].neurons[0].output = 200;
	const std::array<std::pair<int, int>, 6> expected{{{190, 180}, {170, 162}, {152, 146}, {136, 131}, {121, 118}, {108, 106}}};
	for (auto [state, output] : expected) {
		b.step_lobe(b.lobes[0]);
		b.steps++;
		EXPECT_EQ(b.lobes[0].neurons[0].state, state);
		EXPECT_EQ(b.lobes[0].neurons[0].output, output);
	}
}

static Brain sources_then_neuron(std::vector<int> sources, Lobe neuron) {
	Brain b;
	b.lobes.push_back(lobe_of(sources.size(), rule({9}), 0, 0, 0));
	for (size_t i = 0; i < sources.size(); ++i) {
		b.lobes[0].neurons[i].state = static_cast<uint8_t>(sources[i]);
	}
	b.lobes.push_back(std::move(neuron));
	return b;
}

TEST(C2Brain, ConceptNeuron) { // F2
	for (auto [second, state, output] : {std::tuple{200, 149, 29}, std::tuple{0, 0, 0}}) {
		auto n = lobe_of(1, rule({14}), 0, 8, 0);
		n.neurons[0].dendrites[0] = {Dendrite{0, 0, 0, 0, 128, 128, 1}, Dendrite{1, 0, 0, 0, 128, 128, 1}};
		auto b = sources_then_neuron({100, second}, std::move(n));
		b.step_lobe(b.lobes[1]);
		EXPECT_EQ(b.lobes[1].neurons[0].state, state);
		EXPECT_EQ(b.lobes[1].neurons[0].output, output);
	}
}

TEST(C2Brain, DecisionNeuron) { // F3, F4a
	{
		auto n = lobe_of(1, rule({9, 31, 12, 32, 13}), 0, 24, 80, 128);
		n.neurons[0].output = 80;
		n.neurons[0].dendrites[0] = {Dendrite{0, 0, 0, 0, 255, 255, 1}};
		auto b = sources_then_neuron({255}, std::move(n));
		// type 1 has none here: "starts the sum at 255" would inhibit, so it's given a silent one
		b.lobes[1].neurons[0].dendrites[1] = {Dendrite{1, 0, 0, 0, 0, 0, 1}};
		b.lobes[0].neurons.resize(2);
		b.lobes[1].types[1].source_lobe = 0;
		b.step_lobe(b.lobes[1]);
		EXPECT_EQ(b.lobes[1].neurons[0].state, 207);
		EXPECT_EQ(b.lobes[1].neurons[0].output, 164);
	}
	Brain b;
	b.lobes.push_back(lobe_of(1, rule({9, 31, 12, 32, 13}), 0, 24, 80, 128));
	const std::array<std::pair<int, int>, 4> expected{{{0, 27}, {27, 45}, {45, 57}, {57, 65}}};
	for (auto [state, output] : expected) {
		b.step_lobe(b.lobes[0]);
		b.steps++;
		EXPECT_EQ(b.lobes[0].neurons[0].state, state);
		EXPECT_EQ(b.lobes[0].neurons[0].output, output);
	}
}

TEST(C2Brain, WinnerTakesAll) { // F4b
	auto l = lobe_of(4, rule({9}), 0, 0, 0);
	l.winner_takes_all = true;
	for (auto [i, v] : {std::pair{0, 50}, std::pair{1, 90}, std::pair{2, 90}, std::pair{3, 10}}) {
		l.neurons[static_cast<size_t>(i)].output = static_cast<uint8_t>(v);
	}
	Brain b;
	b.lobes.push_back(l);
	b.step_lobe(b.lobes[0]);
	EXPECT_EQ(b.lobes[0].neurons[0].state, 0);
	EXPECT_EQ(b.lobes[0].neurons[1].state, 90);
	EXPECT_EQ(b.lobes[0].neurons[2].state, 0);
	EXPECT_EQ(b.lobes[0].activity, 255);
	l.neurons[1].flag = 1;
	b.lobes[0] = l;
	b.lobes[0].neurons[2].output = 70;
	b.step_lobe(b.lobes[0]);
	EXPECT_EQ(b.lobes[0].neurons[2].state, 70);
}

// F6, C2-BRAIN-051: a Decision type-0 dendrite with the shipped rules
TEST(C2Brain, DecisionDendriteLearns) {
	auto n = lobe_of(1, rule({10}), 0, 0, 0); // keeps its state, to hold it at 100
	n.neurons[0].state = 100;
	n.neurons[0].dendrites[0] = {Dendrite{0, 0, 0, 0, 0, 0, 3}};
	n.control[13] = 100; // Reward
	n.control[SUSCEPTIBILITY_CODE] = 48;
	n.control[STW_CODE] = 80;
	n.control[LTW_PERIOD] = 128;
	n.control[GAIN_PERIOD] = 3;
	n.control[LOSS_PERIOD] = 5;
	n.types[0].susceptibility = rule({16, 30, 10, 30, 18, 39, 4, 3});
	n.types[0].boost = rule({5});
	n.types[0].gain = rule({18, 30, 5, 30, 19});
	n.types[0].loss = rule({7, 30, 2});
	auto b = sources_then_neuron({200}, std::move(n));
	struct Row {
		int susceptibility, stw, ltw, strength;
	};
	const std::array<Row, 8> expected{{{63, 24, 1, 3}, {111, 44, 1, 3}, {147, 58, 1, 3}, {174, 68, 1, 58}, {194, 76, 1, 58}, {209, 82, 1, 58}, {220, 86, 1, 82}, {228, 87, 1, 82}}};
	for (const auto& row : expected) {
		b.step_lobe(b.lobes[1]);
		b.steps++;
		const auto& d = b.lobes[1].neurons[0].dendrites[0][0];
		EXPECT_EQ(d.susceptibility, row.susceptibility) << b.steps;
		EXPECT_EQ(d.stw, row.stw) << b.steps;
		EXPECT_EQ(d.ltw, row.ltw) << b.steps;
		EXPECT_EQ(d.strength, row.strength) << b.steps;
	}
}

TEST(C2Brain, NoLearningWhileFrozen) { // C2-FIX-196
	auto n = lobe_of(1, rule({10}), 0, 0, 0);
	n.neurons[0].state = 100;
	n.neurons[0].dendrites[0] = {Dendrite{0, 0, 0, 0, 0, 0, 3}};
	n.control[13] = 100;
	n.control[SUSCEPTIBILITY_CODE] = 48;
	n.control[STW_CODE] = 80;
	n.control[GAIN_PERIOD] = 3;
	n.control[LOSS_PERIOD] = 5;
	n.types[0].susceptibility = rule({16, 30, 10, 30, 18, 39, 4, 3});
	n.types[0].boost = rule({5});
	n.types[0].gain = rule({18, 30, 5, 30, 19});
	n.types[0].loss = rule({7, 30, 2});
	auto b = sources_then_neuron({200}, std::move(n));
	b.learning = false;
	for (b.steps = 0; b.steps < 8; ++b.steps) {
		b.step_lobe(b.lobes[1]);
	}
	const auto& d = b.lobes[1].neurons[0].dendrites[0][0];
	EXPECT_EQ(d.susceptibility, 0);
	EXPECT_EQ(d.stw, 0);
	EXPECT_EQ(d.strength, 3);
	EXPECT_EQ(b.lobes[1].neurons[0].state, 100); // the neuron itself still steps
	b.learning = true;
	b.step_lobe(b.lobes[1]);
	EXPECT_GT(d.susceptibility, 0); // and learns again once conscious
}

TEST(C2Brain, PerNeuronForgetting) { // F-X1
	auto n = lobe_of(3, rule({10}), 0, 0, 0);
	const auto with_free = [](size_t count) {
		std::vector<Dendrite> list(count, Dendrite{});
		list.push_back(Dendrite{0, 0, 0, 0, 0, 0, 200});
		return list;
	};
	n.neurons[0].dendrites[0] = with_free(17);
	n.neurons[1].dendrites[0] = with_free(18);
	n.neurons[2].dendrites[0] = with_free(40);
	n.actions = true;
	n.control[LOSS_PERIOD] = 5;
	n.control[15] = 255; // the lobe's forgetting signal, on
	n.types[0].loss = rule({7, 30, 2});
	auto b = sources_then_neuron({0}, std::move(n));
	const auto run = [&b](bool corrected) {
		per_neuron_forgetting = corrected;
		for (auto& neuron : b.lobes[1].neurons) {
			neuron.dendrites[0].back().strength = 200;
		}
		for (b.steps = 1; b.steps <= 100; ++b.steps) {
			b.step_lobe(b.lobes[1]);
		}
		per_neuron_forgetting = false;
	};
	run(false);
	for (const auto& neuron : b.lobes[1].neurons) {
		EXPECT_EQ(neuron.dendrites[0].back().strength, 180);
	}
	run(true);
	EXPECT_EQ(b.lobes[1].neurons[0].dendrites[0].back().strength, 180);
	EXPECT_EQ(b.lobes[1].neurons[1].dendrites[0].back().strength, 200);
	EXPECT_EQ(b.lobes[1].neurons[2].dendrites[0].back().strength, 200);
}

TEST(C2Chemistry, GameteRule) { // C2-REPRO-007, 18 F1
	EXPECT_TRUE(C2Chemistry::holds_gamete(false, 161));
	EXPECT_FALSE(C2Chemistry::holds_gamete(false, 160));
	EXPECT_TRUE(C2Chemistry::holds_gamete(true, 80));
	EXPECT_FALSE(C2Chemistry::holds_gamete(true, 79));
}

TEST(C2Brain, PerceptionCopy) { // F7
	Brain b;
	b.lobes.push_back(lobe_of(6, rule({9}), 0, 0, 0));
	b.lobes[0].neurons[3].output = 200;
	b.lobes[0].neurons[5].output = 77;
	b.lobes.push_back(lobe_of(2, rule({10}), 0, 0, 0));
	b.lobes[1].perception = 2;
	b.lobes[1].neurons[0].state = 10;
	b.lobes[1].neurons[1].state = 20;
	b.lobes.push_back(lobe_of(3, rule({10}), 0, 0, 0));
	b.lobes[2].perception = 1;
	b.lobes[2].neurons[0].state = 30;
	b.lobes[2].neurons[2].state = 50;
	b.build_order();
	b.step();
	std::vector<int> states;
	for (const auto& n : b.lobes[0].neurons) {
		states.push_back(n.state);
	}
	EXPECT_EQ(states, (std::vector<int>{10, 20, 30, 200, 50, 77}));
}

static C2Genetics::Genome shipped(const char* name) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "Genetics" / name)) {
		return {};
	}
	FileReader in(std::filesystem::path(folder) / "Genetics" / name);
	return C2Genetics::parse(in.read_to_end());
}

TEST(C2Brain, ShippedNornBrain) { // C2-BRAIN-006, F9
	const auto norn = shipped("norn.gen");
	if (norn.empty()) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	Brain b;
	b.build(norn, 1);
	ASSERT_EQ(b.lobes.size(), 10u);
	std::vector<size_t> sizes;
	for (const auto& l : b.lobes) {
		sizes.push_back(l.neurons.size());
	}
	EXPECT_EQ(sizes, (std::vector<size_t>{112, 18, 40, 16, 40, 32, 16, 40, 640, 16}));
	EXPECT_EQ(b.order, (std::vector<size_t>{1, 2, 3, 4, 5, 9, 0, 7, 6, 8}));
	const auto& decision = b.lobes[6];
	for (size_t i = 0; i < 16; ++i) {
		EXPECT_EQ(decision.neurons[i].dendrites[0].size(), 128u);
		EXPECT_EQ(decision.neurons[i].dendrites[0][0].source, 40 * i);
	}
	int ones = 0, threes = 0;
	for (const auto& n : b.lobes[8].neurons) {
		const auto count = n.dendrites[0].size();
		EXPECT_TRUE(count == 1 || count == 3);
		(count == 1 ? ones : threes)++;
	}
	EXPECT_GT(ones, threes); // about 2 to 1
}

// A newborn Norn with no food, resting in air (C2-META-026, 13-METABOLISM-AND-LIFE.md F7): the
// spec's are from a simulation, so a close match is what's asked, and an exact one isn't
TEST(C2Chemistry, BodySavesWhole) {
	if (!std::getenv("OPENC2_GAME_DATA")) {
		GTEST_SKIP();
	}
	const auto genome = shipped("norn.gen");
	C2Chemistry::Body lived;
	lived.express(genome, 2, 0);
	for (int i = 0; i < 2000; ++i) {
		if (i % 2) {
			lived.brain_step();
		}
		lived.pass();
	}
	C2Save::Writer saved;
	lived.save(saved);

	C2Chemistry::Body back;
	back.mind.build(genome, 2);
	C2Save::Reader reader(saved.bytes.data(), saved.bytes.size());
	back.restore(reader);
	EXPECT_EQ(reader.at, reader.end);
	C2Save::Writer again;
	back.save(again);
	EXPECT_EQ(saved.bytes, again.bytes);

	// and it goes on as the original does
	for (int i = 0; i < 200; ++i) {
		lived.pass();
		back.pass();
	}
	EXPECT_EQ(lived.chemicals, back.chemicals);

	C2Save::Reader short_one(saved.bytes.data(), saved.bytes.size() / 2);
	C2Chemistry::Body broken;
	broken.mind.build(genome, 2);
	EXPECT_THROW(broken.restore(short_one), Exception);
}

TEST(C2Chemistry, Injury) { // 12 fixtures 1, 2
	C2Chemistry::Body body;
	body.brain.full_life = body.brain.current_life = 1000000.f;
	body.injure(0, 150);
	EXPECT_EQ(static_cast<int32_t>(body.brain.current_life), 1000000 - 58823);
	EXPECT_EQ(body.chemicals[31], 14);
	body.chemicals[31] = 0;
	body.injure(0, 10);
	EXPECT_EQ(static_cast<int32_t>(body.brain.current_life), 1000000 - 58823 - 3921);
	EXPECT_EQ(body.chemicals[31], 0);
}

TEST(C2Chemistry, BacteriumStep) { // 12 fixtures 3 to 6
	C2Chemistry::Body body;
	auto& b = body.bacterium;
	b = {1, 248, 180, 80, {235, 234, 0, 0}};
	body.chemicals[240] = 50;
	body.bacterium_step();
	EXPECT_EQ(b.state, 2);
	EXPECT_EQ(body.chemicals[248], 80);
	EXPECT_EQ(body.chemicals[235], 30);
	EXPECT_EQ(body.chemicals[234], 30);

	C2Chemistry::Body cleared;
	cleared.bacterium = {1, 248, 180, 80, {235, 234, 0, 0}};
	cleared.chemicals[240] = 181;
	cleared.bacterium_step();
	EXPECT_EQ(cleared.bacterium.state, 0);
	EXPECT_EQ(cleared.chemicals[248], 0);

	C2Chemistry::Body between;
	between.bacterium = {1, 248, 180, 80, {0, 0, 0, 0}};
	between.chemicals[240] = 100;
	between.bacterium_step();
	EXPECT_EQ(between.bacterium.state, 1);
	EXPECT_EQ(between.chemicals[248], 80);

	C2Chemistry::Body capped;
	capped.bacterium = {2, 248, 180, 80, {236, 0, 0, 0}};
	capped.chemicals[248] = 200;
	capped.chemicals[236] = 250;
	capped.bacterium_step();
	EXPECT_EQ(capped.chemicals[248], 255);
	EXPECT_EQ(capped.chemicals[236], 255);
}

TEST(C2Chemistry, BacteriumMutation) { // 12 fixture 7
	int none = 0, antigen = 0, clearing = 0, first_sight = 0, toxin = 0;
	for (int r = 0; r <= 100; ++r) {
		const C2Chemistry::Bacterium start{2, 0, 200, 50, {100, 100, 100, 100}};
		const auto b = C2Chemistry::mutated(start, r);
		EXPECT_EQ(b.state, 1);
		if (r <= 50) {
			none += b.antigen == 0 && b.clearing == 200 && b.first_sight == 50 && b.toxins == start.toxins;
		} else if (r <= 60) {
			antigen += b.antigen >= 248;
		} else if (r <= 70) {
			clearing += b.clearing >= 190 && b.clearing <= 210;
		} else if (r <= 80) {
			first_sight += b.first_sight >= 40 && b.first_sight <= 60;
		} else {
			// C2-FIX-277: one slot replaced, by 0 (none) or a toxin 234 to 239, never 1 to 5
			toxin += std::count_if(b.toxins.begin(), b.toxins.end(), [](uint8_t t) { return t == 0 || (t >= 234 && t <= 239); }) == 1 && std::count(b.toxins.begin(), b.toxins.end(), 100) >= 3;
		}
	}
	EXPECT_EQ(none, 51);
	EXPECT_EQ(antigen, 10);
	EXPECT_EQ(clearing, 10);
	EXPECT_EQ(first_sight, 10);
	EXPECT_EQ(toxin, 20);
}

TEST(C2Brain, TwoCellInstincts) { // 29 F-X3
	if (!std::getenv("OPENC2_GAME_DATA")) {
		GTEST_SKIP();
	}
	const auto genome = shipped("norn.gen");
	const auto installed = [&genome](bool corrected) {
		Brain b;
		b.build(genome, 1);
		two_cell_instincts = corrected;
		const auto before = b.lobes[DECISION].neurons[12].dendrites[0];
		b.install_instinct({1, 2, 2, 6, 0, 0}, 12, false, 255); // hunger and food: eat
		two_cell_instincts = false;
		const auto& after = b.lobes[DECISION].neurons[12].dendrites[0];
		size_t changed = 0;
		for (size_t i = 0; i < after.size(); ++i) {
			changed += after[i].strength != before[i].strength || after[i].source != before[i].source;
		}
		int32_t concept_live = -1;
		for (const auto& d : after) {
			if (d.strength == 255) {
				const auto& n = b.lobes[CONCEPT].neurons[d.source].dendrites[0];
				concept_live = static_cast<int32_t>(std::count_if(n.begin(), n.end(), [](const Dendrite& x) { return x.strength == 255; }));
				EXPECT_GE(n.size(), 2u);
			}
		}
		return std::pair{changed, concept_live};
	};
	EXPECT_EQ(installed(false).first, 0u); // nothing installs (C2-LEARN-016)
	const auto [changed, live] = installed(true);
	EXPECT_EQ(changed, 1u);
	EXPECT_EQ(live, 2); // two cells joined, any third dendrite left dead
}

static int32_t tick_of_death(const C2Genetics::Genome& genome, int32_t sex, int32_t adipose, int32_t* faint = nullptr) {
	C2Chemistry::Body body;
	body.express(genome, sex, 0);
	body.senses[0] = 255;
	body.senses[9] = 224; // air
	if (adipose >= 0) {
		body.chemicals[75] = static_cast<uint8_t>(adipose);
	}
	for (int32_t pass = 0; pass < 60000; ++pass) {
		if (body.passes % 2 == 1) {
			body.brain_step();
		}
		body.pass();
		if (faint && *faint < 0 && !body.conscious) {
			*faint = pass * 2;
		}
		if (body.die) {
			return pass * 2;
		}
	}
	return -1;
}

TEST(C2Brain, ShippedNornStarves) {
	const auto norn = shipped("norn.gen");
	if (norn.empty()) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	int32_t faint = -1;
	const int32_t female = tick_of_death(norn, 2, -1, &faint), male = tick_of_death(norn, 1, -1);
	const int32_t thin = tick_of_death(norn, 2, 0), fat = tick_of_death(norn, 2, 255);
	fmt::print("Starving Norn: female dies {} (spec 14753), faints {} (12946), male {} (15017), no fat {} (3201), all fat {} (48713)\n", female, faint, male, thin, fat);
	// about 12% long so far, before room senses are wired in, except the no-fat case
	EXPECT_NEAR(female, 14753, 14753 * 0.15);
	EXPECT_NEAR(faint, 12946, 12946 * 0.15);
	EXPECT_NEAR(male, 15017, 15017 * 0.15);
	EXPECT_NEAR(thin, 3201, 3201 * 0.05);
	EXPECT_NEAR(fat, 48713, 48713 * 0.15);
}

// C2-FIX-277: a threshold step is clamped, not wrapped
TEST(C2Chemistry, BacteriumThresholdClamped) {
	for (int n = 0; n < 200; ++n) {
		const auto b = C2Chemistry::mutated(C2Chemistry::Bacterium{2, 250, 255, 0, {234, 235, 236, 237}}, 65);
		EXPECT_GE(b.clearing, 245);
		const auto c = C2Chemistry::mutated(C2Chemistry::Bacterium{2, 250, 255, 0, {234, 235, 236, 237}}, 75);
		EXPECT_LE(c.first_sight, 10);
	}
}

// C2-FIX-183 and 185: the switch stops a product at 255; off it wraps as the original does
TEST(C2Chemistry, ProductCap) {
	for (bool cap : {false, true}) {
		C2Chemistry::cap_products = cap;
		C2Chemistry::Body b;
		b.organs.resize(1);
		b.organs[0].add_reaction({1, 96, 1, 0, 5, 95, 1, 0, 24});
		b.chemicals[96] = 255;
		b.run_chemistry(b.organs[0], 0);
		EXPECT_EQ(b.chemicals[95], cap ? 255 : 169);
	}
	C2Chemistry::cap_products = false;
}

// C2-FIX-186: a reaction rate of 128 or more acts when the whole work count says so
TEST(C2Chemistry, SlowReactionActs) {
	C2Chemistry::Body b;
	b.organs.resize(1);
	b.organs[0].add_reaction({1, 10, 1, 0, 1, 11, 1, 0, 128}); // class 16: every 512th work
	b.chemicals[10] = 100;
	b.run_chemistry(b.organs[0], 255);
	EXPECT_EQ(b.chemicals[11], 0);
	b.run_chemistry(b.organs[0], 511);
	EXPECT_GT(b.chemicals[11], 0);
}

// C2-FIX-169: an instinct in a brain with only eight lobes is ignored
TEST(C2Brain, InstinctWithoutConceptLobe) {
	Brain brain;
	brain.lobes.resize(8);
	for (auto& l : brain.lobes) {
		l.neurons.resize(4);
	}
	brain.install_instinct({1, 0, 0, 0, 0, 0}, 0, false, 100);
	SUCCEED();
}

// C2-FIX-126 and 268: bad dendrites of a saved brain are dropped, the creature is kept
TEST(C2Brain, RestoreDropsBadDendrites) {
	const auto make = [] {
		Brain brain;
		brain.lobes.resize(2);
		for (auto& l : brain.lobes) {
			l.neurons.resize(4);
			l.types[0].source_lobe = 1;
			l.types[1].source_lobe = 1;
		}
		brain.lobes[0].neurons[0].dendrites[0] = {Dendrite{2, 0, 0, 0, 50, 50, 50}, Dendrite{3, 0, 0, 0, 50, 50, 50}};
		return brain;
	};
	Brain saved = make();
	saved.lobes[0].neurons[0].dendrites[0][1].source = 900; // source beyond its lobe
	C2Save::Writer w;
	saved.save(w); // writes the bad one as dead
	{
		Brain fresh = make();
		C2Save::Reader r(w.bytes.data(), w.bytes.size());
		fresh.restore(r);
		const auto& list = fresh.lobes[0].neurons[0].dendrites[0];
		EXPECT_EQ(list[0].strength, 50);
		EXPECT_EQ(list[1].strength, 0);
	}
	{ // a damaged record with the bad source in it, and one that doesn't fit the genome
		C2Save::Writer good;
		make().save(good);
		Brain fresh = make();
		fresh.lobes[0].neurons.resize(5); // a different genome: the file has 4
		C2Save::Reader r(good.bytes.data(), good.bytes.size());
		fresh.restore(r);
		EXPECT_EQ(fresh.lobes[0].neurons.size(), 5u); // kept as built
		EXPECT_EQ(r.at, r.end); // and the rest of the record is still in step
	}
}

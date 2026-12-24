#include "C2Chemistry.h"

#include "common/io/FileReader.h"

#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>

using namespace C2Chemistry;

// Clean Specs/Creatures 2/10-BIOCHEMISTRY.md section 16 and 11-ORGANS.md section 15
TEST(C2Chemistry, Decay) {
	EXPECT_TRUE(decay_acts(56, 0));
	EXPECT_EQ(decayed(200, 56), 194); // F-D4
	EXPECT_EQ(decayed(40, 56), 38);
	EXPECT_EQ(decayed(39, 56), 38);
	EXPECT_EQ(decayed(1, 56), 0);
	EXPECT_EQ(decayed(41, 56), 39); // F-D5
	EXPECT_EQ(decayed(123, 0), 0);  // F-D3
	EXPECT_FALSE(decay_acts(248, 16777214)); // F-D1
	EXPECT_TRUE(decay_acts(248, 16777215));  // F-D2
	EXPECT_EQ(decayed(255, 248), 254);
	EXPECT_TRUE(decay_acts(144, 2047)); // F-L0
	EXPECT_FALSE(decay_acts(144, 2046));
	EXPECT_EQ(decayed(255, 144), 248);
	EXPECT_EQ(decayed(255, 24), 170); // C2-CHEM-025
	EXPECT_EQ(decayed(255, 8), 50);
}

static Body with_reaction(Reaction r) {
	Body body;
	body.organs.resize(1);
	body.organs[0].add_reaction(r);
	return body;
}

TEST(C2Chemistry, Reactions) {
	{ // F-R1
		auto b = with_reaction({1, 53, 1, 0, 1, 54, 1, 58, 16});
		b.chemicals[53] = 100;
		for (int expected : {44, 19, 8, 3, 1, 0, 0, 0}) {
			b.run_chemistry(b.organs[0], 0);
			EXPECT_EQ(b.chemicals[53], expected);
		}
		EXPECT_EQ(b.chemicals[54], 100);
		EXPECT_EQ(b.chemicals[58], 100);
	}
	{ // F-R2
		auto b = with_reaction({1, 52, 1, 53, 1, 0, 1, 0, 0});
		b.chemicals[52] = 30;
		b.chemicals[53] = 50;
		b.run_chemistry(b.organs[0], 0);
		EXPECT_EQ(b.chemicals[52], 0);
		EXPECT_EQ(b.chemicals[53], 20);
	}
	{ // F-R3, F-R4
		auto b = with_reaction({1, 0, 1, 0, 1, 12, 1, 0, 56});
		b.run_chemistry(b.organs[0], 0);
		EXPECT_EQ(b.chemicals[12], 7);
		auto c = with_reaction({1, 0, 1, 0, 16, 12, 1, 0, 0});
		c.run_chemistry(c.organs[0], 0);
		EXPECT_EQ(c.chemicals[12], 240);
	}
	{ // F-R5
		auto b = with_reaction({1, 10, 1, 11, 2, 10, 1, 0, 0});
		b.chemicals[10] = 50;
		b.chemicals[11] = 30;
		b.run_chemistry(b.organs[0], 0);
		EXPECT_EQ(b.chemicals[10], 80);
		EXPECT_EQ(b.chemicals[11], 0);
	}
	{ // F-R6
		auto b = with_reaction({1, 96, 1, 0, 5, 95, 1, 0, 24});
		b.chemicals[96] = 255;
		const std::array<std::pair<int, int>, 3> expected{{{170, 169}, {113, 198}, {75, 255}}};
		for (auto [air, oxygen] : expected) {
			b.run_chemistry(b.organs[0], 0);
			EXPECT_EQ(b.chemicals[96], air);
			EXPECT_EQ(b.chemicals[95], oxygen);
		}
		for (auto [air, oxygen] : {std::pair{153, 255}, std::pair{154, 4}}) { // F-R6b
			auto c = with_reaction({1, 96, 1, 0, 5, 95, 1, 0, 24});
			c.chemicals[96] = static_cast<uint8_t>(air);
			c.run_chemistry(c.organs[0], 0);
			EXPECT_EQ(c.chemicals[95], oxygen);
		}
	}
}

static int emitted(Emitter e, uint8_t source, uint32_t counter = 0) {
	Body b;
	b.organs.resize(1);
	b.organs[0].add_emitter(e);
	b.general[0] = source;
	b.run_chemistry(b.organs[0], counter);
	return b.chemicals[e.chemical];
}

TEST(C2Chemistry, Emitters) {
	const Emitter analog{KIND_CREATURE, 1, 0, 40, 20, 1, 64, 0};
	EXPECT_EQ(emitted(analog, 100), 20); // F-E1
	Emitter digital = analog;
	digital.flags = 2;
	EXPECT_EQ(emitted(digital, 100), 64); // F-E2
	EXPECT_EQ(emitted(analog, 20), 0);    // F-E3
	Emitter inverted{KIND_CREATURE, 1, 0, 40, 0, 1, 64, 4};
	EXPECT_EQ(emitted(inverted, 0), 63); // C2-CHEM-042
	EXPECT_EQ(emitted(inverted, 255), 0);
	Emitter slow = analog;
	slow.rate = 25;
	EXPECT_EQ(emitted(slow, 100, 25), 20);
	EXPECT_EQ(emitted(slow, 100, 24), 0);
	EXPECT_EQ(emitted(slow, 100, 0), 20);
}

static int locus_after(std::vector<std::pair<Receptor, int>> receptors) {
	Body b;
	b.organs.resize(1);
	uint8_t chemical = 40;
	for (auto [r, level] : receptors) {
		r.kind = KIND_CREATURE;
		r.tissue = 1;
		r.locus = 0;
		r.chemical = chemical;
		b.chemicals[chemical++] = static_cast<uint8_t>(level);
		b.organs[0].add_receptor(r);
	}
	b.run_chemistry(b.organs[0], 0);
	return b.general[0];
}

TEST(C2Chemistry, Receptors) { // C2-CHEM-052
	const auto r = [](int threshold, int nominal, int gain, int flags) {
		return Receptor{0, 0, 0, 0, static_cast<uint8_t>(threshold), static_cast<uint8_t>(nominal), static_cast<uint8_t>(gain), static_cast<uint8_t>(flags)};
	};
	EXPECT_EQ(locus_after({{r(20, 0, 64, 0), 100}}), 20);
	EXPECT_EQ(locus_after({{r(20, 0, 64, 2), 100}}), 64);
	EXPECT_EQ(locus_after({{r(20, 50, 64, 0), 10}}), 50);
	EXPECT_EQ(locus_after({{r(20, 200, 64, 1), 100}}), 180);
	EXPECT_EQ(locus_after({{r(0, 10, 255, 1), 200}}), 0);
	EXPECT_EQ(locus_after({{r(20, 0, 64, 0), 100}, {r(20, 0, 64, 0), 0}}), 10);
	EXPECT_EQ(locus_after({{r(0, 100, 64, 0), 80}, {r(20, 100, 128, 1), 84}}), 88);
	EXPECT_EQ(locus_after({{r(20, 10, 0, 0), 0}, {r(20, 31, 0, 0), 0}}), 20);
	EXPECT_EQ(locus_after({{r(0, 250, 255, 0), 255}}), 255);
	// the life-stage trigger (F-L2)
	EXPECT_EQ(locus_after({{r(229, 119, 255, 3), 230}}), 0);
	EXPECT_EQ(locus_after({{r(229, 119, 255, 3), 229}}), 119);
}

TEST(C2Chemistry, OrganClock) { // C2-ORGAN-006
	Body b;
	b.chemicals[ATP] = 255;
	b.organs.resize(1);
	auto& o = b.organs[0];
	o.clock_rate = 128;
	o.clock_count = 52;
	o.cost = 0;
	std::vector<uint32_t> worked;
	for (uint32_t pass = 1; pass <= 6; ++pass) {
		const auto before = o.work_count;
		b.pass();
		if (o.work_count != before) {
			worked.push_back(pass);
		}
	}
	EXPECT_EQ(worked, (std::vector<uint32_t>{2, 4, 6}));
}

TEST(C2Chemistry, OrganEnergyAndDamage) { // C2-ORGAN-009 to 012
	Body b;
	b.organs.resize(1);
	auto& o = b.organs[0];
	o.cost = 3;
	o.unpaid_damage = 62745;
	b.chemicals[ATP] = 3;
	b.work(o);
	EXPECT_TRUE(o.paid);
	EXPECT_EQ(b.chemicals[ATP], 0);
	EXPECT_EQ(b.chemicals[ADP], 3);
	const float before = o.current_life;
	b.work(o);
	EXPECT_FALSE(o.paid);
	EXPECT_NEAR(before - o.current_life, 62745, 1);
	EXPECT_EQ(o.work_count, 2u);
	// a hit of 6,274 on a full organ: life byte 253, Injury Increase up by 1
	Body c;
	c.organs.resize(1);
	c.damage(c.organs[0], 6274);
	EXPECT_EQ(c.organs[0].life_byte, 253);
	EXPECT_EQ(c.chemicals[INJURY_INCREASE], 1);
}

// A newborn Norn from the shipped genome: its organs and starting chemistry
TEST(C2Chemistry, ShippedNorn) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "Genetics/norn.gen")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	FileReader in(std::filesystem::path(folder) / "Genetics/norn.gen");
	const auto norn = C2Genetics::parse(in.read_to_end());
	Body female, male;
	female.express(norn, 2, 0);
	male.express(norn, 1, 0);
	EXPECT_EQ(female.organs.size(), 21u); // C2-ORGAN-001
	EXPECT_EQ(male.organs.size(), 20u);
	EXPECT_EQ(female.organs[1].cost, 9);  // Drive support, before its later genes
	EXPECT_EQ(female.chemicals[LIFE], 255);
	EXPECT_EQ(female.half_lives[LIFE], 144);
	EXPECT_EQ(female.half_lives[1], 56);
	// Life at its applications: the stage trigger at Life 229, first after 4 (F-L1)
	Body b;
	b.express(norn, 1, 0);
	int applications = 0;
	uint8_t life = 255;
	while (life > 229) {
		life = decayed(life, 144);
		applications++;
	}
	EXPECT_EQ(applications, 4);
}

namespace {
// A creature's life without food, as the engine runs it: a pass every second tick, the brain
// before every second pass, stages as they come (C2-EXPR-002); the tick of its death
int32_t starve(const C2Genetics::Genome& g, int32_t sex, int32_t temperature, uint8_t ground, int32_t* stage_out = nullptr, Body* out = nullptr) {
	Body b;
	b.express(g, sex, 0);
	b.senses[0] = 255;
	b.senses[2] = static_cast<uint8_t>(std::max(0, 255 - 2 * temperature));
	b.senses[3] = static_cast<uint8_t>(std::max(0, 2 * temperature - 255));
	b.senses[4] = 127;
	b.senses[9] = ground;
	int32_t age = 0;
	for (int32_t tick = 0; tick < 200000; tick += 2) {
		if (b.passes % 2 == 1) {
			b.brain_step();
		}
		b.pass();
		if (age < 7 && b.stage_triggers[static_cast<size_t>(age)] > 0) {
			++age;
			if (age < 7) {
				b.express(g, sex, age);
			}
		}
		if (b.die || age >= 7) {
			if (stage_out) *stage_out = age;
			if (out) *out = b;
			return tick;
		}
	}
	return -1;
}
} // namespace

// C2-META-026: how long an unfed newborn lasts in an ordinary room (resting, in air). The Ettin
// never starves: it reaches old age first, at tick 48,137 (C2-ETTIN-010); the Grendel starves at
// 66,745; the Norn at 14,753 to 15,017 (the spec's figures come from a model, so the Norn's are
// held to 15 percent). In water there's no Air and all three die within a few thousand ticks.
TEST(C2Chemistry, Starvation) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "Genetics/ettn.gen")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	auto genome = [&](const char* name) {
		FileReader in(std::filesystem::path(folder) / "Genetics" / (std::string(name) + ".gen"));
		return C2Genetics::parse(in.read_to_end());
	};
	const auto ettin = genome("ettn"), grendel = genome("gren"), norn = genome("norn");
	for (int temperature : {40, 127, 180}) {
		int stage = 0;
		EXPECT_NEAR(starve(ettin, 1, temperature, 190, &stage), 48137, 480);
		EXPECT_EQ(stage, 7); // old age
		EXPECT_NEAR(starve(grendel, 1, temperature, 190), 66745, 670);
		EXPECT_NEAR(starve(norn, 2, temperature, 190), 14753, 2200);
	}
	EXPECT_LT(starve(norn, 2, 127, 0), 4000); // under water
	EXPECT_LT(starve(ettin, 1, 127, 0), 4000);
}

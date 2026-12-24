#include "C2Chemistry.h"
#include "C2Cob.h"
#include "C2Fixes.h"
#include "C2OrganNames.h"
#include "C2ScriptFixes.h"

#include "GameText.h"
#include "common/io/FileReader.h"
#include "common/io/SpanReader.h"
#include "fileformats/sfc/SFCFileV2.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fmt/core.h>
#include <gtest/gtest.h>
#include <set>
#include <sstream>

namespace {

using C2ScriptFixes::patch;
using C2ScriptFixes::patch_install;

class C2ScriptFixesTest : public ::testing::Test {
  protected:
	void SetUp() override {
		C2Fixes::choose(C2Fixes::ORIGINAL);
	}
	void TearDown() override {
		C2Fixes::choose(C2Fixes::ORIGINAL);
	}
};

TEST_F(C2ScriptFixesTest, DrinksLowerThirstOnlyWhenTheRuleIsOn) {
	const std::string berry = "snde bery,stim writ from 0 255 0 0 158 200 73 50 37 50 97 100,kill ownr,endm";
	EXPECT_EQ(patch(2, 25, 10, 12, berry), berry);
	C2Fixes::choose(C2Fixes::IMPROVED);
	const auto fixed = patch(2, 25, 10, 12, berry);
	EXPECT_NE(fixed.find("stim writ from 0 255 0 0 50 100"), std::string::npos);
	EXPECT_EQ(patch(2, 25, 10, 12, fixed), fixed); // twice changes nothing more
	// another class is left alone
	EXPECT_EQ(patch(2, 25, 99, 12, berry), berry);
}

TEST_F(C2ScriptFixesTest, ShovePushesInsteadOfSpeaking) { // C2-FIX-217, always on
	const std::string stock = "touc,doif var0 gt var1,stm# writ _it_ 10,setv vely -20,wait 1,setv velx -50,else,stm# writ _it_ 11,setv vely -20,wait 1,setv velx 50,endi,endm";
	const auto fixed = patch(4, 0, 0, 19, stock);
	EXPECT_EQ(fixed, "touc,doif var0 gt var1,mesg writ _it_ 10,setv vely -20,wait 1,setv velx -50,else,mesg writ _it_ 11,setv vely -20,wait 1,setv velx 50,endi,endm");
	EXPECT_EQ(patch(4, 0, 0, 19, fixed), fixed);
	EXPECT_EQ(patch(4, 0, 0, 18, stock), stock); // another event is left alone
}

// The express-need, retreat, nut and other corrections that work on passages of the original
// scripts are checked on the player's copy: ShippedScriptsAreCorrected, below.

TEST_F(C2ScriptFixesTest, SlinkyAndCheese) {
	const std::string slinky = "base 16,anim [01234567],over,base 25,anim [012],over";
	const std::string cheese = "sndl cmac,stim writ from 20 10 40 37 30 0 0 0 0 0 0 0,etch 2 1 23";
	C2Fixes::choose(C2Fixes::IMPROVED);
	EXPECT_EQ(patch(2, 13, 9, 9, slinky), "base 16,anim [01234567],over,base 24,anim [012],over");
	EXPECT_EQ(patch(2, 8, 1, 0, cheese), cheese); // off, even in Improved, until tested
	C2Fixes::set(C2Fixes::CHEESE_STIMULUS, true);
	EXPECT_EQ(patch(2, 8, 1, 1, cheese), "sndl cmac,stim writ from 20 10 40 0 37 30 0 0 0 0 0 0,etch 2 1 23");
}

TEST_F(C2ScriptFixesTest, AlwaysOnCorrectionsNeedNoRule) {
	// the frog's bubbles, with every rule off
	EXPECT_EQ(patch(2, 20, 16, 9, "dbgm [cc gb],bble [obs0] 5 0 1,setv ov00 1"), "dbgm [cc gb],setv ov00 1");
}

TEST_F(C2ScriptFixesTest, InstallsAreCountedFirst) {
	const std::string scorpion = "inst,sys: wtop,new: simp scor 32 0 6000 0,setv cls2 2 19 10,sys: camt";
	EXPECT_EQ(patch_install(scorpion), "inst,doif totl 2 19 10 eq 0,sys: wtop,new: simp scor 32 0 6000 0,setv cls2 2 19 10,sys: camt,endi");
	const std::string puffer = "inst,sys: wtop,new: simp blnk 1 0 0 0,setv cls2 2 1 60,setv attr 16,mvto 0 0,setv var9 targ,setv var0 686,reps 2,new: simp pfsh 38 0 6000 0,setv ov05 var9,repe,sys: camt";
	const auto fixed = patch_install(puffer);
	EXPECT_EQ(fixed.find("blnk"), fixed.find("reps 2,new: simp blnk") + 17); // the helper is made in each round
	EXPECT_EQ(patch_install(fixed), fixed);
	// the toys' installs are checked on the player's copy (ShippedScriptsAreCorrected)
}

// ---- the corrections on the shipped scripts, from OPENC2_GAME_DATA (a Creatures 2 folder) ----
// The original scripts aren't kept in this project, so the corrections are checked on the
// player's copy: every world script and every agent file's scripts, patched with the rules off
// and with every rule on. Each changed script is listed by its fingerprint before and after;
// OPENC2_PRINT_FIX_TABLE prints the list to update this table.
namespace {
std::vector<std::string> shipped_fix_table() {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	std::vector<std::string> out;
	if (!folder) {
		return out;
	}
	const std::filesystem::path base(folder);
	struct Script {
		char source;
		int f, g, s, e;
		std::string text;
	};
	std::vector<Script> scripts;
	{
		FileReader in(base / "World.sfc");
		const auto bytes = in.read_to_end();
		SpanReader span(bytes);
		const auto world = sfc::read_sfc_v2_file(span);
		for (const auto& sc : world.scripts) {
			scripts.push_back({'w', sc.family, sc.genus, sc.species, sc.eventno, sc.text});
		}
	}
	std::vector<std::filesystem::path> cobs;
	for (const auto& entry : std::filesystem::recursive_directory_iterator(base)) {
		const auto name = entry.path().filename().string();
		if (entry.is_regular_file() && name.size() > 4 && (name.compare(name.size() - 4, 4, ".cob") == 0 || name.compare(name.size() - 4, 4, ".COB") == 0)) {
			cobs.push_back(entry.path());
		}
	}
	std::sort(cobs.begin(), cobs.end());
	for (const auto& path : cobs) {
		FileReader in(path);
		const auto bytes = in.read_to_end();
		std::vector<C2Cob::Agent> agents;
		try {
			agents = C2Cob::read_bytes(std::vector<uint8_t>(bytes.begin(), bytes.end()), path.filename().string());
		} catch (...) {
			continue;
		}
		for (const auto& agent : agents) {
			scripts.push_back({'i', 0, 0, 0, 0, agent.install});
			for (const auto& event : agent.event_scripts) {
				std::istringstream words(event);
				std::string scrp;
				int f = 0, g = 0, s = 0, e = 0;
				words >> scrp >> f >> g >> s >> e;
				const auto at = static_cast<size_t>(words.tellg());
				if (!words || at >= event.size()) {
					continue;
				}
				scripts.push_back({'c', f, g, s, e, event.substr(at + 1)});
			}
		}
	}
	std::set<std::string> seen;
	for (const int all_on : {0, 1}) {
		C2Fixes::choose(C2Fixes::ORIGINAL);
		if (all_on) {
			for (int i = 0; i < C2Fixes::FIX_COUNT; ++i) {
				C2Fixes::set(static_cast<C2Fixes::Fix>(i), true);
			}
		}
		for (const auto& sc : scripts) {
			const auto fixed = sc.source == 'i' ? patch_install(sc.text) : patch(sc.f, sc.g, sc.s, sc.e, sc.text);
			if (fixed == sc.text) {
				continue;
			}
			const auto line = fmt::format("{}{} {} {} {} {} {:016x} {} {:016x}", sc.source, all_on, sc.f, sc.g, sc.s, sc.e, GameText::fingerprint(sc.text), fixed.size(), GameText::fingerprint(fixed));
			if (seen.insert(line).second) {
				out.push_back(line);
			}
		}
	}
	C2Fixes::choose(C2Fixes::ORIGINAL);
	return out;
}
} // namespace

TEST_F(C2ScriptFixesTest, ShippedScriptsAreCorrected) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "World.sfc")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	const auto table = shipped_fix_table();
	if (std::getenv("OPENC2_PRINT_FIX_TABLE")) {
		for (const auto& line : table) {
			fmt::print("\t\t\"{}\",\n", line);
		}
	}
	const std::vector<std::string> expected = {
		"w0 2 25 1 12 a1480a7c7f87ed02 286 e3b2d48da7db8b7e",
		"w0 2 20 14 9 641264bf3e65ce46 431 288af69f5302ceec",
		"w0 2 25 6 9 7deab8e1d1cf9d8d 904 dab790551a15d5ba",
		"w0 2 25 6 12 69ca9ac061b40d09 254 de6d2ca83bb785d5",
		"w0 2 21 2 9 3efdc2ce463ff60e 988 216932222bb303e4",
		"w0 0 0 0 19 585595be816cfe03 457 34c0158ab277c3f7",
		"i0 0 0 0 0 0a41c8e6a720c1a5 480 f715bd7882df8a50",
		"c0 2 20 13 9 bdcb8db19071e834 4187 97537564e83d434d",
		"c0 2 20 17 9 17430765562305cd 2739 ed6838887c412b72",
		"i0 0 0 0 0 bcb9a123240f3c3d 1162 cd1ebf3f9494e669",
		"i0 0 0 0 0 137d5abae1aae6cf 165 1682c1cc3d140a1b",
		"c0 2 20 14 9 e02fe29ca139a394 426 476269f293d64256",
		"i0 0 0 0 0 ffd1629f489ad86d 359 855589830b100b8a",
		"c0 2 16 3 256 79ab1877d2a2edc2 322 485fa327da9f403d",
		"w1 2 7 1 6 0eac4a1d0184eef5 94 a73cf47fec9157cb",
		"w1 2 25 13 12 8f2250a55d355e74 118 468e2e6c900add3c",
		"w1 2 23 2 12 ad3cfbe473f34405 68 8b379a28d7180e6f",
		"w1 2 25 11 12 553702eb3da81033 117 2b757ea22ed98a41",
		"w1 2 25 10 12 780f972e4cdef802 120 f119cf783b7ecc99",
		"w1 2 25 1 12 a1480a7c7f87ed02 372 2d3c2ae87cfd4bf4",
		"w1 2 20 14 9 641264bf3e65ce46 431 288af69f5302ceec",
		"w1 2 15 6 9 3b221f53ee15a7d0 309 970e2ae1dbbccf0e",
		"w1 2 21 1 9 daaa12af6e4b5dcf 982 21aaee18a50de0ce",
		"w1 2 25 6 9 7deab8e1d1cf9d8d 904 dab790551a15d5ba",
		"w1 2 25 6 12 69ca9ac061b40d09 254 de6d2ca83bb785d5",
		"w1 2 18 9 9 74a8dea87c728423 255 3c46642d42d8ddfd",
		"w1 2 1 25 9 61ccaba134475b0e 326 a8c638061eb045e0",
		"w1 2 13 9 9 b4cc975f5e633a4d 486 90540e7c34b9864c",
		"w1 2 8 1 1 fc7fa9ae6fb13c02 106 a1638a294ec144aa",
		"w1 2 8 1 2 fc7fa9ae6fb13c02 106 a1638a294ec144aa",
		"w1 2 8 1 0 fc7fa9ae6fb13c02 106 a1638a294ec144aa",
		"w1 2 23 1 12 9b1a79677ccd12cc 112 9f6999ab1ea23dc3",
		"w1 2 21 7 9 f0ad01e299eaa286 825 4bbae5f6f3b359e5",
		"w1 2 21 2 9 3efdc2ce463ff60e 988 216932222bb303e4",
		"w1 0 0 0 19 585595be816cfe03 457 34c0158ab277c3f7",
		"w1 4 0 0 21 0d80a1198ee99961 298 478905dc9e4fc871",
		"w1 4 0 0 24 c5a7365a05354dcc 512 ac1c24969c7f9340",
		"w1 4 0 0 41 b197c48a45cbf770 239 9e8fc50af6276830",
		"w1 4 2 0 72 619833d9bfd476c5 84 5e4c23c21b0c3e53",
		"w1 4 3 0 72 7645c4bbf9c1c9c3 84 d46fc48cdf083501",
		"i1 0 0 0 0 0a41c8e6a720c1a5 480 f715bd7882df8a50",
		"c1 2 20 13 9 bdcb8db19071e834 4187 97537564e83d434d",
		"c1 2 20 17 9 17430765562305cd 2739 ed6838887c412b72",
		"i1 0 0 0 0 bcb9a123240f3c3d 1162 cd1ebf3f9494e669",
		"i1 0 0 0 0 137d5abae1aae6cf 165 1682c1cc3d140a1b",
		"c1 2 20 14 9 e02fe29ca139a394 426 476269f293d64256",
		"i1 0 0 0 0 ffd1629f489ad86d 359 855589830b100b8a",
		"c1 4 2 0 72 a7b7b1e41d360e19 79 d4086ac8ec5ec253",
		"c1 4 3 0 72 1458b3caa174d923 79 6da650f998f0eaed",
		"c1 2 16 3 256 79ab1877d2a2edc2 322 485fa327da9f403d",
	};
	EXPECT_EQ(table, expected);
}

// C2-FIX-181, 182: organ names by what the organ does
TEST(C2KitsOrganNames, PancreasByFunctionAndUterusByItsFetusReactions) {
	const auto organ_with = [](uint8_t a, uint8_t c) {
		C2Chemistry::Organ organ;
		organ.reactions.push_back({1, a, 0, 0, 1, c, 0, 0, 100});
		return organ;
	};
	EXPECT_EQ(C2Organs::name(organ_with(78, 75)), "Pancreas Beta"); // stores: insulin
	EXPECT_EQ(C2Organs::name(organ_with(75, 78)), "Pancreas Alpha");
	EXPECT_EQ(C2Organs::name(organ_with(107, 0)), "Uterus"); // uses the fetus chemical, makes nothing
	EXPECT_EQ(C2Organs::name(organ_with(50, 51)), "");
}

} // namespace

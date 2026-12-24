#include "C2Genetics.h"
#include "EngineContext.h"
#include "PathManager.h"

#include "common/io/FileReader.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include "C2Creatures.h"
#include "C2History.h"
#include "common/Exception.h"
#include <gtest/gtest.h>

using namespace C2Genetics;

// Clean Specs/Creatures 2/08-CONCEPTION-AND-EXPRESSION.md, C2-BREED-029
TEST(C2Genetics, MutationChanceTable) {
	EXPECT_EQ(mutation_share(128, 0), 14);
	EXPECT_EQ(mutation_share(128, 127), 28);
	EXPECT_EQ(mutation_share(128, 255), 3277);
	EXPECT_EQ(mutation_share(212, 127), 79);
	EXPECT_EQ(mutation_share(255, 255), 32768);
	EXPECT_EQ(mutation_share(0, 0), 7);
}

TEST(C2Genetics, MutationMaskIsNeverZero) {
	EXPECT_EQ(mutation_mask(0.0, 127), 1);
	EXPECT_EQ(mutation_mask(0.5, 0), 1);
	EXPECT_GE(mutation_mask(0.999999, 255), 250);
	EXPECT_LE(mutation_mask(0.999999, 255), 254);
}

static Genome numbered(size_t count, uint8_t flags, uint8_t weighting = 128) {
	Genome genome;
	for (size_t i = 0; i < count; ++i) {
		genome.push_back({'g', 'e', 'n', 'e', 1, static_cast<uint8_t>(i >> 8), static_cast<uint8_t>(i), 0, 0, flags, weighting, 7, 8, 9});
	}
	return genome;
}

TEST(C2Genetics, FileRoundTrip) {
	const auto genome = numbered(5, 7);
	EXPECT_EQ(parse(file_bytes(genome)), genome);
}

TEST(C2Genetics, ReadersFollowFlags) {
	Gene gene = numbered(1, 0)[0];
	EXPECT_TRUE(expressed(gene, 1));
	gene[FLAGS] = MALE_ONLY;
	EXPECT_TRUE(expressed(gene, 1));
	EXPECT_FALSE(expressed(gene, 2));
	gene[FLAGS] = FEMALE_ONLY;
	EXPECT_FALSE(expressed(gene, 1));
	gene[FLAGS] = MALE_ONLY | FEMALE_ONLY;
	EXPECT_TRUE(expressed(gene, 2));
	gene[FLAGS] = DORMANT;
	EXPECT_FALSE(expressed(gene, 1));
}

TEST(C2Genetics, CrossingKeepsOrderAndFixedGenes) {
	const auto a = numbered(300, 0), b = numbered(300, 0);
	for (int n = 0; n < 50; ++n) {
		uint32_t mutations = 0;
		const auto child = cross(a, b, {}, {}, mutations);
		EXPECT_EQ(child, a); // nothing in them can change, be doubled or be left out
		EXPECT_EQ(mutations, 0u);
	}
}

// C2-BREED-029: 787 genes on average, and 2.57 mutated bytes per script-made child
TEST(C2Genetics, ShippedNornCrossing) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "Genetics/norn.gen")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	FileReader in(std::filesystem::path(folder) / "Genetics/norn.gen");
	const auto norn = parse(in.read_to_end());
	ASSERT_EQ(norn.size(), 787u);
	double genes = 0, mutated_bytes = 0;
	constexpr int TRIALS = 2000;
	for (int n = 0; n < TRIALS; ++n) {
		uint32_t mutations = 0;
		genes += static_cast<double>(cross(norn, norn, {}, {}, mutations).size());
		mutated_bytes += mutations;
	}
	EXPECT_NEAR(genes / TRIALS, 787.0, 0.1);
	EXPECT_NEAR(mutated_bytes / TRIALS, 2.57, 0.2);
}

#include "C2Creatures.h"
#include "C2History.h"
#include "common/Exception.h"

// Clean Specs/Creatures 2/32-RENDERING.md, C2-REND-052 and F5
TEST(C2Creatures, ColourChange) {
	C2Creatures::Tint neutral;
	EXPECT_EQ(C2Creatures::tinted(0, neutral, true), 0);
	EXPECT_EQ(C2Creatures::tinted(0xFFFF, neutral, true), 0xF7DE);
	EXPECT_EQ(C2Creatures::tinted(0xF800, neutral, true), 0xF000);
	C2Creatures::Tint male{{134, 78, 166}, 143, 159}, female{{134, 78, 166}, 112, 96};
	EXPECT_EQ(C2Creatures::tinted(0xF800, male, true), 0xA809);
	EXPECT_EQ(C2Creatures::tinted(0xF800, female, true), 0x98E6);
}

#include "C2Language.h"

// Clean Specs/Creatures 2/17-LANGUAGE-AND-SOCIAL.md
TEST(C2Language, ConfidenceRule) { // C2-LANG-020
	C2Language::Word w;
	std::vector<int> seen;
	for (int i = 0; i < 5; ++i) {
		C2Language::learn(w, "food");
		seen.push_back(w.confidence);
	}
	EXPECT_EQ(seen, (std::vector<int>{60, 120, 180, 240, 255}));
	EXPECT_EQ(w.spoken, "food");
	seen.clear();
	for (int i = 0; i < 6; ++i) {
		C2Language::learn(w, "cheese");
		seen.push_back(w.confidence);
	}
	EXPECT_EQ(seen, (std::vector<int>{210, 165, 120, 75, 30, 60}));
	EXPECT_EQ(w.candidate, "cheese");
}

TEST(C2Language, Phonetic) { // C2-LANG-021
	EXPECT_EQ(C2Language::phonetic("hungry"), "hungwy");
	EXPECT_EQ(C2Language::phonetic("push"), "puth");
	EXPECT_EQ(C2Language::phonetic("drink"), "dwink");
	EXPECT_EQ(C2Language::phonetic("food"), "food");
	EXPECT_EQ(C2Language::phonetic("eat"), "eet");
}

TEST(C2Language, NeedSentence) { // C2-LANG-030
	std::array<C2Language::Word, C2Language::SLOTS> words;
	for (size_t i = 0; i < words.size(); ++i) {
		words[i].spoken = C2Language::default_word(i);
	}
	words[C2Language::SLOT_ME].spoken = "Alice";
	std::array<uint8_t, 17> drives{};
	EXPECT_EQ(C2Language::need_sentence(words, drives), "Alice yes");
	drives[2] = 100;
	EXPECT_EQ(C2Language::need_sentence(words, drives), "Alice hungry, get food");
	drives = {};
	drives[3] = 250;
	EXPECT_EQ(C2Language::need_sentence(words, drives), "Alice cold");
	drives = {};
	drives[7] = 190;
	const auto lonely = C2Language::need_sentence(words, drives);
	EXPECT_NE(lonely.find("lonely, come"), std::string::npos);
	EXPECT_NE(lonely.rfind("Alice ", 0), std::string::npos);
}

TEST(C2Language, Seeding) { // C2-EGG-041
	std::array<C2Language::Word, C2Language::SLOTS> words;
	C2Language::seed(words, 1);
	EXPECT_TRUE(words[77].candidate.empty());
	EXPECT_TRUE(words[85].candidate.empty());
	EXPECT_FALSE(words[0].candidate.empty());
	EXPECT_GE(words[0].confidence, 30);
	EXPECT_LE(words[0].confidence, 50);
}

TEST(C2Language, VoiceWorkedResults) { // C2-LANG-035
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder) {
		GTEST_SKIP();
	}
	std::ifstream in(std::filesystem::path(folder) / "male.vce", std::ios::binary);
	std::vector<uint8_t> file{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	ASSERT_GE(file.size(), 580u);
	const auto number = [&file](size_t at) {
		return static_cast<uint32_t>(file[at] | file[at + 1] << 8 | file[at + 2] << 16 | file[at + 3] << 24);
	};
	C2Language::Voice voice;
	for (size_t i = 0; i < 32; ++i) {
		voice.syllables[i].name.assign(reinterpret_cast<const char*>(&file[i * 8]), 4);
		voice.syllables[i].length = number(i * 8 + 4);
	}
	for (size_t i = 0; i < 81; ++i) {
		voice.tables[i / 27][i % 27] = number(256 + i * 4);
	}
	struct Case {
		const char* text;
		std::vector<std::pair<std::string, uint32_t>> sounds;
		uint32_t length;
	};
	const std::vector<Case> cases{
		{"hungry", {{"weh0", 0}, {"wee0", 2}, {"rah0", 4}, {"koh0", 6}}, 8},
		{"eat", {{"mah0", 0}, {"zyo0", 3}}, 6},
		{"food", {{"do_0", 0}, {"rah0", 2}, {"zyo0", 4}}, 7},
		{"come", {{"boh0", 0}, {"sei0", 2}, {"cah0", 5}}, 7},
		{"  COME ", {{"boh0", 0}, {"sei0", 2}, {"cah0", 5}}, 7},
	};
	for (const auto& c : cases) {
		uint32_t length = 0;
		const auto sounds = C2Language::voiced(voice, c.text, length);
		std::vector<std::pair<std::string, uint32_t>> got;
		for (const auto& s : sounds) {
			got.push_back({s.name, s.at});
		}
		EXPECT_EQ(got, c.sounds) << c.text;
		EXPECT_EQ(length, c.length) << c.text;
	}
	uint32_t length = 0;
	EXPECT_TRUE(C2Language::voiced(voice, "!!!", length).empty());
}

TEST(C2Hand, PushZones) { // C2-UI-052
	EXPECT_EQ(C2Creatures::push_message(0, 100, 0), 11);
	EXPECT_EQ(C2Creatures::push_message(0, 100, 36), 11);
	EXPECT_EQ(C2Creatures::push_message(0, 100, 37), -1);
	EXPECT_EQ(C2Creatures::push_message(0, 100, 61), -1);
	EXPECT_EQ(C2Creatures::push_message(0, 100, 62), 10);
	EXPECT_EQ(C2Creatures::push_message(10, 16, 15), 11);
	EXPECT_EQ(C2Creatures::push_message(10, 16, 16), -1);
}

TEST(C2History, RegisterBytes) { // 20 F1
	C2History::Register r;
	r.moniker = "7MHX";
	r.name = "Alice";
	r.mother = "2HZH";
	r.mother_name = "Eve";
	r.father = "3UWP";
	r.father_name = "Adam";
	r.birth_stamp = "12:00 Oct 26 1998";
	r.sex = 2;
	r.genus = 1;
	r.stage = 1;
	r.birth_time = 909403200;
	const auto bytes = C2History::file_bytes(r);
	EXPECT_EQ(bytes.size(), 397u);
	const std::vector<uint8_t> start{0x37, 0x4d, 0x48, 0x58, 0x05, 'A', 'l', 'i', 'c', 'e', 0x32, 0x48, 0x5a, 0x48, 0x03, 'E', 'v', 'e',
		0x33, 0x55, 0x57, 0x50, 0x04, 'A', 'd', 'a', 'm', 0x11};
	EXPECT_TRUE(std::equal(start.begin(), start.end(), bytes.begin()));
	const auto back = C2History::parse(bytes);
	EXPECT_EQ(back.moniker, "7MHX");
	EXPECT_EQ(back.father_name, "Adam");
	EXPECT_EQ(back.birthplace, "The birthplace");
	EXPECT_EQ(back.photo, -1);
	EXPECT_EQ(back.birth_time, 909403200u);
	EXPECT_EQ(C2History::file_bytes(back), bytes);
	C2History::Register empty;
	empty.name = "";
	EXPECT_EQ(C2History::file_bytes(empty).size(), 368u);
	EXPECT_THROW(C2History::parse(std::vector<uint8_t>(bytes.begin(), bytes.begin() + 100)), Exception);
}

TEST(C2History, AliveNeverBelowZero) { // 20 F6
	// the counters are kept with the world, so they need a game folder (any will do)
	const auto dir = std::filesystem::temp_directory_path() / "c2-history-alive-test";
	std::filesystem::create_directories(dir);
	g_engine_context.paths->set_main_directory(dir);
	C2History::count(C2History::ALIVE, -C2History::counter(C2History::ALIVE));
	C2History::count(C2History::ALIVE, -1);
	EXPECT_EQ(C2History::counter(C2History::ALIVE), 0);
	C2History::count(C2History::ALIVE);
	EXPECT_EQ(C2History::counter(C2History::ALIVE), 1);
	C2History::count(C2History::ALIVE, -1);
}

// C2-FIX-171 and 176: a genome with no end marker ends with the data; one stops at the first marker
TEST(C2Genetics, EndMarkers) {
	auto bytes = file_bytes(numbered(3, 0));
	const auto with_marker = parse(bytes);
	bytes.resize(bytes.size() - 4); // no marker
	EXPECT_EQ(parse(bytes), with_marker);
	auto stale = file_bytes(numbered(3, 0)); // stale genes after the marker are not read
	const auto more = file_bytes(numbered(2, 0));
	stale.insert(stale.end(), more.begin() + 4, more.end());
	EXPECT_EQ(parse(stale).size(), 3u);
}

TEST(C2Language, BabyTalkCopiesFromTheFirstLetter) { // C2-FIX-213
	C2Language::Word fresh;
	EXPECT_TRUE(C2Language::learn(fresh, "cheese"));
	EXPECT_EQ(fresh.candidate, "cheese");
	EXPECT_EQ(fresh.confidence, 60);
	EXPECT_EQ(fresh.spoken, "chee"); // not the phonetic form at once
	C2Language::Word replaced;
	replaced.candidate = "food";
	replaced.spoken = "food";
	replaced.confidence = 30;
	C2Language::learn(replaced, "cheese");
	EXPECT_EQ(replaced.spoken, "chee"); // not the old word's letter in front of the new one
	C2Language::Word shortword;
	C2Language::learn(shortword, "me");
	EXPECT_EQ(shortword.spoken, "meme"); // doubled when short
}

TEST(C2History, UnnamedParentsAreStoredEmpty) { // C2-FIX-234
	EXPECT_TRUE(C2History::is_unnamed(""));
	EXPECT_TRUE(C2History::is_unnamed("<UnNamed>"));
	EXPECT_FALSE(C2History::is_unnamed("Alice"));
	EXPECT_EQ(C2History::display_name(""), "<UnNamed>");
	EXPECT_EQ(C2History::display_name("<UnNamed>"), "<UnNamed>");
	EXPECT_EQ(C2History::display_name("Alice"), "Alice");
}

TEST(C2History, RenamedFromIsKept) { // C2-FIX-232
	const auto dir = std::filesystem::temp_directory_path() / "c2-renamed-from-test";
	std::filesystem::remove_all(dir);
	C2History::set_folder(dir);
	C2History::note_renamed("1ABC", "7MHX");
	C2History::note_renamed("1ABC", "2QQQ");
	EXPECT_EQ(C2History::renamed_from("1ABC"), (std::vector<std::string>{"7MHX", "2QQQ"}));
	EXPECT_TRUE(C2History::renamed_from("7MHX").empty());
	C2History::set_folder({});
	std::filesystem::remove_all(dir);
}

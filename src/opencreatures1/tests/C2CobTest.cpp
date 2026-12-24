#include "C2Cob.h"

#include "BreedLibrary.h"
#include "C2Scripts.h"
#include "EngineContext.h"
#include "PathManager.h"
#include "common/Exception.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>

namespace fs = std::filesystem;
using namespace C2Cob;

// Clean Specs/Creatures 2/06-CLASSIFIERS-AND-AGENTS.md C2-COB-001 to C2-COB-013, C2-COB-030

namespace {

void put16(std::vector<uint8_t>& b, uint32_t v) {
	b.push_back(static_cast<uint8_t>(v));
	b.push_back(static_cast<uint8_t>(v >> 8));
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
	put16(b, v & 0xFFFF);
	put16(b, v >> 16);
}
void putz(std::vector<uint8_t>& b, const std::string& s) {
	b.insert(b.end(), s.begin(), s.end());
	b.push_back(0);
}
void block(std::vector<uint8_t>& out, const char* tag, const std::vector<uint8_t>& payload) {
	out.insert(out.end(), tag, tag + 4);
	put32(out, static_cast<uint32_t>(payload.size()));
	out.insert(out.end(), payload.begin(), payload.end());
}

// a block-layout cob built by hand
std::vector<uint8_t> agent_block(uint16_t quantity, uint32_t last, uint32_t interval, const std::string& name, const std::string& description,
	const std::string& install, const std::string& remove, const std::vector<std::string>& scripts,
	const std::vector<std::pair<int, std::string>>& deps, int w, int h) {
	std::vector<uint8_t> a;
	put16(a, quantity);
	put32(a, last);
	put32(a, interval);
	a.insert(a.end(), 16, 0);
	putz(a, name);
	putz(a, description);
	putz(a, install);
	putz(a, remove);
	put16(a, static_cast<uint32_t>(scripts.size()));
	for (auto& s : scripts) {
		putz(a, s);
	}
	put16(a, static_cast<uint32_t>(deps.size()));
	for (auto& d : deps) {
		put16(a, static_cast<uint32_t>(d.first));
		putz(a, d.second);
	}
	put16(a, static_cast<uint32_t>(w));
	put16(a, static_cast<uint32_t>(h));
	for (int i = 0; i < w * h; ++i) {
		put16(a, static_cast<uint32_t>(i * 257));
	}
	return a;
}

std::vector<uint8_t> file_block(int kind, const std::string& name, const std::vector<uint8_t>& data) {
	std::vector<uint8_t> f;
	put16(f, static_cast<uint32_t>(kind));
	put32(f, 0);
	put32(f, static_cast<uint32_t>(data.size()));
	putz(f, name);
	f.insert(f.end(), data.begin(), data.end());
	return f;
}

std::vector<uint8_t> synthetic() {
	std::vector<uint8_t> out = {'c', 'o', 'b', '2'};
	block(out, "agnt", agent_block(3, 0, 60, "Test One", "line one\r\nline two", "", "inst,endm", {"scrp 2 99 7 9,inst,endm", "scrp 2 99 7 1,endm"}, {{0, "TSTA.s16"}, {1, "tsts.wav"}, {0, "gameown.s16"}}, 3, 2));
	block(out, "agnt", agent_block(65535, 1234, 0, "Test Two", "", "", "", {}, {}, 0, 0));
	block(out, "file", file_block(0, "tsta.s16", {1, 2, 3, 4, 5}));
	block(out, "file", file_block(1, "TSTS.WAV", {9, 8, 7}));
	std::vector<uint8_t> auth = {22, 9, 0xCE, 0x07, 1, 0};
	putz(auth, "Somebody");
	putz(auth, "");
	putz(auth, "");
	putz(auth, "");
	block(out, "auth", auth);
	return out;
}

fs::path scratch_dir(const std::string& name) {
	auto dir = fs::temp_directory_path() / ("c2cobtest_" + name + "_" + std::to_string(std::rand()));
	fs::remove_all(dir);
	fs::create_directories(dir);
	return dir;
}

void write_file(const fs::path& p, const std::vector<uint8_t>& b) {
	fs::create_directories(p.parent_path());
	std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

} // namespace

TEST(C2Cob, ReadsTheBlockLayout) { // C2-COB-002, 003, 007, 008, 010
	const auto agents = read_bytes(synthetic(), "x.cob");
	ASSERT_EQ(agents.size(), 2u);
	const auto& a = agents[0];
	EXPECT_EQ(a.name, "Test One");
	EXPECT_EQ(a.description, "line one\r\nline two");
	EXPECT_EQ(a.quantity, 3);
	EXPECT_EQ(a.reuse_interval, 60);
	EXPECT_EQ(a.last_used, 0u);
	EXPECT_EQ(a.install, "");
	EXPECT_EQ(a.remove, "inst,endm");
	ASSERT_EQ(a.event_scripts.size(), 2u);
	EXPECT_EQ(a.event_scripts[0], "scrp 2 99 7 9,inst,endm");
	ASSERT_EQ(a.dependencies.size(), 3u);
	EXPECT_EQ(a.dependencies[1].kind, 1);
	EXPECT_EQ(a.dependencies[1].name, "tsts.wav");
	EXPECT_EQ(a.thumbnail.width, 3);
	EXPECT_EQ(a.thumbnail.height, 2);
	ASSERT_EQ(a.thumbnail.pixels.size(), 6u);
	EXPECT_EQ(a.thumbnail.pixels[5], 5 * 257);
	EXPECT_EQ(a.index, 0u);
	EXPECT_EQ(agents[1].index, 1u);
	EXPECT_EQ(agents[1].quantity, -1); // 65,535 is infinite
	EXPECT_EQ(agents[1].last_used, 1234u);
	EXPECT_EQ(agents[1].thumbnail.pixels.size(), 0u);
}

TEST(C2Cob, RefusesBadFiles) { // C2-COB-041
	try {
		read_bytes({'g', 'a', 'r', 'b', 'a', 'g', 'e'}, "x.cob");
		FAIL();
	} catch (const Exception& e) {
		EXPECT_NE(std::string(e.what()).find("isn't an agent file for Creatures 2"), std::string::npos);
	}
	auto bytes = synthetic();
	bytes.resize(bytes.size() - 30); // cut inside the auth/file blocks
	EXPECT_THROW(read_bytes(bytes, "x.cob"), Exception);
	bytes = synthetic();
	bytes.resize(60); // cut inside the first agent
	try {
		read_bytes(bytes, "x.cob");
		FAIL();
	} catch (const Exception& e) {
		EXPECT_NE(std::string(e.what()).find("unexpected file format"), std::string::npos);
	}
	bytes = synthetic();
	bytes[4] = 'z'; // an unknown block tag
	EXPECT_THROW(read_bytes(bytes, "x.cob"), Exception);
	EXPECT_THROW(read_bytes({'c', 'o', 'b', '2'}, "x.cob"), Exception); // no agent
}

TEST(C2Cob, CompressedForms) { // C2-COB-012, C2-KIT-072
	const auto plain = synthetic();
	for (bool gzip : {true, false}) {
		const auto packed = compress(plain, gzip);
		EXPECT_EQ(decompress(packed), plain);
		EXPECT_EQ(read_bytes(packed, "x").size(), 2u);
	}
	EXPECT_EQ(compress(plain, true)[0], 0x1f); // gzip magic
	EXPECT_THROW(decompress({1, 2, 3, 4, 5, 6, 7, 8, 9}), Exception);

	const auto dir = scratch_dir("zip");
	write_file(dir / "a.cob.gz", compress(plain, true));
	write_file(dir / "b.zcob", compress(plain, false));
	BreedLibrary::set_folder(dir / "data" / "Breeds");
	EXPECT_EQ(read(dir / "a.cob.gz").size(), 2u);
	EXPECT_EQ(read(dir / "b.zcob").size(), 2u);
	BreedLibrary::set_folder({});
	fs::remove_all(dir);
}

TEST(C2Cob, CompressionPageConvertsFiles) { // C2-KIT-072
	const auto plain = synthetic();
	const auto dir = scratch_dir("convert");
	write_file(dir / "a.cob", plain);
	EXPECT_EQ(convert_file(dir / "a.cob", true), "Agent Compressed.");
	EXPECT_FALSE(fs::exists(dir / "a.cob"));
	ASSERT_TRUE(fs::exists(dir / "a.cob.gz"));
	EXPECT_EQ(convert_file(dir / "a.cob.gz", false), "Agent Uncompressed");
	EXPECT_FALSE(fs::exists(dir / "a.cob.gz"));
	std::ifstream in(dir / "a.cob", std::ios::binary);
	EXPECT_EQ(std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()), plain);
	in.close();
	// a .zcob comes back as .cob; a name already taken, or a file that isn't a cob, leaves things alone
	write_file(dir / "b.zcob", compress(plain, false));
	EXPECT_EQ(convert_file(dir / "b.zcob", false), "Agent Uncompressed");
	EXPECT_TRUE(fs::exists(dir / "b.cob"));
	write_file(dir / "b.cob.gz", compress(plain, true));
	EXPECT_THROW(convert_file(dir / "b.cob", true), Exception);
	EXPECT_TRUE(fs::exists(dir / "b.cob"));
	write_file(dir / "junk.cob", {1, 2, 3, 4});
	EXPECT_THROW(convert_file(dir / "junk.cob", true), Exception);
	EXPECT_TRUE(fs::exists(dir / "junk.cob"));
	EXPECT_FALSE(fs::exists(dir / "junk.cob.gz"));
	fs::remove_all(dir);
}

TEST(C2Cob, UsabilityRules) { // C2-KIT-070
	Agent a;
	a.quantity = 0;
	EXPECT_FALSE(unusable(a, 1000).empty());
	a.quantity = 2;
	a.reuse_interval = 60;
	a.last_used = 0;
	EXPECT_TRUE(unusable(a, 1000).empty());
	a.last_used = 1000;
	EXPECT_FALSE(unusable(a, 1030).empty());
	EXPECT_EQ(seconds_left(a, 1030), 30u);
	EXPECT_TRUE(unusable(a, 1060).empty());
	a.quantity = -1;
	EXPECT_TRUE(unusable(a, 1060).empty());
	EXPECT_EQ(time_left_text(59), "0 Minute(s) 59 Second(s)");
	EXPECT_EQ(time_left_text(3725), "1 Hour(s) 2 Minute(s) 5 Second(s)");
	EXPECT_EQ(time_left_text(2 * 86400 + 5), "2 Day(s)");
}

TEST(C2Cob, InjectCountsUsesAndKeepsGameFoldersAlone) { // C2-COB-020, C2-KIT-070
	const auto dir = scratch_dir("inject");
	fs::create_directories(dir / "game" / "Images");
	fs::create_directories(dir / "game" / "Sounds");
	write_file(dir / "game" / "Images" / "gameown.s16", {7});
	write_file(dir / "objects" / "Test.cob", synthetic());
	BreedLibrary::set_folder(dir / "data" / "Breeds");
	g_engine_context.paths->set_main_directory(dir / "game");

	auto agents = read(dir / "objects" / "Test.cob");
	ASSERT_EQ(agents.size(), 2u);
	std::string why;
	ASSERT_TRUE(inject(agents[0], why)) << why;
	// the event scripts are in the store, each replacing any of its classifier
	EXPECT_TRUE(C2Scripts::has_script(2, 99, 7, 9));
	EXPECT_TRUE(C2Scripts::has_script(2, 99, 7, 1));
	// the bundled files are in the engine's data, found by the path lookup, and the game's folders are untouched
	EXPECT_EQ(fs::file_size(dir / "data" / "Agents" / "Images" / "tsta.s16"), 5u);
	EXPECT_FALSE(g_engine_context.paths->find_path(PATH_TYPE_IMAGE, "TSTA.s16").empty());
	EXPECT_FALSE(g_engine_context.paths->find_path(PATH_TYPE_SOUND, "tsts.wav").empty());
	EXPECT_EQ(std::distance(fs::directory_iterator(dir / "game" / "Images"), fs::directory_iterator()), 1);
	EXPECT_EQ(std::distance(fs::directory_iterator(dir / "game" / "Sounds"), fs::directory_iterator()), 0);
	// the use is counted and kept for the next read; the file itself is unchanged
	agents = read(dir / "objects" / "Test.cob");
	EXPECT_EQ(agents[0].quantity, 2);
	EXPECT_GT(agents[0].last_used, 0u);
	EXPECT_FALSE(unusable(agents[0], agents[0].last_used + 10).empty()); // interval 60 not run out
	EXPECT_FALSE(inject(agents[0], why)); // refused now
	EXPECT_NE(why.find("Not ready"), std::string::npos);
	EXPECT_EQ(read_bytes(synthetic())[0].quantity, 3);
	// the infinite agent stays infinite
	ASSERT_TRUE(inject(agents[1], why)) << why;
	EXPECT_EQ(read(dir / "objects" / "Test.cob")[1].quantity, -1);

	// a missing dependency refuses, naming it, and changes nothing
	std::vector<uint8_t> out = {'c', 'o', 'b', '2'};
	block(out, "agnt", agent_block(5, 0, 0, "Needs", "", "", "", {"scrp 2 98 7 9,endm"}, {{0, "nope.s16"}}, 0, 0));
	write_file(dir / "objects" / "Needs.cob", out);
	agents = read(dir / "objects" / "Needs.cob");
	EXPECT_FALSE(inject(agents[0], why));
	EXPECT_NE(why.find("Missing file: nope.s16"), std::string::npos);
	EXPECT_FALSE(C2Scripts::has_script(2, 98, 7, 9));
	EXPECT_EQ(read(dir / "objects" / "Needs.cob")[0].quantity, 5);

	// quantity runs out
	out = {'c', 'o', 'b', '2'};
	block(out, "agnt", agent_block(1, 0, 0, "Once", "", "", "", {}, {}, 0, 0));
	write_file(dir / "objects" / "Once.cob", out);
	agents = read(dir / "objects" / "Once.cob");
	EXPECT_TRUE(inject(agents[0], why)) << why;
	EXPECT_FALSE(inject(agents[0], why));
	EXPECT_EQ(read(dir / "objects" / "Once.cob")[0].quantity, 0);

	BreedLibrary::set_folder({});
	fs::remove_all(dir);
}

// ---- the shipped files, from OPENC2_GAME_DATA (a Creatures 2 folder) ----

namespace {
std::vector<fs::path> cobs_in(const fs::path& dir) {
	std::vector<fs::path> out;
	std::error_code ec;
	for (auto& e : fs::directory_iterator(dir, ec)) {
		const auto name = e.path().filename().string();
		if (name.size() > 4 && (name.substr(name.size() - 4) == ".cob" || name.substr(name.size() - 4) == ".COB")) {
			out.push_back(e.path());
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}
} // namespace

TEST(C2Cob, ShippedAgentFiles) { // C2-COB-001, 003, 005, 006, 010, 013, 022, 030, 032
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	const fs::path game = folder;
	const auto dir = scratch_dir("shipped");
	BreedLibrary::set_folder(dir / "Breeds");

	std::vector<fs::path> main_files = cobs_in(game / "Objects");
	for (auto& p : cobs_in(game / "Extra")) {
		main_files.push_back(p);
	}
	EXPECT_EQ(main_files.size(), 25u);
	size_t agents = 0, scripts = 0, with_install = 0, without_remove = 0, max_scripts = 0, deps = 0;
	for (const auto& p : main_files) {
		std::vector<Agent> list;
		ASSERT_NO_THROW(list = read(p)) << p;
		ASSERT_FALSE(list.empty());
		for (const auto& a : list) {
			++agents;
			scripts += a.event_scripts.size();
			max_scripts = std::max(max_scripts, a.event_scripts.size());
			with_install += !a.install.empty();
			without_remove += a.remove.empty();
			deps += a.dependencies.size();
			EXPECT_EQ(a.quantity, -1) << a.name; // 65,535 in all
			EXPECT_EQ(a.last_used, 0u);
			EXPECT_GE(a.name.size(), 1u);
			EXPECT_LE(a.name.size(), 27u);
			EXPECT_LE(a.description.size(), 184u);
			EXPECT_LE(a.dependencies.size(), 10u);
			EXPECT_GT(a.thumbnail.width, 0);
			EXPECT_EQ(a.thumbnail.pixels.size(), static_cast<size_t>(a.thumbnail.width * a.thumbnail.height));
			for (const auto& s : a.event_scripts) {
				EXPECT_EQ(s.compare(0, 4, "scrp"), 0);
				EXPECT_NE(s.substr(s.size() - 4), "endm"); // C2-COB-005
			}
		}
	}
	EXPECT_EQ(agents, 34u); // C2-COB-006
	EXPECT_EQ(scripts, 149u); // C2-COB-032
	EXPECT_LE(max_scripts, 15u); // C2-COB-003
	EXPECT_EQ(with_install, 32u); // C2-COB-006
	EXPECT_EQ(without_remove, 9u); // C2-COB-022

	// the files that hold several agents (C2-COB-010), and the same agent in two files
	EXPECT_EQ(read(game / "Objects" / "Add On Pack1.cob").size(), 3u);
	EXPECT_EQ(read(game / "Objects" / "Update Pack1.cob").size(), 6u);
	EXPECT_EQ(read(game / "Objects" / "Metamorphosis device.cob").size(), 2u);
	EXPECT_EQ(read(game / "Objects" / "Nutrient Plants.cob").size(), 2u);
	const auto puffer = read(game / "Extra" / "Puffer Fish.cob");
	const auto pack = read(game / "Objects" / "Add On Pack1.cob");
	ASSERT_EQ(puffer.size(), 1u);
	EXPECT_EQ(puffer[0].name, "Puffer Fish");
	EXPECT_EQ(puffer[0].name, pack[0].name);
	EXPECT_EQ(puffer[0].install, pack[0].install);
	EXPECT_EQ(puffer[0].event_scripts, pack[0].event_scripts);
	EXPECT_EQ(puffer[0].thumbnail.pixels, pack[0].thumbnail.pixels);
	EXPECT_EQ(puffer[0].thumbnail.width, 56);
	EXPECT_EQ(puffer[0].thumbnail.height, 56);
	EXPECT_EQ(puffer[0].reuse_interval, 600);

	// the largest cob is read whole (C2-COB-013)
	EXPECT_NO_THROW(read(game / "Objects" / "Solar Powered Helicopter.cob"));

	// Applet Data: nine medicines and two aphrodisiacs, each file one agent (C2-COB-030)
	size_t applet = 0, dated = 0;
	for (const char* sub : {"Medicine", "Aphrodisiacs"}) {
		for (const char* lang : {"", "DE", "ES", "FR", "IT", "NL"}) {
			for (const auto& p : cobs_in(game / "Applet Data" / (std::string(sub) + lang))) {
				const auto list = read(p);
				ASSERT_EQ(list.size(), 1u) << p;
				const auto& a = list[0];
				++applet;
				EXPECT_EQ(a.quantity, -1);
				EXPECT_EQ(a.reuse_interval, 60);
				// C2-COB-003 says 0 in all; 16 of the 66 carry a 1998 date (the shipped value, not a use)
				EXPECT_TRUE(a.last_used == 0u || a.last_used < 946684800u) << p;
				dated += a.last_used != 0;
				EXPECT_FALSE(a.install.empty());
				EXPECT_TRUE(a.remove.empty());
			}
		}
	}
	EXPECT_EQ(applet, 66u);
	EXPECT_EQ(dated, 16u);

	// every shipped cob survives a round trip through both compressed forms
	for (const auto& p : main_files) {
		std::ifstream in(p, std::ios::binary);
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		for (bool gzip : {true, false}) {
			EXPECT_EQ(decompress(compress(bytes, gzip)), bytes) << p;
		}
	}
	BreedLibrary::set_folder({});
	fs::remove_all(dir);
}

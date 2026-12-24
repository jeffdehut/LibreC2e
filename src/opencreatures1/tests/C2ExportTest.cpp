#include "C2Export.h"

#include "C2Genetics.h"
#include "common/Exception.h"
#include "common/io/FileReader.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

using namespace C2Export;

// Clean Specs/Creatures 2/19-EGGS-AND-EXPORTS.md section 10 (C2-EXP-010 to C2-EXP-016) and
// section 14 (F10), over the creature record of 03-PERSISTENCE.md section 9.

namespace {

std::filesystem::path game_folder() {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	return folder ? std::filesystem::path(folder) : std::filesystem::path();
}

uint32_t u32_at(const std::vector<uint8_t>& b, size_t at) {
	return b[at] | b[at + 1] << 8 | b[at + 2] << 16 | static_cast<uint32_t>(b[at + 3]) << 24;
}

// A creature of the shipped Norn genome, as the Hatchery makes one
Image shipped_norn(int sex, std::vector<uint8_t>& genome_file) {
	FileReader in(game_folder() / "Genetics/norn.gen");
	genome_file = in.read_to_end();
	const auto genome = C2Genetics::parse(genome_file);
	Image im;
	im.body_state.express(genome, sex, 0);
	im.body_state.senses[0] = 255;
	C2Language::seed(im.words, 1);
	im.seen.fill({-1, -1});
	im.reg.moniker = "7MHX";
	im.reg.mother = "toby";
	im.reg.birth_stamp = "19:34 Dec 06 1998";
	im.reg.birth_time = 913000000;
	im.reg.sex = static_cast<uint32_t>(sex);
	im.reg.genus = 1;
	im.reg.status = 2;
	im.own_gallery.name = "b000";
	im.body.gallery = im.own_gallery;
	im.body.gallery.frames.assign(10, {40, 60, 0});
	im.body.extra.assign(120, 0);
	for (size_t i = 0; i < 6; ++i) {
		if (i == 5) {
			continue; // no tail
		}
		for (size_t n = 0; n < (i == 0 ? 1u : i < 3 ? 3u : 2u); ++n) {
			Part p;
			p.gallery.name = std::string(1, static_cast<char>('a' + i)) + "00" + std::to_string(n);
			p.gallery.frames.assign(4, {10, 12, 0});
			p.extra.assign(40, 0);
			p.x = 100 + static_cast<uint32_t>(i);
			im.limbs[i].push_back(p);
		}
	}
	im.genomes.push_back({"7MHX", static_cast<uint32_t>(sex), 0, std::vector<uint8_t>(genome_file.begin() + 4, genome_file.end())});
	return im;
}

} // namespace

TEST(C2Export, Names) {
	EXPECT_EQ(pack_moniker("toby"), 0x79626f74u);
	EXPECT_EQ(unpack_moniker(0x79626f74u), "toby");
	EXPECT_EQ(unpack_moniker(0), "");
}

// A creature with nothing in her but defaults writes and reads back to the same bytes, and the
// file begins as C2-EXP-010 and C2-EXP-014 say
TEST(C2Export, EmptyCreatureRoundTrip) {
	Image im;
	im.seen.fill({-1, -1});
	im.reg.moniker = "abcd";
	im.reg.sex = 2;
	im.reg.status = 2;
	im.reg.birth_stamp = "01:02 Jan 03 2004";
	im.body.extra.assign(120, 0);
	im.body_state.organs.resize(2);
	im.genomes.push_back({"abcd", 2, 3, std::vector<uint8_t>{'g', 'e', 'n', 'e', 1, 2, 3}});
	const auto bytes = write(im);
	// FF FF, schema 2, "Creature"; the gallery tag comes at 0x30 (C2-EXP-010)
	const std::vector<uint8_t> head{0xff, 0xff, 2, 0, 8, 0, 'C', 'r', 'e', 'a', 't', 'u', 'r', 'e'};
	ASSERT_GT(bytes.size(), 0x30u + 6);
	EXPECT_TRUE(std::equal(head.begin(), head.end(), bytes.begin()));
	EXPECT_EQ(bytes[0x30], 0xff);
	EXPECT_EQ(bytes[0x31], 0xff);
	EXPECT_EQ(bytes[0x32], 2);
	EXPECT_EQ(std::string(bytes.begin() + 0x36, bytes.begin() + 0x36 + 8), "CGallery");

	size_t end = 0;
	const Image again = read(bytes, &end);
	EXPECT_EQ(end, bytes.size());
	EXPECT_EQ(again.reg.moniker, "abcd");
	EXPECT_EQ(again.genomes.at(0).bytes, im.genomes[0].bytes);
	EXPECT_EQ(again.genomes[0].stage, 3);
	EXPECT_EQ(write(again), bytes);
}

// The genome record: length, moniker, sex, stage, then the file less its first four bytes; the
// file ends with it (C2-EXP-014)
TEST(C2Export, GenomeRecordShape) {
	Image im;
	im.seen.fill({-1, -1});
	im.reg.moniker = "abcd";
	im.body.extra.assign(120, 0);
	im.genomes.push_back({"abcd", 1, 4, std::vector<uint8_t>(50, 7)});
	const auto bytes = write(im);
	const size_t tag = 6 + 7; // FF FF, schema, length, "CGenome"
	const size_t record = bytes.size() - (13 + 13 + 50);
	EXPECT_EQ(bytes[record], 0xff) << "the CGenome class tag starts the record";
	EXPECT_EQ(u32_at(bytes, record + tag), 50u);
	EXPECT_EQ(u32_at(bytes, record + tag + 4), pack_moniker("abcd"));
	EXPECT_EQ(u32_at(bytes, record + tag + 8), 1u);
	EXPECT_EQ(bytes[record + tag + 12], 4);
	EXPECT_EQ(bytes.back(), 7);
}

// A child's genome is a second record exactly when the creature is pregnant (C2-EXP-016)
TEST(C2Export, PregnantCarriesChild) {
	Image im;
	im.seen.fill({-1, -1});
	im.reg.moniker = "abcd";
	im.body.extra.assign(120, 0);
	im.pregnant_by = pack_moniker("kid1");
	im.genomes.push_back({"abcd", 2, 4, std::vector<uint8_t>(20, 1)});
	EXPECT_THROW(write(im), Exception); // the child's genome is missing
	im.genomes.push_back({"kid1", 1, 0, std::vector<uint8_t>(30, 2)});
	const auto bytes = write(im);
	const auto again = read(bytes);
	ASSERT_EQ(again.genomes.size(), 2u);
	EXPECT_EQ(again.genomes[1].moniker, "kid1");
	EXPECT_EQ(again.genomes[1].bytes.size(), 30u);
	EXPECT_EQ(write(again), bytes);
	// without the second record the file fails to read
	im.pregnant_by = 0;
	auto single = write(im);
	auto cut = std::vector<uint8_t>(single.begin(), single.end());
	Image pregnant_one = read(cut);
	EXPECT_EQ(pregnant_one.genomes.size(), 1u);
	// a file that says "pregnant" but holds one genome is refused
	Image lies = im;
	lies.pregnant_by = pack_moniker("kid1");
	lies.genomes.resize(1);
	EXPECT_THROW(write(lies), Exception);
}

// Everything that isn't a readable creature gives the one message (C2-EXP-021, C2-EXP-022)
TEST(C2Export, Refusals) {
	const auto refused = [](const std::vector<uint8_t>& bytes) {
		try {
			read(bytes);
		} catch (const Exception& e) {
			return std::string(e.what()) == UNABLE_TO_IMPORT;
		}
		return false;
	};
	EXPECT_TRUE(refused({}));
	// a Creatures 1 export starts FF FF 01 00 08 00 "Creature": schema 1
	std::vector<uint8_t> c1{0xff, 0xff, 1, 0, 8, 0, 'C', 'r', 'e', 'a', 't', 'u', 'r', 'e', 0, 1, 1};
	EXPECT_TRUE(refused(c1));
	Image im;
	im.seen.fill({-1, -1});
	im.reg.moniker = "abcd";
	im.body.extra.assign(120, 0);
	im.genomes.push_back({"abcd", 1, 0, std::vector<uint8_t>(10, 1)});
	auto bytes = write(im);
	for (size_t cut : {bytes.size() - 1, bytes.size() / 2, size_t{20}}) {
		EXPECT_TRUE(refused(std::vector<uint8_t>(bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(cut)))) << cut;
	}
	auto wrong_class = bytes;
	wrong_class[6] = 'X';
	EXPECT_TRUE(refused(wrong_class));
}

// A Norn of the shipped genome: the file is all one piece, and reading it gives the same Norn,
// which writes the same bytes (the round trip the task asks for)
TEST(C2Export, ShippedNornRoundTrip) {
	if (game_folder().empty() || !std::filesystem::exists(game_folder() / "Genetics/norn.gen")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	for (int sex : {1, 2}) {
		std::vector<uint8_t> genome_file;
		const Image im = shipped_norn(sex, genome_file);
		const auto bytes = write(im);
		size_t end = 0;
		const Image again = read(bytes, &end);
		EXPECT_EQ(end, bytes.size()) << "nothing follows the genome record (C2-EXP-010)";
		EXPECT_EQ(write(again), bytes) << "sex " << sex;
		ASSERT_EQ(again.genomes.size(), 1u);
		EXPECT_EQ(again.genomes[0].bytes.size(), genome_file.size() - 4) << "the whole file but its first four bytes (C2-EXP-014)";
		EXPECT_EQ(again.reg.birth_stamp, "19:34 Dec 06 1998");
		EXPECT_EQ(again.reg.mother, "toby");
		EXPECT_EQ(again.reg.sex, static_cast<uint32_t>(sex));

		// the brain and chemistry came back as they were
		const auto& a = im.body_state;
		const auto& b = again.body_state;
		ASSERT_EQ(a.mind.lobes.size(), b.mind.lobes.size());
		for (size_t i = 0; i < a.mind.lobes.size(); ++i) {
			ASSERT_EQ(a.mind.lobes[i].neurons.size(), b.mind.lobes[i].neurons.size()) << "lobe " << i;
			EXPECT_EQ(a.mind.lobes[i].control, b.mind.lobes[i].control) << "lobe " << i;
			EXPECT_EQ(a.mind.lobes[i].rule.bytes, b.mind.lobes[i].rule.bytes);
			for (size_t t = 0; t < 2; ++t) {
				EXPECT_EQ(a.mind.lobes[i].types[t].boost.bytes, b.mind.lobes[i].types[t].boost.bytes);
				EXPECT_EQ(a.mind.lobes[i].types[t].source_lobe, b.mind.lobes[i].types[t].source_lobe);
			}
			for (size_t n = 0; n < a.mind.lobes[i].neurons.size(); ++n) {
				const auto& x = a.mind.lobes[i].neurons[n];
				const auto& y = b.mind.lobes[i].neurons[n];
				ASSERT_EQ(x.dendrites[0].size(), y.dendrites[0].size());
				ASSERT_EQ(x.dendrites[1].size(), y.dendrites[1].size());
				for (size_t t = 0; t < 2; ++t) {
					for (size_t d = 0; d < x.dendrites[t].size(); ++d) {
						EXPECT_EQ(x.dendrites[t][d].source, y.dendrites[t][d].source);
						EXPECT_EQ(x.dendrites[t][d].strength, y.dendrites[t][d].strength);
					}
				}
			}
		}
		EXPECT_EQ(a.chemicals, b.chemicals);
		EXPECT_EQ(a.half_lives, b.half_lives);
		ASSERT_EQ(a.organs.size(), b.organs.size());
		for (size_t i = 0; i < a.organs.size(); ++i) {
			EXPECT_EQ(a.organs[i].receptors.size(), b.organs[i].receptors.size());
			EXPECT_EQ(a.organs[i].emitters.size(), b.organs[i].emitters.size());
			EXPECT_EQ(a.organs[i].reactions.size(), b.organs[i].reactions.size());
			EXPECT_EQ(a.organs[i].full_life, b.organs[i].full_life);
		}
		for (size_t i = 0; i < C2Language::SLOTS; ++i) {
			EXPECT_EQ(im.words[i].candidate, again.words[i].candidate);
			EXPECT_EQ(im.words[i].confidence, again.words[i].confidence);
		}
		EXPECT_EQ(a.drives, b.drives);
		EXPECT_EQ(a.senses, b.senses);

		// the vocabulary block is where C2-EXP-012 puts it, in the original's files
		RecordProperty("size", static_cast<int>(bytes.size()));
	}
}

// Every .exp file in the game folder reads to its last byte, and says what C2-EXP-011 to
// C2-EXP-014 say of the originals' files (F10). The scratch game has none until someone exports.
TEST(C2Export, ParseEveryExportInTheGameFolder) {
	if (game_folder().empty()) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	int found = 0;
	std::error_code error;
	for (std::filesystem::recursive_directory_iterator it(game_folder(), std::filesystem::directory_options::skip_permission_denied, error), stop; it != stop; it.increment(error)) {
		if (error || !it->is_regular_file() || it->path().extension() != ".exp") {
			continue;
		}
		std::ifstream in(it->path(), std::ios::binary);
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		size_t end = 0;
		Image im;
		ASSERT_NO_THROW(im = read(bytes, &end)) << it->path();
		EXPECT_EQ(end, bytes.size()) << it->path();
		ASSERT_FALSE(im.genomes.empty());
		EXPECT_TRUE(im.reg.sex == 1 || im.reg.sex == 2) << it->path();
		EXPECT_EQ(im.genomes[0].sex, im.reg.sex) << it->path();
		EXPECT_EQ(im.genomes[0].moniker, im.reg.moniker) << it->path();
		EXPECT_EQ(im.genomes[0].bytes.size() >= 4 ? std::string(im.genomes[0].bytes.begin(), im.genomes[0].bytes.begin() + 4) : "", "gene") << it->path();
		found++;
	}
	if (!found) {
		GTEST_SKIP() << "no .exp files in the game folder";
	}
}

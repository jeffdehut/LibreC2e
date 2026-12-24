#include "common/io/FileReader.h"
#include "common/io/SpanReader.h"
#include "common/io/VectorWriter.h"
#include "fileformats/MFCReader.h"
#include "fileformats/MFCWriter.h"
#include "fileformats/sfc/SFCFileV2.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>

// The original world isn't kept in this project: this test reads World.sfc from a Creatures 2
// folder named by OPENC2_GAME_DATA, and skips without one.
TEST(SfcV2, ShippedWorldReadsAndWritesBackUnchanged) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "World.sfc")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	FileReader in(std::filesystem::path(folder) / "World.sfc");
	const auto original = in.read_to_end();
	SpanReader span(original);
	auto world = sfc::read_sfc_v2_file(span);

	// C2-SFC-020, C2-SFC-095
	ASSERT_TRUE(world.map);
	EXPECT_EQ(world.map->format, 1u);
	EXPECT_EQ(world.map->live_rooms, 251u);
	size_t live = 0;
	for (size_t i = 0; i < world.map->rooms.size(); i++) {
		if (world.map->rooms[i]) {
			live++;
			EXPECT_EQ(world.map->rooms[i]->id, i);
			EXPECT_EQ(world.map->rooms[i]->owner, world.map.get());
		}
	}
	EXPECT_EQ(live, 251u);
	EXPECT_EQ(world.map->background->filename(), "Back");
	EXPECT_EQ(world.map->background->images.size(), 928u);
	EXPECT_EQ(world.objects.size(), 806u);
	EXPECT_EQ(world.sceneries.size(), 93u);
	EXPECT_EQ(world.scripts.size(), 612u);
	EXPECT_EQ(world.view_x, 4400u);
	EXPECT_EQ(world.view_y, 646u);
	EXPECT_EQ(world.favourite_places[0].name, "The Incubator");
	EXPECT_EQ(world.macros.size(), 212u);
	EXPECT_EQ(std::count_if(world.macros.begin(), world.macros.end(), [](auto& m) { return m != nullptr; }), 27);
	EXPECT_EQ(world.monikers.size(), 16u);
	EXPECT_EQ(world.mutations, 1196u);
	EXPECT_EQ(world.background_tiling, (std::array<uint32_t, 4>{144, 150, 58, 16}));
	EXPECT_EQ(world.settings, (std::array<uint32_t, 4>{0, 0, 1, 5}));
	size_t hands = 0;
	for (auto& o : world.objects) {
		hands += o->kind == 1;
	}
	EXPECT_EQ(hands, 1u);

	VectorWriter out;
	sfc::write_sfc_v2_file(out, world);
	ASSERT_EQ(out.vector().size(), original.size());
	EXPECT_TRUE(out.vector() == original);
}

// C2-SFC-011: once an archive holds 0x7FFF items, tags take the long form.
TEST(SfcV2, LongObjectIndexesRoundTrip) {
	std::vector<std::shared_ptr<sfc::CDoorV2>> doors(40000);
	for (size_t i = 0; i < doors.size(); i++) {
		doors[i] = std::make_shared<sfc::CDoorV2>();
		doors[i]->neighbour = static_cast<uint16_t>(i);
	}
	VectorWriter out;
	{
		MFCWriter writer(out);
		writer.register_class<sfc::CDoorV2>("CDoor", 1);
		for (auto& d : doors) {
			writer(d);
		}
		writer(doors.front());
		writer(doors.back());
	}
	SpanReader in(out.vector());
	MFCReader reader(in);
	reader.register_class<sfc::CDoorV2>("CDoor", 1);
	std::vector<std::shared_ptr<sfc::CDoorV2>> read(40000);
	for (auto& d : read) {
		reader(d);
	}
	std::shared_ptr<sfc::CDoorV2> first, last;
	reader(first);
	reader(last);
	EXPECT_EQ(read[39999]->neighbour, 39999);
	EXPECT_EQ(first, read.front());
	EXPECT_EQ(last, read.back());
	EXPECT_FALSE(in.has_data_left());
}

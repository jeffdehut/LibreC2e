#include "C2Rooms.h"

#include "common/io/FileReader.h"
#include "common/io/SpanReader.h"
#include "fileformats/sfc/SFCFileV2.h"

#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>

namespace {

// Clean Specs/Creatures 2/02-WORLD-AND-ROOMS.md section 10: rooms of one area unless given
std::shared_ptr<sfc::MapDataV2> empty_map() {
	auto map = std::make_shared<sfc::MapDataV2>();
	map->time_of_day = map->day = map->year = 0;
	return map;
}

sfc::CRoomV2& add_room(sfc::MapDataV2& map, size_t slot, int32_t width = 100) {
	auto room = std::make_shared<sfc::CRoomV2>();
	room->id = static_cast<uint32_t>(slot);
	room->left = room->top = 0;
	room->right = width;
	room->bottom = 100;
	room->type = 0;
	room->temperature = room->pressure = room->light = room->radiation = 0;
	room->heat_source = room->pressure_source = room->light_source = room->radiation_source = 0;
	room->wind_x = room->wind_y = 0;
	room->bacteria.fill(0);
	map.rooms[slot] = room;
	return *room;
}

void door(sfc::CRoomV2& a, size_t a_side, sfc::CRoomV2& b, size_t b_side, uint8_t openness) {
	auto make = [&](const sfc::CRoomV2& to) {
		auto d = std::make_shared<sfc::CDoorV2>();
		d->openness = openness;
		d->neighbour = static_cast<uint16_t>(to.id);
		d->reserved = 0;
		return d;
	};
	a.doors[a_side].push_back(make(b));
	b.doors[b_side].push_back(make(a));
}

} // namespace

TEST(C2Rooms, HeatSpreadsEvenThroughClosedDoors) {
	for (auto [open, a_after, b_after] : {std::tuple{255, 188, 112}, std::tuple{0, 199, 101}}) { // C2-FIX-WORLD-002, 003
		auto map = empty_map();
		auto& a = add_room(*map, 0);
		auto& b = add_room(*map, 1);
		door(a, sfc::CRoomV2::DOOR_RIGHT, b, sfc::CRoomV2::DOOR_LEFT, static_cast<uint8_t>(open));
		a.temperature = 200;
		b.temperature = 100;
		C2Rooms::recalculate(*map);
		EXPECT_EQ(a.temperature, a_after);
		EXPECT_EQ(b.temperature, b_after);
	}
}

TEST(C2Rooms, SizeFactorSeasonAndClamps) {
	{ // C2-FIX-WORLD-004
		auto map = empty_map();
		auto& a = add_room(*map, 0, 50);
		auto& b = add_room(*map, 1, 100);
		a.heat_source = 40;
		a.temperature = b.temperature = 100;
		C2Rooms::recalculate(*map);
		EXPECT_EQ(a.temperature, 108);
		EXPECT_EQ(b.temperature, 100);
	}
	for (auto [width, after] : {std::tuple{20, 99}, std::tuple{10, 97}}) { // C2-FIX-WORLD-005
		auto map = empty_map();
		auto& a = add_room(*map, 0, width);
		add_room(*map, 1, 100);
		a.type = 1;
		a.temperature = 100;
		C2Rooms::recalculate(*map);
		EXPECT_EQ(a.temperature, after);
	}
	for (auto [start, source, after] : {std::tuple{250, 100, 255}, std::tuple{5, -100, 0}}) { // C2-FIX-WORLD-006
		auto map = empty_map();
		auto& a = add_room(*map, 0);
		a.temperature = static_cast<uint8_t>(start);
		a.heat_source = source;
		a.pressure = static_cast<uint8_t>(start);
		a.pressure_source = source;
		C2Rooms::recalculate(*map);
		EXPECT_EQ(a.temperature, after);
		EXPECT_EQ(a.pressure, after);
	}
}

TEST(C2Rooms, LightWindAndRadiation) {
	for (auto [open, down] : {std::tuple{100, 100}, std::tuple{255, 255}}) { // C2-FIX-WORLD-007
		auto map = empty_map();
		auto& u = add_room(*map, 0);
		auto& d = add_room(*map, 1);
		door(u, sfc::CRoomV2::DOOR_DOWN, d, sfc::CRoomV2::DOOR_UP, static_cast<uint8_t>(open));
		u.light = 255;
		C2Rooms::recalculate(*map);
		EXPECT_EQ(d.light, down);
	}
	{ // C2-FIX-WORLD-008
		auto map = empty_map();
		auto& a = add_room(*map, 0);
		auto& b = add_room(*map, 1);
		door(a, sfc::CRoomV2::DOOR_RIGHT, b, sfc::CRoomV2::DOOR_LEFT, 255);
		a.pressure = 200;
		b.pressure = 100;
		C2Rooms::recalculate(*map);
		EXPECT_EQ(a.pressure, 188);
		EXPECT_EQ(b.pressure, 112);
		EXPECT_EQ(a.wind_x, 176);
		EXPECT_EQ(b.wind_x, 152); // (188 - 112) x 2, the new pressure of the lower slot
	}
	for (bool cap : {false, true}) { // C2-FIX-WORLD-009: the original wraps; C2-FIX-148 stops at 255
		C2Rooms::cap_radiation = cap;
		auto map = empty_map();
		auto& a = add_room(*map, 0);
		a.radiation = 250;
		a.radiation_source = 100;
		for (size_t s = 0; s < 4; ++s) {
			auto& n = add_room(*map, s + 1);
			n.radiation = 250;
			door(a, s, n, s ^ 1, 255);
		}
		C2Rooms::recalculate(*map);
		EXPECT_EQ(a.radiation, cap ? 255 : 94);
	}
	C2Rooms::cap_radiation = true;
}

TEST(C2Rooms, Calendar) { // C2-FIX-WORLD-011
	auto map = empty_map();
	const auto steps = [&](int n) { for (int i = 0; i < n; ++i) C2Rooms::calendar_step(*map); };
	steps(1);
	EXPECT_EQ(map->time_of_day, 1u);
	steps(4);
	EXPECT_EQ(map->time_of_day, 0u);
	EXPECT_EQ(map->day, 1u);
	steps(15);
	EXPECT_EQ(map->day, 4u); // summer
	steps(60);
	EXPECT_EQ(map->day, 0u);
	EXPECT_EQ(map->year, 1u);
}

// C2-FIX-WORLD-001, C2-ROOM-020: one recalculation of the shipped world. The original world
// isn't kept in this project: it's read from a Creatures 2 folder named by OPENC2_GAME_DATA.
TEST(C2Rooms, ShippedWorldRecalculation) {
	const char* folder = std::getenv("OPENC2_GAME_DATA");
	if (!folder || !std::filesystem::exists(std::filesystem::path(folder) / "World.sfc")) {
		GTEST_SKIP() << "OPENC2_GAME_DATA not set";
	}
	FileReader in(std::filesystem::path(folder) / "World.sfc");
	const auto bytes = in.read_to_end();
	SpanReader span(bytes);
	auto world = sfc::read_sfc_v2_file(span);
	auto& map = *world.map;
	map.time_of_day = map.day = 0;
	struct Before {
		uint8_t temperature, pressure, light, radiation;
	};
	std::array<Before, 300> before{};
	for (size_t i = 0; i < 300; ++i) {
		if (map.rooms[i]) {
			before[i] = {map.rooms[i]->temperature, map.rooms[i]->pressure, map.rooms[i]->light, map.rooms[i]->radiation};
		}
	}
	C2Rooms::recalculate(map);
	int temperature = 0, pressure = 0, light = 0, radiation = 0, any = 0;
	for (size_t i = 0; i < 300; ++i) {
		if (!map.rooms[i]) {
			continue;
		}
		const auto& r = *map.rooms[i];
		const bool t = r.temperature != before[i].temperature, p = r.pressure != before[i].pressure, l = r.light != before[i].light, a = r.radiation != before[i].radiation;
		temperature += t;
		pressure += p;
		light += l;
		radiation += a;
		any += t || p || l || a;
	}
	EXPECT_EQ(temperature, 32);
	EXPECT_EQ(pressure, 15);
	EXPECT_EQ(radiation, 2);
	EXPECT_EQ(light, 0);
	EXPECT_EQ(any, 251 - 207);
}

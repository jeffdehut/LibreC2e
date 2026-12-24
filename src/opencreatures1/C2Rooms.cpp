#include "C2Rooms.h"

#include "common/Random.h"
#include "fileformats/sfc/SFCFileV2.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdint.h>
#include <vector>

namespace C2Rooms {

namespace {

using Room = sfc::CRoomV2;

// C2-ROOM-012: what's added to a surface room's heat, by season and time of day
constexpr int32_t SEASON_HEAT[4][5] = {{-3, -2, -1, 1, -4}, {1, 3, 5, 5, -1}, {-3, -3, -2, -3, -5}, {-6, -6, -5, -8, -10}};

struct NewValues {
	int32_t temperature, pressure, light, radiation;
};

const Room* neighbour(const sfc::MapDataV2& map, const sfc::CDoorV2& door) {
	return door.neighbour < map.rooms.size() ? map.rooms[door.neighbour].get() : nullptr;
}

// The average over a side's doors of what each door gives; 0 for a side with no doors
template <typename PerDoor>
int32_t side(const sfc::MapDataV2& map, const Room& room, size_t which, PerDoor per_door) {
	int32_t total = 0, doors = 0;
	for (const auto& door : room.doors[which]) {
		if (const Room* other = neighbour(map, *door)) {
			total += per_door(*other, static_cast<int32_t>(door->openness));
			doors++;
		}
	}
	return doors ? total / doors : 0;
}

template <typename PerDoor>
int32_t four_sides(const sfc::MapDataV2& map, const Room& room, PerDoor per_door) {
	int32_t total = 0;
	for (size_t s = 0; s < 4; ++s) {
		total += side(map, room, s, per_door);
	}
	return total;
}

int32_t clamped(int32_t value) {
	return value < 0 ? 0 : value > 254 ? 255 : value;
}

int64_t area(const Room& room) {
	return static_cast<int64_t>(room.right - room.left) * (room.bottom - room.top);
}

} // namespace

void recalculate(sfc::MapDataV2& map) {
	int64_t largest = 1;
	for (const auto& r : map.rooms) {
		if (r) {
			largest = std::max(largest, area(*r));
		}
	}
	const int32_t season = static_cast<int32_t>(map.day / 4 % 4), time = static_cast<int32_t>(map.time_of_day % 5);

	// phase 1: from the old values
	std::array<NewValues, 300> fresh{};
	for (size_t i = 0; i < map.rooms.size(); ++i) {
		if (!map.rooms[i]) {
			continue;
		}
		const Room& room = *map.rooms[i];
		const int32_t factor = std::max<int32_t>(1, static_cast<int32_t>(10 * area(room) / largest));
		const int32_t heat = room.heat_source + (room.type == 1 ? SEASON_HEAT[season][time] : 0);
		const int32_t temperature = room.temperature, pressure = room.pressure;
		fresh[i].temperature = clamped(temperature + heat / factor + four_sides(map, room, [&](const Room& other, int32_t open) {
			return (other.temperature - temperature) * std::max(open, 26) * 50 / 25500;
		}) / 4);
		fresh[i].pressure = clamped(pressure + room.pressure_source / factor + four_sides(map, room, [&](const Room& other, int32_t open) {
			return (other.pressure - pressure) * open * 50 / 25500;
		}) / 4);
		const auto light_through = [](const Room& other, int32_t open) { return other.light * open / 255; };
		const int32_t from_above = side(map, room, Room::DOOR_UP, light_through);
		const int32_t from_sides = side(map, room, Room::DOOR_LEFT, light_through) / 4 + side(map, room, Room::DOOR_RIGHT, light_through) / 4 + side(map, room, Room::DOOR_DOWN, light_through) / 4;
		fresh[i].light = std::max({from_above, from_sides, room.light_source});
		fresh[i].radiation = four_sides(map, room, [](const Room& other, int32_t open) {
			return other.radiation * std::max(open, 13) / 255;
		}) / 4 + room.radiation_source;
	}

	// phase 2: in slot order, so wind sees the new pressure of lower slots and the old of
	// higher ones (C2-FIX-WORLD-008)
	for (size_t i = 0; i < map.rooms.size(); ++i) {
		if (!map.rooms[i]) {
			continue;
		}
		Room& room = *map.rooms[i];
		room.temperature = static_cast<uint8_t>(fresh[i].temperature);
		room.pressure = static_cast<uint8_t>(fresh[i].pressure);
		room.light = static_cast<uint8_t>(std::clamp(fresh[i].light, 0, 255));
		// the original wraps (C2-ROOM-017); C2-FIX-148 stops it at 255
		room.radiation = static_cast<uint8_t>(cap_radiation ? std::min(fresh[i].radiation, 255) : fresh[i].radiation & 0xFF);
		const int32_t own = room.pressure;
		const auto push = [&](const Room& other, int32_t open) { return (other.pressure - own) * open * 2 / 255; };
		room.wind_x = std::clamp(side(map, room, Room::DOOR_LEFT, push) - side(map, room, Room::DOOR_RIGHT, push), -255, 255);
		room.wind_y = std::clamp(side(map, room, Room::DOOR_UP, push) - side(map, room, Room::DOOR_DOWN, push), -255, 255);
	}

	// C2-ROOM-016: each door lets a few of the neighbour's 100 eight-byte bacteria slots through
	for (auto& r : map.rooms) {
		if (!r) {
			continue;
		}
		for (const auto& list : r->doors) {
			for (const auto& door : list) {
				const Room* other = neighbour(map, *door);
				if (!other) {
					continue;
				}
				const int32_t copies = 20 * rand_int32(0, door->openness) / 255;
				for (int32_t c = 0; c < copies; ++c) {
					const size_t slot = static_cast<size_t>(rand_int32(0, 99)) * 8;
					std::memcpy(r->bacteria.data() + slot, other->bacteria.data() + slot, 8);
				}
			}
		}
	}
}

void calendar_step(sfc::MapDataV2& map) {
	if (++map.time_of_day < 5) {
		return;
	}
	map.time_of_day = 0;
	if (++map.day < 16) {
		return;
	}
	map.day = 0;
	map.year++;
}

} // namespace C2Rooms

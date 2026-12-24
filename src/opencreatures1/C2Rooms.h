#pragma once

namespace sfc {
struct MapDataV2;
}

// Creatures 2 rooms and calendar (Clean Specs/Creatures 2/02-WORLD-AND-ROOMS.md). The picture
// doesn't change with them: there's no day and night in the drawing or in room light
// (C2-TIME-007, C2-ROOM-021). Creatures and scripts read the values.
namespace C2Rooms {

// One recalculation of every room's temperature, pressure, light, radiation and wind, and the
// drift of bacteria (C2-ROOM-011 to 019): every 10th tick.
void recalculate(sfc::MapDataV2&);

// C2-FIX-148 (always on): radiation stops at 255 instead of wrapping round to a small value
// (C2-ROOM-017). Off only to check the original's arithmetic.
inline bool cap_radiation = true;

// Time of day, day of the year and year move on (C2-TIME-002): every 3,600th tick.
void calendar_step(sfc::MapDataV2&);

} // namespace C2Rooms

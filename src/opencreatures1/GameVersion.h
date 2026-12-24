#pragma once

// Which game's data the engine is running, set once from the game folder before a world loads.
enum class GameVersion {
	C1,
	C2,
};

extern GameVersion g_game_version;

inline bool is_c2() {
	return g_game_version == GameVersion::C2;
}

// Creatures 1's world height, for what only Creatures 1 has (its day and night shading)
constexpr int CREATURES1_WORLD_HEIGHT = 1200;

// The world's height in pixels: Creatures 1's is 1200, Creatures 2's 2400 (C2-WORLD-001).
// Both are 8352 wide.
inline int world_height() {
	return is_c2() ? 2400 : 1200;
}

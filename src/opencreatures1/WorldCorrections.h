#pragma once
#include <cstdint>

struct SimpleObject;

// Fixes to the shipped Creatures 1 world, made each time a world is loaded (adapted from
// LibreCreatures; see third_party/librecreatures/NOTICE.md).
void apply_world_corrections();

// The plane a stock lemon (2 6 4) lands on once it has been let go of. The shipped world gives
// it plane 0, behind the plants and the scenery, so a dropped lemon could vanish behind them
// (LibreCreatures, original-bugs.md row 97). Just below the carrot's 500.
constexpr int32_t DROPPED_LEMON_PLANE = 499;

// Row 97: a lemon's timer puts it back on the tree, where the shipped world draws it on plane 0.
// Called as the timer fires; only a lemon on the dropped plane is moved.
void return_lemon_to_tree_plane(SimpleObject& lemon);

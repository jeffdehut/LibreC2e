#pragma once

#include <optional>

#include "objects/ObjectHandle.h"

#include <functional>
#include <map>
#include <stddef.h>
#include <stdint.h>
#include <string>

class Object;
struct Creature;
namespace sfc {
struct SFCFileV2;
}

// Creatures 2 scripts (Clean Specs/Creatures 2/05-CAOS-LANGUAGE.md and 05-CAOS-COMMANDS.md):
// the script store, the running scripts and the interpreter. Separate from the Creatures 1
// interpreter, whose turns and words differ; in C2 mode the engine's events come here.
namespace C2Scripts {

// The world's script store and its running scripts.
void load(const sfc::SFCFileV2&);

// Raises an event on an object (C2-CAOS-044, C2-CAOS-061). The script is looked up under the
// given classifier, or the object's own when family is -1. `new_place` starts it beside any
// running script instead of replacing it (private messages and the hand on a creature,
// C2-CAOS-062). Returns whether a script started.
bool raise(Object* from, Object* to, int32_t event, int32_t family = -1, int32_t genus = -1, int32_t species = -1,
	int32_t p1 = 0, int32_t p2 = 0, bool new_place = false);

// Sends a message (C2-CAOS-051): the built-in ones go to the object's own handling, the others
// run the script with that event number. Delivered at the next tick unless `delay` says later.
void send(ObjectHandle from, ObjectHandle to, int32_t message, int32_t p1 = 0, int32_t p2 = 0, int32_t delay = 0);

// Starts a creature's action script: event `event`, looked up on the attended object, the
// generic class for a creature, then the creature's own (C2-SOCIAL-001). Returns whether one ran.
// `drop`: puts down what a creature is holding (C2-CMD-060)
void drop_carried(Creature&);
// Air resistance on a speed (C2-TERR-011)
int32_t resist(int32_t speed, int32_t aero);
// Something let go of: it falls by the physics from where it is (C2-TERR-010)
void let_fall(Object&);
bool run_action(Creature&, Object* attended, int32_t event);
// The y of the floor under a point of a room, and whether a side of a room lets a creature
// through at a height (C2-TERR, C2-ACT-026)
float floor_at(float x, float y);
// The floor under a point for something of a door threshold: its height, whether it holds
// (C2-TERR-015), and whether the room is water
struct Floor {
	float y;
	bool solid, water;
};
Floor floor_under(float x, float y, int32_t threshold);
// C2-FIX-122: whether something whose bottom is at (x, y) is lodged inside the ground a room's
// floor profile draws: more than a step below the profile line, where the profile is solid to
// it (threshold as above), and not in a lift's column (a lift shaft's cabin stops at the room's
// bottom edge, below its profile). Gives the line's y to put it back on, or nothing.
std::optional<float> lodged_under_floor(float x, float y, int32_t threshold);
bool passable(float x, float y, int side);
// an awake object's move by its speeds, in its own update before its timer (C2-TERR-064)
void object_update_move(Object& o);
// puts an object in the physics step (a speed was given to it)
void wake_object(const Object& o);
// an object picked up or moved no longer keeps the room `slim` held it to
void forget_room_limits(const Object& o);

// The script store and the running scripts, back into the world's records for saving.
void save(sfc::SFCFileV2&);

// One tick: queued messages, then a turn for every running script (C2-TICK-043).
void tick();

int32_t running_count();

// Script errors by the word that failed, for testing (`OPENC2_SCRIPT_REPORT=1` prints them).
const std::map<std::string, int>& error_counts();

// Runs CAOS text at once with the given owner, as an injected script (for tests).
std::string run_text(const std::string& text, Object* ownr);

// Like run_text for an agent's install script, run as a unit (C2-FIX-152): if it stops with an
// error, every object it made is deleted. Returns false if it failed in its first turn.
bool run_install(const std::string& text, Object* ownr);

// How the interpreter skips text without running it (C2-FIX-157, 165, 275), for testing: by whole
// commands, passing bracketed texts and command names. Each returns the position to go on from.
// The first two return the text's size when there is no matching word.
size_t skip_block_text(const std::string& text, size_t ip, bool stop_at_else);
size_t skip_enum_text(const std::string& text, size_t ip);
size_t find_subr_text(const std::string& text, const std::string& label); // npos if none

// Stores one event script given as full `scrp f g s e ...` text, replacing any script of the same
// classifier and event (C2-COB-020, C2-COB-024); the closing `endm` is added (C2-COB-005). Returns
// false if the text isn't a scrp or the store refused it.
bool store_event_script(const std::string& scrp_text);
// Replaces every stored script by what `fix` makes of it (given its classifier and event)
void patch_all(const std::function<std::string(int family, int genus, int species, int event, const std::string&)>& fix);
// Whether the store holds a script under exactly this classifier and event
bool has_script(int32_t family, int32_t genus, int32_t species, int32_t event);

} // namespace C2Scripts

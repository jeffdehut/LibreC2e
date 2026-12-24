#pragma once

#include <filesystem>
#include <string>

// The switchable corrections of Clean Specs/Creatures 2/29-OHSS-AND-FIX-PLAN.md, per world: the
// three profiles of C2-FIX-105 and the individual switches, kept in a file beside the world
// (C2-FIX-102), never in a file the original reads.
namespace C2Fixes {

enum Fix {
	DISTANCE,             // C2-FIX-222: distances the short way round the world
	TWO_CELL_INSTINCTS,   // C2-FIX-226: instincts naming two cells install
	FIRST_DREAM,          // C2-FIX-240: every hatchling gets its first dream
	FEMALE_KISS,          // C2-FIX-216: a female's mating kiss can conceive
	LARGEST_NEED,         // C2-FIX-278: the attention nudge from the largest need
	NEED_ATTENTION,       // C2-FIX-009: food draws a hungry creature's attention before a first meal
	PER_NEURON_FORGETTING, // C2-FIX-227a: each action forgets by its own count (C2-IMP-014)
	HATCHLING_RESERVE,    // C2-FIX-254: a new creature starts with Adipose Tissue 128
	CHEESE_BY_INCUBATOR,  // C2-FIX-252: the cheese machine keeps a cheese near the incubator
	WATER_WARNING,        // C2-FIX-255: the player is told the moment a Norn goes into water
	LOCK_PRIVATE,         // C2-FIX-163: a script's lock holds against private messages too (OPT-off)
	PRODUCT_CAP,          // C2-FIX-183 and 185: a reaction's product stops at 255 instead of wrapping
	DEAD_UTERUS,          // C2-FIX-241: a dead Uterus or Gonad clears pregnancy, ready and conception
	HEART_UNPAID,         // C2-FIX-188: the Heart works even when ATP can't pay (the ATP trap)
	YES_NO_STIMULI,       // C2-FIX-212 (OPT-off): "yes" and "no" reward and punish
	EDGE_FROM_FLOORS,     // C2-FIX-219 (OPT-off): the edge sense reads the floors, not only the markers
	EDGE_DOCKED_VEHICLE,  // C2-FIX-256 (OPT-on): a docked vehicle doesn't switch an edge marker off
	REST_WHILE_ATTENDING, // C2-FIX-220 (OPT-on): rest can be chosen while something is attended
	WALL_EXIT,            // C2-FIX-221 (OPT-on): a bump ends the walk and turns the creature away
	SELF_STIMULI_KIND_0,  // C2-FIX-225 (OPT-on): stimuli a creature causes itself are filed under kind 0
	REAL_FALLS,           // retired: falls hurt in the original too (C2-IMP-041, C2-TERR-017); kept for its number
	ICE_BRIDGE_HOLDS,     // C2-FIX-258 (OPT-on): the ice bridge stays while a creature is on it
	NORN_LIMIT,           // C2-FIX-237 and 242 (OPT-on in the plan, off here): one limit of living Norns for every route
	THIRST_SOURCES,       // C2-FIX-112: every drink source (berries, tomatoes, the spring) lowers Thirst
	EXPRESS_NEED,         // C2-FIX-117, 150: the express-need script ends after 10 ticks, standing
	SLEEP_UPDATE,         // C2-FIX-290: a corrected sleep script, without the development leftovers (off: the original's)
	RETREAT_WALK,         // C2-FIX-269: the plain retreat can run (the Pain branch is closed)
	SLINKY_FRAMES,        // C2-FIX-270: the Slinky's right-hand run uses its own frames
	CHEESE_STIMULUS,      // C2-FIX-271: the cheese machine's push gives its Hunger Decrease (off until tested)
	FUNGI_UPDATE,         // C2-FIX-113: mushrooms of the old plant class become fruit
	DEATH_RECORD,         // C2-FIX-266: Ettin and Grendel deaths are recorded; the keeper's dead routine goes
	NUTRIENT_CLAMP,       // C2-FIX-246, 261: snails, deadly caps and puffballs stop at 0 organic nutrients
	PEAR_BATCHES,         // C2-FIX-259: a planted pear keeps its random one or two seed batches
	CRITICAL_WARNING,     // C2-FIX-139: a message and a sound when a creature's life force or ATP is critical
	// new switches go at the end: saved rules files name them by number
	FREEZE_UNCONSCIOUS,   // C2-FIX-196 (OPT-off): no learning while unconscious
	DEATH_OVERRIDES_LOCK, // C2-IMP-032 (Improved): a creature that dies during a locked script still runs its death script
	NORNS_EXPLORE,        // not in the original (Improved): a walk that meets a wall turns round and goes on, so Norns travel
	HAND_POWER_PODS,      // as the later update allowed (Improved): the hand can open the power pods, not only a creature
	FIX_COUNT
};

enum Profile { ORIGINAL, REPAIRED, IMPROVED, CUSTOM };

bool on(Fix);
void set(Fix, bool);
Profile profile();
void choose(Profile);
const char* name(Fix);
const char* description(Fix);

// The world's settings: from its file, or for a world without one the profile its kind starts
// with (C2-FIX-103). Saved with the world.
void load_for_world(bool started_from_shipped_world);
// A message for the player from the last load_for_world (an older world opened for the first
// time, C2-FIX-150), once; empty if none
std::string take_notice();
void save_for_world();
void save_to(const std::filesystem::path& world_folder);

// The window, from the World menu
void draw_window(bool* open);

} // namespace C2Fixes

#include "C2Scripts.h"

#include <unordered_set>

#include "C1SoundManager.h"
#include "C2Cob.h"
#include "C2Creatures.h"
#include "C2Export.h"
#include "C2Genetics.h"
#include "C2Population.h"
#include "C2Hatchery.h"
#include "C2Fixes.h"
#include "C2History.h"
#include "C2Music.h"
#include "C2Rooms.h"
#include "C2ScriptFixes.h"
#include "C2Strings.h"
#include "C2World.h"
#include "CreatureGenetics.h"
#include "DullPart.h"
#include "EngineContext.h"
#include "GameVersion.h"
#include "ImageManager.h"
#include "MessageManager.h"
#include "PointerManager.h"
#include "ViewportManager.h"
#include "WorldState.h"
#include "WorldSystems.h"
#include "common/Exception.h"
#include "common/NumericCast.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "objects/Blackboard.h"
#include "objects/CallButton.h"
#include "objects/CompoundBubble.h"
#include "objects/CompoundObject.h"
#include "objects/Creature.h"
#include "objects/Lift.h"
#include "objects/ObjectManager.h"
#include "objects/PointerTool.h"
#include "objects/SimpleObject.h"
#include "objects/Vehicle.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fmt/core.h>
#include <fstream>
#include <limits>
#include <functional>
#include <random>
#include <set>
#include <unordered_map>
#include <vector>

namespace C2Scripts {

namespace {

// The ticks completed (`stik`, C2-TICK-010): the engine counts a tick before running it
int32_t ticks() {
	return static_cast<int32_t>(g_engine_context.world->tick) - 1;
}

// ---- the script store (C2-CAOS-040 to C2-CAOS-048) ----

uint64_t key_of(int32_t family, int32_t genus, int32_t species, int32_t event) {
	return (static_cast<uint64_t>(family & 0xFF) << 40) | (static_cast<uint64_t>(genus & 0xFF) << 32) | (static_cast<uint64_t>(species & 0xFFFF) << 16) | static_cast<uint64_t>(event & 0xFFFF);
}

std::unordered_map<uint64_t, std::string> s_store;
std::vector<uint64_t> s_store_order;

void store(int32_t family, int32_t genus, int32_t species, int32_t event, std::string text) {
	const auto key = key_of(family, genus, species, event);
	if (!s_store.count(key)) {
		if (s_store.size() >= 1000) {
			fmt::print("error: there is no room for more object scripts\n");
			return;
		}
		s_store_order.push_back(key);
	}
	s_store[key] = std::move(text);
}

const std::string* find_script(int32_t family, int32_t genus, int32_t species, int32_t event) {
	for (auto key : {key_of(family, genus, species, event), key_of(family, genus, 0, event), key_of(family, 0, 0, event)}) {
		auto it = s_store.find(key);
		if (it != s_store.end()) {
			return &it->second;
		}
	}
	return nullptr;
}

// ---- running scripts ----

struct Frame {
	enum Kind { LOOP, REPS, GSUB, ENUM };
	Kind kind;
	uint32_t ip; // where the loop body starts, or where to return to
	int32_t count = 0;
	std::vector<ObjectHandle> remaining; // ENUM: the objects still to visit, next last
	int slots() const {
		return kind == REPS ? 2 : kind == ENUM ? 6 : 1;
	}
};

struct Running {
	std::string text;
	uint32_t ip = 0;
	std::vector<Frame> stack;
	std::array<int32_t, 100> vars{};
	ObjectHandle ownr, from, targ, it;
	int32_t p1 = 0, p2 = 0;
	bool waiting = false;
	uint32_t wait_left = 0;
	int32_t inst = 0;
	bool locked = false;
	int32_t part = 0;
	bool ended = false;
	int32_t family = 0, genus = 0, species = 0, event = -1;
	std::shared_ptr<sfc::MacroV2> saved; // its record, if it came from the world file
	bool install = false;                // C2-FIX-152: an install script, run as a unit
	bool failed = false;                 // it stopped with an error
	std::vector<ObjectHandle> made;      // what an install script has made, to take back on an error

	int enum_depth() const {
		return static_cast<int>(std::count_if(stack.begin(), stack.end(), [](const Frame& f) { return f.kind == Frame::ENUM; }));
	}
};

std::deque<Running> s_running;

struct Pending {
	ObjectHandle from, to;
	int32_t message, p1, p2;
	uint32_t at_tick;
	bool delayed = false;
};
std::vector<Pending> s_messages;
// objects held to their room by `slim` (C2-PLANT-011)
std::unordered_set<uint32_t> s_slimmed;

std::set<uint32_t> s_killed; // killed this tick: enumerations and counts leave them out
// objects the physics step moves: woken by a speed, grav 1 or a move, dropped when they come to
// rest (C2-TERR-010)
std::set<uint32_t> s_awake;
std::unordered_map<uint32_t, int32_t> s_wall;      // the side of the last collision (wall)
std::unordered_map<uint32_t, bool> s_was_in_water; // for the slowing on entering water
// objects whose gravity a script switched off (setv grav 0): speeds still move them, as the
// fish's swimming in water needs
std::set<uint32_t> s_no_gravity;
std::map<std::string, int> s_errors;
std::mt19937 s_random{std::random_device{}()};

// what a command does to the script's turn
enum Result { NEXT, END_TURN, BLOCK, STOP };

struct InvalidReference : std::exception {};
struct ScriptError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

void count_error(const std::string& what) {
	s_errors[what]++;
}

// ---- reading the text (C2-CAOS-002, C2-CAOS-003, C2-CAOS-005) ----

char peek(const Running& r) {
	return r.ip < r.text.size() ? r.text[r.ip] : '\0';
}

void skip_one(Running& r) {
	if (r.ip < r.text.size()) {
		r.ip++;
	}
}

// four characters, then one separator, whatever it is
std::string word(Running& r) {
	std::string w = r.ip < r.text.size() ? r.text.substr(r.ip, 4) : std::string();
	r.ip = std::min<uint32_t>(r.ip + 4, static_cast<uint32_t>(r.text.size()));
	skip_one(r);
	return w;
}

std::string comparison(Running& r) {
	std::string w = r.ip < r.text.size() ? r.text.substr(r.ip, 2) : std::string();
	r.ip = std::min<uint32_t>(r.ip + 2, static_cast<uint32_t>(r.text.size()));
	skip_one(r);
	return w;
}

int32_t number(Running& r) {
	bool negative = false;
	if (peek(r) == '-') {
		negative = true;
		r.ip++;
	}
	uint32_t value = 0;
	while (r.ip < r.text.size() && static_cast<unsigned char>(r.text[r.ip]) >= '0') {
		value = value * 10 + static_cast<uint32_t>(static_cast<unsigned char>(r.text[r.ip]) - '0');
		r.ip++;
	}
	skip_one(r); // the separator that stopped it
	return static_cast<int32_t>(negative ? 0u - value : value);
}

std::string bracket(Running& r) {
	if (peek(r) != '[') {
		throw ScriptError("expected [text]");
	}
	auto end = r.text.find(']', r.ip);
	if (end == std::string::npos) {
		throw ScriptError("[text] without ]");
	}
	std::string t = r.text.substr(r.ip + 1, end - r.ip - 1);
	r.ip = static_cast<uint32_t>(end + 1);
	skip_one(r);
	return t;
}

// ---- objects ----

// a saved stack word marking one of our enumerations, which the shipped worlds never hold
constexpr uint32_t SAVED_ENUM = 0x40000000;

// what isn't in the world file (C2World::save_bytes): message panels, speech bubbles, and
// creatures, for now
bool is_transient(const Object& o) {
	return o.as_bubble() || dynamic_cast<const CompoundBubble*>(&o) || o.as_creature();
}

ObjectHandle object_with_id(uint32_t id) {
	for (auto* o : *g_engine_context.objects) {
		if (C2World::record(*o).id == id) {
			return o->uid;
		}
	}
	return {};
}

Object* get(ObjectHandle h) {
	if (s_killed.count(h.to_integral())) {
		return nullptr;
	}
	return g_engine_context.objects->try_get(h);
}

// A simple object's pick-up points or handles, by pose + 1 with the default at 0 (C2-CMD-037).
// The world's simple objects keep them in their records; those made by scripts here.
std::vector<std::pair<int32_t, int32_t>>& pick_points(Object& o, bool handle) {
	if (auto* simple = dynamic_cast<sfc::SimpleObjectV2*>(&C2World::record(o))) {
		return handle ? simple->pickup_handles : simple->pickup_points;
	}
	static std::unordered_map<uint64_t, std::array<std::vector<std::pair<int32_t, int32_t>>, 2>> made;
	return made[o.uid.to_integral()][handle ? 1 : 0];
}

// An object's unique number (`unid`, C2-CMD-021) is the object number its record keeps in the
// world file (C2-SFC-040 field 2), so numbers scripts stored in variables (a bee's hive in ov01)
// still name the same objects after a load. An object made since gets the next free number the
// first time it is asked for; it is saved with it.
std::unordered_map<uint32_t, uint32_t> s_handle_of_id;
uint32_t s_next_id = 0;

int32_t unid(ObjectHandle h) {
	auto* o = get(h);
	if (!o) {
		return 0;
	}
	auto& rc = C2World::record(*o);
	if (rc.id == 0) {
		if (s_next_id == 0) {
			s_next_id = 1;
			for (auto* other : *g_engine_context.objects) {
				const uint32_t id = C2World::record(*other).id;
				if (id < 2147483648u) { // scenery numbers start at 2,147,483,648
					s_next_id = std::max(s_next_id, id + 1);
				}
			}
		}
		rc.id = s_next_id++;
	}
	s_handle_of_id[rc.id] = h.to_integral();
	return static_cast<int32_t>(rc.id);
}

ObjectHandle from_unid(int32_t v) {
	if (v == 0) {
		return {};
	}
	const auto id = static_cast<uint32_t>(v);
	auto found = [&]() -> ObjectHandle {
		auto it = s_handle_of_id.find(id);
		if (it == s_handle_of_id.end()) {
			return {};
		}
		auto h = ObjectHandle::from_integral(it->second);
		auto* o = get(h);
		return o && C2World::record(*o).id == id ? h : ObjectHandle{};
	};
	if (auto h = found()) {
		return h;
	}
	// not seen yet (loaded from the file, or never asked for): look through the objects once
	for (auto* o : *g_engine_context.objects) {
		const uint32_t own = C2World::record(*o).id;
		if (own != 0) {
			s_handle_of_id[own] = o->uid.to_integral();
		}
	}
	if (auto h = found()) {
		return h;
	}
	// no object has it: a number that names nothing (C2-CMD-019)
	return ObjectHandle::from_integral(0xFFFFFFFEu);
}

Object& targ(const Running& r) {
	auto* o = get(r.targ);
	if (!o) {
		throw InvalidReference();
	}
	return *o;
}

Object& ownr(const Running& r) {
	auto* o = get(r.ownr);
	if (!o) {
		throw InvalidReference();
	}
	return *o;
}

sfc::ObjectV2& rec(const Running& r) {
	return C2World::record(targ(r));
}

DullPart& targ_part(const Running& r) {
	auto* part = targ(r).get_part(r.part);
	if (!part) {
		throw ScriptError(fmt::format("no part {}", r.part));
	}
	return *part;
}

float centre_x(const Object& o) {
	auto b = o.get_bbox();
	return b.x + b.width / 2;
}
float centre_y(const Object& o) {
	auto b = o.get_bbox();
	return b.y + b.height / 2;
}

sfc::CRoomV2* room_of(const Object& o) {
	return C2World::room_at(centre_x(o), centre_y(o));
}

bool matches(const Object& o, int32_t f, int32_t g, int32_t s) {
	return (f == 0 || o.family == f) && (g == 0 || o.genus == g) && (s == 0 || o.species == s);
}

bool is_hand(const Object& o) {
	return o.uid == g_engine_context.pointer->m_pointer_tool;
}

bool touching(const Object& a, const Object& b) {
	auto x = a.get_bbox(), y = b.get_bbox();
	return x.x < y.x + y.width && y.x < x.x + x.width && x.y < y.y + y.height && y.y < x.y + x.height;
}

// whether the owner can see the object: inside its range and not invisible (C2-CMD-053; the
// line of sight through rooms is not modelled yet)
bool can_see(const Object& viewer, const Object& o) {
	if (o.attr & 16) {
		return false;
	}
	const float dx = centre_x(o) - centre_x(viewer), dy = centre_y(o) - centre_y(viewer);
	const float range = static_cast<float>(C2World::record(viewer).range);
	return dx * dx + dy * dy <= range * range;
}

std::vector<ObjectHandle> find(int32_t f, int32_t g, int32_t s, const std::function<bool(const Object&)>& also) {
	std::vector<ObjectHandle> found;
	for (auto* o : *g_engine_context.objects) {
		if (s_killed.count(o->uid.to_integral()) || is_hand(*o) || o->family == 1 || !matches(*o, f, g, s) || !also(*o)) {
			continue;
		}
		found.push_back(o->uid);
	}
	return found;
}

int32_t random_between(int32_t lo, int32_t hi) {
	// lo plus the whole part of (hi - lo + 1) times a 15-bit fraction (C2-CAOS-008)
	const int64_t span = static_cast<int64_t>(hi) - lo + 1;
	const int64_t step = std::uniform_int_distribution<int32_t>(0, 32767)(s_random);
	return static_cast<int32_t>(lo + (span * step) / 32768);
}

// ---- values (C2-CMD-001 to C2-CMD-105) ----

int32_t value(Running& r);
ObjectHandle object_value(Running& r) {
	return from_unid(value(r));
}

int32_t* cell(Running& r, const std::string& w) {
	if (w.size() != 4) {
		return nullptr;
	}
	auto digit = [](char c) { return c >= '0' && c <= '9'; };
	if (w[0] == 'v' && w[1] == 'a' && w[2] == 'r' && digit(w[3])) {
		return &r.vars[static_cast<size_t>(w[3] - '0')];
	}
	if (w[0] == 'v' && w[1] == 'a' && digit(w[2]) && digit(w[3])) {
		return &r.vars[static_cast<size_t>((w[2] - '0') * 10 + (w[3] - '0'))];
	}
	if (w[0] == 'o' && w[1] == 'v' && digit(w[2]) && digit(w[3])) {
		return &rec(r).vars[static_cast<size_t>((w[2] - '0') * 10 + (w[3] - '0'))];
	}
	if (w[0] == 'o' && w[1] == 'b' && w[2] == 'v' && digit(w[3])) {
		return &rec(r).vars[static_cast<size_t>(w[3] - '0')];
	}
	return nullptr;
}

int32_t creature_value(Running& r, const std::string& word) {
	// a value of a non-creature reads 0
	auto* c = targ(r).as_creature();
	if (!c) {
		return 0;
	}
	if (word == "cage") {
		return c->age;
	}
	if (word == "dead") {
		return c->dead;
	}
	if (word == "monk") {
		return moniker_to_integer(c->moniker);
	}
	if (word == "gend") {
		return c->sex;
	}
	if (word == "uncs") {
		return C2Creatures::conscious(*c) ? 0 : 1;
	}
	if (word == "aslp") {
		return c->asleep ? 1 : 0;
	}
	if (word == "dirn") {
		return c->pose_values[0];
	}
	if (word == "baby") {
		return C2Creatures::baby(*c);
	}
	if (word == "drv!") {
		return C2Creatures::strongest_drive(*c);
	}
	return 0;
}

int32_t room_byte(Running& r, uint8_t sfc::CRoomV2::* field) {
	auto* room = room_of(targ(r));
	return room ? room->*field : 0;
}
int32_t room_source(Running& r, int32_t sfc::CRoomV2::* field) {
	auto* room = room_of(targ(r));
	return room ? room->*field : 0;
}

sfc::CDoorV2* find_door(int32_t dir, int32_t from, int32_t to) {
	auto* room = C2World::room(from);
	if (!room || dir < 0 || dir > 3) {
		return nullptr;
	}
	for (auto& d : room->doors[static_cast<size_t>(dir)]) {
		if (d && d->neighbour == to) {
			return d.get();
		}
	}
	return nullptr;
}

// distance from the target's centre to the first floor or wall in a direction (C2-CMD-082),
// through the rooms' rectangles and doors; `size` < 0 ignores door values
float floor_y(const sfc::CRoomV2& room, float x);

// `obst`, `obdt` and `obsv` (C2-CMD-082, rewritten 1 December 2026, C2-IMP-044). Only the room
// the target is in is searched; the centre of its box picks the column or row, and the distance is
// from the box edge on that side to the stopping line: the room's edge, or the floor profile and
// its walls where the profile applies. An open door (value at least `size`) over the centre ends
// the search at once with "nothing in the way". `size` below 0 is `obdt`: no doors, no floor value.
int32_t obstacle(Running& r, int32_t dir, int32_t size, int32_t* door_value) {
	constexpr int32_t NOTHING = 2147483647;
	auto& o = targ(r);
	if (door_value) {
		*door_value = 0;
	}
	const auto box = o.get_bbox();
	const int32_t left = static_cast<int32_t>(box.x), top = static_cast<int32_t>(box.y);
	const int32_t right = left + static_cast<int32_t>(box.width), bottom = top + static_cast<int32_t>(box.height);
	if (o.as_compound_object()) {
		const auto lim = o.limit;
		switch (dir) {
			case 0: return left - lim.x;
			case 1: return lim.right() - right;
			case 2: return top - lim.y;
			default: return lim.bottom() - bottom;
		}
	}
	auto* room = room_of(o);
	if (!room) {
		return 0;
	}
	const int32_t cx = (left + right) / 2, cy = (top + bottom) / 2;
	const bool doors = size >= 0;
	// the door in a wall that covers the centre's column (top, bottom) or row (sides)
	auto door_at = [&](int side) -> const sfc::CDoorV2* {
		for (auto& d : room->doors[static_cast<size_t>(side)]) {
			auto* n = d ? C2World::room(d->neighbour) : nullptr;
			if (n && (side < 2 ? (cy >= n->top && cy < n->bottom) : (cx >= n->left && cx < n->right))) {
				return d.get();
			}
		}
		return nullptr;
	};
	// the room edge on a side, or "nothing in the way" through an open door
	auto edge = [&](int side, int32_t stop) -> int32_t {
		const auto* d = door_at(side);
		if (door_value) {
			*door_value = d ? d->openness : 0;
		}
		if (doors && d && d->openness >= size) {
			return NOTHING;
		}
		return stop;
	};
	const auto& pts = room->floor_points;
	const int32_t rel = cx - room->left;
	const bool over_segment = pts.size() >= 2 && rel >= pts.front().first && rel < pts.back().first;
	const int32_t line = over_segment ? static_cast<int32_t>(floor_y(*room, static_cast<float>(cx))) : room->bottom;
	const bool profile = over_segment && cy < line;
	const bool solid_profile = profile && (!doors || size > static_cast<int32_t>(room->floor_value));
	// the horizontal distance the short way round the world (the original's half-world shift)
	auto across = [&](int32_t a, int32_t b) {
		const int32_t half = CREATURES1_WORLD_WIDTH / 2;
		if (std::abs(a - b) >= half) {
			a += a < half ? half : -half;
			b += b < half ? half : -half;
		}
		return a - b;
	};
	switch (dir) {
		case 2: {
			const int32_t stop = edge(2, room->top);
			return stop == NOTHING ? NOTHING : top - stop;
		}
		case 3: {
			if (solid_profile) {
				if (door_value) {
					*door_value = static_cast<int32_t>(room->floor_value);
				}
				return line - bottom;
			}
			const int32_t stop = edge(3, room->bottom);
			if (stop == NOTHING) {
				return NOTHING;
			}
			// the quirk: a passable profile with no open door below still stops at its line
			return (profile ? line : stop) - bottom;
		}
		default: {
			const bool to_left = dir == 0;
			if (solid_profile) {
				// a wall of the profile at the centre's height H above the room's bottom edge
				const int32_t h = room->bottom - cy;
				if (door_value) {
					*door_value = static_cast<int32_t>(room->floor_value);
				}
				if (to_left) {
					for (size_t i = pts.size() - 1; i-- > 0;) {
						if (pts[i].first <= rel && static_cast<int32_t>(pts[i].second) >= h - 1) {
							const int32_t x0 = pts[i].first, h0 = static_cast<int32_t>(pts[i].second);
							const int32_t x1 = pts[i + 1].first, h1 = static_cast<int32_t>(pts[i + 1].second);
							const int32_t wall = room->left + (h1 == h0 ? x0 : x0 + (h - 1 - h0) * (x1 - x0) / (h1 - h0));
							return across(left, wall);
						}
					}
				} else {
					for (size_t i = 1; i + 1 < pts.size(); ++i) {
						if (pts[i].first >= rel && static_cast<int32_t>(pts[i].second) >= h) {
							const int32_t x0 = pts[i - 1].first, h0 = static_cast<int32_t>(pts[i - 1].second);
							const int32_t x1 = pts[i].first, h1 = static_cast<int32_t>(pts[i].second);
							const int32_t wall = room->left + (h1 == h0 ? x1 : x0 + (h - h0) * (x1 - x0) / (h1 - h0));
							return across(wall, left) - static_cast<int32_t>(box.width);
						}
					}
				}
			}
			const int32_t stop = edge(dir, to_left ? room->left : room->right);
			if (stop == NOTHING) {
				return NOTHING;
			}
			return to_left ? across(left, stop) : across(stop, left) - static_cast<int32_t>(box.width);
		}
	}
}

using ValueFunc = std::function<int32_t(Running&)>;
std::unordered_map<std::string, ValueFunc> s_values;
using WriteFunc = std::function<void(Running&, int32_t)>;
std::unordered_map<std::string, WriteFunc> s_writes;

int32_t read_word_value(Running& r, const std::string& w) {
	if (auto* c = cell(r, w)) {
		return *c;
	}
	auto it = s_values.find(w);
	if (it != s_values.end()) {
		return it->second(r);
	}
	// an unknown value word reads as 0 and the script goes on (C2-CMD-001)
	count_error("value " + w);
	return 0;
}

int32_t value(Running& r) {
	if (static_cast<unsigned char>(peek(r)) < ':') {
		return number(r);
	}
	return read_word_value(r, word(r));
}

// ---- physics (C2-TERR-010 to C2-TERR-015, C2-TICK-034) ----

void wake(const Object& o) {
	s_awake.insert(o.uid.to_integral());
}

// the floor's y at x: the profile line (points are x from the room's left and height above its
// bottom, C2-WORLD-008) or the bottom edge
float floor_y(const sfc::CRoomV2& room, float x) {
	const auto& pts = room.floor_points;
	if (pts.empty()) {
		return static_cast<float>(room.bottom);
	}
	const float rx = x - static_cast<float>(room.left);
	auto height_at = [&](size_t i) { return static_cast<float>(pts[i].second); };
	auto x_at = [&](size_t i) { return static_cast<float>(pts[i].first); };
	float h = height_at(0);
	if (rx >= x_at(pts.size() - 1)) {
		h = height_at(pts.size() - 1);
	} else {
		for (size_t i = 0; i + 1 < pts.size(); ++i) {
			if (rx >= x_at(i) && rx < x_at(i + 1)) {
				const float t = (rx - x_at(i)) / std::max(1.0f, x_at(i + 1) - x_at(i));
				h = height_at(i) + t * (height_at(i + 1) - height_at(i));
				break;
			}
		}
	}
	return static_cast<float>(room.bottom) - h;
}

// the room through the door on a side at a coordinate along it, if the object fits through
sfc::CRoomV2* through(const sfc::CRoomV2& room, int side, float along, int32_t size) {
	for (auto& d : room.doors[static_cast<size_t>(side)]) {
		auto* n = d ? C2World::room(d->neighbour) : nullptr;
		if (!n) {
			continue;
		}
		const bool spans = side < 2 ? (along >= static_cast<float>(n->top) && along < static_cast<float>(n->bottom)) : (along >= static_cast<float>(n->left) && along < static_cast<float>(n->right));
		if (spans) {
			return d->openness >= size ? n : nullptr;
		}
	}
	return nullptr;
}

int32_t resist_speed(int32_t speed, int32_t aero) {
	if (speed == 0) {
		return 0;
	}
	aero = std::clamp(aero, 0, 100);
	int32_t r = std::max(1, std::abs(speed) * aero / 100);
	r = std::min(r, std::abs(speed));
	return speed > 0 ? speed - r : speed + r;
}

void collide(Object& o, int side) {
	s_wall[o.uid.to_integral()] = side;
	raise(&o, &o, 6, -1, -1, -1, side, 0); // C2-TERR-015: the side, and 0 for the speed
}

// An object's move by its speeds, inside its own update and before its timer script's turn
// (C2-TERR-018, C2-TERR-064): against walls, floors and doors for attr 64, cut so the leading edge
// sits on the line, with a rebound and the collision event. Gravity and drag come at the end of
// the tick (physics_forces), so a speed a script writes is cut once before it is first used.
void physics_move(Object& o) {
	auto& rc = C2World::record(o);
	if (o.movement_status != MOVEMENT_AUTONOMOUS) {
		return;
	}
	if (o.as_creature()) {
		// a creature moves by its own routine, in its own tick (C2Creatures keep_on_floor), with the
		// same speed pair a script writes (C2-TERR-019): a living one falls, rises, slides and
		// bounces there, and a dead body rises there (C2-TERR-042)
		s_awake.erase(o.uid.to_integral());
		return;
	}
	const bool gravity = (o.attr & 128) && !s_no_gravity.count(o.uid.to_integral());
	int32_t vx = rc.velocity_x, vy = rc.velocity_y;
	const int32_t accg = static_cast<int32_t>(rc.gravity), rest = std::clamp(static_cast<int32_t>(rc.restitution), 0, 100);
	const int32_t size = rc.size;
	auto bbox = o.get_bbox();
	const float cx = bbox.x + bbox.width / 2;
	// the room under the box's centre (C2-TERR-064); the bottom edge's if the centre is in none
	auto* room = C2World::room_at(cx, bbox.y + bbox.height / 2);
	if (!room) {
		room = C2World::room_at(cx, bbox.y + bbox.height - 1);
	}
	if (!room && (o.attr & 64) && C2World::rescue_stranded(o)) {
		// C2-FIX-122: nothing lodges in no room; it is put back on the floor above. It has landed,
		// so its collision runs (a rain drop dies by it; with none it sat there for ever).
		collide(o, 3);
		return;
	}
	if (vx == 0 && vy == 0) {
		if (!gravity) {
			s_awake.erase(o.uid.to_integral());
		}
		return;
	}

	float x = bbox.x + static_cast<float>(vx), y = bbox.y + static_cast<float>(vy);
	const bool walls = (o.attr & 64) != 0;
	if (walls && room) {
		// sides
		// the horizontal move first, at the row of the centre before moving (C2-TERR-064)
		const float row = bbox.y + bbox.height / 2;
		if (vx > 0 && x + bbox.width > static_cast<float>(room->right) && !through(*room, 1, row, size)) {
			x = static_cast<float>(room->right) - bbox.width;
			vx = -vx * (100 - rest) / 100;
			collide(o, 1);
		} else if (vx < 0 && x < static_cast<float>(room->left) && !through(*room, 0, row, size)) {
			x = static_cast<float>(room->left);
			vx = -vx * (100 - rest) / 100;
			collide(o, 0);
		}
		const float ncx = x + bbox.width / 2;
		// then the vertical move in the room under the centre after the horizontal one
		if (auto* crossed = C2World::room_at(ncx, row)) {
			room = crossed;
		}
		// floor: a profile is solid unless the floor value is at or above the object's door
		// threshold (`size`, C2-TERR-015); a flat floor lets it through a door below open to it.
		// Where a profile lets the object through, the room's own bottom edge still holds unless a
		// door below is open to it: the shipped rain (`size 1`) passes the 19 floors of value 1 or
		// more and stops on the rest (C2-IMP-036).
		const bool profile_open = !room->floor_points.empty() && room->floor_value >= size;
		const float fy = profile_open ? static_cast<float>(room->bottom) : floor_y(*room, ncx);
		const bool passes = (profile_open || room->floor_points.empty()) && through(*room, 3, ncx, size);
		if (vy > 0 && y + bbox.height > fy && !passes) {
			// the bottom edge sits on the floor line (C2-TERR-064)
			y = fy - bbox.height;
			const int32_t rebound = vy * (100 - rest) / 100;
			vx -= vx * rest / 500;
			// at rest when the rebound is no more than accg - accg x rest / 100 (C2-TERR-015,
			// C2-IMP-033): 10 for a star, 5 for rest 70, 0 for rain
			if ((o.attr & 128) && rebound <= accg - accg * rest / 100) {
				vx = vy = 0;
				s_awake.erase(o.uid.to_integral());
			} else {
				vy = -rebound;
			}
			collide(o, 3);
		} else if (vy < 0 && y < static_cast<float>(room->top) && !through(*room, 2, ncx, size)) {
			y = static_cast<float>(room->top);
			vy = -vy * (100 - rest) / 100;
			collide(o, 2);
		}
	} else if (y + bbox.height > static_cast<float>(world_height())) {
		y = static_cast<float>(world_height()) - bbox.height;
		vx = vy = 0;
		s_awake.erase(o.uid.to_integral());
	}
	// an object given its room's limits by `slim` is held inside them: a seed or spore doesn't
	// leave its room through a door (C2-PLANT-011)
	if (s_slimmed.count(o.uid.to_integral())) {
		const auto& lim = o.limit;
		if (x < static_cast<float>(lim.x)) {
			x = static_cast<float>(lim.x);
			vx = -vx * (100 - rest) / 100;
			collide(o, 0);
		} else if (x + bbox.width > static_cast<float>(lim.right())) {
			x = static_cast<float>(lim.right()) - bbox.width;
			vx = -vx * (100 - rest) / 100;
			collide(o, 1);
		}
		if (y < static_cast<float>(lim.y)) {
			y = static_cast<float>(lim.y);
			vy = -vy * (100 - rest) / 100;
			collide(o, 2);
		} else if (y + bbox.height > static_cast<float>(lim.bottom())) {
			y = static_cast<float>(lim.bottom()) - bbox.height;
			const int32_t rebound = std::abs(vy) * (100 - rest) / 100;
			if ((o.attr & 128) && rebound <= accg - accg * rest / 100) {
				vx = vy = 0;
				s_awake.erase(o.uid.to_integral());
			} else {
				vy = -rebound;
			}
			collide(o, 3);
		}
	}
	if (get(o.uid)) {
		rc.velocity_x = vx;
		rc.velocity_y = vy;
		o.set_position(x, y);
	}
}

// The physics step at the end of the tick (C2-TERR-010 to 013, C2-TICK-020 step 15): gravity on an
// awake attr 128 object, then air or water resistance on its speeds, so a fall speeds up to where
// the resistance equals accg. Only attr 128 is slowed; a vehicle or a rising body (without it)
// keeps its scripted speed.
void physics_forces(Object& o) {
	if (o.movement_status != MOVEMENT_AUTONOMOUS || o.as_creature() || !(o.attr & 128)) {
		return;
	}
	auto& rc = C2World::record(o);
	const bool gravity = !s_no_gravity.count(o.uid.to_integral());
	int32_t vx = rc.velocity_x, vy = rc.velocity_y;
	const int32_t aero = static_cast<int32_t>(rc.air_resistance);
	if (gravity) {
		vy += static_cast<int32_t>(rc.gravity);
	}
	const auto bbox = o.get_bbox();
	auto* now = C2World::room_at(bbox.x + bbox.width / 2, bbox.y + bbox.height / 2);
	const bool water = now && now->type == 2;
	vx = resist_speed(vx, water ? aero * 4 / 3 : aero);
	vy = resist_speed(vy, water ? aero * 2 : aero);
	auto& was = s_was_in_water[o.uid.to_integral()];
	if (water && !was) {
		vx = resist_speed(vx, aero * 4 / 3); // the one extra slowing on entering (C2-TERR-013)
		vy = resist_speed(vy, aero * 2);
	}
	was = water;
	rc.velocity_x = vx;
	rc.velocity_y = vy;
}

void physics_pass(void (*step)(Object&)) {
	std::vector<uint32_t> awake(s_awake.begin(), s_awake.end());
	for (auto id : awake) {
		auto* o = get(ObjectHandle::from_integral(id));
		if (!o) {
			s_awake.erase(id);
			continue;
		}
		step(*o);
	}
}

void physics_tick() {
	physics_pass(physics_forces);
}


// ---- events ----

void end_script(Running& r) {
	r.ended = true;
	if (r.event >= 64 && r.event <= 71) {
		if (auto* creature = get(r.ownr) ? get(r.ownr)->as_creature() : nullptr) {
			C2Creatures::involuntary_ended(*creature);
		}
	}
}

Result run_command(Running& r);

// C2-FIX-152: an install script that stops with an error takes back every object it made, so
// none is left with the default classifier
void abort_install(Running& r, const std::string& why) {
	if (!r.install) {
		return;
	}
	r.install = false;
	r.failed = true;
	size_t removed = 0;
	for (auto h : r.made) {
		if (get(h)) {
			g_engine_context.objects->destroy_later(h);
			s_killed.insert(h.to_integral());
			removed++;
		}
	}
	r.made.clear();
	fmt::print("error: the install script failed ({}); the {} objects it made were removed\n", why, removed);
	count_error("install failed");
}

// C2-FIX-166: when a script ends through an invalid reference, the owner's error script (event
// 255) starts with the failed object as FROM and OWNR
void raise_error_event(const Running& failed);

void run_turn(Running& r) {
	int32_t commands = 0;
	while (!r.ended) {
		if (r.ip >= r.text.size()) {
			end_script(r); // the text always ends in endm (C2-CAOS-043)
			return;
		}
		if (++commands > 100000) {
			// the runaway guard (C2-CAOS-075)
			fmt::print("error: the script of object {} {} {} ran too long without waiting, so it was stopped\n", r.family, r.genus, r.species);
			count_error("runaway");
			abort_install(r, "runaway");
			end_script(r);
			return;
		}
		const uint32_t start = r.ip;
		Result result;
		try {
			result = run_command(r);
		} catch (const InvalidReference&) {
			// silent: the script ends at once (C2-CAOS-082)
			count_error("invalid reference");
			abort_install(r, "invalid reference");
			end_script(r);
			raise_error_event(r);
			return;
		} catch (const std::exception& e) {
			fmt::print("error: script {} {} {} event {}: {} at {:?}\n", r.family, r.genus, r.species, r.event, e.what(), r.text.substr(start, 48));
			abort_install(r, e.what());
			end_script(r);
			return;
		}
		if (result == STOP) {
			end_script(r);
			return;
		}
		if (result == BLOCK) {
			r.ip = start; // tried again next turn
			return;
		}
		if (result == END_TURN && r.inst == 0) {
			return;
		}
	}
}

Running* start(Object* from, Object& to, int32_t event, const std::string& text, int32_t family, int32_t genus, int32_t species, int32_t p1, int32_t p2, bool new_place, ObjectHandle it = {}) {
	if (new_place && event != 255 && C2Fixes::on(C2Fixes::LOCK_PRIVATE)) {
		// C2-FIX-163 (OPT-off): the lock holds against private messages too
		for (auto& old : s_running) {
			if (!old.ended && old.ownr == to.uid && old.locked) {
				return nullptr;
			}
		}
	}
	if (!new_place) {
		for (auto& old : s_running) {
			if (old.ended || old.ownr != to.uid) {
				continue;
			}
			// C2-CAOS-061
			// A lock refuses every event but 255, the death script too, with no retry: a Norn that
			// dies in a locked script (the fall's collision) never runs it and its body stays for
			// ever (C2-IMP-032). With the Death always plays out rule the death script is let through.
			const bool death_passes = event == 72 && C2Fixes::on(C2Fixes::DEATH_OVERRIDES_LOCK);
			if (event == 9 || (old.locked && event != 255 && !death_passes)) {
				return nullptr;
			}
			end_script(old);
		}
	}
	Running r;
	r.text = text;
	if (r.text.size() < 4 || r.text.compare(r.text.size() - 4, 4, "endm") != 0) {
		r.text += ",endm";
	}
	r.ownr = to.uid;
	r.targ = to.uid;
	r.from = from ? from->uid : ObjectHandle();
	r.it = it; // the first turn runs at once
	r.p1 = p1;
	r.p2 = p2;
	r.family = family;
	r.genus = genus;
	r.species = species;
	r.event = event;
	s_running.push_back(std::move(r));
	Running& started = s_running.back();
	run_turn(started); // its first turn at once (C2-CAOS-060)
	return &started;
}

void raise_error_event(const Running& failed) {
	auto* owner = get(failed.ownr);
	if (!owner || failed.event == 255) {
		return; // never an error script for an error script
	}
	const auto& rc = C2World::record(*owner);
	const int32_t family = owner->family, genus = owner->genus, species = owner->as_creature() ? owner->species : rc.species;
	if (const std::string* text = find_script(family, genus, species, 255)) {
		start(owner, *owner, 255, *text, family, genus, species, 0, 0, false);
	}
}

void deliver(const Pending& m) {
	auto* to = get(m.to);
	if (!to) {
		return;
	}
	auto* from = get(m.from);
	const int32_t n = m.message;
	if (n >= 0 && n <= 5) {
		// the object's own handling, which raises the event (activate 1 raises 1, activate 2
		// raises 2, deactivate 0, hit 3, pickup 4, drop 5: C2-CAOS-051)
		g_engine_context.messages->deliver(*to, Message{m.from, m.to, MessageNumber(n)});
	} else if (n == 8) {
		raise(from, to, 7);
	} else if (n == 9) {
		// its own handler, no script
	} else if (n <= 12) {
		raise(from, to, n);
	} else {
		raise(from, to, n, -1, -1, -1, m.p1, m.p2, true);
	}
}

// ---- commands ----

using CommandFunc = std::function<Result(Running&)>;
std::unordered_map<std::string, CommandFunc> s_commands;

// C2-FIX-157, C2-FIX-165, C2-FIX-275: skipping reads the text as commands, not as bytes. A
// bracketed text is passed over whole, and the name a few commands take (a sound, a sprite file,
// a label, a sub-word) is passed over with its command, so four letters inside either never count.
// A word is whatever lies between separators; the commands themselves are not run.
bool is_separator(char c) {
	return c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// the next piece of the text: a bracketed text (tok "[]") or a run of characters
bool scan_token(const std::string& t, size_t& pos, std::string& tok, size_t& start) {
	while (pos < t.size() && is_separator(t[pos])) {
		pos++;
	}
	if (pos >= t.size()) {
		return false;
	}
	start = pos;
	if (t[pos] == '[') {
		const auto end = t.find(']', pos);
		pos = end == std::string::npos ? t.size() : end + 1;
		tok = "[]";
		return true;
	}
	while (pos < t.size() && !is_separator(t[pos]) && t[pos] != '[') {
		pos++;
	}
	tok = t.substr(start, pos - start);
	return true;
}

// how many names follow a command word (a name could spell doif, else, endi or next)
int name_arguments(const std::string& w) {
	static const std::set<std::string> one = {"gsub", "snde", "sndc", "sndl", "sndq", "sndf", "plds", "tokn", "mesg", "stim", "stm#", "bbd:", "sys:", "app:", "dde:"};
	return one.count(w) ? 1 : 0;
}

// the next word in a command position: leaves `pos` after it (after its names, but not after the
// label of a subr, which the caller reads)
bool scan_word(const std::string& t, size_t& pos, std::string& tok, size_t& start) {
	while (scan_token(t, pos, tok, start)) {
		if (tok == "[]") {
			continue;
		}
		int names = name_arguments(tok);
		if (tok == "new:") {
			size_t p = pos;
			std::string sub, ignored;
			size_t s0;
			if (scan_token(t, p, sub, s0) && sub != "[]") {
				pos = p;
				static const std::set<std::string> with_file = {"simp", "comp", "vhcl", "lift", "bkbd", "cbub", "cbtn"};
				names = with_file.count(sub) ? 1 : 0;
			}
		}
		std::string skipped;
		size_t s1;
		for (; names > 0 && scan_token(t, pos, skipped, s1); --names) {
		}
		return true;
	}
	return false;
}

size_t after_separator(const std::string& t, size_t pos) {
	return pos < t.size() ? pos + 1 : pos;
}

} // namespace

size_t skip_block_text(const std::string& t, size_t ip, bool stop_at_else) {
	int depth = 0;
	std::string tok;
	size_t pos = ip, start;
	while (scan_word(t, pos, tok, start)) {
		if (tok == "doif") {
			depth++;
		} else if (tok == "endi") {
			if (depth == 0) {
				return after_separator(t, pos);
			}
			depth--;
		} else if (tok == "else" && depth == 0 && stop_at_else) {
			return after_separator(t, pos);
		}
	}
	return t.size();
}

// for an enumeration with no match: past its own next, matching nested enumerations (the fix for
// C2-BUG-065); with no matching next, the end of the text, which ends the script
size_t skip_enum_text(const std::string& t, size_t ip) {
	int depth = 0;
	std::string tok;
	size_t pos = ip, start;
	while (scan_word(t, pos, tok, start)) {
		if (tok == "enum" || tok == "etch" || tok == "esee" || tok == "escn") {
			depth++;
		} else if (tok == "next" || tok == "nscn") {
			if (depth == 0) {
				return after_separator(t, pos);
			}
			depth--;
		}
	}
	return t.size();
}

// where the body of `subr label` starts, or npos (C2-FIX-275: only in a command position)
size_t find_subr_text(const std::string& t, const std::string& label) {
	std::string tok;
	size_t pos = 0, start;
	while (scan_word(t, pos, tok, start)) {
		if (tok == "subr") {
			std::string name;
			size_t s0;
			if (scan_token(t, pos, name, s0) && name == label) {
				return after_separator(t, pos);
			}
		}
	}
	return std::string::npos;
}

namespace {

void skip_block(Running& r, bool stop_at_else) {
	r.ip = static_cast<uint32_t>(skip_block_text(r.text, r.ip, stop_at_else));
}

bool condition(Running& r) {
	const int32_t a = value(r);
	const auto cmp = comparison(r);
	const int32_t b = value(r);
	if (cmp == "eq") return a == b;
	if (cmp == "ne") return a != b;
	if (cmp == "gt") return a > b;
	if (cmp == "lt") return a < b;
	if (cmp == "ge") return a >= b;
	if (cmp == "le") return a <= b;
	if (cmp == "bt") return (a & b) != 0;
	if (cmp == "bf") return (a & b) == 0;
	return false; // an unknown comparison is false (C2-CMD-007)
}

void push(Running& r, Frame f) {
	int used = 0;
	for (auto& x : r.stack) {
		used += x.slots();
	}
	if (used + f.slots() > 20) {
		throw ScriptError("the script's stack is full");
	}
	r.stack.push_back(std::move(f));
}

// writes a value word or variable (the lvalues of C2-CMD-004)
void write(Running& r, const std::string& w, int32_t v) {
	if (auto* c = cell(r, w)) {
		*c = v;
		return;
	}
	auto it = s_writes.find(w);
	if (it != s_writes.end()) {
		it->second(r, v);
		return;
	}
	count_error("lvalue " + w);
}

Result arithmetic(Running& r, const std::function<int32_t(int32_t, int32_t)>& op) {
	const auto w = word(r);
	const int32_t operand = value(r);
	write(r, w, op(read_word_value(r, w), operand));
	return NEXT;
}

void enum_start(Running& r, std::vector<ObjectHandle> found) {
	std::reverse(found.begin(), found.end());
	const ObjectHandle first = found.back();
	found.pop_back();
	Frame f{Frame::ENUM, r.ip};
	f.remaining = std::move(found);
	push(r, std::move(f));
	r.inst++;
	r.targ = first;
}

Result enumerate(Running& r, const std::function<bool(const Object&)>& also, const char* close = "next") {
	const int32_t f = value(r), g = value(r), s = value(r);
	auto found = find(f, g, s, also);
	if (found.empty()) {
		(void)close;
		r.ip = static_cast<uint32_t>(skip_enum_text(r.text, r.ip));
		r.targ = r.ownr;
		return NEXT;
	}
	enum_start(r, std::move(found));
	return NEXT;
}

Result enum_next(Running& r) {
	if (r.stack.empty() || r.stack.back().kind != Frame::ENUM) {
		throw ScriptError("next without enum");
	}
	auto& f = r.stack.back();
	while (!f.remaining.empty()) {
		const ObjectHandle h = f.remaining.back();
		f.remaining.pop_back();
		if (get(h)) {
			r.targ = h;
			r.ip = f.ip;
			return NEXT;
		}
	}
	r.stack.pop_back();
	r.inst = std::max(0, r.inst - 1);
	r.targ = r.ownr;
	return NEXT;
}

// what a command not written yet does with its arguments: reads them and does nothing
// ('v' value, 't' four-letter name, 's' [text])
Result skip_args(Running& r, const char* args, const std::string& name) {
	for (const char* a = args; *a; ++a) {
		if (*a == 'v') {
			value(r);
		} else if (*a == 't') {
			word(r);
		} else if (*a == 's') {
			bracket(r);
		}
	}
	count_error("not yet " + name);
	return NEXT;
}

template <typename T = SimpleObject>
T& new_simple(Running& r, const std::string& file, int32_t count, int32_t first, int32_t plane) {
	const auto& gallery = g_engine_context.images->get_image(file, first, count, ImageManager::IMAGE_SPR);
	auto handle = g_engine_context.objects->add<T>();
	auto* obj = static_cast<T*>(g_engine_context.objects->try_get(handle));
	obj->family = obj->genus = obj->species = 0;
	obj->movement_status = MOVEMENT_AUTONOMOUS;
	obj->attr = 0;
	obj->limit = Rect2i{0, 0, CREATURES1_WORLD_WIDTH, world_height()};
	obj->actv = ACTV_INACTIVE;
	obj->tick_value = 0;
	obj->timer_countdown = 0;
	obj->obv0 = obj->obv1 = obj->obv2 = 0;
	obj->z_order = plane;
	obj->click_bhvr = {-1, -1, -1};
	obj->touch_bhvr = 0;
	obj->part = DullPart(gallery, 0, 0, 0, plane);
	C2World::record(*obj);
	r.targ = handle;
	r.part = 0;
	r.made.push_back(handle);
	return *obj;
}

// the last lift made, which the call buttons made after it belong to (C2-CMD-045)
ObjectHandle s_last_lift;

template <typename T>
T& new_compound(Running& r, const std::string& file, int32_t count, int32_t first) {
	const auto& gallery = g_engine_context.images->get_image(file, first, count, ImageManager::IMAGE_SPR);
	ObjectHandle handle = g_engine_context.objects->add<T>();
	auto* obj = static_cast<T*>(g_engine_context.objects->try_get(handle));
	obj->family = obj->genus = obj->species = 0;
	obj->movement_status = MOVEMENT_AUTONOMOUS;
	obj->attr = 0;
	obj->limit = Rect2i{0, 0, CREATURES1_WORLD_WIDTH, world_height()};
	obj->actv = ACTV_INACTIVE;
	obj->tick_value = 0;
	obj->timer_countdown = 0;
	obj->obv0 = obj->obv1 = obj->obv2 = 0;
	obj->hotspots.fill(Rect2i{-1, -1, 0, 0});
	obj->functions_to_hotspots.fill(-1);
	obj->new_part_gallery = gallery;
	if (auto* veh = obj->as_vehicle()) {
		veh->xvel = veh->yvel = 0;
		veh->cabin = {};
		veh->bump = 0;
	}
	C2World::record(*obj);
	r.targ = handle;
	r.part = 0;
	r.made.push_back(handle);
	return *obj;
}

// The game's word list, for blackboards and `say#` (C2-CMD-105's default list)
const std::array<const char*, 82> DEFAULT_WORDS = {"stay", "push", "pull", "stop", "come", "run", "get", "drop", "why", "rest", "left", "right", "eat", "hit", "", "",
	"me", "hand", "button", "nature", "plant", "egg", "food", "drink", "dispensor", "implement", "cliff edge", "detritus", "medicine", "toy", "weather", "badplant",
	"nest", "badbug", "bug", "badcritter", "critter", "seed", "leaf", "root", "flower", "fruit", "mover", "lift", "computer", "mediabox", "message", "leftright",
	"incubator", "teleporter", "", "machine", "Norn", "Grendel", "Ettin", "Shee", "pain", "sad", "hungry", "cold", "hot", "tired", "sleepy", "lonely", "crowded",
	"scared", "bored", "angry", "friendly", "hurt", "choking", "thirsty", "stressed", "yes", "no", "look", "what", "very", "really", "seriously", "intensely", "extremely"};

void board_word(Blackboard& board, int32_t slot, int32_t id, const std::string& text) {
	if (slot >= 0 && static_cast<size_t>(slot) < board.word_count) {
		board.words[static_cast<size_t>(slot)] = {static_cast<uint32_t>(id), text.substr(0, Blackboard::MAX_WORD)};
	}
}

// Sets a text part of a compound bubble (`bbtx`, `bbt2`)
void bubble_text(Running& r, int32_t part, const std::string& text) {
	if (auto* bubble = dynamic_cast<CompoundBubble*>(&targ(r)); bubble && part >= 0 && part < 10) {
		bubble->texts[static_cast<size_t>(part)].text = text;
	}
}

// A call button's floor: the room surface at a point, added to the last lift (C2-CMD-045)
void register_button(Running& r, float x, float y) {
	auto* button = targ(r).as_call_button();
	auto* lift = get(s_last_lift) ? get(s_last_lift)->as_lift() : nullptr;
	const auto* room = C2World::room_at(x, y);
	if (!button || !lift || !room || lift->floors.size() >= 8) {
		return;
	}
	button->lift = s_last_lift;
	button->floor = static_cast<uint8_t>(lift->floors.size());
	lift->floors.push_back(static_cast<int32_t>(floor_y(*room, x)));
}

void define_commands() {
	auto& c = s_commands;
	// flow (C2-CMD-068 to C2-CMD-077)
	c["doif"] = [](Running& r) {
		if (!condition(r)) {
			skip_block(r, true);
		}
		return NEXT;
	};
	c["else"] = [](Running& r) {
		skip_block(r, false);
		return NEXT;
	};
	c["endi"] = [](Running&) { return NEXT; };
	c["loop"] = [](Running& r) {
		push(r, Frame{Frame::LOOP, r.ip});
		return NEXT;
	};
	c["untl"] = [](Running& r) {
		const bool done = condition(r);
		if (r.stack.empty() || r.stack.back().kind != Frame::LOOP) {
			throw ScriptError("untl without loop");
		}
		if (done) {
			r.stack.pop_back();
		} else {
			r.ip = r.stack.back().ip;
		}
		return NEXT;
	};
	c["ever"] = [](Running& r) {
		if (r.stack.empty() || r.stack.back().kind != Frame::LOOP) {
			throw ScriptError("ever without loop");
		}
		r.ip = r.stack.back().ip;
		return NEXT;
	};
	c["reps"] = [](Running& r) {
		const int32_t n = value(r);
		Frame f{Frame::REPS, r.ip};
		f.count = n;
		push(r, std::move(f));
		return NEXT;
	};
	c["repe"] = [](Running& r) {
		if (r.stack.empty() || r.stack.back().kind != Frame::REPS) {
			throw ScriptError("repe without reps");
		}
		auto& f = r.stack.back();
		if (--f.count > 0) {
			r.ip = f.ip;
		} else {
			r.stack.pop_back(); // the body has run at least once (C2-CMD-075)
		}
		return NEXT;
	};
	c["gsub"] = [](Running& r) {
		const auto label = word(r);
		const auto at = find_subr_text(r.text, label); // C2-FIX-275
		if (at == std::string::npos) {
			throw ScriptError("gsub to a missing subr " + label); // C2-FIX-159
		}
		push(r, Frame{Frame::GSUB, r.ip});
		r.ip = static_cast<uint32_t>(at);
		return NEXT;
	};
	c["retn"] = [](Running& r) {
		if (r.stack.empty() || r.stack.back().kind != Frame::GSUB) {
			throw ScriptError("retn without gsub");
		}
		r.ip = r.stack.back().ip;
		r.stack.pop_back();
		return NEXT;
	};
	c["subr"] = [](Running&) { return STOP; };
	c["stop"] = [](Running&) { return STOP; };
	c["endm"] = [](Running&) { return STOP; };
	c["wait"] = [](Running& r) {
		const uint32_t at = r.ip;
		const int32_t n = value(r);
		if (r.inst > 0) {
			return NEXT; // repeated n times in the turn (C2-CAOS-072)
		}
		if (!r.waiting) {
			if (n <= 0) {
				return NEXT; // C2-FIX-158: 0 or less is no wait (the original waits for ever)
			}
			r.waiting = true;
			r.wait_left = static_cast<uint32_t>(n);
		}
		if (--r.wait_left == 0) {
			r.waiting = false;
			return END_TURN;
		}
		r.ip = at;
		return BLOCK;
	};
	c["inst"] = [](Running& r) {
		r.inst++;
		return NEXT;
	};
	c["slow"] = [](Running& r) {
		if (r.inst > 0 && r.enum_depth() == 0) {
			if (--r.inst == 0) {
				return END_TURN;
			}
		}
		return NEXT;
	};
	c["lock"] = [](Running& r) {
		r.locked = true;
		return END_TURN;
	};
	c["unlk"] = [](Running& r) {
		r.locked = false;
		return END_TURN;
	};
	// the debug words log, as a new engine may (C2-CMD-077)
	c["dbgm"] = [](Running& r) {
		const auto text = bracket(r);
		if (std::getenv("OPENC2_SCRIPT_REPORT")) {
			fmt::print("C2 DBGM @{} {}\n", g_engine_context.world->tick, text);
		}
		return NEXT;
	};
	c["dbgv"] = [](Running& r) {
		const int32_t n = value(r);
		if (std::getenv("OPENC2_SCRIPT_REPORT")) {
			fmt::print("C2 DBGV @{} {}\n", g_engine_context.world->tick, n);
		}
		return END_TURN;
	};
	c["dbug"] = [](Running& r) {
		value(r);
		r.inst++;
		return NEXT;
	};

	// arithmetic (C2-CMD-008 to C2-CMD-014)
	c["setv"] = [](Running& r) {
		const auto w = word(r);
		if (w == "cls2") {
			const int32_t f = value(r), g = value(r), s = value(r);
			auto& o = targ(r);
			o.family = static_cast<uint8_t>(f);
			o.genus = static_cast<uint8_t>(g);
			o.species = static_cast<uint8_t>(s);
			auto& rc = C2World::record(o);
			rc.family = static_cast<uint8_t>(f);
			rc.genus = static_cast<uint8_t>(g);
			rc.species = static_cast<uint16_t>(s);
			return NEXT;
		}
		if (w == "door") {
			const int32_t dir = value(r), a = value(r), b = value(r), v = value(r);
			if (v > 0 && C2Fixes::on(C2Fixes::ICE_BRIDGE_HOLDS) && ((a == 215 && (b == 129 || b == 130)) || (b == 215 && (a == 129 || a == 130)))) {
				// C2-FIX-258: the ice bridge dissolves, but nobody falls with it: whoever is
				// on it is first put down at the nearer cliff (C2-TERR-032)
				const auto* west = C2World::room(129);
				const auto* east = C2World::room(130);
				if (west && east) {
					for (auto* o : *g_engine_context.objects) {
						auto* creature = o->as_creature();
						if (!creature || creature->carrier || creature->footx < std::min(west->left, east->left) || creature->footx >= std::max(west->right, east->right) || creature->footy < west->bottom - 24 || creature->footy > west->bottom + 1) {
							continue;
						}
						const int32_t left = std::min(west->left, east->left), right = std::max(west->right, east->right);
						const bool near_west = creature->footx - left < right - creature->footx;
						const float x = near_west ? static_cast<float>(left) - 6 : static_cast<float>(right) + 6;
						creature->move_ground_to(x, floor_under(x, static_cast<float>(west->bottom) - 8, 127).y);
					}
				}
			}
			// both sides (C2-CMD-083)
			const int32_t back[] = {1, 0, 3, 2};
			if (auto* d = find_door(dir, a, b)) {
				d->openness = static_cast<uint8_t>(v);
			}
			if (dir >= 0 && dir <= 3) {
				if (auto* d = find_door(back[dir], b, a)) {
					d->openness = static_cast<uint8_t>(v);
				}
			}
			return NEXT;
		}
		if (w == "musc") {
			const int32_t which = value(r), v = value(r);
			C2Music::set_setting(which, v);
			return NEXT;
		}
		if (w == "game") {
			const int32_t cat = value(r), var = value(r), v = value(r);
			C2World::set_game_flag(cat, var, v);
			return NEXT;
		}
		if (w == "pupt" || w == "puhl") {
			const int32_t pose = value(r), x = value(r), y = value(r);
			if (pose < -1 || pose > 255) {
				throw ScriptError(fmt::format("{} pose {} is out of range", w, pose)); // C2-FIX-162
			}
			if (Object* t = get(r.targ)) {
				auto& points = pick_points(*t, w == "puhl");
				if (pose < 0) {
					points.resize(std::max<size_t>(points.size(), 1));
					std::fill(points.begin(), points.end(), std::pair{x, y}); // the default for all poses
				} else {
					points.resize(std::max(points.size(), static_cast<size_t>(pose) + 2));
					points[static_cast<size_t>(pose) + 1] = {x, y};
				}
			}
			return NEXT;
		}
		if (w == "rmnd" || w == "rmnr") {
			value(r);
			value(r);
			value(r);
			value(r);
			count_error("not yet setv " + w);
			return NEXT;
		}
		write(r, w, value(r));
		return NEXT;
	};
	c["addv"] = [](Running& r) { return arithmetic(r, [](int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b)); }); };
	c["subv"] = [](Running& r) { return arithmetic(r, [](int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b)); }); };
	c["mulv"] = [](Running& r) { return arithmetic(r, [](int32_t a, int32_t b) { return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b)); }); };
	c["divv"] = [](Running& r) {
		return arithmetic(r, [](int32_t a, int32_t b) {
			if (b == 0 || (a == INT32_MIN && b == -1)) {
				throw ScriptError("division by zero"); // C2-CAOS-083
			}
			return a / b;
		});
	};
	c["modv"] = [](Running& r) {
		return arithmetic(r, [](int32_t a, int32_t b) {
			if (b == 0 || (a == INT32_MIN && b == -1)) {
				throw ScriptError("division by zero");
			}
			return a % b;
		});
	};
	c["andv"] = [](Running& r) { return arithmetic(r, [](int32_t a, int32_t b) { return a & b; }); };
	c["orrv"] = [](Running& r) { return arithmetic(r, [](int32_t a, int32_t b) { return a | b; }); };
	c["negv"] = [](Running& r) {
		const auto w = word(r);
		write(r, w, static_cast<int32_t>(0u - static_cast<uint32_t>(read_word_value(r, w))));
		return NEXT;
	};
	c["rndv"] = [](Running& r) {
		const auto w = word(r);
		const int32_t lo = value(r), hi = value(r);
		write(r, w, random_between(lo, hi));
		return NEXT;
	};

	// objects
	c["targ"] = [](Running& r) {
		const int32_t v = value(r);
		if (v != 0) {
			r.targ = from_unid(v); // a number with no object leaves no target (C2-CMD-019)
		}
		return NEXT;
	};
	c["part"] = [](Running& r) {
		r.part = value(r);
		return NEXT;
	};
	c["pose"] = [](Running& r) {
		const int32_t n = value(r);
		// a pose stops the animation, as in Creatures 1: the shipped scripts end a looping
		// animation with one (the drinks dispenser's anim [1234567R] ... pose 0)
		if (auto* creature = targ(r).as_creature()) {
			creature->set_pose_animation_clear(); // a pose ends an `anim` of poses
			if (n >= 0 && static_cast<size_t>(n) < creature->poses.size() && !creature->poses[static_cast<size_t>(n)].empty()) {
				creature->set_pose_number(n);
			}
			return END_TURN;
		}
		auto& part = targ_part(r);
		part.clear_animation();
		part.set_pose(n);
		return END_TURN;
	};
	c["base"] = [](Running& r) {
		const int32_t n = value(r);
		targ_part(r).set_base(n);
		return NEXT;
	};
	c["anim"] = [](Running& r) {
		const auto list = bracket(r);
		if (auto* creature = targ(r).as_creature()) {
			// on a creature each entry is a three-digit pose number (C2-CMD-038, C2-CAOS-073)
			if (list.empty()) {
				creature->set_pose_animation_clear();
			} else {
				try {
					creature->set_pose_animation(list);
				} catch (const std::exception& e) {
					throw ScriptError(e.what());
				}
			}
			return END_TURN;
		}
		auto& part = targ_part(r);
		if (list.empty()) {
			part.clear_animation();
		} else {
			part.set_animation(0, list);
		}
		return END_TURN;
	};
	c["over"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			return r.enum_depth() == 0 && creature->has_pose_animation() ? BLOCK : END_TURN;
		}
		if (r.enum_depth() == 0 && targ_part(r).has_animation()) {
			return BLOCK;
		}
		return END_TURN;
	};
	c["tick"] = [](Running& r) {
		const int32_t n = value(r);
		auto& o = targ(r);
		o.tick_value = n;
		o.timer_countdown = n;
		return NEXT;
	};
	c["bhvr"] = [](Running& r) {
		const int32_t click = value(r), touch = value(r);
		auto* simp = targ(r).as_simple_object();
		if (!simp) {
			throw InvalidReference();
		}
		switch (click) {
			case 1: simp->click_bhvr = {MESSAGE_ACTIVATE1, -1, -1}; break;
			case 2: simp->click_bhvr = {MESSAGE_ACTIVATE1, MESSAGE_ACTIVATE1, -1}; break;
			case 3: simp->click_bhvr = {MESSAGE_ACTIVATE1, MESSAGE_DEACTIVATE, -1}; break;
			case 4: simp->click_bhvr = {MESSAGE_ACTIVATE1, MESSAGE_ACTIVATE2, MESSAGE_DEACTIVATE}; break;
			default: simp->click_bhvr = {-1, -1, -1}; break;
		}
		simp->touch_bhvr = static_cast<uint8_t>(touch);
		return NEXT;
	};
	c["mvto"] = [](Running& r) {
		const int32_t x = value(r), y = value(r);
		s_slimmed.erase(targ(r).uid.to_integral());
		if (auto* creature = targ(r).as_creature()) {
			creature->move_ground_to(static_cast<float>(x), static_cast<float>(y));
			return END_TURN;
		}
		targ(r).set_position(static_cast<float>(x), static_cast<float>(y));
		wake(targ(r));
		return END_TURN;
	};
	c["mvby"] = [](Running& r) {
		const int32_t x = value(r), y = value(r);
		targ(r).add_position(static_cast<float>(x), static_cast<float>(y));
		wake(targ(r));
		return END_TURN;
	};
	c["mcrt"] = [](Running& r) {
		const int32_t x = value(r), y = value(r);
		auto& o = targ(r);
		// `mvto` after clearing the limits, out of any carrier or vehicle, and the limits worked
		// out again where it lands (C2-CMD-035)
		o.carrier = {};
		o.movement_status = MOVEMENT_AUTONOMOUS;
		s_slimmed.erase(o.uid.to_integral());
		o.limit = Rect2i{0, 0, CREATURES1_WORLD_WIDTH, world_height()};
		if (auto* creature = o.as_creature()) {
			creature->move_ground_to(static_cast<float>(x), static_cast<float>(y));
			creature->update_limits();
			return END_TURN;
		}
		o.set_position(static_cast<float>(x), static_cast<float>(y));
		if (auto* room = room_of(o)) {
			o.limit = Rect2i{room->left, room->top, room->right - room->left, room->bottom - room->top};
		}
		wake(o);
		return END_TURN;
	};
	c["slim"] = [](Running& r) {
		auto& o = targ(r);
		if (o.movement_status == MOVEMENT_MOUSEDRIVEN) {
			return NEXT;
		}
		o.movement_status = MOVEMENT_AUTONOMOUS;
		if (auto* room = room_of(o)) {
			o.limit = Rect2i{room->left, room->top, room->right - room->left, room->bottom - room->top};
			s_slimmed.insert(o.uid.to_integral());
		}
		return NEXT;
	};
	c["kill"] = [](Running& r) {
		const auto h = object_value(r);
		auto* o = get(h);
		if (!o || is_hand(*o)) {
			return NEXT;
		}
		s_killed.insert(h.to_integral());
		if (auto* creature = o->as_creature()) {
			C2History::removed(*creature); // C2-FIX-229
		}
		g_engine_context.objects->destroy_later(h);
		for (auto& other : s_running) {
			if (other.ownr == h) {
				end_script(other); // C2-CAOS-063
			}
		}
		return r.ownr == h ? STOP : END_TURN;
	};
	c["new:"] = [](Running& r) {
		const auto sub = word(r);
		if (sub == "simp") {
			const auto file = word(r);
			const int32_t count = value(r), first = value(r), plane = value(r);
			value(r); // clone: every object has its own pictures here
			new_simple(r, file, count, first, plane);
			return END_TURN;
		}
		if (sub == "comp" || sub == "vhcl" || sub == "lift" || sub == "bkbd" || sub == "cbub") {
			const auto file = word(r);
			const int32_t count = value(r), first = value(r);
			if (sub == "comp") {
				value(r); // clone
				new_compound<CompoundObject>(r, file, count, first);
			} else if (sub == "vhcl") {
				new_compound<Vehicle>(r, file, count, first);
			} else if (sub == "lift") {
				s_last_lift = new_compound<Lift>(r, file, count, first).uid;
				static_cast<Lift*>(get(s_last_lift))->align_cabin = false;
			} else if (sub == "bkbd") {
				auto& board = new_compound<Blackboard>(r, file, count, first);
				const uint32_t back = static_cast<uint32_t>(value(r)), chalk = static_cast<uint32_t>(value(r)), alias = static_cast<uint32_t>(value(r));
				board.word_count = board.words.size();
				board.text_x_position = static_cast<int8_t>(value(r));
				board.text_y_position = static_cast<int8_t>(value(r));
				board.charset_sprite = g_engine_context.images->get_charset_rgb(back, chalk, alias);
				if (auto* rc = dynamic_cast<sfc::BlackboardV2*>(&C2World::record(board))) {
					rc->colours = {back, chalk, alias};
				}
			} else {
				auto& bubble = new_compound<CompoundBubble>(r, file, count, first);
				bubble.first_string = value(r);
				bubble.charset = g_engine_context.images->get_charset_rgb(0, 0xFFFFFF, 0xC0C0C0);
			}
			return NEXT; // no turn ends until it has its first part (C2-CMD-040)
		}
		if (sub == "cbtn") {
			const auto file = word(r);
			const int32_t count = value(r), first = value(r), plane = value(r);
			new_simple<CallButton>(r, file, count, first, plane).lift = s_last_lift;
			return END_TURN;
		}
		if (sub == "part") {
			const int32_t partno = value(r), x = value(r), y = value(r), first = value(r), plane = value(r);
			auto* comp = targ(r).as_compound_object();
			if (!comp) {
				throw InvalidReference();
			}
			if (partno < 0 || partno > 9) {
				throw ScriptError(fmt::format("new: part {}", partno));
			}
			const float basex = comp->parts.empty() ? 0 : comp->parts[0].x();
			const float basey = comp->parts.empty() ? 0 : comp->parts[0].y();
			CompoundPart part;
			static_cast<DullPart&>(part) = DullPart(comp->new_part_gallery, first, basex + static_cast<float>(x), basey + static_cast<float>(y), plane);
			part.relx = x;
			part.rely = y;
			if (comp->parts.size() <= static_cast<size_t>(partno)) {
				comp->parts.resize(static_cast<size_t>(partno) + 1);
			}
			comp->parts[static_cast<size_t>(partno)] = std::move(part);
			r.part = partno;
			return END_TURN;
		}
		if (sub == "crea") {
			const int32_t moniker = value(r), sex = value(r);
			r.targ = C2Creatures::make(moniker_from_integer(moniker), sex);
			if (auto* creature = get(r.targ) ? get(r.targ)->as_creature() : nullptr) {
				C2History::born(*creature); // C2-HIST-021
				if (C2Fixes::on(C2Fixes::FIRST_DREAM)) {
					C2Creatures::set_dreaming(*creature, 1); // whatever made it (C2-FIX-240)
				}
				if (C2Fixes::on(C2Fixes::HATCHLING_RESERVE) && C2Creatures::chemical(*creature, 75) < 128) {
					C2Creatures::add_chemical(*creature, 75, 128 - C2Creatures::chemical(*creature, 75)); // C2-FIX-254
				}
			}
			r.part = 0;
			return END_TURN;
		}
		if (sub == "gene") {
			const int32_t mother = value(r), father = value(r);
			const auto child = C2Genetics::make_genome(moniker_from_integer(mother), father ? moniker_from_integer(father) : std::string());
			write(r, word(r), child.empty() ? 0 : moniker_to_integer(child));
			return END_TURN;
		}
		if (sub == "bbtx") {
			const int32_t n = value(r), x = value(r), y = value(r), width = value(r);
			if (auto* bubble = dynamic_cast<CompoundBubble*>(&targ(r)); bubble && n >= 0 && n < 10) {
				auto& text = bubble->texts[static_cast<size_t>(n)];
				text.used = true;
				text.x = x;
				text.y = y;
				text.width = width;
			}
			return END_TURN;
		}
		throw ScriptError("unknown new: " + sub);
	};

	// hot spots (C2-CMD-041)
	c["spot"] = [](Running& r) {
		const int32_t n = value(r), l = value(r), t = value(r), rt = value(r), b = value(r);
		auto* comp = targ(r).as_compound_object();
		if (n < 0 || n > 5) {
			throw ScriptError(fmt::format("spot {} is out of range", n)); // C2-FIX-162
		}
		if (comp) {
			comp->hotspots[static_cast<size_t>(n)] = Rect2i{l, t, rt - l, b - t};
		}
		return NEXT;
	};
	c["knob"] = [](Running& r) {
		const int32_t function = value(r), spot = value(r);
		auto* comp = targ(r).as_compound_object();
		if (function < 0 || function > 5) {
			throw ScriptError(fmt::format("knob {} is out of range", function)); // C2-FIX-162
		}
		if (comp) {
			comp->functions_to_hotspots[static_cast<size_t>(function)] = spot;
		}
		return NEXT;
	};

	// sound (C2-CMD-099, C2-CMD-100)
	auto play = [](Running& r, bool loop) {
		const auto name = word(r);
		auto& o = targ(r);
		C1ControlledSound sound = g_engine_context.sounds->play_controlled_sound(name, o.get_bbox(), loop);
		if (sound) {
			o.current_sound.fade_out();
			o.current_sound = std::move(sound);
		}
		return NEXT;
	};
	c["snde"] = [play](Running& r) { return play(r, false); };
	c["sndc"] = [play](Running& r) { return play(r, false); };
	c["sndl"] = [play](Running& r) { return play(r, true); };
	c["stpc"] = [](Running& r) {
		targ(r).current_sound.stop();
		return NEXT;
	};
	c["fade"] = [](Running& r) {
		targ(r).current_sound.fade_out();
		return NEXT;
	};

	// messages (C2-CMD-049, C2-CMD-050)
	c["mesg"] = [](Running& r) {
		const auto sub = word(r);
		ownr(r);
		if (sub == "writ") {
			const auto to = object_value(r);
			const int32_t m = value(r);
			send(r.ownr, to, m);
			return NEXT;
		}
		if (sub == "wrt+") {
			const auto to = object_value(r);
			const int32_t m = value(r), p1 = value(r), p2 = value(r), delay = value(r);
			send(r.ownr, to, m, p1, p2, delay);
			return NEXT;
		}
		value(r);
		count_error("not yet mesg " + sub);
		return NEXT;
	};
	// stimuli reach creatures only; there are none yet (step 2)
	c["stim"] = [](Running& r) {
		const auto sub = word(r);
		Object* to = sub == "writ" ? get(object_value(r)) : nullptr;
		C2Creatures::Stimulus s;
		s.significance = static_cast<uint8_t>(value(r));
		s.input = static_cast<uint8_t>(value(r));
		s.intensity = static_cast<uint8_t>(value(r));
		s.flags = static_cast<uint8_t>(value(r));
		for (size_t i = 0; i < 4; ++i) {
			s.chemicals[i] = static_cast<uint8_t>(value(r));
			s.amounts[i] = static_cast<uint8_t>(value(r));
		}
		const auto reach = sub == "writ" ? C2Creatures::STIM_WRIT : sub == "shou" ? C2Creatures::STIM_SHOU : sub == "sign" ? C2Creatures::STIM_SIGN : C2Creatures::STIM_TACT;
		C2Creatures::send_stimulus(ownr(r), reach, to ? to->as_creature() : nullptr, s);
		return NEXT;
	};
	c["stm#"] = [](Running& r) {
		const auto sub = word(r);
		Object* to = sub == "writ" ? get(object_value(r)) : &targ(r);
		const int32_t number = value(r);
		if (auto* creature = to ? to->as_creature() : nullptr) {
			C2Creatures::numbered_stimulus(*creature, number, get(r.ownr));
		}
		return NEXT;
	};
	// a creature's own actions (C2-CMD-060, C2-CMD-063, C2-CMD-064)
	c["impt"] = [](Running& r) {
		const int32_t n = value(r);
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::set_importance(*creature, n);
		}
		return NEXT;
	};
	c["done"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::action_done(*creature);
		}
		return NEXT;
	};
	c["ltcy"] = [](Running& r) {
		const int32_t action = value(r), lo = value(r), hi = value(r);
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::set_latency(*creature, action, lo, hi);
		}
		return NEXT;
	};
	c["aim:"] = [](Running& r) {
		const int32_t n = value(r);
		if (auto* creature = targ(r).as_creature()) {
			creature->aim_action = n;
		}
		return NEXT;
	};
	c["aslp"] = [](Running& r) {
		const int32_t n = value(r);
		if (auto* creature = targ(r).as_creature()) {
			creature->asleep = n != 0;
		}
		return NEXT;
	};
	c["mate"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::mate(*creature);
		}
		return NEXT;
	};
	c["drea"] = [](Running& r) {
		const int32_t n = value(r);
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::set_dreaming(*creature, n);
		}
		return NEXT;
	};
	c["walk"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::choose_gait(*creature);
		}
		return END_TURN;
	};
	const auto approach = [](Running& r) {
		const uint32_t start = r.ip - 5;
		auto* creature = targ(r).as_creature();
		if (!creature) {
			return END_TURN;
		}
		auto* it = C2Creatures::attended(*creature);
		if (!it) {
			C2Creatures::stop_walking(*creature);
			C2Creatures::action_done(*creature);
			return STOP;
		}
		const float d = C2Creatures::attended_distance(*creature);
		if (d <= 54) {
			C2Creatures::stop_walking(*creature);
			return NEXT;
		}
		if (!C2Creatures::walking(*creature)) {
			C2Creatures::choose_gait(*creature);
		}
		r.ip = start; // waits here, turn after turn (C2-ACT-022)
		return END_TURN;
	};
	c["appr"] = approach;
	c["APPR"] = approach;
	c["touc"] = [](Running& r) {
		auto* creature = targ(r).as_creature();
		if (creature && !C2Creatures::attended(*creature)) {
			C2Creatures::action_done(*creature);
			return STOP;
		}
		return END_TURN;
	};
	c["drop"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			drop_carried(*creature);
		}
		return END_TURN;
	};
	c["snez"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::sneeze(*creature);
		}
		return NEXT;
	};
	c["injr"] = [](Running& r) {
		const int32_t organ = value(r), amount = value(r);
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::injure(*creature, organ, amount);
		}
		return NEXT;
	};
	c["trig"] = [](Running& r) {
		const int32_t lobe = value(r), cell = value(r), amount = value(r);
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::fire_neuron(*creature, lobe, cell, amount);
		}
		return NEXT;
	};
	c["say#"] = [](Running& r) {
		const int32_t slot = value(r);
		if (auto* creature = targ(r).as_creature(); creature && slot >= 0) {
			C2Creatures::say_word(*creature, static_cast<size_t>(slot));
		}
		return NEXT;
	};
	c["say$"] = [](Running& r) {
		const auto text = bracket(r);
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::say_text(*creature, text);
		}
		return NEXT;
	};
	c["sayn"] = [](Running& r) {
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::say_need(*creature);
		}
		return NEXT;
	};
	c["spas"] = [](Running& r) {
		auto* vehicle = get(object_value(r));
		auto* passenger = get(object_value(r));
		if (vehicle && passenger) {
			// a pick-up message from the vehicle: the normal loading (cabin limits, plane) and the
			// creature's pick-up event (C2-CMD-043)
			if (auto* creature = passenger->as_creature(); creature && vehicle->as_vehicle()) {
				vehicle->vehicle_load_creature(*creature);
				raise(vehicle, passenger, 4);
			} else {
				passenger->carrier = vehicle->uid;
				passenger->movement_status = MOVEMENT_INVEHICLE;
			}
		}
		return NEXT;
	};
	c["chem"] = [](Running& r) {
		const int32_t n = value(r), amount = value(r);
		if (n < 0 || n > 255) {
			throw ScriptError(fmt::format("chem {} is out of range", n)); // C2-FIX-162
		}
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::add_chemical(*creature, n, amount); // C2-FIX-161: signed, held to 0..255
		}
		return NEXT;
	};

	// finding objects (C2-CMD-053, C2-CMD-055)
	c["enum"] = [](Running& r) { return enumerate(r, [](const Object&) { return true; }); };
	c["etch"] = [](Running& r) {
		auto& me = ownr(r);
		return enumerate(r, [&me](const Object& o) { return &o != &me && touching(me, o); });
	};
	c["esee"] = [](Running& r) {
		auto& me = ownr(r);
		return enumerate(r, [&me](const Object& o) { return &o != &me && can_see(me, o); });
	};
	c["next"] = enum_next;
	// `escn f g s ... nscn`: the same loop over the scenery objects, family 1, which `enum` leaves
	// out (C2-CMD-053)
	c["escn"] = [](Running& r) {
		const int32_t f = value(r), g = value(r), sp = value(r);
		std::vector<ObjectHandle> found;
		for (auto* o : *g_engine_context.objects) {
			if (o->family == 1 && !s_killed.count(o->uid.to_integral()) && matches(*o, f, g, sp)) {
				found.push_back(o->uid);
			}
		}
		if (found.empty()) {
			r.ip = static_cast<uint32_t>(skip_enum_text(r.text, r.ip));
			r.targ = r.ownr;
			return NEXT;
		}
		enum_start(r, std::move(found));
		return NEXT;
	};
	c["nscn"] = enum_next;
	c["rtar"] = [](Running& r) {
		const int32_t f = value(r), g = value(r), s = value(r);
		auto found = find(f, g, s, [](const Object&) { return true; });
		r.targ = found.empty() ? ObjectHandle() : found[static_cast<size_t>(random_between(0, static_cast<int32_t>(found.size()) - 1))];
		return NEXT;
	};
	c["star"] = [](Running& r) {
		const int32_t f = value(r), g = value(r), s = value(r);
		auto& me = ownr(r);
		auto found = find(f, g, s, [&me](const Object& o) { return &o != &me && can_see(me, o); });
		r.targ = found.empty() ? ObjectHandle() : found[static_cast<size_t>(random_between(0, static_cast<int32_t>(found.size()) - 1))];
		return NEXT;
	};

	// vehicles (C2-CMD-042, C2-CMD-043)
	c["cabn"] = [](Running& r) {
		const int32_t l = value(r), t = value(r), rt = value(r), b = value(r);
		if (auto* v = targ(r).as_vehicle()) {
			v->cabin = Rect2i{l, t, rt - l, b - t};
		}
		return NEXT;
	};
	c["gpas"] = [](Running& r) {
		targ(r).vehicle_grab_passengers();
		return NEXT;
	};
	c["dpas"] = [](Running& r) {
		targ(r).vehicle_drop_passengers();
		return NEXT;
	};
	c["dps2"] = [](Running& r) {
		value(r);
		targ(r).vehicle_drop_passengers();
		return NEXT;
	};
	c["tele"] = [](Running& r) {
		const int32_t x = value(r), y = value(r);
		targ(r).vehicle_teleport_passengers(static_cast<float>(x), static_cast<float>(y));
		return NEXT;
	};

	// camera (C2-CMD-104 to C2-CMD-107)
	c["sys:"] = [](Running& r) {
		const auto sub = word(r);
		if (sub == "cmra") {
			const int32_t x = value(r), y = value(r);
			g_engine_context.viewport->set_scroll_position(x, y);
		} else if (sub == "cmrp") {
			const int32_t x = value(r), y = value(r);
			g_engine_context.viewport->set_scroll_position(x, y);
		} else if (sub == "camt") {
			auto& o = targ(r);
			g_engine_context.viewport->centre_on(centre_x(o), centre_y(o));
		} else if (sub == "wtop") {
		} else if (sub == "cmnd") {
			// a menu command; 32777 is the teach-all-words power-up, on the selected
			// creature, which the Stone of Knowledge issues (C2-LANG-044)
			const int32_t command = value(r);
			if (command == 32777) {
				if (auto* norn = get(g_engine_context.world->current_norn); norn && norn->as_creature()) {
					C2Creatures::teach_everything(*norn->as_creature());
				}
			}
		} else if (sub == "dmap") {
			value(r);
		} else if (sub == "wpos" || sub == "edit") {
			for (int i = 0; i < 4; ++i) {
				value(r);
			}
		} else if (sub == "grnd") {
			value(r);
			value(r);
		} else {
			count_error("not yet sys: " + sub);
		}
		return END_TURN;
	};
	c["dde:"] = [](Running& r) {
		const auto sub = word(r);
		if (sub == "putv") {
			value(r);
		} else if (sub == "puts") {
			bracket(r);
		} else if (sub == "hatc") {
			C2History::count(C2History::GEN1_EGGS); // C2-HIST-040
		} else if (sub == "negg") {
			C2History::count(C2History::NATURAL_EGGS);
		} else if (sub == "died") {
			C2History::count(C2History::DEATHS);
			C2History::count(C2History::ALIVE, -1);
		} else if (sub == "live") {
			C2History::count(C2History::ALIVE);
		} else if (sub != "panc") {
			count_error("not yet dde: " + sub);
		}
		return END_TURN;
	};

	// events on the event bar, and the creature commands: creatures come in step 2
	c["evnt"] = [](Running& r) { value(r); return NEXT; };
	c["rmev"] = [](Running& r) { value(r); return NEXT; };
	struct Stub {
		const char* name;
		const char* args;
		bool ends_turn;
	};
	for (auto s : std::initializer_list<Stub>{
			 {"poin", "", true},
			 {"fire", "vvv", false},
			 {"kmsg", "vvv", false}, {"bble", "svvv", false},
			 {"sndq", "tv", false}, {"sndf", "t", false},
			 {"plds", "t", false}, {"sndv", "s", false}, {"edit", "", true}, {"vrsn", "v", false},
			 {"asea", "", false}, {"teco", "", false},
			 {"rclr", "", false}, {"rmsc", "vvs", false}, {"prld", "s", false}, {"exec", "ss", true},
			 {"tool", "sssv", true}, {"delr", "v", false}, {"deln", "vv", false}, {"rain", "vv", false}}) {
		c[s.name] = [s](Running& r) {
			skip_args(r, s.args, s.name);
			return s.ends_turn ? END_TURN : NEXT;
		};
	}
	c["bbtx"] = [](Running& r) {
		const int32_t part = value(r), string = value(r);
		auto* bubble = dynamic_cast<CompoundBubble*>(&targ(r));
		// the bubble's own string table entry, 33,013 + its `new: cbub` number, and the text at
		// position `string#` (from 0) among that entry's |-separated texts (C2-CMD-047)
		std::string text;
		if (bubble) {
			const std::string entry = C2Strings::message(bubble->first_string + 1);
			size_t from = 0;
			for (int32_t i = 0; i < string && from != std::string::npos; ++i) {
				from = entry.find('|', from);
				from = from == std::string::npos ? from : from + 1;
			}
			if (from != std::string::npos) {
				const size_t to = entry.find('|', from);
				text = entry.substr(from, to == std::string::npos ? std::string::npos : to - from);
			}
		}
		bubble_text(r, part, text);
		return NEXT;
	};
	c["bbfd"] = [](Running& r) {
		// the colour a text part fades to: the text is simply drawn in it
		const int32_t part = value(r), red = value(r), green = value(r), blue = value(r);
		if (auto* bubble = dynamic_cast<CompoundBubble*>(&targ(r)); bubble && part >= 0 && part < 10) {
			const uint32_t colour = static_cast<uint32_t>(red) << 16 | static_cast<uint32_t>(green) << 8 | static_cast<uint32_t>(blue);
			bubble->charset = g_engine_context.images->get_charset_rgb(0, colour, colour);
		}
		return NEXT;
	};
	c["bbt2"] = [](Running& r) {
		const int32_t part = value(r);
		bubble_text(r, part, bracket(r));
		return NEXT;
	};
	c["cbrg"] = [](Running& r) {
		register_button(r, centre_x(targ(r)), centre_y(targ(r)));
		return NEXT;
	};
	c["cbrx"] = [](Running& r) {
		const int32_t x = value(r), y = value(r);
		register_button(r, static_cast<float>(x), static_cast<float>(y));
		return NEXT;
	};
	c["bbd:"] = [](Running& r) {
		const auto sub = word(r);
		auto* board = targ(r).as_blackboard();
		if (!board) {
			throw InvalidReference();
		}
		// the board's current word is ov00 (C2-CMD-046)
		const int32_t current = C2World::record(*board).vars[0];
		if (sub == "vocb") {
			const int32_t bs = value(r), vs = value(r), cnt = value(r);
			for (int32_t i = 0; i < cnt; ++i) {
				if (vs + i >= 0 && static_cast<size_t>(vs + i) < DEFAULT_WORDS.size()) {
					board_word(*board, bs + i, vs + i, DEFAULT_WORDS[static_cast<size_t>(vs + i)]);
				}
			}
		} else if (sub == "vcb1") {
			const int32_t wi = value(r), vi = value(r);
			if (wi < 0 || wi > 47) {
				throw ScriptError(fmt::format("bbd: vcb1 {} is out of range", wi)); // C2-FIX-162
			}
			if (vi >= 0 && static_cast<size_t>(vi) < DEFAULT_WORDS.size()) {
				board_word(*board, wi, vi, DEFAULT_WORDS[static_cast<size_t>(vi)]);
			}
		} else if (sub == "word") {
			const int32_t index = value(r), id = value(r);
			if (index < 0 || index > 47) {
				throw ScriptError(fmt::format("bbd: word {} is out of range", index)); // C2-FIX-162
			}
			board_word(*board, index, id, bracket(r));
		} else if (sub == "show") {
			if (value(r) != 0 && current >= 0 && static_cast<size_t>(current) < board->word_count) {
				board->blackboard_show_word(current);
			} else {
				board->blackboard_hide_word();
			}
		} else if (sub == "emit") {
			if (value(r) == 0) {
				board->blackboard_emit_eyesight(current);
			} else {
				board->blackboard_emit_earshot(current);
			}
		} else if (sub == "edit") {
			value(r);
		} else {
			count_error("bbd: " + sub);
			throw ScriptError("unknown bbd: " + sub);
		}
		return NEXT;
	};
	c["room"] = [](Running& r) {
		for (int i = 0; i < 18; ++i) {
			const int32_t n = value(r);
			if (i == 0 && (n < 0 || n > 299)) {
				throw ScriptError(fmt::format("room {} is out of range", n)); // C2-FIX-162
			}
		}
		count_error("not yet room");
		return END_TURN;
	};
	c["ssfc"] = [](Running& r) {
		value(r);
		const int32_t n = value(r);
		for (int32_t i = 0; i < 2 * n; ++i) {
			value(r);
		}
		count_error("not yet ssfc");
		return NEXT;
	};
	c["scrp"] = [](Running& r) {
		const int32_t f = value(r), g = value(r), s = value(r), e = value(r);
		store(f, g, s, e, r.text.substr(r.ip));
		return STOP; // C2-CAOS-041
	};
	c["scrx"] = [](Running& r) {
		const int32_t f = value(r), g = value(r), s = value(r), e = value(r);
		const auto key = key_of(f, g, s, e);
		s_store.erase(key);
		s_store_order.erase(std::remove(s_store_order.begin(), s_store_order.end(), key), s_store_order.end());
		return NEXT;
	};
}

void define_values() {
	auto& v = s_values;
	auto& w = s_writes;
	auto object_word = [&v](const char* name, std::function<ObjectHandle(Running&)> f) {
		v[name] = [f](Running& r) { return unid(f(r)); };
	};
	object_word("targ", [](Running& r) { return r.targ; });
	object_word("ownr", [](Running& r) { return r.ownr; });
	object_word("from", [](Running& r) { return r.from; });
	object_word("_it_", [](Running& r) { return r.it; });
	object_word("attn", [](Running& r) { return r.it; });
	object_word("pntr", [](Running&) { return g_engine_context.pointer->m_pointer_tool; });
	object_word("norn", [](Running&) { return g_engine_context.world->current_norn; });
	object_word("carr", [](Running& r) { return ownr(r).carrier; });
	object_word("tcar", [](Running& r) { return targ(r).carrier; });
	object_word("objp", [](Running& r) { return targ(r).objp; });
	object_word("exec", [](Running&) { return ObjectHandle(); });
	object_word("edit", [](Running&) { return ObjectHandle(); });
	w["objp"] = [](Running& r, int32_t x) { targ(r).objp = from_unid(x); };
	w["norn"] = [](Running&, int32_t x) { g_engine_context.world->current_norn = from_unid(x); };
	v["_p1_"] = [](Running& r) { return r.p1; };
	v["_p2_"] = [](Running& r) { return r.p2; };
	v["unid"] = [](Running& r) { return unid(targ(r).uid); };
	v["xist"] = [](Running& r) { return get(object_value(r)) ? 1 : 0; };
	v["fmly"] = [](Running& r) { return static_cast<int32_t>(targ(r).family); };
	v["gnus"] = [](Running& r) { return static_cast<int32_t>(targ(r).genus); };
	v["spcs"] = [](Running& r) { return static_cast<int32_t>(targ(r).as_creature() ? targ(r).species : C2World::record(targ(r)).species); };
	v["totl"] = [](Running& r) {
		const int32_t f = value(r), g = value(r), s = value(r);
		int32_t n = 0;
		for (auto* o : *g_engine_context.objects) {
			// C2-FIX-242: with the limit switch on, a dead Norn isn't counted
			const auto* creature = o->as_creature();
			const bool dead_norn = creature && creature->dead && C2Fixes::on(C2Fixes::NORN_LIMIT);
			n += !s_killed.count(o->uid.to_integral()) && !dead_norn && matches(*o, f, g, s);
		}
		return n;
	};
	v["touc"] = [](Running& r) {
		auto* a = get(object_value(r));
		auto* b = get(object_value(r));
		return a && b && touching(*a, *b) ? 1 : 0;
	};
	v["tokn"] = [](Running& r) {
		const auto t = word(r);
		int32_t n = 0;
		for (size_t i = 0; i < 4 && i < t.size(); ++i) {
			n |= static_cast<int32_t>(static_cast<unsigned char>(t[i])) << (8 * i);
		}
		return n;
	};

	// properties
	v["attr"] = [](Running& r) { return static_cast<int32_t>(C2World::record(targ(r)).attr); };
	w["attr"] = [](Running& r, int32_t x) {
		auto& o = targ(r);
		o.attr = static_cast<uint8_t>(x);
		C2World::record(o).attr = static_cast<uint32_t>(x);
	};
	v["actv"] = [](Running& r) { return static_cast<int32_t>(targ(r).actv); };
	w["actv"] = [](Running& r, int32_t x) { targ(r).actv = ActiveFlag(static_cast<uint8_t>(x)); };
	v["movs"] = [](Running& r) { return static_cast<int32_t>(targ(r).movement_status); };
	w["movs"] = [](Running& r, int32_t x) { targ(r).movement_status = MovementStatus(x); };
	auto rec_byte = [&v, &w](const char* name, uint8_t sfc::ObjectV2::* field) {
		v[name] = [field](Running& r) { return static_cast<int32_t>(rec(r).*field); };
		w[name] = [field](Running& r, int32_t x) { rec(r).*field = static_cast<uint8_t>(x); };
	};
	rec_byte("size", &sfc::ObjectV2::size);
	rec_byte("thrt", &sfc::ObjectV2::threat);
	auto rec_u32 = [&v, &w](const char* name, uint32_t sfc::ObjectV2::* field) {
		v[name] = [field](Running& r) { return static_cast<int32_t>(rec(r).*field); };
		w[name] = [field](Running& r, int32_t x) { rec(r).*field = static_cast<uint32_t>(x); };
	};
	rec_u32("rnge", &sfc::ObjectV2::range);
	rec_u32("accg", &sfc::ObjectV2::gravity);
	rec_u32("aero", &sfc::ObjectV2::air_resistance);
	rec_u32("rest", &sfc::ObjectV2::restitution);
	v["velx"] = [](Running& r) { return rec(r).velocity_x; };
	v["vely"] = [](Running& r) { return rec(r).velocity_y; };
	w["velx"] = [](Running& r, int32_t x) { rec(r).velocity_x = x; wake(targ(r)); };
	w["vely"] = [](Running& r, int32_t x) { rec(r).velocity_y = x; wake(targ(r)); };
	v["grav"] = [](Running& r) {
		const auto& o = targ(r);
		return s_awake.count(o.uid.to_integral()) && (o.attr & 128) && !s_no_gravity.count(o.uid.to_integral()) ? 1 : 0;
	};
	w["grav"] = [](Running& r, int32_t x) {
		const auto id = targ(r).uid.to_integral();
		if (x != 0) {
			s_no_gravity.erase(id);
			wake(targ(r));
		} else {
			s_no_gravity.insert(id);
		}
	};
	v["wall"] = [](Running& r) { auto it = s_wall.find(targ(r).uid.to_integral()); return it == s_wall.end() ? 4 : it->second; };
	// `frzn` (C2-CMD-031, C2-IMP-046): the object's flags byte, 1 "can be frozen" (every agent),
	// 2 frozen; a non-zero write freezes only an object that can be frozen, any other clears it
	v["frzn"] = [](Running& r) { return (rec(r).flags & 3) == 3 ? 1 : 0; };
	w["frzn"] = [](Running& r, int32_t x) {
		auto& flags = rec(r).flags;
		flags = static_cast<uint8_t>(x != 0 && (flags & 1) ? flags | 2 : flags & ~2);
	};
	v["lacb"] = [](Running& r) { auto* l = targ(r).as_lift(); return l ? static_cast<int32_t>(l->align_cabin) : 0; };
	w["lacb"] = [](Running& r, int32_t x) { if (auto* l = targ(r).as_lift()) l->align_cabin = x != 0; };
	v["xvec"] = [](Running& r) { auto* veh = targ(r).as_vehicle(); return veh ? static_cast<int32_t>(veh->xvel * 256) : 0; };
	v["yvec"] = [](Running& r) { auto* veh = targ(r).as_vehicle(); return veh ? static_cast<int32_t>(veh->yvel * 256) : 0; };
	w["xvec"] = [](Running& r, int32_t x) { if (auto* veh = targ(r).as_vehicle()) veh->xvel = static_cast<float>(x) / 256.f; };
	w["yvec"] = [](Running& r, int32_t x) { if (auto* veh = targ(r).as_vehicle()) veh->yvel = static_cast<float>(x) / 256.f; };
	v["bump"] = [](Running& r) { auto* veh = targ(r).as_vehicle(); return veh ? static_cast<int32_t>(veh->bump) : 0; };
	v["tick"] = [](Running& r) { return targ(r).timer_countdown; };
	v["pose"] = [](Running& r) { return targ_part(r).pose(); };

	// position (C2-CMD-034)
	v["posx"] = [](Running& r) { return static_cast<int32_t>(centre_x(targ(r))); };
	v["posy"] = [](Running& r) { return static_cast<int32_t>(centre_y(targ(r))); };
	v["posl"] = [](Running& r) { return static_cast<int32_t>(targ(r).get_bbox().x); };
	v["post"] = [](Running& r) { return static_cast<int32_t>(targ(r).get_bbox().y); };
	v["posr"] = [](Running& r) { auto b = targ(r).get_bbox(); return static_cast<int32_t>(b.x + b.width); };
	v["posb"] = [](Running& r) { auto b = targ(r).get_bbox(); return static_cast<int32_t>(b.y + b.height); };
	v["wdth"] = [](Running& r) { return static_cast<int32_t>(targ(r).get_bbox().width); };
	v["hght"] = [](Running& r) { return static_cast<int32_t>(targ(r).get_bbox().height); };
	v["relx"] = [](Running& r) {
		auto* a = get(r.targ);
		auto* b = get(r.ownr);
		return a && b ? static_cast<int32_t>(centre_x(*a) - centre_x(*b)) : 0;
	};
	v["rely"] = [](Running& r) {
		auto* a = get(r.targ);
		auto* b = get(r.ownr);
		return a && b ? static_cast<int32_t>(centre_y(*a) - centre_y(*b)) : 0;
	};
	v["liml"] = [](Running& r) { return targ(r).limit.x; };
	v["limt"] = [](Running& r) { return targ(r).limit.y; };
	v["limr"] = [](Running& r) { return targ(r).limit.right(); };
	v["limb"] = [](Running& r) { return targ(r).limit.bottom(); };

	// creatures: none yet (step 2)
	for (const char* name : {"cage", "dead", "uncs", "aslp", "baby", "ins#", "dirn", "monk", "orgn", "neid", "camn", "gend", "drv!"}) {
		v[name] = [name](Running& r) { return creature_value(r, name); };
	}
	v["chem"] = [](Running& r) {
		const int32_t n = value(r);
		if (n < 0 || n > 255) {
			throw ScriptError(fmt::format("chem {} is out of range", n)); // C2-FIX-162
		}
		auto* creature = targ(r).as_creature();
		return creature ? C2Creatures::chemical(*creature, n) : 0;
	};
	v["driv"] = [](Running& r) {
		const int32_t n = value(r);
		if (n < 0 || n > 16) {
			throw ScriptError(fmt::format("driv {} is out of range", n)); // C2-FIX-162
		}
		auto* creature = targ(r).as_creature();
		return creature ? C2Creatures::drive(*creature, n) : 0;
	};
	// `crea m`: the unid of the creature whose moniker is m, 0 if none (C2-CMD-056)
	v["crea"] = [](Running& r) {
		const std::string moniker = moniker_from_integer(value(r));
		for (auto* o : *g_engine_context.objects) {
			if (auto* c = o->as_creature(); c && c->moniker == moniker && !s_killed.count(o->uid.to_integral())) {
				return unid(o->uid);
			}
		}
		return 0;
	};
	v["lcus"] = [](Running& r) { for (int i = 0; i < 4; ++i) value(r); return creature_value(r, "lcus"); };
	w["baby"] = [](Running& r, int32_t x) {
		if (auto* creature = targ(r).as_creature()) {
			C2Creatures::set_baby(*creature, x);
		}
	};

	// rooms (C2-CMD-078 to C2-CMD-085)
	auto room_word = [&v, &w](const char* name, uint8_t sfc::CRoomV2::* field) {
		v[name] = [field](Running& r) { return room_byte(r, field); };
		w[name] = [field](Running& r, int32_t x) {
			if (auto* room = room_of(targ(r))) {
				room->*field = static_cast<uint8_t>(x > 254 ? 255 : x);
			}
		};
	};
	room_word("temp", &sfc::CRoomV2::temperature);
	room_word("lite", &sfc::CRoomV2::light);
	room_word("radn", &sfc::CRoomV2::radiation);
	room_word("ontr", &sfc::CRoomV2::organic_nutrients);
	room_word("intr", &sfc::CRoomV2::inorganic_nutrients);
	room_word("pres", &sfc::CRoomV2::pressure);
	auto source_word = [&v, &w](const char* name, int32_t sfc::CRoomV2::* field) {
		v[name] = [field](Running& r) { return room_source(r, field); };
		w[name] = [field](Running& r, int32_t x) {
			if (auto* room = room_of(targ(r))) {
				room->*field = x;
			}
		};
	};
	source_word("hsrc", &sfc::CRoomV2::heat_source);
	source_word("psrc", &sfc::CRoomV2::pressure_source);
	source_word("lsrc", &sfc::CRoomV2::light_source);
	source_word("rsrc", &sfc::CRoomV2::radiation_source);
	source_word("wndx", &sfc::CRoomV2::wind_x);
	source_word("wndy", &sfc::CRoomV2::wind_y);
	// C2-FIX-156: the guide lists wndx and wndy as writable and the program refuses them; both
	// are accepted here, so a script written to the guide works
	v["rtyp"] = [](Running& r) { auto* room = room_of(targ(r)); return room ? static_cast<int32_t>(room->type) : -1; };
	w["rtyp"] = [](Running& r, int32_t x) { if (auto* room = room_of(targ(r))) room->type = static_cast<uint32_t>(x); };
	v["rmno"] = [](Running& r) { auto* room = room_of(targ(r)); return room ? static_cast<int32_t>(room->id) : -1; };
	v["flor"] = [](Running& r) { auto* room = room_of(targ(r)); return room ? room->bottom : 0; };
	v["isar"] = [](Running& r) {
		const int32_t n = value(r);
		if (n < 0 || n > 299) {
			throw ScriptError(fmt::format("isar {} is out of range", n)); // C2-FIX-162
		}
		return C2World::room(n) ? 1 : 0;
	};
	v["rms#"] = [](Running&) { return static_cast<int32_t>(C2World::loaded()->map->live_rooms); };
	v["grnd"] = [](Running& r) {
		const float x = static_cast<float>(value(r));
		for (auto& room : C2World::loaded_mutable()->map->rooms) {
			if (room && room->type == 1 && x >= static_cast<float>(room->left) && x < static_cast<float>(room->right)) {
				return room->bottom;
			}
		}
		return 0;
	};
	v["door"] = [](Running& r) {
		const int32_t dir = value(r), a = value(r), b = value(r);
		auto* d = find_door(dir, a, b);
		return d ? static_cast<int32_t>(d->openness) : -1;
	};
	v["obst"] = [](Running& r) { const int32_t dir = value(r); return obstacle(r, dir, rec(r).size, nullptr); };
	v["obdt"] = [](Running& r) { const int32_t dir = value(r); return obstacle(r, dir, -1, nullptr); };
	v["obsv"] = [](Running& r) {
		const int32_t dir = value(r);
		int32_t door = 0;
		obstacle(r, dir, rec(r).size, &door);
		return door;
	};

	// the world and its calendar (C2-CMD-088 to C2-CMD-098)
	v["wldw"] = [](Running&) { return CREATURES1_WORLD_WIDTH; };
	v["wldh"] = [](Running&) { return world_height(); };
	v["gnd#"] = [](Running&) { return CREATURES1_WORLD_WIDTH / 32; };
	v["gndw"] = [](Running&) { return 32; };
	auto& map = *C2World::loaded_mutable()->map;
	v["tmod"] = [&map](Running&) { return static_cast<int32_t>(map.time_of_day); };
	v["sean"] = [&map](Running&) { return static_cast<int32_t>(map.day / 4); };
	v["seav"] = [&map](Running&) { return static_cast<int32_t>((map.day % 4) * 5 + map.time_of_day); };
	v["year"] = [&map](Running&) { return static_cast<int32_t>(map.year); };
	v["t!od"] = v["tmod"];
	v["s!an"] = v["sean"];
	v["s!av"] = v["seav"];
	v["y!ar"] = v["year"];
	w["t!od"] = [&map](Running&, int32_t x) { map.time_of_day = static_cast<uint32_t>(((x % 5) + 5) % 5); };
	w["s!an"] = [&map](Running&, int32_t x) { map.day = static_cast<uint32_t>((((x % 4) + 4) % 4) * 4 + map.day % 4); };
	w["s!av"] = [&map](Running&, int32_t x) {
		const int32_t n = ((x % 20) + 20) % 20;
		map.day = map.day / 4 * 4 + static_cast<uint32_t>(n / 5);
		map.time_of_day = static_cast<uint32_t>(n % 5);
	};
	w["y!ar"] = [&map](Running&, int32_t x) { map.year = static_cast<uint32_t>(x); };
	// C2-FIX-156: the guide's spellings are writable too, not only the program's four
	w["tmod"] = w["t!od"];
	w["sean"] = w["s!an"];
	w["seav"] = w["s!av"];
	w["year"] = w["y!ar"];
	v["stik"] = [](Running&) { return ticks(); };
	v["hour"] = [](Running&) { return ticks() / 36000; };
	v["mins"] = [](Running&) { return ticks() / 600 % 60; };
	// No population limit (Jeff's choice, as in Creatures 1; the original has 16 and 10,
	// C2-REPRO-033): nothing in the shipped scripts reaches these.
	// C2-FIX-237: with the limit switch on, every route reads the one limit, and the incubator
	// closes at two thirds of it
	v["eggl"] = [](Running&) { return C2Creatures::norn_limit(); };
	v["hatl"] = [](Running&) { return C2Fixes::on(C2Fixes::NORN_LIMIT) ? C2Creatures::norn_limit() * 2 / 3 : C2Creatures::norn_limit(); };
	v["game"] = [](Running& r) {
		const int32_t cat = value(r), var = value(r);
		return C2World::game_flag(cat, var);
	};
	v["scor"] = [](Running& r) {
		const int32_t n = value(r);
		return n >= 0 && n <= 5 ? C2History::counter(static_cast<C2History::Counter>(n)) : 0;
	};
	v["paus"] = [](Running&) { return 0; };
	v["vrsn"] = [](Running&) { return 39; };
	v["lang"] = [](Running&) { return 9; };
	v["lng+"] = [](Running&) { return 1; };
	v["rndr"] = [](Running&) { return 1; };
	v["cmrx"] = [](Running&) { auto c = g_engine_context.viewport->get_main_camera_rect(); return static_cast<int32_t>(c.x + c.width / 2); };
	v["cmry"] = [](Running&) { auto c = g_engine_context.viewport->get_main_camera_rect(); return static_cast<int32_t>(c.y + c.height / 2); };
	v["winw"] = [](Running&) { return static_cast<int32_t>(g_engine_context.viewport->get_main_camera_rect().width); };
	v["winh"] = [](Running&) { return static_cast<int32_t>(g_engine_context.viewport->get_main_camera_rect().height); };
	v["musc"] = [](Running& r) { return C2Music::setting(value(r)); };
	for (const char* name : {"pupt", "puhl"}) {
		const bool handle = name == std::string_view("puhl");
		v[name] = [handle](Running& r) {
			const int32_t pose = value(r), axis = value(r);
			Object* t = get(r.targ);
			if (!t) {
				return 0;
			}
			const auto& points = pick_points(*t, handle);
			const auto index = static_cast<size_t>(pose + 1); // the default is at 0 (C2-CMD-037)
			if (pose < -1 || index >= points.size()) {
				return 0;
			}
			return axis == 0 ? points[index].first : points[index].second;
		};
	}
	v["room"] = [](Running& r) { value(r); value(r); return 0; };
	v["rmn#"] = [](Running& r) {
		const int32_t n = value(r), dir = value(r);
		auto* room = C2World::room(n);
		return room && dir >= 0 && dir < 4 ? static_cast<int32_t>(room->doors[static_cast<size_t>(dir)].size()) : -1;
	};
}

} // namespace

const std::map<std::string, int>& error_counts() {
	return s_errors;
}

int32_t running_count() {
	return static_cast<int32_t>(std::count_if(s_running.begin(), s_running.end(), [](const Running& r) { return !r.ended; }));
}

bool raise(Object* from, Object* to, int32_t event, int32_t family, int32_t genus, int32_t species, int32_t p1, int32_t p2, bool new_place) {
	if (!to || s_killed.count(to->uid.to_integral())) {
		return false;
	}
	const auto& rc = C2World::record(*to);
	if (family < 0) {
		family = to->family;
		genus = to->genus;
		species = to->as_creature() ? to->species : rc.species;
	}
	const std::string* text = find_script(family, genus, species, event);
	if (!text) {
		return false; // C2-CAOS-055
	}
	return start(from, *to, event, *text, family, genus, species, p1, p2, new_place) != nullptr;
}

void drop_carried(Creature& c) {
	for (auto* o : *g_engine_context.objects) {
		if (o->carrier == c.uid && o->movement_status == MOVEMENT_CARRIED) {
			o->handle_mesg_drop(Message{c.uid, o->uid, MESSAGE_DROP});
			wake(*o);
			static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
			if (report) {
				fmt::print("C2 DROP @{} {} put down {}/{}\n", g_engine_context.world->tick, c.moniker, o->family, o->genus);
			}
		}
	}
}

int32_t resist(int32_t speed, int32_t aero) {
	return resist_speed(speed, aero);
}

void let_fall(Object& o) {
	auto& rc = C2World::record(o);
	rc.velocity_x = rc.velocity_y = 0;
	wake(o);
}

bool run_action(Creature& c, Object* it, int32_t event) {
	// C2-SOCIAL-001
	const std::string* text = nullptr;
	if (it) {
		const auto& rc = C2World::record(*it);
		text = it->as_creature() ? find_script(0, 0, 0, event) : find_script(it->family, it->genus, rc.species, event);
	}
	if (!text) {
		text = find_script(c.family, c.genus, c.species, event);
	}
	if (!text) {
		return false;
	}
	return start(&c, c, event, *text, c.family, c.genus, c.species, 0, 0, false, it ? it->uid : ObjectHandle()) != nullptr;
}

// how far below a room's profile line a point may be and still stand on it: a walking foot
// climbing a slope is a few pixels under it (C2-ACT-025)
constexpr float PROFILE_BEHIND = 24;

Floor floor_under(float x, float y, int32_t threshold) {
	auto* room = C2World::room_at(x, y);
	if (!room) {
		return {y, false, false};
	}
	const float fy = floor_y(*room, x);
	if (!room->floor_points.empty() && fy < y - PROFILE_BEHIND) {
		// The point is well below the room's profile line, inside the ground it draws: a lift
		// shaft such as room 12, whose profile is near its top while lift 325 stops at its bottom
		// edge. The line is behind the point, not under it, so the floor is the room's bottom edge,
		// which holds unless a door below is open to the creature. Without this a creature let out
		// there was snapped 290 pixels up to the line, onto the floor above (C2-TERR-057: nothing
		// in the original moves a creature up to a floor above it).
		return {static_cast<float>(room->bottom), !through(*room, 3, x, threshold), room->type == 2};
	}
	// a profile is solid unless the room's floor value is at or above the threshold; a flat
	// floor lets through where the door below is open to it (C2-TERR-015, C2-ACT-025)
	const bool solid = room->floor_points.empty() ? !through(*room, 3, x, threshold) : room->floor_value < threshold;
	return {fy, solid, room->type == 2};
}

std::optional<float> lodged_under_floor(float x, float y, int32_t threshold) {
	const auto* room = C2World::room_at(x, y - 1);
	if (!room || room->floor_points.empty() || room->floor_value >= threshold) {
		return std::nullopt;
	}
	const float fy = floor_y(*room, x);
	if (fy >= y - PROFILE_BEHIND) {
		return std::nullopt;
	}
	// The bottom edge is a walkway where a room beside it, through a door open to the thing, has
	// its floor level with that edge (room 12, the lift shaft by the Incubator, is crossed along
	// its bottom between rooms 15 and 14)
	for (int side = 0; side < 2; ++side) {
		for (const auto& door : room->doors[static_cast<size_t>(side)]) {
			const auto* other = door ? C2World::room(door->neighbour) : nullptr;
			if (!other || door->openness < threshold) {
				continue;
			}
			const float edge = side == 0 ? static_cast<float>(other->right) - 1 : static_cast<float>(other->left);
			if (std::abs(floor_y(*other, edge) - static_cast<float>(room->bottom)) <= PROFILE_BEHIND) {
				return std::nullopt;
			}
		}
	}
	for (auto* o : *g_engine_context.objects) {
		const auto* lift = o->as_lift();
		if (!lift) {
			continue;
		}
		const auto b = o->get_bbox();
		if (x < b.x || x >= b.x + b.width) {
			continue;
		}
		for (auto stop : lift->floors) {
			if (stop >= room->top && stop <= room->bottom + PROFILE_BEHIND) {
				return std::nullopt; // the lift serves this room's column
			}
		}
	}
	return fy;
}

float floor_at(float x, float y) {
	const auto* room = C2World::room_at(x, y);
	return room ? floor_y(*room, x) : y;
}

bool passable(float x, float y, int side) {
	const auto* room = C2World::room_at(side == 0 ? x + 2 : x - 2, y);
	if (!room) {
		return false;
	}
	for (const auto& door : room->doors[static_cast<size_t>(side)]) {
		const auto* other = C2World::room(door->neighbour);
		if (other && door->openness >= 127 && y >= other->top && y < other->bottom) {
			return true;
		}
	}
	return false;
}

void send(ObjectHandle from, ObjectHandle to, int32_t message, int32_t p1, int32_t p2, int32_t delay) {
	// two queues, 39 immediate and 40 delayed; a message sent to a full one is lost (C2-TICK-044)
	const bool delayed = delay > 0;
	const auto waiting = std::count_if(s_messages.begin(), s_messages.end(), [&](const Pending& m) { return m.delayed == delayed; });
	if (waiting >= (delayed ? 40 : 39)) {
		return;
	}
	Pending m{from, to, message, p1, p2, static_cast<uint32_t>(g_engine_context.world->tick + static_cast<uint32_t>(std::max(delay, 0)))};
	m.delayed = delayed;
	s_messages.push_back(m);
}

void tick() {
	// testing: OPENC2_TEST_SCRIPT is run once, owned by the hand, at tick 20 of the session
	static uint32_t session_ticks = 0;
	++session_ticks;
	C2Cob::test_tick(session_ticks);
	if (session_ticks % 5 == 0) {
		C2Population::sample(); // C2-FIX-311: twice a second
	}
	if (session_ticks == 20) {
		if (const char* text = std::getenv("OPENC2_TEST_SCRIPT")) {
			run_text(text, g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool));
		}
	}
	// and OPENC2_TEST_HATCH=<egg file> hatches an egg from the Eggs folder at tick 20
	if (session_ticks == 20) {
		if (const char* name = std::getenv("OPENC2_TEST_HATCH")) {
			for (const auto& egg : C2Hatchery::eggs()) {
				if (egg.file.filename() == name) {
					C2Hatchery::hatch(egg, 0);
				}
			}
		}
	}
	// and OPENC2_TEST_CARE=1 is a simple player: every 200 ticks a hungry Norn has food put beside
	// it and hears "eat food", and every 2,000 it's taught the words
	static const bool care = std::getenv("OPENC2_TEST_CARE") != nullptr;
	if (care && session_ticks % 200 == 0) {
		Object* hand = g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
		std::set<Object*> given; // each piece to one Norn a round
		int32_t hungry = 0, unfed = 0;
		for (auto* o : *g_engine_context.objects) {
			auto* creature = o->as_creature();
			if (!creature || creature->genus != 1 || creature->dead) {
				continue;
			}
			if (session_ticks % 2000 == 0) {
				C2Creatures::teach_everything(*creature);
			}
			// lifts a drowning one out with the hand and sets it down on land
			if (C2Creatures::can_lift(*creature) && hand) {
				g_engine_context.messages->hand_message(hand->uid, creature->uid, MESSAGE_PICKUP);
				const bool lifted = creature->carrier == hand->uid;
				creature->move_ground_to(5100, 850);
				g_engine_context.messages->hand_message(hand->uid, creature->uid, MESSAGE_DROP);
				auto* now_held = g_engine_context.objects->try_get(creature->carrier);
				fmt::print("C2 RESCUE @{} {} lifted {} now at ({}, {}) carrier {}\n", g_engine_context.world->tick, creature->moniker, lifted, creature->footx, creature->footy, now_held ? now_held->family * 1000 + now_held->genus : 0);
				continue;
			}
			if (C2Creatures::drive(*creature, 2) > 100) {
				// carries a piece of cheese over first, as a player would, pressing the machine for more
				Object* food = nullptr;
				float best = 1e9f;
				for (auto* candidate : *g_engine_context.objects) {
					if (candidate->family == 2 && candidate->genus == 6 && C2World::record(*candidate).species == 1 && !candidate->carrier && !given.count(candidate)) {
						const float d = std::abs(centre_x(*candidate) - static_cast<float>(creature->footx));
						if (d < best) {
							best = d;
							food = candidate;
						}
					}
				}
				hungry++;
				if (!food) {
					unfed++;
					run_text("inst,enum 2 8 1,mesg writ targ 0,next,endm", hand);
				}
				if (food) {
					given.insert(food);
					const float side = creature->pose_values[0] == 3 ? -70.f : 70.f;
					food->set_position(static_cast<float>(creature->footx) + side, static_cast<float>(creature->footy) - 20);
				}
				C2Creatures::hear_sentence(*creature, "eat food", hand);
			}
		}
		if (session_ticks % 2000 == 0 && hungry) {
			fmt::print("C2 FEED @{} hungry {} without cheese {}\n", g_engine_context.world->tick, hungry, unfed);
		}
	}
	// C2-FIX-252: with no food near the incubator, the cheese machine is asked for some
	if (session_ticks % 1000 == 500 && C2Fixes::on(C2Fixes::CHEESE_BY_INCUBATOR)) {
		Object* incubator = nullptr;
		for (auto* o : *g_engine_context.objects) {
			if (o->family == 3 && o->genus == 7 && C2World::record(*o).species == 1) {
				incubator = o;
			}
		}
		bool food = false;
		for (auto* o : *g_engine_context.objects) {
			food = food || (incubator && o->family == 2 && o->genus == 6 && !o->carrier && std::abs(centre_x(*o) - centre_x(*incubator)) < 800);
		}
		if (incubator && !food) {
			run_text("inst,enum 2 8 1,mesg writ targ 0,next,endm", nullptr);
		}
	}
	// with no creature chosen, or a dead one, the first living Norn is chosen, so the
	// interface always has one to show (not in the original, where the player picks)
	if (session_ticks % 20 == 0) {
		auto* chosen = get(g_engine_context.world->current_norn);
		auto* c = chosen ? chosen->as_creature() : nullptr;
		if (!c || c->dead) {
			for (auto* o : *g_engine_context.objects) {
				if (auto* norn = o->as_creature(); norn && norn->genus == 1 && !norn->dead) {
					g_engine_context.world->current_norn = norn->uid;
					break;
				}
			}
		}
	}
	// what's held for objects outlives them only briefly
	if (session_ticks % 1000 == 0) {
		C2Creatures::forget_gone();
		C2World::forget_gone();
	}
	// OPENC2_TEST_SAVE_AT=<tick> saves the world then, as Test.sfc
	if (const char* at = std::getenv("OPENC2_TEST_SAVE_AT"); at && std::atoi(at) == static_cast<int>(session_ticks)) {
		save_world("Test.sfc");
		fmt::print("C2 SAVED @{}\n", g_engine_context.world->tick);
	}
	// OPENC2_TEST_INFECT=<tick> infects the first Norn then
	if (const char* at = std::getenv("OPENC2_TEST_INFECT"); at && std::atoi(at) == static_cast<int>(session_ticks)) {
		for (auto* o : *g_engine_context.objects) {
			if (auto* creature = o->as_creature(); creature && creature->genus == 1 && !creature->dead) {
				C2Creatures::infect(*creature);
				fmt::print("C2 INFECTED @{} {}\n", g_engine_context.world->tick, creature->moniker);
				break;
			}
		}
	}
	// OPENC2_TEST_DROP=<tick> lifts a cheese and the first Norn 300 pixels with the hand and lets
	// go, then logs their heights for 60 ticks
	static int32_t drop_at = std::getenv("OPENC2_TEST_DROP") ? std::atoi(std::getenv("OPENC2_TEST_DROP")) : -1;
	static ObjectHandle dropped_food, dropped_norn;
	static const int32_t DROP_HEIGHT = std::getenv("OPENC2_TEST_DROP_HEIGHT") ? std::atoi(std::getenv("OPENC2_TEST_DROP_HEIGHT")) : 300;
	if (drop_at >= 0 && static_cast<int32_t>(session_ticks) == drop_at) {
		Object* hand = g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
		for (auto* o : *g_engine_context.objects) {
			if (!dropped_food && o->family == 2 && o->genus == 6 && !o->carrier) {
				dropped_food = o->uid;
			}
			if (auto* c = o->as_creature(); !dropped_norn && c && c->genus == 1) {
				dropped_norn = o->uid;
			}
		}
		if (auto* food = get(dropped_food); food && hand) {
			g_engine_context.messages->hand_message(hand->uid, food->uid, MESSAGE_PICKUP);
			food->set_position(food->get_bbox().x, food->get_bbox().y - 300);
			g_engine_context.messages->hand_message(hand->uid, food->uid, MESSAGE_DROP);
		}
		if (auto* norn = get(dropped_norn) ? get(dropped_norn)->as_creature() : nullptr; norn && hand) {
			g_engine_context.messages->hand_message(hand->uid, norn->uid, MESSAGE_PICKUP);
			norn->move_ground_to(static_cast<float>(norn->footx), static_cast<float>(norn->footy - DROP_HEIGHT));
			g_engine_context.messages->hand_message(hand->uid, norn->uid, MESSAGE_DROP);
		}
	}
	if (drop_at >= 0 && static_cast<int32_t>(session_ticks) > drop_at && static_cast<int32_t>(session_ticks) <= drop_at + 60) {
		auto* food = get(dropped_food);
		auto* norn = get(dropped_norn) ? get(dropped_norn)->as_creature() : nullptr;
		fmt::print("C2 FALL +{} food {} norn {}\n", static_cast<int32_t>(session_ticks) - drop_at, food ? static_cast<int32_t>(food->get_bbox().y) : -1, norn ? norn->footy : -1);
	}
	// OPENC2_TEST_HAND=<tick>: the hand lifts the first food at <tick>, the food is deleted while held
	// at +60 (or, with OPENC2_TEST_HAND_STEAL, a creature takes it), a second lift is let go
	// normally at +120 and a refused lift is tried at +180; logs the hand's picture every 10 ticks
	// and OPENC2_TEST_THROW="<tick>:<dx>:<dy>" has the hand pick up a food object with gravity
	// (2 6 x, attr 128) at that tick, then let it go 5 ticks later as if the mouse had just moved
	// by dx, dy, and logs its flight for 40 ticks (C2-UI-112)
	if (const char* text = std::getenv("OPENC2_TEST_THROW")) {
		static ObjectHandle thrown;
		int at = 0;
		float dx = 0, dy = 0;
		std::sscanf(text, "%d:%f:%f", &at, &dx, &dy);
		const int t = static_cast<int>(session_ticks) - at;
		Object* hand = g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
		if (hand && t == 0) {
			for (auto* o : *g_engine_context.objects) {
				if (o->family == 2 && o->genus == 6 && (o->attr & 128) && (o->attr & 32) == 0 && !o->carrier && o->movement_status == MOVEMENT_AUTONOMOUS) {
					thrown = o->uid;
					break;
				}
			}
			g_engine_context.messages->hand_message(hand->uid, thrown, MESSAGE_PICKUP);
		}
		if (hand && t == 5) {
			g_engine_context.pointer->m_move_dx = dx;
			g_engine_context.pointer->m_move_dy = dy;
			g_engine_context.messages->hand_message(hand->uid, thrown, MESSAGE_DROP);
		}
		if (t >= 5 && t <= 45) {
			if (auto* o = get(thrown)) {
				const auto b = o->get_bbox();
				fmt::print("C2 THROW +{} at {:.0f},{:.0f} vel {} {} carried {}\n", t - 5, b.x, b.y, C2World::record(*o).velocity_x, C2World::record(*o).velocity_y, static_cast<bool>(get(o->carrier)));
			}
		}
	}
	if (const char* at = std::getenv("OPENC2_TEST_HAND")) {
		static ObjectHandle food;
		const int32_t t = static_cast<int32_t>(session_ticks) - std::atoi(at);
		Object* hand = g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
		if (hand && t >= 0 && t <= 260) {
			if (t == 0 || t == 120) {
				for (auto* o : *g_engine_context.objects) {
					if (o->family == 2 && o->genus == 6 && !o->carrier && !s_killed.count(o->uid.to_integral())) {
						food = o->uid;
						break;
					}
				}
				g_engine_context.messages->hand_message(hand->uid, food, MESSAGE_PICKUP);
			}
			if (t == 60) {
				if (auto* f = get(food)) {
					if (std::getenv("OPENC2_TEST_HAND_STEAL")) {
						for (auto* o : *g_engine_context.objects) {
							if (auto* c = o->as_creature(); c && !c->dead) {
								g_engine_context.messages->deliver(*f, Message{c->uid, f->uid, MESSAGE_PICKUP});
								break;
							}
						}
					} else {
						g_engine_context.objects->destroy_later(food);
						s_killed.insert(food.to_integral());
					}
				}
			}
			if (t == 180) {
				g_engine_context.messages->hand_message(hand->uid, food, MESSAGE_DROP);
			}
			if (t == 240) { // lifts something that refuses
				for (auto* o : *g_engine_context.objects) {
					if (o->family == 2 && o->genus == 9 && !(o->attr & 2)) {
						g_engine_context.messages->hand_message(hand->uid, o->uid, MESSAGE_PICKUP);
						break;
					}
				}
			}
			if (t % 10 == 5) {
				fmt::print("C2 HAND +{} picture {} holds {} invisible {}\n", t, hand->get_part(0) ? hand->get_part(0)->frame() : -1, static_cast<bool>(g_engine_context.pointer->m_carried_object), (hand->attr & ATTR_INVISIBLE) != 0);
			}
		}
	}
	// OPENC2_TEST_KILL=<tick>: kills the first Norn (with OPENC2_TEST_KILL_HELD, while the hand holds
	// it; with _ASLEEP, asleep) and logs its body every 100 ticks until it is gone
	if (const char* at = std::getenv("OPENC2_TEST_KILL")) {
		static ObjectHandle body;
		const int32_t t = static_cast<int32_t>(session_ticks) - std::atoi(at);
		if (t == 0) {
			for (auto* o : *g_engine_context.objects) {
				if (auto* c = o->as_creature(); c && c->genus == 1 && !c->dead) {
					body = o->uid;
					if (std::getenv("OPENC2_TEST_KILL_HELD")) {
						Object* hand = g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
						g_engine_context.messages->hand_message(hand->uid, o->uid, MESSAGE_PICKUP);
					}
					if (std::getenv("OPENC2_TEST_KILL_ASLEEP")) {
						c->asleep = 1;
					}
					C2Creatures::euthanase(*c);
					break;
				}
			}
		}
		if (t >= 0 && t % 100 == 0) {
			auto* o = get(body);
			fmt::print("C2 BODY +{} {}\n", t, o ? fmt::format("at {},{} dead {} movs {} attr {} carrier {}", o->get_bbox().x, o->get_bbox().y, o->as_creature() ? static_cast<int>(o->as_creature()->dead) : -1, static_cast<int>(o->movement_status), static_cast<int>(o->attr), static_cast<bool>(o->carrier)) : std::string("gone"));
		}
	}
	// OPENC2_TEST_INCUBATE=<tick> puts the first egg into the incubator with the hand
	if (const char* at = std::getenv("OPENC2_TEST_INCUBATE"); at && std::atoi(at) == static_cast<int>(session_ticks)) {
		Object *egg = nullptr, *incubator = nullptr;
		for (auto* o : *g_engine_context.objects) {
			if (o->family == 2 && o->genus == 5 && !egg) {
				egg = o;
			}
			if (o->family == 3 && o->genus == 7) {
				incubator = o;
			}
		}
		Object* hand = get(g_engine_context.pointer->m_pointer_tool);
		if (egg && incubator && hand && incubator->as_vehicle()) {
			const auto box = incubator->get_bbox();
			const auto& cabin = incubator->as_vehicle()->cabin;
			g_engine_context.messages->hand_message(hand->uid, egg->uid, MESSAGE_PICKUP);
			egg->set_position(box.x + static_cast<float>(cabin.x + cabin.width / 2) - egg->get_bbox().width / 2, box.y + static_cast<float>(cabin.y));
			g_engine_context.messages->hand_message(hand->uid, egg->uid, MESSAGE_DROP);
			auto* held = get(egg->carrier);
			fmt::print("C2 INCUBATE @{} cabin {} {} {} {} attr {} egg carried by {}\n", g_engine_context.world->tick, cabin.x, cabin.y, cabin.width, cabin.height, incubator->attr, held ? held->family * 100 + held->genus : 0);
		} else {
			fmt::print("C2 INCUBATE @{} egg {} incubator {}\n", g_engine_context.world->tick, egg != nullptr, incubator != nullptr);
		}
	}
	// OPENC2_TEST_MEET=1 stands a grown male beside a grown female and tells him to push her
	static const bool meet = std::getenv("OPENC2_TEST_MEET") != nullptr;
	if (meet && session_ticks % 400 == 0) {
		Creature *male = nullptr, *female = nullptr;
		for (auto* o : *g_engine_context.objects) {
			if (auto* creature = o->as_creature(); creature && creature->genus == 1 && !creature->dead && creature->age >= 2) {
				(creature->sex == 1 ? male : female) = creature;
			}
		}
		if (male && female) {
			male->move_ground_to(static_cast<float>(female->footx) + 60, static_cast<float>(female->footy) - 20);
			C2Creatures::hear_sentence(*male, "push norn", g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool));
		}
	}
	// and OPENC2_TEST_SCRIPT2="<tick>:<caos>" at that tick of the session
	if (const char* text = std::getenv("OPENC2_TEST_SCRIPT2"); text && std::atoi(text) == static_cast<int>(session_ticks)) {
		run_text(std::strchr(text, ':') + 1, g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool));
	}
	// and OPENC2_TEST_WATCH="<family>/<genus>/<species>[:<every n ticks>]" logs those vehicles and their passengers
	if (const char* text = std::getenv("OPENC2_TEST_WATCH")) {
		int f = 0, g = 0, sp = 0, every = 15;
		const char* colon = std::strchr(text, ':');
		std::sscanf(text, "%d/%d/%d", &f, &g, &sp);
		if (colon) every = std::max(1, std::atoi(colon + 1));
		if (session_ticks % static_cast<uint32_t>(every) == 0) {
			for (auto* o : *g_engine_context.objects) {
				if (o->family != f || o->genus != g || C2World::record(*o).species != sp) continue;
				auto b = o->get_bbox();
				auto* v = o->as_vehicle();
				fmt::print("C2 CLICK W @{} {}/{}/{} uid {} pos {:.0f},{:.0f} size {:.0f}x{:.0f} actv {} attr {} vel {} {} ov00 {}\n", g_engine_context.world->tick, f, g, sp, o->uid.to_integral(), b.x, b.y, b.width, b.height, (int)o->actv, (int)o->attr, C2World::record(*o).velocity_x, C2World::record(*o).velocity_y, C2World::record(*o).vars[0]);
				(void)v;
				for (auto* p : *g_engine_context.objects) {
					if (p->carrier != o->uid) {
						auto pb = p->get_bbox();
						if (p->as_creature() && pb.x < b.right() + 150 && pb.right() > b.x - 150 && pb.y < b.bottom() + 150 && pb.bottom() > b.y - 150) fmt::print("C2 CLICK W    near {}/{}/{} pos {:.0f},{:.0f} size {:.0f}x{:.0f} movs {} carrier {}\n", p->family, p->genus, p->species, pb.x, pb.y, pb.width, pb.height, (int)p->movement_status, p->carrier.to_integral());
						continue;
					}
					auto pb = p->get_bbox();
					fmt::print("C2 CLICK W    rider {}/{}/{} pos {:.0f},{:.0f} movs {}\n", p->family, p->genus, p->species, pb.x, pb.y, (int)p->movement_status);
				}
			}
		}
	}
	// and OPENC2_TEST_VIEW="<x>:<y>" keeps the view centred there (with OPENC2E_SCREENSHOT, a picture)
	if (const char* text = std::getenv("OPENC2_TEST_VIEW")) {
		float x = 0, y = 0;
		if (std::sscanf(text, "%f:%f", &x, &y) == 2) {
			g_engine_context.viewport->centre_on(x, y);
		}
	}
	// and OPENC2_TEST_FOLLOW=<genus> keeps the view on the first living creature of that genus
	if (const char* text = std::getenv("OPENC2_TEST_FOLLOW")) {
		const int genus = std::atoi(text);
		for (auto* o : *g_engine_context.objects) {
			if (auto* c = o->as_creature(); c && c->genus == genus && !c->dead) {
				g_engine_context.viewport->centre_on(static_cast<float>(c->footx), static_cast<float>(c->footy) - 40);
				break;
			}
		}
	}
	// and OPENC2_TEST_PLACES=<every n ticks> prints where every living creature is
	if (const char* text = std::getenv("OPENC2_TEST_PLACES"); text && session_ticks % static_cast<uint32_t>(std::max(1, std::atoi(text))) == 0) {
		for (auto* o : *g_engine_context.objects) {
			if (auto* c = o->as_creature(); c && !c->dead) {
				fmt::print("C2 PLACE @{} {} genus {} at {} {}\n", g_engine_context.world->tick, c->moniker, c->genus, c->footx, c->footy);
			}
		}
	}
	// and OPENC2_TEST_CRITTERS=<every n ticks> sums up the animals (family 2, genus 3, 16 to 20)
	// by class: how many, how many moved since the last report, and one of them in detail
	if (const char* text = std::getenv("OPENC2_TEST_CRITTERS")) {
		const uint32_t every = static_cast<uint32_t>(std::max(1, std::atoi(text)));
		static std::map<uint32_t, std::pair<float, float>> last;
		if (session_ticks % every == 0) {
			struct Sum { int n = 0, moved = 0; std::string sample; };
			std::map<std::string, Sum> sums;
			for (auto* o : *g_engine_context.objects) {
				if (o->family != 2 || !(o->genus == 3 || (o->genus >= 16 && o->genus <= 20))) continue;
				auto& rc = C2World::record(*o);
				const auto key = fmt::format("{} {} {}", o->family, o->genus, rc.species);
				auto& sum = sums[key];
				const auto b = o->get_bbox();
				auto& was = last[o->uid.to_integral()];
				sum.n++;
				if (std::abs(was.first - b.x) + std::abs(was.second - b.y) > 0.5f) sum.moved++;
				was = {b.x, b.y};
				static const char* only = std::getenv("OPENC2_TEST_CRITTER_CLASS"); // "f g s": every one of them
				const bool every_one = only && key == only;
				if (sum.sample.empty() || every_one) {
					if (every_one) sum.sample.clear();
					auto* part = o->get_part(0);
					auto* room = room_of(*o);
					sum.sample = fmt::format("uid {} at {:.0f},{:.0f} {:.0f}x{:.0f} room {} attr {} actv {} vel {} {} tick {} frame {} carried {} awake {} ov00-06 {} {} {} {} {} {} {} grav-off {} accg {} aero {} rest {} size {}",
						o->uid.to_integral(), b.x, b.y, b.width, b.height, room ? static_cast<int>(room->id) : -1, static_cast<int>(o->attr), static_cast<int>(o->actv),
						rc.velocity_x, rc.velocity_y, o->tick_value, part ? part->frame() : -1, static_cast<bool>(g_engine_context.objects->try_get(o->carrier)),
						s_awake.count(o->uid.to_integral()) ? 1 : 0, rc.vars[0], rc.vars[1], rc.vars[2], rc.vars[3], rc.vars[4], rc.vars[5], rc.vars[6], s_no_gravity.count(o->uid.to_integral()) ? 1 : 0, rc.gravity, rc.air_resistance, rc.restitution, rc.size);
					if (every_one) fmt::print("  each {}: {}\n", key, sum.sample);
				}
			}
			fmt::print("C2 CRITTERS @{}\n", g_engine_context.world->tick);
			for (auto& [k, sum] : sums) fmt::print("  {}: {} ({} moved) e.g. {}\n", k, sum.n, sum.moved, sum.sample);
		}
	}
	// and OPENC2_TEST_LIST=1 lists every vehicle and lift at tick 25
	if (session_ticks == 25 && std::getenv("OPENC2_TEST_LIST")) {
		for (auto* o : *g_engine_context.objects) {
			auto* v = o->as_vehicle();
			if (!v) continue;
			auto b = o->get_bbox();
			std::string spots;
			for (size_t i = 0; i < v->hotspots.size(); ++i) spots += fmt::format(" [{},{},{},{}]", v->hotspots[i].x, v->hotspots[i].y, v->hotspots[i].width, v->hotspots[i].height);
			std::string fn;
			for (auto f : v->functions_to_hotspots) fn += fmt::format(" {}", f);
			fmt::print("C2 CLICK VEH {}/{}/{} uid {} box {} {} {} {} attr {} actv {} movs {} cabin {} {} {} {} z {} fns{} spots{}\n", o->family, o->genus, C2World::record(*o).species, o->uid.to_integral(), b.x, b.y, b.width, b.height, (int)o->attr, (int)o->actv, (int)o->movement_status, v->cabin.x, v->cabin.y, v->cabin.width, v->cabin.height, o->get_z_order(), fn, spots);
			if (auto* lift = o->as_lift()) {
				std::string floors;
				for (auto f : lift->floors) floors += fmt::format(" {}", f);
				fmt::print("C2 CLICK LIFT uid {} floor {} align {} floors{}\n", o->uid.to_integral(), lift->next_or_current_floor, static_cast<int>(lift->align_cabin), floors);
			}
		}
	}
	// and OPENC2_TEST_CLICK="<tick>:<x>:<y>" clicks the hand's left button at that world point at that tick
	if (const char* text = std::getenv("OPENC2_TEST_CLICK"); text && std::atoi(text) == static_cast<int>(session_ticks)) {
		float x = 0, y = 0;
		if (std::sscanf(std::strchr(text, ':') + 1, "%f:%f", &x, &y) == 2) {
			Object* hit = find_object_under_pointer(x, y, ATTR_ACTIVATEABLE);
			fmt::print("C2 CLICK @{} {} {} hits {}\n", g_engine_context.world->tick, x, y, hit ? fmt::format("{}/{}/{} uid {}", hit->family, hit->genus, C2World::record(*hit).species, hit->uid.to_integral()) : "nothing");
			if (hit && hit->as_simple_object()) {
				auto& cb = hit->as_simple_object()->click_bhvr;
				fmt::print("C2 CLICK bhvr {} {} {} touch {} actv {}\n", (int)cb[0], (int)cb[1], (int)cb[2], (int)hit->as_simple_object()->touch_bhvr, (int)hit->actv);
			}
			if (hit && hit->as_compound_object()) {
				auto* cp = hit->as_compound_object();
				std::string fn, sp;
				for (auto f : cp->functions_to_hotspots) fn += fmt::format(" {}", f);
				for (auto& h : cp->hotspots) sp += fmt::format(" [{},{},{},{}]", h.x, h.y, h.width, h.height);
				fmt::print("C2 CLICK compound fns{} spots{} box {} {}\n", fn, sp, hit->get_bbox().x, hit->get_bbox().y);
			}
			if (hit) {
				auto box = hit->get_bbox();
				hit->handle_left_click(x - box.x, y - box.y);
			}
		}
	}
	C2Export::run_test_hooks(session_ticks);
	// messages (C2-TICK-044): read only at the schedule's queue step, every 4th tick, so a message
	// arrives 0 to 3 ticks after it is sent and a delay is rounded up to the next queue step;
	// one whose sender or receiver has gone is dropped
	if (g_engine_context.world->tick % 4 == 0) {
		std::vector<Pending> due;
		std::vector<Pending> later;
		for (auto& m : s_messages) {
			(m.at_tick <= g_engine_context.world->tick ? due : later).push_back(m);
		}
		s_messages = std::move(later);
		for (auto& m : due) {
			if (m.from && !get(m.from)) {
				continue;
			}
			deliver(m);
		}
	}
	// a turn for every running script, those started during the pass included
	for (size_t i = 0; i < s_running.size(); ++i) {
		auto& r = s_running[i];
		if (r.ended) {
			continue;
		}
		if (!get(r.ownr)) {
			end_script(r); // its owner has gone (C2-CAOS-063)
			continue;
		}
		run_turn(r);
	}
	while (!s_running.empty() && s_running.front().ended) {
		s_running.pop_front();
	}
	if (s_running.size() > 640) {
		std::erase_if(s_running, [](const Running& r) { return r.ended; });
	}
	s_killed.clear();
	// the end of the tick (C2-TICK-010): physics, then every 10th tick the rooms, and every
	// 3,600th the calendar. The engine has already counted this tick; ticks() hasn't.
	physics_tick();
	if (ticks() % 10 == 9) {
		C2Rooms::recalculate(*C2World::loaded_mutable()->map);
	}
	if (ticks() % 20 == 19) {
		C2Music::choose_track();
	}
	// `ov00` to `ov02` are the engine's own object variables too, one set of cells (C2-CMD-002,
	// C2-CAOS-013): what the scripts wrote reaches the engine's copies (eggs' genomes, edge
	// markers, blackboards, the lift's call check, C2-TERR-050) after every script pass
	for (auto* o : *g_engine_context.objects) {
		const auto& vars = C2World::record(*o).vars;
		o->obv0 = vars[0];
		o->obv1 = vars[1];
		o->obv2 = vars[2];
	}
	if (ticks() % 3600 == 3599) {
		C2Rooms::calendar_step(*C2World::loaded_mutable()->map);
	}
	// testing: OPENC2_SCRIPT_REPORT=1 prints the script errors so far every 300 ticks
	static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
	if (report && g_engine_context.world->tick % 300 == 0) {
		std::vector<std::pair<int, std::string>> sorted;
		for (auto& [what, n] : s_errors) {
			sorted.emplace_back(n, what);
		}
		std::sort(sorted.rbegin(), sorted.rend());
		fmt::print("C2 REPORT tick {} running {} stored {} moving {}:", g_engine_context.world->tick, running_count(), s_store.size(), s_awake.size());
		for (auto& [n, what] : sorted) {
			fmt::print(" [{}] {}", what, n);
		}
		fmt::print("\n");
		if (std::getenv("OPENC2_MOVING_REPORT")) {
			std::map<std::string, int> kinds;
			for (auto id : s_awake) {
				if (auto* o = get(ObjectHandle::from_integral(id))) {
					auto& rc = C2World::record(*o);
					auto* room = room_of(*o);
					kinds[fmt::format("{} {} {} v({},{}) attr {} room {}", o->family, o->genus, o->species, rc.velocity_x, rc.velocity_y, o->attr, room ? static_cast<int>(room->id) : -1)]++;
				}
			}
			for (auto& [k, n] : kinds) {
				fmt::print("  moving {} x{}\n", k, n);
			}
		}
	}
}

namespace {

void define_all() {
	if (s_commands.empty()) {
		define_commands();
	}
	s_values.clear();
	s_writes.clear();
	define_values();
}

Result run_command(Running& r) {
	const auto w = word(r);
	auto it = s_commands.find(w);
	if (it == s_commands.end()) {
		count_error("command " + w);
		throw ScriptError("Syntax error in a macro script: " + w);
	}
	return it->second(r);
}

} // namespace

void save(sfc::SFCFileV2& world) {
	world.scripts.clear();
	for (auto key : s_store_order) {
		sfc::ScriptV2 script;
		script.family = static_cast<uint8_t>(key >> 40);
		script.genus = static_cast<uint8_t>(key >> 32);
		script.species = static_cast<uint16_t>(key >> 16);
		script.eventno = static_cast<uint16_t>(key);
		script.text = s_store[key];
		world.scripts.push_back(std::move(script));
	}
	const auto record_of = [](ObjectHandle h) {
		auto* o = get(h);
		return o && !is_transient(*o) ? &C2World::record(*o) : nullptr;
	};
	const auto fill = [&](sfc::MacroV2& m, const Running& r) {
		m.script = r.text;
		m.ip = r.ip;
		std::copy(r.vars.begin(), r.vars.end(), m.vars.begin());
		m.ownr = record_of(r.ownr);
		m.from = record_of(r.from);
		m.targ = record_of(r.targ);
		m.extra[3] = r.waiting ? r.wait_left : 0;
		m.extra[4] = static_cast<uint32_t>(r.p1);
		m.extra[5] = static_cast<uint32_t>(r.p2);
		m.extra[7] = (m.extra[7] & 0x0FFFFFFFu) | static_cast<uint32_t>(r.part) << 28;
		uint32_t sp = 0;
		const auto put = [&](int32_t v) {
			if (sp < m.stack.size()) {
				m.stack[sp++] = v;
			}
		};
		for (const auto& f : r.stack) {
			if (f.kind == Frame::ENUM) {
				// the last four still to visit (a script waiting inside an enumeration)
				put(static_cast<int32_t>(f.ip | SAVED_ENUM));
				const auto count = std::min<size_t>(f.remaining.size(), 4);
				put(static_cast<int32_t>(count));
				for (size_t k = 0; k < 4; ++k) {
					auto* o = k < count ? record_of(f.remaining[f.remaining.size() - count + k]) : nullptr;
					put(o ? static_cast<int32_t>(o->id) : 0);
				}
			} else {
				put(static_cast<int32_t>(f.ip));
				if (f.kind == Frame::REPS) {
					put(f.count);
				}
			}
		}
		m.sp = sp;
	};
	std::set<const sfc::MacroV2*> running;
	for (const auto& r : s_running) {
		if (!r.ended && get(r.ownr) && r.saved) {
			running.insert(r.saved.get());
			fill(*r.saved, r);
		}
	}
	for (auto& slot : world.macros) {
		if (slot && !running.count(slot.get())) {
			slot = nullptr; // it finished, and its slot is free
		}
	}
	for (auto& r : s_running) {
		if (r.ended || !get(r.ownr) || r.saved || is_transient(*get(r.ownr))) {
			continue;
		}
		r.saved = std::make_shared<sfc::MacroV2>();
		fill(*r.saved, r);
		auto free_slot = std::find(world.macros.begin(), world.macros.end(), nullptr);
		if (free_slot != world.macros.end()) {
			*free_slot = r.saved;
		} else {
			world.macros.push_back(r.saved);
		}
	}
}

void load(const sfc::SFCFileV2& world) {
	s_handle_of_id.clear();
	s_next_id = 0;
	C2Population::clear();
	s_store.clear();
	s_store_order.clear();
	s_running.clear();
	s_messages.clear();
	s_killed.clear();
	s_errors.clear();
	s_awake.clear();
	s_wall.clear();
	s_was_in_water.clear();
	s_no_gravity.clear();
	s_slimmed.clear();
	define_all();
	for (auto* o : *g_engine_context.objects) {
		const auto& rc = C2World::record(*o);
		if (rc.velocity_x != 0 || rc.velocity_y != 0) {
			wake(*o);
		}
	}
	for (auto& s : world.scripts) {
		store(s.family, s.genus, s.species, s.eventno, s.text);
	}
	// the scripts that were running when the world was saved, from where they were
	// (C2-SFC-050; which saved numbers hold the wait count and the instant count isn't known yet)
	for (auto& m : world.macros) {
		if (!m) {
			continue;
		}
		Running r;
		r.saved = m;
		r.text = m->script;
		r.ip = std::min<uint32_t>(m->ip, static_cast<uint32_t>(r.text.size()));
		std::copy(m->vars.begin(), m->vars.end(), r.vars.begin());
		r.ownr = C2World::object_for(m->ownr);
		r.from = C2World::object_for(m->from);
		r.targ = C2World::object_for(m->targ);
		if (auto* o = get(r.ownr)) {
			r.family = o->family;
			r.genus = o->genus;
			r.species = o->species;
		}
		// Read from the shipped world's 27: the fourth of the last eight numbers is the turns
		// still to wait, the fifth and sixth are _p1_ and _p2_; the stack holds, innermost last,
		// a gsub's return point (just after its "gsub xxxx,"), a loop's start, or a reps body's
		// start followed by the repeats left.
		r.p1 = static_cast<int32_t>(m->extra[4]);
		r.p2 = static_cast<int32_t>(m->extra[5]);
		if (m->extra[3] > 0) {
			r.waiting = true;
			r.wait_left = m->extra[3];
		}
		auto before = [&r](uint32_t at, const std::string& what) {
			return at >= what.size() + 1 && at <= r.text.size() && r.text.compare(at - what.size() - 1, what.size(), what) == 0;
		};
		r.part = static_cast<int32_t>(m->extra[7] >> 28);
		for (uint32_t i = 0; i < m->sp && i < 20; ++i) {
			const auto at = static_cast<uint32_t>(m->stack[i]);
			if (at & SAVED_ENUM) {
				// an enumeration of ours: its body and the objects still to visit
				Frame f{Frame::ENUM, at & ~SAVED_ENUM};
				const auto count = static_cast<uint32_t>(m->stack[i + 1]);
				for (uint32_t k = 0; k < count && k < 4; ++k) {
					f.remaining.push_back(object_with_id(static_cast<uint32_t>(m->stack[i + 2 + k])));
				}
				i += 5;
				r.stack.push_back(std::move(f));
			} else if (at >= 10 && at <= r.text.size() && r.text.compare(at - 10, 5, "gsub ") == 0) {
				r.stack.push_back(Frame{Frame::GSUB, at});
			} else if (before(at, "loop")) {
				r.stack.push_back(Frame{Frame::LOOP, at});
			} else if (i + 1 < m->sp) {
				Frame f{Frame::REPS, at};
				f.count = m->stack[++i];
				r.stack.push_back(std::move(f));
			}
		}
		if (std::getenv("OPENC2_SCRIPT_REPORT")) {
			fmt::print("C2 MACRO ip {} sp {} frames {} wait {} at {:?}\n", m->ip, m->sp, r.stack.size(), m->extra[3], r.text.substr(r.ip, 30));
		}
		s_running.push_back(std::move(r));
	}
	fmt::print("INFO [C2Scripts] {} stored scripts, {} running\n", s_store.size(), s_running.size());
}

std::string run_text(const std::string& text, Object* owner) {
	define_all();
	Running r;
	r.text = text;
	if (owner) {
		r.ownr = r.targ = owner->uid;
	}
	s_running.push_back(std::move(r));
	auto& running = s_running.back();
	run_turn(running);
	return running.ended ? "ended" : "running";
}

bool run_install(const std::string& text, Object* owner) {
	define_all();
	Running r;
	r.text = text;
	r.install = true;
	if (owner) {
		r.ownr = r.targ = owner->uid;
	}
	s_running.push_back(std::move(r));
	auto& running = s_running.back();
	run_turn(running);
	return !running.failed;
}

void patch_all(const std::function<std::string(int, int, int, int, const std::string&)>& fix) {
	for (auto& [key, text] : s_store) {
		auto fixed = fix(static_cast<int>(key >> 40), static_cast<int>((key >> 32) & 0xFF), static_cast<int>((key >> 16) & 0xFFFF), static_cast<int>(key & 0xFFFF), text);
		if (fixed != text) {
			text = std::move(fixed);
		}
	}
	// testing: OPENC2_DUMP_SCRIPTS=<folder> writes the script table there, as corrected
	if (const char* dump = std::getenv("OPENC2_DUMP_SCRIPTS")) {
		for (auto& [key, text] : s_store) {
			std::ofstream(std::string(dump) + fmt::format("/{}_{}_{}_{}.txt", key >> 40, (key >> 32) & 0xFF, (key >> 16) & 0xFFFF, key & 0xFFFF)) << text;
		}
	}
}

bool store_event_script(const std::string& scrp_text) {
	// the same reading as the scrp command: the word, then four numbers each followed by one separator,
	// and the rest is the script. Done here so no running script (and no loaded world) is needed.
	if (scrp_text.compare(0, 4, "scrp") != 0) {
		return false;
	}
	size_t pos = 5; // the separator after the word
	int32_t n[4] = {};
	for (auto& v : n) {
		bool negative = false;
		if (pos < scrp_text.size() && scrp_text[pos] == '-') {
			negative = true;
			++pos;
		}
		const size_t start = pos;
		uint32_t value = 0;
		while (pos < scrp_text.size() && static_cast<unsigned char>(scrp_text[pos]) >= '0') {
			value = value * 10 + static_cast<uint32_t>(static_cast<unsigned char>(scrp_text[pos]) - '0');
			++pos;
		}
		if (pos == start || pos >= scrp_text.size()) {
			return false;
		}
		++pos;
		v = static_cast<int32_t>(negative ? 0u - value : value);
	}
	// the engine adds the closing endm that the file's scripts lack (C2-COB-005)
	std::string body = scrp_text.substr(pos);
	while (!body.empty() && (body.back() == ',' || body.back() == ' ' || body.back() == '\r' || body.back() == '\n')) {
		body.pop_back();
	}
	if (body.size() < 4 || body.compare(body.size() - 4, 4, "endm") != 0) {
		body += ",endm";
	}
	// C2-FIX-151: warn when this replaces another agent's script of the same class and event
	body = C2ScriptFixes::patch(n[0], n[1], n[2], n[3], body); // C2-FIX-247 and the other corrections
	const auto existing = s_store.find(key_of(n[0], n[1], n[2], n[3]));
	if (existing != s_store.end() && existing->second != body) {
		fmt::print("WARNING [C2Scripts] the script for {} {} {} event {} is replaced by a different one; another agent may use this classifier\n", n[0], n[1], n[2], n[3]);
	}
	store(n[0], n[1], n[2], n[3], std::move(body));
	return has_script(n[0], n[1], n[2], n[3]);
}

bool has_script(int32_t family, int32_t genus, int32_t species, int32_t event) {
	return s_store.count(key_of(family, genus, species, event)) > 0;
}

// an awake object's move, in its own update before its timer (C2-TERR-064)
void object_update_move(Object& o) {
	if (s_awake.count(o.uid.to_integral())) {
		physics_move(o);
	}
}

void wake_object(const Object& o) {
	wake(o);
}

void forget_room_limits(const Object& o) {
	s_slimmed.erase(o.uid.to_integral());
}

} // namespace C2Scripts

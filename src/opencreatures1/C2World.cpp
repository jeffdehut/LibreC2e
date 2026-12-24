#include "C2World.h"

#include "C2Music.h"
#include "C2Scripts.h"

#include "DullPart.h"
#include "EngineContext.h"
#include "GameVersion.h"
#include "ImageManager.h"
#include "MapManager.h"
#include "PointerManager.h"
#include "ViewportManager.h"
#include "WorldState.h"
#include "common/Ascii.h"
#include "common/Exception.h"
#include "common/NumericCast.h"
#include "common/io/VectorWriter.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "objects/Blackboard.h"
#include "objects/CallButton.h"
#include "objects/CompoundBubble.h"
#include "objects/CompoundObject.h"
#include "objects/Creature.h"
#include "objects/Lift.h"
#include "objects/ObjectManager.h"
#include "objects/PointerTool.h"
#include "objects/Scenery.h"
#include "objects/SimpleObject.h"
#include "objects/Vehicle.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fmt/core.h>
#include <map>
#include <sstream>
#include <set>
#include <tuple>
#include <memory>

namespace fs = std::filesystem;

namespace C2World {

static std::unique_ptr<sfc::SFCFileV2> s_world;
// each engine object's record, by handle; objects made by scripts get a fresh one
static std::map<uint32_t, std::shared_ptr<sfc::ObjectV2>> s_records;
static std::map<const sfc::ObjectV2*, ObjectHandle> s_mapping;

bool is_game_folder(const fs::path& folder) {
	std::error_code err;
	if (folder.empty() || !fs::is_directory(folder, err)) {
		return false;
	}
	bool exe = false, world = false, images = false, genetics = false;
	for (auto& entry : fs::directory_iterator(folder, err)) {
		const std::string name = to_ascii_lowercase(entry.path().filename().string());
		exe = exe || name == "creatures2.exe";
		world = world || name == "world.sfc";
		images = images || (name == "images" && entry.is_directory(err));
		genetics = genetics || (name == "genetics" && entry.is_directory(err));
	}
	return exe && world && images && genetics;
}

const sfc::SFCFileV2* loaded() {
	return s_world.get();
}

sfc::SFCFileV2* loaded_mutable() {
	return s_world.get();
}

int32_t game_flag(int32_t cat, int32_t var) {
	if (!s_world) {
		return 0;
	}
	if (cat == 2 && var == 1) {
		return g_engine_context.viewport->infinite_scroll ? 1 : 0;
	}
	if (cat == 2 && (var == 0 || var == 1)) {
		return static_cast<int32_t>(s_world->settings[static_cast<size_t>(var)]);
	}
	if ((cat == 0 || cat == 1) && var >= 0 && var < 20) {
		const auto& t = s_world->tool_states[static_cast<size_t>(var)];
		return static_cast<int32_t>(cat == 0 ? t.first : t.second);
	}
	return 0;
}

void set_game_flag(int32_t cat, int32_t var, int32_t value) {
	if (!s_world) {
		return;
	}
	if (cat == 2 && (var == 0 || var == 1)) {
		s_world->settings[static_cast<size_t>(var)] = static_cast<uint32_t>(value);
		if (var == 1) {
			g_engine_context.viewport->infinite_scroll = value != 0;
		}
	} else if ((cat == 0 || cat == 1) && var >= 0 && var < 20) {
		auto& t = s_world->tool_states[static_cast<size_t>(var)];
		(cat == 0 ? t.first : t.second) = static_cast<uint32_t>(value);
	}
}

void activate_game_states() {
	if (!s_world) {
		return;
	}
	// C2-UI-012: with infinite scroll off, every slot's two flags go on and the feature flags stay;
	// with it on, everything is cleared, the feature flags too. (The original then recentres the
	// scroll bars; the view here has no such bars to reset.)
	const bool clear = game_flag(2, 1) != 0;
	for (int32_t slot = 0; slot < 20; ++slot) {
		set_game_flag(0, slot, clear ? 0 : 1);
		set_game_flag(1, slot, clear ? 0 : 1);
	}
	if (clear) {
		set_game_flag(2, 0, 0);
		set_game_flag(2, 1, 0);
	}
}

// the record class for an object made by a script
static std::shared_ptr<sfc::ObjectV2> new_record(const Object& o) {
	if (o.as_call_button()) {
		return std::make_shared<sfc::CallButtonV2>();
	}
	if (o.as_simple_object()) {
		return std::make_shared<sfc::SimpleObjectV2>();
	}
	if (o.as_lift()) {
		return std::make_shared<sfc::LiftV2>();
	}
	if (o.as_vehicle()) {
		return std::make_shared<sfc::VehicleV2>();
	}
	if (o.as_blackboard()) {
		return std::make_shared<sfc::BlackboardV2>();
	}
	if (o.as_compound_object()) {
		return std::make_shared<sfc::CompoundObjectV2>();
	}
	if (dynamic_cast<const Scenery*>(&o)) {
		return std::make_shared<sfc::SceneryV2>();
	}
	return std::make_shared<sfc::ObjectV2>();
}

sfc::ObjectV2& record(const Object& o) {
	auto& r = s_records[o.uid.to_integral()];
	if (!r) {
		// defaults for an object made by a script: accg 10, rest 40, aero 20 (C2-TERR-010); the
		// size, range and threat are the shipped objects' usual values (C2-SFC-040)
		r = new_record(o);
		r->genus = o.genus;
		r->family = o.family;
		r->species = o.species;
		r->vars.fill(0);
		r->size = 127;
		r->range = 500;
		r->contact = -1;
		r->gravity = 10;
		r->velocity_x = r->velocity_y = 0;
		r->restitution = 40;
		r->air_resistance = 20;
		r->threat = 0;
		r->flags = 1;
	}
	return *r;
}

void forget_gone() {
	std::set<uint32_t> present;
	for (auto* o : *g_engine_context.objects) {
		present.insert(o->uid.to_integral());
	}
	std::erase_if(s_records, [&present](const auto& entry) { return !present.count(entry.first); });
}

ObjectHandle object_for(const sfc::ObjectV2* p) {
	auto it = s_mapping.find(p);
	return it == s_mapping.end() ? ObjectHandle() : it->second;
}

sfc::CRoomV2* room(int32_t number) {
	if (!s_world || number < 0 || number >= static_cast<int32_t>(s_world->map->rooms.size())) {
		return nullptr;
	}
	return s_world->map->rooms[static_cast<size_t>(number)].get();
}

// Which rooms overlap each 64-pixel cell, in the rooms' own order, so the lookup gives what a
// search of every room would. Built when first needed after a world loads.
constexpr int32_t ROOM_CELL = 64;
std::vector<std::vector<uint16_t>> s_room_cells;
int32_t s_cells_across = 0, s_cells_down = 0;
const sfc::MapDataV2* s_cells_for = nullptr;
static int32_t s_map_bottom = 0; // the lowest room edge: the row from there down is the "last row"

void index_rooms() {
	s_cells_for = s_world->map.get();
	s_cells_across = (CREATURES1_WORLD_WIDTH + ROOM_CELL - 1) / ROOM_CELL;
	int32_t bottom = 0;
	for (const auto& r : s_world->map->rooms) {
		bottom = r ? std::max(bottom, r->bottom) : bottom;
	}
	s_map_bottom = bottom;
	s_cells_down = bottom / ROOM_CELL + 1;
	s_room_cells.assign(static_cast<size_t>(s_cells_across * s_cells_down), {});
	const auto& rooms = s_world->map->rooms;
	for (size_t i = 0; i < rooms.size(); ++i) {
		const auto& r = rooms[i];
		if (!r || r->right <= r->left || r->bottom <= r->top) {
			continue;
		}
		const int32_t x0 = std::max(0, r->left / ROOM_CELL), x1 = std::min(s_cells_across - 1, (r->right - 1) / ROOM_CELL);
		const int32_t y0 = std::max(0, r->top / ROOM_CELL), y1 = std::min(s_cells_down - 1, (r->bottom - 1) / ROOM_CELL);
		for (int32_t cy = y0; cy <= y1; ++cy) {
			for (int32_t cx = x0; cx <= x1; ++cx) {
				s_room_cells[static_cast<size_t>(cy * s_cells_across + cx)].push_back(static_cast<uint16_t>(i));
			}
		}
	}
}

static sfc::CRoomV2* room_at_exact(float x, float y);

sfc::CRoomV2* room_at(float x, float y) {
	auto* found = room_at_exact(x, y);
	// C2-FIX-144 and C2-FIX-108: the last pixel row of the map belongs to the room above it, so
	// the lookup is total over the whole map; the world files keep their boundaries
	if (!found && s_map_bottom > 0 && y >= static_cast<float>(s_map_bottom) && y < static_cast<float>(s_map_bottom + 1)) {
		found = room_at_exact(x, static_cast<float>(s_map_bottom) - 1);
	}
	return found;
}

static sfc::CRoomV2* room_at_exact(float x, float y) {
	if (!s_world || !s_world->map) {
		return nullptr;
	}
	// the world wraps round horizontally (C2-WORLD-003)
	x = std::fmod(x, static_cast<float>(CREATURES1_WORLD_WIDTH));
	if (x < 0) {
		x += CREATURES1_WORLD_WIDTH;
	}
	if (s_cells_for != s_world->map.get()) {
		index_rooms();
	}
	const int32_t cx = static_cast<int32_t>(x) / ROOM_CELL, cy = static_cast<int32_t>(std::floor(y)) / ROOM_CELL;
	if (y < 0 || cx < 0 || cx >= s_cells_across || cy >= s_cells_down) {
		return nullptr;
	}
	const auto& rooms = s_world->map->rooms;
	for (const uint16_t i : s_room_cells[static_cast<size_t>(cy * s_cells_across + cx)]) {
		const auto& r = rooms[i];
		if (r && x >= r->left && x < r->right && y >= r->top && y < r->bottom) {
			return r.get();
		}
	}
	return nullptr;
}

// C2-FIX-108, C2-FIX-122, C2-FIX-142: something resting in no room (a gap, below the last room,
// or lodged under a floor) is moved up to the floor of the nearest room above it. Things that
// don't collide, are carried, or are outside the map on purpose are left alone.
bool rescue_stranded(Object& o) {
	if (!s_world || !s_world->map || o.movement_status != MOVEMENT_AUTONOMOUS || g_engine_context.objects->try_get(o.carrier)) {
		return false;
	}
	auto* creature = o.as_creature();
	if (!creature && !(o.attr & 64)) {
		return false;
	}
	const auto box = o.get_bbox();
	const float x = creature ? static_cast<float>(creature->footx) : box.x + box.width / 2;
	const float bottom = creature ? static_cast<float>(creature->footy) : box.y + box.height;
	if (bottom < 1 || bottom > static_cast<float>(world_height()) || room_at(x, bottom - 1)) {
		return false;
	}
	for (float y = bottom - 1; y >= 0; y -= 4) {
		if (room_at(x, y)) {
			const float floor_y = C2Scripts::floor_under(x, y, 255).y;
			if (creature) {
				creature->move_ground_to(x, floor_y);
			} else {
				o.set_position(box.x, floor_y - box.height);
			}
			auto& rc = record(o);
			rc.velocity_x = rc.velocity_y = 0;
			fmt::print("INFO [C2World] moved {} {} {} out of no room, up to ({:.0f}, {:.0f})\n", o.family, o.genus, o.species, x, floor_y);
			return true;
		}
	}
	return false;
}

static const ImageGallery& gallery_for(const sfc::CGalleryV2& g, bool background = false) {
	auto types = background ? static_cast<ImageManager::ImageType>(ImageManager::IMAGE_SPR | ImageManager::IMAGE_IS_BACKGROUND) : ImageManager::IMAGE_SPR;
	return g_engine_context.images->get_image(g.filename(), numeric_cast<int32_t>(g.first_image), numeric_cast<int32_t>(g.images.size()), types);
}

// C2-SFC-046: the frame is the gallery's frame, counted from the gallery's first image; the
// pose is that less the base
static DullPart load_entity(const sfc::EntityV2& e) {
	if (!e.gallery) {
		throw Exception("Creatures 2 picture without a sprite file");
	}
	DullPart part(gallery_for(*e.gallery), e.base, numeric_cast<float>(e.x), numeric_cast<float>(e.y), e.z_order);
	part.set_pose(e.frame - e.base);
	if (e.has_animation) {
		part.restore_animation(e.animation_position, e.animation_string());
	}
	return part;
}

struct Loader {
	std::map<const sfc::ObjectV2*, ObjectHandle>& mapping = s_mapping;
	std::map<const sfc::ObjectV2*, std::shared_ptr<sfc::ObjectV2>> owners;

	std::shared_ptr<sfc::ObjectV2> shared_record(const sfc::ObjectV2* p) {
		auto it = owners.find(p);
		return it == owners.end() ? nullptr : it->second;
	}

	void load_object_fields(Object& o, const sfc::ObjectV2& p) {
		o.species = numeric_cast<uint8_t>(p.species & 0xFF);
		o.genus = p.genus;
		o.family = p.family;
		o.movement_status = MOVEMENT_AUTONOMOUS;
		o.attr = static_cast<uint8_t>(p.attr & 0xFF);
		o.limit = Rect2i{p.left, p.top, p.right - p.left, p.bottom - p.top};
		o.actv = ActiveFlag(p.actv);
		o.tick_value = static_cast<int32_t>(p.tick_rate);
		o.timer_countdown = static_cast<int32_t>(p.tick_counter);
		o.obv0 = p.vars[0];
		o.obv1 = p.vars[1];
		o.obv2 = p.vars[2];
	}

	template <typename T>
	T& add(const sfc::ObjectV2* p) {
		ObjectHandle handle = g_engine_context.objects->add<T>();
		mapping[p] = handle;
		// the record stays the object's (shared with the world file, so saving can use it)
		s_records[handle.to_integral()] = std::const_pointer_cast<sfc::ObjectV2>(shared_record(p));
		return *static_cast<T*>(g_engine_context.objects->try_get(handle));
	}

	void load_simple(SimpleObject& s, const sfc::SimpleObjectV2& p) {
		if (!p.part) {
			throw Exception("Creatures 2 simple object without a picture");
		}
		s.part = load_entity(*p.part);
		s.z_order = p.z_order;
		s.click_bhvr = p.click_bhvr;
		s.touch_bhvr = p.touch_bhvr;
		load_object_fields(s, p);
	}

	void load_compound(CompoundObject& c, const sfc::CompoundObjectV2& p) {
		for (auto& cp : p.parts) {
			// an empty slot keeps its number, so the parts after it keep theirs
			CompoundPart part;
			if (cp.entity) {
				static_cast<DullPart&>(part) = load_entity(*cp.entity);
			}
			part.relx = cp.x;
			part.rely = cp.y;
			c.parts.push_back(std::move(part));
		}
		if (c.parts.empty() || !c.parts[0].gallery()) {
			throw Exception("Creatures 2 compound object without its first part");
		}
		for (size_t i = 0; i < c.hotspots.size(); ++i) {
			const auto& h = p.hotspots[i];
			c.hotspots[i] = Rect2i{h[0], h[1], h[2] - h[0], h[3] - h[1]};
		}
		c.functions_to_hotspots = p.hotspot_functions;
		load_object_fields(c, p);
	}

	void load_vehicle(Vehicle& v, const sfc::VehicleV2& p) {
		load_compound(v, p);
		v.xvel = static_cast<float>(p.vehicle_velocity_x) / 256.f;
		v.yvel = static_cast<float>(p.vehicle_velocity_y) / 256.f;
		const auto& cabin = p.cabin;
		v.cabin = Rect2i{static_cast<int32_t>(cabin[0]), static_cast<int32_t>(cabin[1]), static_cast<int32_t>(cabin[2] - cabin[0]), static_cast<int32_t>(cabin[3] - cabin[1])};
		v.bump = p.bump;
	}

	// call buttons name their lifts, which may come later in the file
	std::vector<std::pair<ObjectHandle, const sfc::LiftV2*>> buttons;

	void load(const sfc::ObjectV2* p) {
		if (!p || mapping.count(p)) {
			return;
		}
		if (auto* scen = dynamic_cast<const sfc::SceneryV2*>(p)) {
			auto& s = add<Scenery>(p);
			if (!scen->part) {
				throw Exception("Creatures 2 scenery without a picture");
			}
			s.part = load_entity(*scen->part);
			load_object_fields(s, *scen);
		} else if (auto* pntr = dynamic_cast<const sfc::PointerToolV2*>(p)) {
			auto& h = add<PointerTool>(p);
			h.relx = 0;
			h.rely = 0;
			load_simple(h, *pntr);
			// the original's hand is the mouse cursor, over everything; its stored plane is the
			// hidden mark (C2-REND-024). Ours is drawn, on top.
			h.z_order = HAND_PLANE;
			h.part.set_z_order(HAND_PLANE);
			g_engine_context.pointer->m_pointer_tool = h.uid;
		} else if (auto* button = dynamic_cast<const sfc::CallButtonV2*>(p)) {
			auto& b = add<CallButton>(p);
			load_simple(b, *button);
			b.floor = button->floor;
			buttons.emplace_back(b.uid, button->lift);
		} else if (auto* simp = dynamic_cast<const sfc::SimpleObjectV2*>(p)) {
			load_simple(add<SimpleObject>(p), *simp);
		} else if (auto* lift = dynamic_cast<const sfc::LiftV2*>(p)) {
			auto& l = add<Lift>(p);
			load_vehicle(l, *lift);
			l.next_or_current_floor = static_cast<int32_t>(lift->current_floor);
			for (uint32_t i = 0; i < std::min<uint32_t>(lift->floor_count, 8); ++i) {
				l.floors.push_back(static_cast<int32_t>(lift->call_heights[i].first));
			}
			l.align_cabin = lift->aligned != 0;
		} else if (auto* veh = dynamic_cast<const sfc::VehicleV2*>(p)) {
			load_vehicle(add<Vehicle>(p), *veh);
		} else if (auto* board = dynamic_cast<const sfc::BlackboardV2*>(p)) {
			auto& b = add<Blackboard>(p);
			load_compound(b, *board);
			b.word_count = b.words.size();
			b.background_color = static_cast<uint8_t>(board->colours[0]);
			b.chalk_color = static_cast<uint8_t>(board->colours[1]);
			b.alias_color = static_cast<uint8_t>(board->colours[2]);
			b.text_x_position = static_cast<int8_t>(board->text_x);
			b.text_y_position = static_cast<int8_t>(board->text_y);
			for (size_t i = 0; i < board->words.size(); ++i) {
				const auto& text = board->words[i].text;
				b.words[i].value = board->words[i].value;
				b.words[i].text.assign(reinterpret_cast<const char*>(text.data()), strnlen(reinterpret_cast<const char*>(text.data()), text.size()));
			}
			b.charset_sprite = g_engine_context.images->get_charset_rgb(board->colours[0], board->colours[1], board->colours[2]);
		} else if (auto* comp = dynamic_cast<const sfc::CompoundObjectV2*>(p)) {
			load_compound(add<CompoundObject>(p), *comp);
		} else {
			throw Exception("Unknown Creatures 2 object type");
		}
	}
};

// ---- saving ----

static std::map<std::tuple<std::string, int32_t, int32_t>, std::shared_ptr<sfc::CGalleryV2>> s_galleries;

static void note_gallery(const std::shared_ptr<sfc::CGalleryV2>& g) {
	if (g) {
		s_galleries.try_emplace({to_ascii_lowercase(g->filename()), static_cast<int32_t>(g->first_image), static_cast<int32_t>(g->images.size())}, g);
	}
}

// One record for each sprite range, as the world file shares them (C2-SFC-033)
static std::shared_ptr<sfc::CGalleryV2> gallery_record(const ImageGallery& g) {
	auto& record = s_galleries[{to_ascii_lowercase(g.name), g.absolute_base, g.size()}];
	if (!record) {
		record = std::make_shared<sfc::CGalleryV2>();
		record->filename_bytes.fill(' ');
		std::copy_n(g.name.begin(), std::min<size_t>(g.name.size(), 4), record->filename_bytes.begin());
		record->first_image = static_cast<uint32_t>(g.absolute_base);
		for (int32_t i = 0; i < g.size(); ++i) {
			sfc::ImageV2 image{};
			image.width = g.width(i);
			image.height = g.height(i);
			record->images.push_back(image);
		}
	}
	return record;
}

static void save_entity(std::shared_ptr<sfc::EntityV2>& e, const DullPart& part) {
	if (!part.gallery()) {
		return; // an empty slot
	}
	if (!e) {
		e = std::make_shared<sfc::EntityV2>();
	}
	const auto& g = part.gallery();
	if (!e->gallery || to_ascii_lowercase(e->gallery->filename()) != to_ascii_lowercase(g.name) ||
		static_cast<int32_t>(e->gallery->first_image) != g.absolute_base || static_cast<int32_t>(e->gallery->images.size()) != g.size()) {
		e->gallery = gallery_record(g);
	}
	e->frame = static_cast<uint8_t>(part.frame());
	e->base = static_cast<uint8_t>(part.base());
	e->z_order = part.z_order();
	e->x = static_cast<int32_t>(part.x());
	e->y = static_cast<int32_t>(part.y());
	e->has_animation = part.has_animation();
	if (part.has_animation()) {
		e->animation_position = part.animation_frame();
		const auto& text = part.animation_string();
		if (text != e->animation_string()) {
			e->animation_bytes.fill(0);
			std::copy_n(text.begin(), std::min<size_t>(text.size(), e->animation_bytes.size() - 1), e->animation_bytes.begin());
		}
	}
}

static void save_compound(const CompoundObject& c, sfc::CompoundObjectV2& p) {
	p.parts.resize(c.parts.size());
	for (size_t i = 0; i < c.parts.size(); ++i) {
		save_entity(p.parts[i].entity, c.parts[i]);
		p.parts[i].x = c.parts[i].relx;
		p.parts[i].y = c.parts[i].rely;
	}
	for (size_t i = 0; i < c.hotspots.size(); ++i) {
		const auto& h = c.hotspots[i];
		p.hotspots[i] = {h.x, h.y, h.x + h.width, h.y + h.height};
	}
	p.hotspot_functions = c.functions_to_hotspots;
}

static void save_object(const Object& o, sfc::ObjectV2& p) {
	if (static_cast<uint8_t>(p.species & 0xFF) != o.species) {
		p.species = o.species;
	}
	p.genus = o.genus;
	p.family = o.family;
	p.attr = (p.attr & ~0xFFu) | o.attr;
	p.left = o.limit.x;
	p.top = o.limit.y;
	p.right = o.limit.x + o.limit.width;
	p.bottom = o.limit.y + o.limit.height;
	p.actv = static_cast<uint8_t>(o.actv);
	p.tick_rate = static_cast<uint32_t>(o.tick_value);
	p.tick_counter = static_cast<uint32_t>(o.timer_countdown);
	if (auto* scenery = dynamic_cast<sfc::SceneryV2*>(&p)) {
		save_entity(scenery->part, static_cast<const Scenery&>(o).part);
	} else if (auto* simple = dynamic_cast<sfc::SimpleObjectV2*>(&p)) {
		const auto& s = *o.as_simple_object();
		// the hand keeps its stored planes, the hidden mark, whatever it's drawn on here
		const bool hand = o.as_pointer_tool() != nullptr;
		const auto stored_z = simple->z_order;
		const auto stored_part_z = simple->part ? simple->part->z_order : 0;
		save_entity(simple->part, s.part);
		simple->z_order = hand ? stored_z : s.z_order;
		if (hand && simple->part) {
			simple->part->z_order = stored_part_z;
		}
		simple->click_bhvr = s.click_bhvr;
		simple->touch_bhvr = s.touch_bhvr;
		if (auto* button = dynamic_cast<sfc::CallButtonV2*>(&p)) {
			auto* lift = g_engine_context.objects->try_get(o.as_call_button()->lift);
			button->lift = lift ? dynamic_cast<sfc::LiftV2*>(&record(*lift)) : nullptr;
			button->floor = o.as_call_button()->floor;
		}
	} else if (auto* compound = dynamic_cast<sfc::CompoundObjectV2*>(&p)) {
		save_compound(*o.as_compound_object(), *compound);
		if (auto* vehicle = dynamic_cast<sfc::VehicleV2*>(&p)) {
			const auto& v = *o.as_vehicle();
			vehicle->vehicle_velocity_x = static_cast<int32_t>(v.xvel * 256);
			vehicle->vehicle_velocity_y = static_cast<int32_t>(v.yvel * 256);
			vehicle->cabin = {static_cast<uint32_t>(v.cabin.x), static_cast<uint32_t>(v.cabin.y), static_cast<uint32_t>(v.cabin.x + v.cabin.width), static_cast<uint32_t>(v.cabin.y + v.cabin.height)};
			vehicle->bump = v.bump;
		}
		if (auto* lift = dynamic_cast<sfc::LiftV2*>(&p)) {
			const auto& l = *o.as_lift();
			lift->floor_count = static_cast<uint32_t>(l.floors.size());
			lift->current_floor = static_cast<uint32_t>(l.next_or_current_floor);
			if (lift->marker == std::array<uint8_t, 5>{}) {
				lift->marker = {0xFF, 0xFF, 0xFF, 0xFF, 0}; // C2-SFC-044
			}
			for (size_t i = 0; i < l.floors.size(); ++i) {
				lift->call_heights[i].first = static_cast<uint32_t>(l.floors[i]);
			}
			if ((lift->aligned != 0) != l.align_cabin) {
				lift->aligned = l.align_cabin; // shipped lifts hold any non-zero number here
			}
		}
		if (auto* board = dynamic_cast<sfc::BlackboardV2*>(&p)) {
			const auto& b = *o.as_blackboard();
			board->text_x = static_cast<uint8_t>(b.text_x_position);
			board->text_y = static_cast<uint8_t>(b.text_y_position);
			for (size_t i = 0; i < board->words.size(); ++i) {
				auto& word = board->words[i];
				word.value = b.words[i].value;
				const auto* text = reinterpret_cast<const char*>(word.text.data());
				if (b.words[i].text != std::string(text, strnlen(text, word.text.size()))) {
					word.text.fill(0);
					std::copy_n(b.words[i].text.begin(), std::min<size_t>(b.words[i].text.size(), word.text.size() - 1), word.text.begin());
				}
			}
		}
	}
}

std::vector<uint8_t> save_bytes() {
	auto& world = *s_world;
	for (const auto& o : world.objects) {
		if (auto* simple = dynamic_cast<sfc::SimpleObjectV2*>(o.get()); simple && simple->part) {
			note_gallery(simple->part->gallery);
		} else if (auto* compound = dynamic_cast<sfc::CompoundObjectV2*>(o.get())) {
			for (auto& part : compound->parts) {
				if (part.entity) {
					note_gallery(part.entity->gallery);
				}
			}
		}
	}
	for (const auto& s : world.sceneries) {
		if (s->part) {
			note_gallery(s->part->gallery);
		}
	}

	std::set<const sfc::ObjectV2*> alive;
	uint32_t next_id = 1;
	for (const auto& o : world.objects) {
		next_id = std::max(next_id, o->id + 1);
	}
	for (auto* o : *g_engine_context.objects) {
		const uint32_t id = record(*o).id;
		if (id < 2147483648u) {
			next_id = std::max(next_id, id + 1);
		}
	}
	std::set<const sfc::ObjectV2*> known;
	for (const auto& o : world.objects) {
		known.insert(o.get());
	}
	for (const auto& s : world.sceneries) {
		known.insert(s.get());
	}
	for (auto* o : *g_engine_context.objects) {
		if (o->as_bubble() || dynamic_cast<const CompoundBubble*>(o) || o->as_creature()) {
			continue;
		}
		auto& p = record(*o);
		alive.insert(&p);
		save_object(*o, p);
		if (!known.count(&p)) {
			// a script may have stored its number already (its unid); keep it (C2-CMD-021)
			if (p.id == 0) {
				p.id = next_id++;
			}
			auto shared = s_records[o->uid.to_integral()];
			if (auto scenery = std::dynamic_pointer_cast<sfc::SceneryV2>(shared)) {
				world.sceneries.push_back(scenery);
			} else {
				world.objects.push_back(shared);
			}
		}
	}
	std::erase_if(world.objects, [&](const auto& o) { return !alive.count(o.get()); });
	std::erase_if(world.sceneries, [&](const auto& s) { return !alive.count(s.get()); });
	const auto still_here = [&](sfc::ObjectV2*& p) {
		if (p && !alive.count(p)) {
			p = nullptr;
		}
	};
	for (auto& o : world.objects) {
		still_here(o->pointer_a);
		still_here(o->pointer_b);
	}
	still_here(world.selected_creature);
	std::erase_if(world.discarded, [&](auto* o) { return !alive.count(o); });
	std::erase_if(world.event_bar, [&](auto* o) { return !alive.count(o); });

	C2Scripts::save(world);
	world.settings[1] = g_engine_context.viewport->infinite_scroll ? 1 : 0; // game 2 1, which the menu also sets
	world.tick = g_engine_context.world->tick;
	const auto view = g_engine_context.viewport->get_main_camera_rect();
	if (view.width > 0) { // not before the first frame
		world.view_x = static_cast<uint32_t>(view.x);
		world.view_y = static_cast<uint32_t>(view.y);
	}

	VectorWriter out;
	sfc::write_sfc_v2_file(out, world);
	return out.vector();
}

void load(const fs::path& sfc_path) {
	fmt::print("* Loading Creatures 2 world: {:?}\n", sfc_path.string());
	auto world = std::make_unique<sfc::SFCFileV2>(sfc::read_sfc_v2_file(sfc_path));

	auto& map = *world->map;
	g_engine_context.map->set_background(gallery_for(*map.background, true));
	const auto& background = g_engine_context.map->get_background();
	if (background.width(0) != CREATURES1_WORLD_WIDTH || background.height(0) != world_height()) {
		throw Exception(fmt::format("Expected the Creatures 2 background to be {}x{} but got {}x{}", CREATURES1_WORLD_WIDTH, world_height(), background.width(0), background.height(0)));
	}
	for (auto& r : map.rooms) {
		if (!r) {
			continue;
		}
		Room room;
		room.left = r->left;
		room.top = r->top;
		room.right = r->right;
		room.bottom = r->bottom;
		room.type = static_cast<int32_t>(r->type);
		g_engine_context.map->add_room(std::move(room));
	}

	s_records.clear();
	s_mapping.clear();
	Loader loader;
	for (auto& o : world->objects) {
		loader.owners[o.get()] = o;
	}
	for (auto& s : world->sceneries) {
		loader.owners[s.get()] = s;
	}
	for (auto& o : world->objects) {
		loader.load(o.get());
	}
	for (auto& s : world->sceneries) {
		loader.load(s.get());
	}
	for (auto& [button, lift] : loader.buttons) {
		g_engine_context.objects->try_get(button)->as_call_button()->lift = object_for(lift);
	}
	fmt::print("INFO [C2World] {} rooms, {} objects, {} sceneries\n", map.live_rooms, world->objects.size(), world->sceneries.size());

	g_engine_context.viewport->set_scroll_position(numeric_cast<int32_t>(world->view_x), numeric_cast<int32_t>(world->view_y));
	s_world = std::move(world);
	g_engine_context.viewport->infinite_scroll = s_world->settings[1] != 0; // game 2 1
	s_cells_for = nullptr; // index the new rooms
	g_engine_context.world->tick = s_world->tick; // the calendar and rooms go by this (C2-TICK-073)
	C2Scripts::load(*s_world);
	C2Music::load();
	// testing: OPENC2_TEST_WHERE="<family> <genus> <species>" prints where those objects are as
	// the world loads, and their room
	auto where = [](const char* when) {
		static const char* spec = std::getenv("OPENC2_TEST_WHERE");
		int f = -1, g = -1, sp = -1;
		if (!spec || std::sscanf(spec, "%d %d %d", &f, &g, &sp) != 3) {
			return;
		}
		for (auto* o : *g_engine_context.objects) {
			if (o->family != f || o->genus != g || record(*o).species != sp) continue;
			const auto b = o->get_bbox();
			const auto* r = room_at(b.x + b.width / 2, b.y + b.height - 1);
			fmt::print("TEST [Where] {} uid {} box ({:.0f}, {:.0f}) {:.0f}x{:.0f} room {} attr {} size {} floor value {}\n", when, o->uid.to_integral(), b.x, b.y, b.width, b.height, r ? static_cast<int>(r->id) : -1, static_cast<int>(o->attr), record(*o).size, r ? static_cast<int>(r->floor_value) : -1);
		}
	};
	where("loaded");
	// and OPENC2_TEST_ROOMS="<id>,<id>..." prints those rooms: box, type, doors, floor points
	if (const char* ids = std::getenv("OPENC2_TEST_ROOMS")) {
		std::stringstream list(ids);
		std::string id;
		while (std::getline(list, id, ',')) {
			const auto* r = room(std::atoi(id.c_str()));
			if (!r) continue;
			std::string doors;
			static const char* SIDES[4] = {"L", "R", "U", "D"};
			for (int side = 0; side < 4; ++side) {
				for (auto& d : r->doors[static_cast<size_t>(side)]) {
					if (d) doors += fmt::format(" {}:{}({})", SIDES[side], d->neighbour, d->openness);
				}
			}
			std::string floor;
			for (auto& [x, y] : r->floor_points) floor += fmt::format(" ({},{})", x, y);
			fmt::print("TEST [Room] {} ({}, {})-({}, {}) type {} drop {} doors{} floor{}\n", r->id, r->left, r->top, r->right, r->bottom, r->type, r->drop_status, doors, floor);
		}
	}
	for (auto* o : *g_engine_context.objects) {
		rescue_stranded(*o); // C2-FIX-108
	}
	where("after rescue");
}

} // namespace C2World

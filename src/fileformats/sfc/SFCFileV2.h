#pragma once

// The Creatures 2 world file (Clean Specs/Creatures 2/03-PERSISTENCE.md). Fields whose meaning
// isn't known yet are kept as they are, so a world is written back byte for byte.

#include "fileformats/MFCObject.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>

class Reader;
class Writer;

namespace sfc {

struct CGalleryV2;
struct CRoomV2;
struct LiftV2;
struct MapDataV2;

// C2-SFC-031
struct ImageV2 {
	std::array<uint8_t, 3> unused;
	int32_t width;
	int32_t height;
	int32_t offset;
};

struct CGalleryV2 : MFCObject {
	std::array<uint8_t, 4> filename_bytes;
	uint32_t first_image;
	uint32_t reserved;
	std::vector<ImageV2> images;

	std::string filename() const;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar.size_u32(images);
		ar(std::span(filename_bytes));
		ar(first_image);
		ar(reserved);
		for (auto& image : images) {
			ar(std::span(image.unused));
			ar(image.width);
			ar(image.height);
			ar(image.offset);
		}
	}
};

// C2-SFC-034
struct CDoorV2 : MFCObject {
	uint8_t openness;
	uint16_t neighbour;
	uint16_t reserved;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(openness);
		ar(neighbour);
		ar(reserved);
	}
};

// C2-SFC-032
struct CRoomV2 : MFCObject {
	enum { DOOR_LEFT, DOOR_RIGHT, DOOR_UP, DOOR_DOWN };

	uint32_t id;
	MapDataV2* owner = nullptr;
	int32_t left, top, right, bottom;
	std::array<std::vector<std::shared_ptr<CDoorV2>>, 4> doors;
	uint32_t type;
	uint8_t floor_value;
	uint8_t inorganic_nutrients;
	uint8_t organic_nutrients;
	uint8_t temperature;
	int32_t heat_source;
	uint8_t pressure;
	int32_t pressure_source;
	int32_t wind_x, wind_y;
	uint8_t light;
	int32_t light_source;
	uint8_t radiation;
	int32_t radiation_source;
	std::array<uint8_t, 800> bacteria;
	std::vector<std::pair<uint32_t, uint32_t>> floor_points;
	uint32_t reserved;
	std::string music;
	uint32_t drop_status;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(id);
		ar(owner);
		ar(left);
		ar(top);
		ar(right);
		ar(bottom);
		for (auto& list : doors) {
			ar.size_u16(list);
			for (auto& door : list) {
				ar(door);
			}
		}
		ar(type);
		ar(floor_value);
		ar(inorganic_nutrients);
		ar(organic_nutrients);
		ar(temperature);
		ar(heat_source);
		ar(pressure);
		ar(pressure_source);
		ar(wind_x);
		ar(wind_y);
		ar(light);
		ar(light_source);
		ar(radiation);
		ar(radiation_source);
		ar(std::span(bacteria));
		ar.size_u16(floor_points);
		for (auto& p : floor_points) {
			ar(p.first);
			ar(p.second);
		}
		ar(reserved);
		ar.raw_mfcstring(music);
		ar(drop_status);
	}
};

// C2-SFC-030
struct MapDataV2 : MFCObject {
	uint32_t format;
	uint32_t time_of_day;
	uint32_t day;
	uint32_t year;
	std::shared_ptr<CGalleryV2> background;
	uint32_t live_rooms;
	std::array<std::shared_ptr<CRoomV2>, 300> rooms;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(format);
		ar(time_of_day);
		ar(day);
		ar(year);
		ar(background);
		ar(live_rooms);
		for (auto& room : rooms) {
			ar(room);
		}
	}
};

// C2-SFC-046
struct EntityV2 : MFCObject {
	std::shared_ptr<CGalleryV2> gallery;
	uint8_t frame;
	uint8_t base;
	int32_t z_order;
	int32_t x;
	int32_t y;
	uint8_t has_animation;
	uint8_t animation_position = 0;
	std::array<uint8_t, 99> animation_bytes{};

	std::string animation_string() const;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(gallery);
		ar(frame);
		ar(base);
		ar(z_order);
		ar(x);
		ar(y);
		ar(has_animation);
		if (has_animation) {
			ar(animation_position);
			ar(std::span(animation_bytes));
		}
	}
};

// C2-SFC-045
struct ScriptV2 {
	uint8_t genus;
	uint8_t family;
	uint16_t eventno;
	uint16_t species;
	std::string text;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(genus);
		ar(family);
		ar(eventno);
		ar(species);
		ar.raw_mfcstring(text);
	}
};

// C2-SFC-040: the record every object class begins with
struct ObjectV2 : MFCObject {
	uint8_t genus;
	uint8_t family;
	uint16_t classifier_reserved;
	uint16_t species;
	uint32_t id;
	uint8_t kind;
	uint32_t attr;
	int32_t left, top, right, bottom;
	ObjectV2* pointer_a = nullptr;
	uint8_t actv;
	std::shared_ptr<CGalleryV2> gallery;
	uint32_t tick_rate;
	uint32_t tick_counter;
	ObjectV2* pointer_b = nullptr;
	std::array<uint8_t, 4> current_sound;
	std::array<int32_t, 100> vars;
	uint8_t size;
	uint32_t range;
	int32_t contact;
	uint32_t gravity;
	int32_t velocity_x, velocity_y;
	uint32_t restitution;
	uint32_t air_resistance;
	CRoomV2* room = nullptr;
	uint32_t room_number;
	uint8_t threat;
	uint8_t flags;
	std::vector<ScriptV2> scripts;

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(genus);
		ar(family);
		ar(classifier_reserved);
		ar(species);
		ar(id);
		ar(kind);
		ar(attr);
		ar(left);
		ar(top);
		ar(right);
		ar(bottom);
		ar(pointer_a);
		ar(actv);
		ar(gallery);
		ar(tick_rate);
		ar(tick_counter);
		ar(pointer_b);
		ar(std::span(current_sound));
		for (auto& v : vars) {
			ar(v);
		}
		ar(size);
		ar(range);
		ar(contact);
		ar(gravity);
		ar(velocity_x);
		ar(velocity_y);
		ar(restitution);
		ar(air_resistance);
		ar(room);
		ar(room_number);
		ar(threat);
		ar(flags);
		ar.size_u32(scripts);
		for (auto& s : scripts) {
			s.serialize(ar);
		}
	}
};

// C2-SFC-042
struct SceneryV2 : ObjectV2 {
	std::shared_ptr<EntityV2> part;

	template <typename Archive>
	void serialize(Archive& ar) {
		ObjectV2::serialize(ar);
		ar(part);
	}
};

// C2-SFC-043
struct SimpleObjectV2 : ObjectV2 {
	std::shared_ptr<EntityV2> part;
	int32_t z_order;
	std::array<int8_t, 3> click_bhvr;
	uint8_t touch_bhvr;
	std::vector<std::pair<int32_t, int32_t>> pickup_handles;
	std::vector<std::pair<int32_t, int32_t>> pickup_points;

	template <typename Archive>
	void serialize(Archive& ar) {
		ObjectV2::serialize(ar);
		ar(part);
		ar(z_order);
		for (auto& c : click_bhvr) {
			ar(c);
		}
		ar(touch_bhvr);
		ar.size_u16(pickup_handles);
		for (auto& p : pickup_handles) {
			ar(p.first);
			ar(p.second);
		}
		ar.size_u16(pickup_points);
		for (auto& p : pickup_points) {
			ar(p.first);
			ar(p.second);
		}
	}
};

struct PointerToolV2 : SimpleObjectV2 {
	std::array<uint8_t, 51> extra;

	template <typename Archive>
	void serialize(Archive& ar) {
		SimpleObjectV2::serialize(ar);
		ar(std::span(extra));
	}
};

struct CallButtonV2 : SimpleObjectV2 {
	LiftV2* lift = nullptr;
	uint8_t floor;

	template <typename Archive>
	void serialize(Archive& ar) {
		SimpleObjectV2::serialize(ar);
		ar(lift);
		ar(floor);
	}
};

// C2-SFC-044
struct CompoundPartV2 {
	std::shared_ptr<EntityV2> entity;
	int32_t x;
	int32_t y;
};

struct CompoundObjectV2 : ObjectV2 {
	std::vector<CompoundPartV2> parts;
	std::array<std::array<int32_t, 4>, 6> hotspots;
	std::array<int32_t, 6> hotspot_functions;
	std::array<std::pair<uint16_t, uint16_t>, 6> hotspot_messages;
	std::array<uint8_t, 6> hotspot_masks;

	template <typename Archive>
	void serialize(Archive& ar) {
		ObjectV2::serialize(ar);
		ar.size_u32(parts);
		for (auto& part : parts) {
			ar(part.entity);
			ar(part.x);
			ar(part.y);
		}
		for (auto& h : hotspots) {
			for (auto& v : h) {
				ar(v);
			}
		}
		for (auto& f : hotspot_functions) {
			ar(f);
		}
		for (auto& m : hotspot_messages) {
			ar(m.first);
			ar(m.second);
		}
		ar(std::span(hotspot_masks));
	}
};

struct VehicleV2 : CompoundObjectV2 {
	int32_t vehicle_velocity_x;
	int32_t vehicle_velocity_y;
	uint32_t fraction_x;
	uint32_t fraction_y;
	std::array<uint32_t, 4> cabin;
	uint32_t bump;

	template <typename Archive>
	void serialize(Archive& ar) {
		CompoundObjectV2::serialize(ar);
		ar(vehicle_velocity_x);
		ar(vehicle_velocity_y);
		ar(fraction_x);
		ar(fraction_y);
		for (auto& c : cabin) {
			ar(c);
		}
		ar(bump);
	}
};

struct LiftV2 : VehicleV2 {
	uint32_t floor_count;
	uint32_t current_floor;
	std::array<uint8_t, 5> marker;
	std::array<std::pair<uint32_t, uint16_t>, 8> call_heights;
	uint32_t aligned;

	template <typename Archive>
	void serialize(Archive& ar) {
		VehicleV2::serialize(ar);
		ar(floor_count);
		ar(current_floor);
		ar(std::span(marker));
		for (auto& c : call_heights) {
			ar(c.first);
			ar(c.second);
		}
		ar(aligned);
	}
};

struct BlackboardWordV2 {
	uint32_t value;
	std::array<uint8_t, 11> text;
};

struct BlackboardV2 : CompoundObjectV2 {
	std::array<uint32_t, 3> colours;
	uint8_t text_x;
	uint8_t text_y;
	std::array<BlackboardWordV2, 48> words;

	template <typename Archive>
	void serialize(Archive& ar) {
		CompoundObjectV2::serialize(ar);
		for (auto& c : colours) {
			ar(c);
		}
		ar(text_x);
		ar(text_y);
		for (auto& w : words) {
			ar(w.value);
			ar(std::span(w.text));
		}
	}
};

// C2-SFC-050
struct MacroV2 : MFCObject {
	std::array<uint32_t, 3> state;
	std::string script;
	uint32_t ip;
	std::array<int32_t, 20> stack;
	uint32_t sp;
	std::array<int32_t, 100> vars;
	ObjectV2* ownr = nullptr;
	ObjectV2* from = nullptr;
	ObjectV2* third = nullptr;
	ObjectV2* targ = nullptr;
	ObjectV2* fifth = nullptr;
	std::array<uint32_t, 8> extra;

	template <typename Archive>
	void serialize(Archive& ar) {
		for (auto& s : state) {
			ar(s);
		}
		ar.raw_mfcstring(script);
		ar(ip);
		for (auto& s : stack) {
			ar(s);
		}
		ar(sp);
		for (auto& v : vars) {
			ar(v);
		}
		ar(ownr);
		ar(from);
		ar(third);
		ar(targ);
		ar(fifth);
		for (auto& e : extra) {
			ar(e);
		}
	}
};

struct FavouritePlaceV2 {
	std::string name;
	uint16_t x;
	uint16_t y;
};

// C2-SFC-020: the whole file, in order
struct SFCFileV2 {
	std::shared_ptr<MapDataV2> map;
	std::vector<std::shared_ptr<ObjectV2>> objects;
	std::vector<std::shared_ptr<SceneryV2>> sceneries;
	std::vector<ScriptV2> scripts;
	uint32_t view_x;
	uint32_t view_y;
	ObjectV2* selected_creature = nullptr;
	std::array<FavouritePlaceV2, 6> favourite_places;
	std::vector<std::vector<std::string>> toolbar_lists;
	std::vector<std::shared_ptr<MacroV2>> macros;
	std::vector<ObjectV2*> discarded;
	std::vector<ObjectV2*> event_bar;
	std::array<uint32_t, 5> score;
	uint32_t tick;
	std::vector<std::array<uint8_t, 4>> monikers;
	uint32_t mutations;
	uint32_t unused;
	std::array<uint32_t, 4> background_tiling; // tile width, tile height, tiles across, tiles down
	std::array<std::pair<uint32_t, uint32_t>, 20> tool_states;
	std::array<uint32_t, 4> settings; // game 2 0, game 2 1, music switch, music event state

	template <typename Archive>
	void serialize(Archive& ar) {
		ar(map);
		ar.size_u32(objects);
		for (auto& o : objects) {
			ar(o);
		}
		ar.size_u32(sceneries);
		for (auto& s : sceneries) {
			ar(s);
		}
		ar.size_u32(scripts);
		for (auto& s : scripts) {
			s.serialize(ar);
		}
		ar(view_x);
		ar(view_y);
		ar(selected_creature);
		for (auto& f : favourite_places) {
			ar.raw_mfcstring(f.name);
			ar(f.x);
			ar(f.y);
		}
		ar.size_u16(toolbar_lists);
		for (auto& list : toolbar_lists) {
			ar.size_u16(list);
			for (auto& s : list) {
				ar.raw_mfcstring(s);
			}
		}
		ar.size_u32(macros);
		for (auto& m : macros) {
			ar(m);
		}
		ar.size_u32(discarded);
		for (auto& d : discarded) {
			ar(d);
		}
		ar.size_u32(event_bar);
		for (auto& e : event_bar) {
			ar(e);
		}
		for (auto& s : score) {
			ar(s);
		}
		ar(tick);
		ar.size_u32(monikers);
		for (auto& m : monikers) {
			ar(std::span(m));
		}
		ar(mutations);
		ar(unused);
		for (auto& t : background_tiling) {
			ar(t);
		}
		for (auto& t : tool_states) {
			ar(t.first);
			ar(t.second);
		}
		for (auto& s : settings) {
			ar(s);
		}
	}
};

// Throws if the file isn't a complete Creatures 2 world (C2-SFC-023), including when bytes remain.
SFCFileV2 read_sfc_v2_file(Reader& in);
SFCFileV2 read_sfc_v2_file(const std::filesystem::path& path);
void write_sfc_v2_file(Writer& out, SFCFileV2&);
void write_sfc_v2_file(const std::filesystem::path& path, SFCFileV2&);

} // namespace sfc

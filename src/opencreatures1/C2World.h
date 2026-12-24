#pragma once

#include "objects/ObjectHandle.h"

#include <filesystem>
#include <stdint.h>
#include <vector>

class Object;
namespace sfc {
struct CRoomV2;
struct MacroV2;
struct ObjectV2;
struct SFCFileV2;
} // namespace sfc

// Creatures 2 worlds (Clean Specs/Creatures 2/03-PERSISTENCE.md), loaded into the engine and
// saved from it. The file's records stay in memory, so what the engine doesn't hold yet
// (the 100 object variables, physics, the rooms) lives in them and goes back out as it came.
namespace C2World {

// Whether the folder is a Creatures 2 installation: creatures2.exe and World.sfc, with the
// Images and Genetics folders.
bool is_game_folder(const std::filesystem::path& folder);

// Replaces the engine's world with the file's. Throws if it isn't a complete C2 world.
void load(const std::filesystem::path& sfc_path);

// The world as it was read, for the parts the engine doesn't hold yet.
const sfc::SFCFileV2* loaded();
sfc::SFCFileV2* loaded_mutable();

// An object's Creatures 2 record: what the engine's objects don't hold yet (the 100 object
// variables, physics, size, range, threat). Objects made by scripts get a new one.
sfc::ObjectV2& record(const Object&);
// Lets go of the records of objects that have gone
void forget_gone();

// The world as it stands now, in the file format: every object's state goes back into its
// record, and what scripts made and destroyed is added and taken out (C2-SFC-020). Message
// panels and speech bubbles aren't kept: they're gone in a moment anyway.
std::vector<uint8_t> save_bytes();

// The engine object a world-file object became, or none
ObjectHandle object_for(const sfc::ObjectV2*);

// The game flags of CAOS `game cat var` (C2-CMD-097, C2-UI-032, C2-UI-033): cat 0 is a tool
// slot's custom condition, cat 1 its advanced option (slots 0 to 19); cat 2 var 0 is the Ettin and
// Grendel selector and var 1 infinite scroll, which takes effect at once. All are saved with the
// world. Out of range reads give 0 and writes do nothing.
int32_t game_flag(int32_t cat, int32_t var);
void set_game_flag(int32_t cat, int32_t var, int32_t value);
// the unlock-every-power-up command (C2-UI-012)
void activate_game_states();

// The room containing a point (C2-WORLD-010), or nullptr; rooms by number
sfc::CRoomV2* room_at(float x, float y);
sfc::CRoomV2* room(int32_t number);
// Moves a free object found in no room up to the nearest room above (C2-FIX-108, 122, 142);
// returns whether it moved
bool rescue_stranded(Object&);

} // namespace C2World

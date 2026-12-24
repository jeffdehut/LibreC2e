#pragma once

#include <array>
#include <filesystem>
#include <stdint.h>
#include <set>
#include <string>
#include <vector>

struct Creature;

// What Creatures 2 keeps about each creature's life (Clean Specs/Creatures 2/
// 20-HISTORY-AND-GENEALOGY.md): the register file, `cr_<moniker>`, and the game log, in the world's
// History folder. Ours is in the world's own folder, never the game's.
namespace C2History {

// One creature's register (C2-HIST-011)
struct Register {
	std::string moniker, name = "<UnNamed>";
	std::string mother, mother_name, father, father_name;
	std::string birth_stamp, birthplace = "The birthplace";
	std::string owner, homepage, notes, email;
	uint32_t status = 0; // 0 alive, 1 dead, 2 exported
	uint32_t sex = 0;
	std::string epitaph;
	int32_t photo = -1;
	uint32_t death_time = 0, birth_time = 0, death_registered = 0, genus = 0, stage = 0;
	std::array<uint8_t, 256> chemicals{};
};

std::vector<uint8_t> file_bytes(const Register&);
// Throws if the bytes are cut short
Register parse(const std::vector<uint8_t>&);
// `HH:MM Mon DD YYYY` for a time in seconds since 1970, local time
std::string stamp(uint32_t time);

// The world's History folder, and the registers in it
std::filesystem::path folder();
bool read(const std::string& moniker, Register&);
std::vector<Register> all();

// Writes a register file as it is (the Graveyard Kit does this itself, C2-HIST-028)
void write_register(const Register&);
// The events (C2-HIST-021 to 029): each writes the register and the log as the original does
void born(Creature&);
void stage(Creature&);
void died(Creature&);
void name(Creature&, const std::string& name);
void exported(Creature&);
void imported(Creature&);
// Owner details from the Owner Kit, written for the selected creature (C2-HIST-027)
void set_details(Creature&, const Register&);

// The counters (C2-HIST-040): generation-1 eggs, natural eggs, deaths, imports, exports, Norns
// alive. The first five are in the world file; the sixth is ours (C2-IMP-019).
enum Counter { GEN1_EGGS, NATURAL_EGGS, DEATHS, IMPORTS, EXPORTS, ALIVE };
int32_t counter(Counter);
void count(Counter, int32_t by = 1);
// The raw tally, for saving (C2-FIX-233: counter() takes Norns alive and deaths from the registers)
int32_t tally(Counter);
// C2-FIX-234: an unnamed parent is stored with an empty name; this is what to show for a stored one
bool is_unnamed(const std::string& stored);
std::string display_name(const std::string& stored);
// C2-FIX-232: an imported creature renamed from a clashing moniker, so that a family tree can
// tell its children from the other bearer's; kept in the world's History folder
void note_renamed(const std::string& new_moniker, const std::string& old_moniker);
std::vector<std::string> renamed_from(const std::string& moniker);
// C2-FIX-229: a creature the engine removes without a death (`kill`) is recorded as dead
void removed(Creature&);
// C2-FIX-229: on loading, a register that says alive for a creature no longer in the world is
// corrected to dead; returns how many
int32_t correct_killed(const std::set<std::string>& living);
// testing: the clock, and the folder, so the fixtures can fix them
void set_clock(uint32_t (*now)());
void set_folder(const std::filesystem::path&);

} // namespace C2History

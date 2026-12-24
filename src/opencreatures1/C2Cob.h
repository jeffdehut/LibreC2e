#pragma once

#include "PathManager.h"

#include <filesystem>
#include <stdint.h>
#include <string>
#include <vector>

// Creatures 2 agent files: reading them, and injecting and removing their agents in the running
// world (Clean Specs/Creatures 2/06-CLASSIFIERS-AND-AGENTS.md C2-COB-001 to C2-COB-062, and
// 30-KITS.md C2-KIT-070 to C2-KIT-072 for the Injector's rules).
//
// Where things go (the game's own folders are never written):
//  - the sprites and sounds an agent carries are written to the engine's data folder
//    (BreedLibrary::folder()'s parent) under Agents/Images and Agents/Sounds, and the path
//    lookup (PathManager::find_path) falls back to them when the game's folder lacks the file;
//  - how many uses are left and when an agent was last used (C2-KIT-070) are kept in
//    Agents/state.txt of the same folder, one line per agent keyed by the cob's file name and the
//    agent's index in it, not in the cob (the original rewrites the file, likely).
namespace C2Cob {

// As stored (C2-COB-008): 5-6-5 bits, black (0) is the background
struct Thumbnail {
	int32_t width = 0, height = 0;
	std::vector<uint16_t> pixels;
};

struct Dependency {
	int32_t kind = 0; // 0 sprite, 1 sound (C2-COB-007)
	std::string name;
};

// All text is as stored: one byte per character in a Windows Western code page (C2-COB-004),
// line breaks in the description are CR LF.
struct Agent {
	std::string name, description;
	int32_t quantity = -1; // uses left; -1 infinite (stored as 65,535, C2-COB-003)
	uint32_t last_used = 0; // seconds since 1970 (the host's clock, C2-KIT-070); 0 never
	int32_t reuse_interval = 0; // real seconds that must pass after a use (C2-KIT-070)
	std::vector<std::string> event_scripts; // full `scrp f g s e ...` texts, without a closing endm
	std::string install, remove;
	std::vector<Dependency> dependencies;
	Thumbnail thumbnail;
	std::filesystem::path file; // where it came from
	size_t index = 0; // which agent in its file (C2-COB-010)
};

// Every agent in a .cob, .cob.gz or .zcob file. Quantity and last use are those kept in the
// engine's state (above) if it has any for the agent, else the file's. Throws Exception with
// our wording for bad files (C2-COB-041 gives the Injector's): "isn't an agent file for Creatures 2",
// "unexpected file format".
std::vector<Agent> read(const std::filesystem::path&);
// The same from the bytes of an uncompressed or compressed file, named `name` in messages
// (no engine state is applied)
std::vector<Agent> read_bytes(const std::vector<uint8_t>&, const std::string& name = "");

// Why it can't be used now, or empty if it can: quantity 0, or the reuse interval not run out
// since the last use (C2-KIT-070). `now` is seconds since 1970.
std::string unusable(const Agent&, uint32_t now);
// The time left as the Injector writes it: "N Day(s)" from a day up, else hours, minutes and
// seconds, else minutes and seconds (C2-KIT-070)
std::string time_left_text(uint32_t seconds);
// Seconds until the agent can be used again, 0 if it can (ignoring quantity)
uint32_t seconds_left(const Agent&, uint32_t now);

// Injects into the running world (C2-COB-020): checks the dependencies ("A required file is
// missing" naming one), makes the bundled files available, stores the event scripts (replacing
// the same classifier and event) and runs the install script once. Then counts the use: last-use
// time = now, quantity down by one unless infinite (C2-KIT-070). Refuses, returning false with
// the reason in `why`, if the agent isn't usable now (the state is re-read, so a stale Agent is
// harmless) or a dependency is missing. Nothing is changed on refusal.
bool inject(const Agent&, std::string& why);
// Runs the remove script (C2-COB-022), without the checks. The sprite and sound files stay.
void remove(const Agent&);

// For PathManager: a file the injected agents brought, or empty (PATH_TYPE_IMAGE / PATH_TYPE_SOUND)
std::filesystem::path find_dependency(PathType, const std::string& name);

// The compressed forms (C2-COB-012, C2-KIT-072): .cob.gz is a gzip stream of the whole cob file.
// The layout of .zcob is not documented; it is read as a zlib or gzip stream (optionally after
// a 4 or 8 byte prefix) and written as zlib. Both functions throw Exception on bad input.
std::vector<uint8_t> compress(const std::vector<uint8_t>& cob, bool gzip);
std::vector<uint8_t> decompress(const std::vector<uint8_t>&);
// The Injector's Compression page: one agent file compressed (to <name>.gz, gzip) or uncompressed
// (to .cob). The new file is checked before the old one is removed; throws Exception, leaving
// the old file as it was, on bad input or when the new name is taken. Returns the status line.
std::string convert_file(const std::filesystem::path&, bool to_compressed);

// Testing hooks from the environment (OPENC2_TEST_INJECT, OPENC2_TEST_REMOVE, OPENC2_TEST_COUNT),
// called every tick by C2Scripts::tick with the ticks since the session began
void test_tick(uint32_t session_ticks);

} // namespace C2Cob

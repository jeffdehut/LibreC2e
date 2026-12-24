#pragma once

#include "C2Chemistry.h"
#include "C2Language.h"

#include <array>
#include <stdint.h>
#include <string>
#include <vector>

struct Creature;

// Creatures 2 creature exports (Clean Specs/Creatures 2/19-EGGS-AND-EXPORTS.md, C2-EXP-010 to
// C2-EXP-028, over the creature record of 03-PERSISTENCE.md, C2-CREA-001 to C2-CREA-024): a
// `.exp` file is an object archive holding a Creature record and one or two CGenome records.
//
// The file is read into an Image and written from one. An Image holds plain values and nothing
// of the engine, so the fixtures can drive it without a world.
namespace C2Export {

// A sprite file reference (C2-SFC-031)
struct Gallery {
	std::string name; // four characters
	uint32_t first_image = 0, reserved = 0;
	struct Frame {
		uint32_t width = 0, height = 0, offset = 0;
	};
	std::vector<Frame> frames;
};

// A body part: a body or a limb's link (C2-SFC-046, C2-CREA-020)
struct Part {
	Gallery gallery;
	uint8_t frame = 0, base = 0;
	int32_t z = 0;
	uint32_t x = 0, y = 0;
	bool animated = false;
	uint8_t animation_position = 0;
	std::array<uint8_t, 99> animation{};
	uint32_t angle = 0, view = 0;
	std::vector<uint8_t> extra; // the body's 120 bytes of attachments, or a limb's 40
};

// What every object record starts with (C2-SFC-040), less its pointers and scripts
struct ObjectRecord {
	uint8_t genus = 0, family = 4;
	uint16_t species = 0;
	uint32_t number = 0; // the importer's world gives it a new one (C2-SFC-041)
	uint8_t kind = 0;
	uint32_t attr = 0;
	std::array<int32_t, 4> bounds{};
	uint8_t active = 0;
	uint32_t tick_rate = 0, tick_counter = 0;
	std::array<uint8_t, 4> sound{};
	std::array<int32_t, 100> vars{};
	uint8_t size = 127;
	uint32_t range = 500;
	int32_t contact = -1;
	uint32_t gravity = 10;
	int32_t velocity_x = 0, velocity_y = 0;
	uint32_t restitution = 40, air_resistance = 20;
	uint32_t room_number = 0;
	uint8_t threat = 0, flags = 1;
};

// The creature's register as it's kept at the end of the record (C2-EXP-013, C2-HIST-011). The
// monikers are four characters, or empty for none.
struct Register {
	std::string moniker, name = "<UnNamed>";
	std::string mother, mother_name, father, father_name;
	std::string birth_stamp, place = "The birthplace", owner, homepage, notes, email;
	uint32_t status = 0, sex = 0, reserved = 0;
	std::string epitaph;
	int32_t photo = -1;
	uint32_t death_time = 0, birth_time = 0, third_time = 0;
	uint32_t death_registered = 0, genus = 0, stage = 0;
	std::array<uint8_t, 256> chemicals{};
};

// A genome as the file holds it (C2-EXP-014): the genome file without its "dna2"
struct Genome {
	std::string moniker;
	uint32_t sex = 0;
	uint8_t stage = 0;
	std::vector<uint8_t> bytes;
};

constexpr size_t LOBES_MAX = 16;

struct Image {
	ObjectRecord object;
	Gallery own_gallery;
	std::array<std::string, 2> head_strings; // after the three monikers (C2-CREA-003 item 2)
	std::array<std::string, 256> poses; // the 256 short strings: the pose strings (C2-CREA-003 item 10)
	std::array<std::string, 16> gaits;  // the 16 long ones: the walking animations (item 11)
	std::array<uint32_t, 4> positions{}; // the two positions of items 14 and 15, x and y each
	Part body;
	std::array<std::vector<Part>, 6> limbs; // head, left thigh, right thigh, left arm, right arm, tail
	std::array<C2Language::Word, C2Language::SLOTS> words;
	std::array<std::array<int32_t, 2>, 40> seen; // where each kind was last seen, -1 for never
	struct Stimulus {
		std::array<uint8_t, 4> head{};
		std::array<uint8_t, 8> pairs{}; // chemical, amount, four times
	};
	std::array<Stimulus, 46> stimuli;
	C2Chemistry::Body body_state; // chemistry, organs and brain (C2-CREA-021 to C2-CREA-023)
	std::array<uint8_t, 2> lead_bytes{}; // the state block's two leading bytes
	uint32_t pregnant_by = 0;             // its third number: the child's moniker (C2-EXP-016), or 0
	std::vector<std::array<uint32_t, 10>> instincts;
	uint32_t instinct_flag = 0;
	std::array<std::array<uint32_t, 17>, 40> weights{};
	std::array<uint32_t, 3> bubble_numbers{};
	std::array<uint32_t, 81> voice_tables{};
	struct Syllable {
		std::array<uint8_t, 4> name{};
		uint32_t length = 0;
	};
	std::array<Syllable, 32> voice_syllables;
	Register reg;
	std::vector<Genome> genomes; // the creature's, then her child's if she carries one
};

// Throws an Exception with the importer's one message for anything wrong (C2-EXP-021)
std::vector<uint8_t> write(const Image&);
// `end`, if given, is where the last record stopped
Image read(const std::vector<uint8_t>&, size_t* end = nullptr);

// The player-facing text of every import failure (C2-EXP-021), in English
extern const char* const UNABLE_TO_IMPORT;

// Where an imported creature is put (C2-EXP-024)
constexpr float IMPORT_X = 4900, IMPORT_Y = 796;

// Four characters packed as the file does, first character in the lowest byte
uint32_t pack_moniker(const std::string&);
std::string unpack_moniker(uint32_t);

// --- the engine's side: a living creature to a file and back ---

// A living creature as the bytes of an export (C2-EXP-004 step 1 and 3): her register's status
// becomes 2. Throws, with nothing kept, if her genome file is missing or isn't one (C2-EXP-015).
// The caller writes the file and then removes her from the world.
std::vector<uint8_t> export_bytes(Creature&);

// The creature in an export's bytes, put into the world at (x, y) (C2-EXP-021 to C2-EXP-024):
// her genomes are written to the Genetics folder, and she gets a new moniker if a living creature
// has hers. Throws UNABLE_TO_IMPORT for a file that isn't readable.
Creature* import_bytes(const std::vector<uint8_t>&, float x, float y);

// The test-only environment hooks, run every tick: OPENC2_C2_EXPORT_AT and OPENC2_C2_EXPORT_AT2="<tick>:<file>" export
// the first Norn at that tick of the session and removes her; OPENC2_C2_IMPORT and OPENC2_C2_IMPORT2="<tick>:<file>"
// imports a file at that tick
void run_test_hooks(uint32_t tick);

} // namespace C2Export

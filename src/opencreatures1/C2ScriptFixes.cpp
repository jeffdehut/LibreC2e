#include "C2ScriptFixes.h"

#include "C2Fixes.h"
#include "C2Scripts.h"
#include "C2World.h"
#include "EngineContext.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "objects/Object.h"
#include "objects/ObjectManager.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

namespace C2ScriptFixes {

namespace {

// A script's text with every `find` replaced; left as it is when `replacement` is already there
// (so a correction made twice changes nothing more) or `find` isn't
bool replace_all(std::string& text, const std::string& find, const std::string& replacement) {
	if (text.find(replacement) != std::string::npos || text.find(find) == std::string::npos) {
		return false;
	}
	size_t at = 0;
	while ((at = text.find(find, at)) != std::string::npos) {
		text.replace(at, find.size(), replacement);
		at += replacement.size();
	}
	return true;
}

// A passage of an original script, known by its length and fingerprint (GameText::fingerprint):
// no script text of the original game is kept here, the passage is found in the player's own
// copy of the script
struct Passage {
	uint16_t length;
	uint64_t hash;
};

// A piece of a correction: `length` characters of the found passage from `from`, or new text
struct Piece {
	uint16_t from, length;
	const char* text = nullptr;
};

// where the passage starts in `text` at or after `start`, by a rolling fingerprint
size_t find_passage(const std::string& text, Passage passage, size_t start = 0) {
	const size_t n = passage.length;
	if (n == 0 || start + n > text.size()) {
		return std::string::npos;
	}
	uint64_t top = 1; // BASE to the power n
	for (size_t i = 0; i < n; ++i) {
		top *= 1000003u;
	}
	uint64_t h = 0;
	for (size_t i = start; i < text.size(); ++i) {
		h = h * 1000003u + static_cast<unsigned char>(text[i]);
		if (i >= start + n) {
			h -= top * static_cast<unsigned char>(text[i - n]);
		}
		if (i + 1 >= start + n && h == passage.hash) {
			return i + 1 - n;
		}
	}
	return std::string::npos;
}

// replace_all, for an original passage: the replacement is built from pieces of the passage
bool replace_passage(std::string& text, Passage passage, std::initializer_list<Piece> pieces) {
	const size_t at = find_passage(text, passage);
	if (at == std::string::npos) {
		return false;
	}
	const std::string found = text.substr(at, passage.length);
	std::string replacement;
	for (const auto& piece : pieces) {
		replacement += piece.text ? std::string(piece.text) : found.substr(piece.from, piece.length);
	}
	return replace_all(text, found, replacement);
}

// The commands of a script (they're separated by commas) that don't start with `prefix`
void drop_commands(std::string& text, const std::string& prefix) {
	std::string out;
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(',', start);
		if (end == std::string::npos) {
			end = text.size();
		}
		const std::string command = text.substr(start, end - start);
		if (command.compare(0, prefix.size(), prefix) != 0) {
			if (!out.empty()) {
				out += ',';
			}
			out += command;
		}
		start = end + 1;
	}
	text = out;
}

bool is(int f, int g, int s, int e, int F, int G, int S, int E) {
	return f == F && g == G && s == S && e == E;
}

// The sleep script as the Sleep Update's description gives it (Clean Specs 06, C2-COB-033): no
// debug text, no rest for the merely tired, no disappointment; sleep above tiredness 48 and
// sleepiness 96, wake below 32 and 10. Written from that description.
const char* const CORRECTED_SLEEP =
	"doif driv 5 gt 48,doif driv 6 gt 96,"
	"loop,impt 15,pose 58,aslp 1,wait 15,stm# writ targ 22,impt 5,wait 40,impt 15,stm# writ targ 22,untl driv 6 lt 32,"
	"wait 25,impt 20,drea 4,wait 30,"
	"loop,impt 1,wait 20,untl driv 6 lt 10,aslp 0,endi,endi,endm";

} // namespace

std::string patch(int f, int g, int s, int e, const std::string& original) {
	std::string t = original;
	using C2Fixes::on;

	// ---- C2-FIX-112: every drink source lowers Thirst (Thirst Decrease, chemical 50) ----
	if (on(C2Fixes::THIRST_SOURCES)) {
		const std::string add = "stim writ from 0 255 0 0 50 ";
		if (is(f, g, s, e, 2, 7, 1, 6)) {
			replace_all(t, "97 100 0 0 0 0 0 0", "97 100 50 100 0 0 0 0");
		} else if (is(f, g, s, e, 2, 23, 2, 12)) {
			replace_passage(t, {20, 0x0b0b7fa1e608e805ull}, {{0, 7}, {0, 0, "50"}, {2, 4}, {10, 10}});
		} else if (is(f, g, s, e, 2, 23, 1, 12) || is(f, g, s, e, 2, 25, 10, 12)) {
			replace_all(t, "97 100,kill ownr", "97 100," + add + "100 0 0 0 0 0 0,kill ownr");
		} else if (is(f, g, s, e, 2, 25, 11, 12)) {
			replace_all(t, "79 30,kill ownr", "79 30," + add + "40 0 0 0 0 0 0,kill ownr");
		} else if (is(f, g, s, e, 2, 25, 13, 12)) {
			replace_all(t, "74 50,kill ownr", "74 50," + add + "40 0 0 0 0 0 0,kill ownr");
		} else if (is(f, g, s, e, 2, 25, 1, 12)) {
			// a tomato is juicy
			replace_all(t, "37 100,endi", "37 100," + add + "40 0 0 0 0 0 0,endi");
		}
	}
	// ---- C2-FIX-117, 150: express need ends after 10 ticks, standing ----
	if (on(C2Fixes::EXPRESS_NEED) && is(f, g, s, e, 4, 0, 0, 24)) {
		replace_passage(t, {30, 0x158c004c2f32afa1ull}, {{0, 23}, {0, 0, "10,pose 12"}, {25, 5}});
	}
	// ---- C2-FIX-290: the corrected sleep script, when asked for and the development one is there ----
	if (on(C2Fixes::SLEEP_UPDATE) && is(f, g, s, e, 4, 0, 0, 41) && t.find("dbgm [SLEEP") != std::string::npos) {
		t = CORRECTED_SLEEP;
	}
	// ---- C2-FIX-269: the plain retreat ----
	if (on(C2Fixes::RETREAT_WALK) && is(f, g, s, e, 4, 0, 0, 21)) {
		// close the Pain branch with its own return, so the plain walk is the third case
		replace_passage(t, {91, 0x8051fed62d69fe2bull}, {{0, 8}, {13, 44}, {8, 5}, {57, 34}});
	}
	// ---- C2-FIX-270: the Slinky's right-hand run starts its second part at image 24 ----
	if (on(C2Fixes::SLINKY_FRAMES) && is(f, g, s, e, 2, 13, 9, 9)) {
		replace_all(t, "base 25,anim [012]", "base 24,anim [012]");
	}
	// ---- C2-FIX-271: the cheese machine's stimulus has its missing features number ----
	if (on(C2Fixes::CHEESE_STIMULUS) && f == 2 && g == 8 && s == 1 && e <= 2) {
		replace_passage(t, {22, 0x120c6d89b7126e6dull}, {{0, 3}, {1, 19}});
	}
	// ---- C2-FIX-266: Ettin and Grendel deaths are counted; the keeper's unused routine goes ----
	if (on(C2Fixes::DEATH_RECORD)) {
		if (f == 4 && (g == 2 || g == 3) && s == 0 && e == 72) {
			replace_all(t, "lock,pose 77,", "lock,dde: died,pose 77,");
			replace_all(t, "snde gdie,wait 600", "snde gdie,evnt ownr,wait 600");
			replace_all(t, "snde edie,wait 600", "snde edie,evnt ownr,wait 600");
		}
		if (is(f, g, s, e, 2, 1, 25, 9)) {
			const auto from = t.find("subr gren,"), to = t.find("subr ettn,");
			if (from != std::string::npos && to != std::string::npos && from < to) {
				t.erase(from, to - from);
			}
		}
	}
	// ---- C2-FIX-246, 261: nothing is taken from a room that has none ----
	if (on(C2Fixes::NUTRIENT_CLAMP)) {
		if (is(f, g, s, e, 2, 18, 9, 9)) { // snails
			replace_passage(t, {44, 0x79a99dbdc4175154ull}, {{0, 16}, {0, 6}, {22, 4}, {10, 3}, {14, 14}, {40, 4}, {27, 17}});
		} else if (is(f, g, s, e, 2, 15, 6, 9)) { // the deadly cap takes 5, so tests for 5
			replace_passage(t, {30, 0xf05ebded1c972a2dull}, {{0, 26}, {0, 0, "e 5,"}});
		} else if (is(f, g, s, e, 2, 21, 7, 9)) { // the puffball spore takes 2
			replace_passage(t, {26, 0xe655fb84b08ad26eull}, {{0, 0, "doif"}, {4, 6}, {0, 0, "ge"}, {9, 4}, {1, 11}, {0, 0, "endi"}, {11, 15}});
		}
	}
	// ---- C2-FIX-259: a planted pear keeps its random seed-batch count unless the seed carries one ----
	if (on(C2Fixes::PEAR_BATCHES) && is(f, g, s, e, 2, 21, 1, 9)) {
		replace_passage(t, {29, 0x3e2dd45a3fe4e252ull}, {{0, 14}, {0, 0, "doif"}, {23, 5}, {0, 0, " gt 0"}, {13, 16}, {0, 0, "endi,"}});
	}
	// ---- the always-on corrections of the agents and the world ----
	// C2-FIX-262 (1): a ripe nut in rich soil is removed like the other failures
	if (is(f, g, s, e, 2, 25, 6, 9)) {
		replace_passage(t, {44, 0x52e58974d9fcece9ull}, {{0, 16}, {21, 20}, {21, 23}});
	}
	// C2-FIX-262 (3): a bitten tomato or nut replants promptly
	if (is(f, g, s, e, 2, 25, 1, 12) || is(f, g, s, e, 2, 25, 6, 12)) {
		replace_all(t, "setv ov00 3,", "setv ov00 3,rndv var0 100 300,tick var0,");
	}
	// C2-FIX-217: a shove pushes the target left or right (messages 10 and 11) instead of giving
	// it the "heard speech" stimuli of the same numbers (C2-SOCIAL-006)
	if (e == 19 && find_passage(t, {31, 0xcdd8b818fe4bd6ecull}) != std::string::npos) {
		replace_passage(t, {31, 0xcdd8b818fe4bd6ecull}, {{0, 0, "mesg"}, {4, 27}});
		replace_passage(t, {31, 0x1b9243841a8f78e5ull}, {{0, 0, "mesg"}, {4, 27}});
	}
	// C2-FIX-263: the first cactus's seed decides only once it has landed
	if (is(f, g, s, e, 2, 21, 2, 9)) {
		replace_passage(t, {61, 0xb7cb74a4401b7c0eull}, {{0, 40}, {0, 0, "ne"}, {12, 3}, {0, 0, "tick 20,stop,endi"}, {29, 32}});
	}
	// C2-FIX-249: the underground critter clears tomatoes again and again, not once
	if (is(f, g, s, e, 2, 20, 14, 9)) {
		replace_passage(t, {26, 0x0b4c84f9199d3712ull}, {{0, 17}, {0, 0, "doif"}, {4, 6}, {0, 0, "gt 0"}, {16, 4}, {3, 7}, {0, 0, "1"}, {11, 15}});
	}
	// C2-FIX-250: the frogs keep their debug bubbles to themselves
	if (f == 2 && g == 20 && s >= 16 && s <= 19) {
		drop_commands(t, "bble [obs");
	}
	// C2-FIX-247: a puffer fish grabs only a creature that is short of Air
	if (is(f, g, s, e, 2, 20, 13, 9)) {
		replace_passage(t, {47, 0x77fe556adb2563f8ull}, {{0, 15}, {0, 5}, {0, 0, "chem 96 lt 128"}, {14, 33}, {42, 5}});
	}
	// C2-FIX-251: a nest makes a wasp only while there are fewer than ten
	if (is(f, g, s, e, 2, 16, 3, 256)) {
		replace_passage(t, {29, 0x7473c63fcedf2591ull}, {{0, 15}, {0, 5}, {0, 0, "totl 2 17 7 lt 10"}, {14, 15}, {24, 5}});
	}
	return t;
}

std::string patch_install(const std::string& original) {
	std::string t = original;
	// C2-FIX-247, 251: each puffer fish its own helper, and none made if there are fish already
	if (t.find("new: simp pfsh") != std::string::npos && t.find("new: simp blnk") != std::string::npos && t.find("doif totl 2 20 13 eq 0") == std::string::npos) {
		const auto at = find_passage(t, {77, 0x96e057997a174312ull}); // the helper's making
		if (at != std::string::npos && t.compare(0, 5, "inst,") == 0) {
			const std::string helper = t.substr(at, 77);
			t.erase(at, helper.size());
			replace_all(t, "reps 2,", "reps 2," + helper);
			t = "inst,doif totl 2 20 13 eq 0," + t.substr(5) + ",endi";
		}
	}
	// C2-FIX-251: one scorpion, one set of decoy flowers
	if (t.find("setv cls2 2 19 10") != std::string::npos && t.compare(0, 5, "inst,") == 0 && t.find("doif totl 2 19 10") == std::string::npos) {
		t = "inst,doif totl 2 19 10 eq 0," + t.substr(5) + ",endi";
	}
	if (t.compare(0, 13, "reps 30,inst,") == 0 && t.find("setv cls2 2 4 10") != std::string::npos && t.find("doif totl 2 4 10") == std::string::npos) {
		const auto end = t.find(",repe,");
		if (end != std::string::npos) {
			t = "doif totl 2 4 10 eq 0," + t.substr(0, end + 6) + "endi," + t.substr(end + 6);
		}
	}
	// C2-FIX-280: a toy injected into a world with none makes one, at the hand
	for (const int species : {6, 7}) {
		// the toy's start: its enumeration, then keeping the old toy's place and removing it
		const std::string enumeration = "inst,enum 2 13 " + std::to_string(species);
		const size_t head = enumeration.size() + 41;
		if (t.compare(0, enumeration.size(), enumeration) == 0 && find_passage(t, {41, 0x21fa2a3dbc010bfdull}, enumeration.size()) == enumeration.size() && t.size() >= head + 5 && t.compare(t.size() - 5, 5, ",next") == 0 && t.find("doif totl 2 13") == std::string::npos) {
			const std::string keep_place = t.substr(enumeration.size() + 1, 30);
			const std::string create = t.substr(head, t.size() - head - 5);
			t = "inst,doif totl 2 13 " + std::to_string(species) + " eq 0,targ pntr," + keep_place + create + ",else," + t.substr(5) + ",endi";
		}
	}
	return t;
}

void apply_world() {
	if (!C2World::loaded()) {
		return;
	}
	C2Scripts::patch_all(patch);
	for (auto* o : *g_engine_context.objects) {
		// C2-FIX-245: a bee whose timer is stopped never acts again; restart it
		if (o->family == 2 && o->genus == 17 && o->species == 2 && o->timer_countdown == 0 && o->tick_value == 0) {
			o->tick_value = 10;
			o->timer_countdown = 10;
		}
		// C2-FIX-113: a mushroom of the old plant class becomes the fruit class, when the world
		// holds the scripts of the new one
		if (C2Fixes::on(C2Fixes::FUNGI_UPDATE) && o->family == 2 && o->genus == 4 && o->species == 3 && C2Scripts::has_script(2, 25, 16, 9)) {
			o->genus = 25;
			o->species = 16;
			auto& rc = C2World::record(*o);
			rc.genus = 25;
			rc.species = 16;
		}
	}
}

} // namespace C2ScriptFixes

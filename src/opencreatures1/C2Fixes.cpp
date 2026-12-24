#include "C2Fixes.h"

#include "C2Brain.h"
#include "C2Chemistry.h"
#include "C2ScriptFixes.h"
#include "PersistentFile.h"
#include "WorldSystems.h"

#include <array>
#include <cstdlib>
#include <fmt/core.h>
#include <fstream>
#include <imgui.h>

namespace fs = std::filesystem;

namespace C2Fixes {

namespace {

struct Info {
	const char* name;
	const char* description;
	bool improved; // in the Improved profile
};

// Repaired has every always-on and data correction and no play-changing option (C2-FIX-105);
// none of these switches is in it
constexpr std::array<Info, FIX_COUNT> INFO = {{
	{"Distances the short way", "Creatures measure across the world's middle the short way round (C2-FIX-222).", true},
	{"Two-cell instincts", "Instincts that name two cells, such as eating when hungry, are wired in (C2-FIX-226).", true},
	{"First dream for every hatchling", "A Norn hatched in the incubator gets its first instincts at once (C2-FIX-240).", true},
	{"Females' kisses can conceive", "A mating kiss started by a female can make a child (C2-FIX-216).", true},
	{"Attention from the greatest need", "The nudge towards what helps uses the largest need (C2-FIX-278).", true},
	{"Food draws hungry newborns", "A hungry creature looks at food before it has learnt that food helps (C2-FIX-009).", false},
	{"Per-action forgetting", "Each action forgets by its own count. Off by default: fewer cared-for Norns reached old age with it in our tests (C2-IMP-014).", false},
	{"A hatchling's reserve", "A new creature starts with twice the fat, about twice as long before it must eat (C2-FIX-254).", true},
	{"Cheese by the incubator", "The cheese machine keeps a piece of cheese near the incubator (C2-FIX-252).", true},
	{"Warn when a Norn falls in water", "A message the moment a Norn goes into the sea, while there's still time to lift it out (C2-FIX-255).", true},
	{"Lock holds against private messages", "An object that has locked its script ignores private messages and the hand's actions as well, as the guide says (C2-FIX-163). Off by default.", false},
	{"Reaction products stop at 255", "A chemical reaction's product stops at 255 instead of wrapping round to a small number, as with Oxygen from Air (C2-FIX-183, 185).", true},
	{"Dead Uterus frees the female", "When a Uterus or Gonad is dead, its pregnancy, ready and conception bytes are cleared after a while instead of staying stuck (C2-FIX-241).", true},
	{"Heart works without ATP", "A creature whose ATP has run out can still recover because its Heart works unpaid (C2-FIX-188).", false},
	{"Yes and no teach", "Typing or saying yes rewards and no punishes, as a pat and a slap do; no shipped genome has this (C2-FIX-212).", false},
	{"Edges from the floors", "A Norn senses any drop within 300 pixels, not only the 18 marked ones (C2-FIX-219).", false},
	{"Docked boats don't hide edges", "A boat or platform at an edge no longer switches the edge warning off (C2-FIX-256).", true},
	{"Rest while looking at something", "A tired Norn can choose to rest even while it is attending to an object (C2-FIX-220).", true},
	{"Walls end the walk", "A Norn that bumps a wall stops walking into it and turns away (C2-FIX-221).", true},
	{"Self-caused stimuli are its own", "A bump or a fall no longer counts as another Norn being near (C2-FIX-225).", true},
	{"Falls hurt", "Retired: the original already passes a landing's real speed and raises Impact (C2-IMP-041, C2-TERR-017), so it always does.", false},
	{"The ice bridge holds", "The ice bridge doesn't dissolve under a creature standing on it (C2-FIX-258).", true},
	{"A limit on living Norns", "Eggs, the incubator, the Hatchery, imports and kisses all stop at 16 living Norns, and the dead don't count (C2-FIX-237, 242). Off in every profile: the player chose no limit.", false},
	{"Every drink quenches thirst", "Berries and tomatoes that hold water, and the spring, lower Thirst as a drink does (C2-FIX-112). Applies to the world's scripts when turned on.", true},
	{"Express need ends sooner", "A creature that has voiced a need stands up after 10 ticks, not 50 (C2-FIX-117, 150). Applies to the world's script when turned on.", true},
	{"Corrected sleep script", "Replaces the development version of the sleep script with one that has no debug leftovers and no tired-but-not-sleepy rest. Off by default: the community found the Update Pack's version worsens sleep (C2-FIX-290).", false},
	{"Plain retreat can run", "A creature told to go away that is neither frightened nor hurt walks away (C2-FIX-269). Applies to the world's script when turned on.", true},
	{"Slinky's right-hand frames", "The Slinky shows its own frames when walking right (C2-FIX-270).", true},
	{"Cheese machine feeds", "The cheese machine's push gives a Hunger Decrease, as the food balance assumes. Off until tested (C2-FIX-271).", false},
	{"Old mushrooms become fruit", "Mushrooms of the old plant class become fruit again, as the Fungi Update did (C2-FIX-113).", true},
	{"Ettin and Grendel deaths recorded", "Their deaths are counted in the history as a Norn's are (C2-FIX-266).", true},
	{"Nutrients stop at zero", "Snails, deadly caps and puffball spores no longer take organic nutrients from a room that has none (C2-FIX-246, 261).", true},
	{"Pears live on", "A pear plant grown from a seed makes one or two seed batches, not one (C2-FIX-259).", true},
	{"Warn of a dying creature", "A message and a sound when a creature's life force or energy (ATP) is critically low (C2-FIX-139).", true},
	{"No learning while unconscious", "A fainted or drowning creature's brain keeps running but learns and forgets nothing until it comes round (C2-FIX-196). Off by default.", false},
	{"Death always plays out", "A creature that dies in the middle of a locked script (a fall's landing) still runs its death script, so its body doesn't stay for ever (C2-IMP-032).", true},
	{"Norns explore", "A Norn walking east or west that meets a wall turns round and keeps walking instead of standing there, so Norns travel out of the starting rooms and into the rest of the world. Not in the original, where Norns mostly stay near the incubator.", true},
	{"The hand opens power pods", "Clicking a power pod opens it, as a later update allowed; in the original only a creature could, which made the kits and infinite scroll hard to unlock.", true},
}};

std::array<bool, FIX_COUNT> s_on{};
Profile s_profile = ORIGINAL;
std::string s_notice;

void apply() {
	// testing: OPENC2_FIX_FORGETTING=1 and OPENC2_FIX_ATTENTION=1 turn those on whatever the world says
	if (std::getenv("OPENC2_FIX_FORGETTING")) {
		s_on[PER_NEURON_FORGETTING] = true;
	}
	if (std::getenv("OPENC2_FIX_ATTENTION")) {
		s_on[NEED_ATTENTION] = s_on[LARGEST_NEED] = true;
	}
	C2Brain::per_neuron_forgetting = s_on[PER_NEURON_FORGETTING];
	C2Brain::two_cell_instincts = s_on[TWO_CELL_INSTINCTS];
	C2Brain::freeze_learning_unconscious = s_on[FREEZE_UNCONSCIOUS];
	C2Chemistry::cap_products = s_on[PRODUCT_CAP];
	C2Chemistry::clear_dead_reproduction = s_on[DEAD_UTERUS];
	C2Chemistry::heart_works_unpaid = s_on[HEART_UNPAID];
	C2ScriptFixes::apply_world(); // C2-FIX-112 and the other script corrections
}

fs::path file() {
	return current_world_folder() / "c2-rules.txt";
}

} // namespace

bool on(Fix f) {
	return s_on[f];
}

void set(Fix f, bool value) {
	s_on[f] = value;
	s_profile = CUSTOM;
	apply();
}

Profile profile() {
	return s_profile;
}

void choose(Profile p) {
	for (size_t i = 0; i < FIX_COUNT; ++i) {
		s_on[i] = p == IMPROVED && INFO[i].improved;
	}
	s_profile = p;
	apply();
}

const char* name(Fix f) {
	return INFO[f].name;
}

const char* description(Fix f) {
	return INFO[f].description;
}

void load_for_world(bool started_from_shipped_world) {
	s_notice.clear();
	// testing: OPENC2_RULES=original|repaired|improved
	if (const char* rules = std::getenv("OPENC2_RULES")) {
		const std::string r = rules;
		choose(r == "improved" ? IMPROVED : r == "repaired" ? REPAIRED : ORIGINAL);
		return;
	}
	std::ifstream in(file());
	if (!in) {
		choose(started_from_shipped_world ? IMPROVED : ORIGINAL);
		// C2-FIX-150: a world from elsewhere keeps its own scripts; say once that the
		// corrections are there to be had
		if (!started_from_shipped_world) {
			s_notice = "This world plays by the original rules, development scripts and all. World > Creatures 2 Rules can repair or improve it.";
		}
		return;
	}
	std::string key;
	int value = 0;
	choose(ORIGINAL);
	Profile saved = ORIGINAL;
	while (in >> key >> value) {
		if (key == "profile") {
			saved = static_cast<Profile>(value);
		}
		for (size_t i = 0; i < FIX_COUNT; ++i) {
			if (key == fmt::format("fix{}", i)) {
				s_on[i] = value != 0;
			}
		}
	}
	s_profile = saved;
	apply();
}

std::string take_notice() {
	std::string n;
	n.swap(s_notice);
	return n;
}

void save_for_world() {
	save_to(current_world_folder());
}

void save_to(const fs::path& world_folder) {
	std::string text = fmt::format("profile {}\n", static_cast<int>(s_profile));
	for (size_t i = 0; i < FIX_COUNT; ++i) {
		text += fmt::format("fix{} {}\n", i, s_on[i] ? 1 : 0);
	}
	std::error_code ignored;
	fs::create_directories(world_folder, ignored);
	write_persistent_file(world_folder / "c2-rules.txt", text);
}

void draw_window(bool* open) {
	if (!*open) {
		return;
	}
	ImGui::SetNextWindowSize(ImVec2(460, 0), ImGuiCond_FirstUseEver);
	if (ImGui::Begin("Creatures 2 Rules", open)) {
		ImGui::TextWrapped("How this world plays: as the original, or with the corrections. Changes take effect at once and are saved with the world.");
		int p = static_cast<int>(s_profile);
		ImGui::RadioButton("Original", &p, ORIGINAL);
		ImGui::SameLine();
		ImGui::RadioButton("Repaired", &p, REPAIRED);
		ImGui::SameLine();
		ImGui::RadioButton("Improved", &p, IMPROVED);
		if (s_profile == CUSTOM) {
			ImGui::SameLine();
			ImGui::TextDisabled("(custom)");
		}
		if (p != static_cast<int>(s_profile) && p != CUSTOM) {
			choose(static_cast<Profile>(p));
			save_for_world();
		}
		ImGui::Separator();
		for (size_t i = 0; i < FIX_COUNT; ++i) {
			if (i == REAL_FALLS) {
				continue; // retired: no longer a correction
			}
			bool value = s_on[i];
			if (ImGui::Checkbox(INFO[i].name, &value)) {
				set(static_cast<Fix>(i), value);
				save_for_world();
			}
			ImGui::Indent();
			ImGui::TextDisabled("%s", INFO[i].description);
			ImGui::Unindent();
		}
	}
	ImGui::End();
}

} // namespace C2Fixes

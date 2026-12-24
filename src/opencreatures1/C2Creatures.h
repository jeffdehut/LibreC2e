#pragma once

#include "C2Chemistry.h"
#include "C2History.h"
#include "C2Language.h"
#include "objects/ObjectHandle.h"

#include <array>
#include <set>
#include <stdint.h>
#include <string>
#include <vector>

class Object;
struct Creature;
namespace C2Export {
struct Image;
}

// Creatures 2 creatures (Clean Specs/Creatures 2/, chapters 07 to 20 and 32): made from their
// genomes on the engine's Creature, whose skeleton and poses work as in Creatures 1.
namespace C2Creatures {

// The colour change a creature's art goes through: the three pigment means and the two bleed
// values (C2-REND-050)
struct Tint {
	std::array<int32_t, 3> pigment{128, 128, 128};
	int32_t rotation = 128, swap = 128;
};
// One 16-bit pixel (5-6-5, or 5-5-5) after the change (C2-REND-051, C2-REND-052)
uint16_t tinted(uint16_t pixel, const Tint&, bool rgb565);

// `new: crea` (C2-EGG-030): sex 1 male, 2 female, 0 balanced by the population (C2-BREED-027).
// Throws if there's no genome.
ObjectHandle make(const std::string& moniker, int32_t sex);

// A creature's part of a tick
void tick(Creature&);

// The body and mind that scripts reach (C2-CMD-056 to 066)
struct Stimulus {
	uint8_t significance = 0, input = 255, intensity = 0, flags = 0;
	std::array<uint8_t, 4> chemicals{}, amounts{};
};
enum StimulusReach { STIM_WRIT, STIM_SHOU, STIM_SIGN, STIM_TACT };
// a custom stimulus, queued for delivery (C2-SENSE-020); `writ_to` for the one creature
void send_stimulus(Object& from, StimulusReach, Creature* writ_to, const Stimulus&);
// a numbered stimulus, from the creature's own genes, at once
void numbered_stimulus(Creature&, int32_t number, Object* cause, int32_t strength = 255);
int32_t chemical(const Creature&, int32_t number);
void add_chemical(Creature&, int32_t number, int32_t amount);
int32_t drive(const Creature&, int32_t number);
int32_t strongest_drive(const Creature&);
bool conscious(const Creature&);
void set_importance(Creature&, int32_t);
void action_done(Creature&);
void set_latency(Creature&, int32_t action, int32_t lo, int32_t hi);
void set_dreaming(Creature&, int32_t count);
void choose_gait(Creature&);
void stop_walking(Creature&);
bool walking(const Creature&);
Object* attended(const Creature&);
// the horizontal distance to the attended object as last seen (`appr`, C2-ACT-022)
float attended_distance(const Creature&);
// For the Teach tray: an object's attention category (C2-LANG-003; its noun is word slot 16 + it),
// and a word slot as the creature knows it now
int32_t category(const Object&);
const C2Language::Word& word(const Creature&, size_t slot);
// The hand lifts a creature only to save it from the sea (C2-TERR-041)
bool can_lift(const Creature&);
// What a click of the Push Hand sends: across the body, 11 at the left, 10 at the right, or -1
// in the middle (C2-UI-052)
inline int32_t push_message(int32_t left, int32_t width, int32_t x) {
	return x < left + 3 * width / 8 ? 11 : x >= left + 5 * width / 8 ? 10 : -1;
}
// Where the creatures' messages to the player go (the interface sets it)
void set_announcer(void (*show)(const std::string&));
// The rooms creatures have been in, for the Ecology Kit's map (C2-KIT-082); kept with the world
const std::set<uint32_t>& visited_rooms();
// For the kits: the creature's body and brain, read only, and the age counter in ticks
const C2Chemistry::Body& body(const Creature&);
bool pregnant(const Creature&);
bool holds_gamete(const Creature&);
// The creature's register (C2-HIST-011), its chemistry now, and its name taught as its own word
C2History::Register& history(Creature&);
std::array<uint8_t, 256> chemicals(const Creature&);
void teach_name(Creature&, const std::string& name);
// Disease and harm (12-HEALTH-AND-DISEASE.md): `snez`, `injr`, and the developer commands
void sneeze(Creature&);
void injure(Creature&, int32_t organ, int32_t amount);
void infect(Creature&);
void force_ageing(Creature&);
void euthanase(Creature&);
// `trig`: fires a brain cell (C2-CMD-062)
void fire_neuron(Creature&, int32_t lobe, int32_t cell, int32_t amount);
// C2-FIX-237 and 242: the one limit of living Norns every route reads. Without the switch there
// is none (int32 max); the dead don't count.
int32_t living_norns();
int32_t norn_limit();
bool norn_limit_reached();
// Tells the player something, if the interface has set an announcer
void say_to_player(const std::string&);
// `mate`: the actor kisses the creature it's attending to (C2-REPRO-018)
void mate(Creature&);
// An involuntary action's script is over, by `done` or not (C2-REPRO-037 point 6)
void involuntary_ended(Creature&);
int32_t baby(const Creature&);
void set_baby(Creature&, int32_t moniker);
// Language (C2-LANG): a sentence from the hand or a creature, a lesson for one slot, the need
// said aloud, and the "instantly teach" command
void hear_sentence(Creature&, const std::string& text, Object* speaker);
void lesson(Creature&, size_t slot, const std::string& word, Object* speaker);
void say_need(Creature&);
// `say#`: a word, which those in earshot hear; `say$`: any text, for nobody (C2-LANG-033)
void say_word(Creature&, size_t slot);
void say_text(Creature&, const std::string&);
void teach_everything(Creature&);
bool can_hear(const Creature&, const Object& speaker);
// sight by Creatures 2's rule: the creature's own range, doors, facing (C2-SENSE-005)
bool can_see(const Creature&, const Object&);

// The living creatures in full, as a companion to the world file, which holds none (the world
// format's creature records aren't written). What each attends to and is doing doesn't last:
// it looks around and decides afresh. The dead aren't kept.
std::vector<uint8_t> save_bytes();
void load_bytes(const std::vector<uint8_t>&);
// The older companion, of where each creature was
void load_text(const std::string&);
// Lets go of what's held for creatures that have gone
void forget_gone();
// Forgets every creature and the rooms visited, before another world loads
void world_changed();

// Export and import (19-EGGS-AND-EXPORTS.md): everything a living creature holds, into an Image
// (the parts of her register that the creature has are filled in), and a new creature made from
// one. Her genome files must be in place for `revive`, which throws if it can't.
void snapshot(const Creature&, C2Export::Image&);
Creature* revive(const C2Export::Image&, float x, float y);

} // namespace C2Creatures

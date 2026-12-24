#pragma once

#include "Kits.h"

#include <string>
#include <vector>

struct Creature;

// The Creatures 2 kits' pages (C2Kits.cpp); Kits.cpp opens the windows and calls these in C2
namespace C2Kits {

void draw_owner();
void draw_health();
void draw_breeders();
void draw_science();
void draw_neuroscience();
void draw_observation();
void draw_ecology();
void draw_graveyard();
void draw_chronicles();
void draw_injector();
// The agents of an Applet Data folder (Medicine, Aphrodisiacs) with Add (C2-KIT-030, C2-KIT-050)
void draw_medicine_shelf(const std::string& folder);

// For the modern layout's trays: the agents of a folder of the game as items to give, putting
// one in, and the syringe's mixtures (Applet Data/ChemMixtures) at a dose out of 255
std::vector<Kits::QuickItem> agent_items(const std::string& folder);
bool add_agent(const std::string& key, std::string& why);
const std::vector<std::string>& mixture_names();
void inject_mixture(Creature&, size_t mixture, int dose);

} // namespace C2Kits

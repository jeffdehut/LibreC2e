#include "C2Population.h"

#include "EngineContext.h"
#include "objects/Creature.h"
#include "objects/ObjectManager.h"

namespace C2Population {

const char* const NAMES[CATEGORIES] = {"Norns", "Grendels", "Ettins", "Plants", "Insects", "Animals"};

namespace {
constexpr size_t SAMPLES_KEPT = 7200; // an hour at two a second
std::deque<Sample> s_history;
} // namespace

void sample() {
	Sample counts{};
	for (auto* o : *g_engine_context.objects) {
		if (auto* c = o->as_creature()) {
			if (!c->dead && c->genus >= 1 && c->genus <= 3) {
				counts[static_cast<size_t>(c->genus - 1)]++;
			}
		} else if (o->family == 2) {
			// plants: tomato and nut (4), carrot and potato (11), cacti (15), pear (24); insects (17, 18); animals (19, 20)
			const int g = o->genus;
			if (g == 4 || g == 11 || g == 15 || g == 24) {
				counts[3]++;
			} else if (g == 17 || g == 18) {
				counts[4]++;
			} else if (g == 19 || g == 20) {
				counts[5]++;
			}
		}
	}
	s_history.push_back(counts);
	if (s_history.size() > SAMPLES_KEPT) {
		s_history.pop_front();
	}
}

void clear() {
	s_history.clear();
}

const std::deque<Sample>& history() {
	return s_history;
}

} // namespace C2Population

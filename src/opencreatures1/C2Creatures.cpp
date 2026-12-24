#include "C2Creatures.h"

#include "C2Chemistry.h"
#include "C2Fixes.h"
#include "C2Export.h"
#include "C2Genetics.h"
#include "C2Language.h"
#include "C2Scripts.h"
#include "C1SoundManager.h"
#include "C2World.h"
#include "CreatureGenetics.h"
#include "EngineContext.h"
#include "ImageManager.h"
#include "PathManager.h"
#include "common/Exception.h"
#include "common/NumericCast.h"
#include "common/Random.h"
#include "common/io/FileReader.h"
#include "WorldState.h"
#include "fileformats/attFile.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "objects/Bubble.h"
#include "objects/Creature.h"
#include "objects/Vehicle.h"
#include "objects/ObjectManager.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_map>
#include <utility>
#include <cmath>
#include <cstdlib>
#include <fmt/core.h>
#include <limits>
#include <sstream>
#include <vector>

namespace C2Creatures {

namespace {

using namespace C2Genetics;

// What a creature looks like, from its genome (C2-GEN-030 to 032). Read at every stage.
struct Looks {
	int32_t genus = 0;
	std::array<int32_t, 5> variant{0, 0, 0, 0, 0}, species{-1, -1, -1, -1, -1}; // head, body, legs, arms, tail
	bool tail = false;
	Tint tint;
	std::string mother, father;
};

std::string moniker_text(const uint8_t* bytes) {
	std::string s;
	for (size_t i = 0; i < 4 && bytes[i]; ++i) {
		s += static_cast<char>(bytes[i]);
	}
	return s;
}

Looks read_looks(const Genome& genome, int32_t sex) {
	Looks l;
	std::array<int32_t, 3> sum{}, count{};
	for (const auto& g : genome) {
		if (g[TYPE] != 2 || !expressed(g, sex)) {
			continue;
		}
		const uint8_t* d = g.data() + DATA;
		const size_t size = g.size() - DATA;
		if (g[SUBTYPE] == 1 && size >= 9) {
			l.genus = d[0] % 4;
			l.mother = moniker_text(d + 1);
			l.father = moniker_text(d + 5);
		} else if (g[SUBTYPE] == 2 && size >= 3 && d[0] < 5) {
			l.variant[d[0]] = d[1] % 26;
			l.species[d[0]] = d[2];
			l.tail = l.tail || d[0] == 4;
		} else if (g[SUBTYPE] == 6 && size >= 2 && d[0] < 3) {
			sum[d[0]] += d[1];
			count[d[0]]++;
		} else if (g[SUBTYPE] == 7 && size >= 2) {
			l.tint.rotation = (l.tint.rotation + d[0]) / 2;
			l.tint.swap = (l.tint.swap + d[1]) / 2;
		}
	}
	for (size_t i = 0; i < 3; ++i) {
		l.tint.pigment[i] = count[i] ? sum[i] / count[i] : 128;
	}
	return l;
}

struct Held {
	ObjectHandle object;
	float x = 0, y = 0;
	bool has_position = false, in_sight = false, seen_before = false;
	int32_t pending_input = -1, pending_intensity = 0;
};

struct Instinct {
	std::array<uint8_t, 6> pairs;
	uint8_t action, level;
	bool punishing;
};

// A creature's life: what the engine's Creature doesn't hold for Creatures 2
struct Life {
	C2Chemistry::Body body;
	int32_t last_x = 0, last_y = 0; // testing: OPENC2_TEST_JUMPS, the ground point a tick ago
	uint32_t last_tick = 0;
	std::array<Held, 40> held;
	std::array<std::array<uint8_t, 17>, 40> memory{}; // what each kind has done for each drive
	ObjectHandle attended;
	int32_t attended_kind = -1;
	int32_t action = 0, importance = 0, involuntary = -1, dream = 0;
	std::array<uint8_t, 8> latency{};
	std::deque<Instinct> instincts;
	std::array<Stimulus, 46> stimuli;
	struct Queued {
		Stimulus stimulus;
		ObjectHandle cause;
	};
	std::vector<Queued> queue;
	std::vector<int32_t> gait; // the poses being walked through
	size_t gait_index = 0;
	bool bumped = false, was_conscious = true;
	int32_t fall_speed = 0; // the creature's vely (C2-TERR-019)
	int32_t speed_x = 0;    // and its velx
	int32_t synced_x = 0, synced_y = 0; // the speeds last written to its record, to see a script's
	int32_t ground_ticks = 0;           // ticks a horizontal speed has slid it along a floor
	bool in_water = false, falling = false;
	uint32_t critical_since = 0; // C2-FIX-139: the tick a warning was last given for it (0: none now)
	int32_t baby = 0;
	std::string gamete;
	uint8_t peak_sex_drive = 0; // since the last report
	bool visit_parity = false;
	std::array<C2Language::Word, C2Language::SLOTS> words;
	// a heard verb waiting for attention to reach its noun (C2-SENSE-032)
	int32_t waiting_verb = -1, waiting_power = 0, waiting_kind = -1, waiting_passes = 0;
	std::array<int32_t, 2> edge_distance{-1, -1}; // left and right, -1 for none seen last pass
	ObjectHandle self;
	std::string moniker;
	C2History::Register history;
};

// a creature's physics (C2-TERR-010): gravity 15, air resistance 10
constexpr int32_t CREATURE_GRAVITY = 15, CREATURE_AERO = 10, CREATURE_REST = 70;
// the threshold of doors and floors for a creature (C2-ACT-026), and how far below a walking
// foot a floor still holds it
constexpr int32_t DOOR_THRESHOLD = 127, STEP_DOWN = 12;

void (*s_announce)(const std::string&) = nullptr;

void announce(const std::string& text) {
	if (s_announce) {
		s_announce(text);
	}
}

std::unordered_map<uint64_t, std::unique_ptr<Life>> s_lives;
std::set<uint32_t> s_visited;

Life& life_of(const Creature& c) {
	auto& l = s_lives[c.uid.to_integral()];
	if (!l) {
		l = std::make_unique<Life>();
		l->self = c.uid;
		l->moniker = c.moniker;
	}
	return *l;
}

// Poses and gaits, at the stage they switch on (C2-GEN-033, C2-GEN-034)
void read_motion(Creature& c, const Genome& genome) {
	for (const auto& g : genome) {
		if (g[TYPE] != 2 || g[SWITCH_ON] != c.age || !expressed(g, c.sex)) {
			continue;
		}
		const uint8_t* d = g.data() + DATA;
		const size_t size = g.size() - DATA;
		if (g[SUBTYPE] == 3 && size >= 16) {
			std::string pose;
			for (size_t i = 1; i < 16; ++i) {
				const char ch = static_cast<char>(d[i]);
				pose += (ch >= '0' && ch <= '9') || ch == '?' || ch == '!' ? ch : 'X';
			}
			c.poses[d[0]] = pose;
		} else if (g[SUBTYPE] == 4 && size >= 9 && d[0] < c.gait_animations.size()) {
			std::string gait;
			for (size_t i = 1; i < 9 && d[i]; ++i) {
				gait += fmt::format("{:03}", d[i]);
			}
			c.gait_animations[d[0]] = gait;
		} else if (g[SUBTYPE] == 0 && size >= 13 && d[0] < 46) {
			auto& stimulus = life_of(c).stimuli[d[0]];
			stimulus.significance = d[1];
			stimulus.input = d[2];
			stimulus.intensity = d[3];
			stimulus.flags = d[4];
			for (size_t i = 0; i < 4; ++i) {
				stimulus.chemicals[i] = d[5 + i * 2];
				stimulus.amounts[i] = d[6 + i * 2];
			}
		} else if (g[SUBTYPE] == 5 && size >= 9) {
			auto& queue = life_of(c).instincts;
			if (queue.size() < 20) { // C2-LEARN-015
				queue.push_back({{d[0], d[1], d[2], d[3], d[4], d[5]}, d[6], d[8], d[7] == 53});
			}
		}
	}
}

bool has_picture(const std::string& name) {
	return !g_engine_context.paths->find_path(PATH_TYPE_IMAGE, name + ".s16").empty();
}

// The picture for a body part, then the other sex (C2-REND-031). C2-FIX-305: stage before variant, so
// an adult with a mutated variant that has only baby art is drawn with an adult picture of a lower variant
std::string part_file(char letter, int32_t species, int32_t sex, int32_t stage, int32_t variant) {
	variant = std::clamp(variant, 0, 25);
	for (int32_t female : {sex == 2 ? 1 : 0, sex == 2 ? 0 : 1}) {
		for (int32_t s = stage; s >= 0; --s) {
			for (int32_t v = variant; v >= 0; --v) {
				auto name = fmt::format("{}{}{}{}", letter, species + 4 * female, s, static_cast<char>('a' + v));
				if (has_picture(name)) {
					return name;
				}
			}
		}
	}
	return {};
}

attFile read_att(const std::string& name) {
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_BODY_DATA, name + ".att");
	if (path.empty()) {
		return {}; // two shipped files have none (C2-BUG-203)
	}
	FileReader in(path);
	return ReadAttFile(in);
}

void build_body(Creature& c, const Looks& l) {
	static const char LETTERS[14] = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N'};
	static const size_t REGION[14] = {0, 1, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4};
	const size_t count = l.tail ? 14 : 12;
	std::vector<std::string> names;
	for (size_t i = 0; i < count; ++i) {
		const int32_t species = l.species[REGION[i]] >= 0 ? l.species[REGION[i]] : l.genus;
		auto name = part_file(LETTERS[i], species, c.sex, c.age, l.variant[REGION[i]]);
		if (name.empty() && species != 0) {
			// C2-FIX-304: no art for this part (a mutated species): fall back to the Norn art of its sex
			fmt::print("WARNING [C2Creature] no picture for {} part {} (species {}); using a Norn's\n", c.moniker, LETTERS[i], species);
			name = part_file(LETTERS[i], 0, c.sex, c.age, l.variant[REGION[i]]);
		}
		if (name.empty()) {
			throw Exception(fmt::format("No picture for creature {} part {}", c.moniker, LETTERS[i]));
		}
		names.push_back(std::move(name));
	}
	const Tint tint = l.tint;
	g_engine_context.images->forget(c.moniker); // the last stage's, if any
	const auto bases = g_engine_context.images->add_joined_s16(c.moniker, names, [tint](uint16_t pixel, bool rgb565) { return tinted(pixel, tint, rgb565); });
	const auto& gallery = g_engine_context.images->get_image(c.moniker, 0, bases.back(), ImageManager::IMAGE_SPR);
	c.sprite_parts = names;

	if (!c.body) {
		c.body = std::make_unique<Body>();
	}
	static_cast<DullPart&>(*c.body) = DullPart(gallery, bases[1], 0, 0, numeric_cast<int32_t>(c.z_order));
	const auto body_att = read_att(names[1]);
	for (size_t frame = 0; frame < 10; ++frame) {
		for (size_t p = 0; p < 6; ++p) {
			c.body->body_data[p][frame] = {static_cast<int8_t>(body_att.attachments[frame][p * 2]), static_cast<int8_t>(body_att.attachments[frame][p * 2 + 1])};
		}
	}
	const auto chain = [&](std::unique_ptr<Limb>& root, std::initializer_list<size_t> parts) {
		std::unique_ptr<Limb>* slot = &root;
		for (size_t i : parts) {
			if (!*slot) {
				*slot = std::make_unique<Limb>();
			}
			auto next = std::move((*slot)->next_limb);
			static_cast<DullPart&>(**slot) = DullPart(gallery, bases[i], 0, 0, numeric_cast<int32_t>(c.z_order));
			(*slot)->next_limb = std::move(next);
			const auto a = read_att(names[i]);
			for (size_t frame = 0; frame < 10; ++frame) {
				(*slot)->limb_data[frame] = {static_cast<uint8_t>(a.attachments[frame][0]), static_cast<uint8_t>(a.attachments[frame][1]), static_cast<uint8_t>(a.attachments[frame][2]), static_cast<uint8_t>(a.attachments[frame][3])};
			}
			slot = &(*slot)->next_limb;
		}
	};
	chain(c.head, {0});
	chain(c.left_thigh, {2, 3, 4});
	chain(c.right_thigh, {5, 6, 7});
	chain(c.left_arm, {8, 9});
	chain(c.right_arm, {10, 11});
	if (l.tail) {
		chain(c.tail, {12, 13});
	}
	c.update_frames();
	c.reposition();
}

int32_t balanced_sex() {
	int32_t males = 0, females = 0;
	for (auto* obj : *g_engine_context.objects) {
		if (auto* other = obj->as_creature(); other && !other->dead && other->genus == 1) {
			(other->sex == 1 ? males : females)++;
		}
	}
	const int32_t total = males + females;
	if (total == 0) {
		return rand_int32(1, 2);
	}
	return rand_int32(0, total - 1) < males ? 2 : 1;
}

// a piecewise curve through the four points the channel's mean gives (C2-REND-051)
int32_t curve(int32_t intensity, int32_t mean) {
	const auto floor_div = [](int32_t a, int32_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
	const int32_t a = floor_div((mean - 128) * 20, 128);
	const std::array<int32_t, 5> at{0, 64 + a, 128 + floor_div((mean - 128) * 32, 128), 192 + a, 255};
	const int32_t piece = std::min(intensity / 64, 3);
	return at[static_cast<size_t>(piece)] + (intensity - piece * 64) * (at[static_cast<size_t>(piece) + 1] - at[static_cast<size_t>(piece)]) / 64;
}

} // namespace

uint16_t tinted(uint16_t pixel, const Tint& tint, bool rgb565) {
	if (pixel == 0) {
		return 0;
	}
	const int32_t red = rgb565 ? (pixel >> 11) * 8 : (pixel >> 10 & 31) * 8;
	const int32_t green = rgb565 ? (pixel >> 5 & 63) * 4 : (pixel >> 5 & 31) * 8;
	const int32_t blue = (pixel & 31) * 8;
	const int32_t r = curve(red, tint.pigment[0]), g = curve(green, tint.pigment[1]), b = curve(blue, tint.pigment[2]);
	// the rotation turns the channels round each other; the weights add to 127, not 128
	// C2-FIX-302: a bleed of 0 gives the weight 127 like the other extreme, never a negative one
	const int32_t w = std::min(127, std::abs(tint.rotation - 128)), k = 127 - w;
	int32_t r1, g1, b1;
	if (tint.rotation >= 128) {
		r1 = (r * k + g * w) / 128;
		g1 = (g * k + b * w) / 128;
		b1 = (b * k + r * w) / 128;
	} else {
		r1 = (r * k + b * w) / 128;
		g1 = (g * k + r * w) / 128;
		b1 = (b * k + g * w) / 128;
	}
	// the swap exchanges red and blue
	const int32_t s = std::min(127, std::abs(tint.swap - 128)), t = 127 - s;
	const int32_t r2 = (r1 * t + b1 * s) / 128, b2 = (b1 * t + r1 * s) / 128;
	const auto top = [](int32_t v, int bits) { return static_cast<uint32_t>(std::clamp(v, 0, 255)) >> (8 - bits); };
	const uint32_t packed = rgb565 ? top(r2, 5) << 11 | top(g1, 6) << 5 | top(b2, 5) : top(r2, 5) << 10 | top(g1, 5) << 5 | top(b2, 5);
	return static_cast<uint16_t>(packed ? packed : 1); // never see-through
}

ObjectHandle make(const std::string& moniker, int32_t sex) {
	const auto genome = load(moniker);
	if (genome.empty()) {
		// C2-FIX-286: a clear message, not a crash; the egg or hatch is left as it was
		const auto message = fmt::format("The genome file {}.gen is missing from the Genetics folder, so this creature can't be born. Copy a genome file to that name to let it hatch.", moniker);
		announce(message);
		throw Exception(fmt::format("new: crea has no genome {:?}. {}", moniker, message));
	}
	if (sex != 1 && sex != 2) {
		sex = balanced_sex();
	}
	const Looks looks = read_looks(genome, sex);
	auto handle = g_engine_context.objects->add<Creature>();
	auto& c = *g_engine_context.objects->try_get(handle)->as_creature();
	c.moniker = moniker;
	c.family = 4;
	c.genus = static_cast<uint8_t>(looks.genus + 1);
	c.sex = static_cast<uint8_t>(sex);
	c.species = c.sex;
	c.mother = looks.mother;
	c.father = looks.father;
	c.attr = 70;
	c.movement_status = MOVEMENT_AUTONOMOUS;
	c.actv = ACTV_INACTIVE;
	c.limit = Rect2i{-100000, -100000, 200000, 200000};
	c.tick_value = c.timer_countdown = 0;
	c.obv0 = c.obv1 = c.obv2 = 0;
	c.direction = 2;
	c.downfoot_right = true; // a new creature starts on its second leg (C2-REND-033)
	c.footx = c.footy = 0;
	c.choose_plane();
	c.expression = 0;
	c.eyes_open = 1;
	c.asleep = 0;
	c.age = 0;
	c.dead = 0;
	c.history_moniker = moniker;
	c.history_name = "<UnNamed>";
	auto& life = life_of(c);
	life.body.express(genome, sex, 0);
	life.body.senses[0] = 255;
	C2Language::seed(life.words, c.genus);
	c.load_voice();
	read_motion(c, genome);
	build_body(c, looks);
	c.set_pose_number(0);
	fmt::print("INFO [C2Creature] {} made: genus {} sex {}, parents {:?} {:?}, parts {}\n", moniker, c.genus, c.sex, c.mother, c.father, c.sprite_parts.size());
	return handle;
}

namespace {

// The kind of an object: family and genus only (C2-SENSE-003)
int32_t kind_of(const Object& o) {
	if (o.family == 2 && o.genus <= 25) {
		return o.genus;
	}
	if (o.family == 3 && 25 + o.genus <= 39) {
		return 25 + o.genus;
	}
	if (o.family == 4 && 35 + o.genus <= 39) {
		return 35 + o.genus;
	}
	return 0;
}

float point_x(const Object& o) {
	if (auto* c = const_cast<Object&>(o).as_creature()) {
		return static_cast<float>(c->footx);
	}
	const auto box = o.get_bbox();
	return box.x + box.width / 2;
}

float point_y(const Object& o) {
	const auto box = o.get_bbox();
	return box.y + box.height / 2;
}

// the nearer way round the world
float offset_x(float from, float to) {
	constexpr float WIDTH = 8352;
	if (!C2Fixes::on(C2Fixes::DISTANCE)) {
		// the original's rule: each moved by half the world, then subtracted, which goes the
		// long way across the middle (C2-SENSE-040)
		const auto moved = [](float x) { return x < WIDTH / 2 ? x + WIDTH / 2 : x - WIDTH / 2; };
		return moved(to) - moved(from);
	}
	float d = std::fmod(to - from, WIDTH);
	if (d > WIDTH / 2) {
		d -= WIDTH;
	} else if (d < -WIDTH / 2) {
		d += WIDTH;
	}
	return d;
}

// Doors along the line between two points, each open to the creature's threshold (C2-SENSE-005)
bool clear_line(float x0, float y0, float x1, float y1) {
	const float dx = offset_x(x0, x1), dy = y1 - y0;
	const int32_t steps = std::max(1, static_cast<int32_t>(std::max(std::abs(dx), std::abs(dy)) / 24));
	const sfc::CRoomV2* room = C2World::room_at(x0, y0);
	for (int32_t i = 1; i <= steps && room; ++i) {
		const float t = static_cast<float>(i) / static_cast<float>(steps);
		const auto* next = C2World::room_at(x0 + dx * t, y0 + dy * t);
		if (!next) {
			return true; // in no room: visible
		}
		if (next == room) {
			continue;
		}
		bool open = false;
		for (const auto& list : room->doors) {
			for (const auto& door : list) {
				open = open || (door->neighbour == next->id && door->openness >= 127);
			}
		}
		if (!open) {
			return false;
		}
		room = next;
	}
	return true;
}

bool in_reach(const Creature& c, const Object& o, float range) {
	const float x = point_x(c), y = point_y(c), ox = point_x(o), oy = point_y(o);
	return !(o.attr & 16) && std::abs(offset_x(x, ox)) <= range && std::abs(oy - y) <= range && clear_line(x, y, ox, oy);
}

bool sees(const Creature& c, const Object& o, bool facing = true) {
	if (&o == &c || !in_reach(c, o, static_cast<float>(C2World::record(c).range))) {
		return false;
	}
	if (auto* carrier = g_engine_context.objects->try_get(c.carrier); carrier && carrier->as_lift()) {
		return false;
	}
	const float d = offset_x(point_x(c), point_x(o));
	return !facing || !((c.pose_values[0] == 2 && d < 0) || (c.pose_values[0] == 3 && d > 0));
}

C2Brain::Neuron* cell(Life& l, size_t lobe, size_t index) {
	auto& lobes = l.body.mind.lobes;
	return lobe < lobes.size() && index < lobes[lobe].neurons.size() ? &lobes[lobe].neurons[index] : nullptr;
}

void excite(Life& l, size_t lobe, size_t index, int32_t amount) {
	if (auto* n = cell(l, lobe, index)) {
		n->output = static_cast<uint8_t>(std::min(255, n->output + amount));
	}
}

void set_output(Life& l, size_t lobe, size_t index, int32_t value) {
	if (auto* n = cell(l, lobe, index)) {
		n->output = static_cast<uint8_t>(std::clamp(value, 0, 255));
	}
}

// What a stimulus does (C2-GEN-036, C2-SENSE-010)
void apply(Creature& c, Life& l, Stimulus s, Object* cause, int32_t strength = 255) {
	if (c.asleep) {
		if (!(s.flags & 4)) {
			return;
		}
		s.significance /= 2;
		s.intensity /= 2;
	}
	if (s.flags & 1) {
		const int32_t k = std::clamp(strength, 0, 255);
		s.significance = static_cast<uint8_t>(s.significance * k / 256);
		s.intensity = static_cast<uint8_t>(s.intensity * k / 256);
		for (auto& a : s.amounts) {
			a = static_cast<uint8_t>(a * k / 256);
		}
	}
	// C2-FIX-225: what it does itself is filed under kind 0, "me", not under its own kind
	const int32_t kind = cause && !(cause == &c && C2Fixes::on(C2Fixes::SELF_STIMULI_KIND_0)) ? kind_of(*cause) : 0;
	excite(l, C2Brain::SOURCE, static_cast<size_t>(kind), s.significance);
	auto& held = l.held[static_cast<size_t>(kind)];
	if (cause == &c) {
		held = Held{.seen_before = held.seen_before}; // "seen before" lasts the creature's life (C2-SENSE-004)
	} else if (cause) {
		held.object = cause->uid;
		held.x = point_x(*cause);
		held.y = point_y(*cause);
		held.has_position = true;
	}
	if (s.input <= 32) {
		held.pending_input = s.input;
		held.pending_intensity = s.intensity;
		if (!cause || cause == &c || cause->uid == l.attended) {
			excite(l, C2Brain::GENERAL_SENSE, s.input, s.intensity);
		}
	}
	for (size_t i = 0; i < 4; ++i) {
		const uint8_t chemical = s.chemicals[i];
		if (chemical == 0) {
			continue;
		}
		l.body.add_chemical(chemical, s.amounts[i]);
		if (chemical >= 35 && chemical <= 51 && cause && cause != &c) {
			auto& m = l.memory[static_cast<size_t>(kind)][static_cast<size_t>(chemical - 35)];
			m = static_cast<uint8_t>((s.amounts[i] + 4 * m) / 5);
		}
	}
}

bool can_speak(const Creature& c, const Life& l) {
	return !c.asleep && !c.dead && l.body.conscious;
}

// Those in earshot get a lesson for a word it says (C2-LANG-050)
void teach_listeners(Creature& c, Life& l, size_t slot) {
	for (auto* o : *g_engine_context.objects) {
		if (auto* other = o->as_creature(); other && other != &c && !other->dead && can_hear(*other, c)) {
			lesson(*other, slot, l.words[slot].candidate, &c);
		}
	}
}

// C2-LANG-032: asking to be taught, and thinking of the thing
void ask_what(Creature& c, Life& l, int32_t kind) {
	const auto& what = l.words[C2Language::SLOT_WHAT].spoken;
	if (can_speak(c, l) && !what.empty()) {
		c.say(what + (rand_int32(0, 1) ? " dat?" : " dis?"), 20);
		excite(l, C2Brain::SOURCE, static_cast<size_t>(kind), 30);
	}
}

// C2-LANG-031: what it's doing, in its own words
void describe_action(Creature& c, Life& l) {
	if (!can_speak(c, l)) {
		return;
	}
	std::string text;
	const bool named = rand_int32(0, 2) == 0;
	if (named) {
		text = l.words[C2Language::SLOT_ME].spoken + " ";
	}
	const int32_t action = l.action;
	const int32_t verb = action == 0 ? static_cast<int32_t>(C2Language::SLOT_LOOK) : action <= 13 ? action : -1;
	if (verb >= 0) {
		text += l.words[static_cast<size_t>(verb)].spoken;
	}
	const bool nameable = action != 8 && action != 10 && action != 11 && action <= 13;
	int32_t noun = -1;
	if (auto* it = g_engine_context.objects->try_get(l.attended); it && nameable && rand_int32(0, 1) == 0) {
		noun = 16 + kind_of(*it);
		text += " " + l.words[static_cast<size_t>(noun)].spoken;
	}
	if (text.find_first_not_of(' ') != std::string::npos) {
		c.say(text, 20);
	}
	if (named) {
		teach_listeners(c, l, 16 + static_cast<size_t>(kind_of(c)));
	}
	if (verb >= 0) {
		teach_listeners(c, l, static_cast<size_t>(verb));
	}
	if (noun >= 0) {
		teach_listeners(c, l, static_cast<size_t>(noun));
	}
}

// C2-LANG-016: the thing nearest the hand, on the hand's side of the creature
Object* look_where_pointed(Creature& c, const Object& hand) {
	const float side = offset_x(point_x(c), point_x(hand));
	Object* best = nullptr;
	float nearest = 150;
	for (auto* o : *g_engine_context.objects) {
		if (o == &c || o == &hand || o->as_bubble() || kind_of(*o) == 0 || !sees(c, *o, false)) {
			continue;
		}
		const float from_creature = offset_x(point_x(c), point_x(*o));
		const float d = std::hypot(offset_x(point_x(hand), point_x(*o)), point_y(hand) - point_y(*o));
		if ((from_creature < 0) == (side < 0) && d < nearest) {
			nearest = d;
			best = o;
		}
	}
	return best;
}

void attend(Creature& c, Life& l, int32_t kind) {
	Object* chosen = kind > 0 ? g_engine_context.objects->try_get(l.held[static_cast<size_t>(kind)].object) : nullptr; // C2-FIX-107: never a kind-0 object
	const ObjectHandle handle = chosen ? chosen->uid : ObjectHandle();
	if (handle == l.attended) {
		return;
	}
	// C2-SENSE-018
	l.attended = handle;
	l.attended_kind = chosen ? kind : -1;
	c.attention = handle;
	for (size_t lobe : {size_t(C2Brain::DECISION), size_t(C2Brain::GENERAL_SENSE), size_t(C2Brain::SOURCE)}) {
		if (lobe < l.body.mind.lobes.size()) {
			for (auto& n : l.body.mind.lobes[lobe].neurons) {
				n.output = n.state = 0;
			}
		}
	}
	if (chosen) {
		auto& held = l.held[static_cast<size_t>(kind)];
		if (held.pending_input >= 0) {
			set_output(l, C2Brain::GENERAL_SENSE, static_cast<size_t>(held.pending_input), held.pending_intensity);
		}
		excite(l, C2Brain::SOURCE, static_cast<size_t>(kind), 30);
	}
	for (auto& held : l.held) {
		held.pending_input = -1;
	}
	stop_walking(c);
	l.action = 0;
	l.importance = 0;
	l.involuntary = -1; // C2-ACT-004
	C2Scripts::run_action(c, chosen, chosen ? 16 : 32);
	if (chosen && l.words[16 + static_cast<size_t>(kind)].confidence < 160 && rand_int32(0, 4) == 0) {
		ask_what(c, l, kind);
	}
	// which actions can be chosen now (C2-ACT-002)
	if (C2Brain::DECISION < l.body.mind.lobes.size()) {
		auto& neurons = l.body.mind.lobes[C2Brain::DECISION].neurons;
		for (size_t a = 0; a < neurons.size(); ++a) {
			const bool always = a == 7 || a == 8 || a == 10 || a == 11;
			const bool without = a == 0 || a == 9;
			const bool with = (a >= 1 && a <= 6) || a == 12 || a == 13 || (a == 9 && C2Fixes::on(C2Fixes::REST_WHILE_ATTENDING)); // C2-FIX-220
			neurons[a].flag = always || (chosen ? with : without) ? 0 : 1;
		}
	}
}

// The nearest edge marker on each side, nearer is a warning and further a relief (C2-SENSE-014)
void edge_sense(Creature& c, Life& l) {
	const float x = point_x(c);
	const auto box = c.get_bbox();
	std::array<Object*, 2> nearest{};
	std::array<int32_t, 2> distance{-1, -1};
	// C2-FIX-256: a marker with a vehicle docked at it is ignored (C2-TERR-021) only while the
	// creature is itself on a vehicle
	const bool on_vehicle = g_engine_context.objects->try_get(c.carrier) != nullptr;
	for (auto* o : *g_engine_context.objects) {
		const bool docked = o->obv2 != 0 && (!C2Fixes::on(C2Fixes::EDGE_DOCKED_VEHICLE) || on_vehicle);
		if (o->family != 2 || o->genus != 10 || docked || o->get_bbox().y < box.y) {
			continue;
		}
		const float offset = offset_x(x, point_x(*o));
		const int32_t d = static_cast<int32_t>(std::abs(offset));
		const size_t side = offset < 0 ? 0 : 1;
		if (d <= 300 && (distance[side] < 0 || d < distance[side]) && clear_line(x, box.y + box.height / 2, point_x(*o), o->get_bbox().y)) {
			distance[side] = d;
			nearest[side] = o;
		}
	}
	if (C2Fixes::on(C2Fixes::EDGE_FROM_FLOORS) && !c.carrier) {
		// C2-FIX-219: near an edge where the floor ends, or drops more than a body's height,
		// within 300 pixels each way; the markers stay as they are
		const float y = static_cast<float>(c.footy) - 1;
		for (size_t side = 0; side < 2; ++side) {
			for (int32_t d = 8; d <= 300; d += 8) {
				const float at = x + (side == 0 ? -static_cast<float>(d) : static_cast<float>(d));
				if (!C2World::room_at(at, y)) {
					break; // a wall or the end of the map, not a drop
				}
				const auto floor = C2Scripts::floor_under(at, y, DOOR_THRESHOLD);
				if (floor.solid && floor.y <= static_cast<float>(c.footy) + box.height) {
					continue;
				}
				if ((distance[side] < 0 || d < distance[side]) && clear_line(x, y, at, y)) {
					distance[side] = d;
					nearest[side] = nullptr;
				}
				break;
			}
		}
	}
	for (size_t side = 0; side < 2; ++side) {
		const int32_t before = l.edge_distance[side], now = distance[side];
		l.edge_distance[side] = now;
		if (before < 0 || now < 0 || before == now || c.carrier) {
			continue;
		}
		const int32_t s = std::min(255, std::abs(now - before) * 255 / std::max(1, static_cast<int32_t>(box.width) * 3 / 4));
		const int32_t strength = (300 - now) * (300 - now) * s / 90000;
		numbered_stimulus(c, now < before ? 36 : 37, nearest[side], strength);
	}
}

// Noticing, tracking and forgetting, then what to attend to (C2-SENSE-006 to 009, 017)
void perception_pass(Creature& c, Life& l) {
	edge_sense(c, l);
	const float range = static_cast<float>(C2World::record(c).range);
	for (auto* o : *g_engine_context.objects) {
		if (o == &c || o->as_bubble()) {
			continue;
		}
		const size_t kind = static_cast<size_t>(kind_of(*o));
		if (kind == 0) {
			continue;
		}
		auto& held = l.held[kind];
		auto* current = g_engine_context.objects->try_get(held.object);
		if (current && (held.in_sight || current->uid == l.attended)) {
			continue;
		}
		if (current == o || !sees(c, *o)) {
			continue;
		}
		const bool replaced = current != nullptr;
		numbered_stimulus(c, 8, o, held.seen_before ? 80 : 180);
		held.object = o->uid;
		held.in_sight = true;
		held.seen_before = true;
		held.x = point_x(*o);
		held.y = point_y(*o);
		held.has_position = true;
		if (replaced) {
			set_output(l, C2Brain::ATTENTION, kind, 0);
		}
	}
	for (size_t kind = 1; kind < l.held.size(); ++kind) {
		auto& held = l.held[kind];
		auto* o = g_engine_context.objects->try_get(held.object);
		if (!o) {
			// a held object that has gone is dropped and its kind's Attention neuron zeroed
			// (C2-SENSE-008, 009); noticed at this pass rather than at the moment it went
			if (held.object) {
				held = Held{.seen_before = held.seen_before};
				set_output(l, C2Brain::ATTENTION, kind, 0);
			}
			continue;
		}
		const bool was_in_sight = held.in_sight;
		held.in_sight = sees(c, *o);
		if (held.in_sight && !was_in_sight) {
			numbered_stimulus(c, 8, o, held.seen_before ? 26 : 60);
		}
		if (held.in_sight && held.has_position) {
			// what moves (C2-SENSE-007)
			const float x = point_x(*o), y = point_y(*o);
			const int32_t across = std::min(255, static_cast<int32_t>(std::abs(offset_x(held.x, x))) / 2);
			const int32_t up = std::min(255, static_cast<int32_t>(std::abs(y - held.y)) / 2);
			if (across > up) {
				const bool nearer = std::abs(offset_x(point_x(c), x)) < std::abs(offset_x(point_x(c), held.x));
				numbered_stimulus(c, nearer ? 5 : 6, o, across);
			} else if (up > 0) {
				excite(l, C2Brain::SOURCE, kind, up / 3);
			}
			held.x = x;
			held.y = y;
		}
		if (!in_reach(c, *o, 4 * range)) {
			held = Held{.seen_before = held.seen_before}; // "seen before" lasts the creature's life (C2-SENSE-004)
			set_output(l, C2Brain::ATTENTION, kind, 0);
		}
	}
	// the highest Attention neuron among kinds held, if it beats neuron 0
	int32_t best = -1, best_state = 0;
	if (auto* nothing = cell(l, C2Brain::ATTENTION, 0)) {
		best_state = nothing->state;
	}
	for (size_t kind = 1; kind < l.held.size(); ++kind) {
		auto* n = cell(l, C2Brain::ATTENTION, kind);
		if (n && n->state > best_state && g_engine_context.objects->try_get(l.held[kind].object)) {
			best_state = n->state;
			best = static_cast<int32_t>(kind);
		}
	}
	attend(c, l, best);
	if (l.waiting_verb >= 0) {
		if (l.attended_kind == l.waiting_kind) {
			excite(l, C2Brain::VERB, static_cast<size_t>(l.waiting_verb), l.waiting_power);
			l.waiting_verb = -1;
		} else if (--l.waiting_passes <= 0) {
			l.waiting_verb = -1;
		}
	}
}

// Drives, nearness and bumps into the brain (C2-SENSE-013)
void input_pass(Creature& c, Life& l) {
	if (l.attended && !g_engine_context.objects->try_get(l.attended)) {
		attend(c, l, -1);
	}
	int32_t near = 0;
	int32_t moving = 0;
	if (auto* it = g_engine_context.objects->try_get(l.attended)) {
		const float d = std::abs(offset_x(point_x(c), point_x(*it)));
		near = d < 128 ? 255 - 2 * static_cast<int32_t>(d) : 0;
		moving = it->actv != ACTV_INACTIVE ? 255 : 0;
		if (auto* other = it->as_creature()) {
			set_output(l, C2Brain::GENERAL_SENSE, 15, 255);
			set_output(l, C2Brain::GENERAL_SENSE, 16, (!other->mother.empty() && other->mother == c.mother) || (!other->father.empty() && other->father == c.father) ? 255 : 0); // C2-FIX-218: no parent is not a parent
			set_output(l, C2Brain::GENERAL_SENSE, 17, c.mother == other->moniker || c.father == other->moniker ? 255 : 0);
			set_output(l, C2Brain::GENERAL_SENSE, 18, other->mother == c.moniker || other->father == c.moniker ? 255 : 0);
			set_output(l, C2Brain::GENERAL_SENSE, 19, other->genus == c.genus && other->sex != c.sex ? 255 : 0);
		}
	}
	set_output(l, C2Brain::GENERAL_SENSE, 12, near);
	set_output(l, C2Brain::GENERAL_SENSE, 13, moving);
	// cell 4: carried, by the hand or a vehicle (C2-SENSE-012)
	set_output(l, C2Brain::GENERAL_SENSE, 4, c.carrier ? 127 : 0);
	// cell 3: a wall ahead that can't be passed, within 128 pixels of the body, (127 - distance) x 2
	// (C2-SENSE-012); the right-hand wall counts only where the floor profile meets it steeper than
	// 200, as in the original
	int32_t wall = 0;
	if (c.direction == 2 || c.direction == 3) {
		const bool right = c.direction == 2;
		const float y = static_cast<float>(c.footy) - 8;
		if (const auto* room = C2World::room_at(static_cast<float>(c.footx), static_cast<float>(c.footy) - 1)) {
			const float edge = static_cast<float>(right ? room->right : room->left);
			bool counts = !C2Scripts::passable(edge, y, right ? 1 : 0);
			if (counts && right) {
				const auto& pts = room->floor_points;
				counts = pts.size() >= 2 && pts.back().first != pts[pts.size() - 2].first &&
						 std::abs((static_cast<int32_t>(pts.back().second) - static_cast<int32_t>(pts[pts.size() - 2].second)) * 255 / static_cast<int32_t>(pts.back().first - pts[pts.size() - 2].first)) > 200;
			}
			if (counts) {
				const auto body = c.get_body_bbox();
				const int32_t d = static_cast<int32_t>(right ? edge - body.right() : body.x - edge);
				if (d >= 0 && d < 128) {
					wall = (127 - d) * 2;
				}
			}
		}
	}
	set_output(l, C2Brain::GENERAL_SENSE, 3, wall);
	if (l.bumped && !c.carrier) {
		l.bumped = false;
		numbered_stimulus(c, 7, &c, 255);
	}
	// falling fast enough: 13 in air, 12 in water (C2-TERR-017)
	const int32_t falling_at = CREATURE_GRAVITY * (100 - (l.in_water ? 2 * CREATURE_AERO : CREATURE_AERO)) / 100;
	if (l.fall_speed >= falling_at && !c.carrier) {
		numbered_stimulus(c, 38, &c, l.fall_speed);
	}
	for (size_t d = 0; d < l.body.drives.size(); ++d) {
		set_output(l, C2Brain::DRIVE, d, l.body.drives[d]);
	}
}

// A noun with a verb, the verb waiting for attention to reach the noun (C2-SENSE-032)
void fire_noun_and_verb(Life& l, int32_t kind, int32_t verb, int32_t strength) {
	if (kind >= 0 && l.held[static_cast<size_t>(kind)].has_position) {
		excite(l, C2Brain::NOUN, static_cast<size_t>(kind), strength);
	}
	if (kind >= 0 && kind != l.attended_kind) {
		l.waiting_verb = verb;
		l.waiting_power = strength;
		l.waiting_kind = kind;
		l.waiting_passes = 5;
	} else {
		excite(l, C2Brain::VERB, static_cast<size_t>(verb), strength);
	}
}

// The navigation helper: a way to reach a remembered place not in hand (C2-SENSE-031)
void navigate(Creature& c, Life& l, int32_t kind, int32_t strength) {
	auto& place = l.held[static_cast<size_t>(kind)];
	const float range = static_cast<float>(C2World::record(c).range);
	if (std::abs(offset_x(point_x(c), place.x)) > range || !clear_line(point_x(c), point_y(c), place.x, place.y)) {
		place.has_position = false; // out of sight: forgotten
		return;
	}
	enum { LIFT_1, LIFT_2, VEHICLE_1, VEHICLE_2, K26_1, K26_2, K33_1, K33_2, BUTTON_1, BUTTON_COME, WALK_10, WALK_11, WAYS };
	static constexpr std::array<std::pair<int32_t, int32_t>, WAYS> WAY = {{{27, 1}, {27, 2}, {31, 1}, {31, 2}, {26, 1}, {26, 2}, {33, 1}, {33, 2}, {2, 1}, {2, 4}, {-1, 10}, {-1, 11}}};
	std::array<int32_t, WAYS> score{};
	const auto holds = [&l](int32_t k) { return g_engine_context.objects->try_get(l.held[static_cast<size_t>(k)].object); };
	for (const auto& [k, first] : {std::pair{27, LIFT_1}, std::pair{31, VEHICLE_1}, std::pair{26, K26_1}}) {
		if (!holds(k)) {
			score[first] -= 9;
			score[first + 1] -= 9;
		} else {
			score[BUTTON_1] -= 9;
		}
	}
	if (holds(33)) {
		score[K33_1] -= 9;
		score[K33_2] -= 9;
	}
	if (auto* button = holds(2); !button) {
		score[BUTTON_1] -= 9;
		score[BUTTON_COME] -= 9;
		score[WALK_10] += 1;
		score[WALK_11] += 1;
	} else if (button->actv != ACTV_INACTIVE) { // its state flag (C2-IMP-018)
		score[BUTTON_1] -= 9;
		score[BUTTON_COME] += 8;
		score[WALK_10] -= 1;
		score[WALK_11] -= 1;
	}
	if (offset_x(point_x(c), place.x) > 0) {
		score[VEHICLE_1] -= 9;
		score[VEHICLE_2] += 9;
		for (const int way : {K26_1, K26_2, K33_1, K33_2}) {
			score[way] += 5;
		}
		score[WALK_10] += 5;
		score[WALK_11] -= 5;
	} else {
		score[BUTTON_1] -= 9;
		score[BUTTON_COME] += 8;
		score[WALK_10] -= 1;
		score[WALK_11] -= 1;
	}
	const auto box = c.get_bbox();
	if (place.y < box.y) {
		score[LIFT_1] -= 1;
		score[BUTTON_1] -= 1;
		score[K26_1] += 120; // as the original has it (C2-BUG-123)
	} else if (place.y > box.y + box.height) {
		score[LIFT_1] -= 1;
		score[K26_1] -= 1;
		score[BUTTON_1] -= 36;
	}
	const auto best = std::max_element(score.begin(), score.end());
	if (*best > 0) {
		const auto& [k, verb] = WAY[static_cast<size_t>(best - score.begin())];
		fire_noun_and_verb(l, k, verb, strength);
	}
}

// Hunger and the rest steer attention to what has helped before (C2-SENSE-030)
void nudge_attention(Creature& c, Life& l) {
	static constexpr std::array<int32_t, 17> WEIGHT = {255, 120, 255, 255, 255, 220, 200, 180, 200, 255, 100, 180, 255, 255, 255, 255, 255};
	std::array<int32_t, 17> need{};
	int32_t strength = 10;
	for (size_t d = 0; d < need.size(); ++d) {
		need[d] = l.body.drives[d] * WEIGHT[d] / 256;
		if (need[d] > strength) {
			strength = need[d] / 4;
		}
	}
	if (C2Fixes::on(C2Fixes::LARGEST_NEED)) {
		strength = std::max(10, *std::max_element(need.begin(), need.end()) / 4); // C2-FIX-278
	}
	const bool need_driven = C2Fixes::on(C2Fixes::NEED_ATTENTION);
	int32_t best = 0, best_score = 0;
	for (size_t kind = 1; kind < l.held.size(); ++kind) {
		if (!l.held[kind].has_position) {
			continue;
		}
		int32_t score = 0;
		for (size_t d = 0; d < need.size(); ++d) {
			score += l.memory[kind][d] * need[d] / 256;
		}
		// food and fruit relieve hunger before the first meal teaches it (C2-FIX-009)
		if (need_driven && (kind == 6 || kind == 25)) {
			score += need[2];
		}
		if (score > best_score) {
			best_score = score;
			best = static_cast<int32_t>(kind);
		}
	}
	if (best == 0) {
		return;
	}
	auto& place = l.held[static_cast<size_t>(best)];
	auto* held = g_engine_context.objects->try_get(place.object);
	if (held) {
		if (held->uid != l.attended) {
			excite(l, C2Brain::SOURCE, static_cast<size_t>(best), strength);
		}
		return;
	}
	static const bool navigation = std::getenv("OPENC2_TEST_NO_NAVIGATION") == nullptr; // testing
	if (navigation) {
		navigate(c, l, best, strength);
	}
}

// The room's sense bytes (C2-ROOM-022)
void sense_refresh(Creature& c, Life& l) {
	auto& senses = l.body.senses;
	senses[1] = c.asleep ? 255 : 0;
	const auto* room = C2World::room_at(static_cast<float>(c.footx), static_cast<float>(c.footy) - 4);
	if (!room) {
		return;
	}
	s_visited.insert(room->id);
	// not for a creature with no room under it (C2-REPRO-007)
	const bool held = C2Chemistry::holds_gamete(!l.gamete.empty(), l.body.mating[0]);
	if (held != !l.gamete.empty()) {
		l.gamete = held ? c.moniker : "";
	}
	l.peak_sex_drive = std::max(l.peak_sex_drive, l.body.drives[12]);
	l.body.has_gamete = held ? 255 : 0;
	l.body.pregnant = l.baby ? 255 : 0;
	senses[2] = static_cast<uint8_t>(std::max(0, 255 - 2 * room->temperature));
	senses[3] = static_cast<uint8_t>(std::max(0, 2 * room->temperature - 255));
	senses[4] = room->light;
	senses[6] = room->radiation;
	static constexpr std::array<uint8_t, 4> GROUND = {190, 224, 0, 255};
	senses[9] = GROUND[room->type & 3];
	// time of day, season-day and wind (C2-ROOM-022, with the original's C2-BUG-045 and 046
	// arithmetic: time of day reads 0, 51, 50, 50, 50; season-day 0 on day 0 and 15 after;
	// wind-left takes the wind's y, and the side not written keeps its old value)
	if (const auto* world = C2World::loaded()) {
		const auto& map = *world->map;
		senses[7] = static_cast<uint8_t>(static_cast<uint8_t>(256 - map.time_of_day) / 5);
		senses[8] = static_cast<uint8_t>(static_cast<uint8_t>(256 - map.day) / 16);
	}
	if (room->wind_x > 0) {
		senses[12] = static_cast<uint8_t>(std::min(room->wind_x, 255));
	} else {
		senses[13] = static_cast<uint8_t>(room->wind_y < 0 ? room->wind_y : std::min(room->wind_y, 255));
	}
	const int64_t reach = C2World::record(c).range;
	int64_t sum = 0;
	for (auto* o : *g_engine_context.objects) {
		if (auto* other = o->as_creature(); other && other != &c && sees(c, *other, false)) {
			const int64_t d = reach - static_cast<int64_t>(std::abs(offset_x(point_x(c), point_x(*other))));
			sum += d * d;
		}
	}
	senses[5] = static_cast<uint8_t>(std::min<int64_t>(255, 255 * sum / (4 * reach * reach)));
}

void start_action(Creature& c, Life& l, int32_t action) {
	if (auto* n = cell(l, C2Brain::DECISION, static_cast<size_t>(l.action))) {
		n->output = n->state = 0;
	}
	c.asleep = 0;
	l.involuntary = -1;
	l.action = action;
	stop_walking(c);
	auto* it = g_engine_context.objects->try_get(l.attended);
	static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
	if (report) {
		fmt::print("C2 ACTION @{} {} action {} attending {} at ({}, {}) hunger {} ATP {}\n", g_engine_context.world->tick, c.moniker, action, l.attended_kind, c.footx, c.footy, l.body.drives[2], l.body.chemicals[C2Chemistry::ATP]);
	}
	if (!C2Scripts::run_action(c, it, (it ? 16 : 32) + action)) {
		if (auto* n = cell(l, C2Brain::DECISION, static_cast<size_t>(action))) {
			n->output = n->state = 0;
		}
		return;
	}
	excite(l, C2Brain::DECISION, static_cast<size_t>(action), 10);
	// C2-LANG-032
	if (rand_int32(0, 5) == 0) {
		if (rand_int32(0, 255) > l.body.drives[16]) {
			describe_action(c, l);
		} else {
			say_need(c);
		}
	}
}

// The involuntary actions, then the voluntary choice (C2-ACT-010, C2-ACT-002)
void decide(Creature& c, Life& l) {
	// While an involuntary action runs the whole step is skipped: latencies don't count down,
	// no other involuntary action is drawn and nothing voluntary is chosen (C2-ACT-001, 010)
	if (l.involuntary >= 0) {
		return;
	}
	// a frozen creature makes no decisions; everything else goes on (C2-CMD-031, C2-IMP-046)
	if ((C2World::record(c).flags & 3) == 3) {
		return;
	}
	for (auto& latency : l.latency) {
		if (latency) {
			latency--;
		}
	}
	int32_t chosen = -1, level = 0;
	for (int32_t a = 0; a < 8; ++a) {
		const int32_t value = l.body.reflexes[static_cast<size_t>(a)];
		if (l.latency[static_cast<size_t>(a)] == 0 && value > 0 && rand_int32(0, 255) < value && value > level) {
			chosen = a;
			level = value;
		}
	}
	if (chosen >= 0 && !c.asleep) {
		l.action = 0;
		l.importance = 0;
		if (C2Scripts::run_action(c, nullptr, 64 + chosen)) {
			l.involuntary = chosen;
			return;
		}
	}
	const bool attending = g_engine_context.objects->try_get(l.attended) != nullptr;
	int32_t winner = 0, best = 0;
	for (int32_t a = 0; a < 14; ++a) {
		const bool always = a == 7 || a == 8 || a == 10 || a == 11;
		// C2-FIX-220: rest (9) is a candidate whether or not something is attended
		const bool candidate = always || (attending ? (a >= 1 && a <= 6) || a >= 12 || (a == 9 && C2Fixes::on(C2Fixes::REST_WHILE_ATTENDING)) : a == 0 || a == 9);
		auto* n = cell(l, C2Brain::DECISION, static_cast<size_t>(a));
		if (candidate && n && n->state > best) {
			best = n->state;
			winner = a;
		}
	}
	if (winner != l.action) {
		start_action(c, l, winner);
	}
}

void deliver_queue(Creature& c, Life& l) {
	auto queue = std::move(l.queue);
	l.queue.clear();
	for (auto& q : queue) {
		apply(c, l, q.stimulus, g_engine_context.objects->try_get(q.cause));
	}
}

// Life stages (C2-EXPR-002) and death (C2-ORGAN-018)
// the next life stage: its genes expressed, its body rebuilt (C2-LIFE-004, C2-HIST-022)
void next_stage(Creature& c, Life& l) {
	c.age++;
	fmt::print("INFO [C2Creature] {} reaches life stage {}\n", c.moniker, c.age);
	C2History::stage(c); // C2-HIST-022
	if (c.age < 7) {
		const auto genome = load(c.moniker);
		const Looks looks = read_looks(genome, c.sex);
		l.body.express(genome, c.sex, c.age);
		read_motion(c, genome);
		build_body(c, looks);
	}
}

void advance_life(Creature& c, Life& l) {
	if (l.body.abort_pregnancy) {
		l.body.abort_pregnancy = false;
		l.baby = 0; // C2-FIX-241: a dead Uterus can't carry the child
	}
	if (c.age < 7 && c.age >= 0 && static_cast<size_t>(c.age) < l.body.stage_triggers.size() && l.body.stage_triggers[static_cast<size_t>(c.age)] > 0) {
		next_stage(c, l);
	}
	if (l.body.die || c.age >= 7) {
		c.dead = 255;
		c.asleep = 0;
		// a dead creature's eyes are shut (C2-REND-036)
		c.eyes_open = 0;
		c.update_frames();
		l.body.dead_value = 255;
		stop_walking(c);
		C2Scripts::drop_carried(c);
		fmt::print("INFO [C2Creature] {} dies at life stage {}\n", c.moniker, c.age);
		C2History::died(c); // C2-HIST-023
		static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
		if (report) {
			const auto& chem = l.body.chemicals;
			fmt::print("C2 DEATH @{} {} at ({}, {}) ATP {} ADP {} energy {} glucose {} glycogen {} adipose {} oxygen {} air {} CO2 {} water {} injury {} pain {} suffocation {} brain {}, dead organs",
				g_engine_context.world->tick, c.moniker, c.footx, c.footy, chem[99], chem[100], chem[98], chem[70], chem[72], chem[75], chem[95], chem[96], chem[90], chem[97], chem[14], chem[1], chem[15], l.body.brain.life_byte);
			for (size_t i = 0; i < l.body.organs.size(); ++i) {
				if (!l.body.organs[i].alive()) {
					fmt::print(" {}", i);
				}
			}
			fmt::print("\n");
		}
		C2Scripts::run_action(c, nullptr, 72);
	}
}

// A collision of the creature's own move: event 6 with the side (0 left, 1 right, 2 up, 3 down),
// and for a vertical one the impact speed and the Impact stimulus, its strength the speed less
// gravity (C2-TERR-017, corrected 28 November 2026: falls hurt in the original)
void collided(Creature& c, int32_t side, int32_t impact) {
	const bool vertical = side >= 2;
	C2Scripts::raise(&c, &c, 6, -1, -1, -1, side, vertical ? impact : 0);
	if (vertical && !c.dead && impact > CREATURE_GRAVITY) {
		numbered_stimulus(c, 39, &c, std::min(255, impact - CREATURE_GRAVITY));
	}
}

// the creature's rebound on a blocked axis: -(1 - rest/100) of the speed (C2-TERR-019)
int32_t rebound(int32_t speed) {
	return -speed * (100 - CREATURE_REST) / 100;
}

// a door in a room's ceiling open to a creature at x (C2-TERR-015, 042)
bool open_above(const sfc::CRoomV2& room, float x) {
	for (const auto& door : room.doors[2]) {
		const auto* other = door ? C2World::room(door->neighbour) : nullptr;
		if (other && door->openness >= DOOR_THRESHOLD && x >= static_cast<float>(other->left) && x < static_cast<float>(other->right)) {
			return true;
		}
	}
	return false;
}

// A move up by -fall_speed, in short steps so a fast throw can't skip a ceiling: through a
// ceiling only where a door above is open to the creature, otherwise it stops under the ceiling
// and rebounds downward (C2-TERR-019). Likely: the test uses the top of the body, so the creature
// stays inside the room drawn round it; the spec tests one reference point.
void rise(Creature& c, Life& l) {
	const int32_t height = std::max<int32_t>(1, static_cast<int32_t>(c.get_body_bbox().height));
	for (int32_t left = -l.fall_speed; left > 0;) {
		const int32_t step = std::min(left, 16);
		const float x = static_cast<float>(c.footx);
		const int32_t top = c.footy - height;
		const auto* here = C2World::room_at(x, static_cast<float>(top));
		if (!here) {
			here = C2World::room_at(x, static_cast<float>(c.footy) - 1);
		}
		const bool blocked = here ? top - step < here->top && !open_above(*here, x) : top - step < 0;
		if (blocked) {
			const int32_t ceiling = here ? here->top : 0;
			c.footy = here ? std::min(ceiling + height, here->bottom - 1) : height;
			const int32_t impact = -l.fall_speed;
			l.fall_speed = rebound(l.fall_speed);
			collided(c, 2, impact);
			return;
		}
		c.footy -= step;
		left -= step;
	}
}

// A move across by speed_x, in short steps, through a wall only where a door is open to the
// creature; a wall turns it back at -0.30 (C2-TERR-019)
void slide(Creature& c, Life& l) {
	const int32_t dir = l.speed_x < 0 ? -1 : 1;
	for (int32_t left = std::abs(l.speed_x); left > 0;) {
		const int32_t step = std::min(left, 16);
		const float y = static_cast<float>(c.footy) - 8;
		const auto* here = C2World::room_at(static_cast<float>(c.footx), y);
		if (!here) {
			break;
		}
		const int32_t nx = c.footx + dir * step;
		const bool wall = dir < 0 ? nx < here->left && !C2Scripts::passable(static_cast<float>(here->left), y, 0)
								  : nx >= here->right && !C2Scripts::passable(static_cast<float>(here->right), y, 1);
		if (wall) {
			c.footx = dir < 0 ? here->left : here->right - 1;
			l.speed_x = rebound(l.speed_x);
			collided(c, dir < 0 ? 0 : 1, 0);
			return;
		}
		c.footx = nx;
		left -= step;
	}
}

// Walks on the floors of the rooms, and falls where there's none (C2-ACT-025, C2-ACT-027)
void keep_on_floor(Creature& c, Life& l) {
	auto& speeds = C2World::record(c);
	if (c.carrier) {
		// Not in the original, which keeps applying a passenger's own speeds inside the cabin
		// (C2-TERR-057): a passenger rides still, so a speed kept from a throw can't carry it out
		// of a lift (C2-IMP-042)
		l.fall_speed = l.speed_x = 0;
		speeds.velocity_x = speeds.velocity_y = 0;
		l.synced_x = l.synced_y = 0;
		return;
	}
	if (!c.dead && (speeds.velocity_x != l.synced_x || speeds.velocity_y != l.synced_y)) {
		// a script wrote velx or vely: one speed pair, the creature's own (C2-TERR-019)
		l.speed_x = speeds.velocity_x;
		l.fall_speed = speeds.velocity_y;
		l.ground_ticks = 0;
	}
	if (c.dead && !(c.attr & 128)) {
		// The dead body is set rising by its death script (it shrinks, floats and moves upward):
		// it floats up by its speed, with no gravity or resistance, until the script deletes it
		// once its lower edge is at the top of the map (C2-LIFE-010). attr 64 holds an object to
		// its room only where a door's openness, 0 where there is no door, is below its threshold;
		// the body's threshold is 0, so it passes every ceiling, shut doors and the map's top
		// included (C2-IMP-038, C2-TERR-042).
		auto& rc = C2World::record(c);
		if (rc.velocity_x != 0 || rc.velocity_y != 0) {
			c.footx += rc.velocity_x;
			c.footy += rc.velocity_y;
			l.fall_speed = 0;
			l.falling = false;
			c.limit = Rect2i{-100000, -100000, 200000, 200000};
			c.reposition();
			return;
		}
	}
	const float x = static_cast<float>(c.footx);
	if (l.fall_speed == 0 && !l.falling) {
		// C2-FIX-122: a creature standing inside the ground under a floor profile (put there by a
		// script or the original's floor-falls, C2-BUG-022) is set back on the line above
		if (const auto line = C2Scripts::lodged_under_floor(x, static_cast<float>(c.footy), DOOR_THRESHOLD)) {
			fmt::print("INFO [C2Creature] {} was inside the floor at ({}, {}); set on it at y {:.0f}\n", c.moniker, c.footx, c.footy, *line);
			c.footy = static_cast<int32_t>(*line);
			c.reposition();
		}
	}
	const auto* room = C2World::room_at(x, static_cast<float>(c.footy) - 1);
	if (!room) {
		room = C2World::room_at(x, static_cast<float>(c.footy) + 8);
	}
	if (!room) {
		return;
	}
	const auto floor = C2Scripts::floor_under(x, static_cast<float>(c.footy) - 1, DOOR_THRESHOLD);
	const int32_t fy = static_cast<int32_t>(floor.y);
	// standing: on a floor that holds, or within a step of it while not falling (C2-ACT-025)
	const bool held = floor.solid && c.footy >= fy - (l.fall_speed == 0 ? STEP_DOWN : 0);
	if (held && l.fall_speed >= 0) {
		if (l.fall_speed > 0) {
			// landing: the bounce of restitution 70, at rest once it's small (C2-TERR-015)
			const int32_t impact = l.fall_speed;
			const int32_t up = rebound(l.fall_speed);
			const bool rests = -up <= CREATURE_GRAVITY - CREATURE_GRAVITY * CREATURE_REST / 100;
			l.fall_speed = rests ? 0 : up;
			// a vertical rebound takes rest/5 percent off the horizontal speed; at rest both stop
			l.speed_x = rests ? 0 : l.speed_x - l.speed_x * CREATURE_REST / 500;
			// collision, below, with the impact speed (C2-TERR-017, C2-ACT-027)
			collided(c, 3, impact);
		}
		c.footy = fy;
		if (l.speed_x != 0) {
			// a standing creature given velx moves it, then about 0.9 of it, and stops at the second
			// floor contact (C2-TERR-019): 20 slides about 38 pixels
			slide(c, l);
			l.speed_x = ++l.ground_ticks >= 2 ? 0 : l.speed_x - l.speed_x * CREATURE_REST / 500;
		}
	} else {
		if (l.fall_speed == 0 && !floor.solid && !l.falling) {
			// walked off: 20 added to velx in the facing direction, unless it already points that
			// way, and left to fall (C2-ACT-025, C2-TERR-019)
			const int32_t shove = c.direction == 3 ? -20 : c.direction == 2 ? 20 : 0;
			if (shove != 0 && (l.speed_x == 0 || (l.speed_x < 0) != (shove < 0))) {
				l.speed_x += shove;
			}
		}
		if (l.speed_x != 0) {
			slide(c, l);
			l.speed_x = C2Scripts::resist(l.speed_x, floor.water ? 13 : CREATURE_AERO);
		}
		// C2-TERR-016 (C2-IMP-047): while falling at the Falling-stimulus speed or faster, a creature
		// whose point is over the cabin of a vehicle of genus 6 (platform, dinghy, pod), and which
		// passes the cabin's bottom edge this tick, is loaded into it, if the vehicle is a container
		// (attr 8); the move isn't made that tick. No script event is raised.
		if (l.fall_speed >= CREATURE_GRAVITY * (100 - (floor.water ? 2 * CREATURE_AERO : CREATURE_AERO)) / 100) {
			for (auto* o : *g_engine_context.objects) {
				if (o->family != 3 || o->genus != 6 || !o->as_vehicle() || o->unplaced || !(o->attr & 8)) {
					continue;
				}
				const auto vb = o->get_bbox();
				const auto& cabin = o->as_vehicle()->cabin;
				const float left = vb.x + static_cast<float>(cabin.x), right = left + static_cast<float>(cabin.width);
				const float bottom = vb.y + static_cast<float>(cabin.bottom());
				const float fx = static_cast<float>(c.footx);
				if (fx >= left && fx < right && bottom >= static_cast<float>(c.footy) && bottom <= static_cast<float>(c.footy + l.fall_speed)) {
					o->vehicle_load_creature(c);
					l.fall_speed = 0;
					l.falling = false;
					return;
				}
			}
		}
		// the move is by the speed the last tick left (C2-TERR-018); then gravity is added, every
		// tick, and air (twice in water) takes some off, so a fall speeds up: 0, 14, 27, 38 ... up to
		// about 135 pixels a tick in air, 60 in water (C2-TERR-010 to 014, corrected 27 November 2026)
		const int32_t next = c.footy + l.fall_speed;
		const bool lands = floor.solid && c.footy <= fy && next >= fy && l.fall_speed > 0;
		if (l.fall_speed < 0) {
			rise(c, l);
		} else {
			c.footy = lands ? fy : next;
		}
		if (!lands) { // a landing keeps the speed it hit at, for the bounce next tick
			l.fall_speed += CREATURE_GRAVITY;
			const int32_t aero = floor.water ? 2 * CREATURE_AERO : CREATURE_AERO;
			l.fall_speed = C2Scripts::resist(l.fall_speed, aero);
			if (floor.water && !l.in_water) {
				l.fall_speed = C2Scripts::resist(l.fall_speed, 2 * CREATURE_AERO); // entering (C2-TERR-013)
			}
		}
	}
	l.falling = l.fall_speed != 0;
	if (!c.dead) {
		speeds.velocity_x = l.synced_x = l.speed_x;
		speeds.velocity_y = l.synced_y = l.fall_speed;
	}
	if (floor.water && !l.in_water && c.genus == 1 && !c.dead && C2Fixes::on(C2Fixes::WATER_WARNING)) {
		// about 25 seconds to lift it out (C2-META-032)
		announce(fmt::format("{} is in the water! Lift it out with the hand.", c.history_name == "<UnNamed>" ? std::string("A Norn") : c.history_name));
	}
	l.in_water = floor.water;
	c.reposition();
	const int32_t left = C2Scripts::passable(static_cast<float>(room->left), static_cast<float>(c.footy) - 8, 0) ? room->left - 400 : room->left;
	const int32_t right = C2Scripts::passable(static_cast<float>(room->right), static_cast<float>(c.footy) - 8, 1) ? room->right + 400 : room->right;
	const int32_t bottom = floor.solid ? fy : c.footy + 1000;
	c.limit = Rect2i{left, room->top - 200, right - left, bottom - room->top + 200};
	if (c.pushed_by_limit) {
		c.pushed_by_limit = false;
		l.bumped = true;
		if (!l.gait.empty() && (c.direction == 2 || c.direction == 3)) {
			// a blocked walking step: the collision event with the side and 0, whose script replaces
			// the walk, so the walking stops (C2-ACT-025, 028, C2-IMP-048)
			const bool walk_action = l.action == 10 || l.action == 11;
			const int32_t side = c.direction == 3 ? 0 : 1;
			stop_walking(c);
			C2Scripts::raise(&c, &c, 6, -1, -1, -1, side, 0);
			if (C2Fixes::on(C2Fixes::NORNS_EXPLORE) && walk_action && !c.dead && l.involuntary < 0) {
				// not in the original: it turns round and walks the other way (walk east 11 after
				// walk west 10 and back), so a walk carries it on through the world
				start_action(c, l, l.action == 10 ? 11 : 10);
			} else if (C2Fixes::on(C2Fixes::WALL_EXIT) && walk_action) {
				// C2-FIX-221: and the creature turns away from the wall
				c.direction = c.direction == 3 ? 2 : c.direction == 2 ? 3 : c.direction;
			}
		}
	}
}

// The uphill and downhill bytes (C2-SENSE-016): each walking step on a floor with a profile, the
// slope under the front foot, (change in height / change in x) x 255 up to 255 either way, higher
// to the right positive. Facing right uphill or left downhill sets uphill, the others downhill;
// facing the front or back changes nothing; the bytes stay when the creature stops.
void slope_senses(Creature& c, Life& l) {
	if (l.gait.empty() || (c.direction != 2 && c.direction != 3)) {
		return;
	}
	const bool right = c.direction == 2;
	const float front = static_cast<float>(c.footx) + (right ? 12.f : -12.f);
	const auto* room = C2World::room_at(front, static_cast<float>(c.footy) - 1);
	if (!room || room->floor_points.size() < 2) {
		return;
	}
	const float a = C2Scripts::floor_at(front - 4, static_cast<float>(c.footy) - 1);
	const float b = C2Scripts::floor_at(front + 4, static_cast<float>(c.footy) - 1);
	const int32_t slope = std::clamp(static_cast<int32_t>((a - b) * 255 / 8), -255, 255); // y grows downward
	const bool up = (right && slope > 0) || (!right && slope < 0);
	l.body.senses[up ? 10 : 11] = static_cast<uint8_t>(std::abs(slope));
	l.body.senses[up ? 11 : 10] = 0;
}

void walk_step(Creature& c, Life& l) {
	if (l.gait.empty() && c.has_pose_animation()) {
		// a script's `anim` of poses (C2-CMD-038): each reached pose moves to the next
		c.update_target_point();
		creature_tick_pose(c);
		return;
	}
	if (!l.gait.empty() && c.pose_reached()) {
		const int32_t pose = l.gait[l.gait_index++ % l.gait.size()];
		if (!c.poses[static_cast<size_t>(pose)].empty()) {
			c.set_pose_number(pose);
		}
	}
	c.update_target_point();
	c.step_pose();
	slope_senses(c, l);
}

} // namespace

// The face (C2-REND-036): the head's set is 2 x expression + 1 - eyes. Eyes are shut asleep,
// unconscious or dead, otherwise open when a 15-bit random number times (34 - Sleepiness / 8)
// reaches 32,768. The expression is the best of five scores of the 17 drives, neutral if none is
// above 0. Likely worked out on the creature's 4-tick pass (the spec doesn't say how often).
void update_face(Creature& c, Life& l) {
	static const int32_t WEIGHTS[5][17] = {
		{0, -2, -1, 0, 0, -1, 0, 0, 0, -1, 0, -1, +1, -1, -1, 0, -1},
		{2, 4, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 2, 0, 1},
		{1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 2, 4, 0, 0, 0, 0, 2},
		{4, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 4, 2, 0, 0},
		{0, 0, 0, 1, 1, 2, 4, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0},
	};
	static const int32_t SCALE[5] = {64, 128, 255, 255, 255};
	const auto& drives = l.body.drives;
	const uint8_t eyes_before = c.eyes_open, expression_before = c.expression;
	if (c.dead || c.asleep || !l.body.conscious) {
		c.eyes_open = 0;
	} else {
		const int32_t sleepiness = drives[6];
		c.eyes_open = rand_int32(0, 32767) * (34 - sleepiness / 8) >= 32768 ? 1 : 0;
	}
	int32_t best = 0, best_score = 0;
	for (int32_t e = 0; e < 5; ++e) {
		int64_t sum = 0;
		for (size_t d = 0; d < 17; ++d) {
			const int32_t w = WEIGHTS[e][d];
			sum += w >= 0 ? w * drives[d] : -w * (255 - drives[d]);
		}
		const auto score = static_cast<int32_t>(sum * SCALE[e] / 255);
		if (score > best_score) {
			best_score = score;
			best = e + 1;
		}
	}
	c.expression = static_cast<uint8_t>(best);
	if (c.eyes_open != eyes_before || c.expression != expression_before) {
		c.update_frames();
	}
}

void tick(Creature& c) {
	auto& l = life_of(c);
	if (!c.dead) {
		c.age_ticks++;
	}
	const uint32_t tick_number = g_engine_context.world->tick;
	const uint32_t position = tick_number % 16;
	// testing: OPENC2_TEST_JUMPS=<pixels> reports a creature moved further than that since the
	// tick before, by anything (a lift, a script, a rescue, its own walk or fall)
	static const int jumps = std::getenv("OPENC2_TEST_JUMPS") ? std::atoi(std::getenv("OPENC2_TEST_JUMPS")) : 0;
	auto report_jump = [&](const char* where) {
		if (jumps > 0 && l.last_tick + 1 >= tick_number && (std::abs(c.footx - l.last_x) > jumps || std::abs(c.footy - l.last_y) > jumps)) {
			auto* by = g_engine_context.objects->try_get(c.carrier);
			const auto& rc = C2World::record(c);
			fmt::print("C2 JUMP @{} {} {} ({}, {}) -> ({}, {}) movs {} carrier {} fall {} dead {} vel {} {} action {}\n", tick_number, c.moniker, where, l.last_x, l.last_y, c.footx, c.footy, static_cast<int>(c.movement_status), by ? fmt::format("{}/{}/{}", by->family, by->genus, C2World::record(*by).species) : std::string("none"), l.fall_speed, static_cast<int>(c.dead), rc.velocity_x, rc.velocity_y, l.action);
		}
		l.last_x = c.footx;
		l.last_y = c.footy;
		l.last_tick = tick_number;
	};
	report_jump("between ticks");
	keep_on_floor(c, l);
	report_jump("on the floor");
	walk_step(c, l);
	report_jump("walking");
	c.update_voice();
	if (c.dead) {
		return;
	}
	if (position % 4 == 0) {
		deliver_queue(c, l);
		update_face(c, l);
	}
	if (position % 4 == 1 && l.body.conscious) {
		input_pass(c, l);
	}
	if (position == 2 || position == 10) {
		// testing: OPENC2_TEST_ATTEND=<kind> stands in for the player showing a creature something
		static const char* shown = std::getenv("OPENC2_TEST_ATTEND");
		if (shown) {
			excite(l, C2Brain::SOURCE, static_cast<size_t>(std::atoi(shown)), 255);
		}
		perception_pass(c, l);
	}
	if (tick_number % 128 == 14) {
		const uint8_t before = l.body.bacterium.state;
		l.body.bacterium_step(); // C2-HEALTH-016
		static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
		if (report && before != l.body.bacterium.state) {
			fmt::print("C2 DISEASE @{} {} state {} antigen {}\n", tick_number, c.moniker, l.body.bacterium.state, l.body.bacterium.antigen);
		}
	}
	if (tick_number % 128 == 0 && l.body.conscious && !c.carrier && l.dream == 0) {
		nudge_attention(c, l);
	}
	if (position == 6 || position == 15) {
		// the life-stage and die checks come with the sense refresh, one stage a refresh
		// (C2-LIFE-004, C2-ORGAN-018); C2-FIX-189: whether or not there's a room
		advance_life(c, l);
		if (c.dead) {
			return;
		}
		sense_refresh(c, l);
	}
	if (l.dream > 0) {
		// instincts are wired in with everything else frozen (C2-ACT-020, C2-LEARN-015)
		if (l.instincts.empty()) {
			l.dream = 0;
		} else {
			const auto instinct = l.instincts.front();
			l.instincts.pop_front();
			l.body.mind.install_instinct(instinct.pairs, instinct.action, instinct.punishing, instinct.level);
			if (c.age > 0) {
				l.dream--;
			}
		}
		return;
	}
	static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
	if (report && tick_number % 1000 == 0) {
		if (tick_number % 20000 == 0 && c.genus == 1 && C2Brain::DECISION < l.body.mind.lobes.size()) {
			// how much of the Decision lobe's wiring has worn away (C2-FIX-005)
			int32_t strong = 0, learned = 0, eat = 0, fewest_free = 255;
			const auto& neurons = l.body.mind.lobes[C2Brain::DECISION].neurons;
			for (size_t a = 0; a < neurons.size(); ++a) {
				int32_t free = 0;
				for (const auto& d : neurons[a].dendrites[0]) {
					strong += d.strength >= 100;
					learned += d.ltw >= 10;
					eat += a == 12 && d.strength >= 100;
					free += d.strength == 0;
				}
				fewest_free = std::min(fewest_free, free);
			}
			fmt::print("C2 BRAIN @{} {} strong {} learned {} eat {} fewest free {}\n", tick_number, c.moniker, strong, learned, eat, fewest_free);
			fmt::print("C2 MATING @{} {} sex {} stage {} ready {} conception {} gamete {} peak sex drive {} baby {}\n", tick_number, c.moniker, c.sex, c.age, l.body.mating[0], l.body.mating[1], !l.gamete.empty(), l.peak_sex_drive, l.baby);
			l.peak_sex_drive = 0;
		}
		fmt::print("C2 STATE @{} {} action {} impt {} involuntary {} asleep {} dream {} tired {} sleepy {} hunger {} attending {}\n", tick_number, c.moniker, l.action, l.importance, l.involuntary, c.asleep, l.dream, l.body.drives[5], l.body.drives[6], l.body.drives[2], l.attended_kind);
	}
	l.visit_parity = !l.visit_parity;
	if (!l.visit_parity) {
		return;
	}
	// testing: OPENC2_TEST_CHEM="<genus>[:<every n ticks>]" logs those creatures' chemistry
	static const char* chem_watch = std::getenv("OPENC2_TEST_CHEM");
	if (chem_watch && !c.dead) {
		int genus = 0, every = 200;
		std::sscanf(chem_watch, "%d", &genus);
		if (const char* colon = std::strchr(chem_watch, ':')) every = std::max(2, std::atoi(colon + 1));
		if (c.genus == genus && tick_number % static_cast<uint32_t>(every) < 2) {
			const auto* room = C2World::room_at(static_cast<float>(c.footx), static_cast<float>(c.footy) - 4);
			fmt::print("C2 CHEM @{} {} at ({}, {}) room {} type {} temp {} action {}:", tick_number, c.moniker, c.footx, c.footy, room ? static_cast<int>(room->id) : -1, room ? static_cast<int>(room->type) : -1, room ? static_cast<int>(room->temperature) : -1, l.action);
			for (size_t i = 1; i < 256; ++i) {
				if (l.body.chemicals[i]) fmt::print(" {}={}", i, l.body.chemicals[i]);
			}
			fmt::print(" | organs");
			for (size_t i = 0; i < l.body.organs.size(); ++i) {
				if (l.body.organs[i].life_byte < 255) fmt::print(" {}:{}", i, l.body.organs[i].life_byte);
			}
			fmt::print("\n");
		}
	}
	l.body.movement = static_cast<uint8_t>(std::min(255, c.muscle_counter));
	c.muscle_counter = 0;
	if (l.body.passes % 2 == 1) {
		excite(l, C2Brain::DECISION, static_cast<size_t>(l.action), 2 * l.importance);
		const bool conscious_now = l.body.brain_step();
		if (conscious_now != l.was_conscious) {
			l.was_conscious = conscious_now;
			fmt::print("INFO [C2Creature] {} {}\n", c.moniker, conscious_now ? "recovers" : "faints");
		}
		if (conscious_now) {
			decide(c, l);
		}
	}
	l.body.pass();
	// Not in the original: Sleepiness goes up by any amount but its reducer takes it down in
	// threes and it doesn't decay, so 1 or 2 can stay for ever, and the shipped sleep script
	// loops until it's 0. A Norn then sleeps through hunger to its death (C2-IMP-011, C2-BUG-030).
	if (c.asleep && l.body.chemicals[7] < 3) {
		l.body.chemicals[7] = 0;
	}
	for (size_t d = 0; d < c.loci.drives.size() && d < l.body.drives.size(); ++d) {
		c.loci.drives[d] = l.body.drives[d]; // for the interface
	}
	// C2-FIX-139: the player is told, and hears, when a creature's life force or energy is critical
	if (C2Fixes::on(C2Fixes::CRITICAL_WARNING) && !c.dead && c.genus <= 3) {
		// the brain's life force (its loss is death, C2-ORGAN-018) or the heart's, below a quarter,
		// or no energy to spend (ATP below 8)
		bool critical = l.body.brain.life_byte < 64 || l.body.chemicals[C2Chemistry::ATP] < 8;
		for (const auto& organ : l.body.organs) {
			critical = critical || (organ.is_heart && organ.life_byte < 64);
		}
		const auto now = g_engine_context.world->tick;
		if (!critical) {
			l.critical_since = 0;
		} else if (l.critical_since == 0 || now - l.critical_since > 3000) {
			// again only after five minutes of it, or after it has recovered
			l.critical_since = now;
			announce(fmt::format("{} is dying! Check its food, health and temperature.", c.history_name == "<UnNamed>" ? std::string("A creature") : c.history_name));
			g_engine_context.sounds->play_uncontrolled_sound("ayee", c.get_bbox());
		}
	}
}

void send_stimulus(Object& from, StimulusReach reach, Creature* writ_to, const Stimulus& stimulus) {
	if (reach == STIM_WRIT) {
		if (writ_to) {
			if (life_of(*writ_to).queue.size() < 39) { // a full queue loses the stimulus (C2-TICK-045)
				life_of(*writ_to).queue.push_back({stimulus, from.uid});
			}
		}
		return;
	}
	const auto box = from.get_bbox();
	for (auto* o : *g_engine_context.objects) {
		auto* c = o->as_creature();
		if (!c || c == &from || c->dead) {
			continue;
		}
		bool reaches = false;
		if (reach == STIM_SHOU) {
			reaches = sees(*c, from, false);
		} else if (reach == STIM_SIGN) {
			reaches = sees(*c, from);
		} else {
			const auto there = c->get_bbox();
			reaches = (there.x < box.right() && box.x < there.right() && there.y < box.bottom() && box.y < there.bottom()) || c->carrier == from.uid;
		}
		if (reaches) {
			if (life_of(*c).queue.size() < 39) { // (C2-TICK-045)
				life_of(*c).queue.push_back({stimulus, from.uid});
			}
		}
	}
}

void numbered_stimulus(Creature& c, int32_t number, Object* cause, int32_t strength) {
	if (number >= 0 && number < 46) {
		auto& l = life_of(c);
		apply(c, l, l.stimuli[static_cast<size_t>(number)], cause, strength);
	}
}

int32_t chemical(const Creature& c, int32_t number) {
	return number >= 0 && number < 256 ? life_of(c).body.chemicals[static_cast<size_t>(number)] : 0;
}

void add_chemical(Creature& c, int32_t number, int32_t amount) {
	if (number > 0) {
		life_of(c).body.add_chemical(number, std::clamp(amount, -255, 255)); // C2-FIX-161: signed, the total held to 0..255
	}
}

int32_t drive(const Creature& c, int32_t number) {
	return number >= 0 && number < 17 ? life_of(c).body.drives[static_cast<size_t>(number)] : 0;
}

int32_t strongest_drive(const Creature& c) {
	const auto& drives = life_of(c).body.drives;
	return static_cast<int32_t>(std::max_element(drives.begin(), drives.end()) - drives.begin());
}

int32_t living_norns() {
	int32_t n = 0;
	for (auto* obj : *g_engine_context.objects) {
		if (auto* other = obj->as_creature(); other && other->family == 4 && other->genus == 1 && !other->dead) {
			n++;
		}
	}
	return n;
}

int32_t norn_limit() {
	return C2Fixes::on(C2Fixes::NORN_LIMIT) ? 16 : std::numeric_limits<int32_t>::max();
}

bool norn_limit_reached() {
	return C2Fixes::on(C2Fixes::NORN_LIMIT) && living_norns() >= norn_limit();
}

void say_to_player(const std::string& text) {
	announce(text);
}

void mate(Creature& c) {
	auto& l = life_of(c);
	auto* attended = g_engine_context.objects->try_get(l.attended);
	auto* female = attended ? attended->as_creature() : nullptr;
	if (female && c.sex == 2 && female->sex == 1 && C2Fixes::on(C2Fixes::FEMALE_KISS) && female->family == c.family && female->genus == c.genus) {
		// her kiss: the same mating with the roles the right way round (C2-FIX-216)
		auto& him = life_of(*female);
		const auto saved = him.attended;
		him.attended = c.uid;
		mate(*female);
		him.attended = saved;
		return;
	}
	// C2-FIX-244: no child with the dead (the pull kiss had no such check); C2-FIX-237, 242: nor
	// above the limit of living Norns
	if (!female || female->dead || female->family != c.family || female->genus != c.genus || female->sex != 2 || norn_limit_reached()) {
		return;
	}
	auto& her = life_of(*female);
	const std::string his_gamete = std::exchange(l.gamete, {});
	const int32_t draw = rand_int32(0, 255);
	std::string child;
	if (!her.gamete.empty() && !his_gamete.empty() && her.baby == 0 && draw < her.body.mating[1]) {
		const C2Genetics::MutationSettings from_mother{her.body.mating[2], her.body.mating[3]};
		const C2Genetics::MutationSettings from_father{l.body.mating[2], l.body.mating[3]};
		child = C2Genetics::make_genome(her.gamete, his_gamete, from_mother, from_father);
		if (!child.empty()) {
			her.baby = moniker_to_integer(child);
		}
	}
	static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
	if (report) {
		fmt::print("C2 MATE @{} {} with {}: his gamete {}, hers {}, draw {} of {}, child {}\n", g_engine_context.world->tick, c.moniker, female->moniker, !his_gamete.empty(), !her.gamete.empty(), draw, her.body.mating[1], child);
	}
}

void involuntary_ended(Creature& c) {
	life_of(c).involuntary = -1;
}

// C2-HEALTH-018: the first creature in sight, one time in five; with none, one time in eleven
// into the room's records
void sneeze(Creature& c) {
	auto& l = life_of(c);
	if (l.body.bacterium.state == 0) {
		return;
	}
	const float x = point_x(c), y = point_y(c);
	for (auto* o : *g_engine_context.objects) {
		auto* other = o->as_creature();
		if (!other || other == &c || !clear_line(x, y, point_x(*other), point_y(*other))) {
			continue;
		}
		auto& target = life_of(*other).body.bacterium;
		if (target.state != 2 && rand_int32(0, 4) == 0) {
			target = C2Chemistry::mutated(l.body.bacterium, rand_int32(0, 100));
			static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
			if (report) {
				fmt::print("C2 INFECTS @{} {} gave {} antigen {}\n", g_engine_context.world->tick, c.moniker, other->moniker, target.antigen);
			}
		}
		return;
	}
	if (rand_int32(0, 10) == 0) {
		if (auto* room = C2World::room_at(x, y)) {
			const auto copy = C2Chemistry::mutated(l.body.bacterium, rand_int32(0, 100));
			std::memmove(room->bacteria.data(), room->bacteria.data() + 8, 99 * 8);
			const std::array<uint8_t, 8> record{copy.state, copy.antigen, copy.clearing, copy.first_sight, copy.toxins[0], copy.toxins[1], copy.toxins[2], copy.toxins[3]};
			std::memcpy(room->bacteria.data() + 99 * 8, record.data(), 8);
		}
	}
}

void injure(Creature& c, int32_t organ, int32_t amount) {
	if (!c.dead) {
		life_of(c).body.injure(organ, amount);
	}
}

void infect(Creature& c) {
	auto& b = life_of(c).body.bacterium;
	b = C2Chemistry::fresh_bacterium();
	b.state = 1;
}

void force_ageing(Creature& c) {
	auto& l = life_of(c);
	if (!c.dead && c.age >= 0 && c.age < 7) {
		l.body.stage_triggers[static_cast<size_t>(c.age)] = 255;
	}
}

void euthanase(Creature& c) {
	life_of(c).body.die = 1;
}

void set_announcer(void (*show)(const std::string&)) {
	s_announce = show;
}

const std::set<uint32_t>& visited_rooms() {
	return s_visited;
}

const C2Chemistry::Body& body(const Creature& c) {
	return life_of(c).body;
}

bool pregnant(const Creature& c) {
	return life_of(c).baby != 0;
}

bool holds_gamete(const Creature& c) {
	return !life_of(c).gamete.empty();
}

C2History::Register& history(Creature& c) {
	return life_of(c).history;
}

std::array<uint8_t, 256> chemicals(const Creature& c) {
	return life_of(c).body.chemicals;
}

void teach_name(Creature& c, const std::string& name) {
	auto& word = life_of(c).words[C2Language::SLOT_ME];
	// C2-FIX-231: the word's text area holds about 24 characters; the full name stays in the register
	word.candidate = word.spoken = name.substr(0, 24);
	word.confidence = 255;
	c.history_name = name;
}

void fire_neuron(Creature& c, int32_t lobe, int32_t cell, int32_t amount) {
	if (lobe >= 0 && cell >= 0) {
		excite(life_of(c), static_cast<size_t>(lobe), static_cast<size_t>(cell), amount);
	}
}

bool can_lift(const Creature& c) {
	const auto* room = C2World::room_at(static_cast<float>(c.footx), static_cast<float>(c.footy) - 4);
	return room && room->type == 2 && !c.dead;
}

bool conscious(const Creature& c) {
	return life_of(c).body.conscious;
}

void set_importance(Creature& c, int32_t importance) {
	life_of(c).importance = std::clamp(importance, 0, 255);
}

void action_done(Creature& c) {
	auto& l = life_of(c);
	if (l.involuntary >= 0) {
		l.involuntary = -1; // only that (C2-ACT-003)
		return;
	}
	if (auto* n = cell(l, C2Brain::DECISION, static_cast<size_t>(l.action))) {
		n->output = n->state = 0;
	}
	l.importance = 0;
	// the action stays current: if it wins the next decision too it isn't started again, so the
	// creature stands until another action wins (C2-ACT-003, C2-IMP-048)
}

void set_latency(Creature& c, int32_t action, int32_t lo, int32_t hi) {
	if (action >= 0 && action < 8) {
		life_of(c).latency[static_cast<size_t>(action)] = static_cast<uint8_t>(rand_int32(lo, std::max(lo, hi)));
	}
}

void set_dreaming(Creature& c, int32_t count) {
	life_of(c).dream = count;
}

void choose_gait(Creature& c) {
	auto& l = life_of(c);
	int32_t gait = 0, level = 0;
	for (size_t i = 0; i < c.gait_animations.size(); ++i) {
		if (!c.gait_animations[i].empty() && l.body.reflexes[8 + i] > level) {
			level = l.body.reflexes[8 + i];
			gait = static_cast<int32_t>(i);
		}
	}
	const auto& text = c.gait_animations[static_cast<size_t>(gait)];
	l.gait.clear();
	for (size_t i = 0; i + 3 <= text.size(); i += 3) {
		l.gait.push_back(std::stoi(text.substr(i, 3)));
	}
	l.gait_index = 0;
}

void stop_walking(Creature& c) {
	life_of(c).gait.clear();
}

bool walking(const Creature& c) {
	return !life_of(c).gait.empty();
}

Object* attended(const Creature& c) {
	return g_engine_context.objects->try_get(life_of(c).attended);
}

float attended_distance(const Creature& c) {
	// as last seen: the remembered place of the attended kind, else where it is now; measured
	// by the world's distance rule (C2-ACT-022, C2-SENSE-040)
	const auto& l = life_of(c);
	auto* it = g_engine_context.objects->try_get(l.attended);
	if (!it) {
		return 0;
	}
	float x = point_x(*it);
	if (l.attended_kind >= 0 && static_cast<size_t>(l.attended_kind) < l.held.size()) {
		const auto& h = l.held[static_cast<size_t>(l.attended_kind)];
		if (h.object == l.attended && h.has_position) {
			x = h.x;
		}
	}
	return std::abs(offset_x(static_cast<float>(c.footx), x));
}

int32_t category(const Object& o) {
	return kind_of(o);
}

const C2Language::Word& word(const Creature& c, size_t slot) {
	static const C2Language::Word none;
	const auto& words = life_of(c).words;
	return slot < words.size() ? words[slot] : none;
}

int32_t baby(const Creature& c) {
	return life_of(c).baby;
}

void set_baby(Creature& c, int32_t moniker) {
	static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
	if (report && moniker == 0 && life_of(c).baby != 0) {
		fmt::print("C2 LAID @{} {} at ({}, {})\n", g_engine_context.world->tick, c.moniker, c.footx, c.footy);
	}
	life_of(c).baby = moniker;
}

bool can_hear(const Creature& c, const Object& speaker) {
	// in reach and a clear line, facing no matter; a creature in a lift can't see out but can
	// hear (C2-LANG-010, C2-SENSE-005)
	return &speaker != &c && in_reach(c, speaker, static_cast<float>(C2World::record(c).range));
}

bool can_see(const Creature& c, const Object& o) {
	return sees(c, o);
}

void lesson(Creature& c, size_t slot, const std::string& word, Object* speaker) {
	auto& l = life_of(c);
	if (c.asleep || c.dead || !l.body.conscious || slot >= l.words.size() || word.empty()) {
		return;
	}
	const bool changed = C2Language::learn(l.words[slot], word);
	const bool hand = speaker && speaker->as_pointer_tool();
	if (hand || changed || rand_int32(0, 5) == 0) {
		c.say(l.words[slot].spoken, 20);
	}
	if (hand && slot >= 16 && slot <= 55) {
		excite(l, C2Brain::SOURCE, slot - 16, 30);
	}
}

namespace {

// C2-FIX-212 (OPT-off): no shipped genome has stimuli 40 to 43, so "yes" and "no" do nothing.
// With the switch on, an empty one gets a Reward (yes) or Punishment (no) the size of the pat's
// and the slap's own, or 32.
void yes_or_no(Creature& c, Life& l, bool yes, bool hand, Object* speaker) {
	const int32_t number = yes ? (hand ? 40 : 41) : (hand ? 42 : 43);
	const auto& own = l.stimuli[static_cast<size_t>(number)];
	if (!C2Fixes::on(C2Fixes::YES_NO_STIMULI) || own.chemicals != std::array<uint8_t, 4>{}) {
		numbered_stimulus(c, number, speaker);
		return;
	}
	constexpr uint8_t REWARD = 57, PUNISHMENT = 58;
	const uint8_t chemical = yes ? REWARD : PUNISHMENT;
	uint8_t amount = 32;
	for (const size_t source : yes ? std::array<size_t, 2>{1, 2} : std::array<size_t, 2>{3, 4}) {
		const auto& model = l.stimuli[source];
		for (size_t i = 0; i < 4; ++i) {
			if (model.chemicals[i] == chemical && model.amounts[i]) {
				amount = model.amounts[i];
			}
		}
	}
	Stimulus made;
	made.chemicals[0] = chemical;
	made.amounts[0] = amount;
	apply(c, l, made, speaker);
}

} // namespace

void hear_sentence(Creature& c, const std::string& text, Object* speaker) {
	auto& l = life_of(c);
	if (c.dead || !speaker) {
		return;
	}
	const bool hand = speaker->as_pointer_tool() != nullptr;
	int32_t noun = -1, verb = -1;
	bool own_name = false, understood = false;
	std::istringstream words(text);
	std::string word;
	while (std::getline(words, word, ' ')) {
		if (word.empty()) {
			continue; // C2-FIX-276: a stray space is not a word
		}
		const int32_t slot = C2Language::find_word(l.words, word);
		if (slot < 0) {
			// an unknown word is offered as a name (C2-LANG-014)
			auto* it = g_engine_context.objects->try_get(l.attended);
			if (it) {
				lesson(c, 16 + static_cast<size_t>(kind_of(*it)), word, speaker);
			} else if (hand) {
				lesson(c, C2Language::SLOT_ME, word, speaker);
			}
			continue;
		}
		understood = true;
		if (slot == C2Language::SLOT_ME) {
			own_name = true;
		} else if (slot >= 17 && slot <= 55) {
			noun = slot - 16;
		} else {
			verb = slot;
		}
	}
	if (noun < 0 && own_name && verb < 0 && !(speaker->attr & 16)) {
		noun = kind_of(*speaker);
	}
	if (auto* it = g_engine_context.objects->try_get(l.attended); it && noun == kind_of(*it)) {
		lesson(c, 16 + static_cast<size_t>(noun), l.words[16 + static_cast<size_t>(noun)].candidate, speaker);
	}
	if (verb == static_cast<int32_t>(C2Language::SLOT_WHY)) {
		say_need(c);
		if (rand_int32(0, 1) == 0) {
			noun = kind_of(*speaker);
		}
	} else if (verb == static_cast<int32_t>(C2Language::SLOT_REST)) {
		noun = 0;
	} else if (verb == static_cast<int32_t>(C2Language::SLOT_YES)) {
		yes_or_no(c, l, true, hand, speaker);
	} else if (verb == static_cast<int32_t>(C2Language::SLOT_NO)) {
		yes_or_no(c, l, false, hand, speaker);
	} else if (verb == static_cast<int32_t>(C2Language::SLOT_WHAT)) {
		describe_action(c, l);
	}
	bool looked = false;
	if (verb == static_cast<int32_t>(C2Language::SLOT_LOOK)) {
		looked = true;
		auto* pointer = g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
		if (auto* found = pointer ? look_where_pointed(c, *pointer) : nullptr) {
			noun = kind_of(*found);
			auto& held = l.held[static_cast<size_t>(noun)];
			held.object = found->uid;
			held.x = point_x(*found);
			held.y = point_y(*found);
			held.has_position = held.in_sight = true;
			excite(l, C2Brain::ATTENTION, static_cast<size_t>(noun), 255);
		} else if (pointer) {
			excite(l, C2Brain::SOURCE, static_cast<size_t>(kind_of(*pointer)), 30);
		}
	}
	numbered_stimulus(c, understood ? (hand ? 10 : 11) : 9, speaker);
	const int32_t strength = looked || speaker->uid == l.attended || own_name ? 255 : 180;
	const auto attended_kind = l.attended_kind;
	if (noun >= 0 && l.held[static_cast<size_t>(noun)].has_position) {
		excite(l, C2Brain::NOUN, static_cast<size_t>(noun), strength * l.words[16 + static_cast<size_t>(noun)].confidence / 256);
	}
	if (verb >= 0 && verb <= 15) {
		const int32_t power = strength * l.words[static_cast<size_t>(verb)].confidence / 256;
		if (noun >= 0 && noun != attended_kind) {
			// waits for attention to arrive (C2-SENSE-032)
			l.waiting_verb = verb;
			l.waiting_power = power;
			l.waiting_kind = noun;
			l.waiting_passes = 5;
		} else {
			excite(l, C2Brain::VERB, static_cast<size_t>(verb), power);
		}
	}
}

void say_need(Creature& c) {
	auto& l = life_of(c);
	if (can_speak(c, l)) {
		const auto sentence = C2Language::need_sentence(l.words, l.body.drives);
		if (sentence.find_first_not_of(' ') != std::string::npos) {
			c.say(sentence, 20);
		}
	}
}

void say_word(Creature& c, size_t slot) {
	auto& l = life_of(c);
	if (!can_speak(c, l) || slot >= l.words.size() || l.words[slot].spoken.empty()) {
		return;
	}
	c.say(l.words[slot].spoken, -1); // as long as its voice
	for (auto* o : *g_engine_context.objects) {
		if (auto* other = o->as_creature(); other && other != &c && !other->dead && can_hear(*other, c)) {
			hear_sentence(*other, l.words[slot].candidate, &c);
		}
	}
}

void say_text(Creature& c, const std::string& text) {
	if (can_speak(c, life_of(c)) && !text.empty()) {
		c.say(text, -1);
	}
}

// the teach-all-words power-up, menu command 32777, also issued by the Stone of Knowledge
// (C2-LANG-044, C2-EGG-044, 045): every word at confidence 255; an unnamed creature gets a random
// first name, a named one 8 steps of dreaming (its pending instincts, the verb meanings, at once);
// a creature still at stage 0 is raised to stage 1.
void teach_everything(Creature& c) {
	auto& l = life_of(c);
	C2Language::teach_all(l.words);
	if (c.history_name == "<UnNamed>" || c.history_name.empty()) {
		static const char* MALE[15] = {"Steve", "Dr.Pete", "Chilvers", "Mark", "Pete", "Gary", "Ben", "Sean", "Dylan", "Toby", "Keith", "Robin", "Kiwi Ben", "John", "Robert"};
		static const char* FEMALE[2] = {"Alima", "Sigh!"};
		const std::string name = c.sex == 2 ? FEMALE[rand_int32(0, 1)] : MALE[rand_int32(0, 14)];
		C2History::name(c, name); // the register and the name word (C2-HIST-029)
	} else {
		l.dream = 8;
	}
	if (c.age == 0 && !c.dead) {
		next_stage(c, l);
	}
}

// testing: shows a body came back exactly as it went
uint32_t body_digest(const Life& l) {
	C2Save::Writer w;
	l.body.save(w);
	uint32_t hash = 2166136261u;
	for (const uint8_t byte : w.bytes) {
		hash = (hash ^ byte) * 16777619u;
	}
	return hash;
}

constexpr uint32_t SAVE_MAGIC = 0x52433243; // "C2CR"
constexpr uint32_t SAVE_VERSION = 5; // 2: the bacterium; 3: the register and the Norns-alive counter; 4: visited rooms; 5: genome copies

template <typename Bytes, typename Life_>
void each_life_value(Bytes& b, Life_& l) {
	b.pod(l.memory);
	b.pod(l.importance);
	b.pod(l.dream);
	b.pod(l.latency);
	b.pod(l.stimuli);
	b.pod(l.was_conscious);
	b.pod(l.fall_speed);
	b.pod(l.baby);
	b.pod(l.peak_sex_drive);
	b.pod(l.visit_parity);
	b.pod(l.edge_distance);
	b.text(l.gamete);
	for (auto& word : l.words) {
		b.text(word.candidate);
		b.text(word.spoken);
		b.pod(word.confidence);
	}
}

std::vector<uint8_t> save_bytes() {
	C2Save::Writer file;
	file.pod(SAVE_MAGIC);
	file.pod(SAVE_VERSION);
	std::vector<std::vector<uint8_t>> records;
	for (auto* obj : *g_engine_context.objects) {
		auto* c = obj->as_creature();
		if (!c || c->dead) {
			continue;
		}
		auto& l = life_of(*c);
		C2Save::Writer w;
		w.text(c->moniker);
		// C2-FIX-174: a copy of her genome file, and of her unborn child's, kept with her
		w.list(C2Genetics::read_file(c->moniker));
		const std::string unborn = l.baby ? moniker_from_integer(l.baby) : std::string();
		w.text(unborn);
		w.list(unborn.empty() ? std::vector<uint8_t>() : C2Genetics::read_file(unborn));
		w.text(c->history_name);
		w.pod(c->sex);
		w.pod(c->age);
		w.pod(c->age_ticks);
		w.pod(c->direction);
		w.pod(c->footx);
		w.pod(c->footy);
		w.pod(c->pose_number);
		l.body.save(w);
		each_life_value(w, l);
		w.pod(static_cast<uint32_t>(l.instincts.size()));
		for (const auto& instinct : l.instincts) {
			w.pod(instinct);
		}
		w.pod(l.body.bacterium);
		w.list(C2History::file_bytes(l.history));
		records.push_back(std::move(w.bytes));
		static const bool report = std::getenv("OPENC2_SCRIPT_REPORT") != nullptr;
		if (report) {
			fmt::print("C2 KEPT {} genus {} stage {} baby {} digest {:08x}\n", c->moniker, c->genus, c->age, l.baby, body_digest(l));
		}
	}
	file.pod(static_cast<uint32_t>(records.size()));
	file.pod(C2History::tally(C2History::ALIVE));
	file.list(std::vector<uint32_t>(s_visited.begin(), s_visited.end()));
	for (const auto& record : records) {
		file.list(record);
	}
	// C2-FIX-174, 286: the genome of each egg in the world, which hatches into a creature whose
	// file the Genetics folder might not have
	std::vector<std::pair<std::string, std::vector<uint8_t>>> eggs;
	for (auto* obj : *g_engine_context.objects) {
		if (obj->family == 2 && obj->genus == 5 && obj->obv0 != 0) {
			const auto moniker = moniker_from_integer(obj->obv0);
			auto bytes = moniker.size() == 4 ? C2Genetics::read_file(moniker) : std::vector<uint8_t>();
			if (!bytes.empty()) {
				eggs.emplace_back(moniker, std::move(bytes));
			}
		}
	}
	file.pod(static_cast<uint32_t>(eggs.size()));
	for (const auto& [moniker, bytes] : eggs) {
		file.text(moniker);
		file.list(bytes);
	}
	return std::move(file.bytes);
}

void load_bytes(const std::vector<uint8_t>& bytes) {
	if (bytes.empty()) {
		return;
	}
	C2Save::Reader file(bytes.data(), bytes.size());
	uint32_t magic = 0, version = 0, count = 0;
	file.pod(magic);
	file.pod(version);
	if (magic != SAVE_MAGIC || version < 1 || version > SAVE_VERSION) {
		fmt::print("WARN [C2Creature] the creatures file isn't one this engine knows\n");
		return;
	}
	file.pod(count);
	if (version >= 3) {
		int32_t alive = 0;
		file.pod(alive);
		C2History::count(C2History::ALIVE, alive - C2History::tally(C2History::ALIVE));
	}
	if (version >= 4) {
		std::vector<uint32_t> rooms;
		file.list(rooms);
		s_visited = {rooms.begin(), rooms.end()};
	}
	std::set<std::string> living; // C2-FIX-229
	for (uint32_t i = 0; i < count; ++i) {
		std::vector<uint8_t> record;
		file.list(record);
		std::string moniker = "?";
		try {
			C2Save::Reader r(record.data(), record.size());
			r.text(moniker);
			if (version >= 5) {
				// C2-FIX-174, 286: a genome file that's gone from the Genetics folder comes back
				std::vector<uint8_t> genome_copy, unborn_copy;
				std::string unborn;
				r.list(genome_copy);
				r.text(unborn);
				r.list(unborn_copy);
				if (C2Genetics::restore_file(moniker, genome_copy)) {
					fmt::print("INFO [C2Creature] the genome file {}.gen was missing; put back from the world's copy\n", moniker);
				}
				if (!unborn.empty() && C2Genetics::restore_file(unborn, unborn_copy)) {
					fmt::print("INFO [C2Creature] the unborn child's genome file {}.gen was missing; put back\n", unborn);
				}
			}
			std::string name;
			r.text(name);
			uint8_t sex = 0, age = 0, direction = 0;
			uint32_t age_ticks = 0;
			int32_t x = 0, y = 0;
			decltype(Creature::pose_number) pose{};
			r.pod(sex);
			r.pod(age);
			r.pod(age_ticks);
			r.pod(direction);
			r.pod(x);
			r.pod(y);
			r.pod(pose);
			auto* c = g_engine_context.objects->try_get(make(moniker, sex))->as_creature();
			auto& l = life_of(*c);
			l.body.restore(r);
			each_life_value(r, l);
			uint32_t instincts = 0;
			r.pod(instincts);
			l.instincts.clear();
			for (uint32_t n = 0; n < instincts; ++n) {
				Instinct instinct;
				r.pod(instinct);
				l.instincts.push_back(instinct);
			}
			if (version >= 2) {
				r.pod(l.body.bacterium);
			}
			if (version >= 3) {
				std::vector<uint8_t> reg;
				r.list(reg);
				l.history = C2History::parse(reg);
				c->history_name = l.history.name;
			}
			const auto genome = load(moniker);
			// the stages' poses, gaits and stimuli; the instincts still waiting were saved with
			// the creature, so the ones it already used aren't queued again
			const auto waiting = l.instincts;
			while (c->age < age) {
				c->age++;
				read_motion(*c, genome);
			}
			l.instincts = waiting;
			c->history_name = name;
			c->age_ticks = age_ticks;
			c->direction = direction;
			build_body(*c, read_looks(genome, sex));
			c->move_ground_to(static_cast<float>(x), static_cast<float>(y));
			if (pose >= 0 && !c->poses[static_cast<size_t>(pose)].empty()) {
				c->set_pose_number(pose);
			}
			fmt::print("INFO [C2Creature] {} back: stage {}, baby {}, gamete {}, digest {:08x}\n", moniker, c->age, l.baby, !l.gamete.empty(), body_digest(l));
		} catch (const std::exception& e) {
			fmt::print("WARN [C2Creature] couldn't bring back {}: {}\n", moniker, e.what());
			living.insert(moniker); // lost, not killed: its record stays as it is
		}
	}
	if (version >= 5) {
		try {
			uint32_t eggs = 0;
			file.pod(eggs);
			for (uint32_t i = 0; i < eggs; ++i) {
				std::string egg_moniker;
				std::vector<uint8_t> bytes;
				file.text(egg_moniker);
				file.list(bytes);
				if (C2Genetics::restore_file(egg_moniker, bytes)) {
					fmt::print("INFO [C2Creature] an egg's genome file {}.gen was missing; put back\n", egg_moniker);
				}
			}
		} catch (const std::exception& e) {
			fmt::print("WARN [C2Creature] the egg genomes: {}\n", e.what());
		}
	}
	// C2-FIX-229: a register still saying alive for a creature that isn't here was killed
	// by a script in an older run: it's corrected to dead
	for (auto* obj : *g_engine_context.objects) {
		if (auto* c = obj->as_creature()) {
			living.insert(c->moniker);
		}
	}
	if (const auto corrected = C2History::correct_killed(living)) {
		fmt::print("INFO [C2Creature] {} killed creature(s) marked dead in the records\n", corrected);
	}
}

void forget_gone() {
	std::erase_if(s_lives, [](const auto& entry) {
		if (g_engine_context.objects->try_get(entry.second->self)) {
			return false;
		}
		g_engine_context.images->forget(entry.second->moniker); // a creature's own pictures are large
		return true;
	});
}

void world_changed() {
	for (auto& [uid, life] : s_lives) {
		g_engine_context.images->forget(life->moniker);
	}
	s_lives.clear();
	s_visited.clear();
}

void load_text(const std::string& text) {
	std::istringstream lines(text);
	std::string moniker;
	int32_t sex = 0, age = 0, x = 0, y = 0, pose = 0;
	while (lines >> moniker >> sex >> age >> x >> y >> pose) {
		try {
			auto* c = g_engine_context.objects->try_get(make(moniker, sex))->as_creature();
			const auto genome = load(moniker);
			while (c->age < age) {
				c->age++;
				read_motion(*c, genome);
			}
			build_body(*c, read_looks(genome, sex));
			c->move_ground_to(static_cast<float>(x), static_cast<float>(y));
			if (!c->poses[static_cast<size_t>(pose)].empty()) {
				c->set_pose_number(pose);
			}
		} catch (const std::exception& e) {
			fmt::print("WARN [C2Creature] couldn't bring back {}: {}\n", moniker, e.what());
		}
	}
}

namespace {

// The header of a sprite file: how many pictures, and the size of each (the file's own
// layout, as the world file's gallery records name it, C2-SFC-031)
C2Export::Gallery gallery_of(const std::string& name) {
	C2Export::Gallery g;
	g.name = name;
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, name + ".s16");
	if (path.empty()) {
		return g;
	}
	try {
		FileReader in(path);
		const auto head = [&](size_t n) {
			uint8_t b[8];
			in.read(b, n);
			uint32_t v = 0;
			for (size_t i = 0; i < n; ++i) {
				v |= static_cast<uint32_t>(b[i]) << (8 * i);
			}
			return v;
		};
		head(4); // the pixel format
		const uint32_t count = head(2);
		for (uint32_t i = 0; i < count && i < 4096; ++i) {
			C2Export::Gallery::Frame f;
			f.offset = head(4);
			f.width = head(2);
			f.height = head(2);
			g.frames.push_back(f);
		}
	} catch (const std::exception&) {
		g.frames.clear();
	}
	return g;
}

C2Export::Part part_of(const DullPart& dull, const std::string& name) {
	C2Export::Part p;
	p.gallery = gallery_of(name);
	p.frame = static_cast<uint8_t>(std::max(0, dull.pose()));
	p.z = dull.z_order();
	p.x = static_cast<uint32_t>(static_cast<int32_t>(std::lround(dull.x())));
	p.y = static_cast<uint32_t>(static_cast<int32_t>(std::lround(dull.y())));
	if (dull.has_animation()) {
		p.animated = true;
		p.animation_position = dull.animation_frame();
		const auto& text = dull.animation_string();
		std::memcpy(p.animation.data(), text.data(), std::min<size_t>(text.size(), 98));
	}
	return p;
}

} // namespace

void snapshot(const Creature& c, C2Export::Image& im) {
	auto& l = life_of(c);
	const auto& rec = C2World::record(c);
	auto& o = im.object;
	o.genus = c.genus;
	o.family = c.family;
	o.species = c.species;
	o.attr = c.attr;
	const auto box = c.get_bbox();
	o.bounds = {static_cast<int32_t>(box.x), static_cast<int32_t>(box.y), static_cast<int32_t>(box.x + box.width), static_cast<int32_t>(box.y + box.height)};
	o.active = c.actv;
	o.tick_rate = static_cast<uint32_t>(std::max(0, c.tick_value));
	o.tick_counter = static_cast<uint32_t>(std::max(0, c.timer_countdown));
	o.vars = rec.vars;
	o.size = rec.size;
	o.range = rec.range;
	o.gravity = rec.gravity;
	o.restitution = rec.restitution;
	o.air_resistance = rec.air_resistance;
	o.threat = rec.threat;
	o.velocity_x = o.velocity_y = 0;

	const auto& names = c.sprite_parts;
	const auto name = [&](size_t i) { return i < names.size() ? names[i] : std::string(); };
	if (c.body) {
		im.body = part_of(*c.body, name(1));
		im.body.extra.clear();
		for (size_t p = 0; p < 6; ++p) {
			for (size_t frame = 0; frame < 10; ++frame) {
				im.body.extra.push_back(static_cast<uint8_t>(c.body->body_data[p][frame].x));
				im.body.extra.push_back(static_cast<uint8_t>(c.body->body_data[p][frame].y));
			}
		}
	}
	im.own_gallery = im.body.gallery;
	const std::array<const Limb*, 6> roots{c.head.get(), c.left_thigh.get(), c.right_thigh.get(), c.left_arm.get(), c.right_arm.get(), c.tail.get()};
	const std::array<size_t, 6> first{0, 2, 5, 8, 10, 12};
	for (size_t r = 0; r < 6; ++r) {
		size_t i = first[r];
		for (const Limb* limb = roots[r]; limb; limb = limb->next_limb.get(), ++i) {
			auto part = part_of(*limb, name(i));
			for (const auto& d : limb->limb_data) {
				part.extra.insert(part.extra.end(), {d.startx, d.starty, d.endx, d.endy});
			}
			im.limbs[r].push_back(std::move(part));
		}
	}

	im.poses = c.poses;
	im.gaits = c.gait_animations;
	im.positions = {static_cast<uint32_t>(c.footx), static_cast<uint32_t>(c.footy), static_cast<uint32_t>(c.footx), static_cast<uint32_t>(c.footy)};
	im.words = l.words;
	for (size_t k = 0; k < 40; ++k) {
		const auto& h = l.held[k];
		im.seen[k] = h.has_position ? std::array<int32_t, 2>{static_cast<int32_t>(h.x), static_cast<int32_t>(h.y)} : std::array<int32_t, 2>{-1, -1};
	}
	for (size_t i = 0; i < 46; ++i) {
		const auto& s = l.stimuli[i];
		im.stimuli[i].head = {s.significance, s.input, s.intensity, s.flags};
		for (size_t n = 0; n < 4; ++n) {
			im.stimuli[i].pairs[n * 2] = s.chemicals[n];
			im.stimuli[i].pairs[n * 2 + 1] = s.amounts[n];
		}
	}
	im.body_state = l.body;
	im.pregnant_by = static_cast<uint32_t>(l.baby);
	im.instincts.clear();
	for (const auto& in : l.instincts) {
		std::array<uint32_t, 10> raw{};
		for (size_t i = 0; i < 6; ++i) {
			raw[i] = in.pairs[i];
		}
		raw[6] = in.action;
		raw[7] = in.punishing ? 1 : 0;
		raw[8] = in.level;
		im.instincts.push_back(raw);
	}
	for (size_t k = 0; k < 40; ++k) {
		for (size_t d = 0; d < 17; ++d) {
			im.weights[k][d] = l.memory[k][d];
		}
	}
	for (size_t i = 0; i < 81; ++i) {
		im.voice_tables[i] = c.voices_lookup[i / 3][i % 3];
	}
	for (size_t i = 0; i < 32; ++i) {
		im.voice_syllables[i] = {c.voices[i].name, c.voices[i].delay_ticks};
	}

	auto& reg = im.reg;
	reg.moniker = c.moniker;
	reg.name = c.history_name;
	reg.mother = c.mother;
	reg.father = c.father;
	reg.sex = c.sex;
	reg.genus = c.genus <= 3 ? c.genus : 0;
	reg.stage = c.age;
}

Creature* revive(const C2Export::Image& im, float x, float y) {
	const std::string moniker = im.reg.moniker;
	const auto genome = load(moniker);
	if (genome.empty()) {
		throw Exception(fmt::format("The creature {} has no genome", moniker));
	}
	const int32_t sex = im.reg.sex == 1 || im.reg.sex == 2 ? static_cast<int32_t>(im.reg.sex) : (im.genomes.empty() ? 0 : static_cast<int32_t>(im.genomes[0].sex));
	auto* c = g_engine_context.objects->try_get(make(moniker, sex))->as_creature();
	auto& l = life_of(*c);
	const uint32_t stage = std::min<uint32_t>(im.reg.stage, 6);

	// the reactions' rates aren't in the file's records: they're the genome's (C2-CREA-022)
	C2Chemistry::Body reference = l.body;
	for (uint32_t s = 1; s <= stage; ++s) {
		reference.express(genome, sex, static_cast<int32_t>(s));
	}
	auto organ_of_gene = l.body.organ_of_gene;
	l.body = im.body_state;
	l.body.organ_of_gene = organ_of_gene;
	for (size_t i = 0; i < l.body.organs.size() && i < reference.organs.size(); ++i) {
		for (auto& r : l.body.organs[i].reactions) {
			for (const auto& known : reference.organs[i].reactions) {
				if (known.quantity_a == r.quantity_a && known.a == r.a && known.quantity_b == r.quantity_b && known.b == r.b && known.quantity_c == r.quantity_c && known.c == r.c && known.quantity_d == r.quantity_d && known.d == r.d) {
					r.rate = known.rate;
					break;
				}
			}
		}
	}
	l.body.senses[0] = 255;

	l.words = im.words;
	for (size_t k = 0; k < 40; ++k) {
		auto& h = l.held[k];
		h = Held{};
		if (im.seen[k][0] != -1 || im.seen[k][1] != -1) {
			h.x = static_cast<float>(im.seen[k][0]);
			h.y = static_cast<float>(im.seen[k][1]);
			h.has_position = true;
		}
	}
	for (size_t i = 0; i < 46; ++i) {
		auto& s = l.stimuli[i];
		const auto& e = im.stimuli[i];
		s.significance = e.head[0];
		s.input = e.head[1];
		s.intensity = e.head[2];
		s.flags = e.head[3];
		for (size_t n = 0; n < 4; ++n) {
			s.chemicals[n] = e.pairs[n * 2];
			s.amounts[n] = e.pairs[n * 2 + 1];
		}
	}
	l.instincts.clear();
	for (const auto& raw : im.instincts) {
		Instinct in{};
		for (size_t i = 0; i < 6; ++i) {
			in.pairs[i] = static_cast<uint8_t>(raw[i]);
		}
		in.action = static_cast<uint8_t>(raw[6]);
		in.punishing = raw[7] != 0;
		in.level = static_cast<uint8_t>(raw[8]);
		l.instincts.push_back(in);
	}
	for (size_t k = 0; k < 40; ++k) {
		for (size_t d = 0; d < 17; ++d) {
			l.memory[k][d] = static_cast<uint8_t>(im.weights[k][d]);
		}
	}
	l.baby = static_cast<int32_t>(im.pregnant_by);
	l.gamete.clear();
	l.queue.clear();

	auto& rec = C2World::record(*c);
	rec.vars = im.object.vars;
	rec.size = im.object.size;
	rec.range = im.object.range;
	rec.gravity = im.object.gravity;
	rec.restitution = im.object.restitution;
	rec.air_resistance = im.object.air_resistance;
	rec.threat = im.object.threat;
	rec.contact = -1;

	// the imported waiting instincts stand; the stages' own aren't queued again
	const auto waiting = l.instincts;
	while (c->age < stage) {
		c->age++;
		read_motion(*c, genome);
	}
	l.instincts = waiting;
	c->history_name = im.reg.name;
	c->age_ticks = 0;
	build_body(*c, read_looks(genome, sex));
	c->movement_status = MOVEMENT_AUTONOMOUS;
	c->move_ground_to(x, y);
	c->land();
	c->set_pose_number(0);
	return c;
}

} // namespace C2Creatures

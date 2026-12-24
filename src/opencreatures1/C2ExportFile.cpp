#include "C2Export.h"

#include "common/Exception.h"

#include <algorithm>
#include <cstring>
#include <map>

// The file half of the export: Image to bytes and back, in the object-archive form of
// Clean Specs/Creatures 2/03-PERSISTENCE.md C2-SFC-010 to C2-SFC-014. One function lists the
// record's fields and runs both ways, so what's written is what's read.

namespace C2Export {

const char* const UNABLE_TO_IMPORT = "This Norn can't be imported here. A Norn from the first Creatures game has to be converted with the Norn Converter first.";

uint32_t pack_moniker(const std::string& m) {
	uint32_t v = 0;
	for (size_t i = 0; i < 4 && i < m.size(); ++i) {
		v |= static_cast<uint32_t>(static_cast<uint8_t>(m[i])) << (8 * i);
	}
	return v;
}

std::string unpack_moniker(uint32_t v) {
	if (!v) {
		return {};
	}
	std::string m;
	for (size_t i = 0; i < 4; ++i) {
		m += static_cast<char>(v >> (8 * i) & 0xff);
	}
	return m;
}

namespace {

[[noreturn]] void bad(const char* why) {
	(void)why; // every failure gives the same message (C2-EXP-021)
	throw Exception(UNABLE_TO_IMPORT);
}

constexpr uint32_t CREATURE_INDEX = 2; // the Creature class is item 1, her record item 2

// ---------------------------------------------------------------------------------------------
// The archive, written
struct Out {
	static constexpr bool READING = false;
	std::vector<uint8_t> bytes;
	uint32_t index = 0;
	std::map<std::string, uint32_t> classes;
	std::map<std::string, bool> galleries_seen;
	std::map<std::string, uint32_t> galleries;

	void u8(uint8_t& v) { bytes.push_back(v); }
	void u16(uint16_t& v) { put(v, 2); }
	void u32(uint32_t& v) { put(v, 4); }
	void s32(int32_t& v) { put(static_cast<uint32_t>(v), 4); }
	void f32(float& v) {
		uint32_t bits;
		std::memcpy(&bits, &v, 4);
		put(bits, 4);
	}
	void put(uint32_t v, int n) {
		for (int i = 0; i < n; ++i) {
			bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}
	}
	void raw(uint8_t* p, size_t n) { bytes.insert(bytes.end(), p, p + n); }
	void zeros(size_t n) { bytes.insert(bytes.end(), n, 0); }
	void str(std::string& s) { str_out(s); }
	void str_out(const std::string& s) {
		if (s.size() < 255) {
			bytes.push_back(static_cast<uint8_t>(s.size()));
		} else if (s.size() < 65535) {
			bytes.push_back(0xff);
			put(static_cast<uint32_t>(s.size()), 2);
		} else {
			bytes.insert(bytes.end(), 3, 0xff);
			put(static_cast<uint32_t>(s.size()), 4);
		}
		bytes.insert(bytes.end(), s.begin(), s.end());
	}
	void skip_strings(size_t n) { zeros(n); } // empty strings
	void count16(size_t& n) {
		if (n < 0xffff) {
			put(static_cast<uint32_t>(n), 2);
		} else {
			put(0xffff, 2);
			put(static_cast<uint32_t>(n), 4);
		}
	}
	template <typename V>
	void list32(V& v) {
		put(static_cast<uint32_t>(v.size()), 4);
	}
	void room_pointer() { put(0, 2); }

	bool object(const char* cls, uint16_t schema, bool present) {
		if (!present) {
			put(0, 2);
			return false;
		}
		auto it = classes.find(cls);
		if (it == classes.end()) {
			put(0xffff, 2);
			put(schema, 2);
			put(static_cast<uint32_t>(std::strlen(cls)), 2);
			bytes.insert(bytes.end(), cls, cls + std::strlen(cls));
			classes[cls] = ++index;
		} else if (it->second < 0x7fff) {
			put(0x8000 + it->second, 2);
		} else {
			put(0x7fff, 2);
			put(0x80000000u + it->second, 4);
		}
		++index;
		return true;
	}
	void back_reference(uint32_t n) {
		if (n < 0x7fff) {
			put(n, 2);
		} else {
			put(0x7fff, 2);
			put(n, 4);
		}
	}
	// a gallery, shared by every object that uses the same file (C2-SFC-031)
	template <typename F>
	void gallery(Gallery& g, F fields) {
		auto it = galleries.find(g.name);
		if (it != galleries.end()) {
			back_reference(it->second);
			return;
		}
		object("CGallery", 2, true);
		galleries[g.name] = index;
		fields(*this, g);
	}
};

// ---------------------------------------------------------------------------------------------
// The archive, read
struct In {
	static constexpr bool READING = true;
	const std::vector<uint8_t>& data;
	size_t at = 0;
	uint32_t index = 0;
	std::map<uint32_t, std::string> class_names;
	std::map<std::string, uint32_t> class_numbers;
	std::map<uint32_t, Gallery> galleries;

	explicit In(const std::vector<uint8_t>& d)
		: data(d) {}

	uint32_t get(int n) {
		if (static_cast<size_t>(n) > data.size() - at) {
			bad("cut short");
		}
		uint32_t v = 0;
		for (int i = 0; i < n; ++i) {
			v |= static_cast<uint32_t>(data[at + static_cast<size_t>(i)]) << (8 * i);
		}
		at += static_cast<size_t>(n);
		return v;
	}
	void u8(uint8_t& v) { v = static_cast<uint8_t>(get(1)); }
	void u16(uint16_t& v) { v = static_cast<uint16_t>(get(2)); }
	void u32(uint32_t& v) { v = get(4); }
	void s32(int32_t& v) { v = static_cast<int32_t>(get(4)); }
	void f32(float& v) {
		const uint32_t bits = get(4);
		std::memcpy(&v, &bits, 4);
	}
	void raw(uint8_t* p, size_t n) {
		if (n > data.size() - at) {
			bad("cut short");
		}
		std::memcpy(p, data.data() + at, n);
		at += n;
	}
	void zeros(size_t n) {
		if (n > data.size() - at) {
			bad("cut short");
		}
		at += n;
	}
	void str(std::string& s) {
		size_t n = get(1);
		if (n == 0xff) {
			n = get(2);
			if (n == 0xffff) {
				n = get(4);
			}
		}
		if (n > data.size() - at) {
			bad("cut short");
		}
		s.assign(reinterpret_cast<const char*>(data.data() + at), n);
		at += n;
	}
	void skip_strings(size_t n) {
		std::string s;
		for (size_t i = 0; i < n; ++i) {
			str(s);
		}
	}
	void count16(size_t& n) {
		n = get(2);
		if (n == 0xffff) {
			n = get(4);
		}
	}
	template <typename V>
	void list32(V& v) {
		const size_t n = get(4);
		if (n > data.size() - at) { // no item is under a byte
			bad("count");
		}
		v.resize(n);
	}
	void room_pointer() {
		const uint32_t t = get(2);
		if (t == 0xffff || (t & 0x8000)) {
			bad("a room object");
		}
		if (t == 0x7fff) {
			get(4);
		}
	}

	bool object(const char* cls, uint16_t schema, bool) {
		const uint32_t t = get(2);
		if (t == 0) {
			return false;
		}
		std::string name;
		if (t == 0xffff) {
			const uint32_t s = get(2), len = get(2);
			if (len > 64 || len > data.size() - at) {
				bad("class name");
			}
			name.assign(reinterpret_cast<const char*>(data.data() + at), len);
			at += len;
			if (name != cls || s != schema) {
				bad("class");
			}
			class_names[++index] = name;
			class_numbers[name] = index;
		} else {
			uint32_t k;
			if (t == 0x7fff) {
				const uint32_t v = get(4);
				if (!(v & 0x80000000u)) {
					bad("a reference where an object belongs");
				}
				k = v & 0x7fffffffu;
			} else if (t & 0x8000) {
				k = t & 0x7fffu;
			} else {
				bad("a reference where an object belongs");
			}
			auto it = class_names.find(k);
			if (it == class_names.end() || it->second != cls) {
				bad("class");
			}
		}
		++index;
		return true;
	}
	void back_reference(uint32_t) {
		const uint32_t t = get(2);
		if (t == 0 || t == 0xffff || (t & 0x8000)) {
			bad("the creature reference");
		}
		if (t == 0x7fff) {
			get(4);
		}
	}
	template <typename F>
	void gallery(Gallery& g, F fields) {
		const size_t start = at;
		const uint32_t t = get(2);
		if (t == 0) {
			bad("no gallery");
		}
		if (t != 0xffff && !(t & 0x8000)) { // a gallery already read
			uint32_t n = t;
			if (t == 0x7fff) {
				n = get(4);
			}
			auto it = galleries.find(n);
			if (it == galleries.end()) {
				bad("gallery reference");
			}
			g = it->second;
			return;
		}
		at = start;
		object("CGallery", 2, true);
		fields(*this, g);
		galleries[index] = g;
	}
};

// ---------------------------------------------------------------------------------------------
// Records

template <typename Ar>
void gallery_fields(Ar& ar, Gallery& g) {
	ar.list32(g.frames);
	std::array<uint8_t, 4> name{' ', ' ', ' ', ' '};
	if (!Ar::READING) {
		std::memcpy(name.data(), g.name.data(), std::min<size_t>(4, g.name.size()));
	}
	ar.raw(name.data(), 4);
	if (Ar::READING) {
		g.name.assign(reinterpret_cast<const char*>(name.data()), 4);
		while (!g.name.empty() && (g.name.back() == ' ' || g.name.back() == 0)) {
			g.name.pop_back();
		}
	}
	ar.u32(g.first_image);
	ar.u32(g.reserved);
	for (auto& f : g.frames) {
		ar.zeros(3);
		ar.u32(f.width);
		ar.u32(f.height);
		ar.u32(f.offset);
	}
}

template <typename Ar>
void gallery_pointer(Ar& ar, Gallery& g) {
	ar.gallery(g, [](Ar& a, Gallery& gal) { gallery_fields(a, gal); });
}

template <typename Ar>
void object_record(Ar& ar, ObjectRecord& o, Gallery& gallery) {
	uint16_t zero16 = 0;
	ar.u8(o.genus);
	ar.u8(o.family);
	ar.u16(zero16);
	ar.u16(o.species);
	ar.u32(o.number);
	ar.u8(o.kind);
	ar.u32(o.attr);
	for (auto& b : o.bounds) {
		ar.s32(b);
	}
	ar.object("", 0, false); // pointer A: null (written); read below
	ar.u8(o.active);
	gallery_pointer(ar, gallery);
	ar.u32(o.tick_rate);
	ar.u32(o.tick_counter);
	ar.object("", 0, false); // pointer B
	ar.raw(o.sound.data(), 4);
	for (auto& v : o.vars) {
		ar.s32(v);
	}
	ar.u8(o.size);
	ar.u32(o.range);
	ar.s32(o.contact);
	ar.u32(o.gravity);
	ar.s32(o.velocity_x);
	ar.s32(o.velocity_y);
	ar.u32(o.restitution);
	ar.u32(o.air_resistance);
	ar.room_pointer();
	ar.u32(o.room_number);
	ar.u8(o.threat);
	ar.u8(o.flags);
	uint32_t scripts = 0;
	ar.u32(scripts);
	for (uint32_t i = 0; i < scripts; ++i) { // only a file from elsewhere has any
		uint8_t b8;
		uint16_t b16;
		std::string text;
		ar.u8(b8);
		ar.u8(b8);
		ar.u16(b16);
		ar.u16(b16);
		ar.str(text);
	}
}

template <typename Ar>
void part_fields(Ar& ar, Part& p, size_t extra) {
	gallery_pointer(ar, p.gallery);
	ar.u8(p.frame);
	ar.u8(p.base);
	ar.s32(p.z);
	ar.u32(p.x);
	ar.u32(p.y);
	uint8_t animated = p.animated ? 1 : 0;
	ar.u8(animated);
	p.animated = animated == 1;
	if (animated == 1) {
		ar.u8(p.animation_position);
		ar.raw(p.animation.data(), p.animation.size());
	}
	ar.u32(p.angle);
	ar.u32(p.view);
	p.extra.resize(extra);
	ar.raw(p.extra.data(), extra);
}

template <typename Ar>
void limb_chain(Ar& ar, std::vector<Part>& chain) {
	for (size_t i = 0;; ++i) {
		if (!ar.object("Limb", 1, i < chain.size())) {
			break;
		}
		if (Ar::READING) {
			if (i >= 16) {
				bad("limb chain");
			}
			chain.emplace_back();
		}
		part_fields(ar, chain[i], 40);
	}
}

template <typename Ar>
void organ_fields(Ar& ar, C2Chemistry::Organ& o, uint32_t kind) {
	using namespace C2Chemistry;
	uint32_t k = kind, cost = static_cast<uint32_t>(o.cost), paid = o.paid, heart = o.is_heart;
	ar.u32(k);
	ar.u8(o.clock_rate);
	ar.u8(o.clock_count);
	ar.u32(o.work_count);
	ar.u8(o.life_byte);
	ar.f32(o.full_life);
	ar.f32(o.current_life);
	ar.f32(o.lasting_life);
	ar.u8(o.damage_rate);
	ar.u8(o.repair_rate);
	ar.u8(o.injury);
	ar.u32(cost);
	ar.f32(o.unpaid_damage);
	ar.u32(paid);
	ar.u32(heart);
	o.cost = static_cast<int32_t>(cost);
	o.paid = paid != 0;

	// receptors, in groups of one locus (C2-GEN-038)
	std::vector<std::vector<Receptor>> groups;
	if (!Ar::READING) {
		for (const auto& r : o.receptors) {
			auto g = std::find_if(groups.begin(), groups.end(), [&](const auto& list) {
				return list[0].kind == r.kind && list[0].tissue == r.tissue && list[0].locus == r.locus;
			});
			if (g == groups.end()) {
				groups.push_back({r});
			} else {
				g->push_back(r);
			}
		}
	}
	uint32_t group_count = static_cast<uint32_t>(groups.size());
	ar.u32(group_count);
	if (Ar::READING) {
		if (group_count > 4096) {
			bad("groups");
		}
		groups.resize(group_count);
		o.receptors.clear();
	}
	for (auto& list : groups) {
		size_t n = list.size();
		ar.count16(n);
		if (Ar::READING) {
			if (n > 4096) {
				bad("receptors");
			}
			list.resize(n);
		}
		for (auto& r : list) {
			ar.object("CReceptor", 1, true);
			uint8_t* fields[8] = {&r.kind, &r.tissue, &r.locus, &r.chemical, &r.threshold, &r.nominal, &r.gain, &r.flags};
			for (auto* f : fields) {
				ar.u8(*f);
			}
			if (Ar::READING) {
				o.receptors.push_back(r);
			}
		}
	}

	ar.list32(o.reactions); // the rate isn't in the file's eight bytes (C2-CREA-022)
	for (auto& r : o.reactions) {
		uint8_t* fields[8] = {&r.quantity_a, &r.a, &r.quantity_b, &r.b, &r.quantity_c, &r.c, &r.quantity_d, &r.d};
		for (auto* f : fields) {
			ar.u8(*f);
		}
		if (Ar::READING) {
			r.rate = 0;
		}
	}
	ar.list32(o.emitters);
	for (auto& e : o.emitters) {
		uint8_t* fields[8] = {&e.kind, &e.tissue, &e.locus, &e.chemical, &e.threshold, &e.rate, &e.gain, &e.flags};
		for (auto* f : fields) {
			ar.u8(*f);
		}
		ar.zeros(1);
	}
	if (Ar::READING) {
		o.is_heart = std::any_of(o.reactions.begin(), o.reactions.end(), [](const Reaction& r) {
			return (r.a == ADP || r.b == ADP) && (r.c == ATP || r.d == ATP);
		});
	}
}

template <typename Ar>
void rule_fields(Ar& ar, C2Brain::Rule& r) {
	ar.raw(r.bytes.data(), 12);
	ar.zeros(3);
}

template <typename Ar>
void brain_fields(Ar& ar, C2Chemistry::Body& body) {
	using namespace C2Brain;
	organ_fields(ar, body.brain, 1);
	auto& mind = body.mind;
	uint32_t lobe_count = static_cast<uint32_t>(mind.lobes.size());
	ar.u32(lobe_count);
	if (lobe_count > LOBES_MAX) {
		bad("lobes");
	}
	if (Ar::READING) {
		mind.lobes.assign(lobe_count, Lobe{});
	}
	for (size_t number = 0; number < lobe_count; ++number) {
		auto& lobe = mind.lobes[number];
		uint32_t v;
		const auto four = [&](uint8_t& field) {
			v = field;
			ar.u32(v);
			field = static_cast<uint8_t>(v);
		};
		four(lobe.x);
		four(lobe.y);
		four(lobe.width);
		four(lobe.height);
		four(lobe.perception);
		ar.u8(lobe.activity);
		for (size_t i = GENERAL; i < GENERAL + 6; ++i) {
			ar.u8(lobe.control[i]);
		}
		ar.u8(lobe.control[THRESHOLD]);
		ar.u8(lobe.control[LEAK]);
		ar.u8(lobe.control[REST]);
		ar.u8(lobe.gain);
		rule_fields(ar, lobe.rule);
		uint8_t flags = lobe.winner_takes_all ? 1 : 0;
		ar.u8(flags);
		lobe.winner_takes_all = flags & 1;
		lobe.actions = number == DECISION;
		for (size_t t = 0; t < 2; ++t) {
			auto& d = lobe.types[t];
			uint32_t source = d.source_lobe;
			ar.u32(source);
			d.source_lobe = static_cast<uint8_t>(source);
			for (uint8_t* f : {&d.minimum, &d.maximum, &d.shape, &d.reach, &d.min_weight, &d.max_weight, &d.min_strength, &d.max_strength, &d.migration}) {
				ar.u8(*f);
			}
			for (size_t c = 3; c < 8; ++c) {
				ar.u8(lobe.control[c + t * 5]);
			}
			for (Rule* r : {&d.gain, &d.loss, &d.susceptibility, &d.boost, &d.back, &d.forward}) {
				rule_fields(ar, *r);
			}
		}
		uint32_t neurons = static_cast<uint32_t>(lobe.neurons.size());
		uint32_t dendrites = 0;
		for (const auto& n : lobe.neurons) {
			dendrites += static_cast<uint32_t>(n.dendrites[0].size() + n.dendrites[1].size());
		}
		ar.u32(neurons);
		ar.u32(dendrites);
		if (Ar::READING) {
			if (neurons > 65536) {
				bad("neurons");
			}
			lobe.neurons.assign(neurons, Neuron{});
		}
	}
	for (auto& lobe : mind.lobes) {
		uint32_t pool = 0;
		for (auto& n : lobe.neurons) {
			for (uint8_t* f : {&n.x, &n.y, &n.state, &n.output, &n.flag, &n.tag, &n.back, &n.forward}) {
				ar.u8(*f);
			}
			for (auto& list : n.dendrites) {
				uint8_t count = static_cast<uint8_t>(std::min<size_t>(list.size(), 255));
				uint32_t first = pool;
				ar.u8(count);
				ar.u32(first);
				if (Ar::READING) {
					list.resize(count);
				}
				pool += count;
				for (auto& d : list) {
					ar.u32(d.source);
					for (uint8_t* f : {&d.source_x, &d.source_y, &d.susceptibility, &d.stw, &d.ltw, &d.strength}) {
						ar.u8(*f);
					}
				}
			}
		}
	}
	// the lobe order (C2-BRAIN-041) and the step counter
	std::array<uint32_t, LOBES_MAX> order{};
	if (!Ar::READING) {
		for (size_t i = 0; i < mind.order.size() && i < LOBES_MAX; ++i) {
			order[i] = static_cast<uint32_t>(mind.order[i]);
		}
	}
	for (auto& o : order) {
		ar.u32(o);
	}
	ar.u32(mind.steps);
	if (Ar::READING) {
		mind.order.clear();
		for (size_t i = 0; i < lobe_count; ++i) {
			if (order[i] >= lobe_count) {
				bad("lobe order");
			}
			mind.order.push_back(order[i]);
		}
	}
}

template <typename Ar>
void chemistry_fields(Ar& ar, C2Chemistry::Body& body) {
	ar.back_reference(CREATURE_INDEX);
	for (size_t i = 0; i < 256; ++i) {
		ar.u8(body.chemicals[i]);
		ar.u8(body.half_lives[i]);
	}
	if (Ar::READING) {
		body.organs.clear();
	}
	size_t count = body.organs.size();
	if (count > 128) {
		bad("organs");
	}
	for (size_t i = 0; i < 128; ++i) {
		if (ar.object("COrgan", 1, i < count)) {
			if (Ar::READING) {
				body.organs.emplace_back();
			}
			organ_fields(ar, Ar::READING ? body.organs.back() : body.organs[i], i == 0 ? 0 : 21);
		}
	}
	uint32_t number = static_cast<uint32_t>(body.organs.size());
	ar.u32(number);
	ar.u8(body.heart_rate);
}

template <typename Ar>
void bubble_pointer(Ar& ar) {
	if constexpr (Ar::READING) {
		// a bubble is a simple object (C2-SFC-070); it's read to find where it ends and not kept
		const size_t start = ar.at;
		uint32_t tag = ar.get(2);
		ar.at = start;
		if (tag == 0) {
			ar.get(2);
			return;
		}
		ar.object("Bubble", 2, true);
		ObjectRecord scratch;
		Gallery gallery;
		object_record(ar, scratch, gallery);
		if (ar.object("Entity", 1, true)) {
			Part part;
			part_fields(ar, part, 0);
		}
		uint32_t z;
		ar.u32(z);
		ar.zeros(4);
		for (int list = 0; list < 2; ++list) {
			size_t n;
			uint16_t n16;
			ar.u16(n16);
			n = n16;
			ar.zeros(n * 8);
		}
		ar.zeros(1 + 4 + 37 + 1 + 1 + 4 + 4);
	} else {
		ar.object("Bubble", 2, false);
	}
}

template <typename Ar>
void creature_fields(Ar& ar, Image& im, bool& pregnant) {
	using namespace C2Chemistry;
	auto& reg = im.reg;
	ar.object("Creature", 2, true);
	object_record(ar, im.object, im.own_gallery);

	// the body header (C2-CREA-003)
	uint32_t numbers[3] = {pack_moniker(reg.moniker), pack_moniker(reg.mother), pack_moniker(reg.father)};
	for (auto& n : numbers) {
		ar.u32(n);
	}
	if (Ar::READING) {
		reg.moniker = unpack_moniker(numbers[0]);
		reg.mother = unpack_moniker(numbers[1]);
		reg.father = unpack_moniker(numbers[2]);
	}
	ar.str(im.head_strings[0]);
	ar.str(im.head_strings[1]);
	if (!ar.object("Body", 1, true)) {
		bad("body");
	}
	part_fields(ar, im.body, 120);
	for (auto& chain : im.limbs) {
		limb_chain(ar, chain);
	}
	ar.zeros(2);
	ar.zeros(12);
	ar.skip_strings(1);
	ar.zeros(3);
	ar.zeros(4);
	for (auto& pose : im.poses) {
		ar.str(pose);
	}
	for (auto& gait : im.gaits) {
		ar.str(gait);
	}
	ar.zeros(4);
	ar.zeros(3);
	ar.u32(im.positions[0]);
	ar.u32(im.positions[1]);
	ar.room_pointer();
	ar.u32(im.positions[2]);
	ar.u32(im.positions[3]);
	ar.room_pointer();
	ar.zeros(4);

	// words, where things were seen and the stimuli (C2-CREA-004)
	for (auto& w : im.words) {
		ar.str(w.candidate);
		ar.str(w.spoken);
		uint32_t c = static_cast<uint32_t>(w.confidence);
		ar.u32(c);
		w.confidence = static_cast<int32_t>(c);
	}
	for (auto& s : im.seen) {
		ar.s32(s[0]);
		ar.s32(s[1]);
	}
	for (auto& s : im.stimuli) {
		ar.raw(s.head.data(), 4);
		ar.raw(s.pairs.data(), 8);
	}

	// brain and chemistry (C2-CREA-005)
	if (!ar.object("CBrain", 2, true)) {
		bad("brain");
	}
	brain_fields(ar, im.body_state);
	if (!ar.object("CBiochemistry", 2, true)) {
		bad("chemistry");
	}
	chemistry_fields(ar, im.body_state);

	// the state block (C2-CREA-006)
	auto& b = im.body_state;
	ar.u8(im.lead_bytes[0]);
	ar.u8(im.lead_bytes[1]);
	ar.zeros(8);
	ar.u32(im.pregnant_by);
	ar.zeros(1);
	ar.zeros(4);
	pregnant = im.pregnant_by != 0;
	ar.raw(b.senses.data(), 14);
	ar.raw(b.stage_triggers.data(), 7);
	ar.raw(b.general.data(), 8);
	ar.raw(b.mating.data(), 4);
	ar.u8(b.die);
	for (size_t i = 0; i < 8; ++i) {
		ar.u8(b.reflexes[i]);
		ar.zeros(1);
	}
	ar.raw(b.reflexes.data() + 8, 16);
	ar.raw(b.drives.data(), 17);

	// instincts (C2-CREA-008), what has been learned (C2-CREA-009)
	uint32_t instincts = static_cast<uint32_t>(im.instincts.size());
	ar.u32(instincts);
	ar.u32(im.instinct_flag);
	if (instincts > 20) {
		bad("instincts");
	}
	im.instincts.resize(instincts);
	for (auto& in : im.instincts) {
		ar.object("CInstinct", 1, true);
		for (auto& v : in) {
			ar.u32(v);
		}
	}
	for (auto& row : im.weights) {
		for (auto& v : row) {
			ar.u32(v);
		}
	}

	// bubbles and voice (C2-CREA-010)
	for (int i = 0; i < 3; ++i) {
		bubble_pointer(ar);
	}
	for (auto& v : im.bubble_numbers) {
		ar.u32(v);
	}
	for (auto& v : im.voice_tables) {
		ar.u32(v);
	}
	for (auto& s : im.voice_syllables) {
		ar.raw(s.name.data(), 4);
		ar.u32(s.length);
	}

	// the register (C2-EXP-013)
	uint32_t number = pack_moniker(reg.moniker);
	ar.u32(number);
	ar.str(reg.name);
	numbers[0] = pack_moniker(reg.mother);
	ar.u32(numbers[0]);
	ar.str(reg.mother_name);
	numbers[1] = pack_moniker(reg.father);
	ar.u32(numbers[1]);
	ar.str(reg.father_name);
	for (std::string* s : {&reg.birth_stamp, &reg.place, &reg.owner, &reg.homepage, &reg.notes, &reg.email}) {
		ar.str(*s);
	}
	ar.u32(reg.status);
	ar.u32(reg.sex);
	ar.u32(reg.reserved);
	ar.str(reg.epitaph);
	ar.s32(reg.photo);
	ar.u32(reg.death_time);
	ar.u32(reg.birth_time);
	ar.u32(reg.third_time);
	ar.u32(reg.death_registered);
	ar.u32(reg.genus);
	ar.u32(reg.stage);
	ar.raw(reg.chemicals.data(), 256);
	ar.zeros(36);
	if (Ar::READING) {
		(void)number;
	}
}

template <typename Ar>
void genome_fields(Ar& ar, Genome& g) {
	ar.object("CGenome", 2, true);
	uint32_t length = static_cast<uint32_t>(g.bytes.size());
	ar.u32(length);
	uint32_t moniker = pack_moniker(g.moniker);
	ar.u32(moniker);
	ar.u32(g.sex);
	ar.u8(g.stage);
	if (Ar::READING) {
		g.moniker = unpack_moniker(moniker);
		if (length > 16u * 1024 * 1024) {
			bad("genome");
		}
		g.bytes.resize(length);
	}
	ar.raw(g.bytes.data(), g.bytes.size());
}

} // namespace

std::vector<uint8_t> write(const Image& image) {
	Image im = image;
	Out out;
	bool pregnant = false;
	creature_fields(out, im, pregnant);
	const size_t wanted = pregnant ? 2 : 1;
	if (im.genomes.size() < wanted) {
		throw Exception("The creature's genome is missing");
	}
	for (size_t i = 0; i < wanted; ++i) {
		genome_fields(out, im.genomes[i]);
	}
	return std::move(out.bytes);
}

Image read(const std::vector<uint8_t>& bytes, size_t* end) {
	Image im;
	In in(bytes);
	bool pregnant = false;
	creature_fields(in, im, pregnant);
	im.genomes.resize(pregnant ? 2 : 1);
	for (auto& g : im.genomes) {
		genome_fields(in, g);
	}
	if (end) {
		*end = in.at;
	}
	return im;
}

} // namespace C2Export

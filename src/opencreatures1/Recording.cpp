#include "Recording.h"
#include "RecordingCompression.h"

#include "EngineContext.h"
#include "ImageGallery.h"
#include "MapManager.h"
#include "PointerManager.h"
#include "SFCSerialization.h"
#include "ViewportManager.h"
#include "WorldState.h"
#include "WorldSystems.h"
#include "common/Exception.h"
#include "common/io/VectorWriter.h"
#include "fileformats/sfc/CBiochemistry.h"
#include "fileformats/sfc/CBrain.h"
#include "fileformats/sfc/SFCFile.h"
#include "objects/Bubble.h"
#include "objects/Creature.h"
#include "objects/Object.h"
#include "objects/ObjectManager.h"
#include "objects/ObjectNames.h"
#include "ImageManager.h"
#include "../../third_party/librecreatures/C1Palette.h"
#include "PathManager.h"
#include "common/io/FileReader.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <fmt/core.h>
#include <fstream>
#include <set>
#include <unordered_map>
#include <zlib.h>

namespace fs = std::filesystem;

namespace Recording {

namespace {

constexpr char MAGIC[8] = {'C', '1', 'R', 'E', 'C', '\r', '\n', '\x1a'};
constexpr char END[8] = {'C', '1', 'R', 'E', 'C', 'E', 'N', 'D'};
constexpr uint32_t VERSION = 3;
// Independently decodable runs bound playback memory; profile controls sampling.
constexpr uint32_t VIEW_RUN = 100;
constexpr uint32_t SAMPLES_PER_RUN = 32;
constexpr uint32_t WORLD_EVERY = 3000;

constexpr uint32_t fourcc(const char (&s)[5]) {
	return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) | static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 8 |
		   static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 16 | static_cast<uint32_t>(static_cast<uint8_t>(s[3])) << 24;
}
constexpr uint32_t INFO = fourcc("INFO"), MAP = fourcc("MAP "), ASET = fourcc("ASET"), VIEW = fourcc("VIEW"), CREA = fourcc("CREA"),
				   EVNT = fourcc("EVNT"), SNAP = fourcc("SNAP"), INDX = fourcc("INDX"), DLTA = fourcc("DLTA");

// --- writing and reading numbers ---

struct Out {
	std::vector<uint8_t> b;
	void u8(uint8_t v) { b.push_back(v); }
	void u32(uint32_t v) {
		for (int i = 0; i < 4; ++i) {
			b.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}
	}
	void u64(uint64_t v) {
		for (int i = 0; i < 8; ++i) {
			b.push_back(static_cast<uint8_t>(v >> (8 * i)));
		}
	}
	void var(uint64_t v) {
		do {
			const auto byte = static_cast<uint8_t>(v & 0x7f);
			v >>= 7;
			b.push_back(v ? static_cast<uint8_t>(byte | 0x80) : byte);
		} while (v);
	}
	void svar(int64_t v) { var((static_cast<uint64_t>(v) << 1) ^ static_cast<uint64_t>(v >> 63)); }
	void f32(float v) {
		uint32_t u;
		std::memcpy(&u, &v, 4);
		u32(u);
	}
	void str(const std::string& s) {
		var(s.size());
		b.insert(b.end(), s.begin(), s.end());
	}
	void bytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
};

struct In {
	const uint8_t* p;
	const uint8_t* end;
	void need(size_t n) const {
		if (static_cast<size_t>(end - p) < n) {
			throw Exception("The recording is damaged (a chunk ends too soon)");
		}
	}
	bool done() const { return p >= end; }
	uint8_t u8() {
		need(1);
		return *p++;
	}
	uint32_t u32() {
		need(4);
		uint32_t v = 0;
		for (int i = 0; i < 4; ++i) {
			v |= static_cast<uint32_t>(*p++) << (8 * i);
		}
		return v;
	}
	uint64_t u64() {
		need(8);
		uint64_t v = 0;
		for (int i = 0; i < 8; ++i) {
			v |= static_cast<uint64_t>(*p++) << (8 * i);
		}
		return v;
	}
	uint64_t var() {
		uint64_t v = 0;
		for (int shift = 0; shift < 64; shift += 7) {
			const uint8_t byte = u8();
			v |= static_cast<uint64_t>(byte & 0x7f) << shift;
			if (!(byte & 0x80)) {
				return v;
			}
		}
		throw Exception("The recording is damaged (a number is too long)");
	}
	uint32_t var32() { return static_cast<uint32_t>(var()); }
	int64_t svar() {
		const uint64_t v = var();
		return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
	}
	float f32() {
		const uint32_t u = u32();
		float v;
		std::memcpy(&v, &u, 4);
		return v;
	}
	std::string str() {
		const auto n = static_cast<size_t>(var());
		need(n);
		std::string s(reinterpret_cast<const char*>(p), n);
		p += n;
		return s;
	}
	const uint8_t* bytes(size_t n) {
		need(n);
		const uint8_t* at = p;
		p += n;
		return at;
	}
};

size_t bytes_per_pixel(imageformat f) {
	switch (f) {
		case if_index8: return 1;
		case if_rgb555:
		case if_rgb565: return 2;
		default: return 3;
	}
}

int32_t sixteenths(float v) {
	return static_cast<int32_t>(std::lround(v * 16));
}

// MD5 (RFC 1321), to check a sprite file is the game's own
struct Md5 {
	uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	uint64_t length = 0;
	uint8_t buffer[64] = {};
	size_t used = 0;

	void block(const uint8_t* p) {
		static const auto K = [] {
			std::array<uint32_t, 64> k{};
			for (size_t i = 0; i < 64; ++i) {
				k[i] = static_cast<uint32_t>(std::floor(std::fabs(std::sin(static_cast<double>(i + 1))) * 4294967296.0));
			}
			return k;
		}();
		static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
			4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
		uint32_t w[16];
		for (size_t i = 0; i < 16; ++i) {
			w[i] = static_cast<uint32_t>(p[i * 4]) | static_cast<uint32_t>(p[i * 4 + 1]) << 8 | static_cast<uint32_t>(p[i * 4 + 2]) << 16 | static_cast<uint32_t>(p[i * 4 + 3]) << 24;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
		for (size_t i = 0; i < 64; ++i) {
			uint32_t f;
			size_t g;
			if (i < 16) {
				f = (b & c) | (~b & d), g = i;
			} else if (i < 32) {
				f = (d & b) | (~d & c), g = (5 * i + 1) % 16;
			} else if (i < 48) {
				f = b ^ c ^ d, g = (3 * i + 5) % 16;
			} else {
				f = c ^ (b | ~d), g = (7 * i) % 16;
			}
			const uint32_t x = a + f + K[i] + w[g];
			a = d;
			d = c;
			c = b;
			b = b + ((x << R[i]) | (x >> (32 - R[i])));
		}
		h[0] += a, h[1] += b, h[2] += c, h[3] += d;
	}
	void add(const uint8_t* p, size_t n) {
		length += n;
		while (n > 0) {
			const size_t take = std::min(n, 64 - used);
			std::memcpy(buffer + used, p, take);
			used += take, p += take, n -= take;
			if (used == 64) {
				block(buffer);
				used = 0;
			}
		}
	}
	std::string hex() {
		const uint64_t bits = length * 8;
		const uint8_t one = 0x80, zero = 0;
		add(&one, 1);
		while (used != 56) {
			add(&zero, 1);
		}
		uint8_t size[8];
		for (int i = 0; i < 8; ++i) {
			size[i] = static_cast<uint8_t>(bits >> (8 * i));
		}
		add(size, 8);
		std::string out;
		for (uint32_t v : h) {
			for (int i = 0; i < 4; ++i) {
				out += fmt::format("{:02x}", (v >> (8 * i)) & 0xff);
			}
		}
		return out;
	}
};

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

// GOG's list of the installation's files and their MD5s (goggame-*.hashdb in the game
// folder: a zip holding a 12-byte header, then 1056-byte records, the path, Windows style, in
// the first 1024 and the MD5 in hex in the last 32), by lower-case path with forward slashes.
// Empty if there isn't one.
const std::map<std::string, std::string>& game_files() {
	static std::map<std::string, std::string> files;
	static uint64_t loaded_for = ~0ull;
	if (loaded_for == g_engine_context.generation()) {
		return files;
	}
	loaded_for = g_engine_context.generation();
	files.clear();
	std::error_code err;
	const fs::path folder = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "");
	for (const auto& entry : fs::directory_iterator(folder, err)) {
		const auto name = lower(entry.path().filename().string());
		if (name.rfind("goggame-", 0) != 0 || entry.path().extension() != ".hashdb") {
			continue;
		}
		try {
			std::ifstream in(entry.path(), std::ios::binary);
			std::vector<uint8_t> zip((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			// the zip's first file, through its central directory
			size_t end = zip.size() >= 22 ? zip.size() - 22 : 0;
			while (end > 0 && !(zip[end] == 'P' && zip[end + 1] == 'K' && zip[end + 2] == 5 && zip[end + 3] == 6)) {
				end--;
			}
			In e{zip.data() + end + 16, zip.data() + zip.size()};
			const uint32_t central = e.u32();
			In c{zip.data() + central, zip.data() + zip.size()};
			if (c.u32() != 0x02014b50) {
				continue;
			}
			c.bytes(6);
			const uint32_t method = c.u8() | static_cast<uint32_t>(c.u8()) << 8;
			c.bytes(8);
			const uint32_t packed = c.u32(), size = c.u32();
			c.bytes(14); // the name's, extra field's and comment's lengths, the disk, attributes
			const uint32_t local = c.u32();
			In l{zip.data() + local + 26, zip.data() + zip.size()};
			const uint32_t name_length = l.u8() | static_cast<uint32_t>(l.u8()) << 8, extra = l.u8() | static_cast<uint32_t>(l.u8()) << 8;
			const uint8_t* data = l.bytes(name_length + extra + packed) + name_length + extra;
			std::vector<uint8_t> db(size);
			if (method == 0) {
				std::memcpy(db.data(), data, std::min<size_t>(size, packed));
			} else {
				z_stream z{};
				inflateInit2(&z, -MAX_WBITS);
				z.next_in = const_cast<Bytef*>(data);
				z.avail_in = packed;
				z.next_out = db.data();
				z.avail_out = size;
				const int result = inflate(&z, Z_FINISH);
				inflateEnd(&z);
				if (result != Z_STREAM_END) {
					continue;
				}
			}
			constexpr size_t RECORD = 1056;
			for (size_t at = 12; at + RECORD <= db.size(); at += RECORD) {
				const char* path = reinterpret_cast<const char*>(db.data() + at);
				std::string p(path, strnlen(path, 1024));
				std::replace(p.begin(), p.end(), '\\', '/');
				files[lower(p)] = std::string(reinterpret_cast<const char*>(db.data() + at + 1024), 32);
			}
		} catch (const std::exception& ex) {
			fmt::print("WARN [Recording] couldn't read {}: {}\n", entry.path().string(), ex.what());
		}
	}
	fmt::print("* Recording: {} of the game's files listed by GOG (in {})\n", files.size(), folder.string());
	return files;
}

std::string md5_of_file(const fs::path& path) {
	static std::map<std::string, std::string> known;
	auto it = known.find(path.string());
	if (it != known.end()) {
		return it->second;
	}
	std::ifstream in(path, std::ios::binary);
	Md5 md5;
	char chunk[65536];
	while (in.read(chunk, sizeof(chunk)) || in.gcount() > 0) {
		md5.add(reinterpret_cast<const uint8_t*>(chunk), static_cast<size_t>(in.gcount()));
	}
	return known[path.string()] = md5.hex();
}

// the MD5s of a gallery's sprite files if they're all the game's own and unchanged
bool game_own(const GalleryOrigin& origin, std::vector<std::string>& md5s) {
	const auto& files = game_files();
	if (files.empty() || origin.files.empty()) {
		return false;
	}
	md5s.clear();
	for (const auto& name : origin.files) {
		const auto path = g_engine_context.paths->find_path(PATH_TYPE_IMAGE, name + ".spr");
		if (path.empty()) {
			return false;
		}
		auto it = files.find("images/" + lower(path.filename().string()));
		const std::string md5 = md5_of_file(path);
		if (it == files.end() || it->second != md5) {
			return false;
		}
		md5s.push_back(md5);
	}
	return true;
}

// a sample's bytes (everything but the uid), so a creature's next can be stored as XOR
void write_sample(Out& o, const Sample& s) {
	o.str(s.moniker);
	o.str(s.name);
	o.str(s.doing_to);
	for (uint8_t v : {s.sex, s.genus, s.life_stage, s.flags, s.expression, s.health, s.gestation}) {
		o.u8(v);
	}
	o.f32(s.x);
	o.f32(s.y);
	o.f32(s.width);
	o.f32(s.height);
	o.u32(s.age_ticks);
	o.u32(static_cast<uint32_t>(s.decision));
	o.bytes(s.chemicals.data(), s.chemicals.size());
	o.var(s.lobe_sizes.size());
	for (auto n : s.lobe_sizes) {
		o.var(n);
	}
	o.var(s.neurons.size());
	o.bytes(s.neurons.data(), s.neurons.size());
	o.u32(s.attention);
	o.u8(s.has_target ? 1 : 0);
	o.f32(s.target_x);
	o.f32(s.target_y);
}

Sample read_sample(In& in, uint32_t version) {
	Sample s;
	s.moniker = in.str();
	s.name = in.str();
	s.doing_to = in.str();
	for (uint8_t* v : {&s.sex, &s.genus, &s.life_stage, &s.flags, &s.expression, &s.health, &s.gestation}) {
		*v = in.u8();
	}
	s.x = in.f32();
	s.y = in.f32();
	s.width = in.f32();
	s.height = in.f32();
	s.age_ticks = in.u32();
	s.decision = static_cast<int32_t>(in.u32());
	std::memcpy(s.chemicals.data(), in.bytes(256), 256);
	s.lobe_sizes.resize(static_cast<size_t>(in.var()));
	for (auto& n : s.lobe_sizes) {
		n = static_cast<uint16_t>(in.var());
	}
	const auto count = static_cast<size_t>(in.var());
	const uint8_t* neurons = in.bytes(count);
	s.neurons.assign(neurons, neurons + count);
	if (version >= 2) {
		s.attention = in.u32();
		s.has_target = in.u8() != 0;
		s.target_x = in.f32();
		s.target_y = in.f32();
	}
	return s;
}

// --- the recorder ---

uint32_t uid_of(const Object& o) {
	return static_cast<uint32_t>(o.uid.index) | static_cast<uint32_t>(o.uid.counter) << 16;
}

struct Key {
	uint32_t owner, part;
	bool operator<(const Key& o) const { return owner != o.owner ? owner < o.owner : part < o.part; }
	bool operator==(const Key& o) const { return owner == o.owner && part == o.part; }
};

struct Recorder {
	std::ofstream out;
	fs::path path;
	uint64_t offset = 0;
	struct Indexed {
		uint32_t type, tick, last;
		uint64_t offset;
	};
	std::vector<Indexed> index;
	std::unordered_map<const void*, uint32_t> assets; // a gallery's pictures, by their memory
	std::vector<std::shared_ptr<const MultiImage>> kept; // so their memory isn't reused
	uint32_t next_asset = 0;
	uint64_t generation = 0;

	// this tick's picture, and the last one written
	std::map<Key, Item> now, last;
	std::map<uint32_t, Owner> owners_now;
	std::set<uint32_t> owners_in_run;
	uint32_t owner = 0, part = 0;
	const Creature* creature = nullptr; // the owner, if it's a creature
	Out view;
	uint32_t view_tick = 0, view_last = 0, view_frames = 0;

	Out samples;
	uint32_t sample_tick = 0, sample_last = 0, sample_count = 0, last_sample = 0;
	bool sampled = false;
	std::map<uint32_t, std::vector<uint8_t>> previous_sample;

	std::vector<Event> events;
	uint32_t events_tick = 0;
	std::set<uint32_t> seen_creatures, dead_creatures, pregnant, seen_eggs;
	std::map<uint32_t, std::string> bubbles;

	uint32_t first_tick = 0, last_tick = 0, last_world = 0;
	bool started = false;
	std::vector<uint8_t> previous_world;
	uint32_t worlds_since_key = 0;
	uint32_t view_every = 4, sample_every = 64, world_every = 18000;
	uint32_t last_events_tick = UINT32_MAX;
};

std::unique_ptr<Recorder> s_rec;
const fs::path s_no_file;

void write_chunk(Recorder& r, uint32_t type, uint32_t tick, uint32_t last, const std::vector<uint8_t>& raw) {
	uLongf size = compressBound(static_cast<uLong>(raw.size()));
	std::vector<uint8_t> packed(size);
	if (compress2(packed.data(), &size, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK) {
		throw Exception("Couldn't compress a recording chunk");
	}
	Out head;
	head.u32(type);
	head.u32(static_cast<uint32_t>(size));
	head.u32(static_cast<uint32_t>(raw.size()));
	head.u32(tick);
	r.index.push_back({type, tick, last, r.offset});
	r.out.write(reinterpret_cast<const char*>(head.b.data()), static_cast<std::streamsize>(head.b.size()));
	r.out.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(size));
	r.out.flush();
	r.offset += head.b.size() + size;
	if (!r.out) {
		throw Exception(fmt::format("Couldn't write the recording {}", r.path.string()));
	}
}

uint32_t asset_for(Recorder& r, const ImageGallery& gallery, uint32_t tick) {
	const void* key = gallery.source.get();
	if (!key) {
		return ~0u;
	}
	if (auto it = r.assets.find(key); it != r.assets.end()) {
		return it->second;
	}
	const uint32_t id = r.next_asset++;
	r.assets[key] = id;
	r.kept.push_back(gallery.source);
	Out o;
	o.var(id);
	o.str(gallery.name);
	std::vector<std::string> md5s;
	// a creature's sprites as made from the game's body parts in its colours, if that's
	// exactly what was drawn (its own sprite file, from a saved world, may have been made by
	// the original)
	GalleryOrigin rebuilt;
	bool from_parts = false;
	if (r.creature && !r.creature->sprite_parts.empty() && !(gallery.origin && game_own(*gallery.origin, md5s))) {
		const Creature& c = *r.creature;
		rebuilt.files = c.sprite_parts;
		rebuilt.remapped = true;
		rebuilt.remap = openc1::librecreatures::build_creature_palette_remap(g_engine_context.images->default_palette(), c.pigments[0], c.pigments[1], c.pigments[2], c.pigment_rotation, c.pigment_swap);
		try {
			std::vector<int32_t> offsets;
			const auto images = g_engine_context.images->load_images(rebuilt, offsets);
			from_parts = game_own(rebuilt, md5s) && images.size() == gallery.source->size();
			for (size_t i = 0; from_parts && i < images.size(); ++i) {
				const auto& a = images[i];
				const auto& b = (*gallery.source)[i];
				from_parts = a.width == b.width && a.height == b.height && a.format == b.format && a.data.size() == b.data.size() &&
							 std::memcmp(a.data.data(), b.data.data(), a.data.size()) == 0;
			}
		} catch (const std::exception&) {
			from_parts = false;
		}
	}
	if (from_parts || (gallery.origin && game_own(*gallery.origin, md5s))) {
		const auto& origin = from_parts ? rebuilt : *gallery.origin;
		o.u8(1);
		o.svar(origin.absolute_base);
		o.var(static_cast<uint64_t>(origin.image_count));
		o.u8(origin.background ? 1 : 0);
		o.u8(origin.remapped ? 1 : 0);
		if (origin.remapped) {
			o.bytes(origin.remap.data(), origin.remap.size());
		}
		o.var(origin.files.size());
		for (size_t i = 0; i < origin.files.size(); ++i) {
			// the game's own file, wherever this copy of it is (a library breed's "A048@key")
			o.str(origin.files[i].substr(0, origin.files[i].find('@')));
			o.str(md5s[i]);
		}
		write_chunk(r, ASET, tick, tick, o.b);
		return id;
	}
	o.u8(0);
	o.svar(gallery.absolute_base);
	o.u8(gallery.source->size() == 1 && gallery.width(0) >= CREATURES1_WORLD_WIDTH ? 1 : 0);
	o.var(gallery.offsets.size());
	for (auto v : gallery.offsets) {
		o.svar(v);
	}
	o.var(gallery.source->size());
	for (const auto& image : *gallery.source) {
		o.var(static_cast<uint64_t>(image.width));
		o.var(static_cast<uint64_t>(image.height));
		o.u8(static_cast<uint8_t>(image.format));
		const size_t n = static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * bytes_per_pixel(image.format);
		if (n && image.data && image.data.size() >= n) {
			o.bytes(image.data.data(), n);
		} else {
			o.b.insert(o.b.end(), n, 0);
		}
		for (uint8_t v : {image.colorkey.r, image.colorkey.g, image.colorkey.b, image.colorkey.a}) {
			o.u8(v);
		}
		if (image.format == if_index8) {
			for (int i = 0; i < 256; ++i) {
				const Color c = image.palette ? image.palette[i] : Color{};
				o.u8(c.r);
				o.u8(c.g);
				o.u8(c.b);
				o.u8(c.a);
			}
		}
	}
	write_chunk(r, ASET, tick, tick, o.b);
	return id;
}

void flush_view(Recorder& r) {
	if (r.view_frames == 0) {
		return;
	}
	Out o;
	o.var(r.view_frames);
	o.bytes(r.view.b.data(), r.view.b.size());
	write_chunk(r, VIEW, r.view_tick, r.view_last, o.b);
	r.view.b.clear();
	r.view_frames = 0;
	// the next run starts with the whole picture
	r.last.clear();
	r.owners_in_run.clear();
}

void flush_samples(Recorder& r) {
	if (r.sample_count == 0) {
		return;
	}
	Out o;
	o.var(r.sample_count);
	o.bytes(r.samples.b.data(), r.samples.b.size());
	write_chunk(r, CREA, r.sample_tick, r.sample_last, o.b);
	r.samples.b.clear();
	r.sample_count = 0;
	r.previous_sample.clear();
}

void flush_events(Recorder& r) {
	if (r.events.empty()) {
		return;
	}
	Out o;
	o.var(r.events.size());
	for (const auto& e : r.events) {
		o.var(e.tick);
		o.u8(e.kind);
		o.u32(e.creature);
		o.str(e.text);
	}
	write_chunk(r, EVNT, r.events.front().tick, r.events.back().tick, o.b);
	r.events.clear();
}

void write_world_bytes(Recorder& r, uint32_t tick, const std::vector<uint8_t>& world) {
    bool patched = false;
    if (!r.previous_world.empty() && r.worlds_since_key < 11) {
        const auto patch = RecordingCompression::delta(r.previous_world, world);
        if (patch.size() < world.size() * 3 / 4) {
            Out payload;
            payload.u32(r.last_world);
            payload.bytes(patch.data(), patch.size());
            write_chunk(r, DLTA, tick, tick, payload.b);
            ++r.worlds_since_key;
            patched = true;
        }
    }
    if (!patched) {
        write_chunk(r, SNAP, tick, tick, world);
        r.worlds_since_key = 0;
    }
    r.previous_world = world;
    r.last_world = tick;
}

void write_world(Recorder& r, uint32_t tick) {
    try {
        auto sfc = sfc_dump_everything();
        VectorWriter writer;
        sfc::write_sfc_v1_file(writer, sfc);
        write_world_bytes(r, tick, writer.vector());
    } catch (const std::exception& e) {
        fmt::print("WARN [Recording] couldn't save the world into the recording: {}\n", e.what());
    }
}

void write_view_frame(Recorder& r, uint32_t tick) {
	if (r.view_frames == 0) {
		r.view_tick = tick;
	}
	Out& o = r.view;
	o.var(tick - r.view_tick);
	// what changed
	std::vector<const Item*> changed;
	std::vector<Key> removed;
	auto what_changed = [](const Item& item, const Item* was) -> uint8_t {
		if (!was) {
			return 32 | 1 | 2 | 4 | 8 | 16 | (item.layer ? 64 : 0);
		}
		return static_cast<uint8_t>((item.asset != was->asset ? 1 : 0) | (item.frame != was->frame ? 2 : 0) |
									(sixteenths(item.x) != sixteenths(was->x) ? 4 : 0) | (sixteenths(item.y) != sixteenths(was->y) ? 8 : 0) |
									(item.z != was->z ? 16 : 0) | (item.layer != was->layer ? 64 : 0));
	};
	for (const auto& [key, item] : r.now) {
		auto it = r.last.find(key);
		if (what_changed(item, it == r.last.end() ? nullptr : &it->second)) {
			changed.push_back(&item);
		}
	}
	for (const auto& [key, item] : r.last) {
		if (!r.now.count(key)) {
			removed.push_back(key);
		}
	}
	o.var(changed.size());
	for (const Item* item : changed) {
		o.u32(item->owner);
		o.var(item->part);
		auto it = r.last.find(Key{item->owner, item->part});
		const Item* was = it == r.last.end() ? nullptr : &it->second;
		const uint8_t what = what_changed(*item, was);
		o.u8(what);
		if (what & 1) {
			o.var(item->asset);
		}
		if (what & 2) {
			o.var(static_cast<uint32_t>(item->frame));
		}
		if (what & 4) {
			o.svar(sixteenths(item->x) - (was ? sixteenths(was->x) : 0));
		}
		if (what & 8) {
			o.svar(sixteenths(item->y) - (was ? sixteenths(was->y) : 0));
		}
		if (what & 16) {
			o.svar(static_cast<int64_t>(item->z) - (was ? was->z : 0));
		}
		if (what & 64) o.svar(item->layer);
	}
	o.var(removed.size());
	for (const auto& key : removed) {
		o.u32(key.owner);
		o.var(key.part);
	}
	std::vector<const Owner*> owners;
	for (const auto& [uid, owner] : r.owners_now) {
		if (r.owners_in_run.insert(uid).second) {
			owners.push_back(&owner);
		}
	}
	o.var(owners.size());
	for (const Owner* owner : owners) {
		o.u32(owner->uid);
		o.u8(owner->kind);
		o.u8(owner->family);
		o.u8(owner->genus);
		o.u8(owner->species);
	}
	// kept as written, so the next tick's changes are from what a reader has
	for (const Item* item : changed) {
		r.last[Key{item->owner, item->part}] = *item;
	}
	for (const auto& key : removed) {
		r.last.erase(key);
	}
	r.view_last = tick;
	if (++r.view_frames >= VIEW_RUN || tick - r.view_tick >= VIEW_RUN * 4) {
		flush_view(r);
		// with what happened, so a recording cut short keeps it
		flush_events(r);
	}
}

Sample sample_of(Creature& c) {
	Sample s;
	s.uid = uid_of(c);
	s.moniker = c.moniker;
	s.name = c.history_name;
	s.sex = c.sex;
	s.genus = static_cast<uint8_t>(c.genus);
	s.life_stage = c.age;
	s.flags = static_cast<uint8_t>((c.asleep ? Sample::ASLEEP : 0) | (c.dead ? Sample::DEAD : 0) |
								   (c.uid == g_engine_context.pointer->m_carried_object ? Sample::HELD : 0));
	s.expression = c.expression;
	s.health = static_cast<uint8_t>(std::clamp(creature_health_percent(c), 0, 255));
	s.gestation = static_cast<uint8_t>(std::clamp(creature_gestation_stage(c), 0, 255));
	const auto box = c.get_bbox();
	s.x = box.x, s.y = box.y, s.width = box.width, s.height = box.height;
	s.age_ticks = c.age_ticks;
	s.decision = c.current_decision;
	if (const Object* attention = g_engine_context.objects->try_get(c.attention)) {
		s.doing_to = get_object_name(attention);
		s.attention = uid_of(*attention);
	}
	s.has_target = c.has_target;
	s.target_x = c.target_x;
	s.target_y = c.target_y;
	if (c.biochemistry) {
		for (size_t i = 0; i < 256; ++i) {
			s.chemicals[i] = c.biochemistry->chemicals[i].concentration;
		}
	}
	if (c.brain) {
		for (const auto& lobe : c.brain->lobes) {
			s.lobe_sizes.push_back(static_cast<uint16_t>(lobe.num_neurons));
		}
		s.neurons.reserve(c.brain->neurons.size());
		for (const auto& n : c.brain->neurons) {
			s.neurons.push_back(n.output);
		}
	}
	return s;
}

void write_samples(Recorder& r, uint32_t tick, const std::vector<Sample>& creatures) {
	if (r.sample_count == 0) {
		r.sample_tick = tick;
	}
	Out& o = r.samples;
	o.var(tick - r.sample_tick);
	o.var(creatures.size());
	for (const auto& s : creatures) {
		Out body;
		write_sample(body, s);
		o.u32(s.uid);
		auto& before = r.previous_sample[s.uid];
		if (before.size() == body.b.size()) {
			o.u8(1);
			for (size_t i = 0; i < body.b.size(); ++i) {
				o.u8(static_cast<uint8_t>(body.b[i] ^ before[i]));
			}
		} else {
			o.u8(0);
			o.var(body.b.size());
			o.bytes(body.b.data(), body.b.size());
		}
		before = std::move(body.b);
	}
	r.sample_last = tick;
	if (++r.sample_count >= SAMPLES_PER_RUN) {
		flush_samples(r);
	}
}

// births, deaths, eggs, pregnancies and speech since the last tick recorded
void notice_events(Recorder& r, uint32_t tick) {
	auto add = [&](uint8_t kind, uint32_t who, std::string text) { r.events.push_back({tick, kind, who, std::move(text)}); };
	auto name_of = [](const Creature& c) { return c.history_name.empty() ? c.moniker : c.history_name; };
	std::set<uint32_t> active_bubbles;
	for (auto* obj : *g_engine_context.objects) {
		if (auto* c = obj->as_creature()) {
			const uint32_t uid = uid_of(*c);
			if (r.seen_creatures.insert(uid).second && r.started) {
				add(Event::APPEARED, uid, name_of(*c) + " appeared");
			}
			if (c->dead && r.dead_creatures.insert(uid).second && r.started) {
				add(Event::DIED, uid, name_of(*c) + " died");
			}
			const bool expecting = creature_gestation_stage(*c) > 0;
			if (expecting && r.pregnant.insert(uid).second && r.started) {
				add(Event::PREGNANT, uid, name_of(*c) + " is pregnant");
			} else if (!expecting) {
				r.pregnant.erase(uid);
			}
		} else if (obj->family == 2 && obj->genus == 5 && obj->species != 6) {
			if (r.seen_eggs.insert(uid_of(*obj)).second && r.started) {
				add(Event::EGG, 0, "An egg appeared");
			}
		} else if (const auto* bubble = obj->as_bubble()) {
			active_bubbles.insert(uid_of(*obj));
			auto& said = r.bubbles[uid_of(*obj)];
			if (!bubble->text.empty() && bubble->text != said) {
				said = bubble->text;
				const Object* speaker = g_engine_context.objects->try_get(bubble->creator);
				const Creature* who = speaker ? speaker->as_creature() : nullptr;
				add(Event::SAID, who ? uid_of(*who) : 0, (who ? name_of(*who) : std::string("Someone")) + ": " + bubble->text);
			}
		}
	}
	for (auto it = r.bubbles.begin(); it != r.bubbles.end();) {
		if (!active_bubbles.count(it->first)) it = r.bubbles.erase(it);
		else ++it;
	}
	if (!r.started) {
		add(Event::STARTED, 0, "Recording started");
		r.started = true;
	}
	if (r.events.size() >= 64 || (!r.events.empty() && tick - r.events.front().tick >= WORLD_EVERY)) {
		flush_events(r);
	}
}

void write_header(Recorder& r) {
	r.out.write(MAGIC, 8);
	Out v;
	v.u32(VERSION);
	v.u32(0);
	r.out.write(reinterpret_cast<const char*>(v.b.data()), 8);
	r.offset = 16;
	const uint32_t tick = g_engine_context.world->tick;
	Out info;
	char when[64] = {};
	const std::time_t now = std::time(nullptr);
	std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
	const std::vector<std::pair<std::string, std::string>> entries{
		{"world", fs::path(get_world_file_name()).stem().string()},
		{"recorded", when},
		{"first tick", std::to_string(tick)},
		{"world width", std::to_string(CREATURES1_WORLD_WIDTH)},
		{"world height", std::to_string(world_height())},
		{"wrap width", std::to_string(g_engine_context.map->get_world_wrap_width())},
		{"made by", "opencreatures1"},
		{"recording profile", r.view_every == 1 ? "Full detail" : "Compact"},
		{"visual interval ticks", std::to_string(r.view_every)},
		{"biology interval ticks", std::to_string(r.sample_every)},
		{"checkpoint interval ticks", std::to_string(r.world_every)},
	};
	info.var(entries.size());
	for (const auto& [k, value] : entries) {
		info.str(k);
		info.str(value);
	}
	write_chunk(r, INFO, tick, tick, info.b);
	Out map;
	const auto& rooms = g_engine_context.map->get_rooms();
	map.var(rooms.size());
	for (const auto& room : rooms) {
		for (int32_t v : {room.left, room.top, room.right, room.bottom, room.type}) {
			map.svar(v);
		}
	}
	for (auto g : g_engine_context.map->get_groundlevel()) {
		map.var(g);
	}
	write_chunk(r, MAP, tick, tick, map.b);
	asset_for(r, g_engine_context.map->get_background(), tick);
}

bool finish(Recorder& r) {
	try {
		flush_view(r);
		flush_samples(r);
		flush_events(r);
		Out o;
		o.var(r.index.size());
		for (const auto& c : r.index) {
			o.u32(c.type);
			o.var(c.tick);
			o.var(c.last);
			o.var(c.offset);
		}
		const uint64_t at = r.offset;
		write_chunk(r, INDX, r.first_tick, r.last_tick, o.b);
		Out end;
		end.bytes(reinterpret_cast<const uint8_t*>(END), 8);
		end.u64(at);
		r.out.write(reinterpret_cast<const char*>(end.b.data()), static_cast<std::streamsize>(end.b.size()));
		r.out.close();
		if (!r.out) throw Exception("Couldn't close the recording");
		fmt::print("* Recording saved: {} ({} ticks)\n", r.path.string(), r.last_tick - r.first_tick);
		return true;
	} catch (const std::exception& e) {
		fmt::print(stderr, "WARN [Recording] couldn't finish {}: {}\n", r.path.string(), e.what());
		return false;
	}
}

} // namespace

bool g_capturing = false;

bool recording() {
	return s_rec != nullptr;
}

const fs::path& file() {
	return s_rec ? s_rec->path : s_no_file;
}

uint32_t ticks_recorded() {
	return s_rec && s_rec->started ? s_rec->last_tick - s_rec->first_tick : 0;
}

uint64_t bytes_written() {
	return s_rec ? s_rec->offset : 0;
}

void start(const fs::path& path, bool compact) {
	stop();
	auto r = std::make_unique<Recorder>();
	r->path = path;
	if (!compact) { r->view_every = 1; r->sample_every = 16; r->world_every = 3000; }
	fs::create_directories(path.parent_path());
	r->out.open(path, std::ios::binary | std::ios::trunc);
	if (!r->out) {
		throw Exception(fmt::format("Couldn't create the recording {}", path.string()));
	}
	r->generation = g_engine_context.generation();
	r->first_tick = r->last_tick = g_engine_context.world->tick;
	write_header(*r);
	write_world(*r, r->first_tick);
	s_rec = std::move(r);
	fmt::print("* Recording to {}\n", path.string());
}

void stop() {
	if (s_rec) {
		finish(*s_rec);
		s_rec.reset();
	}
	g_capturing = false;
}

void tick_events() {
	if (!s_rec) return;
	if (s_rec->generation != g_engine_context.generation()) { stop(); return; }
	const auto tick = g_engine_context.world->tick;
	try {
		if (s_rec->last_events_tick != tick) {
			notice_events(*s_rec, tick); s_rec->last_events_tick = tick;
		}
	} catch (const std::exception& e) {
		fmt::print(stderr, "WARN [Recording] event capture stopped: {}\n", e.what()); stop(); return;
	}

}

bool begin_capture() {
	g_capturing = false;
	if (!s_rec) {
		return false;
	}
	// another world loaded: this recording is over
	if (s_rec->generation != g_engine_context.generation()) {
		stop();
		return false;
	}
	const uint32_t tick = g_engine_context.world->tick;
	if (s_rec->sampled && tick == s_rec->last_tick) {
		return false;
	}
	tick_events();
	if (!s_rec) return false;
	if (s_rec->sampled && tick - s_rec->last_tick < s_rec->view_every) return false;
	s_rec->now.clear();
	s_rec->owners_now.clear();
	g_capturing = true;
	return true;
}

void set_owner(const Object& o) {
	if (!s_rec) {
		return;
	}
	s_rec->owner = uid_of(o);
	s_rec->part = 0;
	s_rec->creature = o.as_creature();
	Owner owner;
	owner.uid = s_rec->owner;
	owner.family = static_cast<uint8_t>(o.family);
	owner.genus = static_cast<uint8_t>(o.genus);
	owner.species = static_cast<uint8_t>(o.species);
	owner.kind = o.as_creature() ? Owner::CREATURE : o.uid == g_engine_context.pointer->m_pointer_tool ? Owner::HAND :
				 (o.family == 2 && o.genus == 5 && o.species != 6) ? Owner::EGG : Owner::OBJECT;
	s_rec->owners_now[owner.uid] = owner;
}

void note(const ImageGallery& gallery, int32_t frame, float x, float y, int32_t z, int32_t layer) {
	if (!s_rec || !g_capturing) {
		return;
	}
	try {
		const uint32_t asset = asset_for(*s_rec, gallery, g_engine_context.world->tick);
		if (asset == ~0u) {
			return;
		}
		Item item;
		item.owner = s_rec->owner;
		item.part = s_rec->part++;
		item.asset = asset;
		item.frame = frame;
		item.x = x;
		item.y = y;
		item.z = z;
		item.layer = layer;
		s_rec->now[Key{item.owner, item.part}] = item;
	} catch (const std::exception& e) {
		fmt::print(stderr, "WARN [Recording] stopped: {}\n", e.what());
		s_rec.reset();
		g_capturing = false;
	}
}

void end_capture() {
	if (!s_rec || !g_capturing) {
		return;
	}
	g_capturing = false;
	auto& r = *s_rec;
	const uint32_t tick = g_engine_context.world->tick;
	try {
		write_view_frame(r, tick);
		std::vector<Sample> creatures;
		if (!r.sampled || tick - r.last_sample >= r.sample_every) {
			for (auto* obj : *g_engine_context.objects) {
				if (auto* c = obj->as_creature()) {
					creatures.push_back(sample_of(*c));
				}
			}
			write_samples(r, tick, creatures);
			r.last_sample = tick;
			r.sampled = true;
		}
		if (tick - r.last_world >= r.world_every) {
			flush_events(r);
			write_world(r, tick);
		}
		r.last_tick = tick;
	} catch (const std::exception& e) {
		fmt::print(stderr, "WARN [Recording] stopped: {}\n", e.what());
		r.out.close();
		s_rec.reset();
	}
}

// --- reading ---

std::vector<uint8_t> Player::read_bytes(uint64_t offset, size_t size) const {
	if (offset > m_file_size || size > m_file_size - offset) throw Exception("The recording is truncated");
	std::vector<uint8_t> bytes(size);
	m_input.clear(); m_input.seekg(static_cast<std::streamoff>(offset));
	if (size) m_input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
	if (!m_input) throw Exception("Couldn't read the recording");
	return bytes;
}

Player::Player(const fs::path& file)
	: m_file(file), m_input(file, std::ios::binary) {
	if (!m_input) throw Exception(fmt::format("Couldn't open {}", file.string()));
	m_file_size = fs::file_size(file);
	if (m_file_size < 16) throw Exception("The recording header is truncated");
	const auto header_bytes = read_bytes(0, 16);
	if (std::memcmp(header_bytes.data(), MAGIC, 8) != 0) throw Exception(fmt::format("{} isn't a recording", file.filename().string()));
	In header{header_bytes.data() + 8, header_bytes.data() + 16};
	m_version = header.u32();
	if (m_version > VERSION) throw Exception("This recording was made by a newer version of the game");
	std::vector<Chunk> chunks;
	bool indexed = false;
	if (m_file_size >= 32) {
		const auto tail = read_bytes(m_file_size - 16, 16);
		if (std::memcmp(tail.data(), END, 8) == 0) {
			In end{tail.data() + 8, tail.data() + 16};
			const uint64_t at = end.u64();
			if (at <= m_file_size - 16) {
				const auto h = read_bytes(at, 16); In head{h.data(), h.data()+h.size()};
				if (head.u32() == INDX) {
					const auto raw = inflate(Chunk{INDX,0,0,at}); In index{raw.data(),raw.data()+raw.size()};
					const auto count=index.var();
					if (count > raw.size()) throw Exception("Invalid recording index count");
					for (uint64_t i=0;i<count;++i) {
						Chunk c; c.type=index.u32(); c.tick=index.var32(); c.last=index.var32(); c.offset=index.var();
						if(c.offset > m_file_size - 16) throw Exception("Invalid recording chunk offset");
						chunks.push_back(c);
					}
					indexed=true;
				}
			}
		}
	}
	if (!indexed) {
		uint64_t offset=16;
		while(offset <= m_file_size - 16) {
			const auto h=read_bytes(offset,16); if(std::memcmp(h.data(),END,8)==0)break;
			In head{h.data(),h.data()+h.size()};const auto type=head.u32(),stored=head.u32();(void)head.u32();const auto tick=head.u32();
			if(stored > m_file_size-offset-16)break;
			chunks.push_back({type,tick,UINT32_MAX,offset}); offset+=16+stored;
		}
	}

	m_chunks = chunks;
	for (const auto& c : chunks) {
		if (c.type == INFO) {
			const auto raw = inflate(c);
			In i{raw.data(), raw.data() + raw.size()};
			const auto n = i.var();
			for (uint64_t k = 0; k < n; ++k) {
				auto key = i.str();
				m_info[key] = i.str();
			}
		} else if (c.type == ASET) {
			const auto raw = inflate(c);
			In i{raw.data(), raw.data() + raw.size()};
			Asset a;
			a.id = i.var32();
			a.name = i.str();
			if (m_version >= 2 && i.u8() == 1) {
				a.from_game = true;
				a.origin.absolute_base = static_cast<int32_t>(i.svar());
				a.absolute_base = a.origin.absolute_base;
				a.origin.image_count = static_cast<int32_t>(i.var());
				a.origin.background = a.background = i.u8() != 0;
				a.origin.remapped = i.u8() != 0;
				if (a.origin.remapped) {
					std::memcpy(a.origin.remap.data(), i.bytes(256), 256);
				}
				const auto files = static_cast<size_t>(i.var());
				for (size_t k = 0; k < files; ++k) {
					a.origin.files.push_back(i.str());
					a.md5.push_back(i.str());
				}
				if (m_assets.size() <= a.id) {
					m_assets.resize(a.id + 1);
				}
				m_assets[a.id] = std::move(a);
				continue;
			}
			a.absolute_base = static_cast<int32_t>(i.svar());
			a.background = i.u8() != 0;
			a.offsets.resize(static_cast<size_t>(i.var()));
			for (auto& v : a.offsets) {
				v = static_cast<int32_t>(i.svar());
			}
			const auto count = static_cast<size_t>(i.var());
			shared_array<Color> palette;
			std::vector<uint8_t> palette_bytes;
			for (size_t k = 0; k < count; ++k) {
				Image image;
				image.width = static_cast<int32_t>(i.var());
				image.height = static_cast<int32_t>(i.var());
				image.format = static_cast<imageformat>(i.u8());
				const size_t n = static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * bytes_per_pixel(image.format);
				const uint8_t* pixels = i.bytes(n);
				image.data = shared_array<uint8_t>(pixels, pixels + n);
				const uint8_t* key = i.bytes(4);
				image.colorkey = Color{key[0], key[1], key[2], key[3]};
				if (image.format == if_index8) {
					const uint8_t* p = i.bytes(1024);
					// most of a file's images share one palette
					if (!palette || std::memcmp(palette_bytes.data(), p, 1024) != 0) {
						palette = shared_array<Color>(256);
						for (size_t c2 = 0; c2 < 256; ++c2) {
							palette[static_cast<ptrdiff_t>(c2)] = Color{p[c2 * 4], p[c2 * 4 + 1], p[c2 * 4 + 2], p[c2 * 4 + 3]};
						}
						palette_bytes.assign(p, p + 1024);
					}
					image.palette = palette;
				}
				a.images.push_back(std::move(image));
			}
			if (m_assets.size() <= a.id) {
				m_assets.resize(a.id + 1);
			}
			m_assets[a.id] = std::move(a);
		} else if (c.type == EVNT) {
			const auto raw = inflate(c);
			In i{raw.data(), raw.data() + raw.size()};
			const auto n = i.var();
			for (uint64_t k = 0; k < n; ++k) {
				Event e;
				e.tick = i.var32();
				e.kind = i.u8();
				e.creature = i.u32();
				e.text = i.str();
				m_events.push_back(std::move(e));
			}
		} else if (c.type == VIEW) {
			m_views.push_back(c);
		} else if (c.type == CREA) {
			m_samples.push_back(c);
		} else if (c.type == SNAP || c.type == DLTA) {
			m_worlds.push_back(c);
		}
	}
	if (m_views.empty()) {
		throw Exception(fmt::format("{} has nothing recorded in it", file.filename().string()));
	}
	m_first = m_views.front().tick;
	// the last tick: the last run's, decoded if the recording wasn't finished
	if (m_views.back().last == UINT32_MAX) {
		const auto& frames = decode_view(m_views.back());
		m_views.back().last = frames.empty() ? m_views.back().tick : frames.back().first;
	}
	m_last = m_views.back().last;
	for (size_t k = 0; k + 1 < m_views.size(); ++k) {
		if (m_views[k].last == UINT32_MAX) {
			m_views[k].last = m_views[k + 1].tick - 1;
		}
	}
	for (size_t k = 0; k < m_samples.size(); ++k) {
		if (m_samples[k].last == UINT32_MAX) {
			m_samples[k].last = k + 1 < m_samples.size() ? m_samples[k + 1].tick - 1 : m_last;
		}
	}
	std::sort(m_events.begin(), m_events.end(), [](const Event& a, const Event& b) { return a.tick < b.tick; });
}

std::vector<uint8_t> Player::inflate(const Chunk& c) const {
    const auto header_bytes = read_bytes(c.offset, 16);
    In header{header_bytes.data(), header_bytes.data() + header_bytes.size()};
    if (header.u32() != c.type) throw Exception("The recording index points to a different chunk");
    const uint32_t stored = header.u32(), size = header.u32();
    (void)header.u32();
    constexpr uint32_t capacity = 512u * 1024u * 1024u;
    if (size > capacity || stored > capacity + 1024u * 1024u) throw Exception("The recording chunk is too large");
    const auto bytes = read_bytes(c.offset + 16, stored);
    std::vector<uint8_t> raw(size);
    uLongf got = size;
    if (uncompress(raw.data(), &got, bytes.data(), stored) != Z_OK || got != size)
        throw Exception("The recording is damaged (a chunk won't inflate)");
    return raw;
}

const Asset* Player::background() const {
	for (const auto& a : m_assets) {
		if (a.background) {
			return &a;
		}
	}
	return nullptr;
}

const Player::Chunk* Player::run_for(const std::vector<Chunk>& runs, uint32_t tick) const {
	auto it = std::upper_bound(runs.begin(), runs.end(), tick, [](uint32_t t, const Chunk& c) { return t < c.tick; });
	if (it == runs.begin()) {
		return runs.empty() ? nullptr : &runs.front();
	}
	return &*(it - 1);
}

const Player::Frames& Player::decode_view(const Chunk& c) {
	for (auto& d : m_decoded) {
		if (d.offset == c.offset) {
			d.used = ++m_uses;
			return d.frames;
		}
	}
	// in place of the one used least lately
	Decoded& d = m_decoded[0].used <= m_decoded[1].used ? m_decoded[0] : m_decoded[1];
	d.offset = ~0ull;
	d.frames.clear();
	auto& frames = d.frames;
	const auto raw = inflate(c);
	In in{raw.data(), raw.data() + raw.size()};
	std::map<Key, Item> state;
	const auto count = in.var();
	for (uint64_t f = 0; f < count; ++f) {
		const uint32_t tick = c.tick + in.var32();
		const auto changed = in.var();
		for (uint64_t k = 0; k < changed; ++k) {
			Key key;
			key.owner = in.u32();
			key.part = in.var32();
			Item& item = state[key];
			item.owner = key.owner;
			item.part = key.part;
			const uint8_t what = in.u8();
			if (what & 32) {
				item = Item{key.owner, key.part, 0, 0, 0, 0, 0};
			}
			if (what & 1) {
				item.asset = in.var32();
			}
			if (what & 2) {
				item.frame = static_cast<int32_t>(in.var32());
			}
			if (what & 4) {
				item.x = static_cast<float>(sixteenths(item.x) + in.svar()) / 16;
			}
			if (what & 8) {
				item.y = static_cast<float>(sixteenths(item.y) + in.svar()) / 16;
			}
			if (what & 16) {
				item.z = static_cast<int32_t>(item.z + in.svar());
			}
			if (m_version >= 3 && (what & 64)) item.layer = static_cast<int32_t>(in.svar());
		}
		const auto removed = in.var();
		for (uint64_t k = 0; k < removed; ++k) {
			Key key;
			key.owner = in.u32();
			key.part = in.var32();
			state.erase(key);
		}
		const auto owners = in.var();
		for (uint64_t k = 0; k < owners; ++k) {
			Owner o;
			o.uid = in.u32();
			o.kind = in.u8();
			o.family = in.u8();
			o.genus = in.u8();
			o.species = in.u8();
			m_owners[o.uid] = o;
		}
		std::vector<Item> items;
		items.reserve(state.size());
		for (const auto& [key, item] : state) {
			items.push_back(item);
		}
		frames.emplace_back(tick, std::move(items));
	}
	d.offset = c.offset;
	d.used = ++m_uses;
	return d.frames;
}

void Player::decode_creatures(const Chunk& c) {
	if (m_sample_offset == c.offset) {
		return;
	}
	const auto raw = inflate(c);
	In in{raw.data(), raw.data() + raw.size()};
	m_sampled.clear();
	std::map<uint32_t, std::vector<uint8_t>> previous;
	const auto count = in.var();
	for (uint64_t s = 0; s < count; ++s) {
		const uint32_t tick = c.tick + in.var32();
		const auto creatures = in.var();
		std::vector<Sample> samples;
		for (uint64_t k = 0; k < creatures; ++k) {
			const uint32_t uid = in.u32();
			auto& before = previous[uid];
			std::vector<uint8_t> body;
			if (in.u8()) {
				const uint8_t* x = in.bytes(before.size());
				body.resize(before.size());
				for (size_t i = 0; i < body.size(); ++i) {
					body[i] = static_cast<uint8_t>(x[i] ^ before[i]);
				}
			} else {
				const auto n = static_cast<size_t>(in.var());
				const uint8_t* p = in.bytes(n);
				body.assign(p, p + n);
			}
			In b{body.data(), body.data() + body.size()};
			Sample sample = read_sample(b, m_version);
			sample.uid = uid;
			samples.push_back(std::move(sample));
			before = std::move(body);
		}
		m_sampled.emplace_back(tick, std::move(samples));
	}
	m_sample_offset = c.offset;
}

const std::vector<Item>& Player::items_at(uint32_t tick) {
	const Chunk* run = run_for(m_views, tick);
	if (!run) {
		return m_none;
	}
	const auto& frames = decode_view(*run);
	auto it = std::upper_bound(frames.begin(), frames.end(), tick, [](uint32_t t, const auto& f) { return t < f.first; });
	if (it == frames.begin()) {
		return frames.empty() ? m_none : frames.front().second;
	}
	return (it - 1)->second;
}

void Player::items_between(double position, std::vector<Item>& out) {
	position = std::clamp(position, static_cast<double>(m_first), static_cast<double>(m_last));
	const uint32_t a = shown_tick(static_cast<uint32_t>(position));
	out = items_at(a);
	const uint32_t b = next_tick(a);
	if (b <= a || position <= a) {
		return;
	}
	const auto f = static_cast<float>(std::min(1.0, (position - a) / (b - a)));
	const auto& next = items_at(b);
	// both in owner order: walk them together
	size_t j = 0;
	for (auto& item : out) {
		while (j < next.size() && Key{next[j].owner, next[j].part} < Key{item.owner, item.part}) {
			j++;
		}
		if (j < next.size() && next[j].owner == item.owner && next[j].part == item.part) {
			const float dx = next[j].x - item.x, dy = next[j].y - item.y;
			// a jump (a move across the world, or round its edge) isn't smoothed
			if (std::abs(dx) < 48 && std::abs(dy) < 48) {
				item.x += dx * f;
				item.y += dy * f;
			}
		}
	}
}

uint32_t Player::shown_tick(uint32_t tick) {
	const Chunk* run = run_for(m_views, tick);
	if (!run) {
		return m_first;
	}
	const auto& frames = decode_view(*run);
	auto it = std::upper_bound(frames.begin(), frames.end(), tick, [](uint32_t t, const auto& f) { return t < f.first; });
	return it == frames.begin() ? (frames.empty() ? run->tick : frames.front().first) : (it - 1)->first;
}

uint32_t Player::next_tick(uint32_t tick) {
	if (tick >= m_last) {
		return m_last;
	}
	const Chunk* run = run_for(m_views, tick);
	const auto& frames = decode_view(*run);
	auto it = std::upper_bound(frames.begin(), frames.end(), tick, [](uint32_t t, const auto& f) { return t < f.first; });
	if (it != frames.end()) {
		return it->first;
	}
	// the next run's first
	auto next = std::upper_bound(m_views.begin(), m_views.end(), tick, [](uint32_t t, const Chunk& c) { return t < c.tick; });
	return next == m_views.end() ? m_last : next->tick;
}

uint32_t Player::previous_tick(uint32_t tick) {
	if (tick <= m_first) {
		return m_first;
	}
	const uint32_t shown = shown_tick(tick);
	if (shown < tick) {
		return shown;
	}
	return shown_tick(tick - 1);
}

const Owner* Player::owner(uint32_t uid) const {
	auto it = m_owners.find(uid);
	return it == m_owners.end() ? nullptr : &it->second;
}

const std::vector<Sample>& Player::creatures_at(uint32_t tick) {
	const Chunk* run = run_for(m_samples, tick);
	if (!run) {
		return m_nobody;
	}
	decode_creatures(*run);
	auto it = std::upper_bound(m_sampled.begin(), m_sampled.end(), tick, [](uint32_t t, const auto& s) { return t < s.first; });
	if (it == m_sampled.begin()) {
		return m_sampled.empty() ? m_nobody : m_sampled.front().second;
	}
	return (it - 1)->second;
}

std::vector<uint8_t> Player::world_at(uint32_t tick, uint32_t* at) {
	const Chunk* c = run_for(m_worlds, tick);
	if (!c) {
		return {};
	}
	if (at) {
		*at = c->tick;
	}
	const auto selected = static_cast<size_t>(c - m_worlds.data());
	size_t first = selected;
	while (first > 0 && m_worlds[first].type != SNAP) --first;
	if (m_worlds[first].type != SNAP || selected - first > 11) throw Exception("Missing recording checkpoint base");
	auto world = inflate(m_worlds[first]);
	for (size_t i=first+1;i<=selected;++i) {
		const auto raw=inflate(m_worlds[i]);
		In in{raw.data(),raw.data()+raw.size()};
		if(in.u32()!=m_worlds[i-1].tick)throw Exception("Mismatched checkpoint base");
		world=RecordingCompression::apply(world,std::vector<uint8_t>(in.p,in.end));
	}
	return world;
}

ConversionStats convert_copy(const fs::path& input, const fs::path& output, bool compact,
    const std::function<void(uint64_t, uint64_t)>& progress) {
    if (fs::exists(fs::symlink_status(output))) throw Exception("Output already exists; choose a new filename");
    const auto modified = fs::last_write_time(input);
    Player source(input);
    ConversionStats stats;
    stats.input_bytes = source.m_file_size;
    stats.events = source.events().size();
    // An exclusively created directory owns all partial output. Publish with an
    // exclusive hard link only after successful close and independent validation.
    fs::path staging;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        auto candidate = output;
        candidate += fmt::format(".converting-{}-{}", std::chrono::steady_clock::now().time_since_epoch().count(), attempt);
        if (fs::create_directory(candidate)) { staging = candidate; break; }
    }
    if (staging.empty()) throw Exception("Couldn't create a conversion staging directory");
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{staging};
    Recorder target;
    target.path = staging / "recording.c1rec";
    target.first_tick = source.first_tick();
    target.last_tick = source.last_tick();
    target.out.open(target.path, std::ios::binary | std::ios::trunc);
    if (!target.out) throw Exception("Couldn't create the compact recording");
    target.out.write(MAGIC, 8);
    Out header; header.u32(VERSION); header.u32(0);
    target.out.write(reinterpret_cast<const char*>(header.b.data()), 8);
    target.offset = 16;
    auto metadata = source.info();
    metadata["recording profile"] = compact ? "Compact (converted)" : "Original detail (converted)";
    if (compact) {
        metadata["visual interval ticks"] = "4";
        metadata["biology interval ticks"] = "64";
        metadata["checkpoint interval ticks"] = "18000";
    } else {
        metadata.emplace("visual interval ticks", "1");
        metadata.emplace("biology interval ticks", "16");
        metadata.emplace("checkpoint interval ticks", "3000");
    }
    metadata["converted from"] = input.filename().string();
    Out info; info.var(metadata.size());
    for (const auto& [key, value] : metadata) { info.str(key); info.str(value); }
    write_chunk(target, INFO, source.first_tick(), source.first_tick(), info.b);
    uint32_t last_picture = 0, last_sample = 0, last_checkpoint = 0;
    bool have_picture = false, have_sample = false, have_checkpoint = false;
    const auto final_sample_run = source.m_samples.empty() ? UINT64_MAX : source.m_samples.back().offset;
    const auto final_checkpoint = source.m_worlds.empty() ? UINT64_MAX : source.m_worlds.back().offset;
    for (const auto& chunk : source.m_chunks) {
        if (chunk.type == INFO || chunk.type == INDX) continue;
        if (chunk.type == VIEW) {
            const auto& frames = source.decode_view(chunk);
            for (const auto& [tick, items] : frames) {
                if (compact && have_picture && tick - last_picture < 4 && tick != source.last_tick()) continue;
                target.now.clear(); target.owners_now.clear();
                for (const auto& item : items) {
                    target.now[{item.owner, item.part}] = item;
                    const auto* owner = source.owner(item.owner);
                    if (!owner) throw Exception("Missing owner in recording picture");
                    target.owners_now[item.owner] = *owner;
                }
                write_view_frame(target, tick);
                have_picture = true; last_picture = tick; ++stats.pictures;
            }
        } else if (chunk.type == CREA) {
            source.decode_creatures(chunk);
            for (const auto& [tick, samples] : source.m_sampled) {
                const bool final = chunk.offset == final_sample_run && tick == source.m_sampled.back().first;
                if (compact && have_sample && tick - last_sample < 64 && !final) continue;
                write_samples(target, tick, samples);
                have_sample = true; last_sample = tick; ++stats.samples;
            }
        } else if (chunk.type == SNAP || chunk.type == DLTA) {
            if (compact && have_checkpoint && chunk.tick - last_checkpoint < 18000 && chunk.offset != final_checkpoint) continue;
            const auto world = source.world_at(chunk.tick);
            if (world.empty()) throw Exception("Missing recording checkpoint");
            write_world_bytes(target, chunk.tick, world);
            have_checkpoint = true; last_checkpoint = chunk.tick; ++stats.checkpoints;
        } else if (chunk.type == MAP || chunk.type == ASET || chunk.type == EVNT) {
            auto raw = source.inflate(chunk);
            if (chunk.type == ASET && source.m_version == 1) {
                In prefix{raw.data(), raw.data() + raw.size()};
                (void)prefix.var(); (void)prefix.str();
                raw.insert(raw.begin() + (prefix.p - raw.data()), 0); // v2+ embedded-image tag
            }
            write_chunk(target, chunk.type, chunk.tick, chunk.last, raw);
        } else {
            throw Exception("Unknown recording chunk; conversion stopped without changing the original");
        }
        if (progress) progress(chunk.offset, stats.input_bytes);
    }
    if (!have_picture || !finish(target)) throw Exception("Couldn't finish the converted recording");
    {
        Player check(target.path);
        if (check.first_tick() != source.first_tick() || check.last_tick() != source.last_tick() || check.events().size() != stats.events)
            throw Exception("Converted recording failed timeline/event validation");
        for (size_t i = 0; i < stats.events; ++i) {
            const auto& a = source.events()[i]; const auto& b = check.events()[i];
            if (a.tick != b.tick || a.kind != b.kind || a.creature != b.creature || a.text != b.text)
                throw Exception("Converted recording changed a life-event record");
        }
        if (have_checkpoint && check.world_at(last_checkpoint) != target.previous_world)
            throw Exception("Converted recording failed checkpoint validation");
        (void)check.items_at(check.first_tick());
        (void)check.items_at(check.last_tick());
    }
    stats.output_bytes = fs::file_size(target.path);
    if (progress) progress(stats.input_bytes, stats.input_bytes);
    if (fs::file_size(input) != stats.input_bytes || fs::last_write_time(input) != modified)
        throw Exception("Source recording changed during conversion; stop recording before trying again");
    fs::create_hard_link(target.path, output); // never replaces an existing path, including a symlink
    return stats;
}

std::string md5_hex(const uint8_t* data, size_t size) {
	Md5 md5;
	md5.add(data, size);
	return md5.hex();
}

const char* life_stage_name(uint8_t stage) {
	static const char* names[] = {"Baby", "Child", "Adolescent", "Youth", "Adult", "Old", "Senile"};
	return stage < 7 ? names[stage] : "Unknown";
}

} // namespace Recording

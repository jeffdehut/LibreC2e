#include "C2Cob.h"

#include "BreedLibrary.h"
#include "C2Scripts.h"
#include "C2ScriptFixes.h"
#include "EngineContext.h"
#include "PersistentFile.h"
#include "PointerManager.h"
#include "common/Ascii.h"
#include "common/Exception.h"
#include "common/case_insensitive_filesystem.h"
#include "objects/ObjectManager.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fmt/core.h>
#include <fstream>
#include <map>
#include <sstream>
#include <zlib.h>

namespace fs = std::filesystem;

namespace C2Cob {

namespace {

constexpr uint16_t INFINITE_QUANTITY = 65535; // C2-COB-003

struct BundledFile {
	int32_t kind = 0;
	std::string name;
	std::vector<uint8_t> data;
};

struct Parsed {
	std::vector<Agent> agents;
	std::vector<BundledFile> files;
};

[[noreturn]] void bad_format(const std::string& name) {
	throw Exception(name + " unexpected file format");
}

class Cursor {
  public:
	Cursor(const uint8_t* data, size_t size, const std::string& name)
		: m_data(data), m_size(size), m_name(name) {}
	size_t left() const { return m_size - m_pos; }
	bool done() const { return m_pos >= m_size; }
	uint16_t u16() {
		need(2);
		const uint16_t v = static_cast<uint16_t>(m_data[m_pos] | (m_data[m_pos + 1] << 8));
		m_pos += 2;
		return v;
	}
	uint32_t u32() {
		need(4);
		const uint32_t v = static_cast<uint32_t>(m_data[m_pos]) | (static_cast<uint32_t>(m_data[m_pos + 1]) << 8) | (static_cast<uint32_t>(m_data[m_pos + 2]) << 16) | (static_cast<uint32_t>(m_data[m_pos + 3]) << 24);
		m_pos += 4;
		return v;
	}
	void skip(size_t n) {
		need(n);
		m_pos += n;
	}
	std::string text() {
		size_t end = m_pos;
		while (end < m_size && m_data[end] != 0) {
			++end;
		}
		if (end >= m_size) {
			bad_format(m_name); // no terminating NUL
		}
		std::string s(reinterpret_cast<const char*>(m_data + m_pos), end - m_pos);
		m_pos = end + 1;
		return s;
	}
	const uint8_t* take(size_t n) {
		need(n);
		const uint8_t* p = m_data + m_pos;
		m_pos += n;
		return p;
	}

  private:
	void need(size_t n) const {
		if (n > m_size - m_pos) {
			bad_format(m_name);
		}
	}
	const uint8_t* m_data;
	size_t m_size;
	size_t m_pos = 0;
	std::string m_name;
};

Agent parse_agent(const uint8_t* data, size_t size, const std::string& name) {
	Cursor c(data, size, name);
	Agent a;
	const uint16_t quantity = c.u16();
	a.quantity = quantity == INFINITE_QUANTITY ? -1 : quantity;
	a.last_used = c.u32();
	a.reuse_interval = static_cast<int32_t>(c.u32());
	c.skip(16); // reserved
	a.name = c.text();
	a.description = c.text();
	a.install = c.text();
	a.remove = c.text();
	const uint16_t scripts = c.u16();
	for (uint16_t i = 0; i < scripts; ++i) {
		a.event_scripts.push_back(c.text());
	}
	const uint16_t deps = c.u16();
	for (uint16_t i = 0; i < deps; ++i) {
		Dependency d;
		d.kind = c.u16();
		d.name = c.text();
		a.dependencies.push_back(std::move(d));
	}
	const uint16_t w = c.u16(), h = c.u16();
	const size_t pixels = static_cast<size_t>(w) * h;
	if (pixels * 2 > c.left()) {
		bad_format(name);
	}
	a.thumbnail.width = w;
	a.thumbnail.height = h;
	const uint8_t* p = c.take(pixels * 2);
	a.thumbnail.pixels.resize(pixels);
	for (size_t i = 0; i < pixels; ++i) {
		a.thumbnail.pixels[i] = static_cast<uint16_t>(p[2 * i] | (p[2 * i + 1] << 8));
	}
	// the payload ends exactly after the last pixel in every shipped file (C2-COB-003); trailing
	// bytes are tolerated
	return a;
}

BundledFile parse_file(const uint8_t* data, size_t size, const std::string& name) {
	Cursor c(data, size, name);
	BundledFile f;
	f.kind = c.u16();
	c.u32(); // reserved
	const uint32_t data_size = c.u32();
	f.name = c.text();
	if (data_size > c.left()) {
		bad_format(name);
	}
	const uint8_t* p = c.take(data_size);
	f.data.assign(p, p + data_size);
	return f;
}

Parsed parse(const std::vector<uint8_t>& bytes, const std::string& name) {
	if (bytes.size() < 4 || std::memcmp(bytes.data(), "cob2", 4) != 0) {
		throw Exception(name + " isn't an agent file for Creatures 2");
	}
	Parsed out;
	Cursor c(bytes.data() + 4, bytes.size() - 4, name);
	while (!c.done()) {
		const std::string tag(reinterpret_cast<const char*>(c.take(4)), 4);
		const uint32_t length = c.u32(); // the payload only (C2-COB-002)
		if (length > c.left()) {
			bad_format(name);
		}
		const uint8_t* payload = c.take(length);
		if (tag == "agnt") {
			Agent a = parse_agent(payload, length, name);
			a.index = out.agents.size();
			out.agents.push_back(std::move(a));
		} else if (tag == "file") {
			out.files.push_back(parse_file(payload, length, name));
		} else if (tag == "auth") {
			// author, date and version: not needed to inject (C2-COB-011)
		} else {
			bad_format(name);
		}
	}
	if (out.agents.empty()) {
		bad_format(name);
	}
	return out;
}

std::vector<uint8_t> slurp(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		throw Exception("Error reading file " + path.string());
	}
	return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool inflate_all(const uint8_t* data, size_t size, std::vector<uint8_t>& out) {
	z_stream z{};
	if (inflateInit2(&z, 15 + 32) != Z_OK) { // zlib or gzip, whichever it is
		return false;
	}
	z.next_in = const_cast<Bytef*>(data);
	z.avail_in = static_cast<uInt>(size);
	out.clear();
	std::vector<uint8_t> chunk(1 << 16);
	int rc;
	do {
		z.next_out = chunk.data();
		z.avail_out = static_cast<uInt>(chunk.size());
		rc = inflate(&z, Z_NO_FLUSH);
		if (rc != Z_OK && rc != Z_STREAM_END) {
			inflateEnd(&z);
			return false;
		}
		out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(chunk.size() - z.avail_out));
	} while (rc != Z_STREAM_END);
	inflateEnd(&z);
	return true;
}

// ---- the state kept for each agent (C2-KIT-070) ----

struct State {
	int32_t original_quantity = -1;
	int32_t quantity = -1;
	uint32_t last_used = 0;
};

fs::path agents_folder() {
	return BreedLibrary::folder().parent_path() / "Agents";
}

std::string state_key(const fs::path& file, size_t index) {
	return to_ascii_lowercase(file.filename().string()) + "\t" + std::to_string(index);
}

std::map<std::string, State> load_state() {
	std::map<std::string, State> states;
	std::ifstream in(agents_folder() / "state.txt");
	std::string line;
	while (std::getline(in, line)) {
		// <file name> TAB <index> TAB <original quantity> TAB <quantity> TAB <last use>
		std::vector<std::string> parts;
		std::stringstream ss(line);
		std::string part;
		while (std::getline(ss, part, '\t')) {
			parts.push_back(part);
		}
		if (parts.size() != 5) {
			continue;
		}
		try {
			State s;
			s.original_quantity = std::stoi(parts[2]);
			s.quantity = std::stoi(parts[3]);
			s.last_used = static_cast<uint32_t>(std::stoul(parts[4]));
			states[parts[0] + "\t" + parts[1]] = s;
		} catch (...) {
		}
	}
	return states;
}

void save_state(const std::map<std::string, State>& states) {
	std::string text;
	for (const auto& [key, s] : states) {
		text += fmt::format("{}\t{}\t{}\t{}\n", key, s.original_quantity, s.quantity, s.last_used);
	}
	write_persistent_file(agents_folder() / "state.txt", text);
}

// the state of an agent the file's own values may differ from; ignored if the file's quantity
// is not the one the state was made from (a different agent under the same name)
void apply_state(Agent& a, const std::map<std::string, State>& states) {
	auto it = states.find(state_key(a.file, a.index));
	if (it != states.end() && it->second.original_quantity == a.quantity) {
		a.quantity = it->second.quantity;
		a.last_used = it->second.last_used;
	}
}

uint32_t now_seconds() {
	return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

Object* hand() {
	return g_engine_context.objects->try_get(g_engine_context.pointer->m_pointer_tool);
}

bool run_script(const std::string& text, bool as_install = false) {
	if (text.empty()) {
		return true;
	}
	// the scripts of the files lack a closing endm (C2-COB-005); add one to what runs
	auto trimmed = text;
	while (!trimmed.empty() && (trimmed.back() == ',' || trimmed.back() == ' ' || trimmed.back() == '\r' || trimmed.back() == '\n')) {
		trimmed.pop_back();
	}
	if (to_ascii_lowercase(trimmed.size() >= 4 ? trimmed.substr(trimmed.size() - 4) : "") != "endm") {
		trimmed += ",endm";
	}
	if (as_install) {
		return C2Scripts::run_install(trimmed, hand()); // C2-FIX-152
	}
	C2Scripts::run_text(trimmed, hand());
	return true;
}

bool safe_name(const std::string& name) {
	return !name.empty() && name.find('/') == std::string::npos && name.find('\\') == std::string::npos && name.find("..") == std::string::npos && name.find(':') == std::string::npos;
}

const BundledFile* bundled(const Parsed& parsed, const std::string& name) {
	for (const auto& f : parsed.files) {
		if (to_ascii_lowercase(f.name) == to_ascii_lowercase(name)) { // C2-COB-007
			return &f;
		}
	}
	return nullptr;
}

fs::path game_file(PathType type, const std::string& name) {
	return g_engine_context.paths->find_path(type, name);
}

bool same_content(const fs::path& path, const std::vector<uint8_t>& data) {
	try {
		return slurp(path) == data;
	} catch (...) {
		return false;
	}
}

} // namespace

std::vector<Agent> read_bytes(const std::vector<uint8_t>& bytes, const std::string& name) {
	if (bytes.size() >= 4 && std::memcmp(bytes.data(), "cob2", 4) == 0) {
		return parse(bytes, name).agents;
	}
	return parse(decompress(bytes), name).agents;
}

std::vector<Agent> read(const fs::path& path) {
	auto agents = read_bytes(slurp(path), path.filename().string());
	const auto states = load_state();
	for (auto& a : agents) {
		a.file = path;
		apply_state(a, states);
	}
	return agents;
}

uint32_t seconds_left(const Agent& a, uint32_t now) {
	if (a.reuse_interval <= 0 || a.last_used == 0) {
		return 0;
	}
	const uint64_t ready = static_cast<uint64_t>(a.last_used) + static_cast<uint64_t>(a.reuse_interval);
	return ready > now ? static_cast<uint32_t>(ready - now) : 0;
}

std::string time_left_text(uint32_t seconds) {
	if (seconds >= 86400) {
		return fmt::format("{} Day(s)", seconds / 86400);
	}
	if (seconds >= 3600) {
		return fmt::format("{} Hour(s) {} Minute(s) {} Second(s)", seconds / 3600, seconds / 60 % 60, seconds % 60);
	}
	return fmt::format("{} Minute(s) {} Second(s)", seconds / 60, seconds % 60);
}

std::string unusable(const Agent& a, uint32_t now) {
	if (a.quantity == 0) {
		return "No uses remain";
	}
	if (const uint32_t left = seconds_left(a, now)) {
		return "Not ready for use again: " + time_left_text(left);
	}
	return "";
}

bool inject(const Agent& agent, std::string& why) {
	why.clear();
	Parsed parsed;
	try {
		parsed = parse(slurp(agent.file), agent.file.filename().string());
	} catch (const std::exception& e) {
		why = e.what();
		return false;
	}
	if (agent.index >= parsed.agents.size()) {
		why = agent.file.filename().string() + " unexpected file format";
		return false;
	}
	const Agent& stored = parsed.agents[agent.index];

	// the state is read again: a list shown earlier may be stale
	auto states = load_state();
	Agent current = stored;
	current.file = agent.file;
	current.index = agent.index;
	apply_state(current, states);
	const uint32_t now = now_seconds();
	if (auto reason = unusable(current, now); !reason.empty()) {
		why = reason;
		return false;
	}

	// 1. every dependency exists: bundled, or already in Images / Sounds (C2-COB-020)
	struct Write {
		const BundledFile* file;
		PathType type;
	};
	std::vector<Write> writes;
	for (const auto& d : stored.dependencies) {
		const PathType type = d.kind == 1 ? PATH_TYPE_SOUND : PATH_TYPE_IMAGE;
		if (const BundledFile* f = bundled(parsed, d.name)) {
			if (!safe_name(f->name)) {
				why = "unexpected file format";
				return false;
			}
			writes.push_back({f, f->kind == 1 ? PATH_TYPE_SOUND : PATH_TYPE_IMAGE});
		} else if (game_file(type, d.name).empty()) {
			why = "Missing file: " + d.name;
			return false;
		}
	}
	for (const auto& s : stored.event_scripts) {
		if (s.compare(0, 4, "scrp") != 0) {
			why = "unexpected file format";
			return false;
		}
	}

	// 2. make the bundled files available. The game's folders are not written: they go to the
	// engine's data folder. A file the game already has is not replaced: if the content is the
	// same there is nothing to do, if it differs the game's own stays and a warning is printed
	// (C2-COB-062 would replace it after warning; here the game's files are never touched).
	for (const auto& w : writes) {
		const auto existing = game_file(w.type, w.file->name);
		if (!existing.empty()) {
			if (!same_content(existing, w.file->data)) {
				fmt::print("WARNING [C2Cob] {} carries {} which differs from the game's own file; keeping the game's\n", stored.name, w.file->name);
			}
			continue;
		}
		const auto folder = agents_folder() / (w.type == PATH_TYPE_SOUND ? "Sounds" : "Images");
		try {
			write_persistent_file(folder / w.file->name, w.file->data.data(), w.file->data.size());
		} catch (const std::exception& e) {
			why = std::string("Error writing file ") + w.file->name + ": " + e.what();
			return false;
		}
	}

	// 3. the event scripts, replacing any of the same classifier and event
	for (const auto& s : stored.event_scripts) {
		if (!C2Scripts::store_event_script(s)) {
			fmt::print("WARNING [C2Cob] {}: an event script was not stored\n", stored.name);
		}
	}
	// 4. the install script, once
	if (!run_script(C2ScriptFixes::patch_install(stored.install), true)) {
		why = "The install script of " + stored.name + " failed, and what it made was removed"; // C2-FIX-152; 247, 251, 280 patch it
		return false;
	}

	// the use is counted (C2-KIT-070)
	State& st = states[state_key(agent.file, agent.index)];
	st.original_quantity = stored.quantity;
	st.quantity = current.quantity > 0 ? current.quantity - 1 : current.quantity;
	st.last_used = now;
	try {
		save_state(states);
	} catch (const std::exception& e) {
		fmt::print("WARNING [C2Cob] could not keep the use of {}: {}\n", stored.name, e.what());
	}
	fmt::print("* Injected {:?} ({} event scripts)\n", stored.name, stored.event_scripts.size());
	return true;
}

void remove(const Agent& agent) {
	std::string script = agent.remove;
	if (script.empty()) {
		// the Agent may be a copy without the scripts; the file is the authority
		try {
			auto parsed = parse(slurp(agent.file), agent.file.filename().string());
			if (agent.index < parsed.agents.size()) {
				script = parsed.agents[agent.index].remove;
			}
		} catch (...) {
		}
	}
	run_script(script);
}

fs::path find_dependency(PathType type, const std::string& name) {
	if (name.empty() || !safe_name(name) || (type != PATH_TYPE_IMAGE && type != PATH_TYPE_SOUND)) {
		return {};
	}
	std::error_code err;
	return case_insensitive_filesystem::canonical(agents_folder() / (type == PATH_TYPE_SOUND ? "Sounds" : "Images") / name, err);
}

std::vector<uint8_t> compress(const std::vector<uint8_t>& cob, bool gzip) {
	z_stream z{};
	if (deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, gzip ? 15 + 16 : 15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
		throw Exception("Error allocating memory");
	}
	std::vector<uint8_t> out(deflateBound(&z, static_cast<uLong>(cob.size())) + 64);
	z.next_in = const_cast<Bytef*>(cob.data());
	z.avail_in = static_cast<uInt>(cob.size());
	z.next_out = out.data();
	z.avail_out = static_cast<uInt>(out.size());
	const int rc = deflate(&z, Z_FINISH);
	if (rc != Z_STREAM_END) {
		deflateEnd(&z);
		throw Exception("Error writing file");
	}
	out.resize(z.total_out);
	deflateEnd(&z);
	return out;
}

std::vector<uint8_t> decompress(const std::vector<uint8_t>& bytes) {
	std::vector<uint8_t> out;
	for (size_t prefix : {size_t(0), size_t(4), size_t(8)}) {
		if (bytes.size() > prefix && inflate_all(bytes.data() + prefix, bytes.size() - prefix, out) && out.size() >= 4 && std::memcmp(out.data(), "cob2", 4) == 0) {
			return out;
		}
	}
	throw Exception("isn't an agent file for Creatures 2");
}

// One agent file squeezed or let out. The new file is written and read back before the old one
// goes, so a failure leaves the original as it was. Our compressed form is gzip (.cob.gz), which
// the original's own layout may not match (C2-COB-012). Returns the status line.
std::string convert_file(const fs::path& from, bool to_compressed) {
	const auto bytes = slurp(from);
	std::vector<uint8_t> out;
	fs::path to;
	if (to_compressed) {
		read_bytes(bytes, from.filename().string()); // only a valid cob is compressed
		out = compress(bytes, true);
		to = from;
		to += ".gz";
	} else {
		out = decompress(bytes);
		auto name = from.filename().string();
		const auto lower = to_ascii_lowercase(name);
		name.resize(name.size() - (lower.ends_with(".cob.gz") ? 3 : 5));
		if (!to_ascii_lowercase(name).ends_with(".cob")) {
			name += ".cob";
		}
		to = from.parent_path() / name;
	}
	std::error_code err;
	if (fs::exists(to, err)) {
		throw Exception(to.filename().string() + " is already there");
	}
	write_persistent_file(to, out.data(), out.size());
	const auto back = slurp(to);
	const bool same = to_compressed ? decompress(back) == bytes : back == out;
	if (!same) {
		fs::remove(to, err);
		throw Exception("Error writing file " + to.filename().string());
	}
	fs::remove(from, err);
	if (err) {
		return fmt::format("Made {}, but couldn't remove {}", to.filename().string(), from.filename().string());
	}
	return to_compressed ? "Agent Compressed." : "Agent Uncompressed";
}

void test_tick(uint32_t session_ticks) {
	// testing hooks, all by environment: OPENC2_TEST_INJECT=<cob> injects every agent of the file at
	// tick 20 of the session, OPENC2_TEST_REMOVE=<cob> runs their remove scripts at tick 60, and
	// OPENC2_TEST_COUNT="<family> <genus> <species>" prints the number of such objects at ticks 10,
	// 40 and 100 (needs OPENC2_SCRIPT_REPORT=1 to show: lines "C2 DBGV @<tick> <n>")
	if (const char* c = std::getenv("OPENC2_TEST_COUNT"); c && (session_ticks == 10 || session_ticks == 40 || session_ticks == 100)) {
		C2Scripts::run_text(std::string("dbgv totl ") + c + ",endm", hand());
	}
	if (session_ticks == 20) {
		if (const char* path = std::getenv("OPENC2_TEST_INJECT")) {
			try {
				for (const auto& a : read(path)) {
					if (const char* dump = std::getenv("OPENC2_DUMP_COB")) {
						// testing: the agent's scripts, one file each
						const std::string base = std::string(dump) + "/" + fs::path(path).stem().string() + "_" + std::to_string(a.index);
						std::ofstream(base + "_install.txt") << a.install;
						std::ofstream(base + "_remove.txt") << a.remove;
						for (size_t i = 0; i < a.event_scripts.size(); ++i) {
							std::ofstream(base + "_ev" + std::to_string(i) + ".txt") << a.event_scripts[i];
						}
					}
					std::string why;
					const bool ok = inject(a, why);
					fmt::print("C2COB inject {:?}: {}\n", a.name, ok ? "ok" : why);
				}
			} catch (const std::exception& e) {
				fmt::print("C2COB inject failed: {}\n", e.what());
			}
		}
	}
	if (session_ticks == 60) {
		if (const char* path = std::getenv("OPENC2_TEST_REMOVE")) {
			try {
				for (const auto& a : read(path)) {
					remove(a);
					fmt::print("C2COB remove {:?}\n", a.name);
				}
			} catch (const std::exception& e) {
				fmt::print("C2COB remove failed: {}\n", e.what());
			}
		}
	}
}

} // namespace C2Cob

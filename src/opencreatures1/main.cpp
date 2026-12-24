#include "common/SessionProfile.h"
#include "C1MusicManager.h"
#include "BreedLibrary.h"
#include "C2Creatures.h"
#include "C2Music.h"
#include "C2Fixes.h"
#include "C2World.h"
#include "GameVersion.h"
#include "CobInjector.h"
#include "GameUI.h"
#include "UIStyle.h"
#include "Kits.h"
#include "SaveAndShare.h"
#include "UIImages.h"
#include "CreatureGenetics.h"
#include "Wolfling.h"
#include "Family.h"
#include "EggFiles.h"
#include "HdArt.h"
#include "DayNight.h"
#include "Recording.h"
#include "RecordingUI.h"
#include "C1SoundManager.h"
#include "EngineContext.h"
#include "ImageManager.h"
#include "Macro.h"
#include "MacroManager.h"
#include "MapManager.h"
#include "MessageManager.h"
#include "PathManager.h"
#include "PointerManager.h"
#include "SFCSerialization.h"
#include "ViewportManager.h"
#include "WorldState.h"
#include "WorldSystems.h"
#include "common/OptionsParser.h"
#include "common/StringView.h"
#include "CrashReport.h"
#include "common/io/FileWriter.h"
#include "common/render/RenderSystem.h"
#include "fileformats/sfc/SFCFile.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "common/Ascii.h"
#include "objects/Blackboard.h"
#include "objects/CompoundObject.h"
#include "objects/Creature.h"
#include "objects/SimpleObject.h"
#include "objects/ObjectManager.h"
#include "sdlbackend/SDLBackend.h"
#include "sdlbackend/SDLMixerBackend.h"

#include <SDL3/SDL.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__APPLE__) && TARGET_OS_IPHONE
// on iOS, SDL starts the app and then calls main
#include <SDL3/SDL_main.h>
#endif
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <imgui.h>
#include <imgui_internal.h>
#include "fileformats/sfc/MapData.h"
#include "fileformats/sfc/CGallery.h"
#include <stdint.h>

#ifdef _WIN32
#include "common/WindowsRegistry.h"
#endif

#include <chrono>
#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif
#include <algorithm>
#include <fstream>
#include <filesystem>
#include <fmt/core.h>
#include <math.h>

namespace fs = std::filesystem;


// SDL tries stealing main on some platforms, which we don't want; except on iOS, where SDL
// has to start the app (SDL_main.h above).
#if !(defined(__APPLE__) && TARGET_OS_IPHONE)
#undef main
#endif

static RenderSystem s_rendersystem;

// What the game was doing, for crash reports.
static std::string describe_game_state() {
	std::string out;
	out += fmt::format("  World file: {}\n", get_world_file_name());
	out += fmt::format("  Game data:  {}\n", g_engine_context.paths->find_path(PATH_TYPE_MAIN, "").string());
	out += fmt::format("  Tick:       {}\n", g_engine_context.world->tick);
	out += fmt::format("  Paused:     {}, speed {}x\n", GameUI::paused(), GameUI::game_speed());
	size_t objects = 0;
	std::string creatures;
	for (auto* obj : *g_engine_context.objects) {
		objects++;
		if (auto* c = obj->as_creature()) {
			creatures += fmt::format("    {} genus {} sex {} age {}{}{} decision {}\n", c->moniker, c->genus, c->sex, c->age,
				c->dead ? " dead" : "", c->asleep ? " asleep" : "", c->current_decision);
		}
	}
	out += fmt::format("  Objects:    {}\n", objects);
	if (auto* selected = g_engine_context.objects->try_get(g_engine_context.world->current_norn)) {
		out += fmt::format("  Selected:   {}\n", format_as(selected));
	}
	out += "  Creatures:\n" + (creatures.empty() ? std::string("    none\n") : creatures);
	if (const Macro* m = g_running_macro) {
		const size_t from = m->ip > 120 ? m->ip - 120 : 0;
		out += fmt::format("  Running script: {} {} {} event {}, owner {}\n", m->classifier[0], m->classifier[1], m->classifier[2], m->event, m->ownr.to_integral());
		out += fmt::format("    ...{} <<HERE>> {}...\n", m->script.substr(from, m->ip - from), m->ip < m->script.size() ? m->script.substr(m->ip, 120) : "");
	} else {
		out += "  Running script: none\n";
	}
	return out;
}

static std::string s_datapath;

// World files the original uses are never written to: a world loaded from World.sfc or
// Eden.sfc is saved as World.openc1.sfc.
static std::string save_name_for(const std::string& file) {
	std::string lower;
	for (char c : file) {
		lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	if (lower == "world.sfc" || lower == "eden.sfc") {
		return "World.openc1.sfc";
	}
	return file;
}

// The shipped world's incubator (3 1 3) has always drawn its door (part 2) 2 px right and
// 3 px low: the door hole in its body picture is at (34, 59), but the door was placed at
// (36, 62), leaving a visible gap. Players used an add-on to fix it; here it's fixed when a
// world loads.
void fix_artwork_glitches() {
	for (auto* obj : *g_engine_context.objects) {
		// Not in the original: the hand can click the island's carrot vendor (2 8 3), which
		// only creatures could use; a click by the hand drops a carrot beside it (Object.cpp)
		if (obj->family == 2 && obj->genus == 8 && obj->species == 3) {
			if (auto* simple = obj->as_simple_object(); simple && simple->click_bhvr[0] < 0) {
				simple->click_bhvr = {MESSAGE_ACTIVATE1, -1, -1};
				obj->attr = static_cast<uint8_t>(obj->attr | ATTR_ACTIVATEABLE);
			}
		}
		if (auto* c = obj->as_creature(); c && c->genome) {
			restore_missing_genes(*c, *c->genome);
		}
		if (auto* c = obj->as_creature()) {
			seed_food_memory(*c);
		}
	}
	for (auto* obj : *g_engine_context.objects) {
		auto* comp = obj->as_compound_object();
		if (!comp || obj->family != 3 || obj->genus != 1 || obj->species != 3 || comp->parts.size() < 3) {
			continue;
		}
		auto& door = comp->parts[2];
		if (door.relx == 36 && door.rely == 62 && door.gallery().name == "incu") {
			door.relx = 34;
			door.rely = 59;
			auto main = obj->get_bbox();
			door.set_position(main.x + 34, main.y + 59);
			fmt::print("INFO [Fix] moved the incubator's door into its frame\n");
		}
	}
}

// A Creatures 2 world file into the (empty) engine, with its rules and its creatures'
// companion file. `file` is the file read (World.sfc for a fresh start), `name` the world it
// becomes: a start from the shipped world plays with the corrections, another world as it was
// (C2-FIX-103).
static void load_c2_contents(const fs::path& path, const std::string& file, const std::string& name) {
	C2World::load(path);
	set_world_file_name(name);
	const std::string lower = to_ascii_lowercase(file);
	const bool shipped = lower == "world.sfc" || lower == "eden.sfc";
	C2Fixes::load_for_world(shipped || name == "World.openc1.sfc");
	if (shipped) {
		return; // the shipped world has no creatures of ours
	}
	std::ifstream full(world_folder(file) / (file + ".creatures.dat"), std::ios::binary);
	if (full) {
		const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(full), std::istreambuf_iterator<char>()};
		C2Creatures::load_bytes(bytes);
	} else {
		std::ifstream creatures(world_folder(file) / (file + ".creatures.txt"));
		std::stringstream text;
		text << creatures.rdbuf();
		C2Creatures::load_text(text.str());
	}
}

// Replaces the running Creatures 2 world with another (File > New and Open). The file is read
// once first, so a world that can't be read leaves the running one alone; if loading fails
// later the previous world is loaded again from its last save.
static void switch_c2_world(const fs::path& path, const std::string& file) {
	fmt::print("* Switching to Creatures 2 world: {:?}\n", path.string());
	(void)sfc::read_sfc_v2_file(path); // throws if it isn't a Creatures 2 world
	const auto previous_name = get_world_file_name();
	const float scale = g_engine_context.viewport->scale;
	const bool smooth = g_engine_context.viewport->smooth_scrolling;
	const bool editing = g_engine_context.pointer->m_editing;
	auto fresh_engine = [&] {
		Kits::flush_records();
		g_engine_context.reset();
		C2Creatures::world_changed();
		g_engine_context.paths->set_main_directory(s_datapath);
		g_engine_context.sounds->set_listener_world_wrap_width(CREATURES1_WORLD_WIDTH);
		g_engine_context.images->load_default_palette();
		g_engine_context.viewport->scale = scale;
		g_engine_context.viewport->smooth_scrolling = smooth;
		g_engine_context.pointer->m_editing = editing;
	};
	fresh_engine();
	try {
		load_c2_contents(path, file, save_name_for(file));
	} catch (...) {
		if (const auto back = find_world(previous_name); !back.empty()) {
			fresh_engine();
			load_c2_contents(back, previous_name, previous_name);
			Kits::world_changed();
		}
		throw;
	}
	// a new world takes its name now, so its rules and saves are its own
	if (GameUI::world_loaded()) {
		C2Fixes::load_for_world(true);
	}
	if (const auto notice = C2Fixes::take_notice(); !notice.empty()) {
		GameUI::show_message(notice);
	}
	Kits::world_changed();
}

// Loads a world, replacing whatever is running. The camera options and the editing option
// carry over.
static void load_world(const fs::path& sfc_path, const std::string& file_name) {
	fmt::print("* Loading world: {:?}\n", sfc_path.string());
	auto sfc = sfc::read_sfc_v1_file(sfc_path);

	static bool had_world = false;
	const float scale = g_engine_context.viewport->scale;
	const bool smooth = g_engine_context.viewport->smooth_scrolling;
	const bool infinite = g_engine_context.viewport->infinite_scroll;
	const bool editing = g_engine_context.pointer->m_editing;
	const auto previous_name = get_world_file_name();
	std::unique_ptr<sfc::SFCFile> previous;
	if (had_world) {
		previous = std::make_unique<sfc::SFCFile>(sfc_dump_everything());
        Kits::flush_records();
        Kits::world_changed();
		g_engine_context.reset();
	}
	had_world = true;
	g_engine_context.paths->set_main_directory(s_datapath);
	BreedLibrary::poll(true); // so the world's creatures find library breeds
	g_engine_context.sounds->set_listener_world_wrap_width(CREATURES1_WORLD_WIDTH);
	g_engine_context.images->load_default_palette();
	g_engine_context.viewport->scale = scale;
	g_engine_context.viewport->smooth_scrolling = smooth;
	g_engine_context.viewport->infinite_scroll = infinite;
	g_engine_context.pointer->m_editing = editing;

	try {
		sfc_load_everything(sfc);
	} catch (...) {
		// Parsing succeeded but a referenced asset/genome may still fail to load.
		// Restore the live snapshot so Load never strands the player in a half-world.
		if (previous) {
			g_engine_context.reset();
			g_engine_context.paths->set_main_directory(s_datapath);
			g_engine_context.sounds->set_listener_world_wrap_width(CREATURES1_WORLD_WIDTH);
			g_engine_context.images->load_default_palette();
			sfc_load_everything(*previous);
			set_world_file_name(previous_name);
			g_engine_context.viewport->scale = scale;
			g_engine_context.viewport->smooth_scrolling = smooth;
			g_engine_context.viewport->infinite_scroll = infinite;
			g_engine_context.pointer->m_editing = editing;
			Kits::world_changed();
			Family::world_changed();
		}
		throw;
	}
	set_world_file_name(save_name_for(file_name));

	// fire init scripts
	for (auto* o : *g_engine_context.objects) {
		g_engine_context.macros->queue_script(o, o, SCRIPT_INITIALIZE);
	}
	Kits::world_changed();
	Family::world_changed();
	EggFiles::world_changed();
	fix_artwork_glitches();
	const bool new_world = GameUI::world_loaded();
	// Eden/World.sfc are templates saved under another name. They must not inherit
	// a run belonging to an older World.openc1.sfc at that destination.
	Wolfling::world_changed(new_world || file_name != get_world_file_name());
}

void load_everything() {
	// set up global objects
	set_backend(SDLBackend::get_instance());
	get_backend()->init("opencreatures1", OPENC2E_DEFAULT_WIDTH, OPENC2E_DEFAULT_HEIGHT);
	// debugging: OPENC2E_WINDOW_SIZE=<width>x<height> opens the window at that size, to check
	// the interface's layout at different resolutions
	if (const char* size = std::getenv("OPENC2E_WINDOW_SIZE")) {
		int w = 0, h = 0;
		if (std::sscanf(size, "%dx%d", &w, &h) == 2 && w > 200 && h > 200) {
			if (auto* sdl = dynamic_cast<SDLBackend*>(get_backend())) {
				SDL_SetWindowSize(sdl->window, w, h);
			}
		}
	}

	set_audio_backend(SDLMixerBackend::get_instance());
	get_audio_backend()->init(); // TODO: initialized early so SFC sounds can start.. is this right?

	g_engine_context.sounds->set_listener_world_wrap_width(CREATURES1_WORLD_WIDTH);

	// load palette
	g_engine_context.images->load_default_palette();

	// the egg archive files eggs by their parents' generations, from the family registry
	EggFiles::set_lookups([](const std::string& m) { return Family::generation_of(m); }, [](const std::string& m) {
		const auto* member = Family::find(m);
		return member && member->name != "<Un Named>" ? member->name : std::string();
	});
	// Higher-resolution art (the modern layout's): LibreCreatures' NAME@2x.s32 files, from an
	// "Updated Sprites" folder in or beside the game folder, or beside the sprites in Images
	{
		const fs::path game = s_datapath;
		std::vector<fs::path> folders;
		if (const char* art = std::getenv("OPENC1_HD_ART")) {
			folders.emplace_back(art);
		}
		folders.push_back(game / "Updated Sprites");
		folders.push_back(game.parent_path() / "Updated Sprites");
		folders.push_back(g_engine_context.paths->find_path(PATH_TYPE_IMAGE, ""));
		// The art is Creatures 1's (LibreCreatures). Creatures 2 has sprites of the same names
		// (eggs, ball, anim ...) with other pictures; where a frame happens to be half the size
		// of the HD one it was swapped in, so a C2 egg was drawn as a C1 egg
		if (!is_c2()) {
			HdArt::set_folders(folders);
		}
		HdArt::set_loader([](const std::vector<uint8_t>& png, int32_t width, int32_t height) -> Texture {
			auto* sdl = dynamic_cast<SDLBackend*>(get_backend());
			SDL_Renderer* renderer = sdl ? SDL_GetRenderer(sdl->window) : nullptr;
			if (!renderer) {
				return {};
			}
			SDL_Surface* surface = SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data(), png.size()), true);
			if (!surface) {
				return {};
			}
			SDL_Texture* texture = surface->w == width && surface->h == height ? SDL_CreateTextureFromSurface(renderer, surface) : nullptr;
			SDL_DestroySurface(surface);
			if (!texture) {
				return {};
			}
			SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
			// drawn at half size or zoomed: smooth, unlike the 1x sprites' hard pixels
			SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
			return Texture(texture, width, height, &SDL_DestroyTexture);
		});
	}
	// Creatures 2 (C2World.h)
	if (is_c2()) {
		// the last saved world, or else a start from the shipped one, which is never written to
		auto path = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "World.sfc");
		std::string file = "World.sfc", name = "World.openc1.sfc";
		if (const auto saved = last_saved_world(); !saved.empty()) {
			path = find_world(saved);
			file = name = saved;
		}
		if (path.empty()) {
			throw Exception("Couldn't find the Creatures 2 World.sfc");
		}
		load_c2_contents(path, file, name);
		// testing: OPENC2_SAVE_TEST=<file> writes the world as it loaded
		if (const char* test = std::getenv("OPENC2_SAVE_TEST")) {
			const auto bytes = C2World::save_bytes();
			std::ofstream(test, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		}
		return;
	}
	// each world's files in its own folder (moved there from the game folder, once)
	try {
		organise_world_files();
	} catch (const std::exception& e) {
		fmt::print(stderr, "* Couldn't organise the world files: {}\n", e.what());
	}
	// The shared entry point has already validated and copied the chosen world.
	if (const char* selected = std::getenv("OPENC2E_SESSION_WORLD")) {
		auto path = find_world(selected);
		if (path.empty()) throw Exception("Selected session world is missing");
		load_world(path, path.filename().string());
		return;
	}
	// Continue the last successfully saved world for this installation.
	if (const auto name = last_saved_world(); !name.empty()) {
		try { load_world(find_world(name), name); return; }
		catch (const std::exception& e) { fmt::print(stderr, "* Continue failed: {}\n", e.what()); }
	}
	// load World.openc1.sfc/World.sfc/Eden.sfc
	for (const char* name : {"World.openc1.sfc", "World.sfc", "Eden.sfc"}) {
		auto sfc_path = find_world(name);
		if (!sfc_path.empty()) {
			load_world(sfc_path, sfc_path.filename().string());
			return;
		}
		fmt::print(stderr, "* Couldn't find {}\n", name);
	}
	fmt::print(stderr, "* Error: Couldn't find a world to load\n");
	exit(1);
}

// --- the soak test ---
// OPENCREATURES1_SOAK_HOURS=<n> runs n game hours (36000 ticks each) as fast as the computer
// allows, reporting memory and counts every game hour, then quits. For checking that the game
// can be left running for weeks (a week at 1x is about 6.7 million ticks).

int soak_hours() {
	static const int hours = std::getenv("OPENCREATURES1_SOAK_HOURS") ? std::atoi(std::getenv("OPENCREATURES1_SOAK_HOURS")) : 0;
	return hours;
}

double resident_memory_mb() {
#if defined(__APPLE__)
	mach_task_basic_info info{};
	mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
	if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS) {
		return static_cast<double>(info.resident_size) / (1024.0 * 1024.0);
	}
	return 0;
#elif defined(_WIN32)
	PROCESS_MEMORY_COUNTERS counters{};
	if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
		return static_cast<double>(counters.WorkingSetSize) / (1024.0 * 1024.0);
	}
	return 0;
#else
	long pages = 0, resident = 0;
	if (std::FILE* f = std::fopen("/proc/self/statm", "r")) {
		if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) {
			resident = 0;
		}
		std::fclose(f);
	}
	return static_cast<double>(resident) * static_cast<double>(sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
#endif
}

std::chrono::steady_clock::time_point s_soak_started = std::chrono::steady_clock::now();

void soak_report(uint64_t ticks_run) {
	const auto started = s_soak_started;
	int objects = 0, creatures = 0, alive = 0;
	for (auto* obj : *g_engine_context.objects) {
		objects++;
		if (auto* c = obj->as_creature()) {
			creatures++;
			alive += c->dead ? 0 : 1;
		}
	}
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	std::error_code err;
	const auto log_size = std::filesystem::file_size(CrashReport::session_log_path(), err);
	fmt::print("SOAK hour {}: tick {}, {:.0f} ticks/s, memory {:.1f} MB, objects {}, creatures {} ({} alive), scripts {}, log {} KB\n",
		ticks_run / 36000, g_engine_context.world->tick, static_cast<double>(ticks_run) / std::max(seconds, 0.001), resident_memory_mb(),
		objects, creatures, alive, g_engine_context.macros->count(), err ? 0 : log_size / 1024);
}

// Each creature's breeds, for checking a world of library breeds
static void print_breeds() {
	for (auto* obj : *g_engine_context.objects) {
		if (auto* c = obj->as_creature()) {
			fmt::print("BREEDS {} {:?} sex {} age {}: {} / {} / {} / {}\n", c->moniker, c->history_name, c->sex, c->age, BreedLibrary::name(c->breeds[0]),
				BreedLibrary::name(c->breeds[1]), BreedLibrary::name(c->breeds[2]), BreedLibrary::name(c->breeds[3]));
		}
	}
}

// OPENC1_BREED_TALLY=1: what each creature is doing, sampled every 16 ticks and printed every
// 18000, by the name it's called (a breed's creatures are named after it) and the first word
static void breed_tally_tick() {
	static const bool on = std::getenv("OPENC1_BREED_TALLY") != nullptr;
	if (!on || g_engine_context.world->tick % 16 != 0) {
		return;
	}
	static std::map<std::string, std::map<std::string, int>> tally;
	for (auto* obj : *g_engine_context.objects) {
		auto* c = obj->as_creature();
		if (!c || c->dead) {
			continue;
		}
		auto* it = g_engine_context.objects->try_get(c->attention);
		auto& t = tally[c->history_name.substr(0, c->history_name.find(' '))];
		t[fmt::format("d{}", c->current_decision)]++;
		t[it ? fmt::format("it{}.{}", it->family, it->genus) : "it-"]++;
		t["asleep"] += c->asleep != 0;
		t["n"]++;
		for (size_t d = 0; d < 13; ++d) {
			t[fmt::format("drive{}", d)] += c->loci.drives[d];
		}
	}
	if (g_engine_context.world->tick % 18000 == 0) {
		for (const auto& [name, t] : tally) {
			std::string line;
			for (const auto& [key, count] : t) {
				line += fmt::format(" {}={}", key, count);
			}
			fmt::print("TALLY {} {}:{}\n", g_engine_context.world->tick, name, line);
		}
	}
}

// Marked scratch copies only. OPENC1_SETUP_WORLD=<file> makes a world from the loaded one: the
// file's first line is the world's file name and the others "<x> <y> <export>|<name>".
// OPENC1_BREED_CHECK=1 grows every creature through its life stages and breeds each female
// with the next male, for a world that won't be saved.
static void breed_world_checks(const std::string& datapath) {
	const char* setup = std::getenv("OPENC1_SETUP_WORLD");
	const bool check = std::getenv("OPENC1_BREED_CHECK") != nullptr;
	if (!setup && !check && !std::getenv("OPENC1_BREED_REPORT")) {
		return;
	}
	if (session_profile().empty() || !fs::exists(fs::path(datapath) / ".breed-world-scratch")) {
		throw Exception("Breed world checks require an isolated profile and .breed-world-scratch data copy");
	}
	if (setup) {
		std::ifstream in(setup);
		std::string world, line;
		std::getline(in, world);
		while (std::getline(in, line)) {
			std::istringstream fields(line);
			float x = 0, y = 0;
			std::string rest;
			fields >> x >> y >> std::ws;
			std::getline(fields, rest);
			const auto bar = rest.find('|');
			auto* c = import_creature(rest.substr(0, bar), x, y, false);
			c->history_name = rest.substr(bar + 1);
		}
		save_world(world);
		fmt::print("SETUP saved {}\n", world);
	}
	print_breeds();
	if (check) {
		std::vector<Creature*> creatures;
		for (auto* obj : *g_engine_context.objects) {
			if (auto* c = obj->as_creature()) {
				creatures.push_back(c);
			}
		}
		for (size_t i = 0; i < creatures.size(); ++i) {
			auto* mum = creatures[i];
			auto* dad = creatures[(i + 3) % creatures.size()];
			if (mum->sex != 2 || dad->sex != 1) {
				dad = creatures[(i + 1) % creatures.size()];
			}
			if (mum->sex != 2 || dad->sex != 1) {
				continue;
			}
			for (int n = 0; n < 4; ++n) {
				const auto child = make_child_genome(mum->moniker, dad->moniker);
				const auto handle = create_creature(child, 0);
				auto* c = g_engine_context.objects->try_get(handle)->as_creature();
				fmt::print("CHILD of {} and {}: {} {} {} {}\n", mum->moniker, dad->moniker, BreedLibrary::name(c->breeds[0]),
					BreedLibrary::name(c->breeds[1]), BreedLibrary::name(c->breeds[2]), BreedLibrary::name(c->breeds[3]));
			}
		}
		for (auto* c : creatures) {
			const auto before = c->breeds;
			for (c->age = 1; c->age < 7; ++c->age) {
				express_genes(*c, *c->genome, c->age);
				build_body(*c, creature_breeds(*c, *c->genome));
				if (c->breeds != before) {
					throw Exception(fmt::format("{} changed breed at life stage {}", c->moniker, c->age));
				}
			}
			std::string parts;
			for (const auto& part : c->sprite_parts) {
				parts += (parts.empty() ? "" : " ") + fmt::format("{}", part);
			}
			fmt::print("GROWN {} through life stage 6: {}\n", c->moniker, parts);
		}
	}
}

void snapshot_positions();
extern float s_tick_fraction;

void update_everything() {
	// these should update as often as possible, regardless of ticks
	BreedLibrary::poll(); // breeds added or changed while playing
	if (is_c2()) {
		C2Music::update();
	} else {
		g_engine_context.music->update();
	}
	g_engine_context.sounds->update();

	// some things can update only every "tick" - usually described as
	// 1/10sec but actually every 90 milliseconds, or 1/11.1̅ sec
	using namespace std::chrono;
	static steady_clock::duration accumulator{0};
	static time_point<steady_clock> prev_frame_time{steady_clock::now()};
	auto now = steady_clock::now();
	accumulator += (now - prev_frame_time);
	// the camera moves every frame, in real time, paused or not
	g_engine_context.viewport->frame(duration<float>(now - prev_frame_time).count());
	prev_frame_time = now;

	if (GameUI::paused()) {
		accumulator = steady_clock::duration{0};
		s_tick_fraction = 1;
		// F033: the world doesn't advance (this also blocks Max-speed and soak scheduling).
		// But the player can still work while paused: the hand follows the mouse, and scripts
		// the hand started (injected COBs, kit ADD items, which put the new object in the hand)
		// run, so objects can be placed before resuming.
		g_engine_context.macros->tick_owned_by(g_engine_context.pointer->m_pointer_tool);
		Recording::tick_events();
		g_engine_context.objects->destroy_pending();
		g_engine_context.pointer->update();
		return;
	}
	// A tick is 90 ms, shorter when the player speeds the game up. Each frame runs the ticks
	// that are due, but spends at most TICK_BUDGET on them: when the game can't keep up (a
	// busy world at 4x, a slow machine), it runs as fast as it can instead of falling ever
	// further behind and freezing the window. Time it couldn't catch up on is dropped.
	const auto TICK_BUDGET = milliseconds(soak_hours() > 0 ? 250 : 40);
	// a tick is 90 ms in Creatures 1 and 100 ms in Creatures 2 (C2-TICK-001)
	auto tick_length = duration_cast<steady_clock::duration>(milliseconds((is_c2() ? 100 : 90) / std::max(1, GameUI::game_speed())));
	if (accumulator > seconds(1)) {
		accumulator = seconds(1); // after a long stall (e.g. the window was dragged)
	}
	if (soak_hours() > 0) {
		// as many ticks as fit in the budget
		accumulator = seconds(1);
		tick_length = steady_clock::duration{1};
	}
	const auto frame_start = steady_clock::now();
	while (accumulator >= tick_length) {
		if (steady_clock::now() - frame_start > TICK_BUDGET) {
			accumulator = steady_clock::duration{0};
			break;
		}

		accumulator -= tick_length;
		snapshot_positions();

		// the system tick, saved in the world file; queued messages and script stimuli are
		// delivered every 4 ticks (spec Q13)
		g_engine_context.world->tick++;
		GameUI::tick();
		g_engine_context.objects->tick();
		disease_world_tick();
		world_systems_tick();
		breed_tally_tick();
		EggFiles::tick();
		g_engine_context.macros->tick();
		if (g_engine_context.world->tick % 4 == 0) {
			g_engine_context.messages->tick();
		}
		g_engine_context.objects->destroy_pending();

		if (soak_hours() > 0) {
			static uint64_t soak_ticks = 0;
			if (++soak_ticks % 36000 == 0) {
				soak_report(soak_ticks);
				if (soak_ticks >= static_cast<uint64_t>(soak_hours()) * 36000) {
					fmt::print("SOAK finished\n");
					std::fflush(stdout);
					SDL_Delay(500); // let the log catch up
					std::_Exit(0);
				}
			}
		}

		static auto prev_second = duration_cast<seconds>(steady_clock::now().time_since_epoch());
		static uint64_t ticks = 0;
		auto current_second = duration_cast<seconds>(steady_clock::now().time_since_epoch());
		if (current_second != prev_second) {
			prev_second = current_second;
			if (soak_hours() == 0) {
				printf("ticks this second %lli\n", ticks);
			}
			ticks = 0;
		}
		ticks++;
	}

	// how far into the next tick the clock is, for drawing between ticks (smooth motion)
	s_tick_fraction = soak_hours() > 0 ? 1.f : std::clamp(duration<float>(accumulator).count() / duration<float>(tick_length).count(), 0.f, 1.f);

	// these should update as often as possible, regardless of ticks
	// update pointer after viewport
	g_engine_context.pointer->update();
}

// Smooth motion: each object's place at the start of the last tick, and how far the clock is into
// the next tick (0 to 1). Drawing puts an object between the two places, so movement is smooth at
// any frame rate while the simulation keeps its 90 ms ticks.
std::unordered_map<uint32_t, std::pair<float, float>> s_tick_start;
float s_tick_fraction = 1;

void snapshot_positions() {
	s_tick_start.clear();
	for (const auto* object : *g_engine_context.objects) {
		const auto b = object->get_bbox();
		s_tick_start[object->uid.to_integral()] = {b.x, b.y};
	}
}

// how far back towards its place at the start of the tick an object is drawn
std::pair<float, float> motion_offset(const Object& object) {
	if (!g_engine_context.viewport->smooth_motion || s_tick_fraction >= 1) {
		return {0, 0};
	}
	// the hand and what it carries follow the mouse every frame
	const auto pointer = g_engine_context.pointer->m_pointer_tool;
	if (object.uid == pointer || object.carrier == pointer) {
		return {0, 0};
	}
	// Creatures move exactly as in the original, a step a tick, and so does what a creature
	// carries; a creature riding a vehicle goes along with the vehicle's smooth movement
	const Object* carrier = g_engine_context.objects->try_get(object.carrier);
	if (object.as_creature() || (carrier && carrier->as_creature())) {
		if (carrier && carrier->as_vehicle() && object.movement_status == MOVEMENT_INVEHICLE) {
			return motion_offset(*carrier);
		}
		return {0, 0};
	}
	auto it = s_tick_start.find(object.uid.to_integral());
	if (it == s_tick_start.end()) {
		return {0, 0};
	}
	const auto b = object.get_bbox();
	const float dx = b.x - it->second.first, dy = b.y - it->second.second;
	// a jump (a teleport, a script's move, the world's wrap) is drawn where it lands
	if (std::abs(dx) > 160 || std::abs(dy) > 160 || (dx == 0 && dy == 0)) {
		return {0, 0};
	}
	const float back = 1 - s_tick_fraction;
	return {-dx * back, -dy * back};
}

void draw_everything() {
	HdArt::update(); // decode some of the higher-resolution frames asked for
	s_rendersystem.clear();
	if (RecordingUI::playing_back()) {
		// a recording playing back: its picture instead of the world's
		RecordingUI::render(s_rendersystem);
	} else {
		g_engine_context.map->render(s_rendersystem);
		const bool capture = Recording::begin_capture();
		for (const auto* object : *g_engine_context.objects) {
			if (capture) {
				Recording::set_owner(*object);
			}
			const size_t first = s_rendersystem.count();
			object->render(s_rendersystem);
			if (const auto [ox, oy] = motion_offset(*object); ox != 0 || oy != 0) {
				s_rendersystem.offset_since(first, ox, oy);
			}
		}
		if (capture) {
			Recording::end_capture();
		}
	}

	// views the interface shows (Creature's View) go first, so the main view is drawn last
	GameUI::render_world_views(s_rendersystem);

	RenderSystem::DrawConfig drawconfig;
	drawconfig.world_src = g_engine_context.viewport->get_main_camera_rect();
	drawconfig.world_wrap_width = g_engine_context.map->get_world_wrap_width();
	drawconfig.screen_dest = g_engine_context.viewport->get_screen_dest_rect();
	drawconfig.renderer = get_backend()->getMainRenderTarget();
	s_rendersystem.draw(drawconfig);

	// the modern layout's day and night, over the world and under the interface
	auto* sdl = dynamic_cast<SDLBackend*>(get_backend());
	DayNight::render(sdl ? SDL_GetRenderer(sdl->window) : nullptr);
}

int32_t get_fps() {
	static std::chrono::steady_clock::time_point time_of_last_render{};
	static std::array<std::chrono::milliseconds::rep, 60> rendertimes{};
	static size_t rendertimeptr = 0;

	auto n = std::chrono::steady_clock::now();
	rendertimes[rendertimeptr++] =
		std::chrono::duration_cast<std::chrono::milliseconds>(n - time_of_last_render).count();
	if (rendertimeptr == rendertimes.size()) {
		rendertimeptr = 0;
	}
	time_of_last_render = n;
	decltype(rendertimes)::value_type avgtime = 0;
	for (auto t : rendertimes) {
		avgtime += t;
	}
	return 60000 / avgtime;
}

// Whether a folder holds Creatures 1 (its Creatures.exe, in any letter case).
// A Creatures 1 installation: the program and the files the game can't run without (its
// world, pictures and genomes). The player's own copy is the only source of the game's
// assets; nothing of the game is shipped.
static bool is_game_folder(const fs::path& folder) {
	std::error_code err;
	if (folder.empty() || !fs::is_directory(folder, err)) {
		return false;
	}
	bool exe = false, world = false, images = false, genetics = false;
	for (auto& entry : fs::directory_iterator(folder, err)) {
		std::string name = entry.path().filename().string();
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		exe = exe || name == "creatures.exe";
		world = world || name == "eden.sfc";
		images = images || (name == "images" && entry.is_directory(err));
		genetics = genetics || (name == "genetics" && entry.is_directory(err));
	}
	return exe && world && images && genetics;
}

// Where players' copies usually are: the original's own registry entry, then the folders GOG,
// GOG Galaxy, its Mac app, CrossOver, Wine and Lutris use. Each candidate named like the game
// is checked, and the folders a level or two inside it (a Mac app keeps the game deeper).
static std::string find_installed_game() {
	std::error_code err;
	std::vector<fs::path> direct;
#ifdef _WIN32
	for (auto root : {REGISTRY_HKEY_CURRENT_USER, REGISTRY_HKEY_LOCAL_MACHINE}) {
		for (const char* key : {"Software\\Gameware Development\\Creatures 1\\1.0", "Software\\WOW6432Node\\Gameware Development\\Creatures 1\\1.0"}) {
			try {
				const std::string folder = registry_get_string_value(root, key, "Main Directory");
				if (!folder.empty()) {
					direct.emplace_back(folder);
				}
			} catch (...) {
			}
		}
	}
#endif
	for (const auto& folder : direct) {
		if (is_game_folder(folder)) {
			return folder.string();
		}
	}
	std::vector<fs::path> bases;
	const char* home = std::getenv("HOME");
#ifdef _WIN32
	if (!home) {
		home = std::getenv("USERPROFILE");
	}
	for (const char* drive : {"C:", "D:"}) {
		for (const char* place : {"\\GOG Games", "\\Program Files (x86)\\GOG Galaxy\\Games", "\\Program Files\\GOG Galaxy\\Games", "\\Program Files (x86)\\GOG.com", "\\Program Files (x86)", "\\Program Files", "\\Games"}) {
			bases.emplace_back(std::string(drive) + place);
		}
	}
#endif
	if (home) {
		const fs::path h(home);
		for (const char* place : {"GOG Games", "Games", "Applications", "Documents", "Desktop", ".wine/drive_c/GOG Games", ".wine/drive_c/Program Files (x86)/GOG Galaxy/Games",
				 ".wine/drive_c/Program Files (x86)", ".wine/drive_c/Program Files"}) {
			bases.push_back(h / place);
		}
		// CrossOver bottles on a Mac, and Lutris prefixes on Linux
		for (const fs::path& bottles : {h / "Library/Application Support/CrossOver/Bottles", h / "Games"}) {
			for (auto& bottle : fs::directory_iterator(bottles, err)) {
				for (const char* place : {"drive_c/GOG Games", "drive_c/Program Files (x86)/GOG Galaxy/Games", "drive_c/Program Files (x86)", "drive_c/Program Files"}) {
					bases.push_back(bottle.path() / place);
				}
			}
		}
	}
	bases.emplace_back("/Applications");
	for (const auto& base : bases) {
		for (auto& entry : fs::directory_iterator(base, err)) {
			std::string name = entry.path().filename().string();
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (name.rfind("creatures", 0) != 0 || !entry.is_directory(err) || name.find("2") != std::string::npos || name.find("3") != std::string::npos) {
				continue;
			}
			if (is_game_folder(entry.path())) {
				return entry.path().string();
			}
			// a level or two inside: Creatures.app/Contents/Resources/game, or a folder of the game
			fs::recursive_directory_iterator inner(entry.path(), fs::directory_options::skip_permission_denied, err);
			for (; !err && inner != fs::recursive_directory_iterator(); inner.increment(err)) {
				if (inner.depth() >= 3) {
					inner.disable_recursion_pending();
				}
				if (inner->is_directory(err) && is_game_folder(inner->path())) {
					return inner->path().string();
				}
			}
			err.clear();
		}
	}
	return "";
}

static fs::path remembered_folder_file() {
	// a test profile keeps its own, so tests never change the player's
	if (auto profile = session_profile(); !profile.empty()) {
		return profile / "game folder.txt";
	}
	char* dir = SDL_GetPrefPath("openc2e", "opencreatures1");
	fs::path path = dir ? fs::path(dir) / "game folder.txt" : fs::path();
	SDL_free(dir);
	return path;
}

// kept as the remembered folder by forget_game_folder: ask at the next start
static const char* const ASK_NEXT_TIME = "(ask)";

// File > Choose Another Game: the next start asks for the game folder (Creatures 1 or 2)
void forget_game_folder() {
	std::ofstream(remembered_folder_file()) << ASK_NEXT_TIME;
}

// either game's folder: the Creatures 1 checks above, or a Creatures 2 installation
static bool is_either_game_folder(const fs::path& folder) {
	return is_game_folder(folder) || C2World::is_game_folder(folder);
}

// Without a folder on the command line: the folder chosen last time (either game), the one the
// program is in, the current one, Creatures 1 where it's usually installed, or else the player
// picks it (and it's remembered). `choose` (--choose-game) skips straight to asking.
static std::string find_game_folder(const char* argv0, bool choose) {
	std::error_code err;
#if defined(__APPLE__) && TARGET_OS_IPHONE
	(void)choose;
	// iPad and iPhone: the player copies their own Creatures 1 folder (from the GOG game) into
	// the app's Documents, through Finder or the Files app. The game's files can't be shipped.
	(void)argv0;
	const char* documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
	if (documents) {
		const fs::path root(documents);
		if (is_game_folder(root)) {
			return root.string();
		}
		for (const auto& entry : fs::directory_iterator(root, err)) {
			if (entry.is_directory(err) && is_game_folder(entry.path())) {
				return entry.path().string();
			}
		}
	}
	SDL_Init(SDL_INIT_VIDEO);
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Creatures",
		"Copy your Creatures 1 folder (the one with Creatures.exe in it, from the GOG game) into "
		"this app's folder, then open the app again.\n\n"
		"From a Mac: connect this device, select it in Finder, choose Files, and drag the folder "
		"onto Creatures.\n\n"
		"On this device: in the Files app, put the folder in On My iPad (or iPhone) > Creatures.",
		nullptr);
	return "";
#endif
	{
		std::ifstream in(remembered_folder_file());
		std::string saved;
		std::getline(in, saved);
		choose = choose || saved == ASK_NEXT_TIME;
		if (!choose && is_either_game_folder(saved)) {
			return saved;
		}
	}
	for (fs::path candidate : {fs::absolute(fs::path(argv0), err).parent_path(), fs::current_path(err)}) {
		if (!choose && is_either_game_folder(candidate)) {
			return candidate.string();
		}
	}
	if (auto found = choose ? std::string() : find_installed_game(); !found.empty()) {
		fmt::print("* Found Creatures 1 at {:?}\n", found);
		std::ofstream(remembered_folder_file()) << found;
		return found;
	}
	SDL_Init(SDL_INIT_VIDEO);
	std::string chosen;
	bool done = false;
	const SDL_MessageBoxButtonData buttons[] = {
		{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Choose folder..."},
		{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"},
	};
	while (!done) {
		const SDL_MessageBoxData box{SDL_MESSAGEBOX_INFORMATION, nullptr, "Creatures",
			"Which game would you like to play? Choose your Creatures 1 folder (the one with Creatures.exe in it) or your Creatures 2 folder (with Creatures2.exe), for example the GOG game's folder. This program uses your own copy of the game: it doesn't come with the game's files.", 2, buttons, nullptr};
		int pressed = 0;
		if (!SDL_ShowMessageBox(&box, &pressed) || pressed != 1) {
			return "";
		}
		bool answered = false;
		std::string picked;
		struct Result {
			bool* answered;
			std::string* picked;
		} result{&answered, &picked};
		SDL_ShowOpenFolderDialog([](void* userdata, const char* const* files, int) {
			auto* r = static_cast<Result*>(userdata);
			if (files && files[0]) {
				*r->picked = files[0];
			}
			*r->answered = true; }, &result, nullptr, nullptr, false);
		while (!answered) {
			SDL_PumpEvents();
			SDL_Delay(20);
		}
		if (picked.empty()) {
			return "";
		}
		if (is_either_game_folder(picked)) {
			chosen = picked;
			done = true;
		} else {
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Creatures", "That folder doesn't look like a Creatures installation. A Creatures 1 folder has Creatures.exe, Eden.sfc and the Images and Genetics folders; a Creatures 2 folder has Creatures2.exe, World.sfc and the Images and Genetics folders.", nullptr);
		}
	}
	std::ofstream(remembered_folder_file()) << chosen;
	return chosen;
}

int main(int argc, char** argv) {
	CrashReport::install();
	CrashReport::set_state_describer(describe_game_state);

	try {
	bool no_save = false;
	bool inject_all = false;
	bool choose_game = false;
	std::string datapath;
	auto opts = OptionsParser{}
					.opt("--no-save", &no_save)
					.opt("--choose-game", &choose_game) // ask for the game folder again (to switch games)
					.opt("--inject-all", &inject_all) // debugging: inject every COB and RCB at startup
					.opt("datapath", &datapath)
					.parse(argc, argv);
#ifdef _WIN32
	if (datapath.empty() && !choose_game) {
		datapath = registry_get_string_value(REGISTRY_HKEY_LOCAL_MACHINE, "SOFTWARE\\WOW6432Node\\Gameware Development\\Creatures 1\\1.0", "Main Directory");
		if (datapath.empty()) {
			fmt::print(stderr, "Couldn't find Creatures 1 registry key\n");
		}
	}
#endif
	if (datapath.empty()) {
		datapath = find_game_folder(argc > 0 ? argv[0] : "", choose_game);
	}
	if (datapath.empty()) {
		return 0; // the player cancelled
	}

	if (!fs::exists(datapath)) {
		fmt::print(stderr, "* Error: Data path {:?} does not exist\n", datapath);
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Creatures", fmt::format("The Creatures folder \"{}\" doesn't exist.", datapath).c_str(), nullptr);
		return 1;
	}

	if (C2World::is_game_folder(datapath)) {
		g_game_version = GameVersion::C2;
	}
	if (no_save) {
		set_autosave_enabled(false);
	}
	fmt::print("* Creatures {} Data: {:?}\n", is_c2() ? 2 : 1, datapath);
	s_datapath = datapath;
	g_engine_context.paths->set_main_directory(datapath);
	GameUI::load_options();
	load_everything();
	breed_world_checks(datapath);
	// debugging: OPENCREATURES1_TEST_VIEW=x,y,scale starts the camera there (for screenshots)
	if (const char* view = std::getenv("OPENCREATURES1_TEST_VIEW")) {
		float x = 0, y = 0, scale = 1;
		if (std::sscanf(view, "%f,%f,%f", &x, &y, &scale) == 3) {
			g_engine_context.viewport->scale = scale;
			g_engine_context.viewport->centre_on(x, y);
		}
	}
	UIStyle::init();
	UIStyle::set_scale(GameUI::options().ui_scale);
	GameUI::show_startup_tip();
	C2Creatures::set_announcer(GameUI::show_message);
	if (is_c2()) {
		if (const auto notice = C2Fixes::take_notice(); !notice.empty()) {
			GameUI::show_message(notice);
		}
	}
	if (std::getenv("OPENC1_TEST_FAMILY")) Family::open_tree();
	// debugging: OPENCREATURES1_KITS opens kits at startup, e.g. "Owner,Health" or "all"
	if (const char* kits = std::getenv("OPENCREATURES1_KITS")) {
		Kits::open_for_testing(kits);
		// with a subject for them: the first live creature, if none is chosen
		if (!g_engine_context.objects->try_get(g_engine_context.world->current_norn)) {
			for (auto* obj : *g_engine_context.objects) {
				if (auto* c = obj->as_creature(); c && !c->dead) {
					g_engine_context.world->current_norn = c->uid;
					break;
				}
			}
		}
	}
	// debugging: OPENCREATURES1_WOLFLING=restock|line|none starts a relaxed wolfling run
	if (const char* wolfling = std::getenv("OPENCREATURES1_WOLFLING")) {
		Wolfling::Settings settings;
		settings.food = std::string(wolfling) == "line" ? Wolfling::FOOD_LINE : std::string(wolfling) == "none" ? Wolfling::FOOD_NONE : Wolfling::FOOD_RESTOCK;
		settings.snapshot_hours = 12;
		// OPENCREATURES1_WOLFLING_FLOOR=<n>: keep adding eggs until n Norns are alive (to test
		// crowded worlds)
		if (const char* floor = std::getenv("OPENCREATURES1_WOLFLING_FLOOR")) {
			settings.population_floor = std::atoi(floor);
		}
		Wolfling::start(settings);
	}
	// debugging: OPENCREATURES1_SPEED starts the game sped up (1, 2 or 4)
	if (const char* speed = std::getenv("OPENCREATURES1_SPEED")) {
		GameUI::set_game_speed(std::atoi(speed));
	}
	// debugging: OPENCREATURES1_TYPE puts text in the speech box
	if (const char* typed = std::getenv("OPENCREATURES1_TYPE")) {
		GameUI::set_typed_text_for_testing(typed);
	}
	// debugging: OPENCREATURES1_SCRIPT runs a script at startup, owned by the pointer
	if (const char* script = std::getenv("OPENCREATURES1_SCRIPT")) {
		Macro m(script);
		m.ownr = m.targ = g_engine_context.pointer->m_pointer_tool;
		g_engine_context.macros->add(m);
	}
	if (inject_all) {
		for (const auto& cob : list_injectable_cobs()) {
			try {
				inject_cob(cob);
			} catch (Exception& e) {
				fmt::print(stderr, "* Couldn't inject {:?}: {}\n", cob.string(), e.what());
			}
		}
	}

	// Integration regression hook: writes only inside an isolated session copy.
	if (std::getenv("OPENC2E_SESSION_TEST_PAUSE")) {
		if (session_profile().empty()) throw Exception("Pause regression requires an isolated session");
		const auto tick = g_engine_context.world->tick;
		const auto original_name = get_world_file_name();
		GameUI::set_paused(true);
		for (int speed : {1, 2, 4, 99}) {
			GameUI::set_game_speed(speed);
			save_world(get_world_file_name());
			set_world_file_name("Pause Check.sfc");
			save_world(get_world_file_name());
			SDL_Delay(120);
			update_everything();
			if (!GameUI::paused() || g_engine_context.world->tick != tick) throw Exception("F033: paused world advanced across save/speed change");
		}
		set_world_file_name(original_name);
		GameUI::set_game_speed(1);
		GameUI::set_paused(false);
		SDL_Delay(120);
		update_everything();
		if (g_engine_context.world->tick == tick) throw Exception("F033: world did not resume");
		fmt::print("TEST F033 PASS: save, Save As, speeds 1/2/4/Max preserve tick {}; resume advances to {}\n", tick, g_engine_context.world->tick);
	}
    // Native UI integration check, restricted to an explicitly marked scratch copy.
    const bool kit_check = std::getenv("OPENC1_KIT_CHECK") != nullptr;
    if (kit_check) {
        if (session_profile().empty() || !fs::exists(fs::path(datapath) / ".kit-test-scratch"))
            throw Exception("Kit checks require an isolated profile and .kit-test-scratch data copy");
        if (const char* specimen = std::getenv("OPENC1_KIT_CHECK_IMPORT")) {
            for (int n = 0; n < 20; ++n) {
                auto* c = import_creature(specimen, 2591, 927, false);
                if (n == 0) g_engine_context.world->current_norn = c->uid;
            }
        }
        save_world("Kit Check.sfc");
        GameUI::set_paused(true);
        Kits::open_for_testing("all");
        // Pixel regression for F066: the entire bottom row must survive capture.
        RenderSystem pattern;
        const auto& palette = g_engine_context.images->default_palette();
        pattern.add(create_render_item_rect(Rect2f{0, 0, 16, 7}, palette[10]));
        pattern.add(create_render_item_rect(Rect2f{0, 8, 16, 7}, palette[200]));
        UIImages::request_photo(Rect2i{0, 0, 16, 16}, [](int32_t w, int32_t h, const std::vector<uint8_t>& pixels) {
            fmt::print("TEST F066 pixels: {}x{}, {} bytes, first {}, last {}\n", w, h, pixels.size(), pixels.empty() ? -1 : pixels.front(), pixels.empty() ? -1 : pixels.back());
            const auto& pal = g_engine_context.images->default_palette();
            const auto same_rgb = [&](uint8_t a, uint8_t b) { return pal[a].r == pal[b].r && pal[a].g == pal[b].g && pal[a].b == pal[b].b; };
            if (w != 16 || h != 16 || pixels.size() != 256 || !same_rgb(pixels.front(), 10) || !same_rgb(pixels.back(), 200))
                throw Exception("F066 photograph rectangle/orientation regression");
            fmt::print("TEST F066 PASS: 16x16 capture preserves first and last rows\n");
        });
        UIImages::take_requested_photo(pattern);
        fmt::print("TEST KIT POPULATION: {} creatures before save/reload\n", count_living_creatures());
    }
    const bool polish_check = std::getenv("OPENC1_POLISH_CHECK") != nullptr;
    if (polish_check) {
        if (session_profile().empty() || !fs::exists(fs::path(datapath) / ".kit-test-scratch"))
            throw Exception("Polish checks require an isolated marked scratch copy");
        const auto tick = g_engine_context.world->tick;
        const auto living = count_living_creatures();
        const auto before_name = get_world_file_name();
        save_world("Polish Check.sfc");
        auto broken = sfc_dump_everything();
        broken.map->background->filename = "xxxx";
        {
            FileWriter writer(fs::path(datapath) / "Polish Invalid.sfc");
            sfc::write_sfc_v1_file(writer, broken);
            writer.close();
        }
        bool rejected = false;
        try { load_world(fs::path(datapath) / "Polish Invalid.sfc", "Polish Invalid.sfc"); }
        catch (const std::exception&) { rejected = true; }
        if (!rejected || g_engine_context.world->tick != tick || count_living_creatures() != living || get_world_file_name() != before_name)
            throw Exception("Failed-load rollback did not preserve the current world");
        fs::remove(fs::path(datapath) / "Polish Invalid.sfc");
        for (int attempt = 0; attempt < 3; ++attempt) {
            GameUI::set_paused(true);
            load_world(find_world("Polish Check.sfc"), "Polish Check.sfc");
            if (!GameUI::paused() || count_living_creatures() != living)
                throw Exception("Repeated world load lost pause or population");
        }
        GameUI::set_paused(false);
        fmt::print("TEST POLISH LOAD PASS: failed asset load restored tick/population/name; three reloads preserved pause\n");
    }
    if (std::getenv("OPENC1_WATCHDOG_CHECK")) {
        if (session_profile().empty() || !fs::exists(fs::path(datapath) / ".kit-test-scratch"))
            throw Exception("Watchdog checks require an isolated marked scratch copy");
        CrashReport::heartbeat();
        CrashReport::begin_native_wait();
        SDL_Delay(9500);
        CrashReport::end_native_wait();
        if (fs::is_directory(CrashReport::reports_folder())) {
            for (const auto& file : fs::directory_iterator(CrashReport::reports_folder()))
                if (file.path().filename().string().rfind("not responding", 0) == 0)
                    throw Exception("Native wait incorrectly generated a hang report");
        }
        fmt::print("TEST WATCHDOG PASS: expected 9.5-second native wait did not generate a hang report\n");
    }
    int polish_frame = 0;
    int kit_check_frame = 0;
	// run loop
	const auto initial_tick = g_engine_context.world->tick;
	const auto session_start = std::chrono::steady_clock::now();
	const char* duration_env = std::getenv("OPENC2E_SESSION_DURATION_MS");
	const auto session_duration = duration_env ? std::strtoll(duration_env, nullptr, 10) : 0;
	get_backend()->run([&] {
        if (polish_check) {
            ++polish_frame;
            auto& io = ImGui::GetIO();
            if (polish_frame == 5) io.AddFocusEvent(true);
            if (polish_frame == 10) io.AddKeyEvent(ImGuiKey_F9, true);
            if (polish_frame == 11) io.AddKeyEvent(ImGuiKey_F9, false);
            if (polish_frame == 20) {
                auto* window = ImGui::FindWindowByName("Load world");
                if (!window || !window->WasActive || !GameUI::paused()) throw Exception("Load browser shortcut/pause failed");
                fmt::print("TEST POLISH UI: load browser visible and simulation paused\n");
            }
            if (polish_frame == 30 || polish_frame == 60) io.AddKeyEvent(ImGuiKey_Escape, true);
            if (polish_frame == 31 || polish_frame == 61) io.AddKeyEvent(ImGuiKey_Escape, false);
            if (polish_frame == 40) { io.AddKeyEvent(ImGuiMod_Ctrl, true); io.AddKeyEvent(ImGuiMod_Shift, true); io.AddKeyEvent(ImGuiKey_S, true); }
            if (polish_frame == 41) { io.AddKeyEvent(ImGuiKey_S, false); io.AddKeyEvent(ImGuiMod_Shift, false); io.AddKeyEvent(ImGuiMod_Ctrl, false); }
            if (polish_frame == 50) {
                auto* window = ImGui::FindWindowByName("Save game as");
                if (!window || !window->WasActive || !GameUI::paused()) throw Exception("Save dialog shortcut/pause failed");
                fmt::print("TEST POLISH UI: named save dialog visible and simulation paused\n");
            }
            if (polish_frame == 80) {
                if (GameUI::paused()) throw Exception("Closing world dialogs did not restore resume state");
                fmt::print("TEST POLISH UI PASS: load/save keyboard flow, cancel and resume\n");
                return false;
            }
        }
        if (kit_check) {
            ++kit_check_frame;
            if (kit_check_frame == 64 || kit_check_frame == 160) {
                Kits::world_changed();
                int windows = 0; auto** all = SDL_GetWindows(&windows); SDL_free(all);
                if (windows != 1) throw Exception("Kit closure left stale native windows");
                fmt::print("TEST KIT LIFECYCLE: closed all windows and discarded transient state\n");
            }
            if (kit_check_frame == 65 || kit_check_frame == 161) Kits::open_for_testing("all");
            if (kit_check_frame == 66 || kit_check_frame == 98 || kit_check_frame == 162) {
                int windows = 0; auto** all = SDL_GetWindows(&windows); SDL_free(all);
                const int expected = UIStyle::classic() ? 11 : 1;
                if (windows != expected) throw Exception("Native kit slot/window count did not recover");
                fmt::print("TEST KIT WINDOWS: {} windows, expected {}\n", windows, expected);
            }
            if (kit_check_frame == 96) {
                load_world(find_world("Kit Check.sfc"), "Kit Check.sfc");
                GameUI::set_paused(true);
                Kits::open_for_testing("all");
                fmt::print("TEST KIT RELOAD: {} creatures after reload\n", count_living_creatures());
            }
            if (kit_check_frame == 192) {
                g_engine_context.world->current_norn = {};
                fmt::print("TEST KIT SUBJECT: no selected creature\n");
            }
            if (kit_check_frame == 224) {
                for (auto* obj : *g_engine_context.objects) if (obj->as_creature()) {
                    g_engine_context.world->current_norn = obj->uid; break;
                }
                GameUI::set_paused(false);
            }
            if (kit_check_frame == 256) {
                fmt::print("TEST KIT PASS: pages, close/reopen, save/reload, no-subject and resume completed\n");
                return false;
            }
        }
		// handle ui events
		BackendEvent event;
		while (get_backend()->pollEvent(event)) {
			g_engine_context.viewport->handle_event(event);
			// while a recording plays, the hand can't reach the world
			if (!RecordingUI::playing_back()) {
				g_engine_context.pointer->handle_event(event);
			}
		}

		// testing: OPENC2_TEST_LOAD_WORLD="<file>[:<new name>]" asks for that world after 3 s, as
		// File > New (World.sfc with a new name) or Open does
		if (const char* test_world = std::getenv("OPENC2_TEST_LOAD_WORLD")) {
			static const auto asked_at = std::chrono::steady_clock::now() + std::chrono::seconds(3);
			static bool asked = false;
			if (!asked && std::chrono::steady_clock::now() > asked_at) {
				asked = true;
				const std::string spec = test_world;
				const auto colon = spec.find(':');
				GameUI::request_world_load(spec.substr(0, colon), colon == std::string::npos ? std::string() : spec.substr(colon + 1));
			}
		}
		// a world the player asked for, loaded before anything else this frame
		if (auto file = GameUI::take_world_to_load(); !file.empty()) {
			auto path = find_world(file);
			try {
				if (path.empty()) {
					throw Exception(fmt::format("couldn't find {}", file));
				}
				RecordingUI::close();
				if (is_c2()) {
					switch_c2_world(path, file);
				} else {
					load_world(path, file);
				}
			} catch (std::exception& e) {
				fmt::print(stderr, "* Couldn't load {:?}: {}\n", file, e.what());
				GameUI::world_load_failed();
				GameUI::show_message(fmt::format("Couldn't open {}: {}", file, e.what()));
			}
		}

		// all game sounds stop while the window is in the background or minimised, as in the
		// original (batch 4, Q23)
		g_engine_context.sounds->set_muted(SDL_GetKeyboardFocus() == nullptr && !GameUI::options().sound_in_background);

		// debugging: OPENCREATURES1_TEST_CRASH=memory|exception|hang crashes (or hangs for 12 s)
		// on purpose after 3 s, to test crash and not-responding reports
		if (const char* crash = std::getenv("OPENCREATURES1_TEST_CRASH")) {
			static auto start = std::chrono::steady_clock::now();
			if (std::chrono::steady_clock::now() - start > std::chrono::seconds(3)) {
				if (std::string(crash) == "exception") {
					throw Exception("a test exception from OPENCREATURES1_TEST_CRASH");
				}
				if (std::string(crash) == "hang") {
					static auto until = std::chrono::steady_clock::now() + std::chrono::seconds(12);
					while (std::chrono::steady_clock::now() < until) {
						// stuck, as a hang would be (then carries on)
					}
				} else {
					volatile int* nowhere = nullptr;
					*nowhere = 1;
				}
			}
		}
		CrashReport::heartbeat();

		// the interface
		GameUI::draw();

		// update world
		update_everything();

		// draw
		draw_everything();
		if (session_duration > 0 && std::chrono::steady_clock::now() - session_start >= std::chrono::milliseconds(session_duration)) return false;
		return !GameUI::quit_requested();
	});

	fmt::print("SESSION C1: parsed=yes rendered=yes simulation_ticks={} final_tick={}\n", g_engine_context.world->tick - initial_tick, g_engine_context.world->tick);

	Recording::stop();
	RecordingUI::close();
    Kits::flush_records();
	// save world data
	if (no_save) {
		fmt::print("* Not saving\n");
	} else {
		save_world(get_world_file_name());
		fmt::print("* Saved world to: {}\n", get_world_file_name());
	}

	if (!no_save && !session_profile().empty()) {
		const auto name = get_world_file_name();
		if (fs::path(name).filename() != fs::path(name)) throw Exception("Session world must stay inside its copied installation");
		std::ofstream record(session_profile() / "active-world.txt");
		record.exceptions(std::ios::failbit | std::ios::badbit);
		record << name << '\n';
		record.close();
	}
	GameUI::save_options();

	// explicitly destroy game data
	// C1ControlledSounds need to be destroyed before the AudioBackend is destroyed,
	// because they'll try to stop their AudioChannel.
    Kits::world_changed();
	g_engine_context.reset();
	if (auto* audio = get_audio_backend()) audio->shutdown();

	return 0;
	} catch (const std::exception& e) {
        fmt::print(stderr, "World startup/runtime failed: {}\n", e.what());
        // Error exits need the same resource ordering as a normal shutdown. Static
        // SDL_mixer tracks must not outlive their mixer after a rejected world.
        Recording::stop();
        RecordingUI::close();
        Kits::world_changed();
        g_engine_context.reset();
        if (auto* audio = get_audio_backend()) audio->shutdown();
        return 1;
	}

}

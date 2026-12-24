#include "C2Kits.h"
#include "GameText.h"
#include "UIStyle.h"
#include "C2OrganNames.h"
#include "C2Population.h"

#include "C2Brain.h"
#include "C2Chemistry.h"
#include "C2Cob.h"
#include "C2Creatures.h"
#include "C2Genetics.h"
#include "C2History.h"
#include "C2World.h"
#include "EngineContext.h"
#include "GameUI.h"
#include "Kits.h"
#include "KitPreferences.h"
#include "PathManager.h"
#include "PersistentFile.h"
#include "PhotoAlbum.h"
#include "UIImages.h"
#include "WorldSystems.h"
#include "ViewportManager.h"
#include "WorldState.h"
#include "common/Ascii.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "objects/Creature.h"
#include "objects/ObjectManager.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <cfloat>
#include <deque>
#include <fmt/core.h>
#include <fstream>
#include <imgui.h>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

// The Creatures 2 kits (Clean Specs/Creatures 2/30-KITS.md and 20-HISTORY-AND-GENEALOGY.md):
// the same pages and figures as the original's, drawn in this engine's own style. They read the
// creature directly instead of through the original's automation requests.
namespace C2Kits {

namespace {

const char* const STAGES[7] = {"Baby", "Child", "Adolescent", "Youth", "Adult", "Elderly", "Senile"}; // C2-HIST-022
// the actions by number (C2-ACT-002)
const char* const ACTIONS[16] = {"look", "push", "pull", "deactivate", "approach", "retreat", "get", "drop",
	"express need", "rest", "walk west", "walk east", "eat", "hit", "14", "15"};
const char* const LOBES[10] = {"Perception lobe", "Drives lobe", "Stim source lobe", "Verb lobe", "Noun lobe",
	"General sense lobe", "Decision lobe", "Attention lobe", "Concept lobe", "Regulator lobe"};

// the kit's own names by position: 10 and up are "Mutant lobe" (C2-KIT-020)
const char* lobe_name(size_t i) {
	static const char* const CLASSIC[10] = {"Perception lobe", "Drives lobe", "Stim source lobe", "Verb lobe", "Noun lobe",
		"Sense lobe", "Decision lobe", "Attention lobe", "Concept lobe", "Regulator"};
	if (UIStyle::classic()) {
		return i < 10 ? CLASSIC[i] : "Mutant lobe";
	}
	return i < 10 ? LOBES[i] : "Lobe";
}

std::string& fired_alarms() {
	static std::string text;
	return text;
}


// ---- Photographs (C2-HIST-060 to 063) ----

// An album is `Photo_<moniker>.s16` in the world's History folder: a u32 of flags (1 for 5-6-5
// pixels), a u16 count, then each image's u32 offset, u16 width and u16 height, then the pixels,
// two bytes each. Here the pictures are held as 24-bit colour.
struct C2Photo {
	int32_t width = 0, height = 0;
	std::vector<uint8_t> rgb;
};

fs::path photo_path(const std::string& moniker) {
	return C2History::folder() / ("Photo_" + moniker + ".s16");
}

std::vector<C2Photo> load_photos(const std::string& moniker) {
	std::vector<C2Photo> photos;
	std::ifstream in(photo_path(moniker), std::ios::binary);
	if (!in) {
		return photos;
	}
	const std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	auto u16 = [&](size_t at) { return at + 2 <= d.size() ? static_cast<uint32_t>(d[at] | d[at + 1] << 8) : 0u; };
	auto u32 = [&](size_t at) { return u16(at) | u16(at + 2) << 16; };
	if (d.size() < 6) {
		return photos;
	}
	const bool is565 = (u32(0) & 1) != 0;
	const uint32_t count = u16(4);
	for (uint32_t i = 0; i < count && i < 1000; ++i) {
		const size_t head = 6 + 8 * i;
		C2Photo p;
		const size_t offset = u32(head);
		p.width = static_cast<int32_t>(u16(head + 4));
		p.height = static_cast<int32_t>(u16(head + 6));
		const size_t pixels = static_cast<size_t>(p.width) * static_cast<size_t>(p.height);
		if (pixels == 0 || offset + pixels * 2 > d.size()) {
			break;
		}
		p.rgb.resize(pixels * 3);
		for (size_t n = 0; n < pixels; ++n) {
			const uint32_t v = u16(offset + n * 2);
			const uint32_t r = is565 ? v >> 11 & 31 : v >> 10 & 31, g = is565 ? v >> 5 & 63 : v >> 5 & 31, b = v & 31;
			p.rgb[n * 3] = static_cast<uint8_t>(r << 3 | r >> 2);
			p.rgb[n * 3 + 1] = static_cast<uint8_t>(is565 ? g << 2 | g >> 4 : g << 3 | g >> 2);
			p.rgb[n * 3 + 2] = static_cast<uint8_t>(b << 3 | b >> 2);
		}
		photos.push_back(std::move(p));
	}
	return photos;
}

void save_photos(const std::string& moniker, const std::vector<C2Photo>& photos) {
	std::vector<uint8_t> out;
	auto u16 = [&](uint32_t v) { out.push_back(static_cast<uint8_t>(v)); out.push_back(static_cast<uint8_t>(v >> 8)); };
	auto u32 = [&](uint32_t v) { u16(v & 0xffff); u16(v >> 16); };
	u32(1); // 5-6-5
	u16(static_cast<uint32_t>(photos.size()));
	uint32_t offset = 6 + 8 * static_cast<uint32_t>(photos.size());
	for (const auto& p : photos) {
		u32(offset);
		u16(static_cast<uint32_t>(p.width));
		u16(static_cast<uint32_t>(p.height));
		offset += static_cast<uint32_t>(p.width * p.height * 2);
	}
	for (const auto& p : photos) {
		for (size_t n = 0; n < static_cast<size_t>(p.width * p.height); ++n) {
			u16((p.rgb[n * 3] >> 3) << 11 | (p.rgb[n * 3 + 1] >> 2) << 5 | p.rgb[n * 3 + 2] >> 3);
		}
	}
	std::error_code err;
	fs::create_directories(C2History::folder(), err);
	write_persistent_file(photo_path(moniker), out.data(), out.size());
}

std::string s_photo_for; // the creature a photograph is being taken of
std::string s_photo_status;
std::map<std::string, int32_t> s_photo_shown;

void photo_taken(int32_t width, int32_t height, const std::vector<uint8_t>& rgb) {
	if (s_photo_for.empty()) {
		return;
	}
	auto photos = load_photos(s_photo_for);
	photos.push_back(C2Photo{width, height, rgb});
	try {
		save_photos(s_photo_for, photos);
		s_photo_shown[s_photo_for] = static_cast<int32_t>(photos.size()) - 1;
		s_photo_status.clear();
	} catch (const std::exception& e) {
		s_photo_status = e.what();
	}
	s_photo_for.clear();
}

// Draws a photograph, the picture's size
void show_photo(const std::string& moniker, int32_t index, const C2Photo& p, float scale = 1.f) {
	uint32_t hash = 2166136261u; // the picture's own bytes name its texture
	for (size_t i = 0; i < p.rgb.size(); i += 7) {
		hash = (hash ^ p.rgb[i]) * 16777619u;
	}
	if (const auto* bmp = UIImages::rgb_image(fmt::format("c2photo:{}:{}:{:08x}", moniker, index, hash), p.width, p.height, p.rgb)) {
		ImGui::Image(bmp->texture, ImVec2(static_cast<float>(p.width) * scale, static_cast<float>(p.height) * scale));
	} else {
		ImGui::Dummy(ImVec2(static_cast<float>(p.width) * scale, static_cast<float>(p.height) * scale));
	}
}

// the Owner Kit's Photo page (C2-HIST-060 to 062)
void draw_photo_page(Creature& c) {
	auto photos = load_photos(c.moniker);
	int32_t& shown = s_photo_shown[c.moniker];
	shown = photos.empty() ? -1 : std::clamp(shown, 0, static_cast<int32_t>(photos.size()) - 1);
	if (shown >= 0) {
		show_photo(c.moniker, shown, photos[static_cast<size_t>(shown)]);
	} else {
		ImGui::Dummy(ImVec2(120, 140));
		ImGui::SameLine();
		ImGui::TextDisabled("No photographs yet");
	}
	ImGui::BeginDisabled(shown <= 0);
	if (ImGui::Button("< Prev")) {
		--shown;
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::Text("%d (Of %zu)", shown + 1, photos.size());
	ImGui::SameLine();
	ImGui::BeginDisabled(shown < 0 || shown + 1 >= static_cast<int32_t>(photos.size()));
	if (ImGui::Button("Next >")) {
		++shown;
	}
	ImGui::EndDisabled();
	// testing: OPENC2_TEST_PHOTO=1 presses Take Photo once, after the view has settled
	static int test_frames = 0;
	const bool test_press = std::getenv("OPENC2_TEST_PHOTO") && ++test_frames == 30;
	if (ImGui::Button("Take Photo") || test_press) {
		// the view centres on the creature, and a 120 by 140 picture of what is drawn there is
		// added to the album; the creature must be wholly in view (C2-HIST-060)
		Rect2i rect;
		if (PhotoAlbum::frame_creature(c, rect)) {
			s_photo_for = c.moniker;
			UIImages::request_photo_rgb(rect, photo_taken);
			s_photo_status.clear();
		} else {
			s_photo_status = "Photo failed";
		}
	}
	ImGui::SameLine();
	ImGui::BeginDisabled(shown < 0);
	if (ImGui::Button("Delete Photo")) {
		photos.erase(photos.begin() + shown);
		try {
			save_photos(c.moniker, photos);
		} catch (const std::exception& e) {
			s_photo_status = e.what();
		}
		shown = std::max(0, shown - 1);
	}
	ImGui::SameLine();
	if (ImGui::Button("Export...") && shown >= 0) {
		// a 24-bit Windows bitmap in the world's Photos folder (C2-HIST-062)
		const auto& p = photos[static_cast<size_t>(shown)];
		if (SDL_Surface* surface = SDL_CreateSurfaceFrom(p.width, p.height, SDL_PIXELFORMAT_RGB24, const_cast<uint8_t*>(p.rgb.data()), p.width * 3)) {
			const auto folder = current_world_folder() / "Photos";
			std::error_code err;
			fs::create_directories(folder, err);
			const std::string name = fmt::format("{} photo {}.bmp", c.moniker, shown + 1);
			s_photo_status = SDL_SaveBMP(surface, (folder / name).string().c_str()) ? "Saved " + (folder / name).string() : "Couldn't save the photograph";
			SDL_DestroySurface(surface);
		}
	}
	ImGui::EndDisabled();
	if (!s_photo_status.empty()) {
		ImGui::TextDisabled("%s", s_photo_status.c_str());
	}
}

Creature* selected() {
	// with none chosen, the first living Norn, so a kit has something to show
	if (!g_engine_context.objects->try_get(g_engine_context.world->current_norn)) {
		for (auto* o : *g_engine_context.objects) {
			if (auto* c = o->as_creature(); c && c->genus == 1 && !c->dead) {
				g_engine_context.world->current_norn = c->uid;
				break;
			}
		}
	}
	auto* o = g_engine_context.objects->try_get(g_engine_context.world->current_norn);
	return o ? o->as_creature() : nullptr;
}

// A kit that shows one creature: with none chosen, classic keeps the cover and the pages, all
// empty (C2-KIT-006); otherwise it asks for one. Opens the tab bar and the cover when there is
// a creature.
bool begin_creature_kit(Creature*& c, const char* bar, const char* cover, std::initializer_list<const char*> pages) {
	c = selected();
	if (!c && !UIStyle::classic()) {
		ImGui::TextDisabled("Choose a creature first.");
		return false;
	}
	if (!ImGui::BeginTabBar(bar)) {
		return false;
	}
	Kits::cover(cover);
	if (!c) {
		for (const char* page : pages) {
			if (Kits::page(page)) {
				ImGui::EndTabItem();
			}
		}
		ImGui::EndTabBar();
		return false;
	}
	return true;
}

std::string stage_name(int32_t stage) {
	return stage >= 0 && stage <= 6 ? STAGES[stage] : "???";
}

// `hh:mm` from the age counter: 600 counts a displayed minute (C2-HIST-052)
std::string age_text(const Creature& c) {
	const uint32_t minutes = c.age_ticks / 600;
	return fmt::format("{:02}:{:02}", minutes / 60, minutes % 60);
}

std::string date_text(uint32_t time, const char* format) {
	if (!time) {
		return "-";
	}
	const std::time_t t = time;
	std::tm local{};
#ifdef _WIN32
	localtime_s(&local, &t);
#else
	localtime_r(&t, &local);
#endif
	char text[64];
	std::strftime(text, sizeof text, format, &local);
	return text;
}

void bar(const char* label, float value, float width = 220) {
	ImGui::TextUnformatted(label);
	ImGui::SameLine(130);
	ImGui::ProgressBar(std::clamp(value / 255.f, 0.f, 1.f), ImVec2(width, 0), "");
	ImGui::SameLine();
	ImGui::Text("%.0f", value);
}

// Up to six lines over time, with a "100%" top line (C2-KIT-052, C2-KIT-060)
struct Graph {
	std::vector<int32_t> chemicals;
	std::map<int32_t, std::deque<uint8_t>> samples;
	double last = 0;
	size_t span = 240; // samples across the width (classic Biochem: 50 or 256, C2-KIT-065)

	void sample(const Creature& c, double period) {
		const double now = ImGui::GetTime();
		if (now - last < period) {
			return;
		}
		last = now;
		const auto& chem = C2Creatures::body(c).chemicals;
		for (const int32_t n : chemicals) {
			auto& s = samples[n];
			s.push_back(chem[static_cast<size_t>(n)]);
			if (s.size() > std::max<size_t>(span, 256)) {
				s.pop_front();
			}
		}
	}

	void draw(float height = 160, float fixed_width = 0) {
		static const ImU32 COLOURS[6] = {IM_COL32(230, 80, 80, 255), IM_COL32(80, 180, 240, 255), IM_COL32(110, 210, 110, 255),
			IM_COL32(240, 200, 60, 255), IM_COL32(200, 120, 230, 255), IM_COL32(240, 150, 70, 255)};
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float width = fixed_width > 0 ? fixed_width : std::max(200.f, ImGui::GetContentRegionAvail().x - 150);
		auto* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), IM_COL32(20, 24, 28, 255));
		draw->AddText(ImVec2(at.x + 4, at.y + 2), IM_COL32(150, 150, 150, 255), "100%");
		for (size_t i = 0; i < chemicals.size() && i < 6; ++i) {
			const auto& s = samples[chemicals[i]];
			const size_t first = s.size() > span ? s.size() - span : 0;
			const float steps = static_cast<float>(std::max<size_t>(span, 2) - 1);
			for (size_t k = first + 1; k < s.size(); ++k) {
				const float x0 = at.x + width * static_cast<float>(k - 1 - first) / steps, x1 = at.x + width * static_cast<float>(k - first) / steps;
				draw->AddLine(ImVec2(x0, at.y + height * (1 - s[k - 1] / 255.f)), ImVec2(x1, at.y + height * (1 - s[k] / 255.f)), COLOURS[i], 2);
			}
			draw->AddText(ImVec2(at.x + width + 8, at.y + 4 + 16.f * static_cast<float>(i)), COLOURS[i], Kits::chemical_name(static_cast<size_t>(chemicals[i])).c_str());
		}
		ImGui::Dummy(ImVec2(width + 150, height));
	}
};

// Bar-separated lines of an Applet Data file, comments left out (C2-KIT-060, C2-KIT-063)
std::vector<std::vector<std::string>> applet_lines(const std::string& name) {
	std::vector<std::vector<std::string>> lines;
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "Applet Data/" + name);
	std::ifstream in(path);
	std::string line;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (line.empty() || line[0] == '#') {
			continue;
		}
		std::vector<std::string> fields;
		std::stringstream parts(line);
		std::string field;
		while (std::getline(parts, field, '|')) {
			fields.push_back(field);
		}
		lines.push_back(fields);
	}
	return lines;
}

// what the field shows besides the lobes: a grid over the cells, and the connections of the
// firing neurons by class (bit 0 class 0, bit 1 class 1; C2-KIT-021, 022)
struct FieldOptions {
	bool lobe_grid = false; // a dark green grid in each lobe (Layout, cells over 3 px)
	bool grid = false; // a grid over the whole field (Activity's Grid box)
	bool fill_lobes = true; // the lobes as dark green blocks (Activity in classic: outlines only)
	int dendrite_mask = 0;
};

void field_view(const C2Brain::Brain& brain, float cell, int32_t selected_lobe, int32_t* clicked_lobe, int32_t* clicked_cell, int32_t chosen_lobe = -1, int32_t chosen_cell = -1, FieldOptions options = {}) {
	const ImVec2 at = ImGui::GetCursorScreenPos();
	auto* draw = ImGui::GetWindowDrawList();
	draw->AddRectFilled(at, ImVec2(at.x + 64 * cell, at.y + 64 * cell), IM_COL32(0, 0, 0, 255));
	for (size_t i = 0; i < brain.lobes.size(); ++i) {
		const auto& lobe = brain.lobes[i];
		const ImVec2 a(at.x + lobe.x * cell, at.y + lobe.y * cell);
		const ImVec2 b(a.x + lobe.width * cell, a.y + lobe.height * cell);
		if (options.fill_lobes) {
			draw->AddRectFilled(a, b, IM_COL32(0, 60, 0, 255));
		}
		for (size_t n = 0; n < lobe.neurons.size(); ++n) {
			const uint8_t state = lobe.neurons[n].state;
			if (state) {
				const float x = a.x + static_cast<float>(n % lobe.width) * cell, y = a.y + static_cast<float>(n / lobe.width) * cell;
				if (UIStyle::classic()) {
					// the original's green: level (state / 4) x 4, at least 1; level + 64 under
					// 192, else 255 (C2-COMM-019, 020)
					const int level = std::max(1, state / 4 * 4);
					const int green = level < 192 ? level + 64 : 255;
					draw->AddRectFilled(ImVec2(x, y), ImVec2(x + cell, y + cell), IM_COL32(0, green, 0, 255));
				} else {
					draw->AddRectFilled(ImVec2(x, y), ImVec2(x + cell - 1, y + cell - 1), IM_COL32(state, state, 60, 255));
				}
			}
		}
		if (options.lobe_grid && cell > 3) {
			for (int32_t gx = 1; gx < lobe.width; ++gx) {
				draw->AddLine(ImVec2(a.x + static_cast<float>(gx) * cell, a.y), ImVec2(a.x + static_cast<float>(gx) * cell, b.y), IM_COL32(0, 100, 0, 255));
			}
			for (int32_t gy = 1; gy < lobe.height; ++gy) {
				draw->AddLine(ImVec2(a.x, a.y + static_cast<float>(gy) * cell), ImVec2(b.x, a.y + static_cast<float>(gy) * cell), IM_COL32(0, 100, 0, 255));
			}
		}
		draw->AddRect(a, b, static_cast<int32_t>(i) == selected_lobe ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 140, 0, 255));
	}
	if (options.grid) {
		for (int g = 1; g < 64; ++g) {
			const float o = static_cast<float>(g) * cell;
			draw->AddLine(ImVec2(at.x + o, at.y), ImVec2(at.x + o, at.y + 64 * cell), IM_COL32(40, 40, 40, 255));
			draw->AddLine(ImVec2(at.x, at.y + o), ImVec2(at.x + 64 * cell, at.y + o), IM_COL32(40, 40, 40, 255));
		}
	}
	if (options.dendrite_mask) {
		// the connections of every firing neuron, class 0 red and class 1 blue
		for (const auto& lobe : brain.lobes) {
			for (size_t n = 0; n < lobe.neurons.size(); ++n) {
				if (!lobe.neurons[n].state) {
					continue;
				}
				const ImVec2 from(at.x + (static_cast<float>(lobe.x) + static_cast<float>(n % lobe.width) + 0.5f) * cell, at.y + (static_cast<float>(lobe.y) + static_cast<float>(n / lobe.width) + 0.5f) * cell);
				for (int type = 0; type < 2; ++type) {
					const auto source = lobe.types[static_cast<size_t>(type)].source_lobe;
					if (!(options.dendrite_mask & (1 << type)) || source >= brain.lobes.size()) {
						continue;
					}
					const auto& sl = brain.lobes[source];
					for (const auto& d : lobe.neurons[n].dendrites[type]) {
						if (d.strength == 0 || d.source >= sl.neurons.size()) {
							continue;
						}
						const ImVec2 to(at.x + (static_cast<float>(sl.x) + static_cast<float>(d.source % sl.width) + 0.5f) * cell, at.y + (static_cast<float>(sl.y) + static_cast<float>(d.source / sl.width) + 0.5f) * cell);
						const int v = 128 + d.strength * 126 / 255;
						draw->AddLine(from, to, type == 0 ? IM_COL32(v, 0, 0, 160) : IM_COL32(0, 0, v, 160));
					}
				}
			}
		}
	}
	// a chosen neuron's connections: class 0 red, class 1 blue, brighter for stronger (C2-KIT-021)
	if (chosen_lobe >= 0 && static_cast<size_t>(chosen_lobe) < brain.lobes.size() && chosen_cell >= 0 && static_cast<size_t>(chosen_cell) < brain.lobes[static_cast<size_t>(chosen_lobe)].neurons.size()) {
		const auto& lobe = brain.lobes[static_cast<size_t>(chosen_lobe)];
		const auto centre = [&](const C2Brain::Lobe& l, size_t n) {
			return ImVec2(at.x + (static_cast<float>(l.x) + static_cast<float>(n % l.width) + 0.5f) * cell, at.y + (static_cast<float>(l.y) + static_cast<float>(n / l.width) + 0.5f) * cell);
		};
		const ImVec2 from = centre(lobe, static_cast<size_t>(chosen_cell));
		for (int type = 0; type < 2; ++type) {
			const auto source = lobe.types[static_cast<size_t>(type)].source_lobe;
			if (source >= brain.lobes.size()) {
				continue;
			}
			for (const auto& d : lobe.neurons[static_cast<size_t>(chosen_cell)].dendrites[type]) {
				if (d.strength == 0 || d.source >= brain.lobes[source].neurons.size()) {
					continue;
				}
				const int v = 128 + d.strength * 126 / 255;
				draw->AddLine(from, centre(brain.lobes[source], d.source), type == 0 ? IM_COL32(v, 0, 0, 255) : IM_COL32(0, 0, v, 255));
			}
		}
		draw->AddRect(ImVec2(from.x - cell / 2, from.y - cell / 2), ImVec2(from.x + cell / 2, from.y + cell / 2), IM_COL32(255, 255, 255, 255));
	}
	ImGui::InvisibleButton("##field", ImVec2(64 * cell, 64 * cell));
	if (ImGui::IsItemHovered() || ImGui::IsItemClicked()) {
		const ImVec2 m = ImGui::GetMousePos();
		const int32_t x = static_cast<int32_t>((m.x - at.x) / cell), y = static_cast<int32_t>((m.y - at.y) / cell);
		for (size_t i = 0; i < brain.lobes.size(); ++i) {
			const auto& lobe = brain.lobes[i];
			if (x >= lobe.x && x < lobe.x + lobe.width && y >= lobe.y && y < lobe.y + lobe.height) {
				const int32_t index = (x - lobe.x) + lobe.width * (y - lobe.y);
				ImGui::SetTooltip("%s (%d)", lobe_name(i), index);
				if (ImGui::IsItemClicked() && clicked_lobe) {
					*clicked_lobe = static_cast<int32_t>(i);
					*clicked_cell = index;
				}
			}
		}
	}
}

} // namespace

// ---- Owner (C2-HIST-050 to 054) ----

void family_node(const C2History::Register& reg, const std::vector<C2History::Register>& all, int depth) {
	std::string label = reg.name.empty() ? reg.moniker : reg.name;
	label += reg.status == 1 ? " (Dead)" : reg.status == 2 ? " (Exported)" : "";
	if (!ImGui::TreeNode((label + "##" + reg.moniker + std::to_string(depth)).c_str())) {
		return;
	}
	if (depth < 12 && ImGui::TreeNode("Parents")) {
		for (auto [moniker, name] : {std::pair{reg.mother, reg.mother_name}, std::pair{reg.father, reg.father_name}}) {
			const auto it = std::find_if(all.begin(), all.end(), [&](const auto& r) { return r.moniker == moniker; });
			if (it != all.end()) {
				family_node(*it, all, depth + 1);
			} else {
				ImGui::BulletText("%s", name.empty() ? "<Unregistered>" : name.c_str());
			}
		}
		ImGui::TreePop();
	}
	if (depth < 12 && ImGui::TreeNode("Children")) {
		for (const auto& child : all) {
			if (child.mother == reg.moniker || child.father == reg.moniker) {
				family_node(child, all, depth + 1);
			}
		}
		ImGui::TreePop();
	}
	ImGui::TreePop();
}

void draw_owner() {
	Creature* c;
	if (!begin_creature_kit(c, "c2owner", "Applet Data/Owner.bmp", {"Owner", "Life", "Family", "Birth certificate", "Photo"})) {
		return;
	}
	auto& reg = C2Creatures::history(*c);
	if (Kits::page("Owner")) {
		static std::string for_moniker;
		static char name[64], owner[128], email[128], homepage[128], notes[512];
		if (for_moniker != c->moniker) {
			for_moniker = c->moniker;
			std::snprintf(name, sizeof name, "%s", reg.name.c_str());
			std::snprintf(owner, sizeof owner, "%s", reg.owner.c_str());
			std::snprintf(email, sizeof email, "%s", reg.email.c_str());
			std::snprintf(homepage, sizeof homepage, "%s", reg.homepage.c_str());
			std::snprintf(notes, sizeof notes, "%s", reg.notes.c_str());
		}
		ImGui::SeparatorText("Creature Information");
		// letters, digits, space, _ ? ! and Latin-1 letters only (C2-HIST-051)
		ImGui::InputText("Name", name, sizeof name, ImGuiInputTextFlags_CallbackCharFilter, [](ImGuiInputTextCallbackData* d) {
			const ImWchar ch = d->EventChar;
			const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '_' || ch == '?' || ch == '!' || (ch >= 0xC0 && ch <= 0xFF) || ch == 0xBF || ch == 0xA1;
			return ok ? 0 : 1;
		});
		ImGui::Text("Sex: %s    Age (hh:mm): %s    Moniker: %s", c->sex == 1 ? "Male" : "Female", age_text(*c).c_str(), c->moniker.c_str());
		ImGui::SeparatorText("Owner Information");
		ImGui::InputText("Owner", owner, sizeof owner);
		ImGui::InputText("E-mail", email, sizeof email);
		ImGui::InputText("Homepage", homepage, sizeof homepage);
		ImGui::InputTextMultiline("Notes", notes, sizeof notes, ImVec2(0, 70));
		if (ImGui::Button("Register Birth")) {
			// `[`, `]` and `|` become spaces (C2-HIST-051)
			const auto clean = [](const char* s) {
				std::string t(s);
				std::replace_if(t.begin(), t.end(), [](char ch) { return ch == '[' || ch == ']' || ch == '|'; }, ' ');
				return t;
			};
			C2History::Register details;
			details.owner = clean(owner);
			details.email = clean(email);
			details.homepage = clean(homepage);
			details.notes = clean(notes);
			C2History::set_details(*c, details);
			if (std::string(name) != reg.name && name[0]) {
				C2History::name(*c, clean(name));
			}
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Life")) {
		// the game log's lines for this creature (C2-HIST-031)
		std::ifstream log(C2History::folder() / "GameLog");
		std::string line;
		if (ImGui::BeginTable("life", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
			ImGui::TableSetupColumn("When");
			ImGui::TableSetupColumn("Event");
			ImGui::TableHeadersRow();
			while (std::getline(log, line)) {
				std::vector<std::string> f;
				std::stringstream parts(line);
				for (std::string x; std::getline(parts, x, '|');) {
					f.push_back(x);
				}
				if (f.size() < 3 || f[0] != c->moniker) {
					continue;
				}
				const std::string& e = f[2];
				const std::string what = e == "B" ? "Born" : e == "D" ? "Died" : e == "E" ? "Exported" : e == "I" ? "Imported"
					: e[0] == 'A' ? "Became " + stage_name(std::atoi(e.c_str() + 1)) : e[0] == 'N' ? "Named " + e.substr(1) : e;
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(date_text(static_cast<uint32_t>(std::stoul(f[1])), "%d %b %Y %H:%M").c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(what.c_str());
			}
			ImGui::EndTable();
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Family")) {
		const auto all = C2History::all();
		C2History::Register self = reg;
		if (const auto it = std::find_if(all.begin(), all.end(), [&](const auto& r) { return r.moniker == c->moniker; }); it != all.end()) {
			self = *it;
		}
		family_node(self, all, 0);
		ImGui::EndTabItem();
	}
	if (UIStyle::classic() && Kits::page("Birth certificate")) {
		// drawn on Applet Data/Certificate.bmp, 320 x 320 (C2-HIST-053); where the original wrote
		// each line isn't recorded, so the lines fill the plain middle of the paper
		const ImVec2 at = ImGui::GetCursorScreenPos();
		if (const auto* paper = UIImages::bitmap("Applet Data/Certificate.bmp")) {
			UIImages::draw_bitmap(ImGui::GetWindowDrawList(), paper, at, 1.0f);
		}
		ImGui::Dummy(ImVec2(320, 320));
		auto* draw = ImGui::GetWindowDrawList();
		const ImU32 ink = IM_COL32(70, 45, 20, 255);
		const auto line = [&](float y, const char* label, const std::string& value) {
			draw->AddText(ImVec2(at.x + 28, at.y + y), ink, label);
			draw->AddText(ImVec2(at.x + 110, at.y + y), ink, value.c_str());
		};
		line(100, "Name:", reg.name);
		line(125, "Mother:", reg.mother_name);
		line(150, "Father:", reg.father_name);
		line(175, "Date and time:", date_text(reg.birth_time, "%d %B %Y"));
		line(195, "", date_text(reg.birth_time, "%I:%M %p"));
		ImGui::EndTabItem();
	}
	if (!UIStyle::classic() && Kits::page("Birth certificate")) {
		ImGui::SeparatorText("Birth Certificate");
		ImGui::Text("Name: %s", reg.name.c_str());
		ImGui::Text("Mother: %s", reg.mother_name.empty() ? "-" : reg.mother_name.c_str());
		ImGui::Text("Father: %s", reg.father_name.empty() ? "-" : reg.father_name.c_str());
		ImGui::Text("Date and time: %s", date_text(reg.birth_time, "%d %B %Y   %I:%M %p").c_str());
		ImGui::Text("Place: %s", reg.birthplace.c_str());
		ImGui::EndTabItem();
	}
	if (ImGui::BeginTabItem("Photo", nullptr, std::getenv("OPENC2_TEST_PHOTO") ? ImGuiTabItemFlags_SetSelected : 0)) {
		draw_photo_page(*c);
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Health (C2-KIT-030) ----

// ---- Health Kit pictures (C2-KIT-037, 038) ----

// An organ's kind from what it does, the first match winning: reactions in order, then
// emitters, then receptors (C2-ORGAN-028). The Body is 0 and the brain 1, given by the caller.
int organ_kind(const C2Chemistry::Organ& o) {
	auto uses = [](const C2Chemistry::Reaction& r, int lo, int hi) {
		return (r.a >= lo && r.a <= hi && r.a) || (r.b >= lo && r.b <= hi && r.b);
	};
	auto makes = [](const C2Chemistry::Reaction& r, int lo, int hi) {
		return (r.c >= lo && r.c <= hi && r.c) || (r.d >= lo && r.d <= hi && r.d);
	};
	for (const auto& r : o.reactions) {
		if (uses(r, 18, 34) && makes(r, 1, 17)) return 2;
		if (uses(r, 117, 117) && makes(r, 44, 44)) return 7;
		if (uses(r, 99, 99) && makes(r, 100, 100)) return 8;
		if (uses(r, 100, 100) && makes(r, 99, 99)) return 9;
		if (uses(r, 96, 96) && makes(r, 95, 95)) return 10;
		if (uses(r, 113, 113) && makes(r, 152, 152)) return 11;
		if (uses(r, 78, 78) && makes(r, 75, 75)) return 12;
		if (uses(r, 75, 75) && makes(r, 78, 78)) return 13;
		if (uses(r, 73, 73) && makes(r, 70, 70)) return 14;
		if (uses(r, 92, 92) && makes(r, 4, 4)) return 15;
		if (uses(r, 14, 14) && makes(r, 156, 156)) return 16;
		if (uses(r, 248, 255) && makes(r, 240, 247)) return 17;
		if (uses(r, 172, 172) && makes(r, 4, 4)) return 18;
		if (uses(r, 113, 113) && makes(r, 113, 113)) return 19;
	}
	for (const auto& e : o.emitters) {
		if (e.chemical == 55) return 3;
		if (e.chemical == 56 || e.chemical == 59) return 4;
		if (e.chemical == 104 || e.chemical == 112) return 5;
	}
	for (const auto& r : o.receptors) {
		if (r.chemical == 76) return 6;
	}
	return 21;
}

// Fitness: the organs on Fitness.bmp, the monitor's heartbeat and the thermometer (C2-KIT-037)
void draw_fitness(const Creature& c) {
	const auto* back = UIImages::bitmap("Applet Data/Fitness.bmp");
	if (!back) {
		ImGui::TextDisabled("(Applet Data/Fitness.bmp isn't in the game folder)");
		return;
	}
	const auto& body = C2Creatures::body(c);
	const float avail = ImGui::GetContentRegionAvail().x;
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (avail - static_cast<float>(back->width)) / 2));
	const ImVec2 at = ImGui::GetCursorScreenPos();
	ImGui::Dummy(ImVec2(static_cast<float>(back->width), static_cast<float>(back->height)));
	auto* draw = ImGui::GetWindowDrawList();
	UIImages::draw_bitmap(draw, back, at, 1);
	// the six pictures: Left Lung, Right Lung, Pancreas, Intestine, Heart, Brain
	struct Picture {
		const char* name;
		float x, y, w, h;
		int base;
		int state = 0;
		bool data = false;
		int delay_sum = 0, records = 0;
	};
	static std::array<int, 6> steps{};
	std::array<Picture, 6> pictures = {{{"Left Lung", 129, 57, 36, 56, 0}, {"Right Lung", 197, 57, 36, 56, 3}, {"Pancreas", 167, 92, 28, 16, 6},
		{"Intestine", 159, 113, 44, 56, 9}, {"Heart", 165, 44, 32, 36, 12}, {"Brain", 35, 26, 48, 64, 16}}};
	auto record = [&](Picture& p, const C2Chemistry::Organ& o) {
		int state = 0;
		if (o.clock_rate < 3) {
			state = 3;
		} else if (o.lasting_life - o.current_life > 0.05f * o.full_life) {
			state = 2;
		} else if (o.lasting_life < 0.5f) {
			state = 1;
		}
		if (state) {
			p.state = state; // the last non-zero state wins
		}
		p.data = true;
		p.delay_sum += (255 - o.clock_rate) / 8;
		++p.records;
	};
	record(pictures[5], body.brain);
	int lungs = 0;
	for (size_t i = 1; i < body.organs.size(); ++i) {
		switch (organ_kind(body.organs[i])) {
			case 9: record(pictures[4], body.organs[i]); break;
			case 10: record(pictures[lungs++ == 0 ? 0 : 1], body.organs[i]); break;
			case 12: case 13: record(pictures[2], body.organs[i]); break;
			case 14: record(pictures[3], body.organs[i]); break;
			default: break;
		}
	}
	// the 0.1 s animation, suspended while paused; the heartbeat trace on the monitor
	static double last_step = 0;
	static std::array<float, 93> trace{};
	static int trace_at = 0, beat = 16;
	static const float BEAT[16] = {1, 0, -1, 0, 0.5f, 0, -0.5f, 0, 0.25f, 0, -0.25f, 0, 0.125f, 0, -0.125f, 0};
	const bool alive = !c.dead;
	auto delay = [&](const Picture& p) { return std::max(4, p.records ? p.delay_sum / p.records : 4); };
	auto frame_of = [&](size_t i) {
		const auto& p = pictures[i];
		if (!alive || !p.data) {
			return p.base;
		}
		if (i == 5) {
			return steps[i] <= 2 ? p.base + steps[i] + 1 : p.base;
		}
		return delay(p) - steps[i] < 3 && p.state == 0 ? p.base + 2 : p.base + 1;
	};
	if (alive && !GameUI::paused() && ImGui::GetTime() - last_step >= 0.1) {
		last_step = ImGui::GetTime();
		const bool heart_was_bright = frame_of(4) == pictures[4].base + 2;
		for (size_t i = 0; i < pictures.size(); ++i) {
			steps[i] = (steps[i] + 1) % delay(pictures[i]);
		}
		if (!heart_was_bright && frame_of(4) == pictures[4].base + 2) {
			beat = 0; // the heart going bright restarts the trace
		}
		for (int k = 0; k < 4; ++k) {
			trace[static_cast<size_t>(trace_at)] = beat < 16 ? BEAT[beat] : 0;
			beat = std::min(beat + 1, 16);
			trace_at = (trace_at + 1) % 93;
		}
	}
	for (size_t i = 0; i < pictures.size(); ++i) {
		if (const auto* f = UIImages::bitmap_frame("Applet Data/Fitness.s16", frame_of(i))) {
			UIImages::draw_bitmap(draw, f, ImVec2(at.x + pictures[i].x, at.y + pictures[i].y), 1);
		}
	}
	const ImVec2 monitor(at.x + 19, at.y + 152);
	if (const auto* f = UIImages::bitmap_frame("Applet Data/Fitness.s16", 15)) {
		UIImages::draw_bitmap(draw, f, monitor, 1);
	}
	if (alive) {
		// newest at full brightness, oldest at 96
		for (int k = 1; k < 93; ++k) {
			const int age = 92 - k;
			const size_t a = static_cast<size_t>((trace_at + k - 1) % 93), b = static_cast<size_t>((trace_at + k) % 93);
			const int g = 96 + (255 - 96) * (92 - age) / 92;
			draw->AddLine(ImVec2(monitor.x + static_cast<float>(k - 1), monitor.y + 30 - trace[a] * 30), ImVec2(monitor.x + static_cast<float>(k), monitor.y + 30 - trace[b] * 30), IM_COL32(0, g, 0, 255));
		}
	}
	// the thermometer: 8 + floor(5 Hotness / 256) - floor(5 Coldness / 256)
	const auto& chem = body.chemicals;
	const int thermo = std::clamp(8 + 5 * chem[5] / 256 - 5 * chem[4] / 256, 0, 15);
	if (const auto* f = UIImages::bitmap_frame("Applet Data/Thermometer.s16", alive ? thermo : 8)) {
		UIImages::draw_bitmap(draw, f, ImVec2(at.x + 280, at.y + 87), 1);
	}
	// the only text: the organ's name under the pointer
	if (ImGui::IsWindowHovered()) {
		const ImVec2 m = ImGui::GetMousePos();
		for (const auto& p : pictures) {
			if (p.data && m.x >= at.x + p.x && m.x < at.x + p.x + p.w && m.y >= at.y + p.y && m.y < at.y + p.y + p.h) {
				ImGui::SetTooltip("%s", p.name);
			}
		}
	}
}

// Brain: Brain.bmp with seven lit regions from the lobes' activity (C2-KIT-038)
void draw_brain_picture(const Creature& c) {
	const auto* back = UIImages::bitmap("Applet Data/Brain.bmp");
	if (!back) {
		ImGui::TextDisabled("(Applet Data/Brain.bmp isn't in the game folder)");
		return;
	}
	const float avail = ImGui::GetContentRegionAvail().x;
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (avail - static_cast<float>(back->width)) / 2));
	const ImVec2 at = ImGui::GetCursorScreenPos();
	ImGui::Dummy(ImVec2(static_cast<float>(back->width), static_cast<float>(back->height)));
	auto* draw = ImGui::GetWindowDrawList();
	UIImages::draw_bitmap(draw, back, at, 1);
	// the levels, every 0.5 s while the game runs: the sum of the states for a winner-takes-all
	// lobe, else the mean, at most 255
	static std::array<int, 10> level{};
	static double read_at = -1;
	const auto& brain = C2Creatures::body(c).mind;
	if (read_at < 0 || (!GameUI::paused() && ImGui::GetTime() - read_at >= 0.5)) {
		read_at = ImGui::GetTime();
		level.fill(0);
		for (size_t i = 0; i < brain.lobes.size() && i < level.size(); ++i) {
			const auto& l = brain.lobes[i];
			int sum = 0;
			for (const auto& n : l.neurons) {
				sum += n.state;
			}
			level[i] = std::min(255, l.winner_takes_all || l.neurons.empty() ? sum : sum / static_cast<int>(l.neurons.size()));
		}
	}
	if (c.dead) {
		return;
	}
	auto lit = [](int v) { return 6 * std::min(255, v) / 256; };
	const int perception = 0, drive = 1, verb = 3, noun = 4, sense = 5, decision = 6, attention = 7, concept_lobe = 8, regulator = 9;
	(void)perception;
	struct Region {
		float x, y;
		int base, b;
	};
	const Region regions[7] = {
		{129, 6, 0, lit(64 * level[concept_lobe])},
		{51, 164, 6, lit(level[decision])},
		{198, 63, 12, lit(level[attention])},
		{24, 15, 18, std::min(3, (std::min(255, 4 * level[sense]) + 6 * std::min(255, 4 * level[decision])) / 512)},
		{139, 123, 24, lit(level[drive])},
		{124, 70, 30, lit(2 * level[regulator])},
		{29, 111, 36, std::min(3, (std::min(255, 32 * level[verb]) + 6 * std::min(255, 32 * level[noun])) / 512)},
	};
	for (const auto& r : regions) {
		if (const auto* f = UIImages::bitmap_frame("Applet Data/lobes.s16", r.base + r.b, true)) {
			UIImages::draw_bitmap(draw, f, ImVec2(at.x + r.x, at.y + r.y), 1);
		}
	}
}

void draw_health() {
	Creature* c;
	if (!begin_creature_kit(c, "c2health", "Applet Data/HealthCover.bmp", {"Fitness", "Brain", "Drives", "Doctor"})) {
		return;
	}
	const auto& body = C2Creatures::body(*c);
	const auto& chem = body.chemicals;
	if (Kits::page("Fitness") && UIStyle::classic()) {
		draw_fitness(*c);
		ImGui::EndTabItem();
	} else if (Kits::page("Fitness")) {
		ImGui::Text("Temperature: %d (Hotness %d, Coldness %d)", 128 + chem[5] / 2 - chem[4] / 2, chem[5], chem[4]);
		const auto life = [](const C2Chemistry::Organ& o) { return o.full_life > 0 ? 255.f * o.current_life / o.full_life : 0.f; };
		bar("Brain", life(body.brain));
		for (size_t i = 0; i < body.organs.size(); ++i) {
			const auto& o = body.organs[i];
			bar(i == 0 ? "Body" : o.is_heart ? "Heart" : fmt::format("Organ {}", i).c_str(), life(o));
		}
		ImGui::EndTabItem();
	}
	if (UIStyle::classic() && Kits::page("Brain")) {
		draw_brain_picture(*c);
		ImGui::EndTabItem();
	} else if (!UIStyle::classic() && Kits::page("Brain")) {
		// how much of each lobe is firing (C2-KIT-036)
		for (size_t i = 0; i < body.mind.lobes.size() && i < 10; ++i) {
			const auto& lobe = body.mind.lobes[i];
			float level = static_cast<float>(lobe.activity);
			if (i == C2Brain::CONCEPT) {
				level = std::min(255.f, level * 64);
			}
			bar(LOBES[i], level);
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Drives")) {
		bar("Pain", chem[1]);
		bar("Hunger", chem[3]);
		bar("Exhaustion", chem[6]);
		bar("Sleepiness", chem[7]);
		bar("Boredom", chem[11]);
		ImGui::EndTabItem();
	}
	if (Kits::page("Doctor")) {
		draw_medicine_shelf("Medicine");
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Breeder's (C2-KIT-050 to 052) ----

void draw_breeders() {
	Creature* c;
	if (!begin_creature_kit(c, "c2breed", "Applet Data/SexCover.bmp", {"Aphrodisiacs", "Reproductive"})) {
		return;
	}
	if (Kits::page("Aphrodisiacs")) {
		draw_medicine_shelf("Aphrodisiacs");
		ImGui::EndTabItem();
	}
	if (Kits::page("Reproductive")) {
		static Graph graph{{105, 13, 107, 108, 106, 110}};
		static std::string for_moniker;
		static std::deque<uint8_t> fertility;
		static int32_t frame = 0;
		if (for_moniker != c->moniker) {
			for_moniker = c->moniker;
			graph.samples.clear();
			fertility.clear();
			frame = 0;
		}
		const auto& body = C2Creatures::body(*c);
		const double before = graph.last;
		graph.sample(*c, 1.0);
		const bool pregnant = C2Creatures::pregnant(*c);
		if (graph.last != before) {
			fertility.push_back(C2Creatures::holds_gamete(*c) && !pregnant ? body.mating[1] : 0);
			if (fertility.size() > 16) {
				fertility.pop_front();
			}
		}
		int32_t fertility_value = 0;
		if (c->sex == 2) {
			int32_t sum = 0;
			for (const uint8_t f : fertility) {
				sum += f;
			}
			fertility_value = fertility.empty() ? 0 : sum / static_cast<int32_t>(fertility.size());
		} else {
			fertility_value = C2Creatures::holds_gamete(*c) ? body.chemicals[114] : 0;
		}
		if (pregnant) {
			// the animation only goes forward, following Gonadotrophin (C2-KIT-052, 053)
			frame = std::max(frame, std::clamp(body.chemicals[107] * 9 / 223, 0, 8));
		} else {
			frame = 0;
		}
		if (UIStyle::classic()) {
			// the original layout in dialog units (about 1.5 x 1.625 px each) (C2-KIT-053)
			const ImVec2 at = ImGui::GetCursorScreenPos();
			auto u = [&](float x, float y) { return ImVec2(at.x + x * 1.5f, at.y + y * 1.625f); };
			auto* draw = ImGui::GetWindowDrawList();
			const char* picture = c->genus == 2 ? (pregnant ? "Applet Data/PregGrendel.bmp" : "Applet Data/grendel.bmp")
				: c->genus == 3 ? (pregnant ? "Applet Data/PregEttin.bmp" : "Applet Data/ettin.bmp")
				: pregnant ? "Applet Data/pregnant.bmp" : c->sex == 1 ? "Applet Data/male.bmp" : "Applet Data/female.bmp";
			const ImVec2 pic = u(7, 7);
			if (const auto* b = UIImages::bitmap(picture)) {
				UIImages::draw_bitmap(draw, b, pic, 1);
			}
			if (pregnant) {
				if (const auto* egg = UIImages::bitmap_frame("Applet Data/Reproductive.s16", 3 + frame)) {
					UIImages::draw_bitmap(draw, egg, ImVec2(pic.x + 49, pic.y + 66), 1);
				}
			}
			// General: the sex symbol, Age and Life Stage
			const ImVec2 g0 = u(86, 7), g1 = u(86 + 127, 7 + 50);
			draw->AddRect(ImVec2(g0.x, g0.y + 6), g1, IM_COL32(128, 128, 128, 255));
			draw->AddText(ImVec2(g0.x + 8, g0.y), ImGui::GetColorU32(ImGuiCol_Text), "General");
			if (const auto* sym = UIImages::bitmap_frame("Applet Data/Reproductive.s16", c->sex == 1 ? 1 : 2)) {
				UIImages::draw_bitmap(draw, sym, u(90, 20), 1);
			}
			auto field = [&](float lx, float ly, float bx, float by, const char* label, const std::string& value) {
				const ImVec2 l = u(lx, ly), b0 = u(bx, by), b1 = u(bx + 50, by + 11);
				draw->AddText(l, ImGui::GetColorU32(ImGuiCol_Text), label);
				draw->AddRectFilled(b0, b1, IM_COL32(255, 255, 255, 255));
				draw->AddRect(b0, b1, IM_COL32(100, 100, 100, 255));
				draw->AddText(ImVec2(b0.x + 3, b0.y + 1), IM_COL32(0, 0, 0, 255), value.c_str());
			};
			field(137, 22, 156, 21, "Age", age_text(*c));
			field(119, 40, 156, 39, "Life Stage", stage_name(c->age));
			// Estimated Fertility: BigBarFront.bmp over StatBack.bmp, hidden while pregnant
			if (!pregnant) {
				draw->AddText(u(85, 73), ImGui::GetColorU32(ImGuiCol_Text), "Estimated Fertility");
				const ImVec2 b0 = u(86, 89), b1 = u(86 + 127, 89 + 17);
				const float bw = b1.x - b0.x, bh = b1.y - b0.y;
				if (const auto* back = UIImages::bitmap("Applet Data/StatBack.bmp")) {
					draw->AddImage(back->texture, b0, b1);
				}
				if (const auto* front = UIImages::bitmap("Applet Data/BigBarFront.bmp")) {
					const float share = std::clamp(static_cast<float>(fertility_value) / 255.f, 0.f, 1.f);
					draw->AddImage(front->texture, b0, ImVec2(b0.x + bw * share, b0.y + bh), ImVec2(0, 0), ImVec2(share, 1));
				}
			}
			ImGui::SetCursorScreenPos(u(7, 117));
			graph.draw(67 * 1.625f, 206 * 1.5f);
			ImGui::EndTabItem();
			ImGui::EndTabBar();
			return;
		}
		const char* kind = c->genus == 2 ? "Grendel" : c->genus == 3 ? "Ettin" : c->sex == 1 ? "Male" : "Female";
		ImGui::Text("%s%s    Age: %s    Life Stage: %s", pregnant ? "Pregnant " : "", kind, age_text(*c).c_str(), stage_name(c->age).c_str());
		graph.draw();
		if (pregnant) {
			ImGui::Text("Pregnancy: %d of 8", frame);
			ImGui::ProgressBar(static_cast<float>(frame) / 8.f, ImVec2(220, 0), "");
		} else {
			bar("Estimated Fertility", static_cast<float>(fertility_value));
		}
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Science (C2-KIT-060 to 063) ----

// The Syringe's picture (C2-KIT-063): the barrel (SyringeBG.bmp), the fluid (SyringeFluid.bmp,
// in the mixture's colour, filled to the quantity), the plunger resting on the fluid and the
// barrel's marked front (SyringeBits.s16 frames 0 and 1), scaled to fit `height`
void draw_syringe(int quantity, ImU32 colour, float height) {
	const auto* back = UIImages::bitmap("Applet Data/SyringeBG.bmp");
	if (!back) {
		return;
	}
	const float scale = height / static_cast<float>(back->height);
	const ImVec2 at = ImGui::GetCursorScreenPos();
	ImGui::Dummy(ImVec2(static_cast<float>(back->width) * scale, height));
	auto* draw = ImGui::GetWindowDrawList();
	auto place = [&](float x, float y) { return ImVec2(at.x + x * scale, at.y + y * scale); };
	UIImages::draw_bitmap(draw, back, at, scale);
	draw->PushClipRect(at, place(static_cast<float>(back->width), static_cast<float>(back->height)), true);
	constexpr float BOTTOM = 200, FLUID_X = 18;
	float level = BOTTOM;
	if (const auto* fluid = UIImages::bitmap("Applet Data/SyringeFluid.bmp")) {
		const float full = static_cast<float>(fluid->height);
		const float shown = full * static_cast<float>(std::clamp(quantity, 0, 100)) / 100.f;
		level = BOTTOM - shown;
		draw->AddImage(fluid->texture, place(FLUID_X, level), place(FLUID_X + static_cast<float>(fluid->width), BOTTOM), ImVec2(0, 1 - shown / full), ImVec2(1, 1), colour);
	}
	if (const auto* plunger = UIImages::bitmap_frame("Applet Data/SyringeBits.s16", 0)) {
		const float x = (static_cast<float>(back->width) - static_cast<float>(plunger->width)) / 2;
		UIImages::draw_bitmap(draw, plunger, place(x, level - static_cast<float>(plunger->height) + 4), scale);
	}
	if (const auto* front = UIImages::bitmap_frame("Applet Data/SyringeBits.s16", 1)) {
		UIImages::draw_bitmap(draw, front, place(10, 35), scale);
	}
	draw->PopClipRect();
}

// Science Kit, Biochem, as the original (C2-KIT-060, 065): the themes (the shipped groups of
// Applet Data/ChemGroups and the player's own, kept with the kit settings), Add and Remove, the
// graph with Clear and Toggle scale (50 or 256 samples, one a second), the time labels, and
// the Chemicals lists. Positions in dialog units (about 1.5 x 1.625 px each).
void draw_biochem_classic(const Creature& c) {
	struct Theme {
		std::string name;
		std::vector<int32_t> chemicals;
		bool own = false;
	};
	static std::vector<Theme> themes;
	static bool loaded = false;
	auto save = [&]() {
		auto& prefs = Kits::preferences();
		prefs.erase_prefix("theme.");
		for (const auto& t : themes) {
			if (!t.own) {
				continue;
			}
			std::string key = t.name;
			std::replace(key.begin(), key.end(), ' ', '_');
			prefs.set("theme." + key, 0);
			for (size_t i = 0; i < t.chemicals.size(); ++i) {
				prefs.set(fmt::format("theme.{}.{:02}", key, i), t.chemicals[i]);
			}
		}
	};
	if (!loaded) {
		loaded = true;
		for (const auto& row : applet_lines("ChemGroups")) {
			if (row.empty()) {
				continue;
			}
			Theme t{row[0], {}, false};
			for (size_t i = 1; i < row.size(); ++i) {
				if (const int n = std::atoi(row[i].c_str()); n > 0) {
					t.chemicals.push_back(n);
				}
			}
			themes.push_back(t);
		}
		std::map<std::string, Theme> own;
		for (const auto& [key, value] : Kits::preferences().with_prefix("theme.")) {
			std::string rest = key.substr(6);
			const size_t dot = rest.find('.');
			std::string name = rest.substr(0, dot);
			std::replace(name.begin(), name.end(), '_', ' ');
			auto& t = own[name];
			t.name = name;
			t.own = true;
			if (dot != std::string::npos) {
				t.chemicals.push_back(value);
			}
		}
		if (own.empty()) {
			own["Custom"] = Theme{"Custom", {}, true}; // one empty theme to start with
		}
		for (auto& [name, t] : own) {
			themes.push_back(t);
		}
	}
	static int theme = 0;
	static Graph graph;
	theme = std::clamp(theme, 0, std::max(0, static_cast<int>(themes.size()) - 1));
	const ImVec2 at = ImGui::GetCursorScreenPos();
	auto u = [&](float x, float y) { return ImVec2(at.x + x * 1.5f, at.y + y * 1.625f); };
	auto* draw = ImGui::GetWindowDrawList();
	draw->AddRect(ImVec2(u(7, 7).x, u(7, 7).y + 6), u(7 + 213, 7 + 30), IM_COL32(128, 128, 128, 255));
	draw->AddText(ImVec2(u(7, 7).x + 8, u(7, 7).y), ImGui::GetColorU32(ImGuiCol_Text), "Theme");
	ImGui::SetCursorScreenPos(u(13, 16));
	ImGui::SetNextItemWidth(112 * 1.5f);
	if (ImGui::BeginCombo("##theme", themes.empty() ? "" : themes[static_cast<size_t>(theme)].name.c_str())) {
		for (size_t i = 0; i < themes.size(); ++i) {
			if (ImGui::Selectable(themes[i].name.c_str(), static_cast<int>(i) == theme)) {
				theme = static_cast<int>(i);
			}
		}
		ImGui::EndCombo();
	}
	ImGui::SetCursorScreenPos(u(131, 16));
	if (ImGui::Button("Add")) {
		ImGui::OpenPopup("New Theme");
	}
	ImGui::SetCursorScreenPos(u(177, 16));
	const bool own = !themes.empty() && themes[static_cast<size_t>(theme)].own;
	ImGui::BeginDisabled(!own);
	if (ImGui::Button("Remove") && own) {
		// Remove asks nothing (C2-KIT-065)
		themes.erase(themes.begin() + theme);
		theme = 0;
		save();
	}
	ImGui::EndDisabled();
	if (ImGui::BeginPopupModal("New Theme", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
		static char name[64] = "";
		ImGui::TextUnformatted(GameText::line(GameText::Original{31, 0xc05df17f23f6b261ull}, "Name the new theme:").c_str());
		ImGui::SetNextItemWidth(220);
		ImGui::InputText("##newtheme", name, sizeof name);
		if (ImGui::Button("OK") && name[0]) {
			themes.push_back(Theme{name, {}, true});
			theme = static_cast<int>(themes.size()) - 1;
			name[0] = 0;
			save();
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) {
			name[0] = 0;
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	// the graph, one sample a second (SamplePeriod 1,000 ms), not while paused
	if (!GameUI::paused()) {
		graph.sample(c, 1.0);
	}
	ImGui::SetCursorScreenPos(u(7, 43));
	const float gw = 213 * 1.5f - 110, gh = 75 * 1.625f - ImGui::GetTextLineHeight();
	graph.draw(gh, gw);
	// time labels: the span on the left, now on the right
	auto span_text = [](size_t seconds) { return seconds >= 60 ? fmt::format("{}min, {}secs", seconds / 60, seconds % 60) : fmt::format("{}secs", seconds); };
	draw->AddText(ImVec2(u(7, 43).x, u(7, 43).y + gh), ImGui::GetColorU32(ImGuiCol_Text), span_text(graph.span).c_str());
	const std::string zero = span_text(0);
	draw->AddText(ImVec2(u(7, 43).x + gw - ImGui::CalcTextSize(zero.c_str()).x, u(7, 43).y + gh), ImGui::GetColorU32(ImGuiCol_Text), zero.c_str());
	ImGui::SetCursorScreenPos(u(117, 121));
	if (ImGui::Button("Clear")) {
		graph.chemicals.clear();
		graph.samples.clear();
	}
	ImGui::SetCursorScreenPos(u(173, 121));
	if (ImGui::Button("Toggle scale")) {
		graph.span = graph.span == 50 ? 256 : 50;
	}
	if (graph.span != 50 && graph.span != 256) {
		graph.span = 50;
	}
	// Chemicals: the theme's (choose to graph or not) and, for one of the player's own themes,
	// every chemical (double-click to put it in the theme)
	draw->AddText(u(7, 134), ImGui::GetColorU32(ImGuiCol_Text), "Chemicals");
	ImGui::SetCursorScreenPos(u(7, 144));
	const ImVec2 box(104 * 1.5f, 66 * 1.625f);
	if (ImGui::BeginListBox("##themechems", box)) {
		if (!themes.empty()) {
			auto& t = themes[static_cast<size_t>(theme)];
			for (size_t i = 0; i < t.chemicals.size(); ++i) {
				const int32_t n = t.chemicals[i];
				auto& on = graph.chemicals;
				const bool shown = std::find(on.begin(), on.end(), n) != on.end();
				if (ImGui::Selectable(fmt::format("{}##t{}", Kits::chemical_name(static_cast<size_t>(n)), i).c_str(), shown, ImGuiSelectableFlags_AllowDoubleClick)) {
					if (t.own && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
						t.chemicals.erase(t.chemicals.begin() + static_cast<ptrdiff_t>(i));
						save();
						break;
					}
					if (shown) {
						on.erase(std::find(on.begin(), on.end(), n));
					} else if (on.size() < 6) {
						on.push_back(n);
					}
				}
			}
		}
		ImGui::EndListBox();
	}
	if (own) {
		ImGui::SetCursorScreenPos(u(116, 144));
		if (ImGui::BeginListBox("##allchems", box)) {
			for (int32_t n = 1; n < 256; ++n) {
				const std::string name = Kits::chemical_name(static_cast<size_t>(n));
				if (!name.empty() && ImGui::Selectable(fmt::format("{}##a{}", name, n).c_str(), false, ImGuiSelectableFlags_AllowDoubleClick) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
					auto& t = themes[static_cast<size_t>(theme)];
					if (std::find(t.chemicals.begin(), t.chemicals.end(), n) == t.chemicals.end()) {
						t.chemicals.push_back(n);
						save();
					}
				}
			}
			ImGui::EndListBox();
		}
	}
}

// Science Kit, Physical, as the original (C2-KIT-064): the Cardiovascular trace and the LED
// temperature, the Organ Summary with beating heart icons and life force bars, and the three
// counts. Positions in dialog units (about 1.5 x 1.625 px each).
void draw_physical_classic(const Creature& c) {
	const auto& body = C2Creatures::body(c);
	const ImVec2 at = ImGui::GetCursorScreenPos();
	auto u = [&](float x, float y) { return ImVec2(at.x + x * 1.5f, at.y + y * 1.625f); };
	auto* draw = ImGui::GetWindowDrawList();
	const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
	auto group = [&](float x, float y, float w, float h, const char* title) {
		const ImVec2 a = u(x, y), b = u(x + w, y + h);
		draw->AddRect(ImVec2(a.x, a.y + 6), b, IM_COL32(128, 128, 128, 255));
		const ImVec2 ts = ImGui::CalcTextSize(title);
		draw->AddRectFilled(ImVec2(a.x + 6, a.y), ImVec2(a.x + 10 + ts.x, a.y + ts.y), ImGui::GetColorU32(ImGuiCol_WindowBg));
		draw->AddText(ImVec2(a.x + 8, a.y), text, title);
	};
	// the rows: the brain, then every numbered organ, the Body first (C2-ORGAN-037)
	std::vector<const C2Chemistry::Organ*> organs{&body.brain};
	std::vector<std::string> names{"Brain"};
	for (size_t i = 0; i < body.organs.size(); ++i) {
		organs.push_back(&body.organs[i]);
		const std::string kind = i == 0 ? std::string() : C2Organs::name(body.organs[i]);
		names.push_back(i == 0 ? "Body" : !kind.empty() ? kind : body.organs[i].is_heart ? "Heart" : fmt::format("Organ {}", i));
	}
	auto state_of = [](const C2Chemistry::Organ& o) {
		return o.clock_rate < 3 ? 3 : o.lasting_life - o.current_life > 0.05f * o.full_life ? 2 : o.lasting_life < 0.5f ? 1 : 0;
	};
	// the icons beat 1, 2, 3, 4, 3, 2, 1, 0 at 0.1 s a step and start again after
	// floor((255 - rate) / 8) + 7 ticks; the Heart's restart restarts the trace
	static std::vector<int> ticks;
	static double last = 0;
	static std::array<float, 234> trace{};
	static int trace_at = 0, beat = 16;
	static const float BEAT[16] = {1, 0, -1, 0, 0.5f, 0, -0.5f, 0, 0.25f, 0, -0.25f, 0, 0.125f, 0, -0.125f, 0};
	ticks.resize(organs.size(), 0);
	if (!c.dead && !GameUI::paused() && ImGui::GetTime() - last >= 0.1) {
		last = ImGui::GetTime();
		for (size_t i = 0; i < organs.size(); ++i) {
			const int state = state_of(*organs[i]);
			if (state == 1 || state == 3) {
				continue;
			}
			if (++ticks[i] >= (255 - organs[i]->clock_rate) / 8 + 7) {
				ticks[i] = 0;
				if (organs[i]->is_heart) {
					beat = 0;
				}
			}
		}
		for (int k = 0; k < 3; ++k) {
			trace[static_cast<size_t>(trace_at)] = beat < 16 ? BEAT[beat] : 0;
			beat = std::min(beat + 1, 16);
			trace_at = (trace_at + 1) % static_cast<int>(trace.size());
		}
	}
	group(7, 7, 212, 51, "Cardiovascular");
	{
		const ImVec2 a = u(13, 17), b = u(13 + 156, 17 + 36);
		draw->AddRectFilled(a, b, IM_COL32(0, 0, 0, 255));
		draw->AddRect(a, b, IM_COL32(80, 80, 80, 255));
		const float mid = (a.y + b.y) / 2, amp = (b.y - a.y) / 2 - 2;
		const int n = static_cast<int>(trace.size());
		for (int k = 1; k < n && static_cast<float>(k) < b.x - a.x; ++k) {
			const size_t p0 = static_cast<size_t>((trace_at + k - 1) % n), p1 = static_cast<size_t>((trace_at + k) % n);
			draw->AddLine(ImVec2(a.x + static_cast<float>(k - 1), mid - trace[p0] * amp), ImVec2(a.x + static_cast<float>(k), mid - trace[p1] * amp), IM_COL32(0, 255, 0, 255));
		}
	}
	draw->AddText(u(172, 18), text, "Temperature");
	{
		// 32 + floor(5 Hotness / 256) - floor(5 Coldness / 256), in Fahrenheit unless metric,
		// every 2 s; three led.s16 digits, leading zeros blank, then the unit
		static int value = 0;
		static double read = -10;
		if (!GameUI::paused() && ImGui::GetTime() - read >= 2) {
			read = ImGui::GetTime();
			value = 32 + 5 * body.chemicals[5] / 256 - 5 * body.chemicals[4] / 256;
		}
		const bool metric = GameUI::metric_units();
		const int shown = std::clamp(metric ? value : value * 9 / 5 + 32, 0, 999);
		const ImVec2 led = u(172, 31);
		draw->AddRectFilled(led, ImVec2(led.x + 60, led.y + 32), IM_COL32(0, 0, 0, 255));
		const int digits[3] = {shown / 100, shown / 10 % 10, shown % 10};
		for (int i = 0; i < 3; ++i) {
			const bool blank = (i == 0 && shown < 100) || (i == 1 && shown < 10);
			if (const auto* f = UIImages::bitmap_frame("Applet Data/led.s16", blank ? 10 : digits[i])) {
				UIImages::draw_bitmap(draw, f, ImVec2(led.x + 16.f * static_cast<float>(i), led.y), 1);
			}
		}
		if (const auto* f = UIImages::bitmap_frame("Applet Data/led.s16", metric ? 12 : 13)) {
			UIImages::draw_bitmap(draw, f, ImVec2(led.x + 48, led.y), 1);
		}
	}
	// Organ Summary
	draw->AddText(u(14, 74), text, "Organ");
	draw->AddText(u(93, 74), text, "Cost");
	draw->AddText(u(117, 74), text, "Rate");
	draw->AddText(u(142, 74), text, "Life Force");
	static int chosen = -1;
	ImGui::SetCursorScreenPos(u(14, 86));
	const ImVec2 list_size(198 * 1.5f, 85 * 1.625f);
	const auto* hearts = UIImages::exe_bitmap("ScienceKit.exe", 138);
	if (ImGui::BeginChild("organsummary", list_size, ImGuiChildFlags_Borders)) {
		auto* ld = ImGui::GetWindowDrawList();
		const float row_h = 18;
		const float t = static_cast<float>(ImGui::GetTime());
		for (size_t i = 0; i < organs.size(); ++i) {
			const auto& o = *organs[i];
			const int state = state_of(o);
			const ImVec2 r = ImGui::GetCursorScreenPos();
			const float w = ImGui::GetContentRegionAvail().x;
			if (state == 2) {
				// pulsing through purple and red shades
				const int k = static_cast<int>(t * 10) % 16;
				ld->AddRectFilled(r, ImVec2(r.x + w, r.y + row_h), IM_COL32(160 + 6 * k, 40, 160 - 8 * k, 255));
			} else if (state == 1) {
				ld->AddRectFilled(r, ImVec2(r.x + w, r.y + row_h), IM_COL32(192, 192, 192, 255));
			}
			if (ImGui::Selectable(fmt::format("##organ{}", i).c_str(), chosen == static_cast<int>(i), 0, ImVec2(w, row_h))) {
				chosen = static_cast<int>(i);
			}
			// icon: X dead (5), STOP (6) for state 3, else the beat
			static const int STEPS[8] = {1, 2, 3, 4, 3, 2, 1, 0};
			const int icon = state == 1 ? 5 : state == 3 ? 6 : ticks[i] < 8 ? STEPS[ticks[i]] : 0;
			if (hearts) {
				const float fw = 16.f / static_cast<float>(hearts->width);
				ld->AddImage(hearts->texture, ImVec2(r.x + 1, r.y + 1), ImVec2(r.x + 17, r.y + 17), ImVec2(fw * static_cast<float>(icon), 0), ImVec2(fw * static_cast<float>(icon + 1), 1));
			}
			const ImU32 tc = IM_COL32(0, 0, 0, 255);
			const float cost_x0 = at.x + 93 * 1.5f;
			ld->PushClipRect(r, ImVec2(cost_x0 - 4, r.y + row_h), true);
			ld->AddText(ImVec2(r.x + 20, r.y + 2), tc, names[i].c_str());
			ld->PopClipRect();
			const float cost_x = at.x + 93 * 1.5f, rate_x = at.x + 117 * 1.5f, life_x = at.x + 142 * 1.5f;
			ld->AddText(ImVec2(cost_x, r.y + 2), tc, std::to_string(o.cost).c_str());
			ld->AddText(ImVec2(rate_x, r.y + 2), tc, (state == 1 || state == 3 ? std::string("0%") : fmt::format("{}%", o.clock_rate * 100 / 255)).c_str());
			const float bx0 = life_x, bx1 = r.x + w - 4, by0 = r.y + 2, by1 = r.y + row_h - 2;
			const float full = o.full_life > 0 ? o.full_life : 1;
			if (std::getenv("OPENC2_TEST_ORGANS")) {
				static std::set<size_t> told;
				if (told.insert(i).second) {
					fmt::print("TEST [Organ] {} full {:.0f} current {:.0f} lasting {:.0f} rate {} state {} (ATP {} ADP {} age {} {})\n", names[i], o.full_life, o.current_life, o.lasting_life, o.clock_rate, state, body.chemicals[99], body.chemicals[100], c.age_ticks, c.moniker);
				}
			}
			const float now = std::clamp(std::min(o.current_life, o.lasting_life) / full, 0.f, 1.f);
			const float lasting = std::clamp(o.lasting_life / full, 0.f, 1.f);
			ld->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx1, by1), IM_COL32(128, 128, 128, 255));
			ld->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx0 + (bx1 - bx0) * lasting, by1), IM_COL32(0, 192, 0, 255));
			ld->AddRectFilled(ImVec2(bx0, by0), ImVec2(bx0 + (bx1 - bx0) * now, by1), IM_COL32(0, 255, 0, 255));
		}
	}
	ImGui::EndChild();
	// the chosen organ's Reactions, Emitters and Receptors counts
	const C2Chemistry::Organ* pick = chosen >= 0 && static_cast<size_t>(chosen) < organs.size() ? organs[static_cast<size_t>(chosen)] : nullptr;
	const float lx[3] = {13, 84, 155}, bx[3] = {12, 83, 154};
	const char* labels[3] = {"Reactions", "Emitters", "Receptors"};
	const size_t counts[3] = {pick ? pick->reactions.size() : 0, pick ? pick->emitters.size() : 0, pick ? pick->receptors.size() : 0};
	for (int i = 0; i < 3; ++i) {
		draw->AddText(u(lx[i], 176), text, labels[i]);
		const ImVec2 a = u(bx[i], 187), b = u(bx[i] + 60, 187 + 12);
		draw->AddRectFilled(a, b, IM_COL32(255, 255, 255, 255));
		draw->AddRect(a, b, IM_COL32(100, 100, 100, 255));
		if (pick) {
			draw->AddText(ImVec2(a.x + 3, a.y + 1), IM_COL32(0, 0, 0, 255), std::to_string(counts[i]).c_str());
		}
	}
	ImGui::SetCursorScreenPos(u(0, 209));
	ImGui::Dummy(ImVec2(226 * 1.5f, 1));
}

void draw_science() {
	Creature* c;
	if (!begin_creature_kit(c, "c2science", "Applet Data/Science.bmp", {"Biochem", "Physical", "dDNA", "Syringe"})) {
		return;
	}
	const auto& body = C2Creatures::body(*c);
	if (UIStyle::classic() && Kits::page("Biochem")) {
		draw_biochem_classic(*c);
		ImGui::EndTabItem();
	} else if (!UIStyle::classic() && Kits::page("Biochem")) {
		static Graph graph;
		static const auto themes = applet_lines("ChemGroups");
		static int theme = 0;
		if (!themes.empty()) {
			ImGui::SetNextItemWidth(200);
			if (ImGui::BeginCombo("Theme", themes[static_cast<size_t>(theme)][0].c_str())) {
				for (size_t i = 0; i < themes.size(); ++i) {
					if (ImGui::Selectable(themes[i][0].c_str(), static_cast<int>(i) == theme)) {
						theme = static_cast<int>(i);
					}
				}
				ImGui::EndCombo();
			}
			ImGui::SameLine();
		}
		if (ImGui::Button("Clear")) {
			graph.chemicals.clear();
			graph.samples.clear();
		}
		ImGui::BeginChild("chems", ImVec2(220, 170), ImGuiChildFlags_Borders);
		std::vector<int32_t> listed;
		if (themes.empty()) {
			for (int32_t n = 1; n < 256; ++n) {
				listed.push_back(n);
			}
		} else {
			for (size_t i = 1; i < themes[static_cast<size_t>(theme)].size(); ++i) {
				listed.push_back(std::atoi(themes[static_cast<size_t>(theme)][i].c_str()));
			}
		}
		for (const int32_t n : listed) {
			auto& on = graph.chemicals;
			const bool shown = std::find(on.begin(), on.end(), n) != on.end();
			if (ImGui::Selectable(fmt::format("{} ({})##{}", Kits::chemical_name(static_cast<size_t>(n)), body.chemicals[static_cast<size_t>(n)], n).c_str(), shown)) {
				if (shown) {
					on.erase(std::find(on.begin(), on.end(), n));
				} else if (on.size() < 6) {
					on.push_back(n);
				}
			}
		}
		ImGui::EndChild();
		ImGui::SameLine();
		ImGui::BeginGroup();
		graph.sample(*c, 0.5);
		graph.draw();
		ImGui::EndGroup();
		ImGui::EndTabItem();
	}
	if (UIStyle::classic() && Kits::page("Physical")) {
		draw_physical_classic(*c);
		ImGui::EndTabItem();
	} else if (!UIStyle::classic() && Kits::page("Physical")) {
		static int organ = -1;
		ImGui::Text("Temperature: %d", 128 + body.chemicals[5] / 2 - body.chemicals[4] / 2);
		if (ImGui::BeginTable("organs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY, ImVec2(0, 220))) {
			ImGui::TableSetupColumn("Organ");
			ImGui::TableSetupColumn("Cost");
			ImGui::TableSetupColumn("Rate");
			ImGui::TableSetupColumn("Life Force");
			ImGui::TableHeadersRow();
			for (int i = -1; i < static_cast<int>(body.organs.size()); ++i) {
				const auto& o = i < 0 ? body.brain : body.organs[static_cast<size_t>(i)];
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				// C2-FIX-181, 182: named by what the organ does
				const std::string kind = i <= 0 ? std::string() : C2Organs::name(o);
				const std::string name = i < 0 ? "Brain" : i == 0 ? "Body" : !kind.empty() ? kind : o.is_heart ? "Heart" : fmt::format("Organ {}", i);
				if (ImGui::Selectable(name.c_str(), organ == i, ImGuiSelectableFlags_SpanAllColumns)) {
					organ = i;
				}
				ImGui::TableNextColumn();
				ImGui::Text("%d", o.cost);
				ImGui::TableNextColumn();
				ImGui::Text("%d", o.clock_rate);
				ImGui::TableNextColumn();
				ImGui::Text("%.0f%%", o.full_life > 0 ? 100.f * o.current_life / o.full_life : 0.f);
			}
			ImGui::EndTable();
		}
		if (organ >= -1 && organ < static_cast<int>(body.organs.size())) {
			const auto& o = organ < 0 ? body.brain : body.organs[static_cast<size_t>(organ)];
			const auto name = [](uint8_t n) { return Kits::chemical_name(n); };
			ImGui::SeparatorText("Reactions");
			for (const auto& r : o.reactions) {
				ImGui::BulletText("%d %s + %d %s -> %d %s + %d %s (rate %d)", r.quantity_a, name(r.a).c_str(), r.quantity_b, name(r.b).c_str(), r.quantity_c, name(r.c).c_str(), r.quantity_d, name(r.d).c_str(), r.rate);
			}
			ImGui::SeparatorText("Emitters");
			for (const auto& e : o.emitters) {
				ImGui::BulletText("%s from locus %d.%d.%d, threshold %d, rate %d, gain %d", name(e.chemical).c_str(), e.kind, e.tissue, e.locus, e.threshold, e.rate, e.gain);
			}
			ImGui::SeparatorText("Receptors");
			for (const auto& r : o.receptors) {
				ImGui::BulletText("%s to locus %d.%d.%d, threshold %d, nominal %d, gain %d", name(r.chemical).c_str(), r.kind, r.tissue, r.locus, r.threshold, r.nominal, r.gain);
			}
		}
		ImGui::EndTabItem();
	}
	// the advanced option of the Science Kit's slot (CAOS `game 1 5`, C2-KIT-012), set by the
	// advanced Science Kit power-up
	const bool advanced = C2World::game_flag(1, 5) != 0;
	if (Kits::page("dDNA")) {
		if (!advanced) {
			// C2-KIT-062
			ImGui::Spacing();
			ImGui::TextWrapped("%s", GameText::line(GameText::Original{47, 0x6d2803888bcaeb68ull}, "Find the Science Kit upgrade to open this page.").c_str());
		}
		// the genes by kind (C2-KIT-062)
		const auto genome = advanced ? C2Genetics::load(c->moniker) : decltype(C2Genetics::load(c->moniker)){};
		if (advanced) {
			ImGui::Text("Moniker: %s    %s %zu", c->moniker.c_str(), GameText::line(GameText::Original{22, 0x8e7ab078372b9832ull}, "Genes:").c_str(), genome.size());
		}
		static const char* const KINDS[4] = {"Brain", "Biochemistry", "Creature", "Organ"};
		for (int kind = 0; kind < 4 && advanced; ++kind) {
			const auto count = std::count_if(genome.begin(), genome.end(), [kind](const auto& g) { return g.size() > C2Genetics::SUBTYPE && g[C2Genetics::TYPE] == kind; });
			if (ImGui::TreeNode(fmt::format("{} ({})", KINDS[kind], count).c_str())) {
				for (size_t i = 0; i < genome.size(); ++i) {
					const auto& g = genome[i];
					if (g.size() <= C2Genetics::SUBTYPE || g[C2Genetics::TYPE] != kind) {
						continue;
					}
					std::string bytes;
					for (size_t b = 0; b < g.size() && b < 24; ++b) {
						bytes += fmt::format("{:02x} ", g[b]);
					}
					ImGui::BulletText("Gene %zu, subtype %d: %s", i, g[C2Genetics::SUBTYPE], bytes.c_str());
				}
				ImGui::TreePop();
			}
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Syringe")) {
		// the mixtures of Applet Data/ChemMixtures (C2-KIT-063)
		static const auto mixtures = applet_lines("ChemMixtures");
		static int mixture = -1;
		static int quantity = 50;
		static bool use_advanced = false;
		static int chemical = -1;
		// the Quantity slider, labelled 100%, 50% and 0%, with the syringe beside it in classic
		auto quantity_and_syringe = [&](ImU32 colour) {
			ImGui::BeginGroup();
			if (UIStyle::classic()) {
				ImGui::TextUnformatted("Quantity");
				const float h = 150;
				ImGui::BeginGroup();
				const float top = ImGui::GetCursorPosY();
				ImGui::TextUnformatted("100%");
				ImGui::SetCursorPosY(top + h / 2 - ImGui::GetTextLineHeight() / 2);
				ImGui::TextUnformatted("50%");
				ImGui::SetCursorPosY(top + h - ImGui::GetTextLineHeight());
				ImGui::TextUnformatted("0%");
				ImGui::EndGroup();
				ImGui::SameLine();
				ImGui::VSliderInt("##q", ImVec2(24, h), &quantity, 0, 100, "");
				ImGui::SameLine();
				draw_syringe(quantity, colour, 190);
			} else {
				ImGui::VSliderInt("##q", ImVec2(30, 120), &quantity, 0, 100, "%d%%");
			}
			ImGui::EndGroup();
		};
		// debugging: OPENC2_TEST_MIXTURE=<n> chooses the nth mixture
		if (const char* pick = std::getenv("OPENC2_TEST_MIXTURE"); pick && mixture < 0) {
			mixture = std::atoi(pick);
		}
		// injecting is refused when the creature is dead (C2-KIT-063)
		auto inject_button = [&]() {
			ImGui::BeginDisabled(c->dead);
			const bool pressed = ImGui::Button("Inject");
			ImGui::EndDisabled();
			return pressed && !c->dead;
		};
		// the check box is enabled only with the advanced option (C2-KIT-063)
		ImGui::BeginDisabled(!advanced);
		ImGui::Checkbox("Use advanced mode", &use_advanced);
		ImGui::EndDisabled();
		if (!advanced) {
			use_advanced = false;
			ImGui::SameLine();
			ImGui::TextDisabled("%s", GameText::line(GameText::Original{47, 0x6d2803888bcaeb68ull}, "Find the Science Kit upgrade to open this page.").c_str());
		}
		ImGui::BeginChild("mix", ImVec2(260, 200), ImGuiChildFlags_Borders);
		if (use_advanced) {
			// every chemical, one at a time
			for (int i = 1; i < 256; ++i) {
				const std::string name = Kits::chemical_name(static_cast<size_t>(i));
				if (!name.empty() && ImGui::Selectable(fmt::format("{}##chem{}", name, i).c_str(), chemical == i)) {
					chemical = i;
				}
			}
		} else {
			for (size_t i = 0; i < mixtures.size(); ++i) {
				if (ImGui::Selectable(mixtures[i][0].c_str(), mixture == static_cast<int>(i))) {
					mixture = static_cast<int>(i);
				}
			}
		}
		ImGui::EndChild();
		ImGui::SameLine();
		ImGui::BeginGroup();
		if (use_advanced) {
			if (chemical > 0) {
				ImGui::SeparatorText(Kits::chemical_name(static_cast<size_t>(chemical)).c_str());
				quantity_and_syringe(IM_COL32(200, 220, 255, 255));
				ImGui::SameLine();
				if (inject_button()) {
					C2Creatures::add_chemical(*c, chemical, quantity * 255 / 100);
				}
			}
		} else if (mixture >= 0 && static_cast<size_t>(mixture) < mixtures.size()) {
			const auto& m = mixtures[static_cast<size_t>(mixture)];
			if (m.size() > 1) {
				ImGui::TextWrapped("%s", m[1].c_str());
			}
			ImGui::SeparatorText("Composition");
			for (size_t i = 5; i + 1 < m.size(); i += 2) {
				ImGui::BulletText("%s %s", Kits::chemical_name(static_cast<size_t>(std::atoi(m[i].c_str()))).c_str(), m[i + 1].c_str());
			}
			auto channel = [&](size_t i) { return i < m.size() ? std::clamp(std::atoi(m[i].c_str()), 0, 255) : 200; };
			quantity_and_syringe(IM_COL32(channel(2), channel(3), channel(4), 255));
			ImGui::SameLine();
			if (inject_button()) {
				// the amount times the dose over 255 (12 fixture 11)
				const int dose = quantity * 255 / 100;
				for (size_t i = 5; i + 1 < m.size(); i += 2) {
					C2Creatures::add_chemical(*c, std::atoi(m[i].c_str()), std::atoi(m[i + 1].c_str()) * dose / 255);
				}
			}
		}
		ImGui::EndGroup();
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Neuroscience (C2-KIT-020 to 023) ----

void draw_neuroscience() {
	Creature* c;
	if (!begin_creature_kit(c, "c2neuro", "Applet Data/NeuroScience.bmp", {"Layout", "Activity", "Decisions"})) {
		return;
	}
	const auto& brain = C2Creatures::body(*c).mind;
	static int32_t lobe = -1, cell = -1;
	if (Kits::page("Layout")) {
		static float size = 4;
		if (ImGui::Button("In")) {
			size = std::min(12.f, size + 1);
		}
		ImGui::SameLine();
		if (ImGui::Button("Out")) {
			size = std::max(2.f, size - 1);
		}
		FieldOptions layout;
		layout.lobe_grid = UIStyle::classic();
		field_view(brain, size, lobe, &lobe, &cell, lobe, cell, layout);
		ImGui::SameLine();
		ImGui::BeginGroup();
		size_t neurons = 0, dendrites = 0;
		if (ImGui::BeginTable("lobes", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
			ImGui::TableSetupColumn("Lobe");
			ImGui::TableSetupColumn("Neurons");
			ImGui::TableSetupColumn("Dendrites");
			ImGui::TableHeadersRow();
			for (size_t i = 0; i < brain.lobes.size(); ++i) {
				const auto& l = brain.lobes[i];
				size_t d = 0;
				for (const auto& n : l.neurons) {
					d += n.dendrites[0].size() + n.dendrites[1].size();
				}
				neurons += l.neurons.size();
				dendrites += d;
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (ImGui::Selectable(fmt::format("{}: {}", i, lobe_name(i)).c_str(), lobe == static_cast<int32_t>(i), ImGuiSelectableFlags_SpanAllColumns)) {
					lobe = static_cast<int32_t>(i);
				}
				ImGui::TableNextColumn();
				ImGui::Text("%zu", l.neurons.size());
				ImGui::TableNextColumn();
				ImGui::Text("%zu", d);
			}
			ImGui::EndTable();
		}
		ImGui::Text("Total: %zu Lobes, %zu Neurons, %zu Dendrites", brain.lobes.size(), neurons, dendrites);
		if (lobe >= 0 && static_cast<size_t>(lobe) < brain.lobes.size() && cell >= 0 && static_cast<size_t>(cell) < brain.lobes[static_cast<size_t>(lobe)].neurons.size()) {
			const auto& n = brain.lobes[static_cast<size_t>(lobe)].neurons[static_cast<size_t>(cell)];
			for (int type = 0; type < 2; ++type) {
				const auto& t = brain.lobes[static_cast<size_t>(lobe)].types[static_cast<size_t>(type)];
				// classic counts every connection of the class, dead ones too (C2-KIT-024)
				const auto shown = UIStyle::classic() ? static_cast<std::ptrdiff_t>(n.dendrites[type].size()) : std::count_if(n.dendrites[type].begin(), n.dendrites[type].end(), [](const auto& d) { return d.strength > 0; });
				ImGui::Text("Class %d: %s", type, n.dendrites[type].empty() ? "None" : fmt::format("{} from {} (lobe {})", shown, lobe_name(t.source_lobe), t.source_lobe).c_str());
			}
		} else if (UIStyle::classic()) {
			ImGui::TextUnformatted("No selected neuron.");
			ImGui::TextUnformatted("No selected neuron.");
		}
		ImGui::EndGroup();
		ImGui::EndTabItem();
	}
	if (Kits::page("Activity")) {
		static int strength = 50;
		static bool class0 = false, class1 = false, grid = false;
		int32_t clicked_lobe = -1, clicked_cell = -1;
		FieldOptions activity;
		if (UIStyle::classic()) {
			// Class 0 dendrites, Class 1 dendrites and Grid (C2-KIT-022)
			activity.dendrite_mask = (class0 ? 1 : 0) | (class1 ? 2 : 0);
			activity.grid = grid;
			activity.fill_lobes = false;
		}
		field_view(brain, 5, -1, &clicked_lobe, &clicked_cell, -1, -1, activity);
		if (UIStyle::classic()) {
			auto legend = [](ImU32 colour) {
				const ImVec2 p = ImGui::GetCursorScreenPos();
				const float h = ImGui::GetFrameHeight();
				ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + h * 0.3f), ImVec2(p.x + 12, p.y + h * 0.7f), colour);
				ImGui::Dummy(ImVec2(14, h));
				ImGui::SameLine();
			};
			legend(IM_COL32(220, 0, 0, 255));
			ImGui::Checkbox("Class 0 dendrites", &class0);
			ImGui::SameLine();
			legend(IM_COL32(0, 0, 220, 255));
			ImGui::Checkbox("Class 1 dendrites", &class1);
			ImGui::SameLine();
			legend(IM_COL32(60, 60, 60, 255));
			ImGui::Checkbox("Grid", &grid);
			ImGui::SeparatorText("Fire Neurons");
		}
		ImGui::SliderInt("Strength", &strength, 0, 100, "%d%% (!!!)");
		if (!UIStyle::classic()) {
			ImGui::TextDisabled("Click a neuron to fire it.");
		}
		if (clicked_lobe >= 0) {
			// floor(N x 255 / 100) (C2-KIT-022)
			C2Creatures::fire_neuron(*c, clicked_lobe, clicked_cell, strength * 255 / 100);
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Decisions")) {
		const auto& chem = C2Creatures::body(*c).chemicals;
		// C2-FIX-309: Reward and Punishment themselves (52, 53), not their Echo by-products (57,
		// 58); classic mode shows what the original showed
		const bool original = UIStyle::classic();
		if (original) {
			// every 0.5 s while the game runs: Reward Echo, Punish Echo, then the Decision lobe's
			// 14 shown neurons, the bar's length its output and its colour whether it won
			// (C2-KIT-023)
			static double read_at = -1;
			static uint8_t reward = 0, punish = 0;
			static std::array<std::pair<uint8_t, uint8_t>, 14> decision{};
			if (read_at < 0 || (!GameUI::paused() && ImGui::GetTime() - read_at >= 0.5)) {
				read_at = ImGui::GetTime();
				reward = static_cast<uint8_t>(chem[57]);
				punish = static_cast<uint8_t>(chem[58]);
				decision.fill({0, 0});
				if (C2Brain::DECISION < brain.lobes.size()) {
					const auto& d = brain.lobes[C2Brain::DECISION];
					for (size_t i = 0; i < d.neurons.size() && i < decision.size(); ++i) {
						decision[i] = {d.neurons[i].state, d.neurons[i].output};
					}
				}
			}
			static const char* const NAMES[14] = {"Quiescent", "Push", "Pull", "Deactivate", "Approach", "Retreat", "Get", "Drop", "Say Need", "Rest", "Go Left", "Go Right", "Eat", "Hit"};
			auto coloured = [](const char* label, uint8_t value, ImU32 colour) {
				ImGui::TextUnformatted(label);
				ImGui::SameLine(110);
				const ImVec2 p = ImGui::GetCursorScreenPos();
				const float w = 240, h = ImGui::GetTextLineHeight();
				auto* draw = ImGui::GetWindowDrawList();
				draw->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(0, 0, 0, 255));
				draw->AddRectFilled(p, ImVec2(p.x + w * static_cast<float>(value) / 255.f, p.y + h), colour);
				ImGui::Dummy(ImVec2(w, h));
			};
			coloured("Reward", reward, IM_COL32(60, 200, 60, 255));
			coloured("Punishment", punish, IM_COL32(220, 60, 60, 255));
			ImGui::Separator();
			for (size_t i = 0; i < decision.size(); ++i) {
				coloured(NAMES[i], decision[i].second, decision[i].first ? IM_COL32(255, 220, 60, 255) : IM_COL32(70, 110, 200, 255));
			}
			ImGui::EndTabItem();
			ImGui::EndTabBar();
			return;
		}
		bar("Reward", chem[52]);
		bar("Punishment", chem[53]);
		ImGui::Separator();
		if (C2Brain::DECISION < brain.lobes.size()) {
			const auto& d = brain.lobes[C2Brain::DECISION];
			for (size_t i = 0; i < d.neurons.size() && i < 16; ++i) {
				bar(i < 16 ? ACTIONS[i] : "?", d.neurons[i].state);
			}
		}
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Observation (C2-KIT-040 to 042) ----

// one Observation alarm: "Warn if <chemical> in <creature> is <> or <> <value>"
struct ObservationAlarm {
	int32_t chemical = 1;
	std::string moniker; // empty for any Norn
	bool greater = true;
	int32_t value = 200;
};

// the alarms are kept with the kit's settings, as the original kept them (C2-KIT-041, 042):
// "alarm.<nn>.<moniker or *>" = chemical | greater << 8 | value << 16
std::vector<ObservationAlarm>& observation_alarms() {
	static std::vector<ObservationAlarm> alarms;
	static bool loaded = false;
	if (!loaded) {
		loaded = true;
		for (const auto& [key, packed] : Kits::preferences().with_prefix("alarm.")) {
			const size_t dot = key.find('.', 6);
			if (dot == std::string::npos) {
				continue;
			}
			ObservationAlarm a;
			const std::string who = key.substr(dot + 1);
			a.moniker = who == "*" ? std::string() : who;
			a.chemical = packed & 0xff;
			a.greater = (packed >> 8) & 1;
			a.value = (packed >> 16) & 0xff;
			alarms.push_back(a);
		}
	}
	return alarms;
}

void save_observation_alarms() {
	auto& prefs = Kits::preferences();
	prefs.erase_prefix("alarm.");
	const auto& alarms = observation_alarms();
	for (size_t i = 0; i < alarms.size(); ++i) {
		const auto& a = alarms[i];
		prefs.set(fmt::format("alarm.{:02}.{}", i, a.moniker.empty() ? "*" : a.moniker), a.chemical | (a.greater ? 1 << 8 : 0) | (a.value << 16));
	}
}

std::string creature_name_or_moniker(const Creature& c) {
	return c.history_name.empty() || c.history_name == "<UnNamed>" || c.history_name == "<Un Named>" ? c.moniker : c.history_name;
}

void draw_observation() {
	if (!ImGui::BeginTabBar("c2observe")) {
		return;
	}
	const bool classic = UIStyle::classic();
	Kits::cover("Applet Data/Observation.bmp");
	if (Kits::page("Details")) {
		// classic: Name (with the male or female picture), Age, Pregnant?, Medical; rebuilt every
		// 10 s and not while paused, at most 128 rows; a double click selects (C2-KIT-040)
		struct Row {
			ObjectHandle uid;
			std::string name, age, pregnant, medical;
			bool male = false;
		};
		static std::vector<Row> rows;
		static double built = -100;
		const bool rebuild = !classic || (!GameUI::paused() && ImGui::GetTime() - built >= 10) || built < 0;
		if (rebuild) {
			built = ImGui::GetTime();
			rows.clear();
			for (auto* o : *g_engine_context.objects) {
				auto* c = o->as_creature();
				if (!c || (classic && rows.size() >= 128)) {
					continue;
				}
				const bool sick = C2Creatures::body(*c).bacterium.state != 0;
				rows.push_back({c->uid, creature_name_or_moniker(*c), age_text(*c), C2Creatures::pregnant(*c) ? "Yes" : "No", c->dead ? "Dead" : sick ? "Sick" : "Healthy", c->sex == 1});
			}
		}
		const int columns = classic ? 4 : 5;
		if (ImGui::BeginTable("norns", columns, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | (classic ? 0 : ImGuiTableFlags_Sortable))) {
			if (classic) {
				for (const char* h : {"Name", "Age", "Pregnant?", "Medical"}) {
					ImGui::TableSetupColumn(h);
				}
			} else {
				for (const char* h : {"Name", "Sex", "Age", "Pregnant?", "Medical"}) {
					ImGui::TableSetupColumn(h);
				}
			}
			ImGui::TableHeadersRow();
			static ObjectHandle chosen;
			for (const auto& r : rows) {
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (classic) {
					if (const auto* sex = UIImages::bitmap(r.male ? "Applet Data/male.bmp" : "Applet Data/female.bmp")) {
						const float fit = ImGui::GetTextLineHeight() / static_cast<float>(std::max(1, sex->height));
						const ImVec2 at = ImGui::GetCursorScreenPos();
						ImGui::Dummy(ImVec2(static_cast<float>(sex->width) * fit, ImGui::GetTextLineHeight()));
						UIImages::draw_bitmap(ImGui::GetWindowDrawList(), sex, at, fit);
						ImGui::SameLine();
					}
					if (ImGui::Selectable(fmt::format("{}##{}", r.name, r.uid.to_integral()).c_str(), chosen == r.uid, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
						chosen = r.uid;
						if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
							g_engine_context.world->current_norn = r.uid;
						}
					}
				} else {
					if (ImGui::Selectable(fmt::format("{}##{}", r.name, r.uid.to_integral()).c_str(), g_engine_context.world->current_norn == r.uid, ImGuiSelectableFlags_SpanAllColumns)) {
						g_engine_context.world->current_norn = r.uid;
					}
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(r.male ? "M" : "F");
				}
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(r.age.c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(r.pregnant.c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(r.medical.c_str());
			}
			ImGui::EndTable();
		}
		ImGui::EndTabItem();
	}
	auto& alarms = observation_alarms();
	const char* any = classic ? "Any Norn" : "Any creature";
	if (Kits::page("Alarms")) {
		static ObservationAlarm editing;
		static int selected = -1;
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Warn if");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(170);
		if (ImGui::BeginCombo("##chem", Kits::chemical_name(static_cast<size_t>(editing.chemical)).c_str())) {
			for (int32_t n = 1; n < 256; ++n) {
				if (ImGui::Selectable(fmt::format("{}##{}", Kits::chemical_name(static_cast<size_t>(n)), n).c_str(), n == editing.chemical)) {
					editing.chemical = n;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::SameLine();
		ImGui::TextUnformatted("in");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(130);
		std::string who = any;
		for (auto* o : *g_engine_context.objects) {
			if (auto* c = o->as_creature(); c && !editing.moniker.empty() && c->moniker == editing.moniker) {
				who = creature_name_or_moniker(*c);
			}
		}
		if (ImGui::BeginCombo("##who", who.c_str())) {
			if (ImGui::Selectable(any)) {
				editing.moniker.clear();
			}
			for (auto* o : *g_engine_context.objects) {
				// C2-FIX-310: every creature family, not only Norns; classic: Norns only (C2-KIT-041)
				if (auto* c = o->as_creature(); c && (!classic || c->genus == 1) && ImGui::Selectable(fmt::format("{}##{}", creature_name_or_moniker(*c), c->moniker).c_str())) {
					editing.moniker = c->moniker;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::SameLine();
		ImGui::TextUnformatted("is");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(45);
		int g = editing.greater ? 0 : 1;
		ImGui::Combo("##cmp", &g, ">\0<\0");
		editing.greater = g == 0;
		ImGui::SameLine();
		ImGui::SetNextItemWidth(70);
		ImGui::InputInt("##value", &editing.value, 0);
		editing.value = std::clamp(editing.value, 0, 255);
		if (ImGui::Button(classic ? "Add Alarm" : "Add")) {
			alarms.push_back(editing);
			save_observation_alarms();
		}
		if (classic) {
			ImGui::SameLine();
			ImGui::BeginDisabled(selected < 0 || selected >= static_cast<int>(alarms.size()));
			if (ImGui::Button("Delete Alarm")) {
				alarms.erase(alarms.begin() + selected);
				selected = -1;
				save_observation_alarms();
			}
			ImGui::EndDisabled();
		}
		auto alarm_who = [&](const ObservationAlarm& a) {
			if (a.moniker.empty()) {
				return std::string(any);
			}
			for (auto* o : *g_engine_context.objects) {
				if (auto* c = o->as_creature(); c && c->moniker == a.moniker) {
					return creature_name_or_moniker(*c);
				}
			}
			return a.moniker;
		};
		if (ImGui::BeginListBox("##alarms", ImVec2(-1, -1))) {
			for (size_t i = 0; i < alarms.size(); ++i) {
				const auto& a = alarms[i];
				const std::string line = fmt::format("\"{}\" {} {} {}##{}", alarm_who(a), Kits::chemical_name(static_cast<size_t>(a.chemical)), a.greater ? ">" : "<", a.value, i);
				if (ImGui::Selectable(line.c_str(), selected == static_cast<int>(i))) {
					selected = static_cast<int>(i);
				}
				if (!classic) {
					ImGui::SameLine();
					if (ImGui::SmallButton(fmt::format("Delete##{}", i).c_str())) {
						alarms.erase(alarms.begin() + static_cast<ptrdiff_t>(i));
						save_observation_alarms();
						break;
					}
				}
			}
			ImGui::EndListBox();
		}
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
	// every 5 s while the kit is open and the game runs, living creatures only, strictly; "Any
	// Norn" tests Norns only in classic (C2-KIT-041)
	static double last = 0;
	std::string& fired = fired_alarms();
	if (!GameUI::paused() && ImGui::GetTime() - last > 5) {
		last = ImGui::GetTime();
		std::string lines;
		for (const auto& a : alarms) {
			for (auto* o : *g_engine_context.objects) {
				auto* c = o->as_creature();
				if (!c || c->dead || (!a.moniker.empty() && a.moniker != c->moniker) || (classic && a.moniker.empty() && c->genus != 1)) {
					continue;
				}
				const int32_t v = C2Creatures::body(*c).chemicals[static_cast<size_t>(a.chemical)];
				if (a.greater ? v > a.value : v < a.value) {
					lines += fmt::format("\"{}\" {} {} {}\n", a.moniker.empty() ? std::string(any) : creature_name_or_moniker(*c), Kits::chemical_name(static_cast<size_t>(a.chemical)), a.greater ? ">" : "<", a.value);
					break;
				}
			}
		}
		if (!lines.empty()) {
			fired = lines;
		}
	}
	if (!fired.empty() && !ImGui::IsPopupOpen("ALARM(S)!")) {
		ImGui::OpenPopup("ALARM(S)!");
	}
	if (ImGui::BeginPopupModal("ALARM(S)!", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::TextUnformatted(fired.c_str());
		if (ImGui::Button("OK")) {
			fired.clear();
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
}

// ---- Ecology (C2-KIT-080 to 082) ----

// ---- C2-FIX-311: the Ecology Kit's population graph, which the original never shows ----

namespace {
void draw_population() {
	const auto& history = C2Population::history();
	if (history.empty()) {
		ImGui::TextDisabled("Counting...");
		return;
	}
	ImGui::TextDisabled("How many of each there have been over the last %d minutes, counted twice a second.", static_cast<int>(history.size() / 120) + 1);
	for (size_t k = 0; k < C2Population::CATEGORIES; ++k) {
		std::vector<float> series;
		series.reserve(history.size());
		for (const auto& sample : history) {
			series.push_back(static_cast<float>(sample[k]));
		}
		const std::string label = fmt::format("{}: {}", C2Population::NAMES[k], history.back()[k]);
		ImGui::PlotLines(fmt::format("##pop{}", k).c_str(), series.data(), static_cast<int>(series.size()), 0, label.c_str(), 0.f, FLT_MAX, ImVec2(ImGui::GetContentRegionAvail().x - 8, 52));
	}
}
} // namespace

void draw_albia(bool map_page, int property);
// the Location page's Monitor choice: a class from AgentSchema.txt, 0 for any part (C2-KIT-082)
struct MonitorClass {
	std::string name;
	int family = -1, genus = 0, species = 0;
};
MonitorClass s_monitor;
constexpr int WIND = 6; // the Map page's seventh choice (C2-FIX-311)

void draw_ecology() {
	const auto* world = C2World::loaded();
	if (!world || !world->map || !ImGui::BeginTabBar("c2eco")) {
		return;
	}
	Kits::cover("Applet Data/EcologyCover.bmp");
	// debugging: OPENC2_TEST_ECOLOGY_MAP=<0-6> opens the Map page on that property (6: wind)
	static int property = std::getenv("OPENC2_TEST_ECOLOGY_MAP") ? std::clamp(std::atoi(std::getenv("OPENC2_TEST_ECOLOGY_MAP")), 0, WIND) : 1;
	const bool map_page = Kits::page("Map");
	if (map_page) {
		// C2-FIX-311: Wind is ours; the original kit has no wind map
		const char* const NAMES[7] = {"Light", "Temperature", "Air Pressure", "Radiation", "Organic Nutrient", "Inorganic Nutrients", "Wind"};
		const int choices = UIStyle::classic() ? 6 : 7; // classic: the original six, no wind
		if (property >= choices) {
			property = 1;
		}
		for (int i = 0; i < choices; ++i) {
			ImGui::RadioButton(NAMES[i], &property, i);
			if (i % 3 != 2 && i != 6) {
				ImGui::SameLine();
			}
		}
		draw_albia(true, property);
		ImGui::EndTabItem();
	}
	if (Kits::page("Location")) {
		if (UIStyle::classic()) {
			// Monitor: the classes of Applet Data/AgentSchema.txt; their objects are marked
			static const auto schema = applet_lines("AgentSchema.txt");
			// debugging: OPENC2_TEST_MONITOR=<class name> monitors that class
			if (const char* name = std::getenv("OPENC2_TEST_MONITOR"); name && s_monitor.family < 0) {
				for (const auto& row : schema) {
					if (row.size() >= 4 && row[0] == name) {
						s_monitor = {row[0], std::atoi(row[1].c_str()), std::atoi(row[2].c_str()), std::atoi(row[3].c_str())};
					}
				}
			}
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Monitor");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(200);
			if (ImGui::BeginCombo("##monitor", s_monitor.family < 0 ? "" : s_monitor.name.c_str())) {
				if (ImGui::Selectable("(none)", s_monitor.family < 0)) {
					s_monitor = {};
				}
				for (const auto& row : schema) {
					if (row.size() >= 4 && ImGui::Selectable(row[0].c_str(), s_monitor.name == row[0])) {
						s_monitor = {row[0], std::atoi(row[1].c_str()), std::atoi(row[2].c_str()), std::atoi(row[3].c_str())};
					}
				}
				ImGui::EndCombo();
			}
		}
		draw_albia(false, property);
		ImGui::EndTabItem();
	}
	if (!UIStyle::classic() && Kits::page("Growth")) {
		draw_population();
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// The world's rooms, painted by a room value or by where the creatures are
void draw_albia(bool map_page, int property) {
	const auto* world = C2World::loaded();
	const bool location_page = !map_page;
	if (map_page || location_page) {
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float width = std::max(300.f, ImGui::GetContentRegionAvail().x), scale = width / 8352.f;
		const float height = 2400 * scale;
		auto* draw = ImGui::GetWindowDrawList();
		draw->AddRectFilled(at, ImVec2(at.x + width, at.y + height), IM_COL32(10, 10, 14, 255));
		for (const auto& room : world->map->rooms) {
			if (!room) {
				continue;
			}
			const ImVec2 a(at.x + room->left * scale, at.y + room->top * scale), b(at.x + room->right * scale, at.y + room->bottom * scale);
			if (map_page && property == WIND) {
				draw->AddRectFilled(a, b, IM_COL32(40, 44, 56, 255));
			} else if (map_page) {
				const uint8_t values[6] = {room->light, room->temperature, room->pressure, room->radiation, room->organic_nutrients, room->inorganic_nutrients};
				const float v = values[property] / 255.f;
				draw->AddRectFilled(a, b, IM_COL32(static_cast<int>(255 * v), 60, static_cast<int>(255 * (1 - v)), 255));
			} else {
				// the rooms the creatures have been to are coloured, the rest plain (C2-KIT-082)
				const bool visited = C2Creatures::visited_rooms().count(room->id) != 0;
				draw->AddRectFilled(a, b, !visited ? IM_COL32(70, 70, 70, 255) : room->type == 2 ? IM_COL32(40, 90, 190, 255) : IM_COL32(70, 160, 80, 255));
			}
			draw->AddRect(a, b, IM_COL32(0, 0, 0, 120));
		}
		if (map_page && property == WIND) {
			// each room's wind as an arrow from its middle, as long as the room allows at full strength
			for (const auto& room : world->map->rooms) {
				if (!room || (room->wind_x == 0 && room->wind_y == 0)) {
					continue;
				}
				const float dx = static_cast<float>(room->wind_x), dy = static_cast<float>(room->wind_y), len = std::hypot(dx, dy);
				const float strength = std::min(1.f, len / 255.f);
				const float reach = std::max(3.f, 0.45f * static_cast<float>(std::min(room->right - room->left, room->bottom - room->top)) * scale * strength);
				const float hx = dx / len, hy = dy / len, head = std::min(4.f, reach * 0.5f);
				const ImVec2 mid(at.x + (room->left + room->right) * 0.5f * scale, at.y + (room->top + room->bottom) * 0.5f * scale);
				const ImVec2 tip(mid.x + hx * reach, mid.y + hy * reach);
				const ImU32 colour = IM_COL32(static_cast<int>(120 + 135 * strength), static_cast<int>(220 - 120 * strength), static_cast<int>(255 - 200 * strength), 255);
				draw->AddLine(mid, tip, colour, 1.5f);
				draw->AddTriangleFilled(tip, ImVec2(tip.x - hx * head - hy * head * 0.6f, tip.y - hy * head + hx * head * 0.6f), ImVec2(tip.x - hx * head + hy * head * 0.6f, tip.y - hy * head - hx * head * 0.6f), colour);
			}
		}
		for (auto* o : *g_engine_context.objects) {
			if (auto* c = o->as_creature(); c && !c->dead && !(map_page && UIStyle::classic())) {
				const ImVec2 p(at.x + static_cast<float>(c->footx) * scale, at.y + static_cast<float>(c->footy) * scale);
				draw->AddCircleFilled(p, 3, c->genus == 1 ? IM_COL32(255, 230, 90, 255) : c->genus == 2 ? IM_COL32(120, 255, 120, 255) : IM_COL32(200, 160, 255, 255));
			}
		}
		if (location_page && UIStyle::classic() && s_monitor.family >= 0) {
			// the monitored class's objects, as bright squares (C2-KIT-082)
			for (auto* o : *g_engine_context.objects) {
				if (o->family != s_monitor.family || (s_monitor.genus && o->genus != s_monitor.genus) || (s_monitor.species && o->species != s_monitor.species)) {
					continue;
				}
				const auto b = o->get_bbox();
				const ImVec2 p(at.x + (b.x + b.width / 2) * scale, at.y + (b.y + b.height / 2) * scale);
				draw->AddRectFilled(ImVec2(p.x - 2, p.y - 2), ImVec2(p.x + 2, p.y + 2), IM_COL32(255, 60, 200, 255));
				draw->AddRect(ImVec2(p.x - 3, p.y - 3), ImVec2(p.x + 3, p.y + 3), IM_COL32(0, 0, 0, 255));
			}
		}
		ImGui::InvisibleButton("##albia", ImVec2(width, height));
		if ((location_page || UIStyle::classic()) && ImGui::IsItemClicked()) {
			// moves the view there (C2-KIT-081, 082)
			const ImVec2 m = ImGui::GetMousePos();
			const auto& view = g_engine_context.viewport->get_main_camera_rect();
			g_engine_context.viewport->set_scroll_position(static_cast<int32_t>((m.x - at.x) / scale - view.width / 2), static_cast<int32_t>((m.y - at.y) / scale - view.height / 2));
		}
		if (map_page && property == WIND) {
			ImGui::TextDisabled("Arrows: which way the wind blows in each room; longer and redder is stronger.");
		} else if (map_page && UIStyle::classic()) {
			// Key: a bar of the 256 values from Low through Med to High (C2-KIT-081)
			ImGui::TextUnformatted("Key");
			const ImVec2 k = ImGui::GetCursorScreenPos();
			const float kw = std::min(256.f, ImGui::GetContentRegionAvail().x), kh = 12;
			for (int i = 0; i < 64; ++i) {
				const float v = static_cast<float>(i) / 63.f;
				draw->AddRectFilled(ImVec2(k.x + kw * static_cast<float>(i) / 64.f, k.y), ImVec2(k.x + kw * static_cast<float>(i + 1) / 64.f, k.y + kh), IM_COL32(static_cast<int>(255 * v), 60, static_cast<int>(255 * (1 - v)), 255));
			}
			ImGui::Dummy(ImVec2(kw, kh));
			const float ty = ImGui::GetCursorScreenPos().y;
			draw->AddText(ImVec2(k.x, ty), ImGui::GetColorU32(ImGuiCol_Text), "Low");
			draw->AddText(ImVec2(k.x + kw / 2 - ImGui::CalcTextSize("Med").x / 2, ty), ImGui::GetColorU32(ImGuiCol_Text), "Med");
			draw->AddText(ImVec2(k.x + kw - ImGui::CalcTextSize("High").x, ty), ImGui::GetColorU32(ImGuiCol_Text), "High");
			ImGui::Dummy(ImVec2(kw, ImGui::GetTextLineHeight()));
		} else if (map_page) {
			ImGui::TextDisabled("Key: blue Low, purple Med, red High");
		} else if (!UIStyle::classic()) {
			ImGui::TextDisabled("Coloured: rooms creatures have been to. Yellow: Norns, green: Grendels, violet: Ettins. Click to look there.");
		}
	}
}

// ---- Graveyard (C2-HIST-080 to 082) ----

// a gravestone: Grave.bmp, the photograph chosen, the epitaph, the name, Born and Died (C2-HIST-081)
void draw_gravestone(const C2History::Register& r, int32_t photo) {
	const ImVec2 at = ImGui::GetCursorScreenPos();
	float width = 260, height = 200;
	const auto* grave = UIImages::bitmap("Applet Data/grave.bmp");
	if (grave) {
		width = static_cast<float>(grave->width);
		height = static_cast<float>(grave->height);
		UIImages::draw_bitmap(ImGui::GetWindowDrawList(), grave, at, 1);
	}
	ImGui::Dummy(ImVec2(width, height));
	const ImVec2 after = ImGui::GetCursorScreenPos();
	// the words are carved in the middle of the stone
	float y = at.y + height * 0.18f;
	auto centred = [&](const std::string& text) {
		const float w = ImGui::CalcTextSize(text.c_str()).x;
		ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + (width - w) / 2 + 1, y + 1), IM_COL32(0, 0, 0, 220), text.c_str());
		ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + (width - w) / 2, y), IM_COL32(245, 240, 225, 255), text.c_str());
		y += ImGui::GetTextLineHeightWithSpacing();
	};
	if (photo >= 0) {
		const auto photos = load_photos(r.moniker);
		if (static_cast<size_t>(photo) < photos.size()) {
			ImGui::SetCursorScreenPos(ImVec2(at.x + width / 2 - 32, y));
			show_photo(r.moniker, photo, photos[static_cast<size_t>(photo)]);
			y = ImGui::GetCursorScreenPos().y;
		}
	}
	centred(r.name);
	centred("Born " + date_text(r.birth_time, "%d %b %Y"));
	centred("Died " + date_text(r.death_time, "%d %b %Y"));
	ImGui::PushTextWrapPos(at.x + width * 0.85f);
	ImGui::SetCursorScreenPos(ImVec2(at.x + width * 0.15f, y));
	{
		// carved: a dark shadow under light letters
		const ImVec2 text_at = ImGui::GetCursorScreenPos();
		const float wrap = width * 0.7f;
		ImGui::GetWindowDrawList()->AddText(nullptr, 0, ImVec2(text_at.x + 1, text_at.y + 1), IM_COL32(0, 0, 0, 220), r.epitaph.c_str(), nullptr, wrap);
		ImGui::GetWindowDrawList()->AddText(nullptr, 0, text_at, IM_COL32(245, 240, 225, 255), r.epitaph.c_str(), nullptr, wrap);
		ImGui::Dummy(ImGui::CalcTextSize(r.epitaph.c_str(), nullptr, false, wrap));
	}
	ImGui::PopTextWrapPos();
	ImGui::SetCursorScreenPos(ImVec2(after.x, std::max(after.y, ImGui::GetCursorScreenPos().y)));
}

void draw_graveyard() {
	if (!ImGui::BeginTabBar("c2grave")) {
		return;
	}
	const bool classic = UIStyle::classic();
	Kits::cover("Applet Data/GraveyardCover.bmp");
	auto all = C2History::all();
	static bool groovy = false;
	if (Kits::page("The Graveyard")) {
		if (classic) {
			// a list of the stones; choosing a name shows its stone, with Back (C2-KIT-092)
			static std::string showing;
			const C2History::Register* stone = nullptr;
			for (const auto& r : all) {
				if (r.status == 1 && r.death_registered && r.moniker == showing) {
					stone = &r;
				}
			}
			if (stone) {
				draw_gravestone(*stone, stone->photo);
				if (ImGui::Button("Back")) {
					showing.clear();
				}
			} else if (ImGui::BeginListBox("##stones", ImVec2(-1, -1))) {
				for (const auto& r : all) {
					if (r.status == 1 && r.death_registered && ImGui::Selectable(fmt::format("{}##{}", r.name, r.moniker).c_str())) {
						showing = r.moniker;
					}
				}
				ImGui::EndListBox();
			}
		} else {
			if (std::none_of(all.begin(), all.end(), [](const auto& r) { return r.status == 1 && r.death_registered; })) {
				ImGui::TextDisabled("There are no gravestones yet.");
			}
			for (const auto& r : all) {
				if (r.status == 1 && r.death_registered) {
					ImGui::SeparatorText(r.name.c_str());
					// the photograph chosen for the stone, by number in the album (C2-HIST-063, 081)
					if (r.photo >= 0) {
						const auto photos = load_photos(r.moniker);
						if (static_cast<size_t>(r.photo) < photos.size()) {
							show_photo(r.moniker, r.photo, photos[static_cast<size_t>(r.photo)]);
						}
					}
					ImGui::Text("Born %s    Died %s", date_text(r.birth_time, "%d %b %Y").c_str(), date_text(r.death_time, "%d %b %Y").c_str());
					ImGui::TextWrapped("%s", r.epitaph.c_str());
				}
			}
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("New Deaths")) {
		const auto unregistered = std::count_if(all.begin(), all.end(), [](const auto& r) { return r.status == 1 && !r.death_registered; });
		ImGui::TextUnformatted((unregistered == 0 ? (classic ? GameText::line(GameText::Original{33, 0x8579247646bccf69ull}, "No deaths to register.") : std::string("No deaths to register")) : unregistered == 1 ? std::string("1 New Death") : fmt::format("{} new deaths", unregistered)).c_str());
		static char epitaph[256];
		static std::string picked;
		static bool preview = false;
		static std::map<std::string, int32_t> chosen;
		auto register_death = [&](C2History::Register& r, int32_t pick) {
			// the hidden words open the Groovy page and register nothing (C2-HIST-082)
			std::string lower = epitaph;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			if (lower.size() == 39 && GameText::fingerprint(lower) == 0x425c2036a61e1f8bull) { // known by its fingerprint
				groovy = true;
				return;
			}
			// the kit writes the file itself; the status is not changed (C2-HIST-082)
			r.epitaph = epitaph;
			r.photo = pick;
			r.death_registered = 1;
			C2History::write_register(r);
			epitaph[0] = 0;
			preview = false;
			picked.clear();
		};
		auto photo_picker = [&](const C2History::Register& r) {
			// the album's pictures, the first chosen to start with (C2-HIST-063)
			const auto photos = load_photos(r.moniker);
			int32_t& pick = chosen.try_emplace(r.moniker, 0).first->second;
			pick = photos.empty() ? -1 : std::clamp(pick, 0, static_cast<int32_t>(photos.size()) - 1);
			if (pick >= 0) {
				show_photo(r.moniker, pick, photos[static_cast<size_t>(pick)]);
				ImGui::BeginDisabled(pick <= 0);
				if (ImGui::Button("< Prev")) {
					--pick;
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				ImGui::Text("%d (Of %zu)", pick + 1, photos.size());
				ImGui::SameLine();
				ImGui::BeginDisabled(pick + 1 >= static_cast<int32_t>(photos.size()));
				if (ImGui::Button("Next >")) {
					++pick;
				}
				ImGui::EndDisabled();
			}
			return pick;
		};
		// debugging: OPENC2_TEST_GRAVE=1 previews the first new death's stone
		if (std::getenv("OPENC2_TEST_GRAVE") && picked.empty()) {
			for (const auto& r : all) {
				if (r.status == 1 && !r.death_registered) {
					picked = r.moniker;
					preview = true;
					std::snprintf(epitaph, sizeof epitaph, "%s", "Gone to the great incubator in the sky.");
					break;
				}
			}
		}
		if (classic) {
			// a list of the new deaths; the chosen one gets the album, the epitaph, Preview and
			// Register Death (C2-KIT-092)
			if (ImGui::BeginListBox("##newdeaths", ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 5))) {
				for (const auto& r : all) {
					if (r.status == 1 && !r.death_registered && ImGui::Selectable(fmt::format("{}##{}", r.name, r.moniker).c_str(), picked == r.moniker)) {
						picked = r.moniker;
						preview = false;
					}
				}
				ImGui::EndListBox();
			}
			for (auto& r : all) {
				if (r.moniker != picked || r.status != 1 || r.death_registered) {
					continue;
				}
				if (preview) {
					C2History::Register shown = r;
					shown.epitaph = epitaph;
					draw_gravestone(shown, chosen[r.moniker]);
					if (ImGui::Button("Back")) {
						preview = false;
					}
				} else {
					const int32_t pick = photo_picker(r);
					ImGui::InputText("##epitaph", epitaph, sizeof epitaph);
					if (ImGui::Button("Preview")) {
						preview = true;
					}
					ImGui::SameLine();
					if (ImGui::Button("Register Death")) {
						register_death(r, pick);
					}
				}
			}
		} else {
			for (auto& r : all) {
				if (r.status != 1 || r.death_registered) {
					continue;
				}
				ImGui::PushID(r.moniker.c_str());
				ImGui::SeparatorText(fmt::format("{} ({})", r.name, r.moniker).c_str());
				const int32_t pick = photo_picker(r);
				ImGui::InputText("Epitaph", epitaph, sizeof epitaph);
				if (ImGui::Button("Register Death")) {
					register_death(r, pick);
				}
				ImGui::PopID();
			}
		}
		ImGui::EndTabItem();
	}
	if (groovy && Kits::page("Groovy")) {
		// the hidden page: colours on the wall
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const ImVec2 size = ImGui::GetContentRegionAvail();
		const float t = static_cast<float>(ImGui::GetTime());
		for (int i = 0; i < 12; ++i) {
			const float h = std::fmod(t * 0.2f + static_cast<float>(i) / 12.f, 1.f);
			float r, g, b;
			ImGui::ColorConvertHSVtoRGB(h, 0.8f, 1.f, r, g, b);
			ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + size.y * static_cast<float>(i) / 12.f), ImVec2(at.x + size.x, at.y + size.y * static_cast<float>(i + 1) / 12.f), ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1)));
		}
		if (ImGui::Button("Groovy")) {
			groovy = false;
		}
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Chronicles (C2-HIST-040, 041, 070, 071) ----

void draw_chronicles() {
	if (!ImGui::BeginTabBar("c2chron")) {
		return;
	}
	const bool classic = UIStyle::classic();
	Kits::cover("Applet Data/ChroniclesCover.bmp");
	// the pages refresh every 10 s, not while paused (C2-KIT-093, C2-KIT-006)
	static std::vector<C2History::Register> records;
	static double read_at = -100;
	if (!classic || read_at < 0 || (!GameUI::paused() && ImGui::GetTime() - read_at >= 10)) {
		read_at = ImGui::GetTime();
		records = C2History::all();
	}
	if (Kits::page("Statistics")) {
		using C2History::counter;
		const uint32_t minutes = g_engine_context.world->tick / 600;
		if (classic) {
			// three boxes: Current Status, Immigration, Emigration (C2-KIT-093)
			auto box = [](const char* title, const std::vector<std::pair<std::string, std::string>>& rows) {
				ImGui::SeparatorText(title);
				if (ImGui::BeginTable(title, 2, ImGuiTableFlags_SizingFixedFit)) {
					for (const auto& [label, value] : rows) {
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(label.c_str());
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(value.c_str());
					}
					ImGui::EndTable();
				}
			};
			box("Current Status", {{"Elapsed Time:", fmt::format("{} days, {} hours, {} minutes", minutes / 1440, minutes / 60 % 24, minutes % 60)}, {"Current Norns:", std::to_string(counter(C2History::ALIVE))}});
			box("Immigration", {{"Natural Eggs:", std::to_string(counter(C2History::NATURAL_EGGS))}, {"Generation 1 Eggs:", std::to_string(counter(C2History::GEN1_EGGS))}, {"Imported Norns:", std::to_string(counter(C2History::IMPORTS))}});
			box("Emigration", {{"Exported Norns:", std::to_string(counter(C2History::EXPORTS))}, {"Deaths:", std::to_string(counter(C2History::DEATHS))}});
		} else {
			ImGui::Text("Natural Eggs: %d", counter(C2History::NATURAL_EGGS));
			ImGui::Text("Generation 1 Eggs: %d", counter(C2History::GEN1_EGGS));
			ImGui::Text("Imported Norns: %d", counter(C2History::IMPORTS));
			ImGui::Text("Exported Norns: %d", counter(C2History::EXPORTS));
			ImGui::Text("Deaths: %d", counter(C2History::DEATHS));
			ImGui::Text("Current Norns: %d", counter(C2History::ALIVE));
			ImGui::Text("Elapsed Time: %u days, %u hours, %u minutes", minutes / 1440, minutes / 60 % 24, minutes % 60);
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Historical")) {
		if (ImGui::BeginTable("hist", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable, ImVec2(0, classic ? -1 : 320))) {
			// classic: Name, Sex, Genus, Born, State, Mother, Father, LifeStage (C2-KIT-093)
			const std::array<int, 8> order = classic ? std::array<int, 8>{0, 1, 2, 5, 3, 6, 7, 4} : std::array<int, 8>{0, 1, 2, 3, 4, 5, 6, 7};
			const char* heads[8] = {"Name", "Sex", "Genus", "State", "LifeStage", "Born", "Mother", "Father"};
			for (int i : order) {
				ImGui::TableSetupColumn(heads[i]);
			}
			ImGui::TableHeadersRow();
			for (const auto& r : records) {
				ImGui::TableNextRow();
				const std::string cells[8] = {r.name, r.sex == 1 ? "M" : r.sex == 2 ? "F" : "?",
					r.genus == 1 ? "Norn" : r.genus == 2 ? "Grendel" : r.genus == 3 ? "Ettin" : "?",
					r.status == 0 ? "Alive" : r.status == 1 ? "Dead" : r.status == 2 ? "Exported" : "?",
					r.status != 0 ? "-" : stage_name(static_cast<int32_t>(r.stage)),
					date_text(r.birth_time, "%a %d %b %y, %I:%M%p"), r.mother_name.empty() ? "-" : r.mother_name,
					r.father_name.empty() ? "-" : r.father_name};
				for (int i : order) {
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(cells[i].c_str());
				}
			}
			ImGui::EndTable();
		}
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

// ---- Agents (C2-KIT-070, C2-KIT-030 Doctor, C2-KIT-050 Aphrodisiacs) ----

namespace {

// Windows Western text (C2-COB-004) as UTF-8
std::string western(const std::string& text) {
	std::string out;
	for (const unsigned char ch : text) {
		if (ch == '\r') {
			continue;
		}
		if (ch < 0x80) {
			out += static_cast<char>(ch);
		} else {
			out += static_cast<char>(0xC0 | ch >> 6);
			out += static_cast<char>(0x80 | (ch & 0x3F));
		}
	}
	return out;
}

struct Shelf {
	std::vector<C2Cob::Agent> agents;
	std::string error, message;
	int selected = -1;
	uint64_t generation = ~0ull;
};

void load_shelf(Shelf& shelf, const std::string& folder) {
	shelf.agents.clear();
	shelf.error.clear();
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_MAIN, folder);
	std::error_code err;
	std::vector<fs::path> files;
	for (const auto& entry : fs::directory_iterator(path, err)) {
		const auto name = to_ascii_lowercase(entry.path().filename().string());
		if (name.ends_with(".cob") || name.ends_with(".cob.gz") || name.ends_with(".zcob")) {
			files.push_back(entry.path());
		}
	}
	std::sort(files.begin(), files.end());
	for (const auto& f : files) {
		try {
			for (auto& a : C2Cob::read(f)) {
				shelf.agents.push_back(std::move(a));
			}
		} catch (const std::exception& e) {
			shelf.error += std::string(e.what()) + "\n";
		}
	}
}

// a cob's thumbnail (5-6-5) as a picture
const UIImages::Bitmap* thumbnail_bitmap(const C2Cob::Agent& a) {
	if (a.thumbnail.width <= 0 || a.thumbnail.height <= 0) {
		return nullptr;
	}
	return UIImages::rgb565_image(fmt::format("cobthumb:{}#{}", a.file.string(), a.index), a.thumbnail.width, a.thumbnail.height, a.thumbnail.pixels);
}

// The classic shelves (Doctor C2-KIT-039, Aphrodisiacs C2-KIT-054): the thumbnails stand along
// three shelf lines in file order, 8 px apart, a new shelf when one would pass the right limit;
// the chosen one bright with a white frame, the hovered one bright, the rest at 200/255 or
// 64/255 when they can't be used, with a red countdown; "name - description" and Add.
struct ShelfLayout {
	const char* picture;
	std::array<float, 3> bottoms, lefts, rights;
};

void draw_classic_shelf(Shelf& shelf, const std::string& folder, const ShelfLayout& layout) {
	if (shelf.generation != g_engine_context.generation()) {
		shelf.generation = g_engine_context.generation();
		load_shelf(shelf, folder);
	}
	const auto* back = UIImages::bitmap(layout.picture);
	const float fit = back ? std::min(1.f, ImGui::GetContentRegionAvail().x / static_cast<float>(back->width)) : 1.f;
	const ImVec2 at = ImGui::GetCursorScreenPos();
	auto* draw = ImGui::GetWindowDrawList();
	if (back) {
		ImGui::Dummy(ImVec2(static_cast<float>(back->width) * fit, static_cast<float>(back->height) * fit));
		UIImages::draw_bitmap(draw, back, at, fit);
	}
	const uint32_t now = static_cast<uint32_t>(std::time(nullptr));
	const ImVec2 m = ImGui::GetMousePos();
	size_t line = 0;
	float x = layout.lefts[0];
	for (size_t i = 0; i < shelf.agents.size() && line < 3; ++i) {
		const auto& a = shelf.agents[i];
		const auto* thumb = thumbnail_bitmap(a);
		const float w = thumb ? static_cast<float>(thumb->width) : 16, h = thumb ? static_cast<float>(thumb->height) : 16;
		if (x + w > layout.rights[line]) {
			if (++line >= 3) {
				break;
			}
			x = layout.lefts[line];
		}
		const ImVec2 a0(at.x + x * fit, at.y + (layout.bottoms[line] - h) * fit), a1(at.x + (x + w) * fit, at.y + layout.bottoms[line] * fit);
		const bool hovered = ImGui::IsWindowHovered() && m.x >= a0.x && m.x < a1.x && m.y >= a0.y && m.y < a1.y;
		const bool chosen = shelf.selected == static_cast<int>(i);
		const bool usable = C2Cob::unusable(a, now).empty();
		const int bright = chosen || hovered ? 255 : usable ? 200 : 64;
		if (thumb) {
			draw->AddImage(thumb->texture, a0, a1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(bright, bright, bright, 255));
		}
		if (chosen) {
			draw->AddRect(ImVec2(a0.x + 1, a0.y + 1), ImVec2(a1.x - 1, a1.y - 1), IM_COL32(255, 255, 255, 255));
		}
		if (const uint32_t left = C2Cob::seconds_left(a, now); left > 0 && a.quantity != 0) {
			const std::string text = left >= 60 ? fmt::format("{:02}:{:02}", left / 60, left % 60) : std::to_string(left);
			draw->AddText(ImVec2(a0.x, a0.y + (a1.y - a0.y) / 2 - ImGui::GetTextLineHeight() / 2), IM_COL32(255, 40, 40, 255), text.c_str());
		}
		if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
			shelf.selected = static_cast<int>(i);
			shelf.message.clear();
		}
		x += w + 8;
	}
	const bool any = shelf.selected >= 0 && static_cast<size_t>(shelf.selected) < shelf.agents.size();
	ImGui::TextUnformatted("Selected");
	ImGui::SameLine(80);
	ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 260);
	ImGui::TextWrapped("%s", any ? western(shelf.agents[static_cast<size_t>(shelf.selected)].name + " - " + shelf.agents[static_cast<size_t>(shelf.selected)].description).c_str() : "");
	ImGui::PopTextWrapPos();
	ImGui::BeginDisabled(!any || (any && !C2Cob::unusable(shelf.agents[static_cast<size_t>(shelf.selected)], now).empty()));
	if (ImGui::Button("Add") && any) {
		std::string reason;
		shelf.message = C2Cob::inject(shelf.agents[static_cast<size_t>(shelf.selected)], reason) ? "" : reason;
		load_shelf(shelf, folder);
	}
	ImGui::EndDisabled();
	if (!shelf.message.empty()) {
		ImGui::SameLine();
		ImGui::TextWrapped("%s", shelf.message.c_str());
	}
}

// A list of agents with their description and the injecting buttons
void draw_shelf(Shelf& shelf, const std::string& folder, bool injector) {
	if (shelf.generation != g_engine_context.generation()) {
		shelf.generation = g_engine_context.generation();
		load_shelf(shelf, folder);
	}
	if (shelf.agents.empty()) {
		ImGui::TextDisabled("No agents found.");
	}
	// debugging: OPENC2_TEST_AGENT=<n> selects the nth agent
	if (const char* pick = std::getenv("OPENC2_TEST_AGENT"); pick && shelf.selected < 0) {
		shelf.selected = std::atoi(pick);
	}
	ImGui::BeginChild("agents", ImVec2(230, 260), ImGuiChildFlags_Borders);
	for (size_t i = 0; i < shelf.agents.size(); ++i) {
		if (ImGui::Selectable(fmt::format("{}##{}", western(shelf.agents[i].name), i).c_str(), shelf.selected == static_cast<int>(i))) {
			shelf.selected = static_cast<int>(i);
			shelf.message.clear();
		}
	}
	ImGui::EndChild();
	ImGui::SameLine();
	ImGui::BeginGroup();
	if (shelf.selected >= 0 && static_cast<size_t>(shelf.selected) < shelf.agents.size()) {
		auto& a = shelf.agents[static_cast<size_t>(shelf.selected)];
		const uint32_t now = static_cast<uint32_t>(std::time(nullptr));
		const auto why = C2Cob::unusable(a, now);
		if (injector && a.thumbnail.width > 0 && a.thumbnail.height > 0) {
			// the thumbnail, dimmed while it can't be used, with the time left written over it
			// (C2-KIT-070)
			if (const auto* thumb = thumbnail_bitmap(a)) {
				const ImVec2 at = ImGui::GetCursorScreenPos();
				const ImVec2 size(static_cast<float>(thumb->width), static_cast<float>(thumb->height));
				ImGui::Dummy(size);
				auto* draw = ImGui::GetWindowDrawList();
				draw->AddImage(thumb->texture, at, ImVec2(at.x + size.x, at.y + size.y), ImVec2(0, 0), ImVec2(1, 1), why.empty() ? IM_COL32_WHITE : IM_COL32(110, 110, 110, 255));
				if (const uint32_t left = C2Cob::seconds_left(a, now); left > 0 && a.quantity != 0) {
					const std::string text = C2Cob::time_left_text(left);
					const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
					const ImVec2 tp(at.x + (size.x - ts.x) / 2, at.y + (size.y - ts.y) / 2);
					draw->AddText(ImVec2(tp.x + 1, tp.y + 1), IM_COL32(0, 0, 0, 255), text.c_str());
					draw->AddText(tp, IM_COL32(255, 255, 255, 255), text.c_str());
				}
			}
		}
		ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 300);
		ImGui::TextWrapped("%s", western(a.name + " - " + a.description).c_str());
		ImGui::PopTextWrapPos();
		if (injector) {
			ImGui::Text("Quantity remaining: %s", a.quantity < 0 ? "Infinite" : std::to_string(a.quantity).c_str());
		}
		if (!why.empty()) {
			ImGui::TextDisabled("%s", why.c_str());
		}
		ImGui::BeginDisabled(!why.empty());
		if (ImGui::Button(injector ? "Inject" : "Add")) {
			std::string reason;
			shelf.message = C2Cob::inject(a, reason) ? "Done." : reason;
			load_shelf(shelf, folder); // the quantity and the last use
		}
		ImGui::EndDisabled();
		if (injector && !a.remove.empty()) {
			ImGui::SameLine();
			if (ImGui::Button("Remove")) {
				C2Cob::remove(a);
				shelf.message = "Removed.";
			}
		}
		if (!shelf.message.empty()) {
			ImGui::TextWrapped("%s", shelf.message.c_str());
		}
	}
	ImGui::EndGroup();
	if (!shelf.error.empty()) {
		ImGui::TextWrapped("%s", shelf.error.c_str());
	}
}

} // namespace

std::vector<Kits::QuickItem> agent_items(const std::string& folder) {
	Shelf shelf;
	load_shelf(shelf, folder);
	std::vector<Kits::QuickItem> items;
	const uint32_t now = static_cast<uint32_t>(std::time(nullptr));
	for (const auto& a : shelf.agents) {
		Kits::QuickItem item;
		item.key = fmt::format("c2cob:{}#{}", a.file.string(), a.index);
		item.name = western(a.name);
		item.description = western(a.description);
		const auto why = C2Cob::unusable(a, now);
		if (!why.empty()) {
			item.description += " (" + why + ")";
		}
		item.remaining = a.quantity;
		items.push_back(std::move(item));
	}
	return items;
}

bool add_agent(const std::string& key, std::string& why) {
	if (key.rfind("c2cob:", 0) != 0 || key.find('#') == std::string::npos) {
		why = "Not an agent";
		return false;
	}
	const auto hash = key.rfind('#');
	const fs::path file = key.substr(6, hash - 6);
	const size_t index = static_cast<size_t>(std::stoul(key.substr(hash + 1)));
	try {
		for (const auto& a : C2Cob::read(file)) {
			if (a.index == index) {
				return C2Cob::inject(a, why);
			}
		}
	} catch (const std::exception& e) {
		why = e.what();
		return false;
	}
	why = "That agent isn't in its file any more";
	return false;
}

const std::vector<std::string>& mixture_names() {
	static std::vector<std::string> names;
	static uint64_t generation = ~0ull;
	if (generation != g_engine_context.generation()) {
		generation = g_engine_context.generation();
		names.clear();
		for (const auto& m : applet_lines("ChemMixtures")) {
			names.push_back(m.empty() ? std::string() : m[0]);
		}
	}
	return names;
}

void inject_mixture(Creature& c, size_t mixture, int dose) {
	const auto mixtures = applet_lines("ChemMixtures");
	if (mixture >= mixtures.size()) {
		return;
	}
	// the amount times the dose over 255 (12 fixture 11)
	const auto& m = mixtures[mixture];
	for (size_t i = 5; i + 1 < m.size(); i += 2) {
		C2Creatures::add_chemical(c, std::atoi(m[i].c_str()), std::atoi(m[i + 1].c_str()) * dose / 255);
	}
}

void draw_medicine_shelf(const std::string& folder) {
	static std::map<std::string, Shelf> shelves;
	if (UIStyle::classic()) {
		static const ShelfLayout DOCTOR{"Applet Data/Shelves.bmp", {69, 129, 185}, {48, 32, 32}, {266, 282, 282}};
		static const ShelfLayout APHRODISIACS{"Applet Data/aphroshelves.bmp", {84, 133, 180}, {40, 40, 40}, {280, 280, 280}};
		draw_classic_shelf(shelves[folder], "Applet Data/" + folder, folder.rfind("Aphrodisiacs", 0) == 0 ? APHRODISIACS : DOCTOR);
		return;
	}
	draw_shelf(shelves[folder], "Applet Data/" + folder, false);
}

// ---- the Injector's Compression page (C2-KIT-072) ----

namespace {

std::vector<uint8_t> read_whole(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		throw Exception("Error reading file " + path.filename().string());
	}
	return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool is_compressed_name(const std::string& lower) {
	return lower.ends_with(".cob.gz") || lower.ends_with(".zcob");
}

void draw_compression(Shelf& shelf) {
	static int chosen_plain = -1, chosen_packed = -1;
	static std::string status, report;
	static uint64_t generation = ~0ull;
	static std::vector<fs::path> plain, packed;
	const auto folder = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "Objects");
	if (generation != g_engine_context.generation()) {
		generation = g_engine_context.generation();
		plain.clear();
		packed.clear();
		std::error_code err;
		for (const auto& entry : fs::directory_iterator(folder, err)) {
			const auto lower = to_ascii_lowercase(entry.path().filename().string());
			if (lower.ends_with(".cob")) {
				plain.push_back(entry.path());
			} else if (is_compressed_name(lower)) {
				packed.push_back(entry.path());
			}
		}
		std::sort(plain.begin(), plain.end());
		std::sort(packed.begin(), packed.end());
		chosen_plain = chosen_packed = -1;
		report.clear();
	}
	const auto run = [&](const std::vector<fs::path>& files, bool to_compressed) {
		int done = 0;
		for (const auto& f : files) {
			try {
				status = C2Cob::convert_file(f, to_compressed);
				done++;
			} catch (const std::exception& e) {
				status = fmt::format("{}: {}", f.filename().string(), e.what());
			}
		}
		if (files.size() > 1) {
			status = fmt::format("{} of {} agents {}.{}", done, files.size(), to_compressed ? "compressed" : "uncompressed", done < static_cast<int>(files.size()) ? " Last problem: " + status : "");
		}
		generation = ~0ull;
		shelf.generation = ~0ull; // the Agents page reads the folder again
	};
	const ImVec2 list(220, 220);
	ImGui::BeginGroup();
	ImGui::TextUnformatted("Uncompressed");
	ImGui::BeginChild("plain", list, ImGuiChildFlags_Borders);
	for (size_t i = 0; i < plain.size(); ++i) {
		if (ImGui::Selectable(western(plain[i].filename().string()).c_str(), chosen_plain == static_cast<int>(i))) {
			chosen_plain = static_cast<int>(i);
			chosen_packed = -1;
			// what squeezing it would save, worked out without writing anything
			try {
				const auto bytes = read_whole(plain[i]);
				const auto squeezed = C2Cob::compress(bytes, true).size();
				const int saving = bytes.empty() ? 0 : static_cast<int>(100 - 100 * static_cast<double>(squeezed) / static_cast<double>(bytes.size()));
				report = fmt::format("File is: {}, Would be: {}. Savings of {}%", bytes.size(), squeezed, saving);
			} catch (const std::exception& e) {
				report = e.what();
			}
		}
	}
	ImGui::EndChild();
	ImGui::EndGroup();
	ImGui::SameLine();
	ImGui::BeginGroup();
	ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeightWithSpacing() + 30));
	const ImVec2 button(56, 0);
	ImGui::BeginDisabled(chosen_plain < 0);
	if (ImGui::Button("->", button)) {
		run({plain[static_cast<size_t>(chosen_plain)]}, true);
	}
	ImGui::SetItemTooltip("Compress the chosen agent");
	ImGui::EndDisabled();
	ImGui::BeginDisabled(chosen_packed < 0);
	if (ImGui::Button("<-", button)) {
		run({packed[static_cast<size_t>(chosen_packed)]}, false);
	}
	ImGui::SetItemTooltip("Uncompress the chosen agent");
	ImGui::EndDisabled();
	ImGui::BeginDisabled(plain.empty());
	if (ImGui::Button(">>>", button)) {
		run(plain, true);
	}
	ImGui::SetItemTooltip("Compress every agent");
	ImGui::EndDisabled();
	ImGui::BeginDisabled(packed.empty());
	if (ImGui::Button("<<<", button)) {
		run(packed, false);
	}
	ImGui::SetItemTooltip("Uncompress every agent");
	ImGui::EndDisabled();
	ImGui::EndGroup();
	ImGui::SameLine();
	ImGui::BeginGroup();
	ImGui::TextUnformatted("Compressed");
	ImGui::BeginChild("packed", list, ImGuiChildFlags_Borders);
	for (size_t i = 0; i < packed.size(); ++i) {
		if (ImGui::Selectable(western(packed[i].filename().string()).c_str(), chosen_packed == static_cast<int>(i))) {
			chosen_packed = static_cast<int>(i);
			chosen_plain = -1;
			report.clear();
		}
	}
	ImGui::EndChild();
	ImGui::EndGroup();
	if (!report.empty()) {
		ImGui::TextUnformatted(report.c_str());
	}
	ImGui::TextDisabled("%s", status.empty() ? "Choose an agent to compress or uncompress." : status.c_str());
}

} // namespace

void draw_injector() {
	static Shelf shelf;
	if (!ImGui::BeginTabBar("c2inject")) {
		return;
	}
	Kits::cover("Applet Data/Injector.bmp");
	if (Kits::page("Agents")) {
		draw_shelf(shelf, "Objects", true); // the Objects folder (C2-KIT-070)
		ImGui::EndTabItem();
	}
	if (Kits::page("Analysis")) {
		// what the chosen agent's scripts do, by their words (C2-KIT-071)
		if (shelf.selected < 0 || static_cast<size_t>(shelf.selected) >= shelf.agents.size()) {
			ImGui::TextDisabled("Choose an agent on the Agents page.");
		} else {
			const auto& a = shelf.agents[static_cast<size_t>(shelf.selected)];
			static const char* const EVENTS[13] = {"Deactivate", "Push (Activate 1)", "Pull (Activate 2)", "Hit", "Picked Up", "Dropped", "Collision", "Enter Scope", "Leave Scope", "Timer", "Pushed left", "Pushed right", "Eat"};
			ImGui::SeparatorText("General Information:");
			ImGui::TextUnformatted(a.file.filename().string().c_str());
			ImGui::TextUnformatted(a.install.empty() ? "No Installation script" : "Installation script");
			ImGui::TextUnformatted(a.remove.empty() ? "No Removal script" : "Removal script");
			ImGui::SeparatorText("Scripts:");
			std::set<int> chemicals;
			bool kills = false, fires = false;
			std::vector<std::string> all = a.event_scripts;
			all.push_back(a.install);
			all.push_back(a.remove);
			for (const auto& text : all) {
				std::istringstream words(text);
				std::vector<std::string> w;
				for (std::string x; std::getline(words, x, ',');) {
					std::istringstream parts(x);
					for (std::string y; parts >> y;) {
						w.push_back(to_ascii_lowercase(y));
					}
				}
				for (size_t i = 0; i < w.size(); ++i) {
					kills = kills || w[i] == "kill";
					fires = fires || w[i] == "fire" || w[i] == "trig";
					if (w[i] == "chem" && i + 1 < w.size() && std::isdigit(static_cast<unsigned char>(w[i + 1][0]))) {
						chemicals.insert(std::atoi(w[i + 1].c_str()));
					}
				}
			}
			for (const auto& text : a.event_scripts) {
				int f = 0, g = 0, sp = 0, e = 0;
				if (std::sscanf(text.c_str(), "scrp %d %d %d %d", &f, &g, &sp, &e) == 4) {
					ImGui::BulletText("<%d %d %d> %s", f, g, sp, e >= 0 && e <= 12 ? EVENTS[e] : fmt::format("Event {}", e).c_str());
				}
			}
			ImGui::SeparatorText("Chemicals Affected:");
			for (const int n : chemicals) {
				ImGui::BulletText("%s", Kits::chemical_name(static_cast<size_t>(n)).c_str());
			}
			ImGui::SeparatorText("Warnings:");
			if (kills) {
				ImGui::BulletText("%s", GameText::line(GameText::Original{42, 0xba562b6508b9544cull}, "Warning: its scripts remove other objects").c_str());
			}
			if (fires) {
				ImGui::BulletText("Fires creature neurons");
			}
		}
		ImGui::EndTabItem();
	}
	if (Kits::page("Compression")) {
		draw_compression(shelf);
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

} // namespace C2Kits

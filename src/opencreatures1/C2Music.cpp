#include "C2Music.h"

#include "C2World.h"
#include "EngineContext.h"
#include "PathManager.h"
#include "ViewportManager.h"
#include "fileformats/mngfile.h"
#include "fileformats/sfc/SFCFileV2.h"
#include "libmngmusic/MNGMusic.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <fmt/core.h>
#include <memory>
#include <string>

namespace C2Music {

namespace {

std::unique_ptr<MNGFile> s_file;
std::unique_ptr<MNGMusic> s_music;
std::string s_track;
std::array<int32_t, 4> s_settings{255, 255, 128, 1}; // the player starts at mood 1 (C2-SND-051)
std::chrono::steady_clock::time_point s_last_update;

} // namespace

void load() {
	s_track.clear();
	s_music.reset();
	s_file.reset();
	const auto path = g_engine_context.paths->find_path(PATH_TYPE_SOUND, "Music.mng");
	if (path.empty()) {
		fmt::print("WARN [C2Music] no Sounds/Music.mng\n");
		return;
	}
	try {
		s_file = std::make_unique<MNGFile>(path);
		s_music = std::make_unique<MNGMusic>();
	} catch (const std::exception& e) {
		// a script that doesn't load means no music, not no game (C2-SND-002)
		fmt::print("WARN [C2Music] couldn't load Music.mng: {}\n", e.what());
		s_music.reset();
		s_file.reset();
	}
}

void update() {
	const auto now = std::chrono::steady_clock::now();
	if (s_music && now - s_last_update >= std::chrono::milliseconds(100)) {
		s_last_update = now;
		s_music->update();
	}
}

void choose_track() {
	if (!s_music) {
		return;
	}
	const auto view = g_engine_context.viewport->get_main_camera_rect();
	const auto* room = C2World::room_at(view.x + view.width / 2.f, view.y + view.height / 2.f);
	// a room with no name keeps what's playing (C2-SND-053)
	if (!room || room->music.empty() || room->music == s_track) {
		return;
	}
	s_track = room->music;
	fmt::print("INFO [C2Music] {}\n", s_track);
	try {
		if (s_track == "Silence") {
			s_music->playSilence();
		} else {
			s_music->playTrack(s_file.get(), s_track);
		}
	} catch (const std::exception& e) {
		fmt::print("WARN [C2Music] couldn't play {}: {}\n", s_track, e.what());
	}
}

int32_t setting(int32_t which) {
	return which >= 0 && which < 4 ? s_settings[static_cast<size_t>(which)] : 0;
}

void set_setting(int32_t which, int32_t value) {
	if (which < 0 || which >= 4) {
		return;
	}
	s_settings[static_cast<size_t>(which)] = which == 3 ? value != 0 : std::clamp(value, 0, 255);
	if (!s_music) {
		return;
	}
	s_music->setVolume(static_cast<float>(s_settings[0]) / 255.f);
	s_music->setMood(static_cast<float>(s_settings[1]) / 255.f);
	s_music->setThreat(static_cast<float>(s_settings[2]) / 255.f);
}

} // namespace C2Music

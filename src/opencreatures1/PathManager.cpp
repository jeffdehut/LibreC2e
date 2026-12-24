#include "PathManager.h"

#include "BreedLibrary.h"
#include "C2Cob.h"

#include "common/Exception.h"
#include "common/case_insensitive_filesystem.h"
#include "common/io/FileWriter.h"
#include "common/wildcard_match.h"

namespace fs = std::filesystem;

PathManager::PathManager() {
}

void PathManager::set_main_directory(fs::path main_dir) {
	m_main_dir = main_dir;
}

static fs::path append_path_type(fs::path main_dir, PathType type) {
	switch (type) {
		case PATH_TYPE_MAIN:
			return main_dir;
		case PATH_TYPE_IMAGE:
			return main_dir / "Images";
		case PATH_TYPE_SOUND:
			return main_dir / "Sounds";
		case PATH_TYPE_GENETICS:
			return main_dir / "Genetics";
		case PATH_TYPE_BODY_DATA:
			return main_dir / "Body Data";
	}
}

fs::path PathManager::find_path(PathType type, const std::string& name) {
	if (m_main_dir.empty()) {
		throw Exception("PathManager main_dir is not set!");
	}
	// a library breed's body part ("a048@3f2a9c1e0b7d.spr") is in its own folder
	if (name.find('@') != std::string::npos) {
		if (auto path = BreedLibrary::find(type, name); !path.empty()) {
			return path;
		}
	}
	auto dirname = append_path_type(m_main_dir, type);
	std::error_code err;
	// ignore error, just return empty path
	auto found = case_insensitive_filesystem::canonical(dirname / name, err);
	if (found.empty() && (type == PATH_TYPE_IMAGE || type == PATH_TYPE_SOUND)) {
		// a sprite or sound an injected Creatures 2 agent brought (kept outside the game's folder)
		return C2Cob::find_dependency(type, name);
	}
	return found;
}

std::vector<fs::path> PathManager::find_path_wildcard(PathType type, const std::string& pattern) {
	if (m_main_dir.empty()) {
		throw Exception("PathManager main_dir is not set!");
	}
	auto dirname = append_path_type(m_main_dir, type);

	// assume pattern is a single filename, cannot have directory separators
	std::vector<fs::path> results;
	for (const auto& entry : case_insensitive_filesystem::directory_iterator(dirname)) {
		if (wildcard_match_ignore_case(pattern, entry.filename().string())) {
			results.push_back(entry.filename());
		}
	}

	return results;
}

FileWriter PathManager::create_file(PathType type, const std::string& name) {
	auto dirname = append_path_type(m_main_dir, type);
	return case_insensitive_filesystem::create_file(dirname / name);
}
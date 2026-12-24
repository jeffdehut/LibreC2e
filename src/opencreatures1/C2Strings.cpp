#include "C2Strings.h"

#include "EngineContext.h"
#include "PathManager.h"
#include "fileformats/peFile.h"

#include <exception>
#include <fmt/core.h>
#include <map>

namespace C2Strings {

namespace {

// Windows string resources come in blocks of 16, block n + 1 holding strings 16n to 16n + 15
std::string string_resource(uint32_t id) {
	static std::map<uint32_t, std::vector<std::string>> blocks;
	const uint32_t block = id / 16 + 1;
	auto it = blocks.find(block);
	if (it == blocks.end()) {
		std::vector<std::string> strings;
		try {
			const auto path = g_engine_context.paths->find_path(PATH_TYPE_MAIN, "creatures2.exe");
			if (!path.empty()) {
				peFile file(path);
				auto found = file.findResource(PE_RESOURCETYPE_STRING, PE_LANGUAGE_ENGLISH, PE_SUBLANG_ENGLISH_US, block);
				if (found) {
					strings = file.getResourceStrings(*found);
				}
			}
		} catch (const std::exception& e) {
			fmt::print("WARN [C2Strings] {}\n", e.what());
		}
		it = blocks.emplace(block, std::move(strings)).first;
	}
	return id % 16 < it->second.size() ? it->second[id % 16] : std::string();
}

} // namespace

std::string message(int32_t number) {
	return number > 0 ? string_resource(33012 + static_cast<uint32_t>(number)) : std::string();
}

} // namespace C2Strings

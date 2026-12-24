#pragma once

#include <filesystem>
#include <map>
#include <vector>
#include <string>

// Native kit settings live in the selected session profile, never in machine-wide
// registry keys. Loading a new profile replaces, rather than merges, its settings.
class KitPreferences {
public:
	void load(const std::filesystem::path& file);
	int get(const std::string& key, int fallback) const;
	void set(const std::string& key, int value);
	// every key starting with prefix, in key order; erase removes those keys
	std::vector<std::pair<std::string, int>> with_prefix(const std::string& prefix) const;
	void erase_prefix(const std::string& prefix);
private:
	void save();
	std::filesystem::path path;
	std::map<std::string, int> values;
};

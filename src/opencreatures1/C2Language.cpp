#include "C2Language.h"

#include "common/Ascii.h"
#include "common/Random.h"

#include <algorithm>
#include <vector>

namespace C2Language {

namespace {

const std::array<const char*, 82> WORDS = {"stay", "push", "pull", "stop", "come", "run", "get", "drop", "why", "rest", "left", "right", "eat", "hit", "", "",
	"me", "hand", "button", "nature", "plant", "egg", "food", "drink", "dispensor", "implement", "cliff edge", "detritus", "medicine", "toy", "weather", "badplant",
	"nest", "badbug", "bug", "badcritter", "critter", "seed", "leaf", "root", "flower", "fruit", "mover", "lift", "computer", "mediabox", "message", "leftright",
	"incubator", "teleporter", "", "machine", "Norn", "Grendel", "Ettin", "Shee", "pain", "sad", "hungry", "cold", "hot", "tired", "sleepy", "lonely", "crowded",
	"scared", "bored", "angry", "friendly", "hurt", "choking", "thirsty", "stressed", "yes", "no", "look", "what", "very", "really", "seriously", "intensely", "extremely"};

bool same(const std::string& a, const std::string& b) {
	return !a.empty() && to_ascii_lowercase(a) == to_ascii_lowercase(b);
}

// The baby-talk form of a new word: its first syllable, copied from the first letter and
// doubled if short (C2-LANG-021). C2-FIX-213: the original's copy skipped the first letter, so
// a fresh slot got nothing (and the phonetic form instead) and a replaced one got the old
// word's first letter in front of the new word's cut: "fhefhe" for "cheese" over "food".
std::string starter(const std::string& candidate, const std::string&) {
	if (candidate.empty()) {
		return candidate;
	}
	static const std::string VOWELS = "aeiouAEIOU";
	size_t cut = 0;
	while (cut < candidate.size() && VOWELS.find(candidate[cut]) == std::string::npos) {
		cut++;
	}
	while (cut < candidate.size() && VOWELS.find(candidate[cut]) != std::string::npos) {
		cut++;
	}
	const std::string syllable = candidate.substr(0, std::max<size_t>(cut, 1));
	return syllable.size() < 4 ? syllable + syllable : syllable;
}

} // namespace

const std::string& default_word(size_t slot) {
	static const std::vector<std::string> words(WORDS.begin(), WORDS.end());
	static const std::string none;
	return slot < words.size() ? words[slot] : none;
}

std::string phonetic(const std::string& word) {
	static const std::array<std::pair<const char*, const char*>, 18> CHANGES = {{{"ph", "f"}, {"ss", "s"}, {"sh", "th"}, {"s", "th"}, {"th", "d"}, {"j", "d"},
		{"r", "w"}, {"ion", "un"}, {"in", "im"}, {"nn", "n"}, {"rr", "r"}, {"ea", "ee"}, {"ai", "ay"}, {"v", "w"}, {"ck", "k"}, {"ng", "nk"}, {"oa", "ow"}, {"or", "aw"}}};
	for (const auto& [from, to] : CHANGES) {
		const auto at = word.find(from);
		if (at != std::string::npos) {
			auto changed = word;
			changed.replace(at, std::string(from).size(), to);
			return changed;
		}
	}
	return word;
}

bool learn(Word& w, const std::string& heard) {
	const int32_t before = w.confidence;
	if (same(heard, w.candidate)) {
		w.confidence = std::min(255, w.confidence + 60);
		if (w.confidence > 159) {
			w.spoken = w.candidate;
		} else if (w.confidence > 79) {
			w.spoken = phonetic(w.candidate);
		}
	} else {
		w.confidence = std::max(0, w.confidence - 45);
	}
	if (w.confidence == 0) {
		w.spoken = starter(heard, w.spoken);
		w.candidate = heard;
		w.confidence = 60;
	}
	return w.confidence != before;
}

int32_t find_word(const std::array<Word, SLOTS>& words, const std::string& heard) {
	for (size_t i = 0; i < words.size(); ++i) {
		if (same(heard, words[i].candidate) || same(heard, words[i].spoken)) {
			return static_cast<int32_t>(i);
		}
	}
	return -1;
}

void seed(std::array<Word, SLOTS>& words, int32_t genus) {
	using Four = std::array<const char*, 4>;
	struct Talk {
		Four a, b, c, d, e, f;
	};
	static const std::array<Talk, 3> TALK = {{
		{{"goo", "foo", "flib", "doo"}, {"dis", "dat", "bab", "daa"}, {"gaa", "oogh", "bibble", "boop"}, {"ba", "coo", "flub", "na"}, {"vre", "rly", "exmly", "i"}, {"em", "me", "eem", "bub"}},
		{{"grah", "beh", "urg", "urrh"}, {"narg", "buh", "arg", "bilp"}, {"graaaah", "bleh", "oogle", "narg"}, {"grish", "bih", "nug", "flabber"}, {"g", "bu", "n", "flr"}, {"grndl", "beh", "ung", "fig"}},
		{{"hoo", "foo", "flub", "doo"}, {"dus", "dut", "bub", "daa"}, {"gaa", "oogh", "bibble", "buup"}, {"du", "coo", "fleb", "nu"}, {"vre", "rle", "exmly", "u"}, {"er", "me", "eem", "etn"}},
	}};
	const auto& talk = TALK[static_cast<size_t>(std::clamp(genus - 1, 0, 2))];
	const auto fill = [&](size_t slot, const Four& choices) {
		words[slot].candidate = words[slot].spoken = choices[static_cast<size_t>(rand_int32(0, 3))];
		words[slot].confidence = rand_int32(30, 50);
	};
	for (size_t slot = 0; slot <= 81; ++slot) {
		if (slot == 77) {
			continue;
		}
		fill(slot, slot <= 15 ? talk.a : slot <= 55 ? talk.b : slot <= 72 ? talk.c : slot <= 76 ? talk.d : talk.e);
	}
	fill(SLOT_ME, talk.f);
}

void teach_all(std::array<Word, SLOTS>& words) {
	for (size_t slot = 0; slot < words.size(); ++slot) {
		words[slot].candidate = default_word(slot);
		words[slot].confidence = 255;
	}
}

std::string need_sentence(const std::array<Word, SLOTS>& words, const std::array<uint8_t, 17>& drives) {
	const auto strongest = static_cast<size_t>(std::max_element(drives.begin(), drives.end()) - drives.begin());
	const int32_t value = drives[strongest];
	const std::string& name = words[SLOT_ME].spoken;
	if (value < 64) {
		return name + " " + words[SLOT_YES].spoken;
	}
	std::string sentence = name + " ";
	static const std::array<size_t, 7> INTENSE = {1, 2, 7, 8, 9, 12, 15};
	if (value > 179 && std::find(INTENSE.begin(), INTENSE.end(), strongest) != INTENSE.end()) {
		sentence += words[static_cast<size_t>(rand_int32(77, 81))].spoken + " ";
	}
	sentence += words[56 + strongest].spoken;
	if (strongest == 2) {
		sentence += ", " + words[6].spoken + " " + words[22].spoken;
	} else if (strongest == 7) {
		sentence += ", " + words[4].spoken;
	} else if (strongest == 8 || strongest == 9) {
		sentence += ", " + words[5].spoken;
	} else if (strongest == 15) {
		sentence += ", " + words[6].spoken + " " + words[23].spoken;
	}
	return sentence;
}

std::vector<Sound> voiced(const Voice& voice, const std::string& text, uint32_t& length) {
	length = 0;
	std::string line = " ";
	for (const char ch : text) {
		const char c = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
		if (c >= 'a' && c <= 'z') {
			line += c;
		} else if (c == ' ' && line.back() != ' ') {
			line += ' ';
		}
	}
	if (line == " ") {
		return {};
	}
	if (line.back() != ' ') {
		line += ' ';
	}
	const auto number = [](char c) { return c == ' ' ? 26 : c - 'a'; };
	std::vector<Sound> sounds;
	for (size_t i = 1; i + 1 < line.size();) {
		const int32_t before = number(line[i - 1]), current = number(line[i]), after = number(line[i + 1]);
		const int32_t sum = before + current + after;
		const bool space = current == 26, first = before == 26, last = after == 26;
		const int32_t low = space ? 0 : first ? 4 : last ? 11 : 18;
		const int32_t high = space ? 3 : first ? 10 : last ? 17 : 31;
		const uint32_t allowed = voice.tables[0][before] & voice.tables[1][current] & voice.tables[2][after];
		std::vector<int32_t> candidates;
		for (int32_t slot = low; slot <= high; ++slot) {
			if (allowed & (1u << slot)) {
				candidates.push_back(slot);
			}
		}
		int32_t slot = 0;
		if (!candidates.empty()) {
			slot = candidates[static_cast<size_t>(sum) % candidates.size()];
		} else {
			slot = space ? sum % 4 : first ? 4 + sum % 7 : last ? 10 + sum % 7 : 18 + sum % 14;
		}
		const auto& syllable = voice.syllables[static_cast<size_t>(slot)];
		if (slot > 3 && !syllable.name.empty() && syllable.name[0] != 0) {
			sounds.push_back({syllable.name, length});
		}
		length += syllable.length;
		const bool letters = i + 2 < line.size() && !space && !last && line[i + 2] != ' ';
		i += letters ? 2 : 1;
	}
	return sounds;
}

} // namespace C2Language

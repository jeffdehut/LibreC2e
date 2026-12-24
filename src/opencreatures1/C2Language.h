#pragma once

#include <vector>

#include <array>
#include <stdint.h>
#include <string>

// Creatures 2 words (Clean Specs/Creatures 2/17-LANGUAGE-AND-SOCIAL.md): what one creature
// knows of one word slot, and the rule every lesson goes through. No engine state.
namespace C2Language {

constexpr size_t SLOTS = 86;
constexpr size_t SLOT_ME = 16, SLOT_YES = 73, SLOT_NO = 74, SLOT_LOOK = 75, SLOT_WHAT = 76, SLOT_WHY = 8, SLOT_REST = 9;

struct Word {
	std::string candidate, spoken;
	int32_t confidence = 0;
};

// The game's word list: slot n's word, empty for those with none (C2-LANG-002)
const std::string& default_word(size_t slot);

// The candidate with the first matching sound change applied (C2-LANG-021)
std::string phonetic(const std::string& word);
// The confidence rule (C2-LANG-020). Returns whether the confidence changed.
bool learn(Word&, const std::string& heard);
// The slot a word is in, by candidate then spoken form, or -1 (C2-LANG-013)
int32_t find_word(const std::array<Word, SLOTS>&, const std::string& heard);
// A newborn's baby talk, by genus 1 Norn, 2 Grendel, 3 Ettin (C2-EGG-041)
void seed(std::array<Word, SLOTS>&, int32_t genus);
// Everything from the word list at full confidence, spoken forms untouched (C2-LANG-044)
void teach_all(std::array<Word, SLOTS>&);
// `sayn`: the sentence for the strongest drive (C2-LANG-030)
std::string need_sentence(const std::array<Word, SLOTS>&, const std::array<uint8_t, 17>& drives);

// A voice file: 32 syllables, then three tables of 27 entries (C2-LANG-035)
struct Syllable {
	std::string name;
	uint32_t length = 0;
};
struct Voice {
	std::array<Syllable, 32> syllables;
	std::array<std::array<uint32_t, 27>, 3> tables{}; // for the letter before, the letter, the letter after
};
struct Sound {
	std::string name;
	uint32_t at = 0;
};
// The sounds of a text, each at its tick from the start, and the voice's whole length
std::vector<Sound> voiced(const Voice&, const std::string& text, uint32_t& length);

} // namespace C2Language

#pragma once

#include <stdint.h>
#include <string>

// Text from the game's string table, read from the player's own creatures2.exe.
namespace C2Strings {

// A message panel's string (`new: cbub`, counting from 1): the program's strings from 33,013
// (C2-IMP-010). Empty if there's no such string.
std::string message(int32_t number);

} // namespace C2Strings

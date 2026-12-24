// Adapted from h4rm0n1c/LibreCreatures (GNU GPL version 3).
// src/kits/c1kitlib/include/c1kit/cob.hpp, at v1.3 (a57a1df); first adapted at 907b864.
// See NOTICE.md and LICENSE.
#pragma once
#include <cstdint>
#include <string>
namespace openc1::librecreatures {
struct Classifier { int family, genus, species; };
struct InstalledScript { Classifier classifier; int event; };
// Where the game files a script: `scrp` and `scrx` build one key, family << 24 | genus << 16 |
// species << 8 | event, from the full numbers, so a number above 255 spills into the field
// before it: 2 6 283 1 is the script of 2 7 27 1 (LibreCreatures our-bugs L85).
inline InstalledScript filed_script(std::uint32_t family, std::uint32_t genus, std::uint32_t species, std::uint32_t event) {
    const std::uint32_t key = family << 24 | genus << 16 | species << 8 | event;
    InstalledScript filed;
    filed.classifier = {static_cast<int>(key >> 24), static_cast<int>(key >> 16 & 0xffu), static_cast<int>(key >> 8 & 0xffu)};
    filed.event = static_cast<int>(key & 0xffu);
    return filed;
}

// A `scrp`/`scrx` header as the game itself reads it: four numbers, each starting at the
// character after the previous one's separator, so an extra space is read as a digit (' ' - '0'
// is -16). The 1996 Coconuts COB has `scrp 2 13 10  5`, which the game reads as event -155 and,
// with the key above, files under 255 255 255 101. False when the script is not such a header
// or a number is a variable.
inline bool original_script_classifier(const std::string& script, InstalledScript& out) {
    if (script.size() < 5 || (script.compare(0, 4, "scrp") != 0 && script.compare(0, 4, "scrx") != 0)) {
        return false;
    }
    std::size_t at = 5;  // the command's four characters and its separator
    std::uint32_t values[4] = {};
    for (std::uint32_t& value : values) {
        if (at >= script.size() || script[at] >= ':') return false;  // a variable
        std::uint32_t number = 0;
        if (script[at] == '-') {
            ++at;
            if (at < script.size()) number = 0u - static_cast<std::uint32_t>(script[at++] - '0');
            while (at < script.size()) {
                const char digit = script[at++];
                if (digit < '0') break;
                number = number * 10u - static_cast<std::uint32_t>(digit - '0');
            }
        } else {
            number = static_cast<std::uint32_t>(script[at++] - '0');
            while (at < script.size()) {
                const char digit = script[at++];
                if (digit < '0') break;
                number = number * 10u + static_cast<std::uint32_t>(digit - '0');
            }
        }
        value = number;
    }
    out = filed_script(values[0], values[1], values[2], values[3]);
    return true;
}
}

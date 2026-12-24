#pragma once

#include <string>

namespace C2Chemistry {
struct Organ;
}

// An organ's name as the Creatures 2 kits show it (Clean Specs/Creatures 2/11-ORGANS.md C2-ORGAN-028)
namespace C2Organs {

// By what the organ does, with the two pancreas names given by function, the storing organ being
// Pancreas Beta (C2-FIX-181), and the Uterus recognised by its fetus reactions (C2-FIX-182).
// Empty if it matches none.
std::string name(const C2Chemistry::Organ&);

} // namespace C2Organs

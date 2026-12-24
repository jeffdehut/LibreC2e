#pragma once

#include <string>

// Corrections to the scripts of a Creatures 2 world and of the agents injected into it
// (Clean Specs/Creatures 2/29-OHSS-AND-FIX-PLAN.md section 14). Each is a small, targeted edit
// of a script's text made by our engine when a world loads, when a rule is switched on, or when
// an agent is injected; a script that isn't the expected text is left as it is. Nothing of the
// original's files is kept or shipped.
namespace C2ScriptFixes {

// The corrected form of one event script, or the text itself when no correction applies (or the
// rule that makes it is off).
std::string patch(int family, int genus, int species, int event, const std::string& text);

// The corrected form of an agent's install script
std::string patch_install(const std::string& text);

// Corrects the loaded world's whole script table and its objects (stopped bees, old fungi).
// Safe to run again.
void apply_world();

} // namespace C2ScriptFixes

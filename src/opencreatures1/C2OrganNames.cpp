#include "C2OrganNames.h"

#include "C2Chemistry.h"

#include <functional>
#include <vector>

namespace C2Organs {

std::string name(const C2Chemistry::Organ& organ) {
	struct Kind {
		const char* name;
		std::function<bool(const C2Chemistry::Reaction&)> reaction;
		std::function<bool(const C2Chemistry::Emitter&)> emitter;
		std::function<bool(const C2Chemistry::Receptor&)> receptor;
	};
	using R = const C2Chemistry::Reaction&;
	const auto uses = [](R r, int lo, int hi) { return (r.a >= lo && r.a <= hi && r.quantity_a) || (r.b >= lo && r.b <= hi && r.quantity_b); };
	const auto makes = [](R r, int lo, int hi) { return (r.c >= lo && r.c <= hi && r.quantity_c) || (r.d >= lo && r.d <= hi && r.quantity_d); };
	const auto converts = [&](R r, int from, int to) { return uses(r, from, from) && makes(r, to, to); };
	using E = const C2Chemistry::Emitter&;
	const std::vector<Kind> kinds = {
		{"Drives Support", [&](R r) { return uses(r, 18, 34) && makes(r, 1, 17); }, nullptr, nullptr},
		{"Concept Support", nullptr, [](E e) { return e.chemical == 55; }, nullptr},
		{"Decision Support", nullptr, [](E e) { return e.chemical == 56 || e.chemical == 59; }, nullptr},
		{"Regulator Support", nullptr, [](E e) { return e.chemical == 104 || e.chemical == 112; }, nullptr},
		{"Biological Clock", nullptr, nullptr, [](const C2Chemistry::Receptor& r) { return r.chemical == 76; }},
		{"Environmental Interface", [&](R r) { return converts(r, 117, 44); }, nullptr, nullptr},
		{"Muscle", [&](R r) { return converts(r, 99, 100); }, nullptr, nullptr},
		{"Heart", [&](R r) { return converts(r, 100, 99); }, nullptr, nullptr},
		{"Lung", [&](R r) { return converts(r, 96, 95); }, nullptr, nullptr},
		{"Liver", [&](R r) { return converts(r, 113, 152); }, nullptr, nullptr},
		// C2-FIX-181: the program names these two the wrong way round; named by what they do, the
		// organ that stores Triglyceride as Adipose Tissue is the beta cells (insulin)
		{"Pancreas Beta", [&](R r) { return converts(r, 78, 75); }, nullptr, nullptr},
		{"Pancreas Alpha", [&](R r) { return converts(r, 75, 78); }, nullptr, nullptr},
		{"Stomach", [&](R r) { return converts(r, 73, 70); }, nullptr, nullptr},
		{"Kidney", [&](R r) { return converts(r, 92, 4); }, nullptr, nullptr},
		{"Bones", [&](R r) { return converts(r, 14, 156); }, nullptr, nullptr},
		{"Spleen", [&](R r) { return uses(r, 248, 255) && makes(r, 240, 247); }, nullptr, nullptr},
		{"Skin", [&](R r) { return converts(r, 172, 4); }, nullptr, nullptr},
		{"Gonads", [&](R r) { return converts(r, 113, 113); }, nullptr, nullptr},
		// C2-FIX-182: the original's rule for this can never match; the fetus reactions use 107
		{"Uterus", [&](R r) { return uses(r, 107, 107); }, nullptr, nullptr},
	};
	// by its reactions in file order, then its emitters, then its receptors (C2-ORGAN-028)
	for (const auto& r : organ.reactions) {
		for (const auto& k : kinds) {
			if (k.reaction && k.reaction(r)) {
				return k.name;
			}
		}
	}
	for (const auto& e : organ.emitters) {
		for (const auto& k : kinds) {
			if (k.emitter && k.emitter(e)) {
				return k.name;
			}
		}
	}
	for (const auto& r : organ.receptors) {
		for (const auto& k : kinds) {
			if (k.receptor && k.receptor(r)) {
				return k.name;
			}
		}
	}
	return {};
}

} // namespace C2Organs

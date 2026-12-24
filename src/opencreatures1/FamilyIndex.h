#pragma once
#include "Family.h"
#include <algorithm>
#include <map>
#include <set>
#include <vector>

// Rebuilt only when names or parentage change, shared by the tree and recording UI.
struct FamilyIndex {
    std::map<std::string, std::vector<std::string>> children;
    std::map<std::string, int> depths;
    std::set<std::string> names;
    void rebuild(const std::map<std::string, Family::Member>& members) {
        children.clear(); depths.clear(); names.clear();
        std::map<std::string, int> incoming;
        std::vector<std::string> ready;
        for (const auto& [key, m] : members) {
            names.insert(m.name); depths[key] = 0;
            for (const auto* parent : {&m.mother, &m.father}) {
                if (parent == &m.father && m.father == m.mother) continue;
                if (members.count(*parent)) { children[*parent].push_back(key); ++incoming[key]; }
            }
        }
        for (const auto& [key, m] : members) if (!incoming[key]) ready.push_back(key);
        for (size_t i = 0; i < ready.size(); ++i) {
            const auto key = ready[i];
            for (const auto& child : children[key]) {
                depths[child] = std::max(depths[child], depths[key] + 1);
                if (--incoming[child] == 0) ready.push_back(child);
            }
        }
        // Cyclic/corrupt ancestry stays bounded instead of recursing indefinitely.
    }
};

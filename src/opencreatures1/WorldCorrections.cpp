#include "WorldCorrections.h"
#include "EngineContext.h"
#include "Scriptorium.h"
#include "MacroManager.h"
#include "objects/ObjectManager.h"
#include "objects/SimpleObject.h"
#include "../../third_party/librecreatures/C1WorldScriptFixes.h"
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace openc1::librecreatures;

bool is(const Object& obj, uint8_t family, uint8_t genus, uint8_t species) {
    return obj.family == family && obj.genus == genus && obj.species == species;
}

// the timer the stock Lay Egg script (4 0 0 65) gives a new egg
constexpr int32_t LAID_EGG_TIMER = 900;

bool matches(const std::string& text, uint32_t length, uint64_t hash) {
    return text.size() == length && script_fingerprint(text) == hash;
}

// the corrected script, rebuilt from the world's own original scripts
std::optional<std::string> rebuild(const StockScriptFix& fix, const std::vector<std::string>& current) {
    std::string out;
    for (size_t i = 0; i < fix.piece_count; ++i) {
        const auto& piece = fix.pieces[i];
        if (piece.source < 0) {
            out += piece.text;
            continue;
        }
        const auto& from = current[static_cast<size_t>(piece.source)];
        const auto& source_fix = kStockScriptFixes[piece.source];
        if (!matches(from, source_fix.stock_length, source_fix.stock_hash) || piece.offset + piece.length > from.size()) {
            return std::nullopt;
        }
        out.append(from, piece.offset, piece.length);
    }
    if (!matches(out, fix.fixed_length, fix.fixed_hash)) {
        return std::nullopt;
    }
    return out;
}
} // namespace

void apply_world_corrections() {
    // the world's scripts as they are now, one per fix
    std::vector<std::string> current;
    for (const auto& fix : kStockScriptFixes) {
        current.push_back(g_engine_context.scriptorium->get(fix.family, fix.genus, fix.species, fix.event));
    }
    auto is_stock = [&](size_t i) { return matches(current[i], kStockScriptFixes[i].stock_length, kStockScriptFixes[i].stock_hash); };
    auto is_fixed = [&](size_t i) { return matches(current[i], kStockScriptFixes[i].fixed_length, kStockScriptFixes[i].fixed_hash); };
    // The boat's activation and timer scripts form one change. Preserve all three
    // when a world author customized any one of them.
    bool boat_compatible = true;
    for (size_t i = 0; i < std::size(kStockScriptFixes); ++i) {
        if (kStockScriptFixes[i].family == 3) {
            boat_compatible &= is_stock(i) || is_fixed(i);
        }
    }
    // The drum (2 9 2, row 71) is saved active and its script never cleared that; a spinning
    // top (2 13 1, row 108) may have been saved stuck spinning. Once the script is corrected
    // (now, or in an earlier session) the object's active state is cleared too.
    bool drum_fixed = false, top_fixed = false;
    std::vector<std::optional<std::string>> replacements(std::size(kStockScriptFixes));
    for (size_t i = 0; i < std::size(kStockScriptFixes); ++i) {
        const auto& fix = kStockScriptFixes[i];
        if (fix.family == 3 && !boat_compatible) continue;
        if (is_stock(i)) {
            replacements[i] = rebuild(fix, current);
        }
        const bool corrected = is_fixed(i) || (is_stock(i) && replacements[i]);
        if (fix.family == 2 && fix.genus == 9 && fix.species == 2 && corrected) drum_fixed = true;
        if (fix.family == 2 && fix.genus == 13 && fix.species == 1 && corrected) top_fixed = true;
    }
    // replaced only once every new script is built, since they're built from the old ones
    for (size_t i = 0; i < std::size(kStockScriptFixes); ++i) {
        if (const auto& text = replacements[i]) {
            const auto& fix = kStockScriptFixes[i];
            g_engine_context.scriptorium->remove(fix.family, fix.genus, fix.species, fix.event);
            g_engine_context.scriptorium->add(fix.family, fix.genus, fix.species, fix.event, *text);
        }
    }
    for (auto* obj : *g_engine_context.objects) {
        if (is(*obj, 2, 8, 15)) obj->attr |= ATTR_INVISIBLE;
        if (drum_fixed && is(*obj, 2, 9, 2)) obj->actv = ACTV_INACTIVE;
        if (top_fixed && is(*obj, 2, 13, 1)) obj->actv = ACTV_INACTIVE;
        // Row 97: a lemon whose drop would put it back on plane 0 lands on the dropped plane
        // instead; a lemon on the tree keeps drawing where it is until it is first let go of.
        if (auto* lemon = obj->as_simple_object(); lemon && is(*obj, 2, 6, 4) && lemon->z_order == 0) {
            lemon->z_order = DROPPED_LEMON_PLANE;
        }
        // Row 98: an egg (2 5 2) that the stock Lay Egg script left without its timer never
        // grows or hatches. Every script of the egg ends by setting the timer, so an egg still
        // on its first picture, never picked up (obv2 0), with no timer and no script running
        // can only be one of those. It gets the timer that script gives a new egg.
        if (is(*obj, 2, 5, 2) && obj->tick_value == 0 && obj->timer_countdown == 0 && obj->obv2 == 0 &&
            !g_engine_context.macros->has_macro_owned_by(obj->uid)) {
            if (const auto* part = obj->get_part(0); part && part->pose() == 0) {
                obj->tick_value = obj->timer_countdown = LAID_EGG_TIMER;
            }
        }
    }
}

void return_lemon_to_tree_plane(SimpleObject& lemon) {
    if (lemon.family == 2 && lemon.genus == 6 && lemon.species == 4 && lemon.part.z_order() == DROPPED_LEMON_PLANE) {
        lemon.part.set_z_order(0);
    }
}

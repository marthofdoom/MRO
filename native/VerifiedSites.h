#pragma once

// Every engine address MRO hooks, one row per fact, per EXACT game build:
// 1.5.97.0, 1.6.1170.0, 1.6.1179.0 (GOG) and 1.7.104.0. These rows are the only
// address constants in the plugin. Each was derived from our own disassembly of
// that build's executable; tools/verify_sites.py re-proves all 24 of them against
// the executables and id tables. Run it after any edit here.
//
// Two rows per hook:
//   <Hook>.site    the function holding the hooked call. The byte window is the
//                  14 bytes before the call plus its E8 opcode. The rel32 after
//                  it is left out on purpose: other plugins rewrite it.
//   <Hook>.callee  the function that call reaches in the unmodified game. No byte
//                  check: other plugins hook its entry.
//
// Id 0 means the id table built into this DLL for 1.7.104 has no such id. It must
// be 0 there: a non-zero id the table lacks fails its row and refuses the hook.
//
// A game build without a table, or a row that fails, refuses the hook with a log
// line. Never put another build's value in a row.

#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "REL/SelfCheck.h"

namespace Sites {

inline constexpr REL::SelfCheck::Row kRows_1_5_97[] = {
    { 37673, 0x628C20, 0x3B2, 15, { 0x08, 0x45, 0x84, 0xED, 0x75, 0x29, 0x48, 0x8D, 0x54, 0x24, 0x40, 0x48, 0x8B, 0xCF, 0xE8 }, "WeaponHit.site" },
    { 37633, 0x626400, 0x0, 0, {}, "WeaponHit.callee" },
    { 33742, 0x553750, 0x1DA, 15, { 0x07, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, 0x90, 0x48, 0x8B, 0xD7, 0x49, 0x8B, 0xCE, 0xE8 }, "MagicApply.site" },
    { 33763, 0x554700, 0x0, 0, {}, "MagicApply.callee" },
    { 39413, 0x6A2540, 0x17, 15, { 0xC6, 0x44, 0x24, 0x30, 0x00, 0xC6, 0x44, 0x24, 0x28, 0x01, 0x89, 0x44, 0x24, 0x20, 0xE8 }, "SkillXP.site" },
    { 40554, 0x6E61D0, 0x0, 0, {}, "SkillXP.callee" },
};

inline constexpr REL::SelfCheck::Row kRows_1_6_1170[] = {
    { 38627, 0x6BA870, 0x49A, 15, { 0x01, 0x00, 0x00, 0x00, 0x75, 0x29, 0x48, 0x8D, 0x54, 0x24, 0x50, 0x48, 0x8B, 0xCF, 0xE8 }, "WeaponHit.site" },
    { 38586, 0x6B7BC0, 0x0, 0, {}, "WeaponHit.callee" },
    { 34526, 0x5C3250, 0x1FD, 15, { 0x07, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, 0x90, 0x48, 0x8B, 0xD7, 0x49, 0x8B, 0xCE, 0xE8 }, "MagicApply.site" },
    { 34547, 0x5C4580, 0x0, 0, {}, "MagicApply.callee" },
    { 40488, 0x736E20, 0x17, 15, { 0xC6, 0x44, 0x24, 0x30, 0x00, 0xC6, 0x44, 0x24, 0x28, 0x01, 0x89, 0x44, 0x24, 0x20, 0xE8 }, "SkillXP.site" },
    { 41561, 0x77AE60, 0x0, 0, {}, "SkillXP.callee" },
};

// GOG. Same ids as 1.6.1170, moved addresses.
inline constexpr REL::SelfCheck::Row kRows_1_6_1179[] = {
    { 38627, 0x6BCAA0, 0x49A, 15, { 0x01, 0x00, 0x00, 0x00, 0x75, 0x29, 0x48, 0x8D, 0x54, 0x24, 0x50, 0x48, 0x8B, 0xCF, 0xE8 }, "WeaponHit.site" },
    { 38586, 0x6B9DF0, 0x0, 0, {}, "WeaponHit.callee" },
    { 34526, 0x5C56D0, 0x1FD, 15, { 0x07, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, 0x90, 0x48, 0x8B, 0xD7, 0x49, 0x8B, 0xCE, 0xE8 }, "MagicApply.site" },
    { 34547, 0x5C6A00, 0x0, 0, {}, "MagicApply.callee" },
    { 40488, 0x739050, 0x17, 15, { 0xC6, 0x44, 0x24, 0x30, 0x00, 0xC6, 0x44, 0x24, 0x28, 0x01, 0x89, 0x44, 0x24, 0x20, 0xE8 }, "SkillXP.site" },
    { 41561, 0x77D090, 0x0, 0, {}, "SkillXP.callee" },
};

inline constexpr REL::SelfCheck::Row kRows_1_7_104[] = {
    { 0, 0x6CD2F0, 0x49A, 15, { 0x01, 0x00, 0x00, 0x00, 0x75, 0x29, 0x48, 0x8D, 0x54, 0x24, 0x50, 0x48, 0x8B, 0xCF, 0xE8 }, "WeaponHit.site" },
    { 0, 0x6CA640, 0x0, 0, {}, "WeaponHit.callee" },
    { 0, 0x5D1DA0, 0x1FD, 15, { 0x07, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, 0x90, 0x48, 0x8B, 0xD7, 0x49, 0x8B, 0xCE, 0xE8 }, "MagicApply.site" },
    { 0, 0x5D30D0, 0x0, 0, {}, "MagicApply.callee" },
    { 40488, 0x7499E0, 0x17, 15, { 0xC6, 0x44, 0x24, 0x30, 0x00, 0xC6, 0x44, 0x24, 0x28, 0x01, 0x89, 0x44, 0x24, 0x20, 0xE8 }, "SkillXP.site" },
    { 0, 0x78DCB0, 0x0, 0, {}, "SkillXP.callee" },
};

inline constexpr REL::SelfCheck::Table kTables[] = {
    { SKSE::RUNTIME_SSE_1_5_97, kRows_1_5_97, std::size(kRows_1_5_97) },
    { SKSE::RUNTIME_SSE_1_6_1170, kRows_1_6_1170, std::size(kRows_1_6_1170) },
    { SKSE::RUNTIME_SSE_1_6_1179, kRows_1_6_1179, std::size(kRows_1_6_1179) },
    { SKSE::RUNTIME_SSE_1_7_104, kRows_1_7_104, std::size(kRows_1_7_104) },
};

inline constexpr const char* kSupported = "1.5.97.0, 1.6.1170.0, 1.6.1179.0, 1.7.104.0";

// The check runs once, on the first call. Call only after SKSE::Init. It never
// stops the game: SelfCheck looks ids up with the non-fatal try_id2offset.
inline const REL::SelfCheck::Result& Result() {
    static const REL::SelfCheck::Result result = REL::SelfCheck::Run(kTables);
    return result;
}

// Startup lines: which build this is, and how many rows held.
inline void LogRuntime() {
    const auto& r = Result();
    const auto version = r.GameVersion().string(".");
    if (!r.Covered()) {
        spdlog::error("[runtime] {} not supported by this build (supported: {})", version, kSupported);
        spdlog::error("[selfcheck] game {} has no verified table, every hook is REFUSED", version);
        return;
    }
    if (const auto revision = REL::IDDatabase::get().MitTableRevision(); revision != 0) {
        spdlog::info("[runtime] {} supported by this build; ids from the built-in table, revision {}", version, revision);
    } else {
        spdlog::info("[runtime] {} supported by this build; ids from the Address Library", version);
    }
    for (const auto& f : r.Failures()) {
        spdlog::error("[selfcheck] REFUSED {}: {}", f.row->label, f.reason);
    }
    spdlog::log(r.Failures().empty() ? spdlog::level::info : spdlog::level::err,
                "[selfcheck] {}/{} verified", r.Passed(), r.Checked());
}

struct Hook {
    std::uintptr_t site;      // the E8 opcode of the call to replace
    std::uintptr_t original;  // where that call goes in the unmodified game
    std::uintptr_t current;   // where it goes now (another plugin may have moved it)
};

// The one way to get a hook address. nullopt (already logged) means do not install.
inline std::optional<Hook> Resolve(std::string_view a_hook) {
    const auto& r = Result();
    if (!r.Covered()) {
        spdlog::error("game {} has no verified table (supported: {}), {} hook REFUSED",
                      r.GameVersion().string("."), kSupported, a_hook);
        return std::nullopt;
    }

    const std::string siteLabel = std::string(a_hook) + ".site";
    const std::string calleeLabel = std::string(a_hook) + ".callee";
    for (const auto& label : { siteLabel, calleeLabel }) {
        if (!r.IsVerifiedLabel(label)) {
            spdlog::error("{} failed the self-check on game {}, {} hook REFUSED",
                          label, r.GameVersion().string("."), a_hook);
            return std::nullopt;
        }
    }

    const REL::SelfCheck::Row* site = nullptr;
    const REL::SelfCheck::Row* callee = nullptr;
    for (const auto& table : kTables) {
        if (table.version != REL::Module::get().version()) {
            continue;
        }
        for (std::size_t i = 0; i < table.count; ++i) {
            const auto& row = table.rows[i];
            if (siteLabel == row.label) {
                site = &row;
            } else if (calleeLabel == row.label) {
                callee = &row;
            }
        }
    }
    if (!site || !callee) {  // cannot happen once both labels are verified
        return std::nullopt;
    }

    const auto base = REL::Module::get().base();
    Hook hook{};
    hook.site = base + site->rva + site->bytesOffset + site->bytesLen - 1;
    hook.original = base + callee->rva;
    std::int32_t rel = 0;
    std::memcpy(&rel, reinterpret_cast<const void*>(hook.site + 1), sizeof(rel));
    hook.current = hook.site + 5 + rel;
    return hook;
}

}  // namespace Sites

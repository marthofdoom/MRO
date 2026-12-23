// MRO native plugin.
// M2 (INI-gated, default ON): physical DR curve past the engine armor
// cap for the player and teammates, computed per hit — replaces the
// Papyrus perk ladder (which stands down via the MRO_G_NativeDR global).
//
// Hook style rules (docs/NATIVE_REWRITE_PLAN.md): no instruction caves, only
// call-site thunks. Every hook address comes from VerifiedSites.h, which holds
// a verified table per exact game build. A build without a table, or a site
// that fails its startup check, gets no hook and a log line saying so.

#include <spdlog/sinks/basic_file_sink.h>

#include <fstream>
#include <filesystem>
#include <unordered_set>

#include "VerifiedSites.h"

namespace {

constexpr const char* kPluginVersion = "1.1.0";

// MRO.esp bridge globals (ESL-local FormIDs)
constexpr std::uint32_t kFidLAFrac = 0x818;
constexpr std::uint32_t kFidHAFrac = 0x819;
constexpr std::uint32_t kFidNativeDR = 0x81A;
constexpr std::uint32_t kFidDR99Armor = 0x813;
constexpr std::uint32_t kFidAbsorbMax = 0x812;      // resist at which absorb = 100% (default 200)
constexpr std::uint32_t kFidNativeAbsorb = 0x81B;   // DLL->Papyrus: 1 when absorb hook is live
constexpr std::uint32_t kFidNativeWeaponXP = 0x81C; // DLL->Papyrus: 1 when weapon-XP measuring is live
constexpr std::uint32_t kFidPendOH = 0x81D;         // DLL->Papyrus: banked credited 1H damage
constexpr std::uint32_t kFidPendTH = 0x81E;         // DLL->Papyrus: banked credited 2H damage
constexpr std::uint32_t kFidPendMK = 0x81F;         // DLL->Papyrus: banked credited Archery damage
constexpr std::uint32_t kFidNativeArmorXP = 0x847;  // DLL->Papyrus: 1 when armor-XP measuring is live
constexpr std::uint32_t kFidPendArmor = 0x848;      // DLL->Papyrus: banked normalized armor hits-taken
constexpr std::uint32_t kFidEffAR = 0x849;          // DLL->Papyrus: player's EARNED armor rating (cast-spell AR itemized out)
constexpr std::uint32_t kFidEffDR = 0x84A;          // DLL->Papyrus: player's effective physical DR % (native ladder truth)
constexpr std::uint32_t kFidArmorCapEna = 0x805;    // MRO_F_ArmorCap: MCM toggle for past-cap DR
constexpr std::uint32_t kFidAbsorbEna = 0x806;      // MRO_F_Absorb: MCM toggle for elemental absorb
constexpr std::uint32_t kFidDRStatusMgef = 0x84B;   // display-only MGEF: Active Effects row for physical DR
constexpr std::uint32_t kFidCapturedSkills = 0x84D; // DLL->Papyrus: bitmask of craft/speech skills that delivered
                                                    // captured engine XP this session (1=SM 2=AC 4=EN 8=SP);
                                                    // Papyrus session credit stands down for flagged skills
constexpr std::uint32_t kFidAbsorbMgef = 0x800;     // absorb MGEF: magnitude shows strongest-element absorb %

// Mastery XP is now applied natively (v0.9.11): the DLL reads the same knobs the
// MCM writes and owns the curve + level-ups for weapon/armor skills, so the
// 30s Papyrus drain tick is retired. Config + per-skill state globals:
constexpr std::uint32_t kFidMasteryEna = 0x80C;    // MRO_MasteryEnabled (1/0)
constexpr std::uint32_t kFidMasteryGnt = 0x80D;    // MRO_MasteryBaseGrant (global speed mult)
constexpr std::uint32_t kFidMasteryCap = 0x80E;    // MRO_MasteryCap (max mastery level)
constexpr std::uint32_t kFidMLBase = 0x850;        // mastery LEVEL, +idx (0..4 native)
constexpr std::uint32_t kFidMRBase = 0x860;        // mastery progress RATIO 0-1, +idx
constexpr std::uint32_t kFidXpmBase = 0x870;       // per-skill XP-speed mult, +idx

// Mod-event names (DLL<->Papyrus). Kept in sync with MRO_StartupQuest.psc.
constexpr const char* kEvtLevelUp = "MRO_MasteryLevelUp";     // DLL->Papyrus: skill idx leveled
constexpr const char* kEvtGameLoaded = "MRO_GameLoaded";      // DLL->Papyrus: reconcile bonuses
constexpr const char* kEvtBanner = "MRO_MasteryBanner";       // Papyrus->DLL: show skill-up banner + chime
                                                              // strArg = display name, numArg = idx*1000 + level
constexpr const char* kEvtPlayerCast = "MRO_PlayerSpellCast"; // DLL->Papyrus: player cast a spell (sender = the spell)

bool g_drHookWanted = true;     // default ON; MRO.ini bPhysicalDRHook=0 forces off
bool g_drHookLive = false;      // site verified + thunk installed
bool g_absorbHookWanted = true; // default ON; MRO.ini bAbsorbHook=0 forces off
bool g_absorbHookLive = false;

RE::TESGlobal* g_laFrac = nullptr;
RE::TESGlobal* g_haFrac = nullptr;
RE::TESGlobal* g_nativeDR = nullptr;
RE::TESGlobal* g_dr99 = nullptr;
RE::TESGlobal* g_absorbMax = nullptr;
RE::TESGlobal* g_nativeAbsorb = nullptr;
RE::TESGlobal* g_nativeWeaponXP = nullptr;
RE::TESGlobal* g_pendOH = nullptr;
RE::TESGlobal* g_pendTH = nullptr;
RE::TESGlobal* g_pendMK = nullptr;
RE::TESGlobal* g_nativeArmorXP = nullptr;
RE::TESGlobal* g_pendArmor = nullptr;
RE::TESGlobal* g_effAR = nullptr;
RE::TESGlobal* g_effDR = nullptr;
RE::TESGlobal* g_armorCapEna = nullptr;
RE::TESGlobal* g_absorbEna = nullptr;

RE::TESGlobal* g_masteryEna = nullptr;
RE::TESGlobal* g_masteryGnt = nullptr;
RE::TESGlobal* g_masteryCap = nullptr;
RE::TESGlobal* g_mLvl[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };  // 0=1H 1=2H 2=bow 3=LA 4=HA
RE::TESGlobal* g_mRat[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
RE::TESGlobal* g_xpm[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };

void SetupLog() {
    auto logDir = SKSE::log::log_directory();
    if (!logDir) {
        SKSE::stl::report_and_fail("MRO: unable to resolve the SKSE log directory");
    }
    auto logPath = *logDir / "MRO.log";
    auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(logPath.string(), true);
    auto logger = std::make_shared<spdlog::logger>("global", std::move(sink));
    spdlog::set_default_logger(std::move(logger));
    spdlog::set_level(spdlog::level::info);
    spdlog::flush_on(spdlog::level::info);
}

// Names the owner of a call target that is not the game's own, for the log.
// Another plugin's hook usually sends the call to a small stub it allocated,
// which belongs to no module, so only the address can be given for those.
std::string DescribeOwner(std::uintptr_t a_address) {
    REX::W32::MEMORY_BASIC_INFORMATION info{};
    if (REX::W32::VirtualQuery(reinterpret_cast<const void*>(a_address), &info, sizeof(info)) != 0 &&
        info.state == REX::W32::MEM_COMMIT && info.allocationBase) {
        // A module's handle is the base of its mapping. This call fails for any other
        // address, but it must not see null: null means the game's own executable.
        std::wstring path(32768, L'\0');  // longest path Windows allows
        const auto length = REX::W32::GetModuleFileNameW(static_cast<REX::W32::HMODULE>(info.allocationBase),
                                                         path.data(), static_cast<std::uint32_t>(path.size()));
        if (length != 0) {
            path.resize(length);
            const auto name = SKSE::stl::utf16_to_utf8(std::wstring_view(path).substr(path.find_last_of(L"\\/") + 1));
            return "in " + name.value_or("a module with an unreadable name");
        }
    }
    return "a trampoline stub with no module";
}

// Parse "key = value" honoring an explicit 0 or 1 (so a user's =0 can turn a
// default-ON hook OFF). Comments (';') are stripped. Unknown/blank values
// leave the in-memory default untouched.
void ParseHookLine(const std::string& line, const char* key, bool& out) {
    std::string l = line.substr(0, line.find(';'));
    auto kpos = l.find(key);
    if (kpos == std::string::npos) {
        return;
    }
    auto eq = l.find('=', kpos);
    if (eq == std::string::npos) {
        return;
    }
    for (std::size_t i = eq + 1; i < l.size(); ++i) {
        char c = l[i];
        if (c == ' ' || c == '\t') {
            continue;
        }
        if (c == '0') {
            out = false;
        } else if (c == '1') {
            out = true;
        }
        return;  // first meaningful char decides
    }
}

// Write a default INI (hooks ON) only when none exists, so a manual upgrade
// never clobbers a user's edited file. The packages ship NO MRO.ini.
void WriteDefaultIni(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path);
    if (!out) {
        spdlog::warn("MRO.ini: could not write default to {}", path.string());
        return;
    }
    out << "; marth Resurgence Overhaul - native hook settings.\n"
        << "; Both default ON. Setting a value to 0 turns that hook off. Without\n"
        << "; the DR hook there is no weapon or armor mastery XP, and DR past the\n"
        << "; cap falls back to a coarser script version that updates on load.\n"
        << "; Without the absorb hook a weaker script version of absorb runs.\n"
        << "; To turn a feature off completely, use its MCM toggle.\n"
        << "; Each hook self-verifies the game binary and stands down safely on a\n"
        << "; mismatch (see MRO.log).\n"
        << "[Hooks]\n"
        << "bPhysicalDRHook=1\n"
        << "bAbsorbHook=1\n";
    spdlog::info("MRO.ini: not found; wrote defaults (hooks ON) to {}", path.string());
}

void ReadIni() {
    const std::filesystem::path path("Data/SKSE/Plugins/MRO.ini");
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        WriteDefaultIni(path);  // in-memory defaults are already ON
    } else {
        std::ifstream ini(path);
        std::string line;
        while (std::getline(ini, line)) {
            ParseHookLine(line, "bPhysicalDRHook", g_drHookWanted);
            ParseHookLine(line, "bAbsorbHook", g_absorbHookWanted);
        }
    }
    spdlog::info("MRO.ini: bPhysicalDRHook={} bAbsorbHook={}",
                 g_drHookWanted ? 1 : 0, g_absorbHookWanted ? 1 : 0);
}

namespace PhysicalDR {
void PublishPlayerStatus();  // defined below; called from the menu sink
}

// ── Magic capstones: master spells one-handed at 50, dual-cast at 100 ──
// Per school: at mastery 50 that school's master (BothHands) spells flip to
// RightHand — castable in one hand but NOT dual-castable (can't occupy the
// left hand); at mastery 100 they flip to EitherHand, which adds dual-cast
// eligibility (still gated by the actor owning the school's dual-cast perk —
// we never grant it). The equip slot enforces "no dual-cast until 100"
// structurally. Slot writes are runtime-only (never saved), so a fresh
// session starts vanilla and we re-apply on load / level-up / magic-menu
// close; toggling mastery off restores BothHands live.
namespace Capstones {

constexpr std::uint32_t kSlotRightHand = 0x00013F42;   // Skyrim.esm BGSEquipSlot
constexpr std::uint32_t kSlotEitherHand = 0x00013F44;
constexpr std::uint32_t kSlotBothHands = 0x00013F45;

// SkillIndex (mastery globals 0x850+idx) for each magic school.
int SchoolIndex(RE::ActorValue a_school) {
    switch (a_school) {
    case RE::ActorValue::kDestruction: return 5;
    case RE::ActorValue::kRestoration: return 6;
    case RE::ActorValue::kAlteration:  return 7;
    case RE::ActorValue::kConjuration: return 8;
    case RE::ActorValue::kIllusion:    return 9;
    default:                           return -1;
    }
}

// Spells we have retargeted this session, so mastery-off (or a bad global
// read) restores them to BothHands instead of orphaning the change.
std::unordered_set<std::uint32_t> g_flipped;

void ApplyNow() {
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) {
        return;
    }
    auto* right = RE::TESForm::LookupByID<RE::BGSEquipSlot>(kSlotRightHand);
    auto* either = RE::TESForm::LookupByID<RE::BGSEquipSlot>(kSlotEitherHand);
    auto* both = RE::TESForm::LookupByID<RE::BGSEquipSlot>(kSlotBothHands);
    if (!right || !either || !both) {
        return;
    }
    auto* dh = RE::TESDataHandler::GetSingleton();
    const bool masteryOn = g_masteryEna && g_masteryEna->value != 0.0f;
    for (auto* spell : player->GetActorRuntimeData().addedSpells) {
        if (!spell || spell->GetSpellType() != RE::MagicSystem::SpellType::kSpell) {
            continue;
        }
        auto* slot = spell->GetEquipSlot();
        if (slot != both && !g_flipped.contains(spell->GetFormID())) {
            continue;  // not a master spell, or not one we manage
        }
        const int idx = SchoolIndex(spell->GetAssociatedSkill());
        if (idx < 0) {
            continue;
        }
        float lvl = 0.0f;
        if (masteryOn && dh) {
            if (auto* g = dh->LookupForm<RE::TESGlobal>(kFidMLBase + idx, "MRO.esp")) {
                lvl = g->value;
            }
        }
        RE::BGSEquipSlot* want = both;
        const char* label = "BothHands (restored)";
        if (lvl >= 100.0f) {
            want = either;
            label = "EitherHand (one-handed + dual-cast eligible)";
        } else if (lvl >= 50.0f) {
            want = right;
            label = "RightHand (one-handed)";
        }
        if (slot != want) {
            spell->SetEquipSlot(want);
            spdlog::info("capstone: '{}' -> {}", spell->GetName(), label);
        }
        if (want == both) {
            g_flipped.erase(spell->GetFormID());
        } else {
            g_flipped.insert(spell->GetFormID());
        }
    }
}

// Safe from any thread: form edits + spell-list iteration belong on the
// main thread, so everything funnels through the SKSE task queue.
void Apply() {
    SKSE::GetTaskInterface()->AddTask([]() { ApplyNow(); });
}

// Catches master spells learned since the last pass (tome read, console)
// without polling: re-evaluate whenever the magic menu closes. Also refreshes
// the DR status globals when the journal opens, so by the time the user
// reaches the MCM the Live Status rows hold the native ladder's truth.
class MenuSink : public RE::BSTEventSink<RE::MenuOpenCloseEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event,
                                          RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override {
        if (!a_event) {
            return RE::BSEventNotifyControl::kContinue;
        }
        // Book Menu close = the moment a spell tome is learned; MagicMenu close
        // is belt-and-suspenders. (The precise engine event, SpellsLearned, is a
        // known CRASH vector on AE when spells come from Papyrus AddSpell — po3
        // compiles it out on AE — so menus + load + level-up are the triggers.)
        if (!a_event->opening && (a_event->menuName == RE::MagicMenu::MENU_NAME ||
                                  a_event->menuName == RE::BookMenu::MENU_NAME)) {
            Apply();
        }
        // Journal open feeds the MCM Live Status; MagicMenu open feeds the
        // Active Effects rows (the effects tab is built after the menu opens,
        // so the queued task lands first).
        if (a_event->opening && (a_event->menuName == RE::JournalMenu::MENU_NAME ||
                                 a_event->menuName == RE::MagicMenu::MENU_NAME)) {
            SKSE::GetTaskInterface()->AddTask([]() { PhysicalDR::PublishPlayerStatus(); });
        }
        return RE::BSEventNotifyControl::kContinue;
    }
    static MenuSink* GetSingleton() {
        static MenuSink instance;
        return &instance;
    }
};

}  // namespace Capstones

// ── Mastery XP: native curve + level-ups (v0.9.11) ────────────────────
// Mirrors the Papyrus curve exactly (MRO_StartupQuest.GrantMasteryXPAmount +
// CurveMult + ActionsAtZero) so switching the drain from the 30s tick to the
// per-hit hook changes nothing about pacing. Only weapon (0-2) and armor (3-4)
// run here; magic/craft/speech stay Papyrus-side (already event-driven).
namespace MasteryXP {

// Fire a mod event to Papyrus (or, for kEvtBanner, to our own sink).
void SendModEvent(const char* a_name, float a_num) {
    auto* source = SKSE::GetModCallbackEventSource();
    if (!source) {
        return;
    }
    SKSE::ModCallbackEvent ev{ RE::BSFixedString(a_name), RE::BSFixedString(""), a_num, nullptr };
    source->SendEvent(&ev);
}

// The vanilla skill-up experience is ONE flash call on the HUD movie:
// QuestUpdateBaseInstance.ShowNotification(text, status, soundID,
// objectiveCount, type, level, startPct, endPct) — banner, chime, and the
// animated progress bar together (type 1 = skill; the widget itself composes
// "<text> increased to <level>"). CSF's ShowSkillIncreasedMessage sends only
// the text-only HUDData, which is why mastery level-ups never had audio, and
// every direct sound attempt (BSSoundHandle in all variants; a raw relocation
// call that read-AV'd off-thread) failed. Mechanism verified against the
// New-Skill-Menu and MinimalSkills sources; runs on the UI task queue.
void ShowLevelUpBanner(std::string a_name, int a_level, float a_endPct) {
    SKSE::GetTaskInterface()->AddUITask([a_name = std::move(a_name), a_level, a_endPct]() {
        bool shown = false;
        if (auto* ui = RE::UI::GetSingleton()) {
            if (const auto menu = ui->GetMenu<RE::HUDMenu>(RE::HUDMenu::MENU_NAME); menu && menu->uiMovie) {
                RE::GFxValue quest;
                if (menu->uiMovie->GetVariable(&quest, "_root.HUDMovieBaseInstance.QuestUpdateBaseInstance")) {
                    float endPct = a_endPct;
                    if (endPct < 0.0f) {
                        endPct = 0.0f;
                    } else if (endPct > 1.0f) {
                        endPct = 1.0f;
                    }
                    RE::GFxValue args[8];
                    args[0] = a_name.c_str();          // notification text
                    args[1] = "";                      // status line
                    args[2] = "UISkillIncreaseSD";     // the vanilla skill-up chime
                    args[3] = 0;                       // objective count
                    args[4] = 1;                       // type 1 = skill banner
                    args[5] = static_cast<double>(a_level);
                    args[6] = 0.0;                     // bar animates from empty
                    args[7] = static_cast<double>(endPct);
                    shown = quest.Invoke("ShowNotification", nullptr, args, 8);
                }
            }
        }
        if (shown) {
            spdlog::info("level-up banner: '{}' {} shown (flash widget, with chime)", a_name, a_level);
        } else {
            // A HUD replacer without the vanilla widget: plain corner text +
            // CommonLib's own UI-sound wrapper (safe here: UI task = main thread).
            const std::string text = a_name + " increased to " + std::to_string(a_level);
            RE::DebugNotification(text.c_str());
            RE::PlaySound("UISkillIncreaseSD");
            spdlog::warn("level-up banner: ShowNotification unavailable — DebugNotification + PlaySound fallback");
        }
    });
}

// Native replacement for Papyrus RegisterForActorAction(2): the engine's
// spell-cast event fires for every caster in the load order, but sinking it
// HERE costs nanoseconds per event — the Papyrus VM is only dispatched for
// the player's own casts (magic mastery XP). Same de-globalization the
// weapon-swing watch got in v0.9.8.
class CastSink : public RE::BSTEventSink<RE::TESSpellCastEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const RE::TESSpellCastEvent* a_event,
                                          RE::BSTEventSource<RE::TESSpellCastEvent>*) override {
        if (a_event && a_event->object && a_event->object->IsPlayerRef()) {
            if (auto* spell = RE::TESForm::LookupByID(a_event->spell)) {
                if (auto* src = SKSE::GetModCallbackEventSource()) {
                    SKSE::ModCallbackEvent ev{ RE::BSFixedString(kEvtPlayerCast),
                                               RE::BSFixedString(""), 0.0f, spell };
                    src->SendEvent(&ev);
                }
            }
        }
        return RE::BSEventNotifyControl::kContinue;
    }
    static CastSink* GetSingleton() {
        static CastSink instance;
        return &instance;
    }
};

class BannerSink : public RE::BSTEventSink<SKSE::ModCallbackEvent> {
public:
    RE::BSEventNotifyControl ProcessEvent(const SKSE::ModCallbackEvent* a_event,
                                          RE::BSTEventSource<SKSE::ModCallbackEvent>*) override {
        // This sink is notified for EVERY mod event in the load order (thousands
        // in a big list). Interning our name once makes the per-event check a
        // BSFixedString==BSFixedString pointer compare (_data==_data) instead of
        // a case-insensitive strncmp — near-zero, so a busy event stream costs us
        // nothing. We only do real work on our own event.
        static const RE::BSFixedString kBannerName{ kEvtBanner };
        if (a_event && a_event->eventName == kBannerName) {
            const int packed = static_cast<int>(a_event->numArg);
            const int idx = packed / 1000;    // SkillIndex 0-13
            const int level = packed % 1000;
            float endPct = 0.0f;
            if (idx >= 0 && idx < 14) {
                if (auto* dh = RE::TESDataHandler::GetSingleton()) {
                    if (auto* g = dh->LookupForm<RE::TESGlobal>(kFidMRBase + idx, "MRO.esp")) {
                        endPct = g->value;
                    }
                }
            }
            ShowLevelUpBanner(a_event->strArg.c_str(), level, endPct);
            // A magic-school level-up may have crossed a capstone threshold.
            if (idx >= 5 && idx <= 9) {
                Capstones::Apply();
            }
        }
        return RE::BSEventNotifyControl::kContinue;
    }
    static BannerSink* GetSingleton() {
        static BannerSink instance;
        return &instance;
    }
};

// Per-level cost multiplier — matches MRO_StartupQuest.CurveMult. As of v0.9.11
// weapons (0-2) AND armor (3-4) share the steep endgame curve, so armor has the
// same long grind as weapons (the L^2 branch is only crafting/speech, idx>=10,
// which the DLL never credits).
float CurveMult(int a_idx, float a_lvl) {
    if (a_idx <= 4) {
        return 0.30f * a_lvl * a_lvl * a_lvl + 0.70f * a_lvl * a_lvl * a_lvl * a_lvl;
    }
    return a_lvl * a_lvl;
}

// Actions for the 100->101 step (SkillIndex order), native skills only.
constexpr float kActionsAtZero[5] = { 187.5f, 112.5f, 93.75f, 45.0f, 45.0f };

// Per-skill XP-speed: read the live global (MCM slider), fall back to the same
// baked defaults as XPSpeedFor (weapons 2.5, armor 1.0).
float XpmSpeed(int a_idx) {
    if (a_idx >= 0 && a_idx < 5 && g_xpm[a_idx] && g_xpm[a_idx]->value > 0.0f) {
        return g_xpm[a_idx]->value;
    }
    return a_idx <= 2 ? 2.5f : 1.0f;
}

bool BaseSkillCapped(RE::Actor* a_player, int a_idx) {
    if (!a_player) {
        return false;
    }
    RE::ActorValue av;
    switch (a_idx) {
    case 0: av = RE::ActorValue::kOneHanded; break;
    case 1: av = RE::ActorValue::kTwoHanded; break;
    case 2: av = RE::ActorValue::kArchery; break;
    case 3: av = RE::ActorValue::kLightArmor; break;
    case 4: av = RE::ActorValue::kHeavyArmor; break;
    default: return false;
    }
    return a_player->AsActorValueOwner()->GetBaseActorValue(av) >= 100.0f;
}

// Bank `a_actions` normalized actions into skill `a_idx`, rolling through as
// many mastery levels as they fund. Writes the level + ratio globals; on a
// level-up, fires MRO_MasteryLevelUp so Papyrus shows the CSF message, refreshes
// that skill's bonus, and re-publishes the armor DR fraction.
void Credit(int a_idx, float a_actions) {
    if (a_idx < 0 || a_idx >= 5 || a_actions <= 0.0f) {
        return;
    }
    if (!g_masteryEna || g_masteryEna->value == 0.0f) {
        return;  // mastery system off: measuring but not awarding
    }
    if (!g_mLvl[a_idx] || !g_mRat[a_idx]) {
        return;  // ESP out of date
    }
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!BaseSkillCapped(player, a_idx)) {
        return;  // base skill not capped yet
    }
    const int cap = static_cast<int>(g_masteryCap ? g_masteryCap->value : 100.0f);
    int n = static_cast<int>(g_mLvl[a_idx]->value);
    if (n >= cap) {
        return;
    }
    const float baseGrant = (g_masteryGnt ? g_masteryGnt->value : 1.0f) * XpmSpeed(a_idx);
    float ratio = g_mRat[a_idx]->value;
    if (ratio < 0.0f) {
        ratio = 0.0f;
    }
    float remaining = baseGrant * a_actions;
    bool leveled = false;
    while (remaining > 0.0f && n < cap) {
        const float lvl = (100.0f + static_cast<float>(n)) / 100.0f;
        const float needed = kActionsAtZero[a_idx] * CurveMult(a_idx, lvl);
        if (needed <= 0.0f) {
            break;
        }
        const float togo = (1.0f - ratio) * needed;
        if (remaining < togo) {
            ratio += remaining / needed;
            remaining = 0.0f;
        } else {
            remaining -= togo;
            ratio = 0.0f;
            ++n;
            leveled = true;
        }
    }
    g_mLvl[a_idx]->value = static_cast<float>(n);
    g_mRat[a_idx]->value = ratio;
    if (leveled) {
        SendModEvent(kEvtLevelUp, static_cast<float>(a_idx));
    }
}

}  // namespace MasteryXP

// ── Skill capture: mastery listens to the load order's own skill XP ───────
// Hooks the call to ImprovePlayerSkillPoints INSIDE PlayerCharacter::
// AddSkillExperience — the engine funnel that direct skill-XP grants use
// (MEO's soul feeding/discovery, quest rewards, any mod calling the API).
// This is data the engine is already computing: no Experience mod, no SSL
// interaction (mult-zeroing happens on the USE path, not here), no new
// dependency. Captured amounts are EMA-normalized per skill (one typical
// grant == one mastery action, so a grand soul counts more than a petty)
// and forwarded to Papyrus, whose menu-session credit stands down per
// skill once real captured XP has been seen this session.
// Scope (v1.0.1): craft/speech skills only — combat and magic keep their
// purpose-built per-hit / per-cast paths.
namespace SkillCapture {

constexpr const char* kEvtSkillUse = "MRO_SkillUse";  // DLL->Papyrus: strArg=SkillIndex, numArg=actions

// AV skill id -> our SkillIndex (10 SM, 11 AC, 12 EN, 13 SP); -1 = not captured.
int MasteryIndexFromAV(std::uint32_t a_av) {
    switch (a_av) {
    case 10: return 10;  // Smithing
    case 16: return 11;  // Alchemy
    case 23: return 12;  // Enchanting
    case 17: return 13;  // Speech
    default: return -1;
    }
}

float g_emaGrant[4] = { 0.0f, 0.0f, 0.0f, 0.0f };  // typical grant per skill, session-scoped
RE::TESGlobal* g_capturedSkills = nullptr;         // 0x84D bitmask (looked up at data-load)

struct IpspThunk {
    static void thunk(void* a_skills, std::uint32_t a_skillId, float a_exp,
                      std::uint64_t a_unk1, std::uint32_t a_unk2, std::uint8_t a_unk3, bool a_unk4) {
        const int idx = MasteryIndexFromAV(a_skillId);
        if (idx >= 0 && a_exp > 0.0f) {
            const int slot = idx - 10;
            float& ema = g_emaGrant[slot];
            const float ref = (ema > 0.0f) ? ema : a_exp;
            ema = (ema <= 0.0f) ? a_exp : (0.9f * ema + 0.1f * a_exp);
            const float actions = a_exp / ref;
            if (g_capturedSkills) {
                const int mask = static_cast<int>(g_capturedSkills->value);
                g_capturedSkills->value = static_cast<float>(mask | (1 << slot));
            }
            if (auto* src = SKSE::GetModCallbackEventSource()) {
                SKSE::ModCallbackEvent ev{ RE::BSFixedString(kEvtSkillUse),
                                           RE::BSFixedString(std::to_string(idx)), actions, nullptr };
                src->SendEvent(&ev);
            }
        }
        func(a_skills, a_skillId, a_exp, a_unk1, a_unk2, a_unk3, a_unk4);
    }
    static inline REL::Relocation<decltype(thunk)> func;
};

// Hooks the one call to ImprovePlayerSkillPoints inside AddSkillExperience. The
// Uncapper lineage hooks that callee's entry, which leaves this call alone. If
// another plugin already redirected the call itself, stand down: the Papyrus
// menu-session credit covers these skills.
bool Install() {
    const auto h = Sites::Resolve("SkillXP");
    if (!h) {
        return false;
    }
    if (h->current != h->original) {
        spdlog::warn("skill-capture: another plugin redirected the ImprovePlayerSkillPoints call in AddSkillExperience, target 0x{:X} ({}) — standing down (menu-session credit remains)",
                     h->current, DescribeOwner(h->current));
        return false;
    }
    auto& trampoline = SKSE::GetTrampoline();
    IpspThunk::func = trampoline.write_call<5>(h->site, IpspThunk::thunk);
    spdlog::info("skill-capture hook installed (site verified: E8 at RVA 0x{:X} -> ImprovePlayerSkillPoints)",
                 h->site - REL::Module::get().base());
    return true;
}

}  // namespace SkillCapture

// ── M2: physical DR past the engine cap, per hit ─────────────────────
namespace PhysicalDR {

// Armor rating granted by actively CAST spells (wards, flesh spells): excluded
// from the past-cap ladder, which gates EARNED protection — worn armor, perks,
// and permanent abilities/enchantments. Perks are not active effects, and
// abilities/enchants/potions are not SpellType kSpell, so they all pass
// through untouched; only kSpell sources are itemized. Detrimental effects
// (armor-melt debuffs) are skipped so a hostile debuff still lowers the
// ladder's input like it lowers everything else. (Task #12; field calibration
// 2026-07-09: a ward added ~1650 temporary AR that must NOT feed past-cap DR,
// while ~365 of standing ability AR must remain.)
float CastSpellArmor(RE::Actor* a_victim) {
    auto* mt = a_victim->AsMagicTarget();
    auto* effects = mt ? mt->GetActiveEffectList() : nullptr;
    if (!effects) {
        return 0.0f;
    }
    float sum = 0.0f;
    for (const auto& ae : *effects) {
        if (!ae || !ae->effect || !ae->effect->baseEffect) {
            continue;
        }
        if (ae->flags.any(RE::ActiveEffect::Flag::kInactive) ||
            ae->flags.any(RE::ActiveEffect::Flag::kDispelled)) {
            continue;
        }
        const auto* spell = ae->spell ? ae->spell->As<RE::SpellItem>() : nullptr;
        if (!spell || spell->GetSpellType() != RE::MagicSystem::SpellType::kSpell) {
            continue;
        }
        const auto* base = ae->effect->baseEffect;
        using Arch = RE::EffectSetting::Archetype;
        const auto arch = base->GetArchetype();
        if (arch != Arch::kValueModifier && arch != Arch::kPeakValueModifier &&
            arch != Arch::kDualValueModifier) {
            continue;
        }
        // Dual-AV secondary channel ignored: no known ward/flesh effect puts
        // DamageResist on the secondary slot.
        if (base->data.primaryAV != RE::ActorValue::kDamageResist) {
            continue;
        }
        if (base->data.flags.any(RE::EffectSetting::EffectSettingData::Flag::kDetrimental)) {
            continue;
        }
        if (ae->magnitude > 0.0f) {
            sum += ae->magnitude;  // runtime magnitude: dual-cast/perk scaling included
        }
    }
    return sum;
}

void Adjust(RE::Actor* a_victim, RE::HitData& a_hitData) {
    if (!a_victim || !g_laFrac || !g_haFrac || !g_dr99) {
        return;
    }
    // Honor the MCM "Physical DR Past 75%" toggle (null global = default ON).
    // The hook itself is INI-gated, but the runtime toggle was never checked
    // here — the MCM switch was decorative on the native path until v0.12.
    if (g_armorCapEna && g_armorCapEna->value == 0.0f) {
        return;
    }
    const bool isPlayer = a_victim->IsPlayerRef();
    if (!isPlayer && !a_victim->IsPlayerTeammate()) {
        return;
    }


    const auto* chest = a_victim->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
    if (!chest) {
        return;
    }
    float frac = 0.0f;
    if (chest->IsLightArmor()) {
        frac = g_laFrac->value / 100.0f;
    } else if (chest->IsHeavyArmor()) {
        frac = g_haFrac->value / 100.0f;
    }
    if (frac <= 0.0f) {
        return;
    }

    auto* gs = RE::GameSettingCollection::GetSingleton();
    const auto* capSetting = gs ? gs->GetSetting("fMaxArmorRating") : nullptr;
    const auto* scaleSetting = gs ? gs->GetSetting("fArmorScalingFactor") : nullptr;
    if (!capSetting || !scaleSetting) {
        return;
    }
    const float cap = capSetting->data.f;      // e.g. 75 (%)
    const float scale = scaleSetting->data.f;  // e.g. 0.10 (%/point)
    if (scale <= 0.0f || cap <= 0.0f || cap >= 100.0f) {
        return;
    }

    // The LADDER reads earned AR only (cast spells itemized out); the engine
    // already mitigated this hit from FULL AR, so engineDR below must use the
    // full value or the rescale factor misstates what was actually applied.
    // Net effect: wards/flesh spells keep their full value up to the engine
    // cap — they just can't push DR past it.
    const float arFull = a_victim->AsActorValueOwner()->GetActorValue(RE::ActorValue::kDamageResist);
    const float ar = arFull - CastSpellArmor(a_victim);
    const float kink = cap / scale;
    if (ar <= kink) {
        return;  // earned AR below the engine cap: vanilla handles it
    }

    float target = g_dr99->value;
    if (target <= kink + 100.0f) {
        target = kink + 100.0f;
    }
    float ours = cap + (ar - kink) * (99.0f - cap) / (target - kink);
    const float ceiling = cap + (99.0f - cap) * frac;
    ours = std::min(ours, std::min(ceiling, 99.0f));

    const float engineDR = std::min(arFull * scale, cap);
    if (ours <= engineDR) {
        return;
    }
    const float k = (100.0f - ours) / (100.0f - engineDR);
    a_hitData.totalDamage *= k;
}

// Publish the player's EARNED armor rating and effective physical DR to the
// display bridge globals (0x849/0x84A). The MCM Live Status reads these
// instead of re-deriving the ladder in Papyrus from FULL AR — the old readout
// showed a ward adding past-cap DR even though the mitigation path had
// itemized it out (field report 2026-07-10: 90% displayed warded vs 81%
// unwarded). Mirrors Adjust's math exactly; refreshed on load and every
// journal open (main thread via the SKSE task queue).
void PublishPlayerStatus() {
    if (!g_effAR || !g_effDR) {
        return;
    }
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (!player) {
        return;
    }
    const float arFull = player->AsActorValueOwner()->GetActorValue(RE::ActorValue::kDamageResist);
    const float ar = arFull - CastSpellArmor(player);
    g_effAR->value = ar;

    auto* gs = RE::GameSettingCollection::GetSingleton();
    const auto* capSetting = gs ? gs->GetSetting("fMaxArmorRating") : nullptr;
    const auto* scaleSetting = gs ? gs->GetSetting("fArmorScalingFactor") : nullptr;
    if (!capSetting || !scaleSetting) {
        return;
    }
    const float cap = capSetting->data.f;
    const float scale = scaleSetting->data.f;
    if (scale <= 0.0f || cap <= 0.0f || cap >= 100.0f) {
        return;
    }
    // Baseline: what the engine grants from full AR (wards keep this).
    float dr = std::min(arFull * scale, cap);
    // Past-cap ladder from EARNED AR only, same gates as Adjust.
    const bool toggleOn = !g_armorCapEna || g_armorCapEna->value != 0.0f;
    if (toggleOn && g_drHookLive && g_laFrac && g_haFrac && g_dr99) {
        float frac = 0.0f;
        const auto* chest = player->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
        if (chest && chest->IsLightArmor()) {
            frac = g_laFrac->value / 100.0f;
        } else if (chest && chest->IsHeavyArmor()) {
            frac = g_haFrac->value / 100.0f;
        }
        const float kink = cap / scale;
        if (frac > 0.0f && ar > kink) {
            float target = g_dr99->value;
            if (target <= kink + 100.0f) {
                target = kink + 100.0f;
            }
            float ours = cap + (ar - kink) * (99.0f - cap) / (target - kink);
            const float ceiling = cap + (99.0f - cap) * frac;
            ours = std::min(ours, std::min(ceiling, 99.0f));
            dr = std::max(dr, ours);
        }
    }
    g_effDR->value = dr;

    // Keep the Active Effects rows honest: the DR status effect's magnitude
    // becomes the effective DR percent, and the absorb effect's magnitude
    // becomes the strongest element's current absorb percent. The magic
    // menu's effects page reads live magnitudes, so these rows now reflect
    // the native truth instead of static record values. With the absorb hook
    // off the absorb row shows 0.
    float absorbPct = 0.0f;
    if (auto* dh2 = RE::TESDataHandler::GetSingleton()) {
        if (g_absorbHookLive && (!g_absorbEna || g_absorbEna->value != 0.0f)) {
            float fullAt = g_absorbMax ? g_absorbMax->value : 200.0f;
            if (fullAt <= 101.0f) {
                fullAt = 200.0f;
            }
            auto* avo = player->AsActorValueOwner();
            const RE::ActorValue resists[5] = {
                RE::ActorValue::kResistFire, RE::ActorValue::kResistFrost,
                RE::ActorValue::kResistShock, RE::ActorValue::kResistMagic,
                RE::ActorValue::kPoisonResist
            };
            for (const auto av : resists) {
                const float r = avo->GetActorValue(av);
                if (r > 100.0f) {
                    float frac = (r - 100.0f) / (fullAt - 100.0f);
                    if (frac > 1.0f) {
                        frac = 1.0f;
                    }
                    absorbPct = std::max(absorbPct, frac * 100.0f);
                }
            }
        }
        auto* drMgef = dh2->LookupForm<RE::EffectSetting>(kFidDRStatusMgef, "MRO.esp");
        auto* absMgef = dh2->LookupForm<RE::EffectSetting>(kFidAbsorbMgef, "MRO.esp");
        if (auto* mt = player->AsMagicTarget()) {
            if (auto* list = mt->GetActiveEffectList()) {
                for (const auto& ae : *list) {
                    if (!ae || !ae->effect || !ae->effect->baseEffect) {
                        continue;
                    }
                    if (drMgef && ae->effect->baseEffect == drMgef) {
                        ae->magnitude = dr;
                    } else if (absMgef && ae->effect->baseEffect == absMgef) {
                        ae->magnitude = absorbPct;
                    }
                }
            }
        }
    }
}

// Weapon-mastery XP (docs/WEAPON_XP_MODELS.md, v0.9.1 normalized model):
// bank the player's credited weapon damage — capped at the target's
// remaining HP so overkill on a trivial mob earns nothing — into a
// per-weapon-skill bridge global, NORMALIZED by a running average of the
// player's own per-hit damage so one banked "action" == one typical hit.
// Papyrus drains it on its heartbeat and owns the XP curve and level-ups;
// the DLL only measures. Runs inside the weapon-hit thunk BEFORE the
// original applies the hit, so the victim still holds pre-hit health.
//
// EMA of the player's per-hit damage per weapon skill (0=1H, 1=2H, 2=bow).
// Session-scoped and self-seeding: it re-converges in a few hits after a
// load, so it deliberately is not save-persisted.
static float g_avgHitDmg[3] = {0.0f, 0.0f, 0.0f};

void MeasureWeaponXP(RE::Actor* a_victim, const RE::HitData& a_hitData) {
    if (!a_victim) {
        return;
    }
    const auto* weapon = a_hitData.weapon;
    if (!weapon) {
        return;  // not a physical weapon hit (spell/unarmed/etc.)
    }
    const auto aggressor = a_hitData.aggressor.get();
    if (!aggressor || !aggressor->IsPlayerRef()) {
        return;  // only the player's own swings train mastery
    }
    if (a_victim->IsDead() || a_victim->IsPlayerRef() || a_victim->IsPlayerTeammate()) {
        return;
    }
    auto* player = RE::PlayerCharacter::GetSingleton();
    if (player && !a_victim->IsHostileToActor(player)) {
        return;  // no XP for hitting non-hostiles (townsfolk, summons, etc.)
    }

    // Bucket by WEAPON TYPE (from the animation type, always set), NOT
    // weaponData.skill: modded weapons frequently leave the skill field blank, so
    // the old skill-based switch silently skipped them. Mirrors the Papyrus
    // GetWeaponSkill (IsSword/IsBow/...).
    int idx = -1;
    switch (weapon->GetWeaponType()) {
    case RE::WEAPON_TYPE::kOneHandSword:
    case RE::WEAPON_TYPE::kOneHandDagger:
    case RE::WEAPON_TYPE::kOneHandAxe:
    case RE::WEAPON_TYPE::kOneHandMace:
        idx = 0; break;
    case RE::WEAPON_TYPE::kTwoHandSword:
    case RE::WEAPON_TYPE::kTwoHandAxe:  // greatsword-class + warhammer both map here
        idx = 1; break;
    case RE::WEAPON_TYPE::kBow:
    case RE::WEAPON_TYPE::kCrossbow:
        idx = 2; break;
    default: return;  // staff / hand-to-hand: no weapon mastery
    }

    const float dmg = a_hitData.totalDamage;
    if (dmg <= 0.0f) {
        return;
    }
    // Reference = the player's typical per-hit damage on this skill (prior
    // EMA, seeded with this hit on the first swing). Crediting credited/ref
    // makes one banked action == one typical hit, so the XP rate is invariant
    // to the load order's damage economy AND to build power. A power attack or
    // sneak crit above your average counts >1; a chip hit <1. See
    // docs/WEAPON_XP_MODELS.md (v0.9.1 normalized model).
    float& avg = g_avgHitDmg[idx];
    const float ref = (avg > 0.0f) ? avg : dmg;
    avg = (avg <= 0.0f) ? dmg : (0.9f * avg + 0.1f * dmg);

    if (ref <= 0.0f) {
        return;
    }
    // Credit the hit's ACTUAL damage / ref -- NO overkill clamp. Capping credited
    // at the target's remaining HP made a strong character (sliver kill-hits, or
    // one-shots) earn almost nothing -- weapon XP crawled ~100x too slow (1H
    // stall, 2026-07-09). The alive+hostile gates already stop dummy/townsfolk
    // farming. Symmetric with MeasureArmorXP: one typical hit == one action
    // (dmg/ref). Per-skill pace is the XP-speed slider (g_xpm); the old
    // MRO_T_WeaponXPPerAction divisor was redundant and cut in v0.10.0.
    const float actions = dmg / ref;
    MasteryXP::Credit(idx, actions);
}

// Armor-mastery XP: the victim side of the same hook. When the PLAYER is struck
// by a physical weapon, bank the damage actually taken (post-DR) into a bridge
// global, normalized by an EMA of the player's own damage-taken so one action ==
// one typical hit survived. Papyrus drains it on the heartbeat and credits Light
// (Evasion) or Heavy mastery per the worn chest, replacing the old 30s combat
// tick. Symmetric with weapon XP: one hook, both sides, both damage-based.
// Runs AFTER Adjust() so totalDamage is the post-DR value the player took.
static float g_avgHitTaken = 0.0f;  // session-scoped, self-seeding (not save-persisted)

void MeasureArmorXP(RE::Actor* a_victim, const RE::HitData& a_hitData) {
    if (!a_victim) {
        return;
    }
    if (!a_hitData.weapon) {
        return;  // physical weapon hits only (magic/unarmed do not train armor)
    }
    if (!a_victim->IsPlayerRef()) {
        return;  // only the player's own armor trains (followers share the bonus)
    }
    // The worn chest decides which armor mastery trains: light = Evasion (idx 3),
    // heavy = Heavy Armor (idx 4); clothing or a bare chest earns nothing. This
    // reads live gear per hit, replacing the drain-time chest check.
    const auto* chest = a_victim->GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody);
    int idx = -1;
    if (chest) {
        if (chest->IsLightArmor()) {
            idx = 3;
        } else if (chest->IsHeavyArmor()) {
            idx = 4;
        }
    }
    if (idx < 0) {
        return;
    }
    const float dmg = a_hitData.totalDamage;  // post-DR damage actually taken
    if (dmg <= 0.0f) {
        return;
    }
    float& avg = g_avgHitTaken;
    const float ref = (avg > 0.0f) ? avg : dmg;
    avg = (avg <= 0.0f) ? dmg : (0.9f * avg + 0.1f * dmg);
    MasteryXP::Credit(idx, dmg / ref);  // ~one hit taken == one action
}

struct WeaponHitThunk {
    static void thunk(RE::Actor* a_victim, RE::HitData& a_hitData) {
        Adjust(a_victim, a_hitData);
        MeasureWeaponXP(a_victim, a_hitData);
        MeasureArmorXP(a_victim, a_hitData);
        func(a_victim, a_hitData);
    }
    static inline REL::Relocation<decltype(thunk)> func;
};

bool Install() {
    const auto h = Sites::Resolve("WeaponHit");
    if (!h) {
        return false;
    }
    if (h->current != h->original) {
        spdlog::warn("DR hook: site already redirected by another plugin, target 0x{:X} ({}), chaining",
                     h->current, DescribeOwner(h->current));
    }
    auto& trampoline = SKSE::GetTrampoline();
    WeaponHitThunk::func = trampoline.write_call<5>(h->site, WeaponHitThunk::thunk);
    spdlog::info("DR hook installed (site verified: E8 at RVA 0x{:X})", h->site - REL::Module::get().base());
    return true;
}

}  // namespace PhysicalDR

// ── M3: elemental absorb from the REAL per-hit magnitude ─────────────
// The Papyrus OnHit version could only read a spell's authored base
// magnitude (too small to see). This hooks the magic-effect apply site
// (po3's magicApply site, per game build in VerifiedSites.h) so it sees the caster's
// skill/perk/dual-cast-scaled pre-resistance magnitude — the damage the
// hit would deal at 0% resist. Heal = magnitude * (resist-100)/(fullAt-
// 100), capped at 100%; spillover past full health goes half to stamina,
// half to magicka. Player and teammates only. Only genuine value-modifier
// damage qualifies (IsDamagingArchetype), so fire/frost-flagged hazards
// and script effects don't grant absorb. Self-verifies the E8 call opcode
// at install; INI-gated (bAbsorbHook), default ON.
namespace Absorb {

bool IsAbsorbableResist(RE::ActorValue av) {
    switch (av) {
    case RE::ActorValue::kResistFire:
    case RE::ActorValue::kResistFrost:
    case RE::ActorValue::kResistShock:
    case RE::ActorValue::kResistMagic:
    case RE::ActorValue::kPoisonResist:
        return true;
    default:
        return false;
    }
}

// The effect must actually DEAL resource damage, not merely be flagged
// with an elemental resist. Requiem's elements hit different resources
// (fire->health, frost->stamina, shock->magicka), so we canNOT filter on
// the target actor value; instead require a value-modifier archetype.
// This drops the fire/frost-flagged hazard-spawners, script effects and
// staggers that a QA trap cell (coc warehousetraps) throws at the player,
// while keeping every genuine elemental damage effect regardless of which
// resource it drains.
bool IsDamagingArchetype(const RE::EffectSetting* base) {
    const auto at = base->data.archetype;
    return at == RE::EffectSetting::Archetype::kValueModifier ||
           at == RE::EffectSetting::Archetype::kDualValueModifier;
}

void Handle(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData* a_data) {
    if (!g_absorbHookLive || !a_this || !a_data) {
        return;
    }
    // Honor the MCM "Elemental Absorb" toggle (null global = default ON).
    if (g_absorbEna && g_absorbEna->value == 0.0f) {
        return;
    }
    auto* refr = a_this->GetTargetStatsObject();  // returns TESObjectREFR*
    if (!refr || !a_this->MagicTargetIsActor()) {
        return;
    }
    auto* victim = static_cast<RE::Actor*>(refr);
    if (!victim->IsPlayerRef() && !victim->IsPlayerTeammate()) {
        return;
    }
    const auto* effect = a_data->effect;
    const auto* base = effect ? effect->baseEffect : nullptr;
    if (!base) {
        return;
    }
    const RE::ActorValue resistAV = base->data.resistVariable;
    if (!IsAbsorbableResist(resistAV)) {
        return;
    }
    // Only detrimental/hostile effects heal (a fortify that happens to
    // carry a resist AV must never grant absorb).
    if (!base->IsDetrimental() && !base->IsHostile()) {
        return;
    }
    // ...and only real resource-damage effects, not fire-flagged
    // hazards/scripts/staggers (see IsDamagingArchetype).
    if (!IsDamagingArchetype(base)) {
        return;
    }

    auto* avo = victim->AsActorValueOwner();
    if (!avo) {
        return;
    }
    const float resist = avo->GetActorValue(resistAV);
    if (resist <= 100.0f) {
        return;
    }
    const float baseMag = a_data->magnitude;   // pre-resistance (0% resist damage)
    if (baseMag <= 0.0f) {
        return;
    }

    float fullAt = g_absorbMax ? g_absorbMax->value : 200.0f;
    if (fullAt <= 100.0f) {
        fullAt = 200.0f;
    }
    float frac = (resist - 100.0f) / (fullAt - 100.0f);
    if (frac > 1.0f) {
        frac = 1.0f;
    }
    const float heal = baseMag * frac;
    if (heal <= 0.0f) {
        return;
    }

    const float maxHP = avo->GetPermanentActorValue(RE::ActorValue::kHealth);
    const float curHP = avo->GetActorValue(RE::ActorValue::kHealth);
    float missing = maxHP - curHP;
    if (missing < 0.0f) {
        missing = 0.0f;
    }
    const float toHealth = heal < missing ? heal : missing;
    if (toHealth > 0.0f) {
        avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kHealth, toHealth);
    }
    const float overflow = heal - toHealth;
    if (overflow > 0.0f) {
        avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kStamina, overflow * 0.5f);
        avo->RestoreActorValue(RE::ACTOR_VALUE_MODIFIER::kDamage, RE::ActorValue::kMagicka, overflow * 0.5f);
    }
}

struct ApplyThunk {
    static bool thunk(RE::MagicTarget* a_this, RE::MagicTarget::AddTargetData* a_data) {
        const bool applied = func(a_this, a_data);  // apply the effect first
        Handle(a_this, a_data);                     // then absorb, if any
        return applied;
    }
    static inline REL::Relocation<decltype(thunk)> func;
};

bool Install() {
    const auto h = Sites::Resolve("MagicApply");
    if (!h) {
        return false;
    }
    const auto siteRva = h->site - REL::Module::get().base();
    const auto* site = reinterpret_cast<const std::uint8_t*>(h->site);
    spdlog::info("Absorb site @ RVA 0x{:X}: {:02X} {:02X} {:02X} {:02X} {:02X}",
                 siteRva, site[0], site[1], site[2], site[3], site[4]);
    if (h->current != h->original) {
        spdlog::warn("Absorb hook: site already redirected by another plugin, target 0x{:X} ({}), chaining",
                     h->current, DescribeOwner(h->current));
    }
    auto& trampoline = SKSE::GetTrampoline();
    ApplyThunk::func = trampoline.write_call<5>(h->site, ApplyThunk::thunk);
    spdlog::info("Absorb hook installed (site verified: E8 at RVA 0x{:X})", siteRva);
    return true;
}

}  // namespace Absorb

// Write a DLL->Papyrus handshake global to reflect the hook's ACTUAL state:
// 1 when the native hook is live, 0 when it is not. Always writing — never
// just skipping — matters because GlobalVariable values persist in the save:
// a stale 1 would otherwise misreport a hook that stood down this session
// (MCM Live Status reads these. While they are 0, Papyrus runs MRO_AbsorbMGEF's
// OnHit absorb and the MRO_DR76..99 perk ladder; mastery XP has no fallback).
void AssertHandshake(RE::TESGlobal* g, bool live, const char* label, const char* phase) {
    if (!g) {
        return;
    }
    g->value = live ? 1.0f : 0.0f;
    spdlog::info("{}: {}={}", phase, label, live ? 1 : 0);
}

void OnMessage(SKSE::MessagingInterface::Message* message) {
    switch (message->type) {
    case SKSE::MessagingInterface::kDataLoaded: {
        auto* dh = RE::TESDataHandler::GetSingleton();
        if (dh) {
            g_laFrac = dh->LookupForm<RE::TESGlobal>(kFidLAFrac, "MRO.esp");
            g_haFrac = dh->LookupForm<RE::TESGlobal>(kFidHAFrac, "MRO.esp");
            g_nativeDR = dh->LookupForm<RE::TESGlobal>(kFidNativeDR, "MRO.esp");
            g_dr99 = dh->LookupForm<RE::TESGlobal>(kFidDR99Armor, "MRO.esp");
            g_absorbMax = dh->LookupForm<RE::TESGlobal>(kFidAbsorbMax, "MRO.esp");
            g_nativeAbsorb = dh->LookupForm<RE::TESGlobal>(kFidNativeAbsorb, "MRO.esp");
            g_nativeWeaponXP = dh->LookupForm<RE::TESGlobal>(kFidNativeWeaponXP, "MRO.esp");
            g_pendOH = dh->LookupForm<RE::TESGlobal>(kFidPendOH, "MRO.esp");
            g_pendTH = dh->LookupForm<RE::TESGlobal>(kFidPendTH, "MRO.esp");
            g_pendMK = dh->LookupForm<RE::TESGlobal>(kFidPendMK, "MRO.esp");
            g_nativeArmorXP = dh->LookupForm<RE::TESGlobal>(kFidNativeArmorXP, "MRO.esp");
            g_pendArmor = dh->LookupForm<RE::TESGlobal>(kFidPendArmor, "MRO.esp");
            g_effAR = dh->LookupForm<RE::TESGlobal>(kFidEffAR, "MRO.esp");
            g_effDR = dh->LookupForm<RE::TESGlobal>(kFidEffDR, "MRO.esp");
            g_armorCapEna = dh->LookupForm<RE::TESGlobal>(kFidArmorCapEna, "MRO.esp");
            g_absorbEna = dh->LookupForm<RE::TESGlobal>(kFidAbsorbEna, "MRO.esp");
            SkillCapture::g_capturedSkills = dh->LookupForm<RE::TESGlobal>(kFidCapturedSkills, "MRO.esp");

            g_masteryEna = dh->LookupForm<RE::TESGlobal>(kFidMasteryEna, "MRO.esp");
            g_masteryGnt = dh->LookupForm<RE::TESGlobal>(kFidMasteryGnt, "MRO.esp");
            g_masteryCap = dh->LookupForm<RE::TESGlobal>(kFidMasteryCap, "MRO.esp");
            for (int i = 0; i < 5; ++i) {
                g_mLvl[i] = dh->LookupForm<RE::TESGlobal>(kFidMLBase + i, "MRO.esp");
                g_mRat[i] = dh->LookupForm<RE::TESGlobal>(kFidMRBase + i, "MRO.esp");
                g_xpm[i] = dh->LookupForm<RE::TESGlobal>(kFidXpmBase + i, "MRO.esp");
            }
        }
        // Sink Papyrus's MRO_MasteryBanner so every level-up — native
        // weapon/armor AND Papyrus-side magic/craft/speech — shows the same
        // vanilla-styled banner + chime through one path.
        if (auto* mc = SKSE::GetModCallbackEventSource()) {
            mc->AddEventSink(MasteryXP::BannerSink::GetSingleton());
            spdlog::info("BannerSink registered for {}", kEvtBanner);
        } else {
            spdlog::warn("BannerSink: no ModCallbackEventSource — level-up banner disabled");
        }
        // Capstone re-check when the magic menu closes (new master spells).
        if (auto* ui = RE::UI::GetSingleton()) {
            ui->AddEventSink(Capstones::MenuSink::GetSingleton());
            spdlog::info("Capstone MenuSink registered (MagicMenu close)");
        }
        // Player spell casts -> Papyrus magic XP, filtered natively.
        if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
            holder->AddEventSink<RE::TESSpellCastEvent>(MasteryXP::CastSink::GetSingleton());
            spdlog::info("CastSink registered (native spell-cast filter)");
        }
        // Weapon-XP and armor-XP ride the DR weapon-hit thunk (same site), so
        // they are live exactly when the DR hook is.
        AssertHandshake(g_nativeDR, g_drHookLive, "MRO_G_NativeDR", "data-loaded");
        AssertHandshake(g_nativeAbsorb, g_absorbHookLive, "MRO_G_NativeAbsorb", "data-loaded");
        AssertHandshake(g_nativeWeaponXP, g_drHookLive, "MRO_G_NativeWeaponXP", "data-loaded");
        AssertHandshake(g_nativeArmorXP, g_drHookLive, "MRO_G_NativeArmorXP", "data-loaded");

        if (auto* console = RE::ConsoleLog::GetSingleton()) {
            console->Print("MRO native v%s loaded (DR hook: %s, absorb hook: %s)",
                           kPluginVersion,
                           g_drHookLive ? "ACTIVE" : "off",
                           g_absorbHookLive ? "ACTIVE" : "off");
        }
        break;
    }
    // GlobalVariable values live in the savegame: loading a save (or
    // starting a new game) restores whatever the save last stored,
    // silently clobbering the kDataLoaded write above. Re-assert the
    // handshake after every load or the Papyrus ladder thinks it is
    // still in control (v0.7.0 field bug, 2026-07-04).
    case SKSE::MessagingInterface::kPostLoadGame:
    case SKSE::MessagingInterface::kNewGame:
        AssertHandshake(g_nativeDR, g_drHookLive, "MRO_G_NativeDR", "post-load");
        AssertHandshake(g_nativeAbsorb, g_absorbHookLive, "MRO_G_NativeAbsorb", "post-load");
        AssertHandshake(g_nativeWeaponXP, g_drHookLive, "MRO_G_NativeWeaponXP", "post-load");
        AssertHandshake(g_nativeArmorXP, g_drHookLive, "MRO_G_NativeArmorXP", "post-load");
        // Drive the once-per-load bonus reconcile that replaces the 30s tick.
        MasteryXP::SendModEvent(kEvtGameLoaded, 0.0f);
        // Slot writes are runtime-only, so every load starts from vanilla
        // BothHands and the capstones must re-assert against the restored
        // mastery globals.
        Capstones::Apply();
        SKSE::GetTaskInterface()->AddTask([]() { PhysicalDR::PublishPlayerStatus(); });
        // Session semantics for the capture state: the bitmask global is
        // save-persisted, so clear stale bits and re-seed the grant EMAs.
        if (SkillCapture::g_capturedSkills) {
            SkillCapture::g_capturedSkills->value = 0.0f;
        }
        for (auto& ema : SkillCapture::g_emaGrant) {
            ema = 0.0f;
        }
        break;
    default:
        break;
    }
}

}  // namespace

SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    SKSE::Init(skse);
    REL::IDDatabase::RequireMitTableRevision(5);  // the 1.7.104 id table this was written against
    SetupLog();

    const auto gameVersion = REL::Module::get().version();
    spdlog::info("MRO native v{} loading; runtime {}", kPluginVersion, gameVersion.string());
    Sites::LogRuntime();

    ReadIni();
    SKSE::AllocTrampoline(192);  // DR + absorb + skill-capture call thunks
    if (g_drHookWanted) {
        g_drHookLive = PhysicalDR::Install();
    }
    if (g_absorbHookWanted) {
        g_absorbHookLive = Absorb::Install();
    }
    SkillCapture::Install();

    SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
    return true;
}

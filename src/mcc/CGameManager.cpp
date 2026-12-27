#include "CGameManager.h"

#include "common.h"
#include "mcc/mcc.h"
#include "mcc/settings/MenuSettings.h"
#include "log/MatchLog.h"
#include "mcc/splitscreen/Splitscreen.h"
#include "filesystem/Filesystem.h"

#include <atomic>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <cstdio>
#include <guiddef.h>
#include <combaseapi.h>
#include <thread>
#include <chrono>

static struct ProfileContainer_t {CGameManager::Profile_t profiles[4]; ProfileContainer_t();} container;

CGameManager::Profile_t* CGameManager::get_profile(int index) {
    // Bounds check to prevent out-of-bounds access
    if (index < 0 || index >= 4)
        return nullptr;
    return container.profiles + index;
}

// Initialize default Xbox controller mapping for standard Halo controls
static void InitializeDefaultMapping(CGamepadMapping& mapping) {
    // Set all to None (unbound) first
    for (int i = 0; i < 66; i++) {
        mapping.actions[i] = CGamepadMapping::None;
    }

    // Standard Xbox Halo controls - only bind the essential actions
    mapping.actions[0]  = CGamepadMapping::A;             // Jump
    mapping.actions[1]  = CGamepadMapping::LeftShoulder;  // Switch Grenades
    mapping.actions[2]  = CGamepadMapping::X;             // Action/Interact
    mapping.actions[3]  = CGamepadMapping::RightShoulder; // Reload Right Weapon
    mapping.actions[4]  = CGamepadMapping::Y;             // Change Weapon
    mapping.actions[13] = mapping.actions[3];             // Swap/Reload Left Weapon (defaults to Reload Right Weapon)
    mapping.actions[5]  = CGamepadMapping::B;             // Melee
    mapping.actions[6]  = CGamepadMapping::DpadUp;        // Toggle Flashlight
    mapping.actions[7]  = CGamepadMapping::LeftTrigger;   // Throw Grenade
    mapping.actions[49] = mapping.actions[7];             // Use Left Weapon
    mapping.actions[28] = mapping.actions[7];             // Thrust
    mapping.actions[24] = mapping.actions[7];             // Vehicle Function 1
    mapping.actions[8]  = CGamepadMapping::RightTrigger;  // Use Right Weapon (Shoot)
    mapping.actions[9]  = CGamepadMapping::LeftThumb;     // Crouch
    mapping.actions[21] = mapping.actions[9];             // Vehicle Function 2
    mapping.actions[10] = CGamepadMapping::RightThumb;    // Player Zoom
    mapping.actions[20] = CGamepadMapping::Back;          // Multiplayer Scoreboard
    mapping.actions[22] = mapping.actions[0];             // Vehicle Function 3 (mirrors Jump)

    // Player Move Forward/Backward/Left/Right (H1A) stay unbound — movement is
    // handled by the analog stick, not the D-Pad.
    mapping.actions[16] = CGamepadMapping::None;
    mapping.actions[17] = CGamepadMapping::None;
    mapping.actions[18] = CGamepadMapping::None;
    mapping.actions[19] = CGamepadMapping::None;
}

ProfileContainer_t::ProfileContainer_t() {
    __int64 guid[2];
    const int controller_map[4] {0, 1, 2, 3};
    memset(this, 0, sizeof(ProfileContainer_t));

    CoCreateGuid((GUID*)guid);
    auto id = guid[0] ^ guid[1];

    for (int i = 0; i < 4; i++) {
        profiles[i].controller_index = controller_map[i];
        profiles[i].id = id + i;
        swprintf(profiles[i].name, L"Player %d", i + 1);

        // Initialize with standard Xbox Halo controls
        InitializeDefaultMapping(profiles[i].mapping);
    }
}

CGameManager* pGameManager;
CGameManager::FunctionTable CGameManager::ppOriginal;

bool CGameManager::Initialize(CGameManager* mng) {
    pGameManager = mng;
    return AlphaRing::Hook::Detour({
        {pGameManager->table->get_player_profile, get_player_profile, (void**)&ppOriginal.get_player_profile},
        {pGameManager->table->get_key_state, get_key_state, (void**)&ppOriginal.get_key_state},
        {pGameManager->table->get_xbox_user_id, get_xbox_user_id, (void**)&ppOriginal.get_xbox_user_id},
        {pGameManager->table->set_vibration, set_vibration, (void**)&ppOriginal.set_vibration},
        {pGameManager->table->retrive_gamepad_mapping, retrive_gamepad_mapping, (void**)&ppOriginal.retrive_gamepad_mapping},
        {pGameManager->table->set_state, set_state, (void**)&ppOriginal.set_state},
        {pGameManager->table->game_restart, game_restart, (void**)&ppOriginal.game_restart},
        {pGameManager->table->game_setup, game_setup, (void**)&ppOriginal.game_setup},
        {pGameManager->table->get_hud_element_anchor, get_hud_element_anchor, (void**)&ppOriginal.get_hud_element_anchor},
        {pGameManager->table->get_hud_element_transform, get_hud_element_transform, (void**)&ppOriginal.get_hud_element_transform},
        {pGameManager->table->transform_hud_color, transform_hud_color, (void**)&ppOriginal.transform_hud_color},
    });
}

__int64 CGameManager::get_xuid(int index) {
    __int64 result;

    // Bounds check
    if (index < 0 || index >= 4)
        return 0;

    if (index)
        return container.profiles[index].id;
    else
        return pGameManager->ppOriginal.get_xbox_user_id(pGameManager, &result, nullptr, 0, index) ? result : 0;
}

CInputDevice *CGameManager::get_controller(int index) {
    auto mng = DeviceManager();
    auto setting = AlphaRing::Global::MCC::Splitscreen();
    auto profile = get_profile(index);

    // Null checks to prevent crashes
    if (mng == nullptr || setting == nullptr || profile == nullptr)
        return nullptr;

    auto controller_index = profile->controller_index;

    if ((!index && setting->b_player0_use_km) || controller_index >= 4 || controller_index < 0)
        return nullptr;

    return mng->p_input_device[controller_index];
}

int CGameManager::get_index(__int64 xuid) {
    for (int i = 1; i < 4; ++i)
        if (container.profiles[i].id == xuid)
            return i;
    return 0;
}

// Playlist research probe: saves a copy of CGameGlobal::game_data next to the DLL.
static void dump_game_data(const char* stage) {
    static std::atomic<int> s_count{0};
    // Dumps are only written while a file called capture.on sits next to the DLL.
    if (!std::ifstream(AlphaRing::Filesystem::ModuleFile("capture.on"))) return;
    if (!g_ppGameGlobal || !*g_ppGameGlobal) {
        LOG_INFO("[Probe] {}: no GameGlobal", stage);
        return;
    }
    std::vector<char> copy(sizeof(CGameGlobal::GameData));
    SIZE_T read = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), &(*g_ppGameGlobal)->game_data, copy.data(), copy.size(), &read)) {
        LOG_INFO("[Probe] {}: read failed", stage);
        return;
    }
    char name[96];
    snprintf(name, sizeof(name), "probe_%llu_%02d_%s.bin",
             (unsigned long long)GetTickCount64(), s_count++, stage);
    std::ofstream(AlphaRing::Filesystem::ModuleFile(name), std::ios::binary).write(copy.data(), read);
    LOG_INFO("[Probe] wrote {}", name);
}

// Playlist research: copies ranges of a saved probe over game_data, if that file is next to the DLL.
struct SwapRange { size_t begin, end; };

static void swap_from(const char* file_name, std::initializer_list<SwapRange> ranges) {
    std::ifstream file(AlphaRing::Filesystem::ModuleFile(file_name), std::ios::binary);
    if (!file || !g_ppGameGlobal || !*g_ppGameGlobal) return;
    std::vector<char> donor((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (donor.size() != sizeof(CGameGlobal::GameData)) {
        LOG_INFO("[Swap] {}: wrong file size {}", file_name, donor.size());
        return;
    }
    char* live = (char*)&(*g_ppGameGlobal)->game_data;
    for (auto& r : ranges) {
        SIZE_T written = 0;
        BOOL ok = WriteProcessMemory(GetCurrentProcess(), live + r.begin, donor.data() + r.begin, r.end - r.begin, &written);
        LOG_INFO("[Swap] {} 0x{:X} to 0x{:X}: {}", file_name, r.begin, r.end, ok ? "written" : "failed");
    }
}

// playlist.txt: one entry per line, "map.bin, gametype.bin[, rounds=N|playlist][, time=N]".
// A gametype file that does not exist (for example "lobby") keeps the lobby's gametype.
static std::atomic<size_t> s_round{0};
static std::atomic<bool> s_round_played{false};

//PARSE_BEGIN
struct Entry {
    std::string map, gametype;
    int rounds = -1; // -1 leaves the value alone, 0 means one per playlist entry
    int time = -1;   // minutes, 0 is unlimited
};

static std::string trim(const std::string& text) {
    const char* blank = " \t\r";
    size_t first = text.find_first_not_of(blank);
    if (first == std::string::npos) return std::string();
    return text.substr(first, text.find_last_not_of(blank) - first + 1);
}

static std::vector<Entry> read_playlist(std::istream& list) {
    std::vector<Entry> entries;
    for (std::string line; std::getline(list, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> fields;
        std::stringstream parts(line);
        for (std::string part; std::getline(parts, part, ',');) fields.push_back(trim(part));
        if (fields.size() < 2) continue;
        Entry entry{fields[0], fields[1]};
        for (size_t f = 2; f < fields.size(); ++f) {
            size_t equals = fields[f].find('=');
            if (equals == std::string::npos) continue;
            std::string key = trim(fields[f].substr(0, equals));
            std::string value = trim(fields[f].substr(equals + 1));
            bool number = !value.empty() && value.size() < 4 && value.find_first_not_of("0123456789") == std::string::npos;
            int n = number ? std::stoi(value) : -1;
            if (key == "rounds" && value == "playlist") entry.rounds = 0;
            else if (key == "rounds" && n >= 1 && n <= 30) entry.rounds = n;
            else if (key == "time" && n >= 0 && n <= 60) entry.time = n;
        }
        entries.push_back(entry);
    }
    return entries;
}
//PARSE_END

// Offsets found by changing one setting at a time and comparing captures.
static constexpr size_t kTimeLimitOffset = 0x5BE;
static constexpr size_t kRoundLimitOffset = 0x5BF;

static void write_setting(size_t offset, int value) {
    char byte = (char)value;
    SIZE_T written = 0;
    char* live = (char*)&(*g_ppGameGlobal)->game_data;
    BOOL ok = WriteProcessMemory(GetCurrentProcess(), live + offset, &byte, 1, &written);
    LOG_INFO("[Playlist] setting 0x{:X} = {}: {}", offset, value, ok ? "written" : "failed");
}

static void apply_playlist() {
    if (!g_ppGameGlobal || !*g_ppGameGlobal || (*g_ppGameGlobal)->current_game != CGameGlobal::HaloReach) return;
    std::ifstream list(AlphaRing::Filesystem::ModuleFile("playlist.txt"));
    std::vector<Entry> entries = read_playlist(list);
    if (entries.empty()) return;
    size_t index = s_round % entries.size();
    const Entry& entry = entries[index];
    LOG_INFO("[Playlist] entry {} of {}", index + 1, entries.size());
    swap_from(entry.map.c_str(),
              {{0x10, 0x18}, {0x306, 0x308}, {0x1D310, 0x1D328}, {0x1D334, 0x1D338}, {0x1D5BC, 0x1D5C4}});
    swap_from(entry.gametype.c_str(), {{0x314, 0xED00}, {0x1CF68, 0x1D0D4}});
    // Overrides go last so they win over the saved gametype.
    if (entry.rounds == 0) write_setting(kRoundLimitOffset, entries.size() > 30 ? 30 : (int)entries.size());
    if (entry.rounds > 0) write_setting(kRoundLimitOffset, entry.rounds);
    if (entry.time >= 0) write_setting(kTimeLimitOffset, entry.time);
}

void CGameManager::set_state(CGameManager *self, eState state) {
    static std::atomic<int> s_last_state{-1};
    if (s_last_state.exchange((int)state) != (int)state) {
        MATCH_LOG("set_state {} (caller {})", (int)state, AlphaRing::MatchLog::Describe(_ReturnAddress()));
        if (state == Running) {
            s_round_played = true;
            dump_game_data("running");
        }
        // Move on once a match that actually ran is closed. In match restarts keep the same round.
        if ((state == Exit || state == Exiting) && s_round_played.exchange(false)) {
            ++s_round;
            LOG_INFO("[Playlist] match closed, next round queued");
        }
    }
    track_state(state);
    return ppOriginal.set_state(self, state);
}

static void log_match_settings(const char* when) {
    auto p_setting = AlphaRing::Global::MCC::Splitscreen();
    auto* gg = GameGlobal();
    MATCH_LOG("{}: game={} override={} player_count={} p1_km={} use_p1_profile={} override_profile={} in_game={}",
              when, gg ? (int)gg->current_game : -1, p_setting->b_override, p_setting->player_count,
              p_setting->b_player0_use_km, p_setting->b_use_player0_profile, p_setting->b_override_profile,
              MCC::IsInGame());
}

void CGameManager::apply_profiles() {
    auto p_mng = GameManager();
    if (!MCC::IsInGame() || !p_mng)
        return;
    // Always use player 0's real XUID — fake XUIDs for players 1-3 are unknown to the original game functions
    auto xuid = get_xuid(0);
    if (!xuid)
        return;
    auto* base_profile = p_mng->ppOriginal.get_player_profile(p_mng, xuid);
    auto* base_mapping  = p_mng->ppOriginal.retrive_gamepad_mapping(p_mng, xuid);
    if (!base_profile || !base_mapping)
        return;
    for (int i = 0; i < 4; ++i) {
        auto profile = get_profile(i);
        if (profile) {
            memcpy(&profile->profile, base_profile, sizeof(CUserProfile));
            memcpy(&profile->mapping,  base_mapping,  sizeof(CGamepadMapping));
            MCC::Splitscreen::ApplySpecies(i, profile->profile);
        }
    }
}

// Events some engines can't take while a match is still being set up, so they
// are sent once it is running instead:
// - The settings reload makes the engine run its match setup again; Halo 2 and
//   Halo 4 break a starting match on it (Halo 4 ends it ~9 s in, one player
//   placing "-1th").
// - Team changes: H2A ends a starting match on them at once, and Halo 4 is
//   treated the same until shown otherwise. ApplyAll(true) leaves these two
//   games' teams out, and they are sent here.
// Only the latest pending batch fires, and only while a match is still on.
static std::atomic<unsigned> s_deferred_generation{0};

static void send_after_match_start(DWORD delay_ms, bool teams, bool reload) {
    unsigned generation = ++s_deferred_generation;
    MATCH_LOG("deferred {} ms (#{}): teams={} load_setting={}", delay_ms, generation, teams, reload);
    std::thread([generation, delay_ms, teams, reload]() {
        Sleep(delay_ms);
        if (generation != s_deferred_generation.load()) {
            MATCH_LOG("deferred #{} dropped: a newer one is pending", generation);
            return;
        }
        if (!MCC::IsInGame()) {
            MATCH_LOG("deferred #{} dropped: no match running", generation);
            return;
        }
        MATCH_LOG("deferred #{} firing", generation);
        if (teams) {
            std::lock_guard lock(AlphaRing::MenuSettings::Mutex());
            for (int i = 0; i < 4; ++i)
                AlphaRing::MenuSettings::ApplyPlayerTeam(i); // skips players not in the match
        }
        auto* e = GameEngine();
        if (reload && e) {
            MATCH_LOG("load_setting (deferred #{})", generation);
            e->load_setting();
        }
    }).detach();
}

static void apply_menu_settings() {
    AlphaRing::MenuSettings::ApplyAll(true);

    auto* gg = GameGlobal();
    auto game = gg ? gg->current_game : CGameGlobal::Halo3;
    bool late_teams  = game == CGameGlobal::Halo4 || game == CGameGlobal::GroundHog;
    bool late_reload = game == CGameGlobal::Halo2 || game == CGameGlobal::Halo4;

    if (!late_reload) {
        if (auto* engine = GameEngine()) {
            MATCH_LOG("load_setting");
            engine->load_setting();
        } else {
            MATCH_LOG("load_setting skipped: no engine");
        }
    }
    if (late_teams || late_reload)
        send_after_match_start(game == CGameGlobal::GroundHog ? 5000 : 10000, late_teams, late_reload);
}

static bool ShouldThrottleApply() {
    using clock = std::chrono::steady_clock;
    static clock::time_point s_last_apply{};
    constexpr auto k_min_interval = std::chrono::milliseconds(250);

    auto now = clock::now();
    bool first_call = s_last_apply.time_since_epoch().count() == 0;
    if (!first_call && (now - s_last_apply) < k_min_interval)
        return true;

    s_last_apply = now;
    return false;
}

void *CGameManager::game_restart(CGameManager *self, int type, const char *reason) {
    end_session();
    AlphaRing::MatchLog::NewMatch();
    MATCH_LOG("game_restart enter: type={} reason=\"{}\" (caller {})", type, reason ? reason : "<null>",
              AlphaRing::MatchLog::Describe(_ReturnAddress()));
    log_match_settings("game_restart before");
    auto result = ppOriginal.game_restart(self, type, reason);
    if (!ShouldThrottleApply()) {
        apply_profiles();
        apply_menu_settings();
        log_match_settings("game_restart applied");
    } else {
        MATCH_LOG("game_restart: apply throttled");
    }
    return result;
}

char __fastcall CGameManager::game_setup(CGameManager* self, void* a2) {
    AlphaRing::MatchLog::NewMatch();
    MATCH_LOG("game_setup enter (caller {})", AlphaRing::MatchLog::Describe(_ReturnAddress()));
    log_match_settings("game_setup before");
    apply_playlist();
    char result = ppOriginal.game_setup(self, a2);
    MATCH_LOG("game_setup original returned {}", (int)result);
    dump_game_data("setup");
    if (!ShouldThrottleApply()) {
        apply_profiles();
        apply_menu_settings();
        log_match_settings("game_setup applied");
    } else {
        MATCH_LOG("game_setup: apply throttled");
    }
    return result;
}

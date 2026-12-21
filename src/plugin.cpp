#include <vise.hpp>
#include <vise_game.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kNearbyPedLimit = 32;
constexpr std::size_t kNearbyPedArrayEntriesOffset = 0x28;
constexpr float kMinimumBuffRegenRate = 0.0001f;
constexpr float kMaximumBuffRegenRate = 10.0f;
constexpr double kNpcScanIntervalSeconds = 0.25;
constexpr double kPlayerRestrictionPollIntervalSeconds = 0.25;
constexpr double kHeatRadiusPollIntervalSeconds = 0.25;
constexpr double kDebugStatusIntervalSeconds = 5.0;
constexpr uint16_t kRequiredHostAbiMinor = 1;
constexpr int32_t kPedCanSprintInInterior = 535;
constexpr int32_t kPedEnableShopSpeedRestrictions = 507;
constexpr int32_t kMeleeDamageType = 2;

struct Settings {
    float day_multiplier = 1.0f;
    float night_multiplier = 1.0f;
    bool witness = false;
    bool report = false;
    bool law_detection = false;
    bool law_reaction = false;
    bool law_ignore = false;
    bool police_ignore = false;
    bool npc_crime_ignore = false;
    bool sprint_everywhere = false;
    bool buff_heal = false;
    bool buff_stamina = false;
    bool npc_buff_heal = false;
    float npc_buff_damage_multiplier = 1.0f;
    float buff_heal_rate = 1.0f;
    float buff_stamina_rate = 1.0f;
    float npc_buff_heal_rate = 1.0f;
    bool debug = false;
    float heat_radius_multiplier = 1.0f;
    enum class NpcCombatMode {
        Off = 0,
        On = 1,
    } npc_combat_mode = NpcCombatMode::Off;
};

struct IncidentRadius {
    int32_t id = 0;
    float original_radius = 0.0f;
    bool logged_apply_success = false;
    bool logged_apply_failure = false;
    bool logged_readback_mismatch = false;
};

struct NpcCombatOverride {
    vise::NativeHandle ped{};
    bool original_always_fight = false;
    bool original_disable_flee = false;
    bool original_always_equip_best_weapon = false;
    bool original_blind_fire_in_cover = false;
    bool original_can_charge = false;
    bool original_disable_bullet_reactions = false;
    bool original_perfect_accuracy = false;
    bool original_use_cover = false;
    bool original_infinite_clips = false;
    bool original_no_critical_hits = false;
    int32_t original_accuracy = 0;
    int32_t original_combat_movement = 0;
    int32_t original_combat_range = 0;
    double combat_task_remaining_seconds = 0.0;
};

struct NpcHealthSnapshot {
    vise::NativeHandle ped{};
    int32_t health = 0;
    float recovery_per_second = 0.0f;
    float regen_accumulator = 0.0f;
};

struct PlayerRestrictionOverrides {
    vise::NativeHandle ped{};
    bool captured_sprint_flag = false;
    bool original_can_sprint_interior = false;
    bool captured_shop_speed_flag = false;
    bool original_shop_speed_restrictions = true;
    double poll_elapsed = 0.0;
};

struct ModState {
    vise::Host host{nullptr};
    vise_handle_t tick_handle{};
    Settings settings{};
    fs::path config_path{};
    fs::path log_path{};
    bool logged_native_status = false;
    bool logged_active = false;
    bool logged_player_wait = false;
    bool logged_tick_error = false;
    bool logged_debug_io_error = false;

    bool clock_baseline_saved = false;
    bool clock_was_changed = false;
    bool logged_clock_failure = false;
    bool logged_clock_reassertion = false;
    int32_t original_ms_per_game_minute = 0;
    int32_t last_ms_per_game_minute = 0;
    bool last_clock_was_night = false;
    bool clock_state_applied = false;

    vise::NativeHandle player_ped{};
    PlayerRestrictionOverrides player_restrictions{};
    std::array<IncidentRadius, 3> incident_radii{};
    std::vector<NpcHealthSnapshot> npc_health_snapshots{};
    std::vector<NpcCombatOverride> npc_combat_overrides{};
    double npc_scan_elapsed = 0.0;
    double heat_radius_poll_elapsed = 0.0;
    double debug_status_elapsed = 0.0;
    double npc_buff_damage_elapsed = 0.0;
    double player_settings_elapsed = 1.0;
    bool player_settings_applied = false;
    bool logged_health_regen = false;
    bool logged_stamina_regen = false;
    bool logged_health_write_failure = false;
    bool logged_stamina_write_failure = false;
    bool logged_sprint_flag_failure = false;
    bool logged_shop_speed_flag_failure = false;
    bool npc_buff_damage_applied = false;
    bool logged_npc_buff_damage_failure = false;
    bool heat_incidents_were_active = false;
    bool heat_status_logged = false;

    int32_t last_health = -1;
    float health_recovery_per_second = 0.0f;
    float health_regen_accumulator = 0.0f;
    float last_stamina = -1.0f;
    float stamina_recovery_per_second = 0.0f;
    float stamina_regen_accumulator = 0.0f;
};

ModState g_state{};
const char g_module_anchor = 0;

bool host_supports_required_abi(const vise_host_api_v1* host) noexcept
{
    // The plugin only uses the append-only ABI 1.1 prefix, not every slot in
    // the newer SDK header used to build it.
    constexpr std::size_t required_size =
        offsetof(vise_host_api_v1, invoke_native) +
        sizeof(((vise_host_api_v1*)nullptr)->invoke_native);
    return host != nullptr && host->size >= required_size &&
           host->abi_major == VISE_ABI_MAJOR &&
           host->abi_minor >= kRequiredHostAbiMinor;
}

std::string trim(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string lowercase(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

bool parse_bool(std::string value, bool& result)
{
    value = lowercase(trim(std::move(value)));
    if (value == "on" || value == "true" || value == "1") {
        result = true;
        return true;
    }
    if (value == "off" || value == "false" || value == "0") {
        result = false;
        return true;
    }
    return false;
}

bool parse_float(std::string_view value, float& result)
{
    const std::string text = trim(std::string(value));
    if (text.empty())
        return false;
    char* end = nullptr;
    const float parsed = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0' || !std::isfinite(parsed))
        return false;
    result = parsed;
    return true;
}

void log_message(vise_log_level_t level, std::string_view message) noexcept
{
    if (g_state.host)
        g_state.host.log(level, message);
}

void debug_log(std::string_view message) noexcept
{
    if (!g_state.settings.debug || g_state.log_path.empty())
        return;

    try {
        std::ofstream output(g_state.log_path, std::ios::app);
        if (!output) {
            if (!g_state.logged_debug_io_error) {
                g_state.logged_debug_io_error = true;
                log_message(VISE_LOG_WARN, "unannoyance: couldn't write debug log");
            }
            return;
        }

        SYSTEMTIME now{};
        GetLocalTime(&now);
        output << now.wYear << '-' << now.wMonth << '-' << now.wDay << ' '
               << now.wHour << ':' << now.wMinute << ':' << now.wSecond << '.'
               << now.wMilliseconds << " " << message << '\n';
        if (!output && !g_state.logged_debug_io_error) {
            g_state.logged_debug_io_error = true;
            log_message(VISE_LOG_WARN, "unannoyance: couldn't finish writing debug log");
        }
    } catch (...) {
        if (!g_state.logged_debug_io_error) {
            g_state.logged_debug_io_error = true;
            log_message(VISE_LOG_WARN, "unannoyance: debug logging failed");
        }
    }
}

void start_debug_log() noexcept
{
    if (!g_state.settings.debug || g_state.log_path.empty())
        return;

    try {
        std::ofstream output(g_state.log_path, std::ios::trunc);
        if (!output) {
            g_state.logged_debug_io_error = true;
            log_message(VISE_LOG_WARN, "unannoyance: couldn't create debug log");
            return;
        }
        output.close();
        debug_log("debug logging enabled");
    } catch (...) {
        g_state.logged_debug_io_error = true;
        log_message(VISE_LOG_WARN, "unannoyance: couldn't create debug log");
    }
}

void log_bad_setting(std::string_view key)
{
    std::string message = "unannoyance: invalid INI value for ";
    message.append(key);
    message.append("; using the default");
    log_message(VISE_LOG_WARN, message);
}

fs::path config_file_path()
{
    HMODULE module = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (GetModuleHandleExA(flags, &g_module_anchor, &module)) {
        std::array<wchar_t, 32768> path{};
        const DWORD length = GetModuleFileNameW(module, path.data(),
                                                static_cast<DWORD>(path.size()));
        if (length > 0 && length < path.size())
            return fs::path(path.data()).parent_path() / L"unannoyance.ini";
    }
    return fs::current_path() / L"plugins" / L"unannoyance.ini";
}

void write_default_config(const fs::path& path)
{
    std::ofstream output(path);
    if (!output)
        return;
    output << "[unannoyance]\n"
              "; Daytime game-clock speed multiplier. Range 1-10; 1 is normal speed.\n"
              "; Default: 1. Recommended: 3 (current LMB configuration).\n"
              "daymultiplier=1\n"
              "; Nighttime game-clock speed multiplier. Range 1-10; 1 is normal speed.\n"
              "; Default: 1. Recommended: 5 (current LMB configuration).\n"
              "nightmultiplier=1\n"
              "; All toggles use 0=off and 1=on. These law controls are independent.\n"
              "; witness prevents nearby NPCs from witnessing crimes against the player.\n"
              "; Default: 0. Recommended: 1 (current LMB configuration).\n"
              "witness=0\n"
              "; report suppresses witness-generated reports only; direct law reports\n"
              "; and detections can still occur unless lawdetection is enabled.\n"
              "; Default: 0. Recommended: 1 (current LMB configuration).\n"
              "report=0\n"
              "; lawdetection suppresses direct law-system crime detections and may\n"
              "; prevent wanted stars. Default: 0. Recommended: 0.\n"
              "lawdetection=0\n"
              "; lawreaction suppresses law-enforcement reactions to the player.\n"
              "; Default: 0. Recommended: 0.\n"
              "lawreaction=0\n"
              "; lawignore makes law enforcement ignore the player. This can prevent\n"
              "; wanted responses. Default: 0. Recommended: 0.\n"
              "lawignore=0\n"
              "; policeignore makes police ignore the player, including crimes\n"
              "; committed directly against them. Default: 0. Recommended: 0.\n"
              "policeignore=0\n"
              "; npccrimeignore makes NPCs ignore crimes committed by the player.\n"
              "; Default: 0. Recommended: 0.\n"
              "npccrimeignore=0\n"
              "; 0 keeps normal movement restrictions; 1 allows interior sprinting\n"
              "; and removes shop movement-speed restrictions. Default: 0.\n"
              "; Recommended: 1 (current LMB configuration).\n"
              "sprinteverywhere=0\n"
              "; Multiplier for incoming melee-type damage to the player, including\n"
              "; NPC and animal attacks. Range 1-10; 1 is normal, 3 is triple damage.\n"
              "; Only the player's incoming melee defense is changed. Default: 1.\n"
              "; Recommended: 3 (current LMB configuration).\n"
              "npcbuffdamage=1\n"
              "; 0 keeps normal health recovery; 1 restores health after observed\n"
              "; loss, even while health is still decreasing. Default: 0.\n"
              "; Recommended: 1 (current LMB configuration).\n"
              "buffheal=0\n"
              "; 0 keeps normal stamina recovery; 1 restores stamina after observed\n"
              "; loss, even while stamina is still decreasing. Default: 0.\n"
              "; Recommended: 1 (current LMB configuration).\n"
              "buffstamina=0\n"
              "; Independent recovery-rate multipliers, range 0.0001-10. At 1, the\n"
              "; plugin restores 100% of the observed loss pace. 0.0001 is 0.01%.\n"
              "; Default: 1. Recommended health rate: 0.01.\n"
              "buffhealrate=1\n"
              "; Default: 1. Recommended stamina rate: 0.04.\n"
              "buffstaminarate=1\n"
              "; 0 disables NPC health recovery; 1 regenerates nearby NPC health\n"
              "; after observed damage. It cannot revive dead NPCs. Default: 0.\n"
              "; Recommended: 1 (current LMB configuration).\n"
              "npcbuffheal=0\n"
              "; NPC recovery-rate multiplier, range 0.0001-10; 1 matches observed\n"
              "; health loss. Default: 1. Recommended: 1.\n"
              "npcbuffhealrate=1\n"
              "; Wanted-incident search-radius multiplier, range 0.1-10; 1 is normal\n"
              "; and 0.1 is one tenth of the normal radius. Default: 1.\n"
              "; Recommended: 0.1 (current LMB configuration).\n"
              "smallerheatradius=1\n"
              "; 0 disables the NPC combat profile. 1 strengthens only NPCs already\n"
              "; fighting the player (movement, charge, cover, blocking, accuracy,\n"
              "; clips, flinch and critical-hit resistance). It cannot force NPCs to\n"
              "; attack or guarantee dodges/counters. Default: 0. Recommended: 1.\n"
              "npccombat=0\n"
              "; 0 disables debug logging; 1 recreates unannoyance.log beside this INI\n"
              "; and logs status/native-call results. Default: 0. Recommended: 0.\n"
              "debug=0\n";
}

float parse_bounded_float(std::string_view key, std::string_view value, float min_value,
                          float max_value, float default_value)
{
    float parsed = 0.0f;
    if (!parse_float(value, parsed)) {
        log_bad_setting(key);
        return default_value;
    }
    if (parsed < min_value || parsed > max_value) {
        std::string message = "unannoyance: ";
        message.append(key);
        message.append(" is outside its supported range; clamping it");
        log_message(VISE_LOG_WARN, message);
    }
    return std::clamp(parsed, min_value, max_value);
}

Settings load_settings(const fs::path& path)
{
    Settings settings{};
    bool witness_explicitly_configured = false;
    bool report_explicitly_configured = false;
    bool heal_rate_explicitly_configured = false;
    bool stamina_rate_explicitly_configured = false;
    std::ifstream input(path);
    if (!input) {
        write_default_config(path);
        log_message(VISE_LOG_WARN, "unannoyance: couldn't read INI; using defaults");
        return settings;
    }

    for (std::string line; std::getline(input, line);) {
        const auto comment = line.find_first_of(";#");
        if (comment != std::string::npos)
            line.erase(comment);
        line = trim(std::move(line));
        if (line.empty() || (line.front() == '[' && line.back() == ']'))
            continue;
        const auto separator = line.find('=');
        if (separator == std::string::npos)
            continue;

        const std::string key = lowercase(trim(line.substr(0, separator)));
        const std::string value = trim(line.substr(separator + 1));
        if (key == "daymultiplier") {
            settings.day_multiplier =
                parse_bounded_float(key, value, 1.0f, 10.0f, settings.day_multiplier);
        } else if (key == "nightmultiplier") {
            settings.night_multiplier =
                parse_bounded_float(key, value, 1.0f, 10.0f, settings.night_multiplier);
        } else if (key == "smallerheatradius") {
            settings.heat_radius_multiplier =
                parse_bounded_float(key, value, 0.1f, 10.0f,
                                    settings.heat_radius_multiplier);
        } else if (key == "npcbuffdamage") {
            settings.npc_buff_damage_multiplier =
                parse_bounded_float(key, value, 1.0f, 10.0f,
                                    settings.npc_buff_damage_multiplier);
        } else if (key == "npccombat") {
            const std::string mode = lowercase(trim(value));
            if (mode == "off" || mode == "0") {
                settings.npc_combat_mode = Settings::NpcCombatMode::Off;
            } else if (mode == "on" || mode == "1") {
                settings.npc_combat_mode = Settings::NpcCombatMode::On;
            } else {
                log_bad_setting(key);
            }
        } else if (key == "buffhealrate" || key == "buffstaminarate" ||
                   key == "npcbuffhealrate" || key == "buffregenrate") {
            const float rate = parse_bounded_float(
                key, value, kMinimumBuffRegenRate, kMaximumBuffRegenRate, 1.0f);
            if (key == "npcbuffhealrate") {
                settings.npc_buff_heal_rate = rate;
            } else if (key == "buffregenrate") {
                if (!heal_rate_explicitly_configured)
                    settings.buff_heal_rate = rate;
                if (!stamina_rate_explicitly_configured)
                    settings.buff_stamina_rate = rate;
            } else if (key == "buffhealrate") {
                settings.buff_heal_rate = rate;
                heal_rate_explicitly_configured = true;
            } else {
                settings.buff_stamina_rate = rate;
                stamina_rate_explicitly_configured = true;
            }
        } else if (key == "nowitness" || key == "witness" || key == "report" ||
                   key == "lawdetection" || key == "lawreaction" ||
                   key == "lawignore" || key == "policeignore" ||
                   key == "npccrimeignore" || key == "sprinteverywhere" ||
                   key == "buffheal" ||
                   key == "fasterhealregen" || key == "buffstamina" ||
                   key == "fasterstaminaregen" || key == "npcbuffheal" ||
                   key == "debug") {
            bool parsed = false;
            if (!parse_bool(value, parsed)) {
                log_bad_setting(key);
                continue;
            }
            if (key == "nowitness") {
                if (!witness_explicitly_configured)
                    settings.witness = parsed;
                if (!report_explicitly_configured)
                    settings.report = parsed;
            } else if (key == "witness") {
                settings.witness = parsed;
                witness_explicitly_configured = true;
            } else if (key == "report") {
                settings.report = parsed;
                report_explicitly_configured = true;
            } else if (key == "lawdetection") {
                settings.law_detection = parsed;
            } else if (key == "lawreaction") {
                settings.law_reaction = parsed;
            } else if (key == "lawignore") {
                settings.law_ignore = parsed;
            } else if (key == "policeignore") {
                settings.police_ignore = parsed;
            } else if (key == "npccrimeignore") {
                settings.npc_crime_ignore = parsed;
            } else if (key == "sprinteverywhere") {
                settings.sprint_everywhere = parsed;
            } else if (key == "buffheal" || key == "fasterhealregen")
                settings.buff_heal = parsed;
            else if (key == "buffstamina" || key == "fasterstaminaregen")
                settings.buff_stamina = parsed;
            else if (key == "npcbuffheal")
                settings.npc_buff_heal = parsed;
            else
                settings.debug = parsed;
        }
    }
    return settings;
}

bool copy_game_memory(uintptr_t address, void* destination, std::size_t bytes) noexcept
{
    if (address < 0x10000u || destination == nullptr || bytes == 0)
        return false;
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                             destination, bytes, &copied) != FALSE &&
           copied == bytes;
}

void apply_clock_multiplier(const vise::game::NativeInvoker& inv, bool is_night)
{
    if (!g_state.clock_baseline_saved) {
        const int32_t current =
            inv.call<int32_t>(vise::natives::CLOCK::GET_MILLISECONDS_PER_GAME_MINUTE);
        g_state.original_ms_per_game_minute =
            current > 0 ? current : vise::game::World::kDefaultMsPerGameMinute;
        g_state.clock_baseline_saved = true;
        debug_log("clock baseline ms/game-minute=" +
                  std::to_string(g_state.original_ms_per_game_minute));
    }

    const float multiplier = is_night ? g_state.settings.night_multiplier
                                      : g_state.settings.day_multiplier;
    const auto scaled = static_cast<int32_t>(std::lround(
        static_cast<double>(g_state.original_ms_per_game_minute) /
        static_cast<double>(multiplier)));
    const int32_t desired = std::max<int32_t>(scaled, 1);
    const int32_t current =
        inv.call<int32_t>(vise::natives::CLOCK::GET_MILLISECONDS_PER_GAME_MINUTE);
    const bool setting_changed = !g_state.clock_state_applied ||
                                 desired != g_state.last_ms_per_game_minute ||
                                 is_night != g_state.last_clock_was_night;
    if (current == desired)
        g_state.logged_clock_reassertion = false;
    if (setting_changed || desired != current) {
        if (!setting_changed && !g_state.logged_clock_reassertion) {
            g_state.logged_clock_reassertion = true;
            debug_log("clock readback differs: current=" + std::to_string(current) +
                      " desired=" + std::to_string(desired) +
                      "; reapplying configured pace");
        }
        const bool applied =
            inv.invoke_void(vise::natives::CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE,
                            desired);
        if (applied) {
            g_state.last_ms_per_game_minute = desired;
            g_state.last_clock_was_night = is_night;
            g_state.clock_state_applied = true;
            g_state.clock_was_changed = desired != g_state.original_ms_per_game_minute;
            g_state.logged_clock_failure = false;
            if (setting_changed) {
                debug_log(std::string("clock update succeeded: ") +
                          (is_night ? "night" : "day") + " multiplier=" +
                          std::to_string(multiplier) + " ms/game-minute=" +
                          std::to_string(desired));
            }
        } else {
            if (!g_state.logged_clock_failure) {
                g_state.logged_clock_failure = true;
                log_message(VISE_LOG_WARN, "unannoyance: couldn't apply clock multiplier");
                debug_log("clock update failed");
            }
        }
    }
}

void apply_law_settings(const vise::game::Law& law, vise::NativeHandle ped,
                        const Settings& settings, bool enabled) noexcept
{
    const auto apply = [enabled](std::string_view name, auto&& setter) {
        const bool succeeded = setter();
        debug_log(std::string(name) + (enabled ? (succeeded ? " enabled" : " FAILED")
                                               : (succeeded ? " restored" : " restore FAILED")));
    };
    if (settings.witness)
        apply("witness suppression", [&] {
            return law.suppress_witnesses_for_ped(ped, enabled);
        });
    if (settings.report)
        apply("report suppression", [&] {
            return law.suppress_witness_reports_for_ped(ped, enabled);
        });
    if (settings.law_detection)
        apply("law-detection suppression", [&] {
            return law.suppress_law_detection_for_ped(ped, enabled);
        });
    if (settings.law_reaction)
        apply("law-reaction suppression", [&] {
            return law.suppress_law_reactions_to_ped(ped, enabled);
        });
    if (settings.law_ignore)
        apply("law-ignore", [&] {
            return law.set_all_law_ignore_ped(ped, enabled);
        });
    if (settings.police_ignore)
        apply("police-ignore", [&] {
            return law.set_all_police_ignore_ped(ped, enabled);
        });
    if (settings.npc_crime_ignore)
        apply("NPC crime-ignore", [&] {
            return law.set_all_peds_ignore_ped_crimes(ped, enabled);
        });
}

void restore_player_settings(const vise::game::NativeInvoker& inv,
                             vise::NativeHandle ped) noexcept
{
    if (!ped.valid())
        return;
    const vise::game::Law law(inv);
    apply_law_settings(law, ped, g_state.settings, false);
}

void restore_player_restrictions(const vise::game::NativeInvoker& inv) noexcept
{
    auto& saved = g_state.player_restrictions;
    if (saved.ped.valid() && vise::game::Entity(inv, saved.ped).exists()) {
        const vise::game::Ped ped(inv, saved.ped);
        if (saved.captured_sprint_flag)
            (void)ped.set_config_flag(kPedCanSprintInInterior,
                                      saved.original_can_sprint_interior);
        if (saved.captured_shop_speed_flag)
            (void)ped.set_config_flag(kPedEnableShopSpeedRestrictions,
                                      saved.original_shop_speed_restrictions);
    }
    saved = PlayerRestrictionOverrides{};
}

void apply_player_restrictions(const vise::game::NativeInvoker& inv,
                               vise::NativeHandle ped, double dt_seconds)
{
    auto& saved = g_state.player_restrictions;
    if (saved.ped != ped) {
        restore_player_restrictions(inv);
        saved.ped = ped;
        if (g_state.settings.sprint_everywhere) {
            if (const auto original = inv.try_call<bool>(
                    vise::natives::PED::GET_PED_CONFIG_FLAG, ped,
                    kPedCanSprintInInterior)) {
                saved.captured_sprint_flag = true;
                saved.original_can_sprint_interior = *original;
            } else {
                debug_log("sprinteverywhere: couldn't read the original interior sprint flag");
            }
            if (const auto original = inv.try_call<bool>(
                    vise::natives::PED::GET_PED_CONFIG_FLAG, ped,
                    kPedEnableShopSpeedRestrictions)) {
                saved.captured_shop_speed_flag = true;
                saved.original_shop_speed_restrictions = *original;
            } else {
                debug_log("sprinteverywhere: couldn't read the original shop speed flag");
            }
        }
    } else {
        saved.poll_elapsed += dt_seconds;
    }

    if (saved.poll_elapsed < kPlayerRestrictionPollIntervalSeconds)
        return;
    saved.poll_elapsed = 0.0;

    const vise::game::Ped player(inv, ped);
    if (g_state.settings.sprint_everywhere) {
        if (!player.set_config_flag(kPedCanSprintInInterior, true) &&
            !g_state.logged_sprint_flag_failure) {
            g_state.logged_sprint_flag_failure = true;
            debug_log("sprinteverywhere: setting interior sprint permission FAILED");
        }
        if (!player.set_config_flag(kPedEnableShopSpeedRestrictions, false) &&
            !g_state.logged_shop_speed_flag_failure) {
            g_state.logged_shop_speed_flag_failure = true;
            debug_log("sprinteverywhere: disabling shop speed restrictions FAILED");
        }
    }
}

void apply_npc_buff_damage(const vise::game::NativeInvoker& inv,
                           double dt_seconds) noexcept
{
    g_state.npc_buff_damage_elapsed += dt_seconds;
    if (g_state.npc_buff_damage_elapsed < kPlayerRestrictionPollIntervalSeconds)
        return;
    g_state.npc_buff_damage_elapsed = 0.0;

    if (g_state.settings.npc_buff_damage_multiplier <= 1.0f)
        return;

    const auto player_id = inv.try_call<int32_t>(vise::natives::PLAYER::PLAYER_ID);
    if (!player_id ||
        !inv.invoke_void(vise::natives::PLAYER::_SET_PLAYER_DEFENSE_TYPE_MODIFIER,
                         *player_id, kMeleeDamageType,
                         g_state.settings.npc_buff_damage_multiplier)) {
        if (!g_state.logged_npc_buff_damage_failure) {
            g_state.logged_npc_buff_damage_failure = true;
            debug_log("npcbuffdamage: applying player melee defense multiplier FAILED");
        }
        return;
    }

    g_state.npc_buff_damage_applied = true;
    g_state.logged_npc_buff_damage_failure = false;
}

void apply_player_settings(const vise::game::NativeInvoker& inv,
                           vise::NativeHandle ped, double dt_seconds)
{
    if (ped != g_state.player_ped) {
        restore_player_settings(inv, g_state.player_ped);
        g_state.player_ped = ped;
        g_state.last_health = -1;
        g_state.health_recovery_per_second = 0.0f;
        g_state.health_regen_accumulator = 0.0f;
        g_state.last_stamina = -1.0f;
        g_state.stamina_recovery_per_second = 0.0f;
        g_state.stamina_regen_accumulator = 0.0f;
        g_state.player_settings_elapsed = 1.0;
        g_state.player_settings_applied = false;
    } else {
        g_state.player_settings_elapsed += dt_seconds;
    }

    if (!ped.valid())
        return;
    if (g_state.player_settings_applied &&
        g_state.player_settings_elapsed < 1.0)
        return;
    g_state.player_settings_elapsed = 0.0;
    g_state.player_settings_applied = true;

    const vise::game::Law law(inv);
    apply_law_settings(law, ped, g_state.settings, true);
}

void apply_regeneration(const vise::game::NativeInvoker& inv,
                        const vise::game::Ped& ped, float dt_seconds)
{
    if (g_state.settings.buff_heal) {
        const int32_t health = ped.health();
        const int32_t max_health = ped.max_health();
        if (health > 0 && max_health > health) {
            if (g_state.last_health >= 0 && health < g_state.last_health) {
                const float lost = static_cast<float>(g_state.last_health - health);
                g_state.health_recovery_per_second =
                    std::min(lost / dt_seconds * g_state.settings.buff_heal_rate,
                             1000000.0f);
            }
            g_state.health_regen_accumulator +=
                g_state.health_recovery_per_second * dt_seconds;
            const int32_t amount = static_cast<int32_t>(std::min(
                g_state.health_regen_accumulator,
                static_cast<float>(max_health - health)));
            if (amount > 0) {
                if (ped.set_health(std::min(health + amount, max_health))) {
                    g_state.health_regen_accumulator -= static_cast<float>(amount);
                    if (!g_state.logged_health_regen) {
                        g_state.logged_health_regen = true;
                        debug_log("buffheal health recovery applied");
                    }
                    g_state.logged_health_write_failure = false;
                } else if (!g_state.logged_health_write_failure) {
                    g_state.logged_health_write_failure = true;
                    debug_log("buffheal health update FAILED");
                }
            }
        } else {
            g_state.health_regen_accumulator = 0.0f;
        }
        g_state.last_health = health;
    }

    if (g_state.settings.buff_stamina) {
        const float stamina =
            inv.call<float>(vise::natives::PED::_GET_PED_STAMINA, ped.handle());
        const float max_stamina =
            inv.call<float>(vise::natives::PED::_GET_PED_MAX_STAMINA, ped.handle());
        if (std::isfinite(stamina) && std::isfinite(max_stamina) &&
            max_stamina > stamina && stamina >= 0.0f) {
            if (g_state.last_stamina >= 0.0f &&
                stamina + 0.001f < g_state.last_stamina) {
                const float lost = g_state.last_stamina - stamina;
                g_state.stamina_recovery_per_second =
                    std::min(lost / dt_seconds * g_state.settings.buff_stamina_rate,
                             1000000.0f);
            }
            g_state.stamina_regen_accumulator +=
                g_state.stamina_recovery_per_second * dt_seconds;
            const float amount = std::min(g_state.stamina_regen_accumulator,
                                          max_stamina - stamina);
            if (amount >= 0.1f) {
                if (inv.call<bool>(vise::natives::PED::CHANGE_PED_STAMINA,
                                   ped.handle(), amount)) {
                    g_state.stamina_regen_accumulator -= amount;
                    if (!g_state.logged_stamina_regen) {
                        g_state.logged_stamina_regen = true;
                        debug_log("buffstamina stamina recovery applied");
                    }
                    g_state.logged_stamina_write_failure = false;
                } else if (!g_state.logged_stamina_write_failure) {
                    g_state.logged_stamina_write_failure = true;
                    debug_log("buffstamina stamina update FAILED");
                }
            }
        } else {
            g_state.stamina_regen_accumulator = 0.0f;
        }
        g_state.last_stamina = stamina;
    }
}

void apply_heat_radius(const vise::game::NativeInvoker& inv,
                       vise::NativeHandle player_ped)
{
    std::array<int32_t, 3> active_ids{};
    for (int32_t slot = 0; slot < static_cast<int32_t>(active_ids.size()); ++slot) {
        active_ids[static_cast<std::size_t>(slot)] =
            inv.call<int32_t>(vise::natives::LAW::_GET_WANTED_INCIDENT_FOR_PED,
                              player_ped, slot, false);
    }

    bool has_active_incident = false;
    for (const int32_t incident_id : active_ids)
        has_active_incident = has_active_incident || incident_id > 0;
    if (!g_state.heat_status_logged ||
        has_active_incident != g_state.heat_incidents_were_active) {
        debug_log(has_active_incident ? "heat-radius: active wanted incident found"
                                      : "heat-radius: no active wanted incidents");
        g_state.heat_incidents_were_active = has_active_incident;
        g_state.heat_status_logged = true;
    }

    for (auto& radius : g_state.incident_radii) {
        if (radius.id == 0 ||
            std::find(active_ids.begin(), active_ids.end(), radius.id) != active_ids.end())
            continue;
        const bool restored =
            inv.invoke_void(vise::natives::LAW::_SET_WANTED_AREA_RADIUS,
                            radius.id, radius.original_radius, false);
        debug_log(restored ? "heat-radius: restored an ended incident"
                           : "heat-radius: FAILED restoring an ended incident");
        radius = {};
    }

    if (g_state.settings.heat_radius_multiplier == 1.0f)
        return;

    for (const int32_t incident_id : active_ids) {
        if (incident_id <= 0)
            continue;
        auto found = std::find_if(g_state.incident_radii.begin(), g_state.incident_radii.end(),
                                  [incident_id](const IncidentRadius& radius) {
                                      return radius.id == incident_id;
                                  });
        if (found == g_state.incident_radii.end()) {
            found = std::find_if(g_state.incident_radii.begin(), g_state.incident_radii.end(),
                                 [](const IncidentRadius& radius) { return radius.id == 0; });
            if (found == g_state.incident_radii.end())
                continue;
            const float original = inv.call<float>(
                vise::natives::LAW::_GET_WANTED_INCIDENT_SEARCH_RADIUS, incident_id);
            if (!std::isfinite(original) || original <= 0.0f) {
                debug_log("heat-radius: couldn't read incident search radius");
                continue;
            }
            *found = {incident_id, original};
            debug_log("heat-radius: incident=" + std::to_string(incident_id) +
                      " original=" + std::to_string(original));
        }
        const float desired =
            found->original_radius * g_state.settings.heat_radius_multiplier;
        const float current = inv.call<float>(
            vise::natives::LAW::_GET_WANTED_INCIDENT_SEARCH_RADIUS, incident_id);
        if (std::isfinite(current) && std::abs(current - desired) <= 0.01f) {
            found->logged_readback_mismatch = false;
        } else {
            if (found->logged_apply_success && !found->logged_readback_mismatch) {
                found->logged_readback_mismatch = true;
                debug_log("heat-radius: readback doesn't match requested radius for incident=" +
                          std::to_string(incident_id) + " current=" +
                          std::to_string(current) + " desired=" +
                          std::to_string(desired));
            }
            const bool applied =
                inv.invoke_void(vise::natives::LAW::_SET_WANTED_AREA_RADIUS,
                                incident_id, desired, false);
            if (applied && !found->logged_apply_success) {
                found->logged_apply_success = true;
                found->logged_apply_failure = false;
                debug_log(std::string("heat-radius: set incident=") +
                          std::to_string(incident_id) + " radius=" +
                          std::to_string(desired) + " succeeded");
            } else if (!applied && !found->logged_apply_failure) {
                found->logged_apply_failure = true;
                debug_log(std::string("heat-radius: set incident=") +
                          std::to_string(incident_id) + " FAILED");
            }
        }
    }
}

constexpr int32_t kCombatAttributeDisableFleeFromCombat = 43;
constexpr int32_t kCombatAttributeAlwaysEquipBestWeapon = 6;
constexpr int32_t kCombatAttributeBlindFireInCover = 10;
constexpr int32_t kCombatAttributeCanCharge = 16;
constexpr int32_t kCombatAttributeDisableBulletReactions = 38;
constexpr int32_t kCombatAttributeUseInfiniteClips = 107;
constexpr int32_t kNpcCombatMovementOffensive = 2;
constexpr int32_t kNpcCombatRangeFar = 2;
constexpr int32_t kNpcCombatRangeNear = 0;
constexpr double kCombatTaskRefreshSeconds = 55.0;

const char* npc_combat_mode_name(Settings::NpcCombatMode mode) noexcept
{
    switch (mode) {
    case Settings::NpcCombatMode::On:
        return "on";
    case Settings::NpcCombatMode::Off:
    default:
        return "off";
    }
}

bool apply_npc_combat_profile(const vise::game::NativeInvoker& inv,
                              NpcCombatOverride& state)
{
    const vise::game::Ped npc(inv, state.ped);
    bool succeeded = true;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, vise::game::CombatAttribute::kAlwaysFight, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, kCombatAttributeDisableFleeFromCombat, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, kCombatAttributeAlwaysEquipBestWeapon, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, kCombatAttributeBlindFireInCover, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, kCombatAttributeCanCharge, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, kCombatAttributeDisableBulletReactions, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, vise::game::CombatAttribute::kUseCover, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                                state.ped, kCombatAttributeUseInfiniteClips, true) &&
                succeeded;
    succeeded = inv.invoke_void(
        vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES, state.ped,
        vise::game::CombatAttribute::kPerfectAccuracy, true) && succeeded;
    succeeded = npc.set_config_flag(vise::game::PedConfigFlag::kNoCriticalHits, true) &&
                succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_MOVEMENT,
                                state.ped, kNpcCombatMovementOffensive) && succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_RANGE,
                                state.ped, kNpcCombatRangeFar) && succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_ACCURACY,
                                state.ped, int32_t{100}) && succeeded;
    succeeded = inv.invoke_void(vise::natives::PED::SET_PED_ENABLE_WEAPON_BLOCKING,
                                state.ped, true) && succeeded;

    return succeeded;
}

NpcCombatOverride capture_npc_combat_state(const vise::game::NativeInvoker& inv,
                                           vise::NativeHandle ped)
{
    return {
        ped,
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, vise::game::CombatAttribute::kAlwaysFight),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, kCombatAttributeDisableFleeFromCombat),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, kCombatAttributeAlwaysEquipBestWeapon),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, kCombatAttributeBlindFireInCover),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE, ped, 16),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, kCombatAttributeDisableBulletReactions),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, vise::game::CombatAttribute::kPerfectAccuracy),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, vise::game::CombatAttribute::kUseCover),
        inv.call<bool>(vise::natives::PED::_GET_PED_COMBAT_ATTRIBUTE,
                       ped, kCombatAttributeUseInfiniteClips),
        vise::game::Ped(inv, ped).get_config_flag(
            vise::game::PedConfigFlag::kNoCriticalHits),
        inv.call<int32_t>(vise::natives::PED::GET_PED_ACCURACY, ped),
        inv.call<int32_t>(vise::natives::PED::GET_PED_COMBAT_MOVEMENT, ped),
        inv.call<int32_t>(vise::natives::PED::GET_PED_COMBAT_RANGE, ped),
    };
}

void restore_npc_combat_state(const vise::game::NativeInvoker& inv,
                              const NpcCombatOverride& state) noexcept
{
    if (!vise::game::Entity(inv, state.ped).exists())
        return;
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, vise::game::CombatAttribute::kAlwaysFight,
                          state.original_always_fight);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, kCombatAttributeDisableFleeFromCombat,
                          state.original_disable_flee);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, kCombatAttributeAlwaysEquipBestWeapon,
                          state.original_always_equip_best_weapon);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, kCombatAttributeBlindFireInCover,
                          state.original_blind_fire_in_cover);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, kCombatAttributeCanCharge,
                          state.original_can_charge);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, kCombatAttributeDisableBulletReactions,
                          state.original_disable_bullet_reactions);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, vise::game::CombatAttribute::kUseCover,
                          state.original_use_cover);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES,
                          state.ped, kCombatAttributeUseInfiniteClips,
                          state.original_infinite_clips);
    (void)vise::game::Ped(inv, state.ped).set_config_flag(
        vise::game::PedConfigFlag::kNoCriticalHits,
        state.original_no_critical_hits);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_ACCURACY,
                          state.ped, state.original_accuracy);
    (void)inv.invoke_void(
        vise::natives::PED::SET_PED_COMBAT_ATTRIBUTES, state.ped,
        vise::game::CombatAttribute::kPerfectAccuracy,
        state.original_perfect_accuracy);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_MOVEMENT,
                          state.ped, state.original_combat_movement);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_COMBAT_RANGE,
                          state.ped, state.original_combat_range);
    (void)inv.invoke_void(vise::natives::PED::SET_PED_ENABLE_WEAPON_BLOCKING,
                          state.ped, false);
}

void scan_nearby_npcs(const vise::game::NativeInvoker& inv,
                      vise::NativeHandle player_ped, double dt_seconds)
{
    if (!g_state.settings.npc_buff_heal &&
        g_state.settings.npc_combat_mode == Settings::NpcCombatMode::Off)
        return;

    void* nearby_array = nullptr;
    if (!inv.invoke_void(vise::natives::PED::GET_PED_NEARBY_PEDS,
                         player_ped, &nearby_array, int32_t{-1}) ||
        nearby_array == nullptr) {
        debug_log("NPC scan: nearby-ped query FAILED or returned no array");
        for (const auto& state : g_state.npc_combat_overrides)
            restore_npc_combat_state(inv, state);
        g_state.npc_combat_overrides.clear();
        return;
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(nearby_array);
    std::array<uint32_t, 2> count_and_capacity{};
    uint32_t element_size = 0;
    if (!copy_game_memory(base + 0x08, count_and_capacity.data(),
                          sizeof(count_and_capacity)) ||
        !copy_game_memory(base + 0x10, &element_size, sizeof(element_size)) ||
        element_size != sizeof(vise::NativeHandle)) {
        debug_log("NPC scan: couldn't read nearby-ped array header");
        return;
    }

    const std::size_t count = std::min<std::size_t>(
        std::min<std::size_t>(count_and_capacity[0], count_and_capacity[1]),
        kNearbyPedLimit);
    std::size_t eligible_count = 0;
    std::size_t failed_count = 0;
    std::size_t health_recovery_count = 0;
    std::size_t combat_profile_attempted_count = 0;
    std::size_t combat_profile_count = 0;
    std::size_t counter_tasks_issued = 0;
    std::vector<vise::NativeHandle> combat_profile_peds;
    std::vector<vise::NativeHandle> nearby_npcs;
    combat_profile_peds.reserve(count);
    nearby_npcs.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        vise::NativeHandle npc{};
        const uintptr_t address = base + kNearbyPedArrayEntriesOffset +
                                  index * sizeof(vise::NativeHandle);
        if (!copy_game_memory(address, &npc, sizeof(npc))) {
            ++failed_count;
            continue;
        }
        if (!npc.valid() || npc == player_ped)
            continue;

        const vise::game::Entity entity(inv, npc);
        if (!entity.exists() ||
            inv.call<bool>(vise::natives::PED::IS_PED_A_PLAYER, npc))
            continue;
        ++eligible_count;
        nearby_npcs.push_back(npc);
        if (g_state.settings.npc_buff_heal) {
            const int32_t current_health = entity.health();
            const int32_t maximum_health = entity.max_health();
            auto snapshot = std::find_if(
                g_state.npc_health_snapshots.begin(),
                g_state.npc_health_snapshots.end(),
                [npc](const NpcHealthSnapshot& entry) { return entry.ped == npc; });
            if (current_health <= 0) {
                if (snapshot != g_state.npc_health_snapshots.end())
                    g_state.npc_health_snapshots.erase(snapshot);
            } else if (maximum_health > 0) {
                if (snapshot == g_state.npc_health_snapshots.end()) {
                    g_state.npc_health_snapshots.push_back({npc, current_health});
                } else {
                    if (current_health > 0 && current_health < maximum_health) {
                        if (current_health < snapshot->health && dt_seconds > 0.0) {
                            const float lost =
                                static_cast<float>(snapshot->health - current_health);
                            snapshot->recovery_per_second = std::min(
                                lost / static_cast<float>(dt_seconds) *
                                    g_state.settings.npc_buff_heal_rate,
                                1000000.0f);
                        }
                        snapshot->regen_accumulator +=
                            snapshot->recovery_per_second *
                            static_cast<float>(dt_seconds);
                        const int32_t amount = static_cast<int32_t>(std::min(
                            snapshot->regen_accumulator,
                            static_cast<float>(maximum_health - current_health)));
                        if (amount > 0) {
                            if (entity.set_health(current_health + amount)) {
                                snapshot->regen_accumulator -=
                                    static_cast<float>(amount);
                                ++health_recovery_count;
                            } else {
                                ++failed_count;
                            }
                        }
                    } else {
                        snapshot->recovery_per_second = 0.0f;
                        snapshot->regen_accumulator = 0.0f;
                    }
                    snapshot->health = current_health;
                }
            }
        }
        const bool fighting_player =
            g_state.settings.npc_combat_mode == Settings::NpcCombatMode::On &&
            inv.call<bool>(vise::natives::PED::IS_PED_IN_COMBAT, npc, player_ped);
        const bool combat_profile_enabled =
            g_state.settings.npc_combat_mode == Settings::NpcCombatMode::On &&
            fighting_player;
        if (combat_profile_enabled) {
            auto state = std::find_if(
                g_state.npc_combat_overrides.begin(),
                g_state.npc_combat_overrides.end(),
                [npc](const NpcCombatOverride& entry) { return entry.ped == npc; });
            if (state == g_state.npc_combat_overrides.end()) {
                g_state.npc_combat_overrides.push_back(
                    capture_npc_combat_state(inv, npc));
                state = std::prev(g_state.npc_combat_overrides.end());
            }
            combat_profile_peds.push_back(npc);
            ++combat_profile_attempted_count;
            if (fighting_player) {
                state->combat_task_remaining_seconds =
                    std::max(0.0, state->combat_task_remaining_seconds - dt_seconds);
                if (state->combat_task_remaining_seconds <= 0.0) {
                    if (inv.invoke_void(vise::natives::TASK::TASK_COMBAT_PED,
                                        npc, player_ped, int32_t{0}, int32_t{0},
                                        int32_t{60000}, int32_t{0})) {
                        state->combat_task_remaining_seconds =
                            kCombatTaskRefreshSeconds;
                        ++counter_tasks_issued;
                    } else {
                        ++failed_count;
                    }
                }
            } else {
                state->combat_task_remaining_seconds = 0.0;
            }
            const bool melee_fight =
                fighting_player &&
                inv.call<bool>(vise::natives::PED::IS_PED_IN_MELEE_COMBAT, npc);
            if (apply_npc_combat_profile(inv, *state)) {
                ++combat_profile_count;
            } else {
                ++failed_count;
            }
            if (!inv.invoke_void(
                    vise::natives::PED::SET_PED_COMBAT_RANGE, npc,
                    melee_fight ? kNpcCombatRangeNear : kNpcCombatRangeFar))
                ++failed_count;
        }
    }
    if (!g_state.settings.npc_buff_heal)
        g_state.npc_health_snapshots.clear();
    for (auto it = g_state.npc_health_snapshots.begin();
         it != g_state.npc_health_snapshots.end();) {
        if (std::find(nearby_npcs.begin(), nearby_npcs.end(), it->ped) ==
            nearby_npcs.end()) {
            it = g_state.npc_health_snapshots.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = g_state.npc_combat_overrides.begin();
         it != g_state.npc_combat_overrides.end();) {
        if (std::find(combat_profile_peds.begin(), combat_profile_peds.end(),
                      it->ped) == combat_profile_peds.end()) {
            restore_npc_combat_state(inv, *it);
            it = g_state.npc_combat_overrides.erase(it);
        } else {
            ++it;
        }
    }
    debug_log("NPC scan: nearby=" + std::to_string(count) +
              " eligible=" + std::to_string(eligible_count) +
              " hp-recovery-applied=" + std::to_string(health_recovery_count) +
              " failed=" + std::to_string(failed_count) +
              " npcbuffheal=" +
              (g_state.settings.npc_buff_heal ? "on" : "off") +
              " npcbuffhealrate=" +
              std::to_string(g_state.settings.npc_buff_heal_rate) +
              " npccombat=" + npc_combat_mode_name(g_state.settings.npc_combat_mode) +
              " combat-attempted=" +
              std::to_string(combat_profile_attempted_count) +
              " combat-profiled=" + std::to_string(combat_profile_count) +
              " counter-tasks=" + std::to_string(counter_tasks_issued));
}

void log_debug_status(const vise::game::NativeInvoker& inv,
                      const vise::game::Ped& ped)
{
    if (!g_state.settings.debug)
        return;

    const int32_t health = ped.health();
    const int32_t max_health = ped.max_health();
    std::string status = "status: health=" + std::to_string(health) + "/" +
                         std::to_string(max_health);
    if (g_state.settings.buff_stamina) {
        const float stamina =
            inv.call<float>(vise::natives::PED::_GET_PED_STAMINA, ped.handle());
        const float max_stamina =
            inv.call<float>(vise::natives::PED::_GET_PED_MAX_STAMINA, ped.handle());
        status.append(" stamina=");
        status.append(std::to_string(stamina));
        status.push_back('/');
        status.append(std::to_string(max_stamina));
    }
    if (g_state.settings.buff_heal) {
        status.append(" heal-rate=");
        status.append(std::to_string(g_state.health_recovery_per_second));
    }
    if (g_state.settings.buff_stamina) {
        status.append(" stamina-rate=");
        status.append(std::to_string(g_state.stamina_recovery_per_second));
    }
    if (g_state.settings.buff_heal) {
        status.append(" buffhealrate=");
        status.append(std::to_string(g_state.settings.buff_heal_rate));
    }
    if (g_state.settings.buff_stamina) {
        status.append(" buffstaminarate=");
        status.append(std::to_string(g_state.settings.buff_stamina_rate));
    }
    debug_log(status);
}

void restore_temporary_overrides(const vise::game::NativeInvoker& inv) noexcept
{
    restore_player_restrictions(inv);
    restore_player_settings(inv, g_state.player_ped);

    if (g_state.npc_buff_damage_applied) {
        const auto player_id = inv.try_call<int32_t>(vise::natives::PLAYER::PLAYER_ID);
        if (player_id &&
            inv.invoke_void(vise::natives::PLAYER::_SET_PLAYER_DEFENSE_TYPE_MODIFIER,
                            *player_id, kMeleeDamageType, 1.0f)) {
            g_state.npc_buff_damage_applied = false;
        } else {
            log_message(VISE_LOG_WARN,
                        "unannoyance: couldn't restore the player melee damage modifier");
        }
    }

    if (g_state.clock_was_changed && g_state.clock_baseline_saved) {
        (void)inv.invoke_void(vise::natives::CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE,
                              g_state.original_ms_per_game_minute);
    }

    for (const auto& radius : g_state.incident_radii) {
        if (radius.id > 0 && radius.original_radius > 0.0f)
            (void)inv.invoke_void(vise::natives::LAW::_SET_WANTED_AREA_RADIUS,
                                  radius.id, radius.original_radius, false);
    }

    for (const auto& state : g_state.npc_combat_overrides)
        restore_npc_combat_state(inv, state);
}

void VISE_CALL on_tick(void*, double dt_seconds)
{
    if (!g_state.host || !std::isfinite(dt_seconds) || dt_seconds <= 0.0)
        return;

    const vise::game::NativeInvoker inv(g_state.host);
    if (!inv.ready()) {
        if (!g_state.logged_native_status) {
            g_state.logged_native_status = true;
            log_message(VISE_LOG_INFO,
                        "unannoyance: waiting for the game natives capability");
        }
        return;
    }

    try {
        const vise::game::Ped ped = vise::game::Player::local(inv).ped();
        if (!ped.valid() || !ped.exists()) {
            if (!g_state.logged_player_wait) {
                g_state.logged_player_wait = true;
                debug_log("waiting for a valid local player ped");
            }
            return;
        }

        if (!g_state.logged_active) {
            g_state.logged_active = true;
            log_message(VISE_LOG_INFO, "unannoyance: active");
            debug_log("plugin active; native tick is running");
        }

        const float dt = static_cast<float>(std::min(dt_seconds, 0.1));
        apply_clock_multiplier(inv, inv.call<bool>(vise::natives::CLOCK::_IS_NIGHT_TIME));
        apply_player_settings(inv, ped.handle(), dt_seconds);
        apply_player_restrictions(inv, ped.handle(), dt_seconds);
        apply_npc_buff_damage(inv, dt_seconds);
        apply_regeneration(inv, ped, dt);

        g_state.heat_radius_poll_elapsed += dt_seconds;
        if (g_state.heat_radius_poll_elapsed >= kHeatRadiusPollIntervalSeconds) {
            g_state.heat_radius_poll_elapsed = 0.0;
            apply_heat_radius(inv, ped.handle());
        }

        g_state.npc_scan_elapsed += dt_seconds;
        if (g_state.npc_scan_elapsed >= kNpcScanIntervalSeconds) {
            const double scan_dt_seconds = g_state.npc_scan_elapsed;
            g_state.npc_scan_elapsed = 0.0;
            scan_nearby_npcs(inv, ped.handle(), scan_dt_seconds);
        }

        g_state.debug_status_elapsed += dt_seconds;
        if (g_state.debug_status_elapsed >= kDebugStatusIntervalSeconds) {
            g_state.debug_status_elapsed = 0.0;
            log_debug_status(inv, ped);
        }
    } catch (const std::exception& error) {
        if (!g_state.logged_tick_error) {
            g_state.logged_tick_error = true;
            std::string message = "unannoyance: tick failed: ";
            message.append(error.what());
            log_message(VISE_LOG_ERROR, message);
        }
    } catch (...) {
        if (!g_state.logged_tick_error) {
            g_state.logged_tick_error = true;
            log_message(VISE_LOG_ERROR, "unannoyance: tick failed with an unknown exception");
        }
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    if (!host_supports_required_abi(host))
        return VISE_ERR_ABI_MISMATCH;

    const vise::Host api(host);
    if (g_state.host)
        return VISE_ERR_ALREADY_REGISTERED;

    if (!info)
        return VISE_ERR_INVALID_ARG;
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = kRequiredHostAbiMinor;
    info->name = vise::view("unannoyance");
    info->version = vise::view("0.1.0");
    info->author = vise::view("VISE");

    try {
        g_state = ModState{};
        g_state.host = api;
        g_state.config_path = config_file_path();
        g_state.log_path = g_state.config_path;
        g_state.log_path.replace_extension(L".log");
        g_state.settings = load_settings(g_state.config_path);
        start_debug_log();
        debug_log("config path=" + g_state.config_path.string());
        debug_log("host ABI=" + std::to_string(host->abi_major) + "." +
                  std::to_string(host->abi_minor));
        debug_log("settings: daymultiplier=" +
                  std::to_string(g_state.settings.day_multiplier) +
                  " nightmultiplier=" +
                  std::to_string(g_state.settings.night_multiplier) +
                  " witness=" + (g_state.settings.witness ? "1" : "0") +
                  " report=" + (g_state.settings.report ? "1" : "0") +
                  " lawdetection=" +
                  (g_state.settings.law_detection ? "1" : "0") +
                  " lawreaction=" +
                  (g_state.settings.law_reaction ? "1" : "0") +
                  " lawignore=" + (g_state.settings.law_ignore ? "1" : "0") +
                  " policeignore=" +
                  (g_state.settings.police_ignore ? "1" : "0") +
                  " npccrimeignore=" +
                  (g_state.settings.npc_crime_ignore ? "1" : "0") +
                  " sprinteverywhere=" +
                  (g_state.settings.sprint_everywhere ? "on" : "off") +
                  " npcbuffdamage=" +
                  std::to_string(g_state.settings.npc_buff_damage_multiplier) +
                  " buffheal=" + (g_state.settings.buff_heal ? "on" : "off") +
                  " buffstamina=" +
                  (g_state.settings.buff_stamina ? "on" : "off") +
                  " buffhealrate=" +
                  std::to_string(g_state.settings.buff_heal_rate) +
                  " buffstaminarate=" +
                  std::to_string(g_state.settings.buff_stamina_rate) +
                  " smallerheatradius=" +
                  std::to_string(g_state.settings.heat_radius_multiplier) +
                  " npcbuffheal=" +
                  (g_state.settings.npc_buff_heal ? "on" : "off") +
                  " npcbuffhealrate=" +
                  std::to_string(g_state.settings.npc_buff_heal_rate) +
                  " npccombat=" +
                  npc_combat_mode_name(g_state.settings.npc_combat_mode));

        if (!api.has_capability("script_tick")) {
            debug_log("plugin load FAILED: host has no script_tick capability");
            g_state = ModState{};
            return VISE_ERR_NOT_SUPPORTED;
        }

        vise_handle_t tick{};
        if (const auto status = api.register_tick(&on_tick, nullptr, &tick);
            status != VISE_OK) {
            debug_log("plugin load FAILED: couldn't register game tick");
            g_state = ModState{};
            return status;
        }
        g_state.tick_handle = tick;
        debug_log("plugin loaded and game tick registered");
        api.log(VISE_LOG_INFO, "unannoyance: loaded configuration and registered tick");
        return VISE_OK;
    } catch (const std::exception& error) {
        g_state = ModState{};
        std::string message = "unannoyance: initialization failed: ";
        message.append(error.what());
        api.log(VISE_LOG_ERROR, message);
        return VISE_ERR_INTERNAL;
    } catch (...) {
        g_state = ModState{};
        api.log(VISE_LOG_ERROR, "unannoyance: initialization failed");
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (!g_state.host || g_state.host.get() != host)
        return;

    if (vise_handle_valid(g_state.tick_handle))
        (void)g_state.host.unregister_tick(g_state.tick_handle);

    const vise::game::NativeInvoker inv(g_state.host);
    if (inv.ready())
        restore_temporary_overrides(inv);
    g_state = ModState{};
}

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <string>

#include <vise_game.hpp>
#include <vise_story.hpp>
#include "Vise_RPC_V2_bridge.h"
#include "Vise_RPC_V2_radio.h"

namespace {
const vise_host_api_v1* g_host_api = nullptr;
vise_handle_t g_tick_handle{};
double g_elapsed = 0.0;
bool g_published_live = false;       // true once live telemetry has been published
int g_native_status = -1;

ViseRpcV2RadioFilter g_radio{};
int g_last_on = -2;
uint32_t g_last_hash = 0, g_last_entity = 0, g_last_confirmed = 0;
bool g_last_hash_ok = false, g_last_entity_ok = false;
struct RadioStationName { uint32_t hash; std::string name; };
RadioStationName g_stations[128];
size_t g_station_count = 0;

// "Parked" = in a vehicle with speed ~0 for kParkedConfirmTicks consecutive ticks (hysteresis so a
// red light does not flip the activity).
constexpr int kParkedConfirmTicks = 4;
int g_still_ticks = 0;

using namespace vise::game;

const char* radio_station_name(uint32_t hash) {
    if (!hash || hash == Audio::kRadioOff) return nullptr;
    for (size_t i = 0; i < g_station_count; ++i) {
        if (g_stations[i].hash == hash) return g_stations[i].name.c_str();
    }
    // Official Rockstar display names. Match only when the returned hash equals
    // the SDK's JOAAT of the exact display name. Internal IDs may differ.
    static constexpr const char* official[] = {
        "Cocoteo FM", "Back Country Radio", "AfroBank FM",
        "The Chamber 106.6", "Flash FM", "Dirty South Classics", "Circoloco Records"
    };
    for (const char* name : official)
        if (vise::game::joaat32(name) == hash) return name;
    return nullptr;
}

// The SDK returns hashes, not display strings. Load only explicitly verified pairs.
void load_station_names(vise::Host& host) {
    g_station_count = 0;
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&load_station_names), &module)) return;
    wchar_t path[32768];
    const DWORD n = GetModuleFileNameW(module, path, 32768);
    if (!n || n >= 32768) return;
    std::ifstream input(std::filesystem::path(path).parent_path() / L"Vise_RPC_V2_RadioStations.txt");
    std::string line;
    while (g_station_count < 128 && std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 12 || line[0] == '#' || line[0] != '0' ||
            (line[1] != 'x' && line[1] != 'X') || line[10] != '=') continue;
        uint32_t hash = 0;
        const auto result = std::from_chars(line.data() + 2, line.data() + 10, hash, 16);
        const auto name = line.substr(11);
        if (result.ec != std::errc{} || result.ptr != line.data() + 10 ||
            !hash || hash == Audio::kRadioOff || name.empty() || name.size() >= 64 ||
            name.find_first_of("\r\n\t") != std::string::npos || radio_station_name(hash)) continue;
        g_stations[g_station_count++] = {hash, name};
    }
    char msg[100];
    std::snprintf(msg, sizeof(msg), "Vise_RPC_V2: loaded %u verified radio names.",
                  static_cast<unsigned>(g_station_count));
    host.log(VISE_LOG_INFO, msg);
}

void copy_text(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t n = 0;
    if (src) {
        while (src[n] && n + 1 < cap) {
            dst[n] = src[n];
            ++n;
        }
    }
    dst[n] = '\0'; // vise_rpc_v2_publish_telemetry() re-validates UTF-8 boundaries
}

void reset_radio() {
    g_still_ticks = 0;
    g_radio = {};
    g_last_on = -2;
    g_last_hash = g_last_entity = g_last_confirmed = 0;
    g_last_hash_ok = g_last_entity_ok = false;
}

void read_radio(vise::Host& host, const Vehicle& vehicle, ViseRpcV2Telemetry& t) {
    NativeInvoker inv(host);
    // try_call preserves failure information that Audio's value-only methods discard.
    const auto on = inv.try_call<bool>(vise::natives::AUDIO::_GET_LOCAL_PLAYER_RADIO_IS_ON);
    const auto hash = inv.try_call<uint32_t>(vise::natives::AUDIO::_GET_PLAYER_RADIO_STATION_HASH);
    const auto entity = inv.try_call<uint32_t>(vise::natives::AUDIO::_GET_ENTITY_RADIO_STATION,
                                               vehicle.handle());
    const uint32_t raw = hash.value_or(0);
    const uint32_t confirmed = vise_rpc_v2_radio_update(&g_radio, on.value_or(false) && hash.has_value(),
                                                 raw, Audio::kRadioOff);
    // Log transitions, including native failures and disagreement between player and vehicle.
    const int on_status = on ? (*on ? 1 : 0) : -1;
    if (on_status != g_last_on || raw != g_last_hash || entity.value_or(0) != g_last_entity ||
        hash.has_value() != g_last_hash_ok || entity.has_value() != g_last_entity_ok ||
        confirmed != g_last_confirmed) {
        char msg[320];
        std::snprintf(msg, sizeof(msg),
            "Vise_RPC_V2 radio: natives=%d on=%d player_ok=%d player=0x%08X entity_ok=%d entity=0x%08X confirmed=0x%08X name=%s",
            host.has_natives() ? 1 : 0, on_status, hash.has_value() ? 1 : 0,
            static_cast<unsigned>(raw), entity.has_value() ? 1 : 0,
            static_cast<unsigned>(entity.value_or(0)), static_cast<unsigned>(confirmed),
            radio_station_name(confirmed) ? radio_station_name(confirmed) : "(unmapped)");
        host.log(VISE_LOG_INFO, msg);
        if (confirmed && confirmed != g_last_confirmed) {
            const auto count = inv.try_call<int32_t>(vise::natives::AUDIO::GET_NUM_UNLOCKED_RADIO_STATIONS);
            int match = -1;
            if (count && *count > 0 && *count <= 256) {
                for (int32_t i = 0; i < *count; ++i) {
                    const auto entry = inv.try_call<uint32_t>(vise::natives::AUDIO::GET_RADIO_STATION_NAME, i);
                    if (entry && *entry == confirmed) { match = i; break; }
                }
            }
            std::snprintf(msg, sizeof(msg), "Vise_RPC_V2 radio catalogue: count=%d matching_index=%d",
                          count.value_or(-1), match);
            host.log(VISE_LOG_INFO, msg);
        }
        g_last_on = on_status; g_last_hash = raw; g_last_entity = entity.value_or(0);
        g_last_hash_ok = hash.has_value(); g_last_entity_ok = entity.has_value();
        g_last_confirmed = confirmed;
    }
    if (confirmed) {
        t.radio_on = 1;
        if (const char* name = radio_station_name(confirmed))
            copy_text(t.radio_name, sizeof(t.radio_name), name);
    }
}

void publish_cleared() {
    reset_radio();
    if (!g_published_live) return;
    vise_rpc_v2_publish_telemetry(nullptr);
    g_published_live = false;
}

void VISE_CALL telemetry_tick(void*, double dt_seconds) {
    if (!g_host_api) return;
    vise::Host host(g_host_api);
    const bool natives = host.has_natives();
    if (g_native_status != (natives ? 1 : 0)) {
        g_native_status = natives ? 1 : 0;
        host.log(VISE_LOG_INFO, natives ? "Vise_RPC_V2: native interface available." :
                                         "Vise_RPC_V2: native interface unavailable.");
    }
    if (!natives) {
        publish_cleared(); // never leave stale driving/radio data behind (e.g. loading screens)
        return;
    }

    g_elapsed += dt_seconds;
    if (g_elapsed < 0.75) return;
    g_elapsed = 0.0;

    ViseRpcV2Telemetry t{};
    t.valid = 1;

    const auto player = Player::local(host);

    const auto vehicle = player.current_vehicle(false);
    if (vehicle.valid() && vehicle.exists()) {
        t.driving = 1;
        const float speed_kmh = vehicle.speed() * 3.6f;
        t.speed_kmh = speed_kmh > 0.0f ? static_cast<int32_t>(speed_kmh + 0.5f) : 0;
        if (t.speed_kmh <= 1) {
            if (g_still_ticks < kParkedConfirmTicks) ++g_still_ticks;
        } else {
            g_still_ticks = 0;
        }
        t.parked = g_still_ticks >= kParkedConfirmTicks ? 1 : 0;
    } else {
        g_still_ticks = 0;
    }

    t.wanted = player.get_wanted_level();

    // Radio: only meaningful (and only shown) while in a vehicle. Leaving the vehicle, or the
    // radio being switched off / unreadable, clears it immediately - no stale station.
    if (t.driving) {
        read_radio(host, vehicle, t);
    } else {
        reset_radio();
    }

    const auto flow = vise::story::flow_status(host);
    if (flow && flow->status == vise::story::FlowStatus::running) {
        t.mission_active = 1;
        if (const auto* mission = vise::story::find(flow->node); mission && mission->title[0])
            copy_text(t.mission_title, sizeof(t.mission_title), mission->title);
    }

    vise_rpc_v2_publish_telemetry(&t);
    g_published_live = true;
}
} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host_api, vise_plugin_info_v1* info) {
    if (!host_api || !info) return VISE_ERR_INVALID_ARG;
    vise::Host host(host_api);
    const auto compatible = host.check();
    if (compatible != VISE_OK) return compatible;

    g_host_api = host_api;
    g_native_status = -1;
    load_station_names(host);
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = {"Vise_RPC_V2 Telemetry", sizeof("Vise_RPC_V2 Telemetry") - 1};
    info->version = {"0.4.1", sizeof("0.4.1") - 1};
    info->author = {"Vise_RPC_V2", sizeof("Vise_RPC_V2") - 1};

    const auto status = host.register_tick(telemetry_tick, nullptr, &g_tick_handle);
    if (status != VISE_OK) {
        g_host_api = nullptr;
        return status;
    }
    host.log(VISE_LOG_INFO, "Vise_RPC_V2 telemetry plugin initialised.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host_api) {
    if (host_api && vise_handle_valid(g_tick_handle)) {
        vise::Host host(host_api);
        (void)host.unregister_tick(g_tick_handle);
        host.log(VISE_LOG_INFO, "Vise_RPC_V2 telemetry plugin stopped.");
    }
    g_tick_handle = {};
    g_host_api = nullptr;
    g_published_live = false;
    reset_radio();
    vise_rpc_v2_publish_telemetry(nullptr);
    vise_rpc_v2_shutdown(); // stop + join the Discord worker thread (bounded wait)
}

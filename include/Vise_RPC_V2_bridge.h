#pragma once

/*
 * Bridge between the VISE plugin (Vise_RPC_V2_plugin.cpp) and the Vise_RPC_V2 Rich Presence worker
 * (Vise_RPC_V2_rpc.c). Both are compiled into the SAME DLL, so these are plain internal
 * functions: no __declspec(dllimport) and no __declspec(dllexport).
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Snapshot of the VISE-sourced values used to decorate the Vise_RPC_V2 presence.
   Contains only user-facing data: no vehicle model, no raw hashes, no in-game clock. */
typedef struct ViseRpcV2Telemetry {
    int32_t valid;            /* 0 = no live VISE data (loading / natives unavailable) */
    int32_t driving;          /* 1 = local player is in a vehicle */
    int32_t speed_kmh;        /* current vehicle speed, km/h (only meaningful when driving) */
    int32_t wanted;           /* wanted level 0..6 */
    int32_t radio_on;         /* 1 = a radio station is playing in the player's vehicle (name may be unknown) */
    int32_t parked;           /* 1 = in a vehicle that has been stationary for a few seconds */
    int32_t mission_active;   /* 1 = a story flow node is currently running */
    char    radio_name[64];   /* UTF-8 station name; empty when the station has no verified name */
    char    radio_track[96];  /* UTF-8 "Artist - Title"; only filled when genuinely retrievable */
    char    mission_title[64];/* UTF-8 story/mission title from the SDK catalogue; may be empty */
} ViseRpcV2Telemetry;

/* Thread-safe. Passing NULL clears all telemetry (same as an all-zero struct). */
void __cdecl vise_rpc_v2_publish_telemetry(const ViseRpcV2Telemetry* value);

/* Stops the Discord worker thread and waits (bounded) for it to exit.
   Call from the VISE plugin shutdown, never from DllMain. */
void __cdecl vise_rpc_v2_shutdown(void);

#ifdef __cplusplus
}
#endif

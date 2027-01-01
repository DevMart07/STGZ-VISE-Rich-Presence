#ifdef NDEBUG
#undef NDEBUG
#endif
#define DISCORD_RPC_TESTING
#include "../src/Vise_RPC_V2_rpc.c"
#include "../include/Vise_RPC_V2_radio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_packet(const char* details, const char* state) {
    HANDLE reader, writer;
    assert(CreatePipe(&reader, &writer, NULL, 0));
    assert(discord_send_activity(writer, 42, 123, 1, details, state));
    DiscordIpcHeader header;
    char payload[1537];
    assert(read_all(reader, &header, sizeof(header)));
    assert(header.opcode == 1 && header.length < sizeof(payload));
    assert(read_all(reader, payload, header.length));
    payload[header.length] = '\0';
    assert(strstr(payload, details));
    assert(strstr(payload, "\"cmd\":\"SET_ACTIVITY\""));
    assert(strstr(payload, "\"timestamps\":{\"start\":123}"));
    assert(strstr(payload, "https://discord.gg/stgz"));
    assert(strstr(payload, "\"small_image\""));
    assert(strstr(payload, "\"buttons\""));
    if (*state) assert(strstr(payload, state));
    else assert(!strstr(payload, "\"state\""));
    CloseHandle(writer);
    CloseHandle(reader);
}

static void check(const char* label, uint32_t presence, uint32_t ped, int driving,
                  int speed, int wanted, int mission, const char* radio,
                  const char* expected_details, const char* expected_state) {
    GamePresenceState st = {0};
    ViseRpcV2Telemetry tel = {0};
    st.pres_hash = presence;
    st.param_count = 2;
    st.params[0].key = KEY_PED; st.params[0].val = ped;
    st.params[1].key = KEY_REGION; st.params[1].val = 0xC78CFABCu;
    tel.valid = 1; tel.driving = driving; tel.speed_kmh = speed;
    tel.wanted = wanted; tel.mission_active = mission;
    if (radio) {
        tel.radio_on = 1;
        copy_utf8_bounded(tel.radio_name, sizeof(tel.radio_name), radio);
    }
    char details[256], state[256], payload[1536];
    format_presence(&st, details, sizeof(details), state, sizeof(state));
    apply_telemetry(&st, &tel, details, sizeof(details), state, sizeof(state));
    assert(strcmp(details, expected_details) == 0);
    assert(strcmp(state, expected_state) == 0);
    build_activity_payload(payload, sizeof(payload), 42, 123, 1, details, state);
    assert(strstr(payload, details) != NULL && !strstr(payload, "\"state\""));
    assert(utf16_units(details) <= DISCORD_TEXT_MAX);
    check_packet(details, state);
    printf("%s\n  Details: %s\n  State: %s\n", label, details, state);
}

int main(void) {
    char app_id[32];
    SetEnvironmentVariableA("VISE_RPC_V2_DIAGNOSTICS", "0");
    SetEnvironmentVariableA(ENV_APP_ID_NAME, NULL);
    read_app_id(app_id, sizeof(app_id));
    assert(!strcmp(app_id, "1579855699519742035"));
    SetEnvironmentVariableA(ENV_APP_ID_NAME, "not-an-id");
    read_app_id(app_id, sizeof(app_id));
    assert(!strcmp(app_id, "1579855699519742035"));
    SetEnvironmentVariableA(ENV_APP_ID_NAME, "123456789012345678");
    read_app_id(app_id, sizeof(app_id));
    assert(!strcmp(app_id, "123456789012345678"));
    puts("Default, invalid and explicit application ID checks passed.");

    SetEnvironmentVariableA("VISE_RPC_V2_RPC_DIAGNOSTICS", "0");
    ViseRpcV2RadioFilter f = {0};
    assert(vise_rpc_v2_radio_update(&f, 1, 123, 999) == 0);
    assert(vise_rpc_v2_radio_update(&f, 1, 123, 999) == 123);
    assert(vise_rpc_v2_radio_update(&f, 1, 456, 999) == 0);
    assert(vise_rpc_v2_radio_update(&f, 1, 456, 999) == 456);
    assert(vise_rpc_v2_radio_update(&f, 0, 456, 999) == 0);
    assert(vise_rpc_v2_radio_update(&f, 1, 999, 999) == 0);
    assert(vise_rpc_v2_radio_update(&f, 1, 0, 999) == 0);
    check("1 Jason driving", PRES_AMBIENT, PED_JASON, 1, 85, 0, 0, "Flash FM",
          "Driving as Jason in Vice City at 85 km/h" SEP_DOT "Flash FM", "");
    check("2 Lucia driving", PRES_AMBIENT, PED_LUCIA, 1, 65, 0, 0, "Cocoteo FM",
          "Driving as Lucia in Vice City at 65 km/h" SEP_DOT "Cocoteo FM", "");
    check("Lucia at speed", PRES_AMBIENT, PED_LUCIA, 1, 180, 0, 0, NULL,
          "Driving as Lucia in Vice City at 180 km/h", "");
    check("Unknown character", PRES_AMBIENT, 0, 1, 0, 0, 0, NULL, "Driving in Vice City", "");
    check("3 Radio off", PRES_AMBIENT, PED_JASON, 1, 85, 0, 0, NULL,
          "Driving as Jason in Vice City at 85 km/h", "");
    check("4 Walking", PRES_AMBIENT, PED_LUCIA, 0, 0, 0, 0, NULL,
          "Exploring as Lucia in Vice City", "");
    check("5 Wanted", PRES_WANTED, PED_JASON, 0, 0, 2, 0, NULL,
          "Wanted as Jason in Vice City", "");
    check("6 Story", PRES_STORY, PED_LUCIA, 0, 0, 0, 1, NULL,
          "On a mission as Lucia in Vice City", "");
    check("7 Station changed", PRES_AMBIENT, PED_JASON, 1, 85, 0, 0, "Cocoteo FM",
          "Driving as Jason in Vice City at 85 km/h" SEP_DOT "Cocoteo FM", "");
    check("8 Switched off", PRES_AMBIENT, PED_JASON, 1, 85, 0, 0, NULL,
          "Driving as Jason in Vice City at 85 km/h", "");
    check("9 Left vehicle", PRES_AMBIENT, PED_JASON, 0, 0, 0, 0, NULL,
          "Exploring as Jason in Vice City", "");
    char payload[1536];
    build_activity_payload(payload, sizeof(payload), 42, 123, 1, LOADING_DETAILS, "");
    assert(strstr(payload, LOADING_DETAILS) && !strstr(payload, "\"state\""));
    check_packet(LOADING_DETAILS, "");
    printf("10 Loading: %s\n", LOADING_DETAILS);
    check("11 Returned from loading", PRES_AMBIENT, PED_LUCIA, 0, 0, 0, 0, NULL,
          "Exploring as Lucia in Vice City", "");
    puts("All fixture and radio filter assertions passed.");
    return 0;
}

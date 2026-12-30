/*
 * Lightweight, CRT-free Discord Rich Presence mod for Grand Theft Auto VI (larp / darner).
 *
 * - App ID read exclusively from GTA6_RPC_APP_ID environment variable (none stored in binary).
 * - RVA-independent AOB scan for GamePresenceState (no .text patches or hooks).
 * - Pure Win32 named-pipe IPC (KERNEL32.dll only).
 *
 * V2: loading presence on IPC connect, VISE telemetry (driving / wanted / radio / mission)
 *     merged into the existing Vise_RPC_V2 presence, graceful worker shutdown.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <stdint.h>
#include <stdbool.h>

#include "Vise_RPC_V2_bridge.h"

#define POLL_INTERVAL_MS         250u
#define SCAN_RETRY_INTERVAL_MS   2000u
#define PIPE_RETRY_INTERVAL_MS   5000u
#define SHUTDOWN_JOIN_TIMEOUT_MS 3000u
#define ENV_APP_ID_NAME          "GTA6_RPC_APP_ID"
#define SEP_DOT                  " \xE2\x80\xA2 "

/* UTF-8 emoji byte sequences. Written as escapes so the result never depends on the
   source-file code page. Always followed by a separate string literal (never a hex digit
   inside the same literal) so the escapes cannot swallow following characters. */
#define EMOJI_LOADING            "\xE2\x8F\xB3"         /* U+23F3  hourglass */
#define EMOJI_DRIVING            "\xF0\x9F\x9A\x97"     /* U+1F697 car */
#define EMOJI_WANTED             "\xF0\x9F\x9A\xA8"     /* U+1F6A8 police light */
#define EMOJI_RADIO              "\xF0\x9F\x8E\xB5"     /* U+1F3B5 musical note */
#define EMOJI_STORY              "\xF0\x9F\x93\x96"     /* U+1F4D6 open book */
#define EMOJI_WALKING            "\xF0\x9F\x9A\xB6"     /* U+1F6B6 pedestrian */
#define EMOJI_LOCATION           "\xF0\x9F\x93\x8D"     /* U+1F4CD round pushpin */
#define EMOJI_SHOPPING           "\xF0\x9F\x9B\x8D\xEF\xB8\x8F" /* U+1F6CD U+FE0F shopping bags */
#define EMOJI_JASON              "\xF0\x9F\x92\x99"     /* U+1F499 blue heart   */
#define EMOJI_LUCIA              "\xF0\x9F\x92\x9C"     /* U+1F49C purple heart */

#define LOADING_DETAILS          EMOJI_LOADING " Loading into Grand Theft Auto VI..."


/* Verified RAGE Joaat hashes (lowercase ASCII, seed 0) */
#define PRES_IDLE                0x97873D2Fu /* presence_idle */
#define PRES_AMBIENT             0x547C25E9u /* presence_ambient */
#define PRES_ACTIVITY            0x7C0EA085u /* presence_activity */
#define PRES_STORY_CHAPTER       0x89102050u /* presence_story_chapter */
#define PRES_STORY               0x2132CDC0u /* presence_story */
#define PRES_WANTED              0x69695AF6u /* presence_wanted */
#define PRES_MENU                0x4FA8C8C7u /* presence_menu */

#define KEY_ACTIVITY             0xD983A829u /* presence_set_activity */
#define KEY_REGION               0x1942DD0Eu /* presence_set_region */
#define KEY_PED                  0x133D3539u /* presence_set_ped */
#define KEY_CHAPTER              0x8141E5E4u /* presence_set_chapter */
#define KEY_GAME_TYPE            0x7C434B06u /* presence_set_game_type */

#define VAL_FREEROAM             0x33A3E7B4u /* pr_freeroam */
#define VAL_STORY                0x82C5A360u /* pr_story */
#define ACT_COMPOUND             0x97EE3509u /* pr_compound */
#define ACT_RACING               0xBB9E9DC9u /* pr_racing */
#define ACT_SHOPPING             0x7D797E4Au /* pr_shopping */
#define ACT_IDLE                 0xC63D60D8u /* pr_idle */
#define PED_JASON_AND_LUCIA      0x0AF1033Cu /* pr_jason_and_lucia */
#define PED_JASON                0xBE28B65Eu /* pr_jason */
#define PED_LUCIA                0x188B78E7u /* pr_lucia */
#define CHAP_1                   0x1136626Eu /* pr_chapter1 */
#define CHAP_2                   0xFF7D3EFCu /* pr_chapter2 */
#define CHAP_3                   0xEEAA9D57u /* pr_chapter3 */
#define CHAP_4                   0xDCC7F992u /* pr_chapter4 */
#define CHAP_5                   0xCA1CD43Cu /* pr_chapter5 */

/* ---------------- CRT-free Memory & String Helpers ---------------- */

#ifndef DISCORD_RPC_TESTING
#pragma function(memcpy, memset, memcmp)

void* __cdecl memcpy(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    while (n--) *d++ = *s++;
    return dst;
}

void* __cdecl memset(void* dst, int val, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    uint8_t v = (uint8_t)val;
    while (n--) *d++ = v;
    return dst;
}

int __cdecl memcmp(const void* a, const void* b, size_t n) {
    const uint8_t* x = (const uint8_t*)a;
    const uint8_t* y = (const uint8_t*)b;
    while (n--) {
        if (*x != *y) return (*x < *y) ? -1 : 1;
        x++;
        y++;
    }
    return 0;
}
#else
#include <string.h>
#endif

static bool str_equal(const char* a, const char* b) {
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return *a == *b;
}

typedef struct {
    char* buf;
    size_t cap;
    size_t len;
} StrBuf;

static void sb_init(StrBuf* sb, char* buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if (cap > 0) buf[0] = '\0';
}

static void sb_char(StrBuf* sb, char c) {
    if (sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    }
}

static void sb_str(StrBuf* sb, const char* s) {
    if (!s) return;
    while (*s && sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = *s++;
    }
    if (sb->cap > 0) sb->buf[sb->len] = '\0';
}

static void sb_u64(StrBuf* sb, uint64_t v) {
    char tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0);
    while (n > 0) sb_char(sb, tmp[--n]);
}

static void sb_hex8(StrBuf* sb, uint32_t v) {
    const char* digits = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4) {
        sb_char(sb, digits[(v >> shift) & 0xFu]);
    }
}

static void sb_json_str(StrBuf* sb, const char* s) {
    if (!s) return;
    for (; *s; s++) {
        uint8_t c = (uint8_t)*s;
        if (c == '"' || c == '\\') {
            sb_char(sb, '\\');
            sb_char(sb, (char)c);
        } else if (c < 0x20) {
            sb_char(sb, ' ');
        } else {
            sb_char(sb, (char)c);
        }
    }
}


/* Re-attaches a StrBuf to a buffer that already holds a NUL-terminated string. */
static void sb_attach(StrBuf* sb, char* buf, size_t cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0;
    if (cap == 0) return;
    while (buf[sb->len] && sb->len + 1 < cap) sb->len++;
    buf[sb->len] = '\0';
}

static size_t cstr_len(const char* s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/* Appends [separator +] text only if the whole thing fits, so a UTF-8 sequence or an
   emoji is never cut in half. Returns true when appended. */
static bool sb_seg(StrBuf* sb, const char* sep, const char* text) {
    if (!text || !text[0]) return false;
    size_t need = cstr_len(text);
    if (sb->len > 0 && sep) need += cstr_len(sep);
    if (sb->len + need + 1 > sb->cap) return false;
    if (sb->len > 0 && sep) sb_str(sb, sep);
    sb_str(sb, text);
    return true;
}

/* ---------------- VISE telemetry bridge (thread-safe) ---------------- */

static SRWLOCK g_telemetry_lock = SRWLOCK_INIT;
static ViseRpcV2Telemetry g_telemetry; /* zero-initialised: valid == 0 until the VISE tick publishes */

/* Copies at most cap-1 bytes and never leaves a split UTF-8 sequence at the end. */
static void copy_utf8_bounded(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    size_t n = 0;
    if (src) {
        while (src[n] && n + 1u < cap) {
            dst[n] = src[n];
            ++n;
        }
        if (src[n]) { /* truncated: if the cut fell inside a UTF-8 sequence, drop the partial character */
            while (n > 0 && ((uint8_t)src[n] & 0xC0u) == 0x80u) --n;
        }
    }
    dst[n] = '\0';
}

void __cdecl vise_rpc_v2_publish_telemetry(const ViseRpcV2Telemetry* value) {
    ViseRpcV2Telemetry local;
    memset(&local, 0, sizeof(local));
    if (value) {
        local.valid          = value->valid ? 1 : 0;
        local.driving        = value->driving ? 1 : 0;
        local.speed_kmh      = value->speed_kmh < 0 ? 0 : (value->speed_kmh > 999 ? 999 : value->speed_kmh);
        local.wanted         = value->wanted < 0 ? 0 : (value->wanted > 6 ? 6 : value->wanted);
        local.radio_on       = value->radio_on ? 1 : 0;
        local.parked         = value->parked ? 1 : 0;
        local.mission_active = value->mission_active ? 1 : 0;
        copy_utf8_bounded(local.radio_name, sizeof(local.radio_name), value->radio_name);
        copy_utf8_bounded(local.radio_track, sizeof(local.radio_track), value->radio_track);
        copy_utf8_bounded(local.mission_title, sizeof(local.mission_title), value->mission_title);
    }
    AcquireSRWLockExclusive(&g_telemetry_lock);
    g_telemetry = local;
    ReleaseSRWLockExclusive(&g_telemetry_lock);
}

static void vise_rpc_v2_get_telemetry(ViseRpcV2Telemetry* out) {
    AcquireSRWLockShared(&g_telemetry_lock);
    *out = g_telemetry;
    ReleaseSRWLockShared(&g_telemetry_lock);
}

/* ---------------- Presence Decoding & Xbox-Faithful Formatting ---------------- */

typedef struct {
    uint32_t pres_hash;      /* +0x00 */
    uint32_t field_04;       /* +0x04 */
    uint32_t game_type_hash; /* +0x08 */
    uint32_t param_cap;      /* +0x0C */
    uint32_t param_count;    /* +0x10 */
    struct {
        uint32_t key;
        uint32_t val;
    } params[4];             /* +0x14..+0x34 */
} GamePresenceState;

typedef struct {
    uint32_t hash;
    const char* name;
} RegionEntry;

static const RegionEntry REGION_TABLE[] = {
    { 0x54C037C3u, "Abismo Key" },
    { 0x62E1DE69u, "Ambrosia" },
    { 0x79C5405Du, "Belpoint" },
    { 0xA258D7CFu, "Belville" },
    { 0x55A4E8C3u, "Bobcat Key" },
    { 0x86EF1F93u, "Bonanza" },
    { 0x430CBF2Au, "Buckskin Swamp" },
    { 0x9B26D50Au, "Capri" },
    { 0x2FA6DBCCu, "Corsair Key" },
    { 0x118FE871u, "Crude Islands" },
    { 0x4F64528Bu, "Draper Island" },
    { 0xD26B743Fu, "East Lummox County" },
    { 0x79F64D2Du, "Emerald Springs" },
    { 0x00B80D09u, "Featherstone Islands" },
    { 0xA8D356B9u, "Frampton Islands" },
    { 0x13AACADBu, "Frogswater" },
    { 0xDAFE95F8u, "Gellhorn" },
    { 0x79434940u, "Grassrivers" },
    { 0xA8C7812Eu, "Grayson" },
    { 0xB6A97EF1u, "Hamlet" },
    { 0xF7442066u, "Hyde Island" },
    { 0x5E013A3Eu, "Kalaga" },
    { 0x4C5485C1u, "Key Lento" },
    { 0xFD4B3359u, "Little Hardin Island" },
    { 0xB9F2EBD7u, "Manifest Canyon" },
    { 0x1CFDE622u, "Maroon Key" },
    { 0x2122F4B1u, "Mile Zero Air Station" },
    { 0x0C01C1D6u, "Millport" },
    { 0x7FEFDD8Du, "Moreau" },
    { 0x2A9F005Eu, "North Kelly County" },
    { 0x64BF6072u, "North Leonard County" },
    { 0xAE1C72D3u, "North Mariana County" },
    { 0x92C0B5F1u, "Permit Keys" },
    { 0x0431EDA3u, "Port Gellhorn" },
    { 0x9D521BCDu, "Richard Barebone National Park" },
    { 0xC17EE23Du, "Riquezas Keys" },
    { 0xEA714826u, "Saint Attaway Islands" },
    { 0x406DB2ACu, "Sandbars" },
    { 0x28388588u, "Shoeless Keys" },
    { 0xDA78F573u, "South Kelly County" },
    { 0x188414C6u, "South Leonard County" },
    { 0xB694933Eu, "South Vice-Dale County" },
    { 0x77EF94CFu, "South-West Lummox County" },
    { 0x07D8647Fu, "Southwind" },
    { 0xB41350D3u, "VCIA" },
    { 0x39F7C4BBu, "Vice Beach" },
    { 0xC78CFABCu, "Vice City" },
    { 0x01A5A0BDu, "Waning Sands" },
    { 0xA524599Bu, "Watson Bay" },
    { 0xAA72E8D4u, "West Vice-Dale County" },
    { 0x0CDC428Eu, "Wild Hog Point" },
    { 0xBABDA75Bu, "Zephyr Islands" }
};

static uint32_t find_param_value(const GamePresenceState* st, uint32_t key_hash) {
    if (key_hash == KEY_GAME_TYPE) return st->game_type_hash;
    uint32_t n = st->param_count > 4u ? 4u : st->param_count;
    for (uint32_t i = 0; i < n; i++) {
        if (st->params[i].key == key_hash) return st->params[i].val;
    }
    return 0;
}

static const char* decode_value(uint32_t h) {
    switch (h) {
        case VAL_STORY:           return "Story Mode";
        case PED_JASON:           return "Playing as Jason";
        case PED_LUCIA:           return "Playing as Lucia";
        case PED_JASON_AND_LUCIA: return "Playing as Jason & Lucia";
        case CHAP_1:              return "Chapter 1";
        case CHAP_2:              return "Chapter 2";
        case CHAP_3:              return "Chapter 3";
        case CHAP_4:              return "Chapter 4";
        case CHAP_5:              return "Chapter 5";
        case ACT_COMPOUND:        return "At the compound";
        case ACT_RACING:          return "Racing";
        case ACT_SHOPPING:        return "Shopping";
        case ACT_IDLE:            return "Idle";
        default:                  return NULL;
    }
}

static void append_region(uint32_t region_hash, StrBuf* sb) {
    if (region_hash == 0) return;
    if (sb->len > 0) sb_str(sb, SEP_DOT);
    for (size_t i = 0; i < sizeof(REGION_TABLE) / sizeof(REGION_TABLE[0]); i++) {
        if (REGION_TABLE[i].hash == region_hash) {
            bool use_at = (region_hash == 0xB41350D3u || region_hash == 0x2122F4B1u);
            sb_str(sb, use_at ? "At " : "In ");
            sb_str(sb, REGION_TABLE[i].name);
            return;
        }
    }
    sb_str(sb, "Pr0x");
    sb_hex8(sb, region_hash);
}

static void build_state_line(
    const char* ped,
    uint32_t region_hash,
    const char* extra,
    char* state,
    size_t state_cap
) {
    StrBuf sb;
    sb_init(&sb, state, state_cap);
    if (ped) sb_str(&sb, ped);
    append_region(region_hash, &sb);
    if (extra) {
        if (sb.len > 0) sb_str(&sb, SEP_DOT);
        sb_str(&sb, extra);
    }
}

/** Formats decoded GamePresenceState into details + state without "Free Roam". */
static void format_presence(
    const GamePresenceState* st,
    char* details, size_t details_cap,
    char* state, size_t state_cap
) {
    StrBuf det;
    sb_init(&det, details, details_cap);
    if (state_cap > 0) state[0] = '\0';

    if (st->pres_hash == 0) {
        return;
    }

    const char* game_type = decode_value(find_param_value(st, KEY_GAME_TYPE));
    const char* ped       = decode_value(find_param_value(st, KEY_PED));
    const char* chapter   = decode_value(find_param_value(st, KEY_CHAPTER));
    const char* activity  = decode_value(find_param_value(st, KEY_ACTIVITY));
    uint32_t region       = find_param_value(st, KEY_REGION);

    switch (st->pres_hash) {
        case PRES_MENU:
            sb_str(&det, "In the menu");
            build_state_line(ped, region, chapter, state, state_cap);
            break;

        case PRES_IDLE:
        case PRES_WANTED:
            sb_str(&det, (st->pres_hash == PRES_WANTED) ? "Wanted" : "Idle");
            if (ped || region != 0) {
                if (chapter) sb_str(&det, SEP_DOT), sb_str(&det, chapter);
                build_state_line(ped, region, NULL, state, state_cap);
            } else {
                build_state_line(NULL, 0, chapter ? chapter : game_type, state, state_cap);
            }
            break;

        case PRES_AMBIENT:
            sb_str(&det, game_type ? game_type : "Roaming");
            if (chapter) sb_str(&det, SEP_DOT), sb_str(&det, chapter);
            build_state_line(ped, region, NULL, state, state_cap);
            break;

        case PRES_ACTIVITY:
            sb_str(&det, activity ? activity : (game_type ? game_type : "Activity"));
            if (chapter) sb_str(&det, SEP_DOT), sb_str(&det, chapter);
            build_state_line(ped, region, (ped || region != 0) ? NULL : game_type, state, state_cap);
            break;

        case PRES_STORY:
        case PRES_STORY_CHAPTER:
            sb_str(&det, game_type ? game_type : "Story Mode");
            if (ped || region != 0) {
                if (chapter) sb_str(&det, SEP_DOT), sb_str(&det, chapter);
                build_state_line(ped, region, NULL, state, state_cap);
            } else if (chapter) {
                build_state_line(NULL, 0, chapter, state, state_cap);
            }
            break;

        default:
            if (game_type) sb_str(&det, game_type);
            else {
                sb_str(&det, "Pr0x");
                sb_hex8(&det, st->pres_hash);
            }
            build_state_line(ped, region, game_type ? NULL : chapter, state, state_cap);
            break;
    }
}

/* ---------------- V2: merge VISE telemetry into the Vise_RPC_V2 presence ---------------- */

#define DISCORD_TEXT_MAX 128u

static size_t utf16_units(const char* s) {
    size_t n = 0;
    for (; *s; ++s) {
        uint8_t c = (uint8_t)*s;
        if ((c & 0xC0u) != 0x80u) n += ((c & 0xF8u) == 0xF0u) ? 2u : 1u;
    }
    return n;
}

static bool starts_with(const char* s, const char* prefix) {
    while (*prefix) if (*s++ != *prefix++) return false;
    return true;
}

static const char* region_name(uint32_t hash) {
    for (size_t i = 0; i < sizeof(REGION_TABLE) / sizeof(REGION_TABLE[0]); ++i)
        if (REGION_TABLE[i].hash == hash) return REGION_TABLE[i].name;
    return NULL;
}

/* Build from the same Vise_RPC_V2 values used by format_presence, without carrying its
   intermediate separators or character decoration into the final state. */
static void apply_telemetry(
    const GamePresenceState* st, const ViseRpcV2Telemetry* tel,
    char* details, size_t details_cap, char* state, size_t state_cap
) {
    const bool live = tel->valid && st->pres_hash != PRES_MENU;
    const bool wanted = live && (st->pres_hash == PRES_WANTED || tel->wanted > 0);
    const bool story = live && tel->mission_active;
    const bool driving = live && tel->driving;
    const bool generic = str_equal(details, "Roaming") || str_equal(details, "Idle") ||
        str_equal(details, "Story Mode");
    const bool walking = live && !driving && !wanted && !story && str_equal(details, "Roaming");
    const bool drive_detail = driving && generic && !wanted && !story;
    const char* activity = NULL;
    if (wanted) activity = EMOJI_WANTED " Wanted";
    else if (story) activity = EMOJI_STORY " Story Mission";
    else if (drive_detail) activity = EMOJI_DRIVING " Driving";
    else if (walking) activity = EMOJI_WALKING " Walking";
    else if (starts_with(details, "Shopping")) {
        char original[256];
        StrBuf o;
        sb_init(&o, original, sizeof(original)); sb_str(&o, details);
        StrBuf d;
        sb_init(&d, details, details_cap); sb_str(&d, EMOJI_SHOPPING " "); sb_str(&d, original);
    }
    if (activity) {
        StrBuf d;
        sb_init(&d, details, details_cap); sb_str(&d, activity);
        if (story && !wanted && tel->mission_title[0]) {
            char titled[256];
            StrBuf title;
            sb_init(&title, titled, sizeof(titled));
            sb_str(&title, activity); sb_str(&title, SEP_DOT); sb_str(&title, tel->mission_title);
            if (utf16_units(titled) <= DISCORD_TEXT_MAX && title.len < details_cap)
                sb_str(&d, SEP_DOT), sb_str(&d, tel->mission_title);
        }
    }

    uint32_t ped = find_param_value(st, KEY_PED);
    const char* who = ped == PED_JASON ? "Jason" : ped == PED_LUCIA ? "Lucia" :
        ped == PED_JASON_AND_LUCIA ? "Jason & Lucia" : NULL;
    uint32_t region = find_param_value(st, KEY_REGION);
    const char* place = region_name(region);
    bool at = region == 0xB41350D3u || region == 0x2122F4B1u;
    const char* prep = at ? "at" : (driving && !wanted && !story ? "through" : "in");
    const char* action = wanted ? "wanted" : story ? "on a mission" :
        driving ? "driving" : walking ? "exploring" : NULL;
    const char* radio = driving && tel->radio_on && tel->radio_name[0] ? tel->radio_name : NULL;

    char built[768];
    for (int omit = 0; omit < 3; ++omit) {
        StrBuf b;
        sb_init(&b, built, sizeof(built));
        if (who) {
            sb_str(&b, "As "); sb_str(&b, who);
            if (action || place) sb_str(&b, ", ");
        }
        if (action) sb_str(&b, action);
        if (place) {
            if (action) sb_char(&b, ' ');
            if (!walking || at) { sb_str(&b, prep); sb_char(&b, ' '); }
            sb_str(&b, place);
        }
        if (!who && built[0] >= 'a' && built[0] <= 'z') built[0] -= 'a' - 'A';
        if (driving && tel->speed_kmh > 0 && omit < 1) {
            sb_str(&b, " at "); sb_u64(&b, (uint64_t)tel->speed_kmh); sb_str(&b, " km/h");
        }
        if (radio) {
            if (b.len) sb_str(&b, SEP_DOT);
            sb_str(&b, "Listening to "); sb_str(&b, radio);
        }
        if (utf16_units(built) <= DISCORD_TEXT_MAX) break;
        if (omit == 1) place = NULL;
    }
    copy_utf8_bounded(state, state_cap, built);
}
/* ---------------- PE & RVA-independent PresenceState AOB Scanner ---------------- */

static uintptr_t resolve_rip_rel32(const uint8_t* insn_addr, size_t disp_offset, size_t insn_len) {
    const uint8_t* d = insn_addr + disp_offset;
    int32_t disp = (int32_t)((uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24));
    return (uintptr_t)(insn_addr + insn_len) + (intptr_t)disp;
}

static bool match_primary_sig(const uint8_t* p, uintptr_t* out_addr) {
    if (p[0] != 0x8B || p[1] != 0x05 ||
        p[6] != 0x3B || p[7] != 0x01 || p[8] != 0x75 ||
        p[10] != 0x8B || p[11] != 0x05 ||
        p[16] != 0x3B || p[17] != 0x41 || p[18] != 0x04 || p[19] != 0x75 ||
        p[21] != 0x8B || p[22] != 0x05 ||
        p[27] != 0x3B || p[28] != 0x41 || p[29] != 0x08 || p[30] != 0x75 ||
        p[32] != 0x8B || p[33] != 0x15 ||
        p[38] != 0x3B || p[39] != 0x51 || p[40] != 0x10) {
        return false;
    }
    uintptr_t t0 = resolve_rip_rel32(p + 0,  2, 6);
    uintptr_t t1 = resolve_rip_rel32(p + 10, 2, 6);
    uintptr_t t2 = resolve_rip_rel32(p + 21, 2, 6);
    uintptr_t t3 = resolve_rip_rel32(p + 32, 2, 6);
    if (t1 != t0 + 4 || t2 != t0 + 8 || t3 != t0 + 0x10) return false;
    *out_addr = t0;
    return true;
}

static bool match_fallback_sig(const uint8_t* p, uintptr_t* out_addr) {
    if (p[0] != 0x48 || p[1] != 0x8B || p[2] != 0x06 ||
        p[3] != 0x48 || p[4] != 0x8D || p[5] != 0x0D ||
        p[10] != 0x48 || p[11] != 0x89 || p[12] != 0x05 ||
        p[17] != 0x8B || p[18] != 0x46 || p[19] != 0x08 ||
        p[20] != 0x89 || p[21] != 0x05) {
        return false;
    }
    uintptr_t t_lea  = resolve_rip_rel32(p + 3,  3, 7);
    uintptr_t t_movq = resolve_rip_rel32(p + 10, 3, 7);
    uintptr_t t_movd = resolve_rip_rel32(p + 20, 2, 6);
    if (t_lea != t_movq || t_movd != t_movq + 8) return false;
    *out_addr = t_movq;
    return true;
}

static bool is_page_readable(const MEMORY_BASIC_INFORMATION* mbi) {
    DWORD prot = mbi->Protect & 0xFF;
    return mbi->State == MEM_COMMIT && prot != PAGE_NOACCESS && (mbi->Protect & PAGE_GUARD) == 0;
}

static bool is_readable_range(const void* addr, size_t len) {
    uintptr_t cur = (uintptr_t)addr;
    uintptr_t end = cur + len;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi)) || !is_page_readable(&mbi)) return false;
        uintptr_t reg_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (reg_end <= cur) return false;
        cur = reg_end;
    }
    return true;
}

static bool is_valid_presence_addr(uintptr_t addr, uintptr_t mod_base, size_t mod_size) {
    return addr > mod_base &&
           addr + sizeof(GamePresenceState) <= mod_base + mod_size &&
           is_readable_range((const void*)addr, sizeof(GamePresenceState));
}

static bool scan_module_text_for_presence(uintptr_t mod_base, size_t mod_size, const GamePresenceState** out_ptr) {
    if (mod_size < (32u << 20)) return false;
    if (!is_readable_range((const void*)mod_base, 0x1000)) return false;

    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)mod_base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) return false;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(mod_base + (size_t)dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;

    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections; s++) {
        if (memcmp(sec[s].Name, ".text", 5) != 0) continue;

        uintptr_t start = mod_base + sec[s].VirtualAddress;
        size_t size = sec[s].Misc.VirtualSize;
        if (size < 64 || sec[s].VirtualAddress + size > mod_size) return false;

        uintptr_t fallback_hit = 0;
        uintptr_t cur = start;
        uintptr_t end = start + size;

        while (cur + 48 <= end) {
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi))) break;
            uintptr_t chunk_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
            if (chunk_end <= cur) break;
            if (!is_page_readable(&mbi)) {
                cur = chunk_end;
                continue;
            }
            while (chunk_end < end) {
                MEMORY_BASIC_INFORMATION next_mbi;
                if (!VirtualQuery((LPCVOID)chunk_end, &next_mbi, sizeof(next_mbi)) || !is_page_readable(&next_mbi)) break;
                uintptr_t next_end = (uintptr_t)next_mbi.BaseAddress + next_mbi.RegionSize;
                if (next_end <= chunk_end) break;
                chunk_end = next_end;
            }
            if (chunk_end > end) chunk_end = end;

            const uint8_t* bytes = (const uint8_t*)cur;
            size_t chunk_len = chunk_end - cur;
            for (size_t i = 0; i + 42 <= chunk_len; i++) {
                uintptr_t addr = 0;
                if (bytes[i] == 0x8B && match_primary_sig(bytes + i, &addr) &&
                    is_valid_presence_addr(addr, mod_base, mod_size)) {
                    *out_ptr = (const GamePresenceState*)addr;
                    return true;
                }
                if (!fallback_hit && bytes[i] == 0x48 && match_fallback_sig(bytes + i, &addr) &&
                    is_valid_presence_addr(addr, mod_base, mod_size)) {
                    fallback_hit = addr;
                }
            }
            cur = chunk_end;
        }

        if (fallback_hit) {
            *out_ptr = (const GamePresenceState*)fallback_hit;
            return true;
        }
    }
    return false;
}

static bool is_gpu_driver_module(const WCHAR* name) {
    const char* p = "nv\0amd\0ati\0igd\0d3d\0dx\0vk\0";
    while (*p) {
        const WCHAR* s = name;
        while (*p) {
            WCHAR a = *s++;
            if (a >= L'A' && a <= L'Z') a += (L'a' - L'A');
            if (a != (WCHAR)(uint8_t)*p) break;
            p++;
        }
        if (*p == '\0') return true;
        while (*p) p++;
        p++;
    }
    return false;
}

static const GamePresenceState* find_presence_state_in_process(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return NULL;

    const GamePresenceState* found = NULL;
    for (int pass = 0; pass < 2 && !found; pass++) {
        MODULEENTRY32W me;
        me.dwSize = sizeof(me);
        if (Module32FirstW(snap, &me)) {
            do {
                if (me.modBaseSize < (64u << 20)) continue;
                bool drv = is_gpu_driver_module(me.szModule);
                if ((pass == 0 && drv) || (pass == 1 && !drv)) continue;
                if (scan_module_text_for_presence((uintptr_t)me.modBaseAddr, (size_t)me.modBaseSize, &found)) {
                    break;
                }
            } while (Module32NextW(snap, &me));
        }
    }

    CloseHandle(snap);
    return found;
}

static void copy_state_bytes(GamePresenceState* dst, const volatile GamePresenceState* src) {
    uint32_t* d = (uint32_t*)dst;
    const volatile uint32_t* s = (const volatile uint32_t*)src;
    size_t n = sizeof(GamePresenceState) / sizeof(uint32_t);
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static bool snapshot_presence_state(const GamePresenceState* src, GamePresenceState* dst) {
    GamePresenceState a, b;
    for (int attempt = 0; attempt < 4; attempt++) {
        copy_state_bytes(&a, src);
        MemoryBarrier();
        copy_state_bytes(&b, src);
        if (memcmp(&a, &b, sizeof(a)) == 0) {
            *dst = a;
            return true;
        }
    }
    return false;
}

/* ---------------- Minimal Discord Named-Pipe IPC Client ---------------- */

#pragma pack(push, 1)
typedef struct {
    uint32_t opcode;
    uint32_t length;
} DiscordIpcHeader;
#pragma pack(pop)

static bool write_all(HANDLE pipe, const void* buf, uint32_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    uint32_t sent = 0;
    while (sent < len) {
        DWORD chunk = 0;
        if (!WriteFile(pipe, p + sent, len - sent, &chunk, NULL) || chunk == 0) return false;
        sent += (uint32_t)chunk;
    }
    return true;
}

static bool read_all(HANDLE pipe, void* buf, uint32_t len) {
    uint8_t* p = (uint8_t*)buf;
    uint32_t got = 0;
    while (got < len) {
        DWORD chunk = 0;
        if (!ReadFile(pipe, p + got, len - got, &chunk, NULL) || chunk == 0) return false;
        got += (uint32_t)chunk;
    }
    return true;
}

static bool discord_send_frame(HANDLE pipe, uint32_t opcode, const char* json, uint32_t json_len) {
    uint8_t packet[8 + 1536];
    if (json_len > sizeof(packet) - 8u) return false;
    DiscordIpcHeader hdr = { opcode, json_len };
    memcpy(packet, &hdr, 8);
    memcpy(packet + 8, json, json_len);
    return write_all(pipe, packet, 8u + json_len);
}

static bool discord_drain_nonblocking(HANDLE pipe) {
    char discard[1024];
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL)) return false;
        if (avail == 0) return true;
        DWORD to_read = avail < sizeof(discard) ? avail : (DWORD)sizeof(discard);
        DWORD got = 0;
        if (!ReadFile(pipe, discard, to_read, &got, NULL)) return false;
    }
}

static bool read_app_id(char* out, size_t cap) {
    DWORD len = GetEnvironmentVariableA(ENV_APP_ID_NAME, out, (DWORD)cap);
    if (len < 15 || len >= cap) return false;
    for (DWORD i = 0; i < len; i++) {
        if (out[i] < '0' || out[i] > '9') return false;
    }
    return true;
}

static HANDLE discord_connect(const char* app_id) {
    WCHAR pipe_name[] = L"\\\\.\\pipe\\discord-ipc-0";
    const size_t digit_idx = 21;

    char hs[96];
    StrBuf sb;
    sb_init(&sb, hs, sizeof(hs));
    sb_str(&sb, "{\"v\":1,\"client_id\":\"");
    sb_str(&sb, app_id);
    sb_str(&sb, "\"}");

    for (int i = 0; i < 10; i++) {
        pipe_name[digit_idx] = (WCHAR)(L'0' + i);
        HANDLE pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
            if (WaitNamedPipeW(pipe_name, 500)) {
                pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            }
        }
        if (pipe == INVALID_HANDLE_VALUE) continue;

        if (!discord_send_frame(pipe, 0, hs, (uint32_t)sb.len)) {
            CloseHandle(pipe);
            continue;
        }

        bool got_hdr = false;
        for (int wait_ms = 0; wait_ms < 2500; wait_ms += 10) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipe, NULL, 0, NULL, &avail, NULL)) break;
            if (avail >= sizeof(DiscordIpcHeader)) {
                got_hdr = true;
                break;
            }
            Sleep(10);
        }
        if (!got_hdr) {
            CloseHandle(pipe);
            continue;
        }

        DiscordIpcHeader rhdr;
        if (!read_all(pipe, &rhdr, sizeof(rhdr)) || rhdr.length > 64u * 1024u) {
            CloseHandle(pipe);
            continue;
        }
        char discard[512];
        uint32_t rem = rhdr.length;
        bool ok = true;
        while (rem > 0) {
            uint32_t chunk = rem < sizeof(discard) ? rem : (uint32_t)sizeof(discard);
            if (!read_all(pipe, discard, chunk)) {
                ok = false;
                break;
            }
            rem -= chunk;
        }
        if (!ok) {
            CloseHandle(pipe);
            continue;
        }
        return pipe;
    }
    return INVALID_HANDLE_VALUE;
}

static uint64_t unix_epoch_seconds(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
    const uint64_t EPOCH_DIFF = 116444736000000000ULL;
    return (ticks > EPOCH_DIFF) ? (ticks - EPOCH_DIFF) / 10000000ULL : 0ULL;
}

/* Record the actual serialized activity after a successful pipe write. Set
   VISE_RPC_V2_DIAGNOSTICS=0 to disable this local diagnostic file. */
static void log_sent_activity(const char* payload, DWORD length) {
    char setting[4];
    if (GetEnvironmentVariableA("VISE_RPC_V2_DIAGNOSTICS", setting, sizeof(setting)) &&
        setting[0] == '0') return;
    HMODULE module = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             (LPCWSTR)&log_sent_activity, &module)) return;
    WCHAR path[32768];
    DWORD n = GetModuleFileNameW(module, path, 32768);
    if (!n || n >= 32768) return;
    while (n && path[n - 1] != L'\\' && path[n - 1] != L'/') --n;
    const WCHAR file[] = L"Vise_RPC_V2.diagnostic.log";
    if (!n || n + sizeof(file) / sizeof(file[0]) > 32768) return;
    for (size_t i = 0; i < sizeof(file) / sizeof(file[0]); ++i) path[n + i] = file[i];
    HANDLE out = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(out, payload, length, &written, NULL);
    WriteFile(out, "\r\n", 2, &written, NULL);
    CloseHandle(out);
}

static size_t build_activity_payload(
    char* payload, size_t capacity,
    uint32_t pid,
    uint64_t start_epoch,
    uint32_t nonce,
    const char* details,
    const char* state
) {
    StrBuf sb;
    sb_init(&sb, payload, capacity);
    sb_str(&sb, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":");
    sb_u64(&sb, pid);
    sb_str(&sb, ",\"activity\":{\"type\":0");
    if (details && details[0] != '\0') {
        sb_str(&sb, ",\"details\":\"");
        sb_json_str(&sb, details);
        sb_char(&sb, '"');
    }
    if (state && state[0] != '\0') {
        sb_str(&sb, ",\"state\":\"");
        sb_json_str(&sb, state);
        sb_char(&sb, '"');
    }
    /* Vise_RPC_V2 additions: external small image and community button. */
    sb_str(&sb, ",\"assets\":{\"small_image\":\"");
    sb_str(&sb, "https://www.image2url.com/r2/default/images/1797469088299-0700abcd-e20e-4e19-aca8-371144745d5f.png");
    sb_str(&sb, "\",\"small_text\":\"discord.gg/stgz\"}");
    sb_str(&sb, ",\"buttons\":[{\"label\":\"Join our Discord\",\"url\":\"https://discord.gg/stgz\"}]");
    sb_str(&sb, ",\"timestamps\":{\"start\":");
    sb_u64(&sb, start_epoch);
    sb_str(&sb, "}}},\"nonce\":\"");
    sb_u64(&sb, nonce);
    sb_str(&sb, "\"}");

    return sb.len;
}

static bool discord_send_activity(HANDLE pipe, uint32_t pid, uint64_t start_epoch,
                                  uint32_t nonce, const char* details, const char* state) {
    char payload[1536];
    size_t len = build_activity_payload(payload, sizeof(payload), pid, start_epoch, nonce, details, state);
    bool sent = discord_send_frame(pipe, 1, payload, (uint32_t)len);
    if (sent) log_sent_activity(payload, (DWORD)len);
    return sent;
}

/* ---------------- Mod Background Worker & DLL Entry ---------------- */

#ifndef DISCORD_RPC_TESTING

static volatile LONG g_stop = 0;
static HANDLE g_stop_event = NULL;
static HANDLE g_worker_thread = NULL;

typedef struct {
    HANDLE   pipe;
    uint32_t pid;
    uint64_t start_epoch;   /* timestamps.start - set once, never reset */
    uint32_t nonce;
    bool     has_sent;
    char     details[256];
    char     state[256];
    char     last_details[256];
    char     last_state[256];
} RpcLink;

static void link_close(RpcLink* l) {
    if (l->pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(l->pipe);
        l->pipe = INVALID_HANDLE_VALUE;
    }
    l->has_sent = false;
}

/* Sends the current details/state when connected and changed (or never sent on this pipe). */
static void link_publish(RpcLink* l) {
    if (l->pipe == INVALID_HANDLE_VALUE) return;
    if (!discord_drain_nonblocking(l->pipe)) {
        link_close(l);
        return;
    }
    if (l->has_sent && str_equal(l->details, l->last_details) && str_equal(l->state, l->last_state)) return;
    if (discord_send_activity(l->pipe, l->pid, l->start_epoch, l->nonce++, l->details, l->state)) {
        StrBuf b1, b2;
        sb_init(&b1, l->last_details, sizeof(l->last_details)); sb_str(&b1, l->details);
        sb_init(&b2, l->last_state, sizeof(l->last_state));     sb_str(&b2, l->state);
        l->has_sent = true;
    } else {
        link_close(l);
    }
}

static void worker_sleep(DWORD ms) {
    if (g_stop_event) WaitForSingleObject(g_stop_event, ms);
    else Sleep(ms);
}

static DWORD WINAPI rpc_worker_thread(LPVOID unused) {
    (void)unused;

    char app_id[32];
    if (!read_app_id(app_id, sizeof(app_id))) {
        return 0;
    }

    RpcLink link;
    memset(&link, 0, sizeof(link));
    link.pipe = INVALID_HANDLE_VALUE;
    link.pid = GetCurrentProcessId();
    link.start_epoch = unix_epoch_seconds();
    link.nonce = 1;

    /* Until valid Vise_RPC_V2 game telemetry exists, this is the presence that gets published. */
    /* The loading presence has a details line only; the state line stays empty. */
    StrBuf init_d;
    sb_init(&init_d, link.details, sizeof(link.details)); sb_str(&init_d, LOADING_DETAILS);

    const GamePresenceState* target = NULL;
    ULONGLONG last_pipe_attempt = 0;
    ULONGLONG last_scan_attempt = 0;

    GamePresenceState last_st;
    ViseRpcV2Telemetry last_tel;
    memset(&last_st, 0, sizeof(last_st));
    memset(&last_tel, 0, sizeof(last_tel));
    bool telemetry_ready = false;
    bool has_formatted = false;

    while (InterlockedCompareExchange(&g_stop, 0, 0) == 0) {
        /* 1. Discord link first, so the loading presence appears right after IPC connects,
              before (and independent of) the potentially slow game-state scan below. */
        if (link.pipe == INVALID_HANDLE_VALUE) {
            ULONGLONG now = GetTickCount64();
            if (last_pipe_attempt == 0 || (now - last_pipe_attempt) >= PIPE_RETRY_INTERVAL_MS) {
                last_pipe_attempt = now;
                link.pipe = discord_connect(app_id);
                link.has_sent = false;
            }
        }
        link_publish(&link);

        /* 2. Game telemetry (scan throttled; snapshot every poll once found). */
        if (!target) {
            ULONGLONG now = GetTickCount64();
            if (last_scan_attempt == 0 || (now - last_scan_attempt) >= SCAN_RETRY_INTERVAL_MS) {
                last_scan_attempt = now;
                target = find_presence_state_in_process();
            }
        }

        if (target) {
            GamePresenceState st;
            if (snapshot_presence_state(target, &st)) {
                ViseRpcV2Telemetry tel;
                vise_rpc_v2_get_telemetry(&tel);
                if (telemetry_ready && (!st.pres_hash || !tel.valid)) {
                    StrBuf loading;
                    sb_init(&loading, link.details, sizeof(link.details));
                    sb_str(&loading, LOADING_DETAILS);
                    link.state[0] = '\0';
                    has_formatted = false;
                    telemetry_ready = false;
                    link_publish(&link);
                }
                const bool state_changed = !has_formatted || memcmp(&st, &last_st, sizeof(st)) != 0;
                const bool tel_changed = !has_formatted || memcmp(&tel, &last_tel, sizeof(tel)) != 0;
                if (st.pres_hash != 0 && tel.valid && (state_changed || tel_changed)) {
                    char details[256];
                    char state[256];
                    details[0] = '\0';
                    state[0] = '\0';
                    format_presence(&st, details, sizeof(details), state, sizeof(state));
                    apply_telemetry(&st, &tel, details, sizeof(details), state, sizeof(state));

                    StrBuf cd, cs;
                    sb_init(&cd, link.details, sizeof(link.details)); sb_str(&cd, details);
                    sb_init(&cs, link.state, sizeof(link.state));     sb_str(&cs, state);

                    last_st = st;
                    last_tel = tel;
                    has_formatted = true;
                    telemetry_ready = true;
                    link_publish(&link);
                }
            }
        }

        worker_sleep(POLL_INTERVAL_MS);
    }

    link_close(&link);
    return 0;
}

void __cdecl vise_rpc_v2_shutdown(void) {
    InterlockedExchange(&g_stop, 1);
    if (g_stop_event) SetEvent(g_stop_event);
    if (g_worker_thread) {
        /* Must not be called while holding the loader lock (i.e. not from DllMain). */
        if (WaitForSingleObject(g_worker_thread, SHUTDOWN_JOIN_TIMEOUT_MS) == WAIT_OBJECT_0) {
            CloseHandle(g_worker_thread);
            g_worker_thread = NULL;
            if (g_stop_event) {
                CloseHandle(g_stop_event);
                g_stop_event = NULL;
            }
        }
    }
}

BOOL WINAPI DllMain(HMODULE hModule, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        g_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_worker_thread = CreateThread(NULL, 0, rpc_worker_thread, NULL, 0, NULL);
    } else if (reason == DLL_PROCESS_DETACH) {
        /* Never wait here (loader lock). Only signal; vise_rpc_v2_shutdown() does the join. */
        InterlockedExchange(&g_stop, 1);
        if (g_stop_event) SetEvent(g_stop_event);
    }
    return TRUE;
}

#else /* DISCORD_RPC_TESTING */

void __cdecl vise_rpc_v2_shutdown(void) {}

#endif /* DISCORD_RPC_TESTING */

#pragma once
#include <stdint.h>

// Invalid reads, radio off and station changes clear the displayed value immediately.
// A new station must be observed twice before it is displayed.
typedef struct ViseRpcV2RadioFilter {
    uint32_t candidate;
    uint32_t stable;
    unsigned count;
} ViseRpcV2RadioFilter;

static inline uint32_t vise_rpc_v2_radio_update(ViseRpcV2RadioFilter* f, int valid, uint32_t hash, uint32_t off) {
    if (!valid || hash == 0 || hash == off) {
        f->candidate = f->stable = 0;
        f->count = 0;
        return 0;
    }
    if (hash != f->candidate) {
        f->candidate = hash;
        f->stable = 0;
        f->count = 1;
    } else if (f->count < 2) {
        ++f->count;
    }
    if (f->count >= 2) f->stable = hash;
    return f->stable;
}

#pragma once
#include "cpu.h"
#include "direct4z_host.h"

// All pointers are borrowed from the current engine operation. The host must
// never use this as a persistent table or recover ownership from these fields.
struct D4ZPublication {
    uint64_t matrix;
    float row[6];
    uint32_t handle;
    bool writing;
};
struct D4ZFamily {
    struct D4ZEvent6j event;
    struct D4ZMaterial6j entries[256];
};
struct D4ZPlaying {
    enum { BASS_UNKNOWN, BASS_AUTOMATIC, BASS_AUTHORED } coefficient_origin;
    uint64_t owner, instance, voice, channel, member, clip_asset;
    uint64_t node, info, effect, animation, iso;
    uint32_t node_id;
    bool distance_applied; // from the original distance operation
    uint32_t serial;
    const char *clip; // current clip's name, already resolved in the owned scope
    size_t clip_size;
    struct D4ZFamily *family; // optional storage on that exact playing operation
    struct D4ZPublication *publication;
};
bool dkcr6k_family(const Cpu *, struct D4ZEvent6j *, struct D4ZMaterial6j [256]);

// SPDX-License-Identifier: MPL-2.0
// Guest address ranges backed by the Switch host (platform/core_switch.cpp). Kept here so the host
// tests can check that every runtime-owned guest range, including optional player-model data, is mapped.
#pragma once

#include <cstdint>

#include "../mods/player_models_core.h"
#include "../runtime.h"

namespace guest_memory {

struct Range { uint32_t start, size; };

inline constexpr Range kRanges[] = {
    {0x00010000, 0x04000000 - 0x00010000},  // low memory and .text / .rodata of cking.rpx
    {mem::kMem2Start, mem::kMem2End - mem::kMem2Start},
    // A save-state load can probe this header with no model selected, and full states may restore it.
    {player_models::kArea, player_models::kAreaSize},
    {mem::kRuntimeStart, mem::kRuntimeEnd - mem::kRuntimeStart},
    {0xC0000000, 0x02100000},  // import slots, data imports, host function addresses
    {mem::kFgBucket, mem::kFgBucketSize},
    {mem::kMem1, mem::kMem1Size},
};

inline constexpr bool contains(uint32_t address, uint32_t size) {
    for (const Range& r : kRanges)
        if (address >= r.start && uint64_t(address) + size <= uint64_t(r.start) + r.size) return true;
    return false;
}

}  // namespace guest_memory

// SPDX-License-Identifier: MPL-2.0
// The Switch backs selected guest ranges, unlike the desktop's full 4 GiB window. Every range the
// runtime can touch must be present and disjoint; in particular, player models use the MEM2 gap.
#include <cstdio>
#include <iterator>

#include "platform/guest_memory_ranges.h"

static int failures = 0;
#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            failures++;                                                      \
        }                                                                    \
    } while (0)

int main() {
    namespace gm = guest_memory;
    namespace pm = player_models;
    bool modelArea = false;
    for (size_t i = 0; i < std::size(gm::kRanges); i++) {
        const gm::Range& r = gm::kRanges[i];
        CHECK(r.size != 0);
        CHECK(uint64_t(r.start) + r.size <= 0x100000000ull);
        modelArea |= r.start == pm::kArea && r.size == pm::kAreaSize;
        for (size_t j = 0; j < i; j++) {
            const gm::Range& other = gm::kRanges[j];
            CHECK(uint64_t(r.start) + r.size <= other.start || uint64_t(other.start) + other.size <= r.start);
        }
    }
    CHECK(modelArea);
    CHECK(gm::contains(pm::kArea, pm::kHeader));
    CHECK(gm::contains(pm::kArea, pm::kAreaSize));
    CHECK(!gm::contains(pm::kArea + pm::kAreaSize, 1));
    CHECK(gm::contains(mem::kMem2Start, 4));
    CHECK(gm::contains(mem::kRuntimeStart, 4));
    if (failures) return 1;
    std::puts("guest_memory_ranges_test: ok");
    return 0;
}

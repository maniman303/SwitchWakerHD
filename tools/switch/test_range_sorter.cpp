// Host check for gx::submitted::dedupe (submitted_uniforms.h): same result as the old
// range_less sort + keep-first-by-address, including duplicate addresses with mixed sizes.
// Build/run: clang++ -std=c++17 -O2 tools/switch/test_range_sorter.cpp -o build/test_range_sorter
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

#include "../../runtime/src/gx2/submitted_uniforms.h"

using gx2::submitted::Range;

static std::vector<Range> reference(std::vector<Range> r) {
  std::sort(r.begin(), r.end(), [](const Range& a, const Range& b) {
    return a.addr != b.addr ? a.addr < b.addr : a.size > b.size;
  });
  std::vector<Range> out;
  for (const Range& x : r)
    if (out.empty() || out.back().addr != x.addr) out.push_back(x);
  return out;
}

static bool same(const std::vector<Range>& a, const std::vector<Range>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (a[i].addr != b[i].addr || a[i].size != b[i].size) return false;
  return true;
}

static void check(std::vector<Range> r) {
  const std::vector<Range> want = reference(r);
  gx2::submitted::dedupe(r);
  assert(same(r, want));
}

int main() {
  check({});
  check({{10, 4}});
  check({{10, 4}, {10, 9}, {10, 9}, {10, 1}, {5, 7}});
  check({{0x100, 1}, {0x10, 2}, {0x1000, 3}, {0x100000, 4}});
  std::mt19937 rng(12345);
  for (int round = 0; round < 500; round++) {
    const size_t n = rng() % 400;
    std::vector<Range> v;
    v.reserve(n);
    // few distinct addresses, many sizes: exercises grouping and the >=64 radix path
    const uint32_t span = 1 + (rng() % 200);
    for (size_t i = 0; i < n; i++) v.push_back({(rng() % span) * 16, 1 + rng() % 0x1000});
    check(v);
  }
  std::puts("test_range_sorter: PASS");
  return 0;
}

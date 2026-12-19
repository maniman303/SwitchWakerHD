// CPU cache maintenance for memory the GPU reads or writes (Switch): the data cache is not coherent
// with the GPU. Horizon exposes kernel cache operations to a process whose launcher hints them
// (svcStoreProcessDataCache / svcFlushDataCache / svcInvalidateProcessDataCache), the same operations
// Cemu's Switch port uses for its imported MEM2. Without them the zero-copy paths stay off. No-ops on
// the other hosts (their GPU APIs take care of coherence).
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace switchcache {

// the cache operations this process may use (clean is what a GPU read of CPU-written data needs)
bool available();
// guest range the GPU reads directly (memory.cpp's import); clean_guest only touches it
void watch_guest(uint32_t start, uint32_t size);
// set by watch_guest: true when a watched range is registered (defer_guest does anything), and
// when deferring is enabled too (flush_deferred can have a pending range)
extern std::atomic<bool> g_watch_on;
extern std::atomic<bool> g_defer_on;
extern std::atomic<uint32_t> g_deferred_count;
// write the CPU's dirty lines back: before the GPU reads the range. false: the operation failed
bool clean(void* address, size_t size);
bool clean_guest(uint32_t addr, uint32_t size);
// the inline wrappers skip the TLS/function work when the MEM2 import is off (the default)
void defer_guest_slow(uint32_t addr, uint32_t size);
inline void defer_guest(uint32_t addr, uint32_t size) {
    if (__builtin_expect(g_watch_on.load(std::memory_order_acquire), 0)) defer_guest_slow(addr, size);
}
void flush_deferred_slow();
inline void flush_deferred() {
    if (__builtin_expect(g_defer_on.load(std::memory_order_relaxed) &&
                         g_deferred_count.load(std::memory_order_relaxed) != 0, 0))
        flush_deferred_slow();
}
// the render thread's batched cache cleans (main-thread NoSync ranges drained before each command chunk)
void set_render_batching(bool on);
void drain_render_cleans();
// write back and drop: before the GPU writes the range
bool flush(void* address, size_t size);
// drop the CPU's lines: after the GPU wrote the range, before the CPU reads it
bool invalidate(void* address, size_t size);
bool invalidate_guest(uint32_t addr, uint32_t size);

}  // namespace switchcache

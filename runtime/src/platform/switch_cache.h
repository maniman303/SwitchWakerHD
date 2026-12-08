// CPU cache maintenance for memory the GPU reads or writes (Switch): the data cache is not coherent
// with the GPU. Horizon exposes kernel cache operations to a process whose launcher hints them
// (svcStoreProcessDataCache / svcFlushDataCache / svcInvalidateProcessDataCache), the same operations
// Cemu's Switch port uses for its imported MEM2. Without them the zero-copy paths stay off. No-ops on
// the other hosts (their GPU APIs take care of coherence).
#pragma once
#include <cstddef>
#include <cstdint>

namespace switchcache {

// the cache operations this process may use (clean is what a GPU read of CPU-written data needs)
bool available();
// guest range the GPU reads directly (memory.cpp's import); clean_guest only touches it
void watch_guest(uint32_t start, uint32_t size);
// write the CPU's dirty lines back: before the GPU reads the range. false: the operation failed
bool clean(void* address, size_t size);
bool clean_guest(uint32_t addr, uint32_t size);
// write back and drop: before the GPU writes the range
bool flush(void* address, size_t size);
// drop the CPU's lines: after the GPU wrote the range, before the CPU reads it
bool invalidate(void* address, size_t size);
bool invalidate_guest(uint32_t addr, uint32_t size);

}  // namespace switchcache

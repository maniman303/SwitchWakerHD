// Cache maintenance for GPU-visible guest memory (switch_cache.h): the kernel's data-cache syscalls
// on Horizon, where the launcher hints them; nothing elsewhere.
#include "switch_cache.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <vector>

#include "../runtime.h"
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace switchcache {
namespace {

std::atomic<uint32_t> g_watchStart{0}, g_watchEnd{0};
bool watched(uint32_t addr, uint32_t size) {
    const uint32_t start = g_watchStart.load(std::memory_order_relaxed), end = g_watchEnd.load(std::memory_order_relaxed);
    return size && start < end && addr < end && uint64_t(addr) + size > start;
}

#ifdef __SWITCH__
enum class Op { Clean, Flush, Invalidate };

// the process the cache syscalls operate on (the whole process's caches for a range, whichever core
// wrote it: the game thread writes, the render thread binds)
Handle process() {
    static const Handle h = envGetOwnProcessHandle();
    return h;
}
bool can_store() {
    static const bool v = process() != INVALID_HANDLE && envIsSyscallHinted(0x5E);
    return v;
}
bool can_flush() {
    static const bool v = envIsSyscallHinted(0x2B);
    return v;
}
bool can_invalidate() {
    static const bool v = process() != INVALID_HANDLE && envIsSyscallHinted(0x5D);
    return v;
}
bool sync(Op op, void* address, size_t size) {
    if (!address || !size) return true;
    const bool store = can_store(), flush = can_flush(), invalidate = can_invalidate();
    if (op == Op::Clean ? (!store && !flush) : op == Op::Flush ? !flush : !invalidate) return true;
    // bounded calls: the syscalls take the whole range, but a very large clean holds the kernel long
    constexpr size_t kStep = 32u << 20;
    const uintptr_t at = reinterpret_cast<uintptr_t>(address);
    for (size_t done = 0; done < size; done += kStep) {
        const size_t n = std::min(kStep, size - done);
        Result rc;
        if (op == Op::Invalidate)
            rc = svcInvalidateProcessDataCache(process(), at + done, n);
        else if (op == Op::Clean && store)
            rc = svcStoreProcessDataCache(process(), at + done, n);
        else
            rc = svcFlushDataCache(reinterpret_cast<void*>(at + done), n);
        if (R_FAILED(rc)) {
            static std::atomic<int> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 4)
                LOG("[mem] cache operation %d on %zu bytes at %p failed: 0x%X (zero-copy data may be stale)",
                    int(op), n, reinterpret_cast<void*>(at + done), rc);
            return false;
        }
    }
    return true;
}
#endif

}  // namespace

bool available() {
#ifdef __SWITCH__
    return can_store() || can_flush();
#else
    return false;
#endif
}

void watch_guest(uint32_t start, uint32_t size) {
    g_watchStart.store(start, std::memory_order_relaxed);
    g_watchEnd.store(start + size, std::memory_order_relaxed);
}

bool clean(void* address, size_t size) {
#ifdef __SWITCH__
    return sync(Op::Clean, address, size);
#else
    (void)address;
    (void)size;
    return true;
#endif
}

bool clean_guest(uint32_t addr, uint32_t size) {
    if (!watched(addr, size)) return true;
    return clean(mem::ptr(addr), size);
}

bool flush(void* address, size_t size) {
#ifdef __SWITCH__
    return sync(Op::Flush, address, size);
#else
    (void)address;
    (void)size;
    return true;
#endif
}

bool invalidate(void* address, size_t size) {
#ifdef __SWITCH__
    return sync(Op::Invalidate, address, size);
#else
    (void)address;
    (void)size;
    return true;
#endif
}

bool invalidate_guest(uint32_t addr, uint32_t size) {
    if (!watched(addr, size)) return true;
    return invalidate(mem::ptr(addr), size);
}

}  // namespace switchcache

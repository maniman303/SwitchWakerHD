// Cache maintenance for GPU-visible guest memory (switch_cache.h): the kernel's data-cache syscalls
// on Horizon, where the launcher hints them; nothing elsewhere.
#include "switch_cache.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <utility>
#include <vector>

#include "../runtime.h"
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace switchcache {

std::atomic<bool> g_watch_on{false}, g_defer_on{false};
std::atomic<uint32_t> g_deferred_count{0};
namespace {
std::atomic<bool> g_render_batching{false};
std::mutex g_clean_mutex;
std::vector<std::pair<uint32_t, uint32_t>> g_clean_pending;
}

namespace {

std::atomic<uint32_t> g_watchStart{0}, g_watchEnd{0};
bool watched(uint32_t addr, uint32_t size) {
    const uint32_t start = g_watchStart.load(std::memory_order_relaxed), end = g_watchEnd.load(std::memory_order_relaxed);
    return size && start < end && addr < end && uint64_t(addr) + size > start;
}
bool defer_on() {
    static const bool v = [] {
        const char* e = getenv("WWHD_DC_DEFER");
        return !(e && *e == '0');
    }();
    return v;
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
    g_watch_on.store(size != 0, std::memory_order_release);
    g_defer_on.store(size != 0 && defer_on(), std::memory_order_release);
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

namespace {
thread_local std::vector<std::pair<uint32_t, uint32_t>> g_deferred;  // (worklog S6) NoSync ranges queued
}  // namespace

void set_render_batching(bool on) { g_render_batching.store(on, std::memory_order_release); }

void drain_render_cleans() {
    if (!g_render_batching.load(std::memory_order_relaxed)) return;
    thread_local std::vector<std::pair<uint32_t, uint32_t>> ranges;
    {
        std::lock_guard<std::mutex> lk(g_clean_mutex);
        if (g_clean_pending.empty()) return;
        ranges.swap(g_clean_pending);  // both vectors keep their capacity across swaps
    }
    std::sort(ranges.begin(), ranges.end());
    uint32_t start = ranges[0].first, end = start + ranges[0].second;
    for (size_t i = 1; i <= ranges.size(); i++) {
        if (i < ranges.size() && uint64_t(ranges[i].first) <= uint64_t(end) + 64) {
            end = std::max(end, ranges[i].first + ranges[i].second);
            continue;
        }
        if (watched(start, end - start)) clean(mem::ptr(start), end - start);
        if (i < ranges.size()) start = ranges[i].first, end = start + ranges[i].second;
    }
    ranges.clear();
}

void flush_deferred_slow() {
    if (g_deferred.empty()) return;
    const uint32_t pending = (uint32_t)g_deferred.size();
    if (g_render_batching.load(std::memory_order_acquire) && threads::current_is_main()) {
        std::lock_guard<std::mutex> lk(g_clean_mutex);
        g_clean_pending.insert(g_clean_pending.end(), g_deferred.begin(), g_deferred.end());
        g_deferred.clear();
        g_deferred_count.fetch_sub(pending, std::memory_order_relaxed);
        return;
    }
    if (pending == 1) {  // the common case: one pending NoSync range, no sort or allocation
        const auto r = g_deferred[0];
        g_deferred.clear();  // keep capacity: this thread reuses it for the next range
        g_deferred_count.fetch_sub(1, std::memory_order_relaxed);
        if (watched(r.first, r.second)) clean(mem::ptr(r.first), r.second);
        return;
    }
    auto& ranges = g_deferred;
    std::sort(ranges.begin(), ranges.end());
    uint32_t start = ranges[0].first, end = ranges[0].first + ranges[0].second;
    for (size_t i = 1; i <= ranges.size(); i++) {
        if (i < ranges.size() && uint64_t(ranges[i].first) <= uint64_t(end) + 64) {
            end = std::max(end, ranges[i].first + ranges[i].second);
            continue;
        }
        if (watched(start, end - start)) clean(mem::ptr(start), end - start);
        if (i < ranges.size()) start = ranges[i].first, end = ranges[i].first + ranges[i].second;
    }
    ranges.clear();  // keep capacity for the next batch on this thread
    g_deferred_count.fetch_sub(pending, std::memory_order_relaxed);
}

void defer_guest_slow(uint32_t addr, uint32_t size) {
#ifdef __SWITCH__
    if (!defer_on() || !watched(addr, size)) {
        clean_guest(addr, size);
        return;
    }
    g_deferred.emplace_back(addr, size);
    g_deferred_count.fetch_add(1, std::memory_order_relaxed);
    if (g_deferred.size() >= 8192) flush_deferred_slow();
#else
    (void)addr;
    (void)size;
#endif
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

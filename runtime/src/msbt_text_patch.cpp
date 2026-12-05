// The port's text replacements at the message-binary loader: lms::MessageBinary::open (0x0273A0C4)
// is called once for every MSBT file the game loads (dialogue/menu message sets, layout messages and
// fan translations). Its argument is the decompressed "MsgStdBn" file; the returned reader keeps a
// pointer to that buffer, so the rebuilt buffer must live as long as the archive and must be part of
// the guest state the port saves (a reader restored from a save state still points at it): it is a
// runtime_alloc object, guest-visible like the game's own message data. The original file buffer
// belongs to the game's resource loader, so the replacement is a copy, cached by content so a reload
// of the same file reuses it instead of growing the runtime arena.
//
// The game's 2D language packs are exactly where "Wii U" appears (message.msbt, message4.msbt,
// Information/MenuMiiverse/Pause/SelectController/SequenceOption/SequenceWindow/KeyboardTextArea
// _msbt.szs); the same rules run for every language and for fan-translation packs.
#include "msbt_text_patch.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include "runtime.h"

namespace {

#ifdef __SWITCH__  // the game's "Wii U" is the original on the other builds
// The rebuilt MSBTs of this session. The game keeps the reader's mData pointer, so nothing here is
// freed; the resources are a handful of small archives, and the cap only guards the runtime arena.
struct Patched {
    uint64_t hash;
    uint32_t size;
    uint32_t address;
};
std::mutex g_lock;
std::vector<Patched> g_patched;
uint32_t g_patched_bytes = 0;
constexpr uint32_t kMaxPatchedBytes = 16u << 20;  // the EU message.msbt alone is ~340 KiB

uint64_t hash_bytes(const uint8_t* data, size_t size) {
    uint64_t hash = 1469598103934665603ull;  // FNV-1a
    for (size_t i = 0; i < size; i++) {
        hash ^= data[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

bool guest_range(uint32_t address, uint32_t size) {
    const uint64_t end = uint64_t(address) + size;
    return (address >= mem::kMem2Start && end <= mem::kMem2End) ||
           (address >= mem::kMem1 && end <= uint64_t(mem::kMem1) + mem::kMem1Size) ||
           (address >= mem::kFgBucket && end <= uint64_t(mem::kFgBucket) + mem::kFgBucketSize) ||
           (address >= mem::kRuntimeStart && end <= mem::kFixedStart);
}

uint32_t patched_file(uint32_t file) {
    if (!guest_range(file, 0x20)) return 0;
    const uint8_t* data = mem::ptr(file);
    if (std::memcmp(data, "MsgStdBn", 8) != 0 || data[8] != 0xFE || data[9] != 0xFF) return 0;
    const uint32_t declared = msbt_text_patch::read32(data + 0x12);
    if (declared < 0x20 || declared > (16u << 20) || !guest_range(file, declared)) return 0;
    const uint64_t hash = hash_bytes(data, declared);

    uint32_t replaced = 0;
    std::vector<uint8_t> out = msbt_text_patch::replace_wii_u(data, declared, &replaced);
    if (out.empty()) return 0;

    std::lock_guard<std::mutex> lock(g_lock);
    for (const Patched& p : g_patched)
        if (p.hash == hash && p.size == out.size()) return p.address;
    if (g_patched_bytes + out.size() > kMaxPatchedBytes) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG("[text] no room in the 16 MiB text arena for another MSBT: the rest keeps the game's text");
        }
        return 0;
    }
    const uint32_t address = mem::runtime_alloc(uint32_t(out.size()), 16);
    std::memcpy(mem::ptr(address), out.data(), out.size());
    g_patched.push_back({hash, uint32_t(out.size()), address});
    g_patched_bytes += uint32_t(out.size());
    LOG("[text] MSBT %08X (%u bytes): %u replacement(s) (Wii U GamePad->Switch screen, Wii U->Switch), "
        "rebuilt to %u bytes",
        file, declared, replaced, uint32_t(out.size()));
    return address;
}
#endif

}  // namespace

extern "C" void __attribute__((weak)) f_0273A0C4_orig(Cpu*);  // weak: a gen without the hook still links

extern "C" void hook_0273A0C4(Cpu* c) {
    if (!f_0273A0C4_orig) return;
#ifdef __SWITCH__
    if (const uint32_t patched = patched_file(c->r[3])) c->r[3] = patched;
#endif
    f_0273A0C4_orig(c);
}

// Native replacement for JPADrawExecBillBoard::exec (02832B34).
// Same corner/vertex math as the recompiled function (JPAConstructArray has no effect: its
// JPAVec2Construct callback is empty, and every corner field is written right after it), with the
// matrix multiply and inverse inlined instead of going through their guest-register forms. The
// inverse is cached on the 12 matrix words: one draw matrix is used by every particle of a pass.
// Listed in tools/recomp/hooks_perf.txt.
// WWHD_HOOK_CHECK=1 compares the native math with the generated JPAMultVec/JPAInverse helpers.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "guest_addr.h"
#include "runtime.h"
#include "gx2/gx2_fast.h"
#include "mods/mod_actor_shadow_proof.h"
#include "platform/switch_cache.h"
#include "write_watch.h"

extern "C" void f_02832B34_orig(Cpu* c);
extern "C" void f_02825158(Cpu* c);
extern "C" void f_028255F8(Cpu* c);
extern "C" void f_0282D248(Cpu* c);
extern "C" void f_0282D3A0(Cpu* c);
extern "C" void f_0282B280(Cpu* c);
extern "C" void hook_027BFE5C(Cpu* c);
extern "C" void hook_027FE5B8(Cpu* c);
extern "C" void hook_027FF9C0(Cpu* c);
extern "C" void hook_027FB678(Cpu* c);
extern "C" void f_027FF9C0(Cpu* c);
extern "C" void imp_gx2_GX2DrawIndexedEx(Cpu* c);
extern "C" void imp_gx2_GX2SetPointSize(Cpu* c);
extern "C" void f_028E8F64(Cpu* c);
extern "C" void f_028E91EC(Cpu* c);
extern "C" void f_027F9AE0(Cpu* c);
extern "C" void f_028266C0(Cpu* c);
extern "C" void f_02826720(Cpu* c);
extern "C" void f_0282685C(Cpu* c);
extern "C" void f_028268C8(Cpu* c);
extern "C" void f_0281FB08(Cpu* c);
extern "C" void f_0281FBAC(Cpu* c);
extern "C" void f_0281FA98(Cpu* c);
extern "C" void f_0282DCBC(Cpu* c);

namespace {
const uint32_t kRenderCallbackQueueSlot = GD(0x101F997C);
const uint32_t kPipelineCoreSlots = GD(0x104A0BC0);
const uint32_t kParentDrawState = GD(0x104B4CFC);
const uint32_t kChildDrawState = GD(0x104B4A84);
inline double s(double v) { return to_single(v); }
inline double ldf(uint32_t ea) { return ldf32(ea); }
inline double lfs(uint32_t w) { return ppc_lfs_value(w); }
inline uint32_t stf(double d) { return ppc_stfs_bits(d); }

// JPAMultVec (028E8F64): row-major 3x4 affine transform, paired-single rounding steps as generated.
void mult_vec_m(const double m[12], const uint32_t in[3], uint32_t out[3]) {
    const double x = lfs(in[0]), y = lfs(in[1]), z = lfs(in[2]);
    for (uint32_t r = 0; r < 3; r++) {
        const double* row = m + r * 4;
        const double e0 = s(row[0] * x), e1 = s(row[1] * y);
        const double a = s(row[2] * z + e0), b = s(row[3] * 1.0 + e1);
        out[r] = stf(s(a + b));
    }
}

void mult_vec(uint32_t mtx, const uint32_t in[3], uint32_t out[3]) {
    double m[12];
    for (uint32_t n = 0; n < 12; n++) m[n] = ldf(mtx + 4 * n);
    mult_vec_m(m, in, out);
}

// JPAInverse (028E91EC): affine inverse with the generated paired-single operation order, to words.
bool inverse_mtx_m(const double m[12], uint32_t out[12]) {
    const double a = m[0], b = m[1], c = m[2];
    const double d = m[4], e = m[5], f = m[6];
    const double g = m[8], h = m[9], i = m[10];

    const double e0 = s(e * c), e1 = s(f * a);
    const double h0 = s(h * f), h1 = s(i * d);
    const double c00 = s(b * f - e0), c01 = s(c * d - e1);
    const double c10 = s(b * i), c11 = s(c * g);
    const double c20 = s(e * i - h0), c21 = s(f * g - h1);
    const double d0 = s(e * g), d1 = s(f * 1.0);
    const double c30 = s(h * c - c10), c31 = s(i * a - c11);
    double f7_0 = s(a * c20), f7_1 = s(1.0 * c21);
    const double f9_0 = s(a * h), f9_1 = s(1.0 * i);
    const double f8_0 = s(b * d), f8_1 = s(c * 1.0);
    f7_0 = s(d * c30 + f7_0);
    f7_1 = s(1.0 * c31 + f7_1);
    const double zero0 = s(c - c), zero1 = s(a - a);
    const double d20 = s(d * h - d0), d21 = s(1.0 * i - d1);
    const double det = s(g * c00 + f7_0), det1 = s(1.0 * c01 + f7_1);
    const double c40 = s(b * g - f9_0), c41 = s(c * 1.0 - f9_1);
    const double c50 = s(a * e - f8_0), c51 = s(1.0 * f - f8_1);
    if (det == zero0) return false;
    (void)zero1;

    const double r = s(ppc_fres(det));
    const double r2 = s(r + r);
    const double p0 = s(det * r), p1 = s(det1 * r);
    const double inv = s(-(r * p0 - r2));
    const double inv1 = s(-(r * p1 - r2));
    (void)inv1;

    const double m03 = m[3];                     // mtx + 0x0C
    const double i00 = s(c20 * inv), i10 = s(c21 * inv);
    const double m13 = m[7];                     // mtx + 0x1C
    const double i01 = s(c30 * inv), i11 = s(c31 * inv);
    const double m23 = m[11];                    // mtx + 0x2C
    const double i02 = s(c00 * inv), i12 = s(c01 * inv);
    const double i20 = s(d20 * inv), i21 = s(c40 * inv);
    const double i22 = s(c50 * inv);

    double t0 = s(i00 * m03), t1 = s(i10 * m03);
    t0 = s(i01 * m13 + t0);
    t1 = s(i11 * m13 + t1);
    t0 = s(-(i02 * m23 + t0));
    t1 = s(-(i12 * m23 + t1));
    double t2 = s(i20 * m03);
    t2 = s(i21 * m13 + t2);
    t2 = s(-(i22 * m23 + t2));

    out[0] = stf(i00); out[1] = stf(i01); out[2] = stf(i02); out[3] = stf(t0);
    out[4] = stf(i10); out[5] = stf(i11); out[6] = stf(i12); out[7] = stf(t1);
    out[8] = stf(i20); out[9] = stf(i21); out[10] = stf(i22); out[11] = stf(t2);
    return true;
}

struct MatrixCache {
    uint32_t words[12];
    double m[12];
    uint32_t invBits[12];
    double inv[12];  // lfs(invBits), the values the corner multiply reads
    bool valid;
};
thread_local MatrixCache g_mtx_cache{};

// One matrix load and comparison per particle; the inverse and its double form are computed only when the
// draw matrix changed (the corner loop otherwise re-read and re-converted all 24 matrix words every particle).
bool cached_matrix(uint32_t mtx, const double*& m, const double*& invM, uint32_t invBits[12]) {
    uint32_t w[12];
    for (uint32_t n = 0; n < 12; n++) w[n] = ld32(mtx + 4 * n);
    if (g_mtx_cache.valid && !std::memcmp(g_mtx_cache.words, w, sizeof(w))) {
        m = g_mtx_cache.m;
        invM = g_mtx_cache.inv;
        std::memcpy(invBits, g_mtx_cache.invBits, sizeof(g_mtx_cache.invBits));
        return true;
    }
    for (uint32_t n = 0; n < 12; n++) g_mtx_cache.m[n] = ppc_lfs_value(w[n]);
    if (!inverse_mtx_m(g_mtx_cache.m, g_mtx_cache.invBits)) return false;
    for (uint32_t n = 0; n < 12; n++) g_mtx_cache.inv[n] = ppc_lfs_value(g_mtx_cache.invBits[n]);
    std::memcpy(g_mtx_cache.words, w, sizeof(w));
    g_mtx_cache.valid = true;
    m = g_mtx_cache.m;
    invM = g_mtx_cache.inv;
    std::memcpy(invBits, g_mtx_cache.invBits, sizeof(g_mtx_cache.invBits));
    return true;
}

const bool g_check = [] {
    const char* e = std::getenv("WWHD_HOOK_CHECK");
    return e && *e && std::strcmp(e, "0") != 0;
}();

uint32_t check_scratch() {
    static thread_local uint32_t a = 0;
    if (!a) a = mem::host_alloc(0x100, 16);
    return a;
}

void check_mult_vec(const Cpu* c, uint32_t mtx, const uint32_t in[3], uint32_t out[3]) {
    const uint32_t s = check_scratch();
    for (uint32_t n = 0; n < 3; n++) st32(s + 4 * n, in[n]);
    Cpu t = *c;
    t.r[3] = mtx; t.r[4] = s; t.r[5] = s + 0x10;
    f_028E8F64(&t);
    for (uint32_t n = 0; n < 3; n++) out[n] = ld32(s + 0x10 + 4 * n);
}

bool check_inverse(const Cpu* c, uint32_t mtx, uint32_t out[12]) {
    const uint32_t s = check_scratch();
    Cpu t = *c;
    t.r[3] = mtx; t.r[4] = s + 0x20;
    f_028E91EC(&t);
    const bool ok = t.r[3] != 0;
    for (uint32_t n = 0; n < 12; n++) out[n] = ld32(s + 0x20 + 4 * n);
    return ok;
}

uint64_t g_calls, g_mismatches;
void mismatch(const char* what) {
    if (g_mismatches++ < 20)
        LOG("[hook check] BillBoard (02832B34) MISMATCH %s (call %llu)", what, (unsigned long long)g_calls);
}

// Direct guest call from a native hook: if the target is a known guest function run it in place
// (no extra guest frame, like the original PPC_ICALL); otherwise the generic guest_call path.
// A small direct-mapped cache replaces the runtime call on the hot virtual-method targets.
// Native j3d::RenderUniformPair::advance (027FB678, reached through hook_027FB678's normal path):
// swaps the two uniform buffers and appends the callback to the frame worker queue directly,
// without the per-call OSGetCoreId HLE import (which also drained deferred cache ranges).
extern "C" void jpa_uniform_pair_advance(Cpu* c) {
    const uint32_t u = c->r[3];
    const uint32_t active = ld32(u + 0x48);
    st32(u + 0x4C, active);
    st32(u + 0x48, active == 0 ? 1u : 0u);
    const uint32_t queue = ld32(kRenderCallbackQueueSlot);
    if (ld8(queue + 0xD0) != 0) {
        int core = threads::current_core();
        if (core < 0) core = 1;
        const uint32_t slot = ld32(kPipelineCoreSlots + 4u * (uint32_t)core);
        if (slot > 2) return;
        const uint32_t input = queue + 0xD8 + slot * 0xCu;
        const uint32_t count = ld32(input);
        if ((int32_t)count < (int32_t)ld32(input + 4)) {
            st32(ld32(input + 8) + count * 4u, u + 0x54);
            st32(input, ld32(input) + 1u);
        }
        return;
    }
    c->r[3] = queue;
    c->r[4] = u + 0x54;
    f_027F9AE0(c);
}

struct GuestCallSlot { uint32_t fn; PpcFunc f; };
GuestCallSlot g_call_cache[64];
uint32_t call_guest(Cpu* c, uint32_t fn, std::initializer_list<uint32_t> args) __attribute__((always_inline));
inline uint32_t call_guest(Cpu* c, uint32_t fn, std::initializer_list<uint32_t> args) {
    GuestCallSlot& slot = g_call_cache[((fn >> 2) ^ (fn >> 9)) & 63];
    PpcFunc f = slot.fn == fn ? slot.f : nullptr;
    if (slot.fn != fn) {
        f = dispatch::lookup(fn);
        slot.fn = fn;
        slot.f = f;
    }
    if (!f) return guest_call(c, fn, args);
    const uint32_t save_lr = c->lr, save_sp = c->r[1];
    int i = 3;
    for (uint32_t a : args) c->r[i++] = a;
    c->lr = 0;
    f(c);
    c->r[1] = save_sp;
    c->lr = save_lr;
    return c->r[3];
}

bool skip_anm_tone(Cpu* c, uint32_t self, uint32_t emitter) __attribute__((always_inline));
inline bool skip_anm_tone(Cpu* c, uint32_t self, uint32_t emitter) {
    if (!ld8(self + 0x122)) return false;
    const uint32_t blocks = ld32(emitter + 0x1E0);
    const uint32_t shape = ld32(blocks + 4);
    const uint32_t vtable = ld32(shape);
    const uint32_t fn = ld32(vtable + 0x104);
    return call_guest(c, fn, {shape}) != 0;
}

inline void prefetch_particle(uint32_t p) {
    const uint8_t* q = mem::ptr(p);
    __builtin_prefetch(q + 0x000, 0, 2);
    __builtin_prefetch(q + 0x040, 0, 2);
    __builtin_prefetch(q + 0x080, 0, 2);
    __builtin_prefetch(q + 0x0C0, 0, 2);
    __builtin_prefetch(q + 0x100, 0, 2);
    __builtin_prefetch(q + 0x140, 0, 2);
}
}  // namespace

// hook-abi: 0281FBD8 reads=r1,r3 writes=r1,r3,r4,r5,r6,r7,r8,r9,r10,r11,r12,f0,f1,f2,f3,f4,f5,f6,f7,f8,f9,f10,f11,f12,f13 calls=orig
extern "C" void hook_0281FBD8(Cpu* c) {
    const uint32_t emitter = c->r[3];
    const uint32_t save_lr = c->lr;
    const uint32_t list = emitter + 0x1ACu;
    uint32_t node = ld32(list);
    if (!node) return;
    uint32_t nextNode = ld32(node + 0xCu);
    if (nextNode) __builtin_prefetch(mem::ptr(nextNode), 0, 2);
    while (node) {
        const uint32_t particle = ld32(node);
        uint32_t look = 0;
        if (nextNode) {
            look = ld32(nextNode);
            if (look) prefetch_particle(look);
            const uint32_t lookNext = ld32(nextNode + 0xCu);
            if (lookNext) __builtin_prefetch(mem::ptr(lookNext), 0, 2);
        }
        const uint8_t delay = ld8(particle + 0x10Cu);
        if (delay) {
            const uint8_t left = (uint8_t)(delay - 1);
            st8(particle + 0x10Cu, left);
            if (!left) {
                c->r[3] = emitter; c->r[4] = particle; c->r[5] = list;
                f_0281FA98(c);
            }
        } else {
            c->r[3] = particle;
            f_028266C0(c);
            uint32_t status = ld32(particle + 0xCCu);
            if (status & 0x80u) {
                status |= 2u;
                st32(particle + 0xCCu, status);
                if (status & 2u) {  // always: the deleted particle is released at once
                    c->r[3] = emitter; c->r[4] = particle;
                    f_0281FBAC(c);
                }
            } else {
                c->r[3] = particle;
                f_02826720(c);
                const uint32_t cb = ld32(particle + 0xC8u);
                if (cb) {
                    const uint32_t fn = ld32(ld32(cb) + 0x1Cu);
                    call_guest(c, fn, {cb, emitter, particle});
                }
                status = ld32(particle + 0xCCu);
                if (status & 2u) {
                    c->r[3] = emitter; c->r[4] = particle;
                    f_0281FBAC(c);
                } else {
                    c->r[3] = emitter + 0x9Cu; c->r[4] = particle;
                    f_0282DCBC(c);
                    const uint32_t info = ld32(emitter + 0x1E0u);
                    const uint32_t has = ld32(info + 0xCu);
                    if (has) {
                        c->r[3] = particle;
                        f_028268C8(c);
                        if (c->r[3] != 0) {
                            c->r[3] = emitter; c->r[4] = particle;
                            f_0281FB08(c);
                        }
                    }
                    c->r[3] = particle;
                    f_0282685C(c);
                    status = ld32(particle + 0xCCu);
                    if (status & 2u) {
                        c->r[3] = emitter; c->r[4] = particle;
                        f_0281FBAC(c);
                    }
                }
            }
        }
        const uint32_t afterNode = nextNode ? ld32(nextNode + 0xCu) : 0u;
        if (afterNode) __builtin_prefetch(mem::ptr(afterNode), 0, 2);
        (void)look;
        node = nextNode;
        nextNode = afterNode;
    }
    c->lr = save_lr;
}

// hook-abi: 02832B34 reads=r1,r3,r4,r5,r31 writes=r1,r3,r4 calls=orig
extern "C" void hook_02832B34(Cpu* c) {
    const uint32_t dc = c->r[4], p = c->r[5];
    if ((uint32_t)ld32(p + 0xCC) & 8) return;
    if (ld8(p + 0x122) == 0) {
        c->r[3] = p; c->r[4] = 0;
        f_02825158(c);
        return;
    }
    // Lines read later by this hook and finishGpuBuffers/drawGpu: the pool's active slot and layout records,
    // and the uniform-pair object advance() reads.
    {
        const uint32_t pool0 = ld32(p + 0xE0);
        const uint32_t u = ld32(p + 0xEC);
        if (pool0) {
            __builtin_prefetch(mem::ptr(pool0 + 0x950), 0, 3);
            __builtin_prefetch(mem::ptr(pool0 + 0x000), 0, 2);
            __builtin_prefetch(mem::ptr(pool0 + 0x254), 0, 2);
            __builtin_prefetch(mem::ptr(pool0 + 0x144), 0, 2);
            __builtin_prefetch(mem::ptr(pool0 + 0x254 + 0x144), 0, 2);
            __builtin_prefetch(mem::ptr(pool0 + 0x4A8 + 0x144), 0, 2);
            __builtin_prefetch(mem::ptr(pool0 + 0x6FC + 0x144), 0, 2);
        }
        if (u) {
            __builtin_prefetch(mem::ptr(u + 0x48), 0, 3);
            __builtin_prefetch(mem::ptr(u + 0x54), 0, 2);
        }
    }

    const int32_t view = (int32_t)ld32(p + 0x124);
    uint32_t clip = ld32(dc);
    if (view >= 0) clip = ld32(dc + 4 + ((uint32_t)rotl32((uint32_t)view, 2) & 0xFFFFFFFCu));

    const double pivotX = ldf(clip + 0x0C), globalX = ldf(clip + 0x04);
    const double pivotY = ldf(clip + 0x10), globalY = ldf(clip + 0x08);
    const double scaleX = ldf(p + 0x9C), scaleY = ldf(p + 0xA0);
    const double right = s(scaleX * s(globalX - pivotX));
    const double left = s(scaleX * s(globalX + pivotX));
    const double bottom = s(scaleY * s(globalY - pivotY));
    const double top = s(scaleY * s(globalY + pivotY));

    // Corner stack words: the original stores the four corners with stfs and reads them back.
    uint32_t cornerWords[4][2] = {
        {stf(-left), stf(top)},
        {stf(right), stf(top)},
        {stf(right), stf(-bottom)},
        {stf(-left), stf(-bottom)},
    };
    double corner[4][2];
    for (uint32_t n = 0; n < 4; n++)
        corner[n][0] = lfs(cornerWords[n][0]), corner[n][1] = lfs(cornerWords[n][1]);

    const uint32_t posIn[3] = {ld32(p + 0x28), ld32(p + 0x2C), ld32(p + 0x30)};
    const uint32_t mtx = ld32(clip + 0x34);
    const double *m, *invM;
    uint32_t inv[12];
    if (!cached_matrix(mtx, m, invM, inv)) {
        f_02832B34_orig(c);
        return;
    }
    uint32_t posOut[3];
    mult_vec_m(m, posIn, posOut);

    if (g_check) {
        uint32_t refPos[3], refInv[12];
        check_mult_vec(c, mtx, posIn, refPos);
        if (std::memcmp(refPos, posOut, sizeof(posOut))) mismatch("position");
        if (!check_inverse(c, mtx, refInv) || std::memcmp(refInv, inv, sizeof(inv))) mismatch("inverse");
    }

    const uint32_t pool = ld32(p + 0xE0);
    const uint32_t swap = ld32(pool + 0x950);
    uint32_t clearPtr = ld32(pool + swap * 0x254u);
    const uint32_t clearEnd = clearPtr + 0x40;
    if (clearPtr < clearEnd) {
        do { ppc_dcbz(clearPtr); clearPtr += 0x20; } while (clearPtr < clearEnd);
    }
    const uint32_t swap2 = ld32(pool + 0x950);
    uint32_t v = ld32(pool + swap2 * 0x254u);

    const double posX = lfs(posOut[0]), posY = lfs(posOut[1]);
    if (g_check) g_calls++;

    for (uint32_t n = 0; n < 4; n++, v += 0x14) {
        const double px = s(corner[n][0] + posX);
        const double py = s(corner[n][1] + posY);
        const uint32_t point[3] = {f32_as_u32((float)px), f32_as_u32((float)py), posOut[2]};
        uint32_t out[3];
        mult_vec_m(invM, point, out);
        st32(v + 0x00, out[0]);
        st32(v + 0x04, out[1]);
        st32(v + 0x08, out[2]);
        const uint32_t u = ld32(clip + 0x14 + 8 * n);
        const uint32_t t = ld32(clip + 0x18 + 8 * n);
        st32(v + 0x0C, u);
        st32(v + 0x10, t);

        if (g_check) {
            uint32_t refOut[3];
            // scratch + 0x20 holds the generated JPAInverse result written by check_inverse above.
            check_mult_vec(c, check_scratch() + 0x20, point, refOut);
            if (std::memcmp(refOut, out, sizeof(out)) || ld32(v + 0x0C) != u || ld32(v + 0x10) != t)
                mismatch("vertex");
        }
    }

    if (g_check && !(g_calls % 20000))
        LOG("[hook check] BillBoard (02832B34): %llu calls, %llu mismatches",
            (unsigned long long)g_calls, (unsigned long long)g_mismatches);

    c->r[3] = p; c->r[4] = 0;
    f_02825158(c);
}

// Native JPABaseParticle::drawGpu (02825284): same apply / setDrawContext / shape bind / draw order
// with the per-particle guest frame and its register spills removed.
// hook-abi: 02825284 reads=r1,r3,r4,r5,r6,r31 writes=r1,r3,r4,r5,r6,r7,r8,f1,f2 calls=orig
extern "C" void hook_02825284(Cpu* c) {
    const uint32_t self = c->r[3], kind = c->r[4], primitive = c->r[5], count = c->r[6];
    const uint32_t state_parent = kParentDrawState, state_child = kChildDrawState;
    const uint32_t shader = ld32(self + 0xEC), context = ld32(self + 0xDC);
    const uint32_t poolEarly = kind == 0 ? ld32(self + 0xE0) : kind == 1 ? ld32(self + 0xE4) : 0;
    // (R4) native particle batch: a run of draws with the same pipeline but per-particle uniform block and vertex
    // buffer is recorded as one OP_JPA_BATCH command (gx2_core.cpp) instead of per-particle GX2 commands. Checked
    // before the prefetch prologue, which only the fallback path needs.
    static const bool batchSupported = gx2::jpa_batch_supported();
    if (batchSupported && (kind == 0 || (kind == 1 && primitive)) && count && poolEarly) {
        const uint32_t applyFn = ld32(ld32(shader + 0x0C) + 0x2Cu);
        const uint32_t pool = poolEarly;
        // The vtable slot must resolve to hook_027FF9C0's generated wrapper (RenderUniformBindEntries::bindMaterial).
        static uint32_t knownApply = 0;
        if (!knownApply && applyFn && dispatch::lookup(applyFn) == &f_027FF9C0) knownApply = applyFn;
        bool ok = applyFn && applyFn == knownApply;
        uint32_t active = 0;
        bool shapeEnabled = false;
        if (ok) {
            active = ld32(pool + 0x950) == 0 ? 1u : 0u;
            shapeEnabled = ld32(pool + 0x960) != 0;
            if (shapeEnabled) {
                for (uint32_t i = 0; i < count && ok; i++) {
                    const uint32_t vset = pool + (active + 2u * i) * 0x254u + 0x158u;
                    const int32_t n = (int32_t)ld32(vset + 0xC0u);
                    if (n < 0 || n > 1 || (n == 1 && !ld32(vset + 0xC4u))) ok = false;
                }
            }
        }
        if (ok) {
            gx2::jpa_batch_begin();
            c->r[3] = shader;
            c->r[4] = context;
            hook_027FF9C0(c);  // the apply hook records its uniform-block binds in the pending record
            c->r[3] = ld32(self + 0xF0);
            c->r[4] = context;
            hook_027FE5B8(c);
            const uint32_t state = kind == 0 ? kParentDrawState : kChildDrawState;
            const uint32_t drawPrim = ld32(state + 4), indexType = ld32(state), indexAddr = ld32(state + 8);
            const uint32_t drawCount = kind == 0 ? 4u : primitive;
            for (uint32_t i = 0; i < count; i++) {
                if (shapeEnabled) {
                    const uint32_t vset = pool + (active + 2u * i) * 0x254u + 0x158u;
                    if (i + 1 < count) {
                        const uint32_t nv = pool + (active + 2u * (i + 1)) * 0x254u + 0x158u;
                        __builtin_prefetch(mem::ptr(nv + 0xC0u), 0, 2);
                        __builtin_prefetch(mem::ptr(nv + 0xCCu), 0, 2);
                        const uint32_t nb = ld32(nv + 0xC4u);
                        if (nb) __builtin_prefetch(mem::ptr(nb + 0x140u), 0, 2);
                    }
                    uint32_t fw0 = 0, fw1 = 0;
                    gx2::jpa_batch_clear_fetch();
                    if (gx2::fast_set_fetch_shader_batch(vset + 0xCCu, fw0, fw1))
                        gx2::jpa_batch_set_fetch(fw0, fw1);
                    if ((int32_t)ld32(vset + 0xC0u) == 1) {
                        const uint32_t b = ld32(ld32(vset + 0xC4u));
                        if (b)
                            gx2::jpa_batch_set_attrib(0, ld32(b + 0x140u), ld32(b + 0x14Cu), ld32(b + 0x144u));
                        else
                            gx2::jpa_batch_clear_attrib();
                    } else
                        gx2::jpa_batch_clear_attrib();
                } else
                    gx2::jpa_batch_clear_attrib();
                mod_actor_shadow_proof::draw_submitted(drawCount);
                gx2::jpa_batch_commit(drawPrim, drawCount, indexType, indexAddr, 0, 1);
            }
            gx2::jpa_batch_end();
            return;
        }
    }
    __builtin_prefetch(mem::ptr(shader), 0, 3);
    __builtin_prefetch(mem::ptr(shader + 0x0C), 0, 3);  // the vtable load below stalls without this
    // The texture bindings, location record and owned texture/sampler objects are read after
    // shader->apply; a shader->apply call takes long enough to hide their prefetch.
    const uint32_t texBindings = ld32(self + 0xF0), texLocs = ld32(self + 0xDC);
    __builtin_prefetch(mem::ptr(texBindings), 0, 2);
    __builtin_prefetch(mem::ptr(texBindings + 0x3C), 0, 3);
    __builtin_prefetch(mem::ptr(texLocs + 0x10), 0, 3);
    if (poolEarly) {
        __builtin_prefetch(mem::ptr(poolEarly + 0x950), 0, 3);
        __builtin_prefetch(mem::ptr(poolEarly + 0x158 + 0xC0), 0, 2);
        __builtin_prefetch(mem::ptr(poolEarly + 0x254 + 0x158 + 0xC0), 0, 2);
    }
    const uint32_t vtable = ld32(shader + 0x0C);
    // First particle's vertex-input attribute list (the particle loop below is off-screen for its
    // first iteration, where there is no previous particle to prefetch from).
    uint32_t firstBuf = 0;
    if (poolEarly && count && kind != 2) {
        const uint32_t active = ld32(poolEarly + 0x950) == 0 ? 1u : 0u;
        firstBuf = poolEarly + active * 0x254u;
        const uint32_t v = firstBuf + 0x158u;
        if ((int32_t)ld32(v + 0xC0) > 0) {
            const uint8_t* bp = mem::ptr(ld32(v + 0xC4));
            __builtin_prefetch(bp, 0, 2);
            __builtin_prefetch(bp + 16, 0, 2);
            __builtin_prefetch(bp + 32, 0, 2);
            __builtin_prefetch(bp + 48, 0, 2);
        }
    }
    if (texBindings) {
        // Resolve the owned-object mask and prefetch each object's hot fields (dirty flag at 0x190,
        // sampler at 0xA4, texture at 0xB0, border at 0x168) before shader->apply runs.
        uint64_t w0, w1;
        std::memcpy(&w0, mem::ptr(texBindings + 0x3C), 8);
        std::memcpy(&w1, mem::ptr(texBindings + 0x44), 7);
        w1 &= 0x00FFFFFFFFFFFFFFull;
        auto nz = [](uint64_t v) { return (v | ((v & 0x7F7F7F7F7F7F7F7Full) + 0x7F7F7F7F7F7F7F7Full)) & 0x8080808080808080ull; };
        uint64_t m0 = nz(w0), m1 = nz(w1);
        while (m0 | m1) {
            uint32_t i;
            if (m0) { i = (uint32_t)(__builtin_ctzll(m0) >> 3); m0 &= m0 - 1; }
            else { i = 8 + (uint32_t)(__builtin_ctzll(m1) >> 3); m1 &= m1 - 1; }
            const uint8_t* s = mem::ptr(ld32(texBindings + i * 4));
            __builtin_prefetch(s + 0xA0, 0, 2);
            __builtin_prefetch(s + 0xC0, 0, 2);
            __builtin_prefetch(s + 0x100, 0, 2);
            __builtin_prefetch(s + 0x140, 0, 2);
            __builtin_prefetch(s + 0x180, 0, 2);
        }
    }
    if (firstBuf) {
        const uint32_t v = firstBuf + 0x158u;
        const int32_t n = (int32_t)ld32(v + 0xC0);
        if (n > 0) {
            const uint32_t base = ld32(v + 0xC4);
            const int32_t lim = n < 8 ? n : 8;
            for (int32_t k = 0; k < lim; k++) {
                const uint32_t b = ld32(base + 4u * (uint32_t)k);
                if (b) __builtin_prefetch(mem::ptr(b + 0x140u), 0, 2);
            }
        }
    }
    call_guest(c, ld32(vtable + 0x2C), {shader, context});
    c->r[3] = ld32(self + 0xF0);
    c->r[4] = ld32(self + 0xDC);
    hook_027FE5B8(c);
    // Vertex input sets and their attribute descriptors are linked from each particle's buffer; prefetch
    // them a few particles ahead. (Otherwise every particle's bind reads two pointer hops cold.)
    auto pre_vis = [](uint32_t buf) {
        const uint8_t* v = mem::ptr(buf + 0x158u);
        __builtin_prefetch(v + 0x80, 0, 2);
        __builtin_prefetch(v + 0xC0, 0, 2);
    };
    auto pre_base = [](uint32_t buf) {
        const uint32_t v = buf + 0x158u;
        if ((int32_t)ld32(v + 0xC0) <= 0) return;
        const uint8_t* bp = mem::ptr(ld32(v + 0xC4));
        __builtin_prefetch(bp, 0, 2);
        __builtin_prefetch(bp + 16, 0, 2);
        __builtin_prefetch(bp + 32, 0, 2);
        __builtin_prefetch(bp + 48, 0, 2);
    };
    auto pre_desc = [](uint32_t buf) {
        const uint32_t v = buf + 0x158u;
        const int32_t n = (int32_t)ld32(v + 0xC0);
        if (n <= 0) return;
        const uint32_t base = ld32(v + 0xC4);
        const int32_t lim = n < 8 ? n : 8;
        for (int32_t k = 0; k < lim; k++) {
            const uint32_t b = ld32(base + 4u * (uint32_t)k);
            if (b) __builtin_prefetch(mem::ptr(b + 0x140u), 0, 2);
        }
    };
    constexpr uint32_t kStep = 0x4A8u;
    if (kind == 0) {
        const uint32_t pool = poolEarly;
        if (!count) return;
        const uint32_t active = ld32(pool + 0x950) == 0 ? 1u : 0u;
        uint32_t buffer = pool + active * 0x254u;
        const uint32_t state = state_parent;
        const uint32_t parentP = ld32(state + 4), parentA = ld32(state + 0), parentB = ld32(state + 8);
        if (ld32(pool + 0x960)) {
            pre_vis(buffer);
            if (count > 1) { pre_vis(buffer + kStep); pre_base(buffer + kStep); }
            if (count > 2) { pre_vis(buffer + 2u * kStep); pre_base(buffer + 2u * kStep); }
        }
        for (uint32_t i = 0; i < count; i++, buffer += kStep) {
            if (ld32(pool + 0x960)) {
                if (i + 3 < count) pre_vis(buffer + 3u * kStep);
                if (i + 2 < count) pre_base(buffer + 2u * kStep);
                if (i + 1 < count) pre_desc(buffer + kStep);
                c->r[3] = buffer + 0x158;
                hook_027BFE5C(c);
            }
            c->r[3] = parentP;
            c->r[4] = 4;
            c->r[5] = parentA;
            c->r[6] = parentB;
            c->r[7] = 0;
            c->r[8] = 1;
            imp_gx2_GX2DrawIndexedEx(c);
        }
    } else if (kind == 1) {
        const uint32_t pool = poolEarly;
        if (!count) return;
        const uint32_t active = ld32(pool + 0x950) == 0 ? 1u : 0u;
        uint32_t buffer = pool + active * 0x254u;
        const uint32_t state = state_child;
        const uint32_t childP = ld32(state + 4), childA = ld32(state + 0), childB = ld32(state + 8);
        if (ld32(pool + 0x960)) {
            pre_vis(buffer);
            if (count > 1) { pre_vis(buffer + kStep); pre_base(buffer + kStep); }
            if (count > 2) { pre_vis(buffer + 2u * kStep); pre_base(buffer + 2u * kStep); }
        }
        for (uint32_t i = 0; i < count; i++, buffer += kStep) {
            if (ld32(pool + 0x960)) {
                if (i + 3 < count) pre_vis(buffer + 3u * kStep);
                if (i + 2 < count) pre_base(buffer + 2u * kStep);
                if (i + 1 < count) pre_desc(buffer + kStep);
                c->r[3] = buffer + 0x158;
                hook_027BFE5C(c);
            }
            if (primitive) {
                c->r[3] = childP;
                c->r[4] = primitive;
                c->r[5] = childA;
                c->r[6] = childB;
                c->r[7] = 0;
                c->r[8] = 1;
                imp_gx2_GX2DrawIndexedEx(c);
            }
        }
    } else {
        const float size = (float)(uint8_t)ld8(self + 0x104);
        c->f[1].ps0 = size; c->f[1].ps1 = size;
        c->f[2].ps0 = size; c->f[2].ps1 = size;
        imp_gx2_GX2SetPointSize(c);
        const uint32_t pool = ld32(self + 0xE0);
        const uint32_t active = ld32(pool + 0x950) == 0 ? 1u : 0u;
        c->r[3] = pool + active * 0x254u + 0x158;
        hook_027BFE5C(c);
    }
}

// Native JPABaseParticle::setPrmColor (02825430): same anm-tone skip and PPC single color scale,
// writing the color into a host-allocated guest scratch block for JPAParticleSetColor.
// hook-abi: 02825430 reads=r1,r3,r4 writes=r1,r3,r4,r5 calls=orig
extern "C" void hook_02825430(Cpu* c) {
    const uint32_t self = c->r[3], input = c->r[4];
    const uint32_t emitter = ld32(self + 0xD4);
    uint32_t color[4] = {ld32(input), ld32(input + 4), ld32(input + 8), ld32(input + 12)};
    if (emitter) {
        if (skip_anm_tone(c, self, emitter)) return;
        if (ld8(emitter + 0x28F)) {
            const double alpha = ldf(emitter + 0x288);
            double factor = s(alpha * ldf(emitter + 0x27C));
            color[0] = f32_as_u32((float)s(lfs(color[0]) * factor));
            factor = s(alpha * ldf(emitter + 0x280));
            color[1] = f32_as_u32((float)s(lfs(color[1]) * factor));
            factor = s(alpha * ldf(emitter + 0x284));
            color[2] = f32_as_u32((float)s(lfs(color[2]) * factor));
        }
    }
    // JPAParticleSetColor (027FC500) with index 0: the four color words into the shader state and pending bit 4
    // (one 4-word material field; the guest call otherwise only saves/restores its frame).
    const uint32_t shader = ld32(self + 0xEC);
    for (uint32_t i = 0; i < 4; i++) st32(shader + 0xB4u + 4 * i, color[i]);
    st32(shader + 0x36Cu, ld32(shader + 0x36Cu) | 0x10u);
    c->r[3] = shader;
    c->r[4] = 0;
    c->r[5] = 0;
}

// Native JPABaseParticle::finishGpuBuffers (02825158): same optional gpu-state reset and pool
// swap; the two per-particle vertex cache flushes are queued for the next draw's single drain
// instead of draining before each range.
// hook-abi: 02825158 reads=r1,r3,r4 writes=r1,r3,r4 calls=orig
extern "C" void hook_02825158(Cpu* c) {
    const uint32_t self = c->r[3], child = c->r[4];
    bool tone = false;
    if (ld8(self + 0x122)) tone = skip_anm_tone(c, self, ld32(self + 0xD4));
    if (!tone) {
        c->r[3] = ld32(self + 0xEC);
        hook_027FB678(c);
    }
    uint32_t pool;
    if (!child) {
        if (!ld8(self + 0x122)) return;
        pool = ld32(self + 0xE0);
    } else {
        pool = ld32(self + 0xE4);
    }
    const uint32_t active = ld32(pool + 0x950);
    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t layout = pool + (active + 2 * i) * 0x254u + 4;
        const uint32_t storage = ld32(layout + 0x140);
        const uint32_t bytes = ld32(layout + 0x14C);
        wwatch::hint(storage, bytes);
        switchcache::defer_guest(storage, bytes);
    }
    st32(pool + 0x950, ld32(pool + 0x950) == 0 ? 1u : 0u);
}

// Native JPADraw_l::drawHDParticle (0282D754): traversal loop and visitor dispatch.
// hook-abi: 0282D754 reads=r1,r3,r4,r5,r31 writes=r1,r3,r4 calls=orig
extern "C" void hook_0282D754(Cpu* c) {
    const uint32_t self = c->r[3];
    c->r[3] = self;
    c->r[4] = 0;
    f_0282D248(c);
    uint32_t emitter = ld32(self + 0xC0);
    st32(self + 0xD8, emitter + 0x1AC);
    for (uint32_t i = 0; i < ld8(self + 0xB0); i++) {
        const uint32_t visitor = ld32(self + 0x88 + 4 * i);
        const uint32_t vt = ld32(visitor);
        call_guest(c, ld32(vt + 0x14), {visitor, self + 0xB4});
    }
    emitter = ld32(self + 0xC0);
    const uint32_t list = emitter + 0x1AC;
    const uint32_t shape = ld32(self + 0xC4);
    const uint32_t svt = ld32(shape);
    const uint32_t reverse = call_guest(c, ld32(svt + 0x6C), {shape}) != 0;
    uint32_t node = ld32(list + (reverse ? 4 : 0));
    const uint32_t nextOff = reverse ? 8 : 12;
    if (!node) return;
    uint32_t nextNode = ld32(node + nextOff);
    if (nextNode) __builtin_prefetch(mem::ptr(nextNode), 0, 2);
    while (node) {
        const uint32_t particle = ld32(node);
        uint32_t afterNode = 0;
        if (nextNode) {
            const uint32_t prefP = ld32(nextNode);  // the node line was prefetched last iteration
            if (prefP) {
                const uint8_t* np = mem::ptr(prefP);
                __builtin_prefetch(np + 0x00, 0, 2);
                __builtin_prefetch(np + 0x40, 0, 2);
                __builtin_prefetch(np + 0x80, 0, 2);
                __builtin_prefetch(np + 0xC0, 0, 2);
                __builtin_prefetch(np + 0x100, 0, 2);
                __builtin_prefetch(np + 0x140, 0, 2);
            }
            afterNode = ld32(nextNode + nextOff);
            if (afterNode) __builtin_prefetch(mem::ptr(afterNode), 0, 2);
        }
        if (!ld8(particle + 0x120)) {
            c->r[3] = self;
            c->r[4] = particle;
            f_0282D3A0(c);
            for (uint32_t i = 0; i < ld8(self + 0xB2); i++) {
                const uint32_t visitor = ld32(self + 0x98 + 4 * i);
                const uint32_t vt = ld32(visitor);
                call_guest(c, ld32(vt + 0x14), {visitor, self + 0xB4, particle});
            }
        }
        const uint32_t nextSemantic = ld32(node + nextOff);
        if (nextSemantic != nextNode) {
            nextNode = nextSemantic;
            if (nextNode) __builtin_prefetch(mem::ptr(nextNode), 0, 2);
        } else {
            nextNode = afterNode;
        }
        node = nextSemantic;
    }
}

// Native JPADraw_l::drawAlternateParticle (0282C9D0): parity-filtered traversal and update.
// hook-abi: 0282C9D0 reads=r1,r3,r4,r5,r31 writes=r1,r3,r4 calls=orig
extern "C" void hook_0282C9D0(Cpu* c) {
    const uint32_t self = c->r[3], parity = c->r[4];
    st8(self + 0xF2, ld8(self + 0xF2) & ~2u);
    c->r[3] = self;
    c->r[4] = parity;
    f_0282B280(c);
    const uint32_t emitter = ld32(self + 0xC0);
    const uint32_t list = emitter + 0x1AC;
    st32(self + 0xD8, list);
    const uint32_t shape = ld32(self + 0xC4);
    const uint32_t svt = ld32(shape);
    const uint32_t reverse = call_guest(c, ld32(svt + 0x6C), {shape}) != 0;
    uint32_t node = ld32(list + (reverse ? 4 : 0));
    uint32_t ordinal = 0;
    const uint32_t nextOff = reverse ? 8 : 12;
    if (!node) return;
    uint32_t nextNode = ld32(node + nextOff);
    if (nextNode) __builtin_prefetch(mem::ptr(nextNode), 0, 2);
    while (node) {
        ordinal++;
        const uint32_t particle = ld32(node);
        uint32_t afterNode = 0;
        if (nextNode) {
            const uint32_t prefP = ld32(nextNode);
            if (prefP) {
                const uint8_t* np = mem::ptr(prefP);
                __builtin_prefetch(np + 0x00, 0, 2);
                __builtin_prefetch(np + 0x40, 0, 2);
                __builtin_prefetch(np + 0x80, 0, 2);
                __builtin_prefetch(np + 0xC0, 0, 2);
                __builtin_prefetch(np + 0x100, 0, 2);
                __builtin_prefetch(np + 0x140, 0, 2);
            }
            afterNode = ld32(nextNode + nextOff);
            if (afterNode) __builtin_prefetch(mem::ptr(afterNode), 0, 2);
        }
        if ((ordinal & 1) == parity) {
            if (!ld8(particle + 0x120)) {
                const uint32_t shape = ld32(self + 0xC4);
                const uint32_t svt = ld32(shape);
                const uint32_t tone = call_guest(c, ld32(svt + 0x104), {shape}) != 0;
                st8(particle + 0x122, tone ? 0u : 1u);
                c->r[3] = particle;
                c->r[4] = ld32(self + 0xC0);
                f_028255F8(c);
                st32(particle + 0x124, parity);
                for (uint32_t i = 0; i < ld8(self + 0xAC); i++) {
                    const uint32_t visitor = ld32(self + 0x34 + 4 * i);
                    const uint32_t vt = ld32(visitor);
                    call_guest(c, ld32(vt + 0x14), {visitor, self + 0xB4, particle});
                }
            }
        }
        const uint32_t nextSemantic = ld32(node + nextOff);
        if (nextSemantic != nextNode) {
            nextNode = nextSemantic;
            if (nextNode) __builtin_prefetch(mem::ptr(nextNode), 0, 2);
        } else {
            nextNode = afterNode;
        }
        node = nextSemantic;
    }
}

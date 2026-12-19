// Native versions of the hot generic bind helpers called per JPA/J3D draw:
//  - 027BFE5C agl::VertexInputSet::bind
//  - 027BE53C bindTextureSampler (TextureSamplerLifecycle)
//  - 027FE5B8 RenderTextureBindings::bindOwned
// The generated bodies spend most of their self time in guest register saves/reloads and
// stack frames around the GX2 setters; these keep the same reads, calls and argument order.
// Listed in tools/recomp/hooks_perf.txt.
#include <cstdint>
#include <cstring>
#include "guest_addr.h"
#include "runtime.h"
#include "gx2/gx2_fast.h"

extern "C" void f_027BE494(Cpu* c);
extern "C" void imp_gx2_GX2SetFetchShader(Cpu* c);
extern "C" void imp_gx2_GX2SetAttribBuffer(Cpu* c);
extern "C" void imp_gx2_GX2SetVertexSamplerBorderColor(Cpu* c);
extern "C" void imp_gx2_GX2SetPixelSamplerBorderColor(Cpu* c);
extern "C" void imp_gx2_GX2SetGeometrySamplerBorderColor(Cpu* c);
extern "C" void imp_gx2_GX2SetVertexTexture(Cpu* c);
extern "C" void imp_gx2_GX2SetPixelTexture(Cpu* c);
extern "C" void imp_gx2_GX2SetGeometryTexture(Cpu* c);
extern "C" void imp_gx2_GX2SetVertexSampler(Cpu* c);
extern "C" void imp_gx2_GX2SetPixelSampler(Cpu* c);
extern "C" void imp_gx2_GX2SetGeometrySampler(Cpu* c);

namespace {
inline uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
inline uint32_t border_word(uint32_t addr) { return fbits((float)ldf32(addr)); }

// 027BE53C: bind a TextureSampler's texture, sampler (and optional custom border) to each stage
// whose location in the locations record is not -1.
bool bind_texture_sampler(uint32_t s, uint32_t loc, const Cpu* cpu) {
    int16_t vertex = (int16_t)ld16(loc + 0x08);
    int16_t pixel = (int16_t)ld16(loc + 0x0A);
    int16_t geom = (int16_t)ld16(loc + 0x0C);
    if (vertex == -1 && pixel == -1 && geom == -1) return false;
    if (ld8(s + 0x190) != 0) {
        Cpu scratch = *cpu;
        scratch.r[3] = s;
        f_027BE494(&scratch);  // updateSamplerState: same sampler state update before binding
        vertex = (int16_t)ld16(loc + 0x08);
        pixel = (int16_t)ld16(loc + 0x0A);
        geom = (int16_t)ld16(loc + 0x0C);
    }
    const bool customBorder = ld8(s + 0x14C) != 0;
    if (vertex != -1) {
        if (customBorder) {
            const uint32_t b = s + 0x168;
            gx2::fast_set_vertex_sampler_border((uint32_t)(int32_t)vertex, border_word(b), border_word(b + 4),
                                                border_word(b + 8), border_word(b + 12));
        }
        gx2::fast_set_vertex_texture(s + 0xB0, (uint32_t)(int32_t)vertex);
        gx2::fast_set_vertex_sampler(s + 0xA4, (uint32_t)(int32_t)vertex);
    }
    if (pixel != -1) {
        if (customBorder) {
            const uint32_t b = s + 0x168;
            gx2::fast_set_pixel_sampler_border((uint32_t)(int32_t)pixel, border_word(b), border_word(b + 4),
                                               border_word(b + 8), border_word(b + 12));
        }
        gx2::fast_set_pixel_texture(s + 0xB0, (uint32_t)(int32_t)pixel);
        gx2::fast_set_pixel_sampler(s + 0xA4, (uint32_t)(int32_t)pixel);
    }
    if (geom != -1) {
        if (customBorder) {
            const uint32_t b = s + 0x168;
            gx2::fast_set_geometry_sampler_border((uint32_t)(int32_t)geom, border_word(b), border_word(b + 4),
                                                  border_word(b + 8), border_word(b + 12));
        }
        gx2::fast_set_geometry_texture(s + 0xB0, (uint32_t)(int32_t)geom);
        gx2::fast_set_geometry_sampler(s + 0xA4, (uint32_t)(int32_t)geom);
    }
    return true;
}
}  // namespace

// hook-abi: 027BFE5C reads=r3 writes= calls=none
extern "C" void hook_027BFE5C(Cpu* c) {
    const uint32_t self = c->r[3];
    gx2::fast_set_fetch_shader(self + 0xCC);
    const int32_t count = (int32_t)ld32(self + 0xC0);
    const uint32_t base = ld32(self + 0xC4);
    for (int32_t i = 0; i < count; i++) {
        const uint32_t buffer = ld32(base + (uint32_t)i * 4u);
        if (buffer) {
            gx2::fast_set_attrib_buffer((uint32_t)i, ld32(buffer + 0x14C), ld32(buffer + 0x144),
                                        ld32(buffer + 0x140));
        }
    }
}

// hook-abi: 027BE53C reads=r3,r4 writes=r3 calls=none
extern "C" void hook_027BE53C(Cpu* c) {
    c->r[3] = bind_texture_sampler(c->r[3], c->r[4], c) ? 1 : 0;
}

// hook-abi: 027FE5B8 reads=r3,r4 writes= calls=none
extern "C" void hook_027FE5B8(Cpu* c) {
    const uint32_t self = c->r[3], locs = c->r[4];
    // mOwned is 15 bytes at +0x3C: test two words first, then visit only the nonzero bytes.
    uint64_t w0, w1;
    std::memcpy(&w0, mem::ptr(self + 0x3C), 8);
    std::memcpy(&w1, mem::ptr(self + 0x44), 7);
    w1 &= 0x00FFFFFFFFFFFFFFull;
    auto nz = [](uint64_t v) { return (v | ((v & 0x7F7F7F7F7F7F7F7Full) + 0x7F7F7F7F7F7F7F7Full)) & 0x8080808080808080ull; };
    uint64_t m0 = nz(w0), m1 = nz(w1);
    const uint32_t count = ld32(locs + 0x14), base = ld32(locs + 0x18);
    while (m0 | m1) {
        uint32_t i;
        if (m0) {
            i = (uint32_t)(__builtin_ctzll(m0) >> 3);
            m0 &= m0 - 1;
        } else {
            i = 8 + (uint32_t)(__builtin_ctzll(m1) >> 3);
            m1 &= m1 - 1;
        }
        uint32_t r9 = 0;
        if (i < count) r9 = base + i * 0x14;
        bind_texture_sampler(ld32(self + i * 4), r9 + 4, c);
    }
}

// Native versions of the J3D HD uniform upload and uniform-block binding helpers
// (Runtime hooks: RenderFrameUniforms::uploadFrameValues, RenderMatrixUniforms::uploadMatrixValues,
// RenderMaterialUniforms::uploadMaterialValues, RenderUniformBindEntries::bindFrame/Matrix/Material/Scene).
//
// The uploads write a few dozen fields through UniformBuffer::writeWords (027BF048): a table lookup, a
// byte-reversed word copy per field into the CPU storage, then the range flush/invalidate. The generated
// calls spend their time in the per-field entry/exit register traffic around the inlined generic writer;
// these write the same bytes in one pass, start to finish, with the same clear, flush and invalidate
// commands. The binds are bindPreviousUniformBlock inlined: the same location lookups and the same
// GX2Set{Pixel,Vertex,Geometry}UniformBlock register writes (and display-list block notes).
// Listed in tools/recomp/hooks_perf.txt.
#include <cstdint>
#include <cstring>
#include "gx2/gx2_fast.h"
#include "runtime.h"
#include "platform/switch_cache.h"
#include "write_watch.h"

namespace {

// UniformBuffer::writeWords (027BF048). sUniformProperties.entries is at 0x10169D60: byte 0 =
// words per element, byte 2 = array stride in words; a field descriptor is 6 bytes (type at +0,
// offset at +4); `buffer` points at the UniformBuffer, whose format->fields is ld32(ld32(buffer)).
inline void write_uniform_field(uint32_t buffer, uint32_t storage, uint32_t field, uint32_t value,
                                uint32_t first, int32_t count) {
    if (count <= 0) return;
    const uint32_t desc = ld32(ld32(buffer)) + field * 6u;
    const uint32_t type = ld8(desc);
    const uint32_t words = ld8(0x10169D60u + type * 3u);
    const uint32_t strideWords = ld8(0x10169D60u + type * 3u + 2u);
    uint32_t dst = storage + ld16(desc + 4u) + strideWords * first * 4u;
    uint32_t src = value;
    for (int32_t e = 0; e < count; e++) {
        uint32_t d = dst;
        for (uint32_t w = 0; w < words; w++, d += 4u, src += 4u)
            st32(d, __builtin_bswap32(ld32(src)));
        dst += strideWords * 4u;
    }
}

// UniformBuffer::clear (027BEF54): DCBZ the CPU storage up to the 32-byte multiple of its size.
inline void begin_uniform_write(uint32_t buffer) {
    uint32_t p = ld32(buffer + 4u);
    const uint32_t end = p + (ld32(buffer + 0x10u) & 0xFFFFFFE0u);
    while (p < end) { ppc_dcbz(p); p += 0x20u; }
}

// UniformBuffer::flush (027BEF80): DCFlushRange(storage, size), then GX2Invalidate(4, storage, size)
// when invalidateGpu is set (both HLE entry points' deferred-range flush included as the imports do).
inline void end_uniform_write(uint32_t buffer, uint32_t storage, uint32_t flags) {
    const uint32_t size = ld32(buffer + 0x10u);
    wwatch::hint(storage, size);
    switchcache::flush_deferred();
    switchcache::clean_guest(storage, size);
    if (flags) {
        switchcache::flush_deferred();
        gx2::emit(gx2::OP_INVALIDATE, {4u, storage, size});
    }
}

inline int16_t loc16(uint32_t binding, uint32_t off) { return (int16_t)ld16(binding + off); }

// bindPreviousUniformBlock(uniforms, locations, slot) (RenderUniformBindings.h inline).
inline void bind_previous_uniform_block(uint32_t uniforms, uint32_t locations, uint32_t slot) {
    const uint32_t prev = ld32(uniforms + 0x4Cu);
    const uint32_t buffer = uniforms + 0x10u + prev * 0x1Cu;
    const uint32_t binding = slot < ld32(locations + 0x0Cu) ? ld32(locations + 0x10u) + slot * 0x14u : 0u;
    const int16_t vertex = loc16(binding, 0x0Cu);
    const int16_t pixel = loc16(binding, 0x0Eu);
    const int16_t geometry = loc16(binding, 0x10u);
    if (vertex == -1 && pixel == -1 && geometry == -1) return;
    const uint32_t data = ld32(buffer + 4u);
    const uint32_t size = ld32(buffer + 0x0Cu);
    if (gx2::jpa_batch_active()) {  // (R4) the particle draw records the stage bind into its batch record
        switchcache::flush_deferred();
        gx2::note_uniform_block(data, size);  // one range note: pixel and vertex bind the same block
        if (pixel != -1) gx2::jpa_batch_add_uniform_block(0, uint32_t(int32_t(pixel)), size, data);
        if (vertex != -1) gx2::jpa_batch_add_uniform_block(1, uint32_t(int32_t(vertex)), size, data);
        if (geometry != -1) gx2::jpa_batch_add_uniform_block(2, uint32_t(int32_t(geometry)), size, data);
        return;
    }
    if (pixel != -1) gx2::fast_set_pixel_uniform_block((uint32_t)(int32_t)pixel, size, data);
    if (vertex != -1) gx2::fast_set_vertex_uniform_block((uint32_t)(int32_t)vertex, size, data);
    if (geometry != -1) gx2::fast_set_geometry_uniform_block((uint32_t)(int32_t)geometry, size, data);
}

}  // namespace

// hook-abi: 027FB880 reads=r3,r4 writes= calls=none
extern "C" void hook_027FB880(Cpu* c) {
    const uint32_t self = c->r[3], buffer = c->r[4], storage = ld32(buffer + 4u);
    begin_uniform_write(buffer);
    write_uniform_field(buffer, storage, 0, self + 0x74u, 0, 3);    // mPrimaryMatrix
    write_uniform_field(buffer, storage, 1, self + 0xA4u, 0, 4);    // mSecondaryMatrix
    for (uint32_t i = 0; i < 8; i++)
        write_uniform_field(buffer, storage, 2, self + 0xE4u + i * 0xCu, i, 1);  // mVectors[i]
    for (uint32_t i = 0; i < 8; i++)
        write_uniform_field(buffer, storage, 3, self + 0x144u + i * 0x10u, i, 1);  // mWideValues[i]
    for (uint32_t i = 0; i < 2; i++)
        write_uniform_field(buffer, storage, 4, self + 0x1C4u + i * 0x10u, i, 1);  // mExtraValues[i]
    write_uniform_field(buffer, storage, 5, self + 0x1E4u, 0, 1);  // mReferenceValue
    write_uniform_field(buffer, storage, 6, self + 0x1F4u, 0, 1);  // mFirstLimit
    write_uniform_field(buffer, storage, 7, self + 0x1F8u, 0, 1);  // mSecondLimit
    write_uniform_field(buffer, storage, 8, self + 0x1FCu, 0, 4);  // mFinalMatrix
    end_uniform_write(buffer, storage, 0);
}

// hook-abi: 027FBACC reads=r3,r4 writes= calls=none
extern "C" void hook_027FBACC(Cpu* c) {
    const uint32_t self = c->r[3], buffer = c->r[4], storage = ld32(buffer + 4u);
    begin_uniform_write(buffer);
    write_uniform_field(buffer, storage, 0, self + 0x74u, 0, 3);  // mMatrix
    write_uniform_field(buffer, storage, 1, self + 0xA4u, 0, 1);  // mValue
    end_uniform_write(buffer, storage, 0);
}

// hook-abi: 027FC118 reads=r3,r4 writes= calls=none
extern "C" void hook_027FC118(Cpu* c) {
    const uint32_t self = c->r[3], buffer = c->r[4], storage = ld32(buffer + 4u);
    begin_uniform_write(buffer);
    for (uint32_t i = 0; i < 11; i++)
        write_uniform_field(buffer, storage, i, self + 0x74u + i * 0x10u, 0, 1);  // mMaterialValues[i]
    for (uint32_t i = 0; i < 8; i++)
        write_uniform_field(buffer, storage, i + 14u, self + 0x184u + i * 0x30u, 0, 3);  // mTextureMatrices[i]
    for (uint32_t i = 0; i < 3; i++) {
        const uint32_t t = self + 0x304u + i * 0x20u;
        write_uniform_field(buffer, storage, i * 2u + 22u, t, 0, 1);         // mTransforms[i].mLinear
        write_uniform_field(buffer, storage, i * 2u + 23u, t + 0x10u, 0, 1);  // mTransforms[i].mOffset
    }
    end_uniform_write(buffer, storage, 0);
}

// hook-abi: 027FF75C reads=r3,r4 writes= calls=none
extern "C" void hook_027FF75C(Cpu* c) {
    bind_previous_uniform_block(c->r[3], c->r[4], 0);
}

// hook-abi: 027FF88C reads=r3,r4 writes= calls=none
extern "C" void hook_027FF88C(Cpu* c) {
    bind_previous_uniform_block(c->r[3], c->r[4], 2);
}

// hook-abi: 027FF9C0 reads=r3,r4 writes= calls=none
extern "C" void hook_027FF9C0(Cpu* c) {
    bind_previous_uniform_block(c->r[3], c->r[4], 3);
}

// hook-abi: 027FFB48 reads=r3,r4 writes= calls=none
extern "C" void hook_027FFB48(Cpu* c) {
    bind_previous_uniform_block(c->r[3], c->r[4], 4);
}

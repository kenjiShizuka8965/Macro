// The GPU heap layout shared by the GPU backends (see HeapLayout.hpp).
#include "macro/core/Log.hpp"
#include "macro/gfx/Switches.hpp"
#include "HeapLayout.hpp"
#include <algorithm>
#include <cmath>
#include <array>
#include <bit>
#include <cstring>
#include <cstdio>
#include <cstdlib>

#include "macro/core/Cpu.hpp"
#if MACRO_SIMD_X86
#include <immintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace {
bool HasF16c() {
    static const bool yes = macro::ChosenSimd() >= macro::SimdLevel::Avx2; // AVX2 level includes F16C (Cpu.hpp)
    return yes;
}
} // namespace

namespace macro::gfx {

std::uint16_t FloatToHalf(float f) {
    const std::uint32_t x = std::bit_cast<std::uint32_t>(f);
    const std::uint32_t sign = (x >> 16) & 0x8000u, exp = (x >> 23) & 0xffu;
    std::uint32_t mant = x & 0x7fffffu;
    if (exp == 0xffu) { return std::uint16_t(sign | 0x7c00u | (mant ? 0x200u : 0u)); }
    const int e = int(exp) - 127 + 15;
    if (e >= 31) { return std::uint16_t(sign | 0x7c00u); }
    if (e <= 0) {
        if (e < -10) { return std::uint16_t(sign); }
        mant |= 0x800000u;
        const int shift = 14 - e;
        std::uint32_t half = mant >> shift;
        const std::uint32_t rem = mant & ((1u << shift) - 1u), mid = 1u << (shift - 1);
        if (rem > mid || (rem == mid && (half & 1u))) { ++half; }
        return std::uint16_t(sign | half);
    }
    std::uint32_t half = sign | (std::uint32_t(e) << 10) | (mant >> 13);
    const std::uint32_t rem = mant & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (half & 1u))) { ++half; } // a carry correctly rounds into the exponent
    return std::uint16_t(half);
}

float HalfToFloat(std::uint16_t h) {
    const std::uint32_t sign = std::uint32_t(h & 0x8000u) << 16, exp = (h >> 10) & 0x1fu, mant = h & 0x3ffu;
    if (exp == 0) { return (sign ? -1.0f : 1.0f) * float(mant) * (1.0f / 16777216.0f); }
    if (exp == 31) { return std::bit_cast<float>(sign | 0x7f800000u | (mant << 13)); }
    return std::bit_cast<float>(sign | ((exp + 112u) << 23) | (mant << 13));
}

// ---- pixel packing: the format branch is outside the loops; SIMD where the instruction set has the exact op ----
// Results are bit-identical to the scalar reference (FloatToHalf / HalfToFloat above, v * 255 + 0.5 truncated):
// F16C / NEON fcvt round to nearest even like FloatToHalf; RGBA8 keeps the +0.5-and-truncate rounding.
// sRGB 8-bit: encode by finding the nearest of the 256 decoded values (midpoints, binary search): exact for linear
// values that came from 8-bit sRGB (the usual case: decoded PNG / JPEG texels), no pow per pixel.
const float* SrgbDecodeTable() {
    static const auto table = [] {
        static float t[256];
        for (int i = 0; i < 256; ++i) {
            const float v = float(i) / 255.0f;
            t[i] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return table;
}
std::uint32_t SrgbByte(float v) {
    static const auto mids = [] {
        std::array<float, 255> m{};
        const float* t = SrgbDecodeTable();
        for (int i = 0; i < 255; ++i) { m[std::size_t(i)] = 0.5f * (t[i] + t[i + 1]); }
        return m;
    }();
    return std::uint32_t(std::upper_bound(mids.begin(), mids.end(), v) - mids.begin()); // NaN / below 0 -> 0, above 1 -> 255
}

namespace {

void PackRgba8Scalar(const float* rgba, std::size_t from, std::size_t pixels, std::uint32_t* out) {
    for (std::size_t p = from; p < pixels; ++p) {
        std::uint32_t w = 0;
        for (int k = 0; k < 4; ++k) { w |= std::uint32_t(std::clamp(rgba[p * 4 + k], 0.0f, 1.0f) * 255.0f + 0.5f) << (8 * k); }
        out[p] = w;
    }
}

void PackRgba8(const float* rgba, std::size_t pixels, std::uint32_t* out) {
    std::size_t p = 0;
#if MACRO_SIMD_X86
    // 4 pixels per step: clamp, *255 + 0.5, truncate, then two saturating packs (32 -> 16 -> 8 bit) - SSE2.
    const __m128 zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f), scale = _mm_set1_ps(255.0f), half = _mm_set1_ps(0.5f);
    auto toInt = [&](const float* c) {
        const __m128 v = _mm_min_ps(_mm_max_ps(_mm_loadu_ps(c), zero), one);
        return _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(v, scale), half));
    };
    for (; p + 4 <= pixels; p += 4) {
        const __m128i a = _mm_packs_epi32(toInt(rgba + p * 4), toInt(rgba + p * 4 + 4));
        const __m128i b = _mm_packs_epi32(toInt(rgba + p * 4 + 8), toInt(rgba + p * 4 + 12));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + p), _mm_packus_epi16(a, b));
    }
#elif defined(__aarch64__)
    const float32x4_t scale = vdupq_n_f32(255.0f), half = vdupq_n_f32(0.5f);
    for (; p + 4 <= pixels; p += 4) {
        uint16x4_t q[4];
        for (int i = 0; i < 4; ++i) {
            const float32x4_t v = vminq_f32(vmaxq_f32(vld1q_f32(rgba + (p + std::size_t(i)) * 4), vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
            q[i] = vqmovn_u32(vcvtq_u32_f32(vmlaq_f32(half, v, scale)));
        }
        const uint8x16_t bytes = vcombine_u8(vqmovn_u16(vcombine_u16(q[0], q[1])), vqmovn_u16(vcombine_u16(q[2], q[3])));
        vst1q_u8(reinterpret_cast<std::uint8_t*>(out + p), bytes);
    }
#endif
    PackRgba8Scalar(rgba, p, pixels, out);
}

void PackHalfScalar(const float* rgba, std::size_t from, std::size_t pixels, std::uint32_t* out) {
    for (std::size_t p = from; p < pixels; ++p) {
        const float* c = rgba + p * 4;
        out[p * 2] = FloatToHalf(c[0]) | (std::uint32_t(FloatToHalf(c[1])) << 16);
        out[p * 2 + 1] = FloatToHalf(c[2]) | (std::uint32_t(FloatToHalf(c[3])) << 16);
    }
}
void UnpackHalfScalar(const std::uint32_t* in, std::size_t from, std::size_t pixels, float* rgba) {
    for (std::size_t p = from; p < pixels; ++p) {
        float* c = rgba + p * 4;
        c[0] = HalfToFloat(std::uint16_t(in[p * 2])), c[1] = HalfToFloat(std::uint16_t(in[p * 2] >> 16));
        c[2] = HalfToFloat(std::uint16_t(in[p * 2 + 1])), c[3] = HalfToFloat(std::uint16_t(in[p * 2 + 1] >> 16));
    }
}

#if MACRO_SIMD_X86
// F16C (vcvtps2ph / vcvtph2ps): 8 floats <-> 8 halves per instruction. Picked at run time (CPUs since ~2012).
MACRO_SIMD_TARGET_AVX2 void PackHalfF16c(const float* rgba, std::size_t pixels, std::uint32_t* out) {
    std::size_t p = 0;
    for (; p + 2 <= pixels; p += 2) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + p * 2), _mm256_cvtps_ph(_mm256_loadu_ps(rgba + p * 4), _MM_FROUND_TO_NEAREST_INT));
    }
    PackHalfScalar(rgba, p, pixels, out);
}
MACRO_SIMD_TARGET_AVX2 void UnpackHalfF16c(const std::uint32_t* in, std::size_t pixels, float* rgba) {
    std::size_t p = 0;
    for (; p + 2 <= pixels; p += 2) {
        _mm256_storeu_ps(rgba + p * 4, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + p * 2))));
    }
    UnpackHalfScalar(in, p, pixels, rgba);
}
#endif

void PackHalf(const float* rgba, std::size_t pixels, std::uint32_t* out) {
#if MACRO_SIMD_X86
    if (HasF16c()) { PackHalfF16c(rgba, pixels, out); return; }
#elif defined(__aarch64__) // fcvtn: base AArch64 (no extension needed)
    std::size_t p = 0;
    for (; p < pixels; ++p) { vst1_u16(reinterpret_cast<std::uint16_t*>(out + p * 2), vreinterpret_u16_f16(vcvt_f16_f32(vld1q_f32(rgba + p * 4)))); }
    return;
#endif
    PackHalfScalar(rgba, 0, pixels, out);
}

void UnpackHalf(const std::uint32_t* in, std::size_t pixels, float* rgba) {
#if MACRO_SIMD_X86
    if (HasF16c()) { UnpackHalfF16c(in, pixels, rgba); return; }
#elif defined(__aarch64__)
    for (std::size_t p = 0; p < pixels; ++p) { vst1q_f32(rgba + p * 4, vcvt_f32_f16(vreinterpret_f16_u16(vld1_u16(reinterpret_cast<const std::uint16_t*>(in + p * 2))))); }
    return;
#endif
    UnpackHalfScalar(in, 0, pixels, rgba);
}

void PackSrgb8(const float* rgba, std::size_t pixels, std::uint32_t* out) {
    for (std::size_t p = 0; p < pixels; ++p) {
        const float* c = rgba + p * 4;
        const std::uint32_t a = std::uint32_t(std::clamp(c[3], 0.0f, 1.0f) * 255.0f + 0.5f);
        out[p] = SrgbByte(c[0]) | (SrgbByte(c[1]) << 8) | (SrgbByte(c[2]) << 16) | (a << 24);
    }
}

 } // namespace

void PackPixels(Format f, const float* rgba, std::size_t pixels, std::uint32_t* out) {
    if (f == Format::SRGBA8) { PackSrgb8(rgba, pixels, out); return; }
    if (f == Format::RGBA8) { PackRgba8(rgba, pixels, out); }
    else if (f == Format::RGBA16F) { PackHalf(rgba, pixels, out); }
    else { std::memcpy(out, rgba, pixels * 16); }
}

void UnpackPixels(Format f, const std::uint32_t* in, std::size_t pixels, float* rgba) {
    if (f == Format::SRGBA8) {
        const float* t = SrgbDecodeTable();
        for (std::size_t p = 0; p < pixels; ++p) {
            for (int k = 0; k < 3; ++k) { rgba[p * 4 + k] = t[(in[p] >> (8 * k)) & 255u]; }
            rgba[p * 4 + 3] = float(in[p] >> 24) / 255.0f;
        }
        return;
    }
    if (f == Format::RGBA8) {
        for (std::size_t p = 0; p < pixels; ++p) { // the compiler vectorises this one well (a byte gather per channel)
            for (int k = 0; k < 4; ++k) { rgba[p * 4 + k] = float((in[p] >> (8 * k)) & 255u) / 255.0f; }
        }
    } else if (f == Format::RGBA16F) {
        UnpackHalf(in, pixels, rgba);
    } else {
        std::memcpy(rgba, in, pixels * 16);
    }
}

std::vector<std::uint32_t> KernelUniformTable(const KernelGraph& graph) {
    const auto& nodes = graph.Nodes();
    std::vector<bool> live(nodes.size(), false);
    if (graph.root < nodes.size()) { live[graph.root] = true; }
    for (std::size_t i = nodes.size(); i-- > 0;) {
        if (!live[i]) { continue; }
        for (std::uint32_t o : {nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d, nodes[i].base}) {
            if (o != kNone) { live[o] = true; }
        }
    }
    std::vector<std::uint32_t> table;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (live[i] && nodes[i].op == Op::Uniform && std::find(table.begin(), table.end(), nodes[i].uniform) == table.end()) {
            table.push_back(nodes[i].uniform);
        }
    }
    return table;
}

bool RasterChainsToNext(const Plan& plan, const FrameBuilder& frame, std::size_t i, bool meshes) {
    if (i + 1 >= plan.steps.size()) { return false; }
    const Step& s = plan.steps[i];
    const Step& n = plan.steps[i + 1];
    const FrameNode& nn = frame.Nodes()[n.node];
    if (s.kind != StepKind::Raster || n.kind != StepKind::Raster || !nn.program || !nn.hasBase) { return false; }
    const FrameNode& sn = frame.Nodes()[s.node];
    if (nn.mesh || sn.mesh) { // mesh passes: chain only mesh -> mesh with the same named depth buffer, kept (not cleared)
        if (!meshes || !nn.mesh || !sn.mesh || nn.clearDepth || nn.depthName.empty() || nn.depthName != sn.depthName) { return false; }
    }
    if (n.inputs.back() != s.output || n.output != s.output || !(n.desc == s.desc)) { return false; }
    // The next draw must not also sample the image it draws onto (it reads the heap copy, which is not written).
    return std::find(n.inputs.begin(), n.inputs.end() - 1, s.output) == n.inputs.end() - 1;
}

void AbandonHeapFrame(HeapState& state, const HeapFrame& frame, const std::vector<std::string>& newlyValid) {
    for (bool* loaded : frame.madeResident) { *loaded = false; } // (map nodes: stable until erased, and nothing is erased in between)
    for (const std::string& name : newlyValid) {
        if (auto it = state.histories.find(name); it != state.histories.end()) { it->second.valid = false; }
    }
}

HeapFrame LayoutHeapFrame(const Plan& plan, const FrameBuilder& frame, HeapState& state, bool presentReadsBack) {
    const auto& nodes = frame.Nodes();
    const auto& uniforms = frame.Uniforms();
    HeapFrame h;
    // Each texture looked up once (by name) per frame: its step and its slot use the pointer (std::map: stable).
    std::vector<HeapTexture*> textureOfStep(plan.steps.size(), nullptr), textureOfSlot(plan.buffers.size(), nullptr);
    h.nativeSlot.assign(plan.buffers.size(), 0);
    // Persistent images: new or resized ones get fresh space (old space is not reused - they rarely change size).
    for (std::size_t si = 0; si < plan.steps.size(); ++si) {
        const Step& s = plan.steps[si];
        if (s.kind == StepKind::Texture) {
            HeapTexture& t = state.textures[s.history];
            textureOfStep[si] = &t;
            if (s.output < textureOfSlot.size()) { textureOfSlot[s.output] = &t; }
            const bool native = NativeTextureSlot(state, plan, s.output) && (t.native || state.nativeCount < kNativeTextureSlots);
            if (native && (!t.native || t.desc != s.desc)) { // a native texture: an index, no heap room (kept if it was one)
                if (!t.native) {
                    if (t.allocated) { FreePersistent(state, t.offset, t.allocated), t.allocated = 0; }
                    if (!state.freeNative.empty()) { t.offset = state.freeNative.back(), state.freeNative.pop_back(); }
                    else { t.offset = state.nativeCount++; }
                }
                t.native = true, t.desc = s.desc, t.loaded = false;
            } else if (!native && (t.native || t.desc != s.desc)) {
                if (t.native) { state.freeNative.push_back(t.offset); } // (the backend replaces the image when the index is reused)
                if (t.allocated) { FreePersistent(state, t.offset, t.allocated); }
                std::uint32_t start = 0;
                t.native = false, t.offset = AllocatePersistent(state, ImageWords(s.desc), 4, start, t.allocated), t.desc = s.desc, t.loaded = false;
            }
        } else if (s.kind == StepKind::HistoryLoad || s.kind == StepKind::HistoryStore) {
            const ImageDesc d = s.kind == StepKind::HistoryLoad ? s.desc : plan.buffers[s.inputs[0]];
            HeapHistory& hi = state.histories[s.history];
            if (hi.desc != d) {
                if (hi.allocated) { FreePersistent(state, hi.offset, hi.allocated); }
                std::uint32_t start = 0;
                hi.offset = AllocatePersistent(state, ImageWords(d), 4, start, hi.allocated), hi.desc = d, hi.valid = false;
            }
        } else if (s.kind == StepKind::Storage) {
            HeapStorage& b = state.storage[s.history];
            if (b.words != nodes[s.node].words) {
                if (b.allocated) { FreePersistent(state, b.offset, b.allocated); }
                std::uint32_t start = 0;
                b.words = nodes[s.node].words, b.offset = AllocatePersistent(state, b.words, 4, start, b.allocated), b.loaded = false;
            }
        } else if (s.kind == StepKind::Raster && nodes[s.node].mesh) {
            // Kept meshes: new or resized ones get fresh space at a multiple of the vertex size (as textures, not reused).
            const std::uint32_t vf = std::max(nodes[s.node].vertexFloats, 1u);
            for (const MeshDraw& d : nodes[s.node].draws) {
                if (d.key == 0) { continue; }
                HeapMesh& m = state.meshes[d.key];
                const bool indexed = !d.indices.empty() && state.indexedMeshes;
                const std::uint32_t words = !d.indices.empty() && !indexed ? std::uint32_t(d.indices.size()) * vf : std::uint32_t(d.vertices.size() / vf * vf);
                const std::uint32_t indexWords = indexed ? std::uint32_t(d.indices.size()) : 0u;
                if (m.words != words || m.vertexFloats != vf || m.indexWords != indexWords) {
                    if (m.allocated) { FreePersistent(state, m.allocOffset, m.allocated); }
                    // vertices at a multiple of the vertex size, then the indices at a multiple of 4 (room for that padding)
                    m.offset = AllocatePersistent(state, Align4(words) + 4 + indexWords, vf, m.allocOffset, m.allocated);
                    m.words = words, m.vertexFloats = vf, m.loaded = false;
                    m.indexOffset = Align4(m.offset + words), m.indexWords = indexWords;
                }
            }
        }
    }
    std::uint32_t cursor = state.persistentEnd;
    h.slotOffset.resize(plan.buffers.size());
    for (std::size_t i = 0; i < plan.buffers.size(); ++i) {
        if (!plan.textureOf[i].empty()) { // read in place
            HeapTexture& t = textureOfSlot[i] ? *textureOfSlot[i] : state.textures[plan.textureOf[i]];
            h.slotOffset[i] = t.offset, h.nativeSlot[i] = t.native ? 1 : 0;
            continue;
        }
        if (!plan.storageOf[i].empty()) { h.slotOffset[i] = state.storage[plan.storageOf[i]].offset; continue; }
        if (i < plan.historyOf.size() && !plan.historyOf[i].empty()) { h.slotOffset[i] = state.histories[plan.historyOf[i]].offset; continue; } // read in place
        h.slotOffset[i] = cursor, cursor += Align4(ImageWords(plan.buffers[i]));
    }
    // A store needs a pending copy only if the same history is loaded later in this frame (that load must still see
    // the previous frame's image); otherwise it copies straight into the history.
    h.pendingOffset.assign(plan.steps.size(), ~0u);
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
        const Step& s = plan.steps[i];
        if (s.kind != StepKind::HistoryStore) { continue; }
        const bool laterLoad = std::any_of(plan.steps.begin() + std::ptrdiff_t(i) + 1, plan.steps.end(),
                                           [&](const Step& t) { return t.kind == StepKind::HistoryLoad && t.history == s.history; });
        if (laterLoad) { h.pendingOffset[i] = cursor, cursor += Align4(ImageWords(plan.buffers[s.inputs[0]])); }
    }
    // Frame data.
    h.stepData.assign(plan.steps.size(), ~0u);
    h.meshFirst.assign(plan.steps.size(), {});
    h.meshIndex.assign(plan.steps.size(), {});
    auto bulk = [&](const void* src, std::uint32_t words, std::uint32_t to) {
        if (words == 0) { return; }
        h.bulk.push_back({src, words, to});
        h.bulkWords += Align4(words);
    };
    auto stage = [&](std::size_t words) {
        const std::uint32_t at = std::uint32_t(h.staged.size());
        h.staged.resize(h.staged.size() + Align4(std::uint32_t(words)), 0u);
        return at;
    };
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
        const Step& s = plan.steps[i];
        const FrameNode& node = nodes[s.node];
        const std::size_t pixels = std::size_t(s.desc.width) * s.desc.height;
        if (s.kind == StepKind::Upload) {
            const std::uint32_t at = stage(ImageWords(s.desc));
            PackPixels(s.desc.format, node.pixels.data(), pixels, h.staged.data() + at);
            h.stepData[i] = at;
        } else if (s.kind == StepKind::Texture) {
            HeapTexture& t = *textureOfStep[i];
            if (t.loaded && t.version == node.version) { continue; } // already on the GPU: nothing crosses
            t.loaded = true, t.version = node.version, h.madeResident.push_back(&t.loaded);
            ++h.texturesUploaded;
            if (t.native && IsCompressed(s.desc.format)) { // every level's blocks as given (Renderer checked there are enough)
                const std::uint32_t words = CompressedWords(s.desc.width, s.desc.height);
                h.bulk.push_back({node.texturePacked.data(), words, 0u, t.offset, s.desc});
                h.bulkWords += Align4(words);
                continue;
            }
            if (t.native) { // level 0 as stored words (8-bit formats only); the backend makes the mipmaps
                const std::uint32_t* words = node.texturePacked.data();
                if (node.texturePacked.size() < pixels) {
                    std::vector<std::uint32_t>& packed = h.owned.emplace_back(pixels, 0u);
                    if (!node.texturePacked.empty()) { std::memcpy(packed.data(), node.texturePacked.data(), node.texturePacked.size() * 4); }
                    else {
                        std::vector<float> rgba(pixels * 4, 0.0f);
                        std::copy_n(node.texture.begin(), std::min(node.texture.size(), rgba.size()), rgba.begin());
                        PackPixels(s.desc.format, rgba.data(), pixels, packed.data());
                    }
                    words = packed.data();
                }
                h.bulk.push_back({words, std::uint32_t(pixels), 0u, t.offset, s.desc});
                h.bulkWords += Align4(std::uint32_t(pixels));
                continue;
            }
            if (node.texturePacked.size() >= pixels && (s.desc.format == Format::RGBA8 || s.desc.format == Format::SRGBA8)) {
                bulk(node.texturePacked.data(), std::uint32_t(pixels), t.offset); // stored as given, straight into its slot
                continue;
            }
            const std::uint32_t at = stage(ImageWords(s.desc));
            if (!node.texturePacked.empty() && (s.desc.format == Format::RGBA8 || s.desc.format == Format::SRGBA8)) {
                std::memcpy(h.staged.data() + at, node.texturePacked.data(), std::min(node.texturePacked.size(), pixels) * 4); // stored as given
            } else if (!node.texturePacked.empty()) { // packed words into a wider format: through floats
                std::vector<float> rgba(pixels * 4, 0.0f);
                UnpackPixels(Format::RGBA8, node.texturePacked.data(), std::min(node.texturePacked.size(), pixels), rgba.data());
                PackPixels(s.desc.format, rgba.data(), pixels, h.staged.data() + at);
            } else if (node.texture.size() >= pixels * 4) {
                PackPixels(s.desc.format, node.texture.data(), pixels, h.staged.data() + at);
            } else { // short data: the rest stays zero, as on the software backend
                std::vector<float> padded(pixels * 4, 0.0f);
                std::copy(node.texture.begin(), node.texture.end(), padded.begin());
                PackPixels(s.desc.format, padded.data(), pixels, h.staged.data() + at);
            }
            h.stepData[i] = at;
        } else if (s.kind == StepKind::Storage) {
            HeapStorage& b = state.storage[s.history];
            if (b.loaded && (node.storageData.empty() || b.version == node.version)) { continue; } // on the GPU, changed only by the GPU since
            const std::uint32_t at = stage(b.words); // zeros unless data is given
            std::memcpy(h.staged.data() + at, node.storageData.data(), std::min<std::size_t>(node.storageData.size(), b.words) * 4);
            h.uploads.push_back({cursor + at, b.offset, b.words});
            b.loaded = true, b.version = node.version, h.madeResident.push_back(&b.loaded);
        } else if (s.kind == StepKind::Kernel || s.kind == StepKind::Compute) {
            const std::vector<std::uint32_t> table = s.uniformTableReady ? s.uniformTable : KernelUniformTable(s.kernel);
            const std::uint32_t at = stage(4 + 4 * s.inputs.size() + 4 * table.size());
            std::uint32_t* p = h.staged.data() + at;
            p[0] = s.output != kNone ? h.slotOffset[s.output] : 0u, p[1] = s.desc.width, p[2] = s.desc.height; // compute: the grid
            for (std::size_t j = 0; j < s.inputs.size(); ++j) {
                p[4 + 4 * j] = h.slotOffset[s.inputs[j]], p[5 + 4 * j] = plan.buffers[s.inputs[j]].width, p[6 + 4 * j] = plan.buffers[s.inputs[j]].height;
            }
            std::uint32_t* u = p + 4 + 4 * s.inputs.size();
            for (std::size_t j = 0; j < table.size(); ++j) {
                const std::size_t at = node.uniformBase + table[j];
                if (at < uniforms.size()) { std::memcpy(u + 4 * j, uniforms[at].data(), 16); } // (missing values: zeros)
            }
            h.stepData[i] = at;
        } else if (s.kind == StepKind::Raster && node.program) {
            // A kernel's block ([0] vertex offset, [3] vertex stride) for the program, then the vertices.
            const std::vector<std::uint32_t> table = s.uniformTableReady ? s.uniformTable : KernelUniformTable(s.kernel);
            const std::size_t textures = s.inputs.size() - (node.hasBase ? 1 : 0);
            const std::uint32_t header = std::uint32_t(4 + 4 * textures + 4 * table.size());
            const std::uint32_t at = stage(header + node.vertexData.size());
            std::uint32_t* p = h.staged.data() + at;
            // [3]: words per vertex, or per instance record when the vertex program builds the corners
            p[0] = header, p[1] = s.desc.width, p[2] = s.desc.height, p[3] = node.instanced ? node.instanceFloats : 2 + 4 * node.varyings; // p[0]: made absolute below
            if (node.mesh) { p[3] = node.instanceFloats | (node.vertexFloats << 16); } // records, then the meshes' vertices
            for (std::size_t j = 0; j < textures; ++j) {
                p[4 + 4 * j] = h.slotOffset[s.inputs[j]], p[5 + 4 * j] = plan.buffers[s.inputs[j]].width, p[6 + 4 * j] = plan.buffers[s.inputs[j]].height;
            }
            std::uint32_t* u = p + 4 + 4 * textures;
            for (std::size_t j = 0; j < table.size(); ++j) {
                const std::size_t at = node.uniformBase + table[j];
                if (at < uniforms.size()) { std::memcpy(u + 4 * j, uniforms[at].data(), 16); } // (missing values: zeros)
            }
            std::memcpy(p + header, node.vertexData.data(), node.vertexData.size() * sizeof(float));
            h.stepData[i] = at;
            if (node.mesh) {
                // Vertices sit at absolute heap words that are multiples of the vertex size: vertex index v reads words
                // v * vertexFloats. Kept meshes (key != 0) live in the persistent area and are sent when their version
                // changes; the others are frame data, one after another.
                const std::uint32_t vf = std::max(node.vertexFloats, 1u);
                std::size_t total = 0;
                for (const MeshDraw& d : node.draws) { total += d.key ? 0 : std::size_t(d.vertexCount) * vf; } // (frame data: indices expanded)
                // Expanded copy of an indexed range (backends without indexed meshes, frame-data meshes).
                const auto expand = [vf](const MeshDraw& d, std::uint32_t first, std::uint32_t count, std::uint32_t* out) {
                    const std::size_t vertices = d.vertices.size() / vf;
                    for (std::uint32_t k = 0; k < count; ++k) {
                        const std::uint32_t v = d.indices[first + k];
                        if (v < vertices) { std::memcpy(out + std::size_t(k) * vf, d.vertices.data() + std::size_t(v) * vf, vf * sizeof(float)); }
                        else { std::memset(out + std::size_t(k) * vf, 0, vf * sizeof(float)); }
                    }
                };
                const std::uint32_t pad = (vf - (cursor + std::uint32_t(h.staged.size())) % vf) % vf;
                const std::uint32_t start = std::uint32_t(h.staged.size()) + pad;
                h.staged.resize(Align4(std::uint32_t(start + total)), 0u);
                std::uint32_t next = (cursor + start) / vf; // the next frame-data vertex
                std::uint32_t* w = h.staged.data() + start;
                for (const MeshDraw& d : node.draws) {
                    if (d.key) {
                        HeapMesh& m = state.meshes[d.key];
                        const bool indexed = m.indexWords != 0;
                        if (!m.loaded || m.version != d.version) {
                            if (indexed || d.indices.empty()) { // as given: straight into its slot (vertices, then any indices)
                                bulk(d.vertices.data(), m.words, m.offset);
                                if (indexed) { bulk(d.indices.data(), m.indexWords, m.indexOffset); }
                            } else { // expanded for a backend without indexed meshes
                                const std::uint32_t at = stage(m.words + 4);
                                expand(d, 0, std::uint32_t(d.indices.size()), h.staged.data() + at);
                                h.uploads.push_back({cursor + at, m.offset, m.words});
                            }
                            m.loaded = true, m.version = d.version, h.madeResident.push_back(&m.loaded);
                            w = h.staged.data() + start + (std::size_t(next) * vf - cursor - start); // staged may have moved
                        }
                        h.meshFirst[i].push_back(m.offset / vf + (indexed ? 0u : d.firstVertex));
                        h.meshIndex[i].push_back(indexed ? m.indexOffset + d.firstVertex : ~0u);
                        continue;
                    }
                    h.meshIndex[i].push_back(~0u);
                    if (!d.indices.empty()) { expand(d, d.firstVertex, d.vertexCount, w); }
                    else { std::memcpy(w, d.vertices.data() + std::size_t(d.firstVertex) * vf, std::size_t(d.vertexCount) * vf * sizeof(float)); }
                    w += std::size_t(d.vertexCount) * vf;
                    h.meshFirst[i].push_back(next), next += d.vertexCount;
                }
            }
        } else if (s.kind == StepKind::Raster) {
            const std::uint32_t at = stage(8 + 8 * node.vertices.size());
            std::uint32_t* p = h.staged.data() + at;
            p[1] = s.desc.width, p[2] = s.desc.height;
            if (!s.inputs.empty()) {
                const ImageDesc& t = plan.buffers[s.inputs[0]];
                p[3] = h.slotOffset[s.inputs[0]], p[4] = t.width, p[5] = t.height;
                p[6] = t.format == Format::RGBA8 ? 1u : t.format == Format::RGBA16F ? 2u : 3u; // (SRGBA8 is refused for fixed-function rasters: Renderer::EndFrame)
            }
            p[7] = (node.sampler.mag == Filter::Linear ? 1u : 0u) | (node.sampler.min == Filter::Linear ? 2u : 0u);
            std::memcpy(p + 8, node.vertices.data(), node.vertices.size() * sizeof(Vertex));
            h.stepData[i] = at;
        }
    }
    h.frameBase = cursor;
    for (std::size_t i = 0; i < plan.steps.size(); ++i) { // vertex offsets are absolute heap words
        if (plan.steps[i].kind != StepKind::Raster) { continue; }
        const bool program = nodes[plan.steps[i].node].program;
        h.staged[h.stepData[i]] = h.frameBase + h.stepData[i] + (program ? h.staged[h.stepData[i]] : 8u);
    }
    h.heapBytes = std::uint64_t(h.frameBase + h.staged.size()) * 4;
    if (GetSwitches().heapDebug) { // dev: what fills the GPU heap (persistent textures / meshes, frame images, staged data)
        std::size_t meshWords = 0; for (auto& [k, m] : state.meshes) { meshWords += m.words; }
        LogPrintf(LogLevel::Info, "[heap] persistent %.1f MB (textures %zu, kept meshes %zu = %.1f MB), frame images %.1f MB, staged %.1f MB, total %.1f MB\n",
            state.persistentEnd * 4 / 1e6, state.textures.size(), state.meshes.size(), meshWords * 4 / 1e6, (h.frameBase - state.persistentEnd) * 4 / 1e6, h.staged.size() * 4 / 1e6, h.heapBytes / 1e6);
    }
    h.readOffset.assign(plan.steps.size(), 0);
    for (std::size_t i = 0; i < plan.steps.size(); ++i) {
        const Step& s = plan.steps[i];
        if (s.kind == StepKind::Readback || (s.kind == StepKind::Present && presentReadsBack)) {
            h.readOffset[i] = h.readBytes;
            h.readBytes += std::uint64_t(Align4(ImageWords(plan.buffers[s.inputs[0]]))) * 4;
        }
    }
    return h;
}

bool RasterOnlyPresented(const Plan& plan, std::size_t i) {
    const std::uint32_t slot = plan.steps[i].output;
    bool presented = false;
    for (std::size_t j = i + 1; j < plan.steps.size(); ++j) {
        const Step& t = plan.steps[j];
        const bool reads = std::find(t.inputs.begin(), t.inputs.end(), slot) != t.inputs.end();
        if (t.kind == StepKind::Present && reads) { presented = true; continue; }
        if (reads || (t.kind == StepKind::Raster && !presented)) { return false; }
    }
    return presented;
}

std::uint64_t UploadWords(const HeapFrame& h) { return h.staged.size() + h.bulkWords; }

std::uint32_t AllocatePersistent(HeapState& state, std::uint32_t words, std::uint32_t align, std::uint32_t& blockStart, std::uint32_t& blockWords) {
    align = std::max(align, 1u);
    const std::uint32_t need = Align4(std::max(words, 1u));
    for (std::size_t i = 0; i < state.freeSpace.size(); ++i) { // first fit
        const auto [start, size] = state.freeSpace[i];
        const std::uint32_t at = (start + align - 1) / align * align;
        if (at + need > start + size) { continue; }
        const std::uint32_t end = Align4(at + need);
        blockStart = start, blockWords = std::min(end, start + size) - start; // the head padding goes with the block
        if (start + size > blockStart + blockWords) { state.freeSpace[i] = {blockStart + blockWords, start + size - blockStart - blockWords}; }
        else { state.freeSpace.erase(state.freeSpace.begin() + std::ptrdiff_t(i)); }
        return at;
    }
    const std::uint32_t start = state.persistentEnd, at = (start + align - 1) / align * align;
    state.persistentEnd = Align4(at + need);
    blockStart = start, blockWords = state.persistentEnd - start;
    return at;
}

void FreePersistent(HeapState& state, std::uint32_t start, std::uint32_t words) {
    if (words == 0) { return; }
    auto& f = state.freeSpace;
    auto it = std::lower_bound(f.begin(), f.end(), std::make_pair(start, 0u));
    it = f.insert(it, {start, words});
    if (it + 1 != f.end() && it->first + it->second == (it + 1)->first) { it->second += (it + 1)->second, f.erase(it + 1); } // merge right
    if (it != f.begin() && (it - 1)->first + (it - 1)->second == it->first) { (it - 1)->second += it->second, it = f.erase(it) - 1; } // left
    if (it->first + it->second == state.persistentEnd) { state.persistentEnd = it->first, f.erase(it); } // the last block: the end shrinks
}

std::uint32_t ReleaseTexture(HeapState& state, const std::string& name) {
    const auto it = state.textures.find(name);
    if (it == state.textures.end()) { return ~0u; }
    std::uint32_t native = ~0u;
    if (it->second.native) { native = it->second.offset, state.freeNative.push_back(native); }
    else if (it->second.allocated) { FreePersistent(state, it->second.offset, it->second.allocated); }
    state.textures.erase(it);
    return native;
}

void ReleaseMesh(HeapState& state, std::uint64_t key) {
    const auto it = state.meshes.find(key);
    if (it == state.meshes.end()) { return; }
    if (it->second.allocated) { FreePersistent(state, it->second.allocOffset, it->second.allocated); }
    state.meshes.erase(it);
}

bool NativeTextureSlot(const HeapState& state, const Plan& plan, std::uint32_t slot) {
    return state.nativeTextures && slot < plan.textureFiltered.size() && plan.textureFiltered[slot] &&
           (plan.buffers[slot].format == Format::RGBA8 || plan.buffers[slot].format == Format::SRGBA8 || IsCompressed(plan.buffers[slot].format));
}

std::uint32_t NativeInputMask(const HeapFrame& h, const Step& s, std::size_t inputs) {
    std::uint32_t mask = 0;
    for (std::size_t i = 0; i < inputs && i < s.inputs.size() && i < 32; ++i) { // as laid out (LayoutHeapFrame decides)
        if (s.inputs[i] < h.nativeSlot.size() && h.nativeSlot[s.inputs[i]]) { mask |= 1u << i; }
    }
    return mask;
}

void WriteUploads(const HeapFrame& h, std::uint32_t* upload, std::vector<HeapCopy>& copies, std::vector<HeapCopy>* textures) {
    copies.clear();
    if (textures) { textures->clear(); }
    if (!h.staged.empty()) {
        std::memcpy(upload, h.staged.data(), h.staged.size() * 4);
        copies.push_back({0, h.frameBase, std::uint32_t(h.staged.size())});
    }
    std::uint32_t at = std::uint32_t(h.staged.size());
    for (const HeapBulk& b : h.bulk) {
        std::memcpy(upload + at, b.src, std::size_t(b.words) * 4);
        if (b.texture == ~0u) { copies.push_back({at, b.to, b.words}); }
        else if (textures) { textures->push_back({at, b.texture, b.words}); }
        at += Align4(b.words);
    }
}

void InlineBulk(HeapFrame& h) {
    for (const HeapBulk& b : h.bulk) {
        if (b.texture != ~0u) { continue; } // (native textures: not on backends that inline)
        const std::uint32_t at = std::uint32_t(h.staged.size());
        h.staged.resize(at + Align4(b.words), 0u);
        std::memcpy(h.staged.data() + at, b.src, std::size_t(b.words) * 4);
        h.uploads.push_back({h.frameBase + at, b.to, b.words});
    }
    h.bulk.clear(), h.bulkWords = 0;
    h.heapBytes = std::max<std::uint64_t>(h.heapBytes, std::uint64_t(h.frameBase + h.staged.size()) * 4);
}

} // namespace macro::gfx

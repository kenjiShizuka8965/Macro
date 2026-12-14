// The GPU heap layout shared by the GPU backends (see HeapLayout.hpp).
#include "HeapLayout.hpp"
#include <algorithm>
#include <bit>
#include <cstring>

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

void PackPixels(Format f, const float* rgba, std::size_t pixels, std::uint32_t* out) {
    for (std::size_t p = 0; p < pixels; ++p) {
        const float* c = rgba + p * 4;
        if (f == Format::RGBA8) {
            std::uint32_t w = 0;
            for (int k = 0; k < 4; ++k) {
                const float v = std::clamp(c[k], 0.0f, 1.0f);
                w |= std::uint32_t(v * 255.0f + 0.5f) << (8 * k);
            }
            out[p] = w;
        } else if (f == Format::RGBA16F) {
            out[p * 2] = FloatToHalf(c[0]) | (std::uint32_t(FloatToHalf(c[1])) << 16);
            out[p * 2 + 1] = FloatToHalf(c[2]) | (std::uint32_t(FloatToHalf(c[3])) << 16);
        } else {
            std::memcpy(out + p * 4, c, 16);
        }
    }
}

void UnpackPixels(Format f, const std::uint32_t* in, std::size_t pixels, float* rgba) {
    for (std::size_t p = 0; p < pixels; ++p) {
        float* c = rgba + p * 4;
        if (f == Format::RGBA8) {
            for (int k = 0; k < 4; ++k) { c[k] = float((in[p] >> (8 * k)) & 255u) / 255.0f; }
        } else if (f == Format::RGBA16F) {
            c[0] = HalfToFloat(std::uint16_t(in[p * 2])), c[1] = HalfToFloat(std::uint16_t(in[p * 2] >> 16));
            c[2] = HalfToFloat(std::uint16_t(in[p * 2 + 1])), c[3] = HalfToFloat(std::uint16_t(in[p * 2 + 1] >> 16));
        } else {
            std::memcpy(c, in + p * 4, 16);
        }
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

bool RasterChainsToNext(const Plan& plan, const FrameBuilder& frame, std::size_t i) {
    if (i + 1 >= plan.steps.size()) { return false; }
    const Step& s = plan.steps[i];
    const Step& n = plan.steps[i + 1];
    const FrameNode& nn = frame.Nodes()[n.node];
    if (s.kind != StepKind::Raster || n.kind != StepKind::Raster || !nn.program || !nn.hasBase) { return false; }
    if (nn.mesh || frame.Nodes()[s.node].mesh) { return false; } // mesh passes begin their own rendering (depth attachment)
    if (n.inputs.back() != s.output || n.output != s.output || !(n.desc == s.desc)) { return false; }
    // The next draw must not also sample the image it draws onto (it reads the heap copy, which is not written).
    return std::find(n.inputs.begin(), n.inputs.end() - 1, s.output) == n.inputs.end() - 1;
}

HeapFrame LayoutHeapFrame(const Plan& plan, const FrameBuilder& frame, HeapState& state, bool presentReadsBack) {
    const auto& nodes = frame.Nodes();
    const auto& uniforms = frame.Uniforms();
    HeapFrame h;
    // Persistent images: new or resized ones get fresh space (old space is not reused - they rarely change size).
    for (const Step& s : plan.steps) {
        if (s.kind == StepKind::Texture) {
            HeapTexture& t = state.textures[s.history];
            if (t.desc != s.desc) { t.offset = state.persistentEnd, t.desc = s.desc, t.loaded = false, state.persistentEnd += Align4(ImageWords(s.desc)); }
        } else if (s.kind == StepKind::HistoryLoad || s.kind == StepKind::HistoryStore) {
            const ImageDesc d = s.kind == StepKind::HistoryLoad ? s.desc : plan.buffers[s.inputs[0]];
            HeapHistory& hi = state.histories[s.history];
            if (hi.desc != d) { hi.offset = state.persistentEnd, hi.desc = d, hi.valid = false, state.persistentEnd += Align4(ImageWords(d)); }
        } else if (s.kind == StepKind::Raster && nodes[s.node].mesh) {
            // Kept meshes: new or resized ones get fresh space at a multiple of the vertex size (as textures, not reused).
            const std::uint32_t vf = std::max(nodes[s.node].vertexFloats, 1u);
            for (const MeshDraw& d : nodes[s.node].draws) {
                if (d.key == 0) { continue; }
                HeapMesh& m = state.meshes[d.key];
                const std::uint32_t words = std::uint32_t(d.vertices.size() / vf * vf);
                if (m.words != words || m.vertexFloats != vf) {
                    m.offset = (state.persistentEnd + vf - 1) / vf * vf, m.words = words, m.vertexFloats = vf, m.loaded = false;
                    state.persistentEnd = Align4(m.offset + words);
                }
            }
        }
    }
    std::uint32_t cursor = state.persistentEnd;
    h.slotOffset.resize(plan.buffers.size());
    for (std::size_t i = 0; i < plan.buffers.size(); ++i) {
        if (!plan.textureOf[i].empty()) { h.slotOffset[i] = state.textures[plan.textureOf[i]].offset; continue; } // read in place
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
            HeapTexture& t = state.textures[s.history];
            if (t.loaded && t.version == node.version) { continue; } // already on the GPU: nothing crosses
            const std::uint32_t at = stage(ImageWords(s.desc));
            if (node.texture.size() >= pixels * 4) {
                PackPixels(s.desc.format, node.texture.data(), pixels, h.staged.data() + at);
            } else { // short data: the rest stays zero, as on the software backend
                std::vector<float> padded(pixels * 4, 0.0f);
                std::copy(node.texture.begin(), node.texture.end(), padded.begin());
                PackPixels(s.desc.format, padded.data(), pixels, h.staged.data() + at);
            }
            h.stepData[i] = at;
            t.loaded = true, t.version = node.version;
            ++h.texturesUploaded;
        } else if (s.kind == StepKind::Kernel) {
            const std::vector<std::uint32_t> table = KernelUniformTable(s.kernel);
            const std::uint32_t at = stage(4 + 4 * s.inputs.size() + 4 * table.size());
            std::uint32_t* p = h.staged.data() + at;
            p[0] = h.slotOffset[s.output], p[1] = s.desc.width, p[2] = s.desc.height;
            for (std::size_t j = 0; j < s.inputs.size(); ++j) {
                p[4 + 4 * j] = h.slotOffset[s.inputs[j]], p[5 + 4 * j] = plan.buffers[s.inputs[j]].width, p[6 + 4 * j] = plan.buffers[s.inputs[j]].height;
            }
            std::uint32_t* u = p + 4 + 4 * s.inputs.size();
            for (std::size_t j = 0; j < table.size(); ++j) { std::memcpy(u + 4 * j, uniforms[table[j]].data(), 16); }
            h.stepData[i] = at;
        } else if (s.kind == StepKind::Raster && node.program) {
            // A kernel's block ([0] vertex offset, [3] vertex stride) for the program, then the vertices.
            const std::vector<std::uint32_t> table = KernelUniformTable(s.kernel);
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
            for (std::size_t j = 0; j < table.size(); ++j) { std::memcpy(u + 4 * j, uniforms[table[j]].data(), 16); }
            std::memcpy(p + header, node.vertexData.data(), node.vertexData.size() * sizeof(float));
            h.stepData[i] = at;
            if (node.mesh) {
                // Vertices sit at absolute heap words that are multiples of the vertex size: vertex index v reads words
                // v * vertexFloats. Kept meshes (key != 0) live in the persistent area and are sent when their version
                // changes; the others are frame data, one after another.
                const std::uint32_t vf = std::max(node.vertexFloats, 1u);
                std::size_t total = 0;
                for (const MeshDraw& d : node.draws) { total += d.key ? 0 : std::size_t(d.vertexCount) * vf; }
                const std::uint32_t pad = (vf - (cursor + std::uint32_t(h.staged.size())) % vf) % vf;
                const std::uint32_t start = std::uint32_t(h.staged.size()) + pad;
                h.staged.resize(Align4(std::uint32_t(start + total)), 0u);
                std::uint32_t next = (cursor + start) / vf; // the next frame-data vertex
                std::uint32_t* w = h.staged.data() + start;
                for (const MeshDraw& d : node.draws) {
                    if (d.key) {
                        HeapMesh& m = state.meshes[d.key];
                        if (!m.loaded || m.version != d.version) {
                            const std::uint32_t at = stage(m.words);
                            std::memcpy(h.staged.data() + at, d.vertices.data(), std::size_t(m.words) * sizeof(float));
                            h.uploads.push_back({cursor + at, m.offset, m.words});
                            m.loaded = true, m.version = d.version;
                            w = h.staged.data() + start + (std::size_t(next) * vf - cursor - start); // staged may have moved
                        }
                        h.meshFirst[i].push_back(m.offset / vf + d.firstVertex);
                        continue;
                    }
                    std::memcpy(w, d.vertices.data() + std::size_t(d.firstVertex) * vf, std::size_t(d.vertexCount) * vf * sizeof(float));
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
                p[6] = t.format == Format::RGBA8 ? 1u : t.format == Format::RGBA16F ? 2u : 3u;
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

} // namespace macro::gfx

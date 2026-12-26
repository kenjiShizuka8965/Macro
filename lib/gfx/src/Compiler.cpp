// Layer 2: the frame compiler. Recorded frame -> Plan.
//
//  1. dead-work removal   nodes that reach no Present / Readback / StoreHistory are dropped
//  2. fusion (inlining)   a kernel whose every consumer is a same-size kernel reading it with constant offsets
//                         is inlined into those consumers (Halide's compute_inline) if the recomputation it
//                         causes (taps x cost) fits the budget; every decision is explained in the plan text
//  3. dead maths          each kernel graph is rebuilt from its root, dropping unreachable nodes
//  4. memory aliasing     transient images whose lifetimes do not overlap share a buffer slot
#include <cstdlib>
#include "macro/gfx/Switches.hpp"
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include "Plan.hpp"
#include "HeapLayout.hpp"

namespace macro::gfx {

namespace {

const char* KindName(NodeKind k) {
    switch (k) {
        case NodeKind::Upload: return "upload";
        case NodeKind::Texture: return "texture";
        case NodeKind::Kernel: return "kernel";
        case NodeKind::Raster: return "raster";
        case NodeKind::HistoryLoad: return "history";
        case NodeKind::HistoryStore: return "store";
        case NodeKind::Readback: return "readback";
        case NodeKind::Present: return "present";
        case NodeKind::Storage: return "storage";
        case NodeKind::Compute: return "compute";
    }
    return "?";
}

bool IsSink(NodeKind k) { return k == NodeKind::Present || k == NodeKind::Readback || k == NodeKind::HistoryStore || k == NodeKind::Compute; }

/// A kernel being fused: its graph plus which frame node each input slot reads.
struct Work {
    KernelGraph graph;
    std::vector<std::uint32_t> inputs; ///< frame node per input slot (kNone = slot no longer used)
    std::string name;
};

/// Copies `src` node `id` (and what it depends on) into `dst`, remapping through `map`.
std::uint32_t CopyNode(const KernelGraph& src, std::uint32_t id, KernelGraph& dst, std::vector<std::uint32_t>& map) {
    if (id == kNone) { return kNone; }
    if (map[id] != kNone) { return map[id]; }
    Node n = src.Nodes()[id];
    n.a = CopyNode(src, n.a, dst, map);
    n.b = CopyNode(src, n.b, dst, map);
    n.c = CopyNode(src, n.c, dst, map);
    n.d = CopyNode(src, n.d, dst, map);
    n.base = CopyNode(src, n.base, dst, map);
    return map[id] = dst.Add(n);
}

/// Rebuilds a graph from its root only (dead maths removal) and compacts unused input slots.
void Compact(Work& w) {
    KernelGraph out;
    std::vector<std::uint32_t> map(w.graph.Nodes().size(), kNone);
    out.root = CopyNode(w.graph, w.graph.root, out, map);
    // Which slots are still sampled?
    std::vector<int> remap(w.inputs.size(), -1);
    std::vector<std::uint32_t> inputs;
    for (const Node& n : out.Nodes()) {
        if ((n.op == Op::Sample || n.op == Op::SampleUV || n.op == Op::SampleNearest) && remap[n.input] < 0) {
            remap[n.input] = static_cast<int>(inputs.size());
            inputs.push_back(w.inputs[n.input]);
        }
    }
    KernelGraph renumbered;
    std::vector<std::uint32_t> map2(out.Nodes().size(), kNone);
    for (std::uint32_t i = 0; i < out.Nodes().size(); ++i) {
        Node n = out.Nodes()[i];
        if (n.op == Op::Sample || n.op == Op::SampleUV || n.op == Op::SampleNearest) { n.input = static_cast<std::uint8_t>(remap[n.input]); }
        auto m = [&](std::uint32_t x) { return x == kNone ? kNone : map2[x]; };
        n.a = m(n.a), n.b = m(n.b), n.c = m(n.c), n.d = m(n.d), n.base = m(n.base);
        map2[i] = renumbered.Add(n);
    }
    renumbered.root = map2[out.root];
    renumbered.inputCount = static_cast<std::uint8_t>(inputs.size());
    w.graph = std::move(renumbered);
    w.inputs = std::move(inputs);
}

/// Distinct taps (Sample nodes) a kernel takes of input slot `slot`; false if it reads it any other way.
/// A tap inside a loop counts once per iteration (the producer would run that often).
bool OffsetTaps(const Work& w, std::uint32_t slot, std::uint32_t& taps) {
    taps = 0;
    const auto& nodes = w.graph.Nodes();
    bool loops = false;
    for (const Node& n : nodes) { loops = loops || n.op == Op::LoopStart; }
    const LoopInfo info = loops ? AnalyseLoops(w.graph) : LoopInfo{};
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        const Node& n = nodes[i];
        if ((n.op == Op::SampleUV || n.op == Op::SampleNearest) && n.input == slot) { return false; }
        if (n.op == Op::Sample && n.input == slot) {
            std::uint64_t times = 1;
            for (std::uint32_t l = loops ? info.inner[i] : kNone; l != kNone; l = nodes[l].b) { times *= std::uint64_t(std::max<int>(1, nodes[l].dx)); }
            taps = std::uint32_t(std::min<std::uint64_t>(taps + times, 0xffffffffu));
        }
    }
    return true;
}

/// Inlines producer `p` into consumer `c` wherever `c` samples slot `slot`.
void Inline(Work& c, std::uint32_t slot, const Work& p) {
    // Producer inputs become consumer inputs (reusing a slot if the same image is already read).
    std::vector<std::uint8_t> pslot(p.inputs.size());
    for (std::size_t j = 0; j < p.inputs.size(); ++j) {
        auto it = std::find(c.inputs.begin(), c.inputs.end(), p.inputs[j]);
        if (it == c.inputs.end()) {
            c.inputs.push_back(p.inputs[j]);
            it = c.inputs.end() - 1;
        }
        pslot[j] = static_cast<std::uint8_t>(it - c.inputs.begin());
    }
    KernelGraph out;
    std::vector<std::uint32_t> map(c.graph.Nodes().size(), kNone);
    bool consumerLoops = false;
    for (const Node& n : c.graph.Nodes()) { consumerLoops = consumerLoops || n.op == Op::LoopStart; }
    const LoopInfo cloops = consumerLoops ? AnalyseLoops(c.graph) : LoopInfo{};
    for (std::uint32_t i = 0; i < c.graph.Nodes().size(); ++i) {
        Node n = c.graph.Nodes()[i];
        auto m = [&](std::uint32_t x) { return x == kNone ? kNone : map[x]; };
        n.a = m(n.a), n.b = m(n.b), n.c = m(n.c), n.d = m(n.d), n.base = m(n.base);
        if (n.op == Op::Sample && n.input == slot) {
            // The producer evaluated at q = clamp(base + offset): exactly the pixel the sample would have read.
            // A zero offset needs no new coordinate: the current pixel (or an already clamped base) is in range.
            std::uint32_t qid = n.base;
            if (n.dx != 0 || n.dy != 0) {
                Node q;
                q.op = Op::ClampCoord;
                q.a = n.base;
                q.dx = n.dx, q.dy = n.dy;
                qid = out.Add(q);
            }
            std::vector<std::uint32_t> pmap(p.graph.Nodes().size(), kNone);
            for (std::uint32_t k = 0; k < p.graph.Nodes().size(); ++k) {
                Node pn = p.graph.Nodes()[k];
                auto pm = [&](std::uint32_t x) { return x == kNone ? kNone : pmap[x]; };
                pn.a = pm(pn.a), pn.b = pm(pn.b), pn.c = pm(pn.c), pn.d = pm(pn.d), pn.base = pm(pn.base);
                if (pn.op == Op::Sample || pn.op == Op::SampleUV || pn.op == Op::SampleNearest) { pn.input = pslot[pn.input]; }
                if ((pn.op == Op::Sample || pn.op == Op::Pixel) && pn.base == kNone) { pn.base = qid; }
                if (pn.op == Op::ClampCoord && pn.a == kNone) { pn.a = qid; } // from an earlier fusion: "current pixel"
                // a producer loop inlined into a consumer loop's body runs inside that loop
                if (pn.op == Op::LoopStart && pn.b == kNone && consumerLoops && cloops.inner[i] != kNone) { pn.b = map[cloops.inner[i]]; }
                pmap[k] = out.Add(pn);
            }
            map[i] = pmap[p.graph.root];
            continue;
        }
        map[i] = out.Add(n);
    }
    out.root = map[c.graph.root];
    out.inputCount = static_cast<std::uint8_t>(c.inputs.size());
    c.graph = std::move(out);
    c.inputs[slot] = kNone;
}

void Line(std::string& text, const char* fmt, auto... args) {
    char buf[512];
    std::snprintf(buf, sizeof(buf), fmt, args...);
    text += buf;
    text += '\n';
}

} // namespace

Plan CompileFrame(const FrameBuilder& frame, const CompileOptions& options) {
    const std::vector<FrameNode>& nodes = frame.Nodes();
    Plan plan;
    plan.shape = FrameShape(frame);
    plan.stats.recordedNodes = static_cast<std::uint32_t>(nodes.size());
    const std::uint32_t count = static_cast<std::uint32_t>(nodes.size());

    // ---- 1. liveness
    std::vector<bool> live(count, false);
    for (std::uint32_t i = count; i-- > 0;) {
        if (IsSink(nodes[i].kind)) { live[i] = true; }
        if (!live[i]) { continue; }
        for (std::uint32_t in : nodes[i].inputs) {
            if (in < count) { live[in] = true; }
        }
        for (std::uint32_t b : nodes[i].storage) {
            if (b < count) { live[b] = true; }
        }
    }
    std::string& text = plan.text;
    Line(text, "frame %016llx: %u nodes recorded", static_cast<unsigned long long>(plan.shape), count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!live[i]) {
            ++plan.stats.deadRemoved;
            Line(text, "  removed '%s' (%s): its result reaches no output", nodes[i].name.c_str(), KindName(nodes[i].kind));
        }
    }

    // ---- 2. fusion
    std::vector<Work> work(count);
    std::vector<bool> inlined(count, false);
    std::vector<std::set<std::uint32_t>> consumers(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!live[i]) { continue; }
        if (nodes[i].kind == NodeKind::Kernel) {
            work[i].graph = nodes[i].kernel;
            work[i].inputs = nodes[i].inputs;
            work[i].name = nodes[i].name;
        }
        for (std::uint32_t in : nodes[i].inputs) { consumers[in].insert(i); }
    }
    if (options.fusion) {
        for (std::uint32_t p = count; p-- > 0;) { // producers last-first: consumers are already in final form
            if (!live[p] || nodes[p].kind != NodeKind::Kernel) { continue; }
            const Work& pw = work[p];
            const std::uint32_t pcost = pw.graph.Cost();
            std::string reason;
            if (!nodes[p].storage.empty()) { // inlining would move its buffer accesses past other steps' stores
                Line(text, "  kept '%s': it uses storage buffers", pw.name.c_str());
                continue;
            }
            std::vector<std::pair<std::uint32_t, std::uint32_t>> targets; // consumer, slot
            for (std::uint32_t c : consumers[p]) {
                const FrameNode& cn = nodes[c];
                char buf[256];
                if (cn.kind != NodeKind::Kernel) {
                    std::snprintf(buf, sizeof(buf), "'%s' (%s) needs the image itself", cn.name.c_str(), KindName(cn.kind));
                    reason = buf;
                    break;
                }
                if (cn.desc.width != nodes[p].desc.width || cn.desc.height != nodes[p].desc.height) {
                    std::snprintf(buf, sizeof(buf), "'%s' has a different size", work[c].name.c_str());
                    reason = buf;
                    break;
                }
                for (std::uint32_t s = 0; s < work[c].inputs.size(); ++s) {
                    if (work[c].inputs[s] != p) { continue; }
                    std::uint32_t taps = 0;
                    if (!OffsetTaps(work[c], s, taps)) {
                        std::snprintf(buf, sizeof(buf), "'%s' reads it at computed coordinates (gather)", work[c].name.c_str());
                        reason = buf;
                    } else if (taps > 1 && taps * pcost > options.fusionBudget) {
                        std::snprintf(buf, sizeof(buf), "'%s' takes %u taps x %u ops = %u > budget %u", work[c].name.c_str(), taps, pcost,
                                      taps * pcost, options.fusionBudget);
                        reason = buf;
                    } else {
                        targets.emplace_back(c, s);
                    }
                }
                if (!reason.empty()) { break; }
            }
            if (!reason.empty() || targets.empty()) {
                if (!reason.empty()) { Line(text, "  kept '%s': %s", pw.name.c_str(), reason.c_str()); }
                continue;
            }
            for (auto [c, s] : targets) {
                Inline(work[c], s, pw);
                work[c].name = pw.name + " + " + work[c].name;
                for (std::uint32_t in : pw.inputs) {
                    consumers[in].erase(p);
                    consumers[in].insert(c);
                }
            }
            inlined[p] = true;
            ++plan.stats.fusedAway;
            Line(text, "  fused '%s' into %zu consumer(s)", pw.name.c_str(), targets.size());
        }
    }

    // ---- 3./4. steps, dead maths, buffer slots with aliasing
    std::vector<std::uint32_t> slotOf(count, kNone);
    std::vector<std::uint32_t> lastUse; // per slot: last step reading it
    std::vector<std::uint32_t> freeSlots;
    std::map<std::uint32_t, std::uint32_t> lastReader; // frame node -> last step index
    // Pre-compute steps (in recording order) and who reads what, to know lifetimes. Texture steps go first: they read
    // nothing and own their (persistent) memory, and recorded where they are used they would sit between layered
    // draws and break the chain (RasterChainsToNext), costing a full-target store + load per draw.
    std::vector<std::uint32_t> order;
    // Storage buffers go first too (they only declare persistent memory; their uploads happen before any step).
    const auto first = [&](std::uint32_t i) { return nodes[i].kind == NodeKind::Texture || nodes[i].kind == NodeKind::Storage; };
    for (std::uint32_t i = 0; i < count; ++i) { if (first(i)) { order.push_back(i); } }
    for (std::uint32_t i = 0; i < count; ++i) { if (!first(i)) { order.push_back(i); } }
    // Within each run of kernels, compute steps and uploads (raster, history, readback steps stay where they are, so
    // layered draws keep chaining), steps that do not depend on each other move next to each other: each goes at
    // its dependency level (1 + its inputs' and earlier same-buffer users'), keeping recording order within a level.
    // Backends that place barriers by dependency (Vulkan) then need none between steps of one level.
    std::vector<std::uint32_t> level(count, 0), runOf(count, 0); // (runOf: 0 = not in a reordered run)
    if (GetSwitches().reorder) {
        const auto movable = [&](std::uint32_t i) {
            const NodeKind k = nodes[i].kind;
            return k == NodeKind::Kernel || k == NodeKind::Compute || k == NodeKind::Upload;
        };
        std::size_t runStart = 0;
        std::uint32_t runs = 0;
        for (std::size_t at = 0; at <= order.size(); ++at) {
            if (at < order.size() && movable(order[at])) { continue; }
            if (at - runStart > 2) { // a run [runStart, at)
                std::set<std::uint32_t> inRun(order.begin() + std::ptrdiff_t(runStart), order.begin() + std::ptrdiff_t(at));
                ++runs;
                for (std::uint32_t n : inRun) { runOf[n] = runs; }
                for (std::size_t j = runStart; j < at; ++j) {
                    const std::uint32_t n = order[j];
                    std::uint32_t lvl = 0;
                    for (std::uint32_t in : nodes[n].inputs) { if (inRun.contains(in)) { lvl = std::max(lvl, level[in] + 1); } }
                    for (std::size_t e = runStart; e < j; ++e) { // the same storage buffer: keep their order
                        const std::uint32_t m = order[e];
                        for (std::uint32_t b0 : nodes[n].storage) {
                            if (std::find(nodes[m].storage.begin(), nodes[m].storage.end(), b0) != nodes[m].storage.end()) { lvl = std::max(lvl, level[m] + 1); }
                        }
                    }
                    level[n] = lvl;
                }
                std::stable_sort(order.begin() + std::ptrdiff_t(runStart), order.begin() + std::ptrdiff_t(at),
                                 [&](std::uint32_t x, std::uint32_t y) { return level[x] < level[y]; });
            }
            runStart = at + 1;
        }
    }
    for (std::uint32_t i : order) {
        if (!live[i] || inlined[i]) { continue; }
        Step s;
        s.node = i;
        s.name = nodes[i].kind == NodeKind::Kernel ? work[i].name : nodes[i].name;
        s.desc = nodes[i].desc;
        s.history = nodes[i].history;
        switch (nodes[i].kind) {
            case NodeKind::Upload: s.kind = StepKind::Upload; break;
            case NodeKind::Texture: s.kind = StepKind::Texture; break;
            case NodeKind::Kernel:
                s.kind = StepKind::Kernel;
                Compact(work[i]);
                s.kernel = work[i].graph;
                break;
            case NodeKind::Raster:
                s.kind = StepKind::Raster;
                if (nodes[i].program) { s.kernel = nodes[i].kernel; } // the fragment program
                break;
            case NodeKind::HistoryLoad: s.kind = StepKind::HistoryLoad; plan.readsHistory = true; break;
            case NodeKind::HistoryStore: s.kind = StepKind::HistoryStore; break;
            case NodeKind::Readback:
                s.kind = StepKind::Readback;
                if (nodes[i].done) {
                    ++plan.laterReadbacks; // s.readback stays kNone: the result goes to the node's callback
                } else {
                    s.readback = plan.readbacks++;
                }
                break;
            case NodeKind::Present: s.kind = StepKind::Present; break;
            case NodeKind::Storage: s.kind = StepKind::Storage; plan.readsHistory = true; break; // contents change between frames: never skip
            case NodeKind::Compute: s.kind = StepKind::Compute; s.kernel = nodes[i].kernel; break;
        }
        const std::vector<std::uint32_t>& reads = nodes[i].kind == NodeKind::Kernel ? work[i].inputs : nodes[i].inputs;
        for (std::uint32_t r : reads) { lastReader[r] = static_cast<std::uint32_t>(plan.steps.size()); }
        s.inputs = reads; // frame nodes for now; converted to slots below
        if (nodes[i].kind == NodeKind::Kernel || nodes[i].kind == NodeKind::Compute) { // buffers after the images
            s.inputs.insert(s.inputs.end(), nodes[i].storage.begin(), nodes[i].storage.end());
            s.storage = std::uint32_t(nodes[i].storage.size());
        } else if (nodes[i].kind == NodeKind::Raster && !nodes[i].storage.empty()) { // mesh passes: after the textures, before the base
            s.inputs.insert(s.inputs.end() - (nodes[i].hasBase ? 1 : 0), nodes[i].storage.begin(), nodes[i].storage.end());
            s.storage = std::uint32_t(nodes[i].storage.size());
        }
        plan.steps.push_back(std::move(s));
    }
    std::uint32_t images = 0;
    // Slots freed inside a level of a reordered run are reused only from the next level on: reused at once, a step
    // would overwrite what another step of its level still reads, and need a barrier between them after all.
    std::vector<std::uint32_t> heldSlots;
    std::uint32_t heldRun = 0, heldLevel = 0;
    for (std::uint32_t si = 0; si < plan.steps.size(); ++si) {
        Step& s = plan.steps[si];
        if (!heldSlots.empty() && !(runOf[s.node] == heldRun && level[s.node] == heldLevel)) {
            freeSlots.insert(freeSlots.end(), heldSlots.begin(), heldSlots.end());
            heldSlots.clear();
        }
        std::vector<std::uint32_t>& freeing = runOf[s.node] ? heldSlots : freeSlots;
        if (runOf[s.node]) { heldRun = runOf[s.node], heldLevel = level[s.node]; }
        for (std::uint32_t& in : s.inputs) { in = slotOf[in]; }
        const bool produces = s.kind != StepKind::HistoryStore && s.kind != StepKind::Readback && s.kind != StepKind::Present && s.kind != StepKind::Compute;
        if (produces) {
            images += s.kind != StepKind::Texture;
            std::uint32_t slot = kNone;
            // Drawing onto a base image that nobody reads afterwards: draw in place (no copy of the base).
            const FrameNode& sn = nodes[s.node];
            if (options.aliasing && s.kind == StepKind::Raster && sn.hasBase) {
                const std::uint32_t baseNode = sn.inputs.back(), baseSlot = s.inputs.back();
                if (lastReader[baseNode] == si && plan.textureOf[baseSlot].empty() && plan.buffers[baseSlot] == s.desc &&
                    std::count(s.inputs.begin(), s.inputs.end(), baseSlot) == 1) {
                    slot = baseSlot;
                }
            }
            // A history that nothing in this frame stores is read in place (a cached shadow map, a still frame): its
            // slot IS the persistent image - no copy, and never reused for another image.
            const bool historyInPlace = s.kind == StepKind::HistoryLoad &&
                std::none_of(nodes.begin(), nodes.end(), [&](const FrameNode& o) { return o.kind == NodeKind::HistoryStore && o.history == s.history; });
            if (slot == kNone && options.aliasing && s.kind != StepKind::Texture && s.kind != StepKind::Storage && !historyInPlace) { // a texture's slot is the texture itself
                for (std::size_t f = 0; f < freeSlots.size(); ++f) {
                    const ImageDesc& d = plan.buffers[freeSlots[f]];
                    // Same size and format only: GPU backends store an image at its slot's format, and every
                    // reader decodes it with that format (widening a slot to a bigger format changed the bytes
                    // under readers of the narrower image - found by the WebGPU tests, 5 Dec).
                    if (d.width == s.desc.width && d.height == s.desc.height && d.format == s.desc.format) {
                        slot = freeSlots[f];
                        freeSlots.erase(freeSlots.begin() + static_cast<std::ptrdiff_t>(f));
                        break;
                    }
                }
            }
            if (slot == kNone) {
                slot = static_cast<std::uint32_t>(plan.buffers.size());
                plan.buffers.push_back(s.desc);
                plan.textureOf.push_back(s.kind == StepKind::Texture ? s.history : std::string());
                plan.textureFiltered.push_back(s.kind == StepKind::Texture && frame.Nodes()[s.node].textureMode == TextureMode::Filtered);
                plan.storageOf.push_back(s.kind == StepKind::Storage ? s.history : std::string());
                plan.historyOf.push_back(historyInPlace ? s.history : std::string());
            }
            s.output = slot;
            slotOf[s.node] = slot;
        }
        // Free the buffers whose last reader is this step (after choosing the output: never alias own inputs).
        for (const auto& [node, last] : lastReader) {
            if (last == si && slotOf[node] != kNone && options.aliasing && plan.textureOf[slotOf[node]].empty() && plan.storageOf[slotOf[node]].empty() &&
                plan.historyOf[slotOf[node]].empty() &&
                slotOf[node] != s.output) {
                freeing.push_back(slotOf[node]);
            }
        }
        if (produces && !lastReader.contains(s.node) && options.aliasing && s.kind != StepKind::Texture && s.kind != StepKind::Storage &&
            plan.historyOf[s.output].empty()) { freeing.push_back(s.output); }
    }
    for (Step& s : plan.steps) { // range analysis: drop the bounds checks it can prove (storage sizes are part of the shape)
        if ((s.kind == StepKind::Compute || s.kind == StepKind::Kernel) && s.storage > 0 && s.storage <= s.inputs.size()) {
            std::vector<std::uint32_t> words;
            for (std::uint32_t i = 0; i < s.storage; ++i) { words.push_back(plan.buffers[s.inputs[s.inputs.size() - s.storage + i]].width); }
            plan.stats.provenAccesses += ProveStorageAccesses(s.kernel, words, s.desc.width, s.desc.height);
        }
    }
    std::string memoryReport; // the memory checker: races between threads of a step
    for (const Step& s : plan.steps) {
        if ((s.kind == StepKind::Compute || s.kind == StepKind::Kernel || s.kind == StepKind::Raster) && !s.kernel.Nodes().empty()) {
            std::vector<std::uint32_t> words; // (storage sizes: the last `storage` inputs)
            for (std::uint32_t i = 0; i < s.storage && s.storage <= s.inputs.size(); ++i) { words.push_back(plan.buffers[s.inputs[s.inputs.size() - s.storage + i]].width); }
            plan.stats.memoryFindings += CheckStepMemory(s, words, memoryReport, plan.stats.memoryErrors);
        }
    }
    for (Step& s : plan.steps) { // the parameter blocks' uniform slots: per graph, not per frame
        if (!s.kernel.Nodes().empty()) { s.uniformTable = KernelUniformTable(s.kernel), s.uniformTableReady = true; }
    }
    plan.stats.transientImages = images;
    plan.stats.transientBuffers = static_cast<std::uint32_t>(std::count(plan.textureOf.begin(), plan.textureOf.end(), std::string()));

    // ---- plan text and generated Slang
    Line(text, "plan: %zu steps, %u images in %zu buffers", plan.steps.size(), images, plan.buffers.size());
    for (const Step& s : plan.steps) {
        std::string ins;
        for (std::uint32_t in : s.inputs) { ins += (ins.empty() ? "b" : ", b") + std::to_string(in); }
        if (s.kind == StepKind::Compute) {
            ++plan.stats.executedKernels;
            Line(text, "  compute %ux%u <- [%s]  %s  (%zu nodes, %u buffers)", s.desc.width, s.desc.height, ins.c_str(), s.name.c_str(), s.kernel.Nodes().size(), s.storage);
        } else if (s.kind == StepKind::Kernel) {
            ++plan.stats.executedKernels;
            Line(text, "  kernel  b%u <- [%s]  %s  (%zu nodes, cost %u)", s.output, ins.c_str(), s.name.c_str(), s.kernel.Nodes().size(),
                 s.kernel.Cost());
            std::vector<ImageDesc> inDescs;
            for (std::uint32_t in : s.inputs) { inDescs.push_back(plan.buffers[in]); }
            plan.slang.push_back(GenerateSlang(s, inDescs));
        } else if (s.output != kNone) {
            Line(text, "  %-7s b%u <- [%s]  %s", KindName(nodes[s.node].kind), s.output, ins.c_str(), s.name.c_str());
        } else {
            Line(text, "  %-7s [%s]", KindName(nodes[s.node].kind), ins.c_str());
        }
    }
    if (!memoryReport.empty()) { text += "memory check (" + std::to_string(plan.stats.memoryFindings) + " not proven race-free):\n" + memoryReport; }
    return plan;
}

} // namespace macro::gfx

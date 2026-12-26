// SPIR-V emitter for kernel graphs. SPIR-V is a list of 32-bit words: a header, then instructions
// (word 0 = word count << 16 | opcode). A module has fixed sections in a fixed order; we collect each section
// in its own vector and concatenate them at the end. Reference: the SPIR-V 1.3 specification and the
// GLSL.std.450 extended instruction set (opcode numbers below are from those documents).
#include "SpirvEmitter.hpp"
#include "HeapLayout.hpp"
#include <bit>
#include <cstring>
#include <map>
#include <string_view>

namespace macro::gfx {

namespace { bool g_boundsChecks = true, g_matrixF16 = false, g_fragmentInterlock = false; }
void SetFragmentInterlock(bool on) noexcept { g_fragmentInterlock = on; }
void SetCooperativeMatrixF16(bool on) noexcept { g_matrixF16 = on; }
bool CooperativeMatrixF16() noexcept { return g_matrixF16; }
void SetStorageBoundsChecksForBench(bool on) noexcept { g_boundsChecks = on; }
bool StorageBoundsChecks() noexcept { return g_boundsChecks; }

namespace {

// ---- opcodes (SPIR-V 1.3) ------------------------------------------------------------------
enum : std::uint16_t {
    OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16,
    OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
    OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43,
    OpConstantComposite = 44, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpStore = 62,
    OpAccessChain = 65, OpDecorate = 71, OpMemberDecorate = 72, OpVectorShuffle = 79, OpCompositeConstruct = 80,
    OpCompositeExtract = 81, OpConvertFToS = 110, OpConvertSToF = 111, OpConvertUToF = 112, OpFConvert = 115, OpBitcast = 124,
    OpVectorTimesScalar = 142, OpFNegate = 127, OpIAdd = 128, OpFAdd = 129, OpFSub = 131, OpIMul = 132, OpFMul = 133, OpFDiv = 136,
    OpDot = 148, OpLogicalAnd = 167, OpSelect = 169, OpULessThan = 176, OpFOrdLessThan = 184,
    OpFOrdGreaterThan = 186, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250,
    OpReturn = 253, OpKill = 252, OpFwidth = 209, OpUDiv = 134, OpUMod = 137, OpBitwiseAnd = 199, OpShiftRightLogical = 194, OpLogicalOr = 166, OpIEqual = 170,
    OpISub = 130, OpShiftLeftLogical = 196, OpLoopMerge = 246, OpAtomicExchange = 229, OpAtomicCompareExchange = 230,
    OpTypeImage = 25, OpTypeSampler = 26, OpTypeSampledImage = 27, OpTypeArray = 28, OpSampledImage = 86,
    OpImageSampleImplicitLod = 87, OpDPdx = 207, OpDPdy = 208, OpImageSampleExplicitLod = 88, OpImageFetch = 95,
    OpAtomicIAdd = 234, OpAtomicUMin = 237, OpAtomicUMax = 239, OpAtomicAnd = 240, OpAtomicOr = 241, OpAtomicXor = 242, OpBitwiseOr = 197, OpBitwiseXor = 198,
};
// GLSL.std.450
enum : std::uint32_t {
    GlslFAbs = 4, GlslFloor = 8, GlslFract = 10, GlslSin = 13, GlslCos = 14, GlslPow = 26, GlslExp = 27, GlslLog = 28,
    GlslSqrt = 31, GlslAtan2 = 25, GlslFMin = 37, GlslFMax = 40, GlslSClamp = 45, GlslPackUnorm4x8 = 55, GlslPackHalf2x16 = 58,
    GlslUnpackHalf2x16 = 62, GlslUnpackUnorm4x8 = 64,
};
// enums used
enum : std::uint32_t {
    CapShader = 1, AddressingLogical = 0, MemoryGlsl450 = 1, ModelVertex = 0, ModelFragment = 4, ModelGLCompute = 5, ModeLocalSize = 17,
    ModeOriginUpperLeft = 7, DecArrayStride = 6, DecBlock = 2, DecBuiltIn = 11, DecLocation = 30, DecBinding = 33, DecDescriptorSet = 34,
    DecOffset = 35, BuiltInPosition = 0, BuiltInPointSize = 1, BuiltInVertexIndex = 42, BuiltInInstanceIndex = 43, BuiltInFragCoord = 15, BuiltInGlobalInvocationId = 28, ScInput = 1,
    ScOutput = 3, ScFunction = 7, ScUniformConstant = 0, CapSampledImageArrayDynamicIndexing = 29, ImageOperandsLod = 2, ImageOperandsGrad = 4, ScPushConstant = 9, ScStorageBuffer = 12, DecNonWritable = 24,
};

using Words = std::vector<std::uint32_t>;

void Emit(Words& s, std::uint16_t op, std::initializer_list<std::uint32_t> args) {
    s.push_back((std::uint32_t(args.size() + 1) << 16) | op);
    s.insert(s.end(), args.begin(), args.end());
}

void EmitString(Words& s, std::uint16_t op, std::initializer_list<std::uint32_t> before, std::string_view text) {
    Words lit((text.size() + 4) / 4, 0u); // nul-terminated, padded to words
    std::memcpy(lit.data(), text.data(), text.size());
    s.push_back((std::uint32_t(before.size() + lit.size() + 1) << 16) | op);
    s.insert(s.end(), before.begin(), before.end());
    s.insert(s.end(), lit.begin(), lit.end());
}

class Module {
public:
    Words capabilities, extImports, memoryModel, entryPoints, executionModes, debug, annotations, globals, code;
    std::uint32_t bound = 1;

    std::uint32_t Id() { return bound++; }

    /// Types and constants are deduplicated (SPIR-V forbids two identical non-aggregate types).
    std::uint32_t Global(std::uint16_t op, Words operands, bool resultTyped = false) {
        Words key = operands;
        key.insert(key.begin(), op);
        if (auto it = m_cache.find(key); it != m_cache.end()) { return it->second; }
        const std::uint32_t id = Id();
        Words inst;
        if (resultTyped) { // OpConstant*: <type> <id> <values...>
            inst = {operands[0], id};
            inst.insert(inst.end(), operands.begin() + 1, operands.end());
        } else {
            inst = {id};
            inst.insert(inst.end(), operands.begin(), operands.end());
        }
        globals.push_back((std::uint32_t(inst.size() + 1) << 16) | op);
        globals.insert(globals.end(), inst.begin(), inst.end());
        m_cache[key] = id;
        return id;
    }

    /// An instruction in the function body: <type> <result> operands...
    std::uint32_t Inst(std::uint16_t op, std::uint32_t type, std::initializer_list<std::uint32_t> args) {
        const std::uint32_t id = Id();
        code.push_back((std::uint32_t(args.size() + 3) << 16) | op);
        code.push_back(type), code.push_back(id);
        code.insert(code.end(), args.begin(), args.end());
        return id;
    }

    Words Finish() {
        Words out = {0x07230203u, 0x00010300u /* SPIR-V 1.3 */, 0u, bound, 0u};
        for (Words* section : {&capabilities, &extImports, &memoryModel, &entryPoints, &executionModes, &debug, &annotations, &globals, &code}) {
            out.insert(out.end(), section->begin(), section->end());
        }
        return out;
    }

private:
    std::map<Words, std::uint32_t> m_cache;
};

class KernelEmitter {
public:
    KernelEmitter(const KernelGraph& g, std::span<const Format> inputs, Format output, bool fragment = false, std::uint32_t varyings = 0)
        : m_graph(g), m_inputs(inputs), m_output(output), m_fragment(fragment), m_varyingCount(varyings) {}

    /// The vertex stage of an instanced raster: `g` is the vertex program (outputs = position, varyings).
    static KernelEmitter Vertex(const KernelGraph& g, std::uint32_t varyings, bool mesh = false, std::span<const Format> inputs = {}, std::uint32_t storage = 0) {
        KernelEmitter e(g, inputs, Format::RGBA32F, false, varyings); // inputs: the parameter block's offsets (storage reads)
        e.m_storage = storage;
        e.m_vertex = true;
        e.m_mesh = mesh;
        return e;
    }

    KernelSpirv Run() {
        Module& m = m_m;
        m_uniformTable = KernelUniformTable(m_graph); // the parameter block's uniform slots (HeapLayout.hpp)
        Emit(m.capabilities, OpCapability, {CapShader});
        if (g_matrixF16 && m_graph.sharedWords > 0 && !m_vertex && !m_fragment) { // MatMulAcc on matrix units (half inputs, K % 16 == 0)
            for (const Node& n : m_graph.Nodes()) {
                if (n.op == Op::MatMulAcc && n.dy == 1 && n.dx % 16 == 0) { m_coopK = std::max<std::uint32_t>(m_coopK, std::uint32_t(n.dx)); }
                if (n.op == Op::MatMulTile && n.dy == 1 && n.dx % 16 == 0) { m_coopK = std::max<std::uint32_t>(m_coopK, 16u), m_tileCoop = true; }
            }
        }
        if (m_coopK > 0) {
            Emit(m.capabilities, OpCapability, {9 /* Float16 */});
            Emit(m.capabilities, OpCapability, {61 /* GroupNonUniform */});
            Emit(m.capabilities, OpCapability, {6022 /* CooperativeMatrixKHR */});
            EmitString(m.extImports, 10 /* OpExtension */, {}, "SPV_KHR_cooperative_matrix");
            // Shader + CooperativeMatrixKHR requires the Vulkan memory model (spirv-val; the device enables
            // vulkanMemoryModel with the matrix units). No Coherent / Volatile decorations are emitted, and barriers
            // and atomics use Workgroup scope, so nothing else changes.
            Emit(m.capabilities, OpCapability, {5345 /* VulkanMemoryModel */});
            EmitString(m.extImports, 10 /* OpExtension */, {}, "SPV_KHR_vulkan_memory_model");
        }
        for (const Node& n : m_graph.Nodes()) { m_rayQuery = m_rayQuery || n.op == Op::RayQuery, m_subgroup = m_subgroup || n.op == Op::SubgroupAdd; }
        if (m_subgroup) { // subgroup arithmetic (Vulkan 1.1 core; GpuCapabilities::subgroupSize > 0 means the device has it)
            if (m_coopK == 0) { Emit(m.capabilities, OpCapability, {61 /* GroupNonUniform */}); }
            Emit(m.capabilities, OpCapability, {63 /* GroupNonUniformArithmetic */});
        }
        for (const Node& n : m_graph.Nodes()) { m_interlock = m_interlock || (n.op == Op::Interlock && m_fragment && g_fragmentInterlock); }
        if (m_interlock) { // KernelContext::Interlock (VK_EXT_fragment_shader_interlock, pixel-ordered)
            Emit(m.capabilities, OpCapability, {5378 /* FragmentShaderPixelInterlockEXT */});
            EmitString(m.extImports, 10 /* OpExtension */, {}, "SPV_EXT_fragment_shader_interlock");
        }
        if (m_rayQuery) { // hardware ray queries (VK_KHR_ray_query): the acceleration structure comes from a 64-bit address
            Emit(m.capabilities, OpCapability, {4472 /* RayQueryKHR */});
            EmitString(m.extImports, 10 /* OpExtension */, {}, "SPV_KHR_ray_query");
        }
        m_glsl = m.Id();
        EmitString(m.extImports, OpExtInstImport, {m_glsl}, "GLSL.std.450");
        Emit(m.memoryModel, OpMemoryModel, {AddressingLogical, m_coopK > 0 ? 3u /* Vulkan */ : MemoryGlsl450});

        // types
        tVoid = m.Global(OpTypeVoid, {});
        tBool = m.Global(OpTypeBool, {});
        tUint = m.Global(OpTypeInt, {32, 0});
        tInt = m.Global(OpTypeInt, {32, 1});
        tFloat = m.Global(OpTypeFloat, {32});
        tVec2 = m.Global(OpTypeVector, {tFloat, 2});
        tVec3 = m.Global(OpTypeVector, {tFloat, 3});
        tVec4 = m.Global(OpTypeVector, {tFloat, 4});
        tBvec4 = m.Global(OpTypeVector, {tBool, 4});
        tUvec3 = m.Global(OpTypeVector, {tUint, 3});
        tIvec2 = m.Global(OpTypeVector, {tInt, 2});
        tUvec4 = m.Global(OpTypeVector, {tUint, 4});
        tIvec4 = m.Global(OpTypeVector, {tInt, 4});
        // interface: GlobalInvocationId (kernels) or FragCoord + varyings + colour output (raster programs), the
        // heap (runtime array of words), the push-constant root
        std::vector<std::uint32_t> interface;
        if (m_vertex) {
            const std::uint32_t tPtrInInt = m.Global(OpTypePointer, {ScInput, tInt}), tPtrOutVec4 = m.Global(OpTypePointer, {ScOutput, tVec4});
            m_vertexIndex = m.Id(), m_position = m.Id();
            Emit(m.globals, OpVariable, {tPtrInInt, m_vertexIndex, ScInput});
            Emit(m.globals, OpVariable, {tPtrOutVec4, m_position, ScOutput});
            Emit(m.annotations, OpDecorate, {m_vertexIndex, DecBuiltIn, BuiltInVertexIndex});
            Emit(m.annotations, OpDecorate, {m_position, DecBuiltIn, BuiltInPosition});
            Emit(m.annotations, OpDecorate, {m_position, 18u}); // Invariant: a pre-pass and the lit pass compute the same position bit for bit
            interface.push_back(m_vertexIndex), interface.push_back(m_position);
            if (m_points) { // Topology::Points: Vulkan needs the size written (1 pixel)
                m_pointSize = m.Id();
                Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {ScOutput, tFloat}), m_pointSize, ScOutput});
                Emit(m.annotations, OpDecorate, {m_pointSize, DecBuiltIn, BuiltInPointSize});
                interface.push_back(m_pointSize);
            }
            if (m_mesh) { // the draw's record comes from the instance index (firstInstance = draw number)
                m_instanceIndex = m.Id();
                Emit(m.globals, OpVariable, {tPtrInInt, m_instanceIndex, ScInput});
                Emit(m.annotations, OpDecorate, {m_instanceIndex, DecBuiltIn, BuiltInInstanceIndex});
                interface.push_back(m_instanceIndex);
            }
            for (std::uint32_t i = 0; i < m_varyingCount; ++i) {
                const std::uint32_t v = m.Id();
                Emit(m.globals, OpVariable, {tPtrOutVec4, v, ScOutput});
                Emit(m.annotations, OpDecorate, {v, DecLocation, i});
                if (i >= m_flatFrom) { Emit(m.annotations, OpDecorate, {v, 14u /* Flat */}); }
                m_varyingVars.push_back(v), interface.push_back(v);
            }
        } else if (!m_fragment) {
            const std::uint32_t tPtrInUvec3 = m.Global(OpTypePointer, {ScInput, tUvec3});
            m_gid = m.Id();
            Emit(m.globals, OpVariable, {tPtrInUvec3, m_gid, ScInput});
            interface.push_back(m_gid);
            if (m_coopK > 0) { // SubgroupId: the first subgroup of the group drives the matrix units
                m_subgroupId = m.Id();
                Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {ScInput, tUint}), m_subgroupId, ScInput});
                Emit(m.annotations, OpDecorate, {m_subgroupId, DecBuiltIn, 40 /* SubgroupId */});
                interface.push_back(m_subgroupId);
                if (m_tileCoop) { // MatMulTile: tile t belongs to subgroup t % NumSubgroups (32- or 64-wide: either works)
                    m_numSubgroups = m.Id();
                    Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {ScInput, tUint}), m_numSubgroups, ScInput});
                    Emit(m.annotations, OpDecorate, {m_numSubgroups, DecBuiltIn, 38 /* NumSubgroups */});
                    interface.push_back(m_numSubgroups);
                }
            }
        } else {
            const std::uint32_t tPtrInVec4 = m.Global(OpTypePointer, {ScInput, tVec4});
            const std::uint32_t tPtrOutVec4 = m.Global(OpTypePointer, {ScOutput, tVec4});
            m_fragCoord = m.Id();
            Emit(m.globals, OpVariable, {tPtrInVec4, m_fragCoord, ScInput});
            Emit(m.annotations, OpDecorate, {m_fragCoord, DecBuiltIn, BuiltInFragCoord});
            interface.push_back(m_fragCoord);
            for (std::uint32_t i = 0; i < m_varyingCount; ++i) {
                const std::uint32_t v = m.Id();
                Emit(m.globals, OpVariable, {tPtrInVec4, v, ScInput});
                Emit(m.annotations, OpDecorate, {v, DecLocation, i});
                if (i >= m_flatFrom) { Emit(m.annotations, OpDecorate, {v, 14u /* Flat */}); }
                m_varyingVars.push_back(v), interface.push_back(v);
            }
            m_colourOut = m.Id();
            Emit(m.globals, OpVariable, {tPtrOutVec4, m_colourOut, ScOutput});
            Emit(m.annotations, OpDecorate, {m_colourOut, DecLocation, 0});
            interface.push_back(m_colourOut);
        }
        const std::uint32_t tWords = m.Id(); // runtime arrays and Block structs are never deduplicated
        Emit(m.globals, OpTypeRuntimeArray, {tWords, tUint});
        const std::uint32_t tHeap = m.Id();
        Emit(m.globals, OpTypeStruct, {tHeap, tWords});
        const std::uint32_t tPtrHeap = m.Global(OpTypePointer, {ScStorageBuffer, tHeap});
        m_tPtrWord = m.Global(OpTypePointer, {ScStorageBuffer, tUint});
        m_heap = m.Id();
        Emit(m.globals, OpVariable, {tPtrHeap, m_heap, ScStorageBuffer});
        // The same heap seen as uvec4s (aliased binding): float4 accesses at word offsets known to be multiples of 4
        // become one 128-bit load / store instead of four 32-bit ones - half the memory instructions' throughput
        // otherwise (xtx: copies at ~50% of peak bandwidth).
        const std::uint32_t tWords4 = m.Id();
        Emit(m.globals, OpTypeRuntimeArray, {tWords4, tUvec4});
        const std::uint32_t tHeap4 = m.Id();
        Emit(m.globals, OpTypeStruct, {tHeap4, tWords4});
        m_tPtrWord4 = m.Global(OpTypePointer, {ScStorageBuffer, tUvec4});
        m_heap4 = m.Id();
        Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {ScStorageBuffer, tHeap4}), m_heap4, ScStorageBuffer});
        Emit(m.annotations, OpDecorate, {tWords4, DecArrayStride, 16});
        Emit(m.annotations, OpMemberDecorate, {tHeap4, 0, DecOffset, 0});
        if (m_vertex || (m_fragment && !(m_graph.OpKinds() & 4u))) { Emit(m.annotations, OpMemberDecorate, {tHeap4, 0, DecNonWritable}); } // (fragment stores: writable)
        Emit(m.annotations, OpDecorate, {tHeap4, DecBlock});
        Emit(m.annotations, OpDecorate, {m_heap4, DecDescriptorSet, 0});
        Emit(m.annotations, OpDecorate, {m_heap4, DecBinding, 0});
        if (m_graph.sharedWords > 0 && !m_vertex && !m_fragment) { // workgroup memory (+1 word: the sink out-of-range accesses use)
            const std::uint32_t tShared = m.Global(OpTypeArray, {tUint, U(m_graph.sharedWords + 1)});
            m_tPtrShared = m.Global(OpTypePointer, {kScWorkgroup, tUint});
            m_shared = m.Id();
            Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {kScWorkgroup, tShared}), m_shared, kScWorkgroup});
        }
        if (m_coopK > 0) { // matrix staging: A and B as halves (16 K + K 16), C as floats (256)
            m_tHalf = m.Global(OpTypeFloat, {16});
            m_tPtrHalfW = m.Global(OpTypePointer, {kScWorkgroup, m_tHalf});
            m_tPtrFloatW = m.Global(OpTypePointer, {kScWorkgroup, tFloat});
            m_halfStage = m.Id(), m_floatStage = m.Id();
            Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {kScWorkgroup, m.Global(OpTypeArray, {m_tHalf, U(32 * m_coopK)})}), m_halfStage, kScWorkgroup});
            Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {kScWorkgroup, m.Global(OpTypeArray, {tFloat, U(256)})}), m_floatStage, kScWorkgroup});
            auto matrix = [&](std::uint32_t component, std::uint32_t use) { return m.Global(4456 /* OpTypeCooperativeMatrixKHR */, {component, U(3), U(16), U(16), U(use)}); };
            m_tMatA = matrix(m_tHalf, 0), m_tMatB = matrix(m_tHalf, 1), m_tMatC = matrix(tFloat, 2);
            if (m_tileCoop) { // MatMulTile's A and B blocks as halves: every distinct block of the kernel has its place
                std::uint32_t halves = 0;
                for (const Node& n : m_graph.Nodes()) {
                    if (n.op != Op::MatMulTile || n.dy != 1 || n.dx % 16 != 0) { continue; }
                    for (std::uint32_t side = 0; side < 2; ++side) {
                        const std::uint32_t off = std::bit_cast<std::uint32_t>(n.value[side]), words = 16u * std::uint32_t(n.dx);
                        bool seen = false;
                        for (const TileBlock& b : m_tileBlocks) { seen = seen || (b.offset == off && b.words == words); }
                        if (!seen) { m_tileBlocks.push_back({off, words, halves}), halves += words; }
                    }
                }
                m_tileHalf = m.Id();
                Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {kScWorkgroup, m.Global(OpTypeArray, {m_tHalf, U(std::max(halves, 1u))})}), m_tileHalf, kScWorkgroup});
            }
        }
        const std::uint32_t tRoot = m.Id();
        Emit(m.globals, OpTypeStruct, {tRoot, tUint});
        const std::uint32_t tPtrRoot = m.Global(OpTypePointer, {ScPushConstant, tRoot});
        const std::uint32_t tPtrPcUint = m.Global(OpTypePointer, {ScPushConstant, tUint});
        const std::uint32_t root = m.Id();
        Emit(m.globals, OpVariable, {tPtrRoot, root, ScPushConstant});

        if (m_native) { // native textures: set 1 = a texture array + one sampler (VulkanBackend.cpp)
            Emit(m.capabilities, OpCapability, {CapSampledImageArrayDynamicIndexing});
            m_tImage = m.Global(OpTypeImage, {tFloat, 1 /* 2D */, 0, 0, 0, 1 /* sampled */, 0 /* unknown format */});
            m_tSampledImage = m.Global(OpTypeSampledImage, {m_tImage});
            const std::uint32_t tSampler = m.Global(OpTypeSampler, {});
            const std::uint32_t tArray = m.Global(OpTypeArray, {m_tImage, U(kNativeTextureSlots)});
            m_tPtrImage = m.Global(OpTypePointer, {ScUniformConstant, m_tImage});
            m_textures = m.Id(), m_sampler = m.Id();
            Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {ScUniformConstant, tArray}), m_textures, ScUniformConstant});
            Emit(m.globals, OpVariable, {m.Global(OpTypePointer, {ScUniformConstant, tSampler}), m_sampler, ScUniformConstant});
            m_tSampler = tSampler;
            Emit(m.annotations, OpDecorate, {m_textures, DecDescriptorSet, 1});
            Emit(m.annotations, OpDecorate, {m_textures, DecBinding, 0});
            Emit(m.annotations, OpDecorate, {m_sampler, DecDescriptorSet, 1});
            Emit(m.annotations, OpDecorate, {m_sampler, DecBinding, 1});
        }
        if (!m_fragment && !m_vertex) { Emit(m.annotations, OpDecorate, {m_gid, DecBuiltIn, BuiltInGlobalInvocationId}); }
        Emit(m.annotations, OpDecorate, {tWords, DecArrayStride, 4});
        Emit(m.annotations, OpMemberDecorate, {tHeap, 0, DecOffset, 0});
        // Raster stages only read the heap (writes there need the fragmentStoresAndAtomics feature).
        if (m_vertex || (m_fragment && !(m_graph.OpKinds() & 4u))) { Emit(m.annotations, OpMemberDecorate, {tHeap, 0, DecNonWritable}); }
        Emit(m.annotations, OpDecorate, {tHeap, DecBlock});
        Emit(m.annotations, OpDecorate, {m_heap, DecDescriptorSet, 0});
        Emit(m.annotations, OpDecorate, {m_heap, DecBinding, 0});
        Emit(m.annotations, OpMemberDecorate, {tRoot, 0, DecOffset, 0});
        Emit(m.annotations, OpDecorate, {tRoot, DecBlock});

        // void main()
        const std::uint32_t tFn = m.Global(OpTypeFunction, {tVoid});
        const std::uint32_t main = m.Id();
        EmitString(m.entryPoints, OpEntryPoint, {m_vertex ? ModelVertex : m_fragment ? ModelFragment : ModelGLCompute, main}, "main");
        for (std::uint32_t v : interface) { // interface list after the name (SPIR-V 1.3: Input/Output variables only)
            m.entryPoints.push_back(v);
            m.entryPoints[0] += 1u << 16; // ...so the instruction is one word longer each time
        }
        if (m_vertex) {
            // no execution mode
        } else if (m_fragment) {
            Emit(m.executionModes, OpExecutionMode, {main, ModeOriginUpperLeft});
            // a fragment program with stores / atomics: depth tested before it runs (else hidden fragments would write too)
            if (m_fragment && (m_graph.OpKinds() & 4u)) { Emit(m.executionModes, OpExecutionMode, {main, 9u /* EarlyFragmentTests */}); }
            if (m_interlock) { Emit(m.executionModes, OpExecutionMode, {main, 5366u /* PixelInterlockOrderedEXT */}); }
        } else {
            // Shared memory: groups of 64 threads along x, as the software backend's lanes. Compute steps reading no
            // native (tiled) texture too: a wave then covers 64 consecutive threads - one contiguous run of a linear
            // buffer or image row - instead of 8 short runs 8 rows apart (DRAM pages, xtx bandwidth).
            if (LinearGroups(m_graph.sharedWords, m_compute, m_native)) {
                Emit(m.executionModes, OpExecutionMode, {main, ModeLocalSize, 64, 1, 1});
            } else {
                Emit(m.executionModes, OpExecutionMode, {main, ModeLocalSize, kKernelGroupSize, kKernelGroupSize, 1});
            }
        }
        EmitString(m.debug, OpName, {main}, "main");

        Emit(m.code, OpFunction, {tVoid, main, 0, tFn});
        const std::uint32_t entry = m.Id(), body = m.Id(), end = m.Id();
        Emit(m.code, OpLabel, {entry});
        // loops (KernelContext::Loop): an acc and a counter variable each (function variables come first)
        m_loops = AnalyseLoops(m_graph);
        m_accVar.assign(m_graph.Nodes().size(), 0), m_counterVar.assign(m_graph.Nodes().size(), 0);
        if (m_loops.loops) {
            const std::uint32_t tPtrFnVec4 = m.Global(OpTypePointer, {ScFunction, tVec4}), tPtrFnUint = m.Global(OpTypePointer, {ScFunction, tUint});
            for (std::uint32_t i = 0; i < m_graph.Nodes().size(); ++i) {
                if (m_graph.Nodes()[i].op == Op::LoopCarry) { // more carried values: one variable each
                    m_accVar[i] = m.Id();
                    Emit(m.code, OpVariable, {tPtrFnVec4, m_accVar[i], ScFunction});
                    continue;
                }
                if (m_graph.Nodes()[i].op != Op::LoopStart) { continue; }
                m_accVar[i] = m.Id(), m_counterVar[i] = m.Id();
                Emit(m.code, OpVariable, {tPtrFnVec4, m_accVar[i], ScFunction});
                Emit(m.code, OpVariable, {tPtrFnUint, m_counterVar[i], ScFunction});
            }
        }

        if (m_tileCoop) { TileAnalysis(); }

        if (m_rayQuery) { // one ray query object, reinitialised by every trace
            m_tRayQuery = m.Global(4472 /* OpTypeRayQueryKHR */, {});
            m_tAccel = m.Global(5341 /* OpTypeAccelerationStructureKHR */, {});
            m_rayQueryVar = m.Id();
            Emit(m.code, OpVariable, {m.Global(OpTypePointer, {ScFunction, m_tRayQuery}), m_rayQueryVar, ScFunction});
        }

        // parameters
        const std::uint32_t c0 = U(0);
        m_root = m.Inst(OpLoad, tUint, {m.Inst(OpAccessChain, tPtrPcUint, {root, c0})});
        m_outOffset = Param(0), m_outW = Param(1), m_outH = Param(2);
        for (std::size_t i = 0; i < m_inputs.size(); ++i) {
            const auto b = 4u + 4u * std::uint32_t(i);
            m_inOffset.push_back(Param(b)), m_inW.push_back(Param(b + 1)), m_inH.push_back(Param(b + 2));
        }
        m_uniformBase = 4u + 4u * std::uint32_t(m_inputs.size());
        if (m_vertex && m_mesh) {
            // Mesh pass: the draw's record at P(0) + instance * (P(3) & 0xffff) words; the vertex's attributes at
            // vertex * (P(3) >> 16) (absolute: the layout aligns the vertices so that firstVertex points at them).
            const std::uint32_t vi = m.Inst(OpBitcast, tUint, {m.Inst(OpLoad, tInt, {m_vertexIndex})});
            const std::uint32_t ii = m.Inst(OpBitcast, tUint, {m.Inst(OpLoad, tInt, {m_instanceIndex})});
            const std::uint32_t strides = Param(3);
            // instance index = draw << 16 | copy (MeshDraw::instances): the draw picks the record, the copy is InstanceIndex()
            const std::uint32_t draw = m.Inst(OpShiftRightLogical, tUint, {ii, U(16)});
            m_instanceIdF = m.Inst(OpConvertUToF, tFloat, {m.Inst(OpBitwiseAnd, tUint, {ii, U(0xffff)})});
            m_record = m.Inst(OpIAdd, tUint, {m_outOffset, m.Inst(OpIMul, tUint, {draw, m.Inst(OpBitwiseAnd, tUint, {strides, U(0xffff)})})});
            m_attributes = m.Inst(OpIMul, tUint, {vi, m.Inst(OpShiftRightLogical, tUint, {strides, U(16)})});
            m_cornerX = m_cornerY = F(0.0f);
            Emit(m.code, OpBranch, {body});
            Emit(m.code, OpLabel, {body});
        } else if (m_vertex) {
            // Quad = vertex / 6, corner = vertex % 6: (-1,-1) (1,-1) (1,1) / (-1,-1) (1,1) (-1,1). The instance record
            // starts at P(0) + quad * P(3) words.
            const std::uint32_t vi = m.Inst(OpBitcast, tUint, {m.Inst(OpLoad, tInt, {m_vertexIndex})});
            const std::uint32_t quad = m.Inst(OpUDiv, tUint, {vi, U(6)}), corner = m.Inst(OpUMod, tUint, {vi, U(6)});
            m_record = m.Inst(OpIAdd, tUint, {m_outOffset, m.Inst(OpIMul, tUint, {quad, Param(3)})});
            auto is = [&](std::uint32_t k) { return m.Inst(OpIEqual, tBool, {corner, U(k)}); };
            auto any3 = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
                return m.Inst(OpLogicalOr, tBool, {m.Inst(OpLogicalOr, tBool, {is(a), is(b)}), is(c)});
            };
            m_cornerX = m.Inst(OpSelect, tFloat, {any3(1, 2, 4), F(1.0f), F(-1.0f)});
            m_cornerY = m.Inst(OpSelect, tFloat, {any3(2, 4, 5), F(1.0f), F(-1.0f)});
            Emit(m.code, OpBranch, {body});
            Emit(m.code, OpLabel, {body});
        } else if (m_fragment) { // the pixel = FragCoord (origin upper left = image row 0, centres at .5)
            const std::uint32_t fc = m.Inst(OpLoad, tVec4, {m_fragCoord});
            m_fx = X(fc, 0), m_fy = X(fc, 1);
            m_gx = m.Inst(OpBitcast, tUint, {m.Inst(OpConvertFToS, tInt, {m_fx})});
            m_gy = m.Inst(OpBitcast, tUint, {m.Inst(OpConvertFToS, tInt, {m_fy})});
            for (std::uint32_t v : m_varyingVars) { m_varyingValues.push_back(m.Inst(OpLoad, tVec4, {v})); }
            Emit(m.code, OpBranch, {body}); // straight-line code: derivatives need every pixel of the quad
            Emit(m.code, OpLabel, {body});
        } else {
            const std::uint32_t gid = m.Inst(OpLoad, tUvec3, {m_gid});
            m_gx = m.Inst(OpCompositeExtract, tUint, {gid, 0});
            m_gy = m.Inst(OpCompositeExtract, tUint, {gid, 1});
            const std::uint32_t inside = m.Inst(OpLogicalAnd, tBool, {m.Inst(OpULessThan, tBool, {m_gx, m_outW}), m.Inst(OpULessThan, tBool, {m_gy, m_outH})});
            Emit(m.code, OpSelectionMerge, {end, 0});
            Emit(m.code, OpBranchConditional, {inside, body, end});
            Emit(m.code, OpLabel, {body});
        }

        // the graph (live nodes only; operands always come first)
        const auto& nodes = m_graph.Nodes();
        std::vector<bool> live(nodes.size(), false);
        if (m_vertex) {
            for (std::uint32_t o : m_graph.outputs) { live[o] = true; }
        } else {
            live[m_graph.root] = true;
        }
        for (std::size_t i = nodes.size(); i-- > 0;) {
            if (!live[i]) { continue; }
            for (std::uint32_t o : {nodes[i].a, nodes[i].b, nodes[i].c, nodes[i].d, nodes[i].base}) {
                if (o != kNone) { live[o] = true; }
            }
        }
        m_values.assign(nodes.size(), 0);
        if (m_tileCoop) { // a matrix-held tile read as a float4 by anything but its own chain: converted where it is made
            m_needFloat.assign(nodes.size(), false);
            for (std::uint32_t u = 0; u < nodes.size(); ++u) {
                if (!live[u]) { continue; }
                const Node& un = nodes[u];
                for (std::uint32_t o : {un.a, un.b, un.c, un.d, un.base}) {
                    if (o == kNone || !m_inM[o]) { continue; }
                    const bool chain = (un.op == Op::MatMulTile && m_inM[u] && un.a == o) || (un.op == Op::LoopCarryNext && un.b == o && m_inM[un.a]) ||
                                       (un.op == Op::LoopCarryNext && un.a == o) || (un.op == Op::LoopCarryResult && un.a == o);
                    if (!chain && nodes[o].op == Op::MatMulTile) { m_needFloat[o] = true; }
                }
            }
        }
        // Loops: acc = init; counter = 0; header: loop merge; if counter < count { body; acc = next; continue:
        // counter++; back to header } merge: result = acc.
        struct Blocks { std::uint32_t header, cont, merge; };
        std::vector<Blocks> blocks(nodes.size());
        for (const EmitStep& st : EmissionOrder(m_graph, live, m_loops)) {
            const std::uint32_t s = st.id;
            if (st.kind == EmitStep::Open) {
                const Node& start = nodes[s];
                Blocks& b = blocks[s];
                b.header = m.Id(), b.cont = m.Id(), b.merge = m.Id();
                const std::uint32_t check = m.Id(), body = m.Id();
                if (m_shared && m_sharedPending) { Barrier(); } // (before the loop, once - not inside it every iteration)
                m_tileConverted = false;
                if (m_stageRead) { Barrier(), m_stageRead = false; }
                Emit(m.code, OpStore, {m_accVar[s], m_values[start.a]});
                for (std::uint32_t c = s + 1; c < nodes.size(); ++c) { // the other carried values start as their inits
                    if (nodes[c].op == Op::LoopCarry && nodes[c].a == s && live[c]) {
                        if (m_tileCoop && m_inM[c]) { ToMatrix(nodes[c].b, m_matVar[c], m_tileOwner[c]); }
                        else { Emit(m.code, OpStore, {m_accVar[c], m_values[nodes[c].b]}); }
                    }
                }
                Emit(m.code, OpStore, {m_counterVar[s], U(0)});
                Emit(m.code, OpBranch, {b.header});
                Emit(m.code, OpLabel, {b.header});
                Emit(m.code, OpLoopMerge, {b.merge, b.cont, 0});
                Emit(m.code, OpBranch, {check});
                Emit(m.code, OpLabel, {check});
                const std::uint32_t more = m.Inst(OpULessThan, tBool, {m.Inst(OpLoad, tUint, {m_counterVar[s]}), U(std::uint32_t(start.dx))});
                Emit(m.code, OpBranchConditional, {more, body, b.merge});
                Emit(m.code, OpLabel, {body});
                if (m_shared && nodes[m_loops.end[s]].d == kNone && LoopWritesShared(m_graph, m_loops, s)) { Barrier(); } // (each iteration: the last one's writes)
            } else if (st.kind == EmitStep::Close) {
                const Blocks& b = blocks[s];
                const Node& end = nodes[m_loops.end[s]];
                if (m_shared && end.d == kNone && m_sharedPending && LoopWritesShared(m_graph, m_loops, s)) { Barrier(); }
                m_tileConverted = false;
                if (m_stageRead) { Barrier(), m_stageRead = false; } // (the next iteration may write the staging area)
                Emit(m.code, OpStore, {m_accVar[s], m_values[end.b]});
                if (end.d != kNone) { // LoopWhile: break to the merge block where keep-going <= 0
                    const std::uint32_t keep = m.Inst(OpFOrdGreaterThan, tBool, {X(m_values[end.d], 0), F(0.0f)});
                    Emit(m.code, OpBranchConditional, {keep, b.cont, b.merge});
                } else {
                    Emit(m.code, OpBranch, {b.cont});
                }
                Emit(m.code, OpLabel, {b.cont});
                Emit(m.code, OpStore, {m_counterVar[s], m.Inst(OpIAdd, tUint, {m.Inst(OpLoad, tUint, {m_counterVar[s]}), U(1)})});
                Emit(m.code, OpBranch, {b.header});
                Emit(m.code, OpLabel, {b.merge});
            } else {
                m_values[s] = Node_(nodes[s]);
            }
        }
        if (m_vertex && m_mesh) { // already clip space (depth 0..1, as Vulkan)
            Emit(m.code, OpStore, {m_position, m_values[m_graph.outputs.at(0)]});
            if (m_pointSize) { Emit(m.code, OpStore, {m_pointSize, F(1.0f)}); }
            for (std::uint32_t i = 0; i < m_varyingCount && i + 1 < m_graph.outputs.size(); ++i) {
                Emit(m.code, OpStore, {m_varyingVars[i], m_values[m_graph.outputs[i + 1]]});
            }
        } else if (m_vertex) {
            // Target pixels to clip space, as the pulling vertex stage does (Vulkan's clip y points down).
            const std::uint32_t pos = m_values[m_graph.outputs.at(0)];
            const std::uint32_t w = m.Inst(OpConvertUToF, tFloat, {m_outW}), h = m.Inst(OpConvertUToF, tFloat, {m_outH});
            const std::uint32_t nx = m.Inst(OpFSub, tFloat, {m.Inst(OpFMul, tFloat, {m.Inst(OpFDiv, tFloat, {X(pos, 0), w}), F(2.0f)}), F(1.0f)});
            const std::uint32_t ny = m.Inst(OpFSub, tFloat, {m.Inst(OpFMul, tFloat, {m.Inst(OpFDiv, tFloat, {X(pos, 1), h}), F(2.0f)}), F(1.0f)});
            Emit(m.code, OpStore, {m_position, m.Inst(OpCompositeConstruct, tVec4, {nx, ny, F(0.0f), F(1.0f)})});
            for (std::uint32_t i = 0; i < m_varyingCount && i + 1 < m_graph.outputs.size(); ++i) {
                Emit(m.code, OpStore, {m_varyingVars[i], m_values[m_graph.outputs[i + 1]]});
            }
        } else if (m_fragment) {
            for (std::uint32_t c : m_clips) { // if (c.x < 0) discard
                const std::uint32_t kill = m.Id(), keep = m.Id();
                const std::uint32_t below = m.Inst(OpFOrdLessThan, tBool, {X(c, 0), F(0.0f)});
                Emit(m.code, OpSelectionMerge, {keep, 0});
                Emit(m.code, OpBranchConditional, {below, kill, keep});
                Emit(m.code, OpLabel, {kill});
                Emit(m.code, OpKill, {});
                Emit(m.code, OpLabel, {keep});
            }
            Emit(m.code, OpStore, {m_colourOut, m_values[m_graph.root]});
        } else {
            if (!m_compute) { Store(m_values[m_graph.root]); } // compute steps: effects only
        }
        Emit(m.code, OpBranch, {end});
        Emit(m.code, OpLabel, {end});
        Emit(m.code, OpReturn, {});
        Emit(m.code, OpFunctionEnd, {});
        return {m.Finish(), m_uniformTable};
    }

private:
    // ---- small helpers ----
    std::uint32_t U(std::uint32_t v) { return m_m.Global(OpConstant, {tUint, v}, true); }
    bool m_subgroup = false; ///< the graph uses subgroup arithmetic
    bool m_interlock = false; ///< a fragment program with KernelContext::Interlock, on a device with the extension
    std::uint32_t I(std::int32_t v) { return m_m.Global(OpConstant, {tInt, std::bit_cast<std::uint32_t>(v)}, true); }
    std::uint32_t F(float v) { return m_m.Global(OpConstant, {tFloat, std::bit_cast<std::uint32_t>(v)}, true); }
    std::uint32_t F4(float x, float y, float z, float w) { return m_m.Global(OpConstantComposite, {tVec4, F(x), F(y), F(z), F(w)}, true); }
    /// Operand of an integer op as uvec4: constants as uint constants (their bits may be denormal floats, which a
    /// driver may flush), everything else bit-cast.
    std::uint32_t UV4(const std::vector<Node>& nodes, std::uint32_t id) {
        const Node& c = nodes[id];
        if (c.op == Op::Const) {
            return m_m.Global(OpConstantComposite, {tUvec4, U(std::bit_cast<std::uint32_t>(c.value[0])), U(std::bit_cast<std::uint32_t>(c.value[1])),
                                                    U(std::bit_cast<std::uint32_t>(c.value[2])), U(std::bit_cast<std::uint32_t>(c.value[3]))}, true);
        }
        return m_m.Inst(OpBitcast, tUvec4, {m_values[id]});
    }
    std::uint32_t Splat(std::uint32_t s) { return m_m.Inst(OpCompositeConstruct, tVec4, {s, s, s, s}); }
    std::uint32_t Ext(std::uint32_t type, std::uint32_t fn, std::initializer_list<std::uint32_t> args) {
        const std::uint32_t id = m_m.Id();
        m_m.code.push_back((std::uint32_t(args.size() + 5) << 16) | OpExtInst);
        m_m.code.insert(m_m.code.end(), {type, id, m_glsl, fn});
        m_m.code.insert(m_m.code.end(), args.begin(), args.end());
        return id;
    }
    std::uint32_t X(std::uint32_t v, std::uint32_t k) { return m_m.Inst(OpCompositeExtract, tFloat, {v, k}); }
    /// f32 -> f16 bits (as a uint), round to nearest even, IEEE inf / NaN (lib/Dtypes.cpp EncodeHalfExact in SPIR-V).
    std::uint32_t HalfRne(std::uint32_t f) {
        Module& m = m_m;
        const std::uint32_t bits = m.Inst(OpBitcast, tUint, {f});
        const std::uint32_t a = m.Inst(199 /* OpBitwiseAnd */, tUint, {bits, U(0x7FFFFFFFu)});
        const std::uint32_t sign = m.Inst(199, tUint, {m.Inst(194 /* OpShiftRightLogical */, tUint, {bits, U(16)}), U(0x8000u)});
        const std::uint32_t r = m.Inst(128 /* OpIAdd */, tUint, {m.Inst(128, tUint, {a, U(0xFFFu)}), m.Inst(199, tUint, {m.Inst(194, tUint, {a, U(13)}), U(1)})});
        const std::uint32_t normal = m.Inst(194, tUint, {m.Inst(130 /* OpISub */, tUint, {r, U(0x38000000u)}), U(13)});
        const std::uint32_t sub = m.Inst(109 /* OpConvertFToU */, tUint, {Ext(tFloat, 2 /* RoundEven */, {m.Inst(133 /* OpFMul */, tFloat, {Ext(tFloat, GlslFAbs, {f}), F(16777216.0f)})})});
        auto below = [&](std::uint32_t x, std::uint32_t c) { return m.Inst(176 /* OpULessThan */, tBool, {x, U(c)}); };
        std::uint32_t h = m.Inst(OpSelect, tUint, {below(a, 0x38800000u), sub, normal});
        h = m.Inst(OpSelect, tUint, {below(a, 0x477FF000u), h, U(0x7C00u)});
        h = m.Inst(OpSelect, tUint, {below(a, 0x7F800001u), h, U(0x7E00u)});
        return m.Inst(197, tUint, {sign, h});
    }
    /// Op::RayQuery: trace one ray with SPV_KHR_ray_query. Geometry is opaque (the Opaque flag), so one Proceed runs
    /// the whole traversal and commits the closest hit (or the first, with TerminateOnFirstHit).
    std::uint32_t RayQuery(const Node& n) {
        Module& m = m_m;
        auto v = [&](std::uint32_t id) { return m_values[id]; };
        const std::uint32_t handle = v(n.c);
        const std::uint32_t tUvec2 = m.Global(OpTypeVector, {tUint, 2});
        const std::uint32_t address = m.Inst(OpCompositeConstruct, tUvec2, {m.Inst(OpBitcast, tUint, {X(handle, 0)}), m.Inst(OpBitcast, tUint, {X(handle, 1)})});
        const std::uint32_t accel = m.Inst(4447 /* OpConvertUToAccelerationStructureKHR */, m_tAccel, {address});
        const std::uint32_t origin = m.Inst(OpVectorShuffle, tVec3, {v(n.a), v(n.a), 0, 1, 2});
        const std::uint32_t direction = m.Inst(OpVectorShuffle, tVec3, {v(n.b), v(n.b), 0, 1, 2});
        const std::uint32_t flags = U(0x1u /* Opaque */ | (n.dx == 1 ? 0x4u /* TerminateOnFirstHit */ : 0u));
        Emit(m.code, 4473 /* OpRayQueryInitializeKHR */, {m_rayQueryVar, accel, flags, U(0xFF), origin, F(n.value[1]), direction, F(n.value[0])});
        m.Inst(4477 /* OpRayQueryProceedKHR */, tBool, {m_rayQueryVar});
        const std::uint32_t committed = U(1);
        const std::uint32_t type = m.Inst(4479 /* OpRayQueryGetIntersectionTypeKHR */, tUint, {m_rayQueryVar, committed});
        const std::uint32_t hit = m.Inst(OpIEqual, tBool, {type, U(1) /* triangle */});
        const std::uint32_t t = m.Inst(6018 /* OpRayQueryGetIntersectionTKHR */, tFloat, {m_rayQueryVar, committed});
        const std::uint32_t prim = m.Inst(6023 /* OpRayQueryGetIntersectionPrimitiveIndexKHR */, tInt, {m_rayQueryVar, committed});
        const std::uint32_t bary = m.Inst(6024 /* OpRayQueryGetIntersectionBarycentricsKHR */, tVec2, {m_rayQueryVar, committed});
        const std::uint32_t u = m.Inst(OpCompositeExtract, tFloat, {bary, 0}), w = m.Inst(OpCompositeExtract, tFloat, {bary, 1});
        return m.Inst(OpCompositeConstruct, tVec4, {m.Inst(OpSelect, tFloat, {hit, t, F(n.value[0])}),
                                                    m.Inst(OpSelect, tFloat, {hit, m.Inst(OpConvertSToF, tFloat, {prim}), F(-1.0f)}),
                                                    m.Inst(OpSelect, tFloat, {hit, u, F(0.0f)}), m.Inst(OpSelect, tFloat, {hit, w, F(0.0f)})});
    }
    std::uint32_t LoadWord(std::uint32_t index) { // heap[index] as uint
        return m_m.Inst(OpLoad, tUint, {m_m.Inst(OpAccessChain, m_tPtrWord, {m_heap, U(0), index})});
    }
    void StoreWord(std::uint32_t index, std::uint32_t value) {
        Emit(m_m.code, OpStore, {m_m.Inst(OpAccessChain, m_tPtrWord, {m_heap, U(0), index}), value});
    }
    /// heap[index .. index + 3] as one uvec4 (index a multiple of 4).
    std::uint32_t LoadWord4(std::uint32_t index) {
        const std::uint32_t q = m_m.Inst(OpShiftRightLogical, tUint, {index, U(2)});
        return m_m.Inst(OpLoad, tUvec4, {m_m.Inst(OpAccessChain, m_tPtrWord4, {m_heap4, U(0), q})});
    }
    void StoreWord4(std::uint32_t index, std::uint32_t value) {
        const std::uint32_t q = m_m.Inst(OpShiftRightLogical, tUint, {index, U(2)});
        Emit(m_m.code, OpStore, {m_m.Inst(OpAccessChain, m_tPtrWord4, {m_heap4, U(0), q}), value});
    }
    /// Lane `lane` of node `id` (integer bits) is provably a multiple of 4 (word indices built as i * 4 + c).
    bool Aligned4(std::uint32_t id, int lane = 0, int depth = 0) const {
        if (id == kNone || depth > 24) { return false; }
        const Node& n = m_graph.Nodes()[id];
        auto constBits = [&](std::uint32_t c, int l, std::uint32_t& out) {
            if (c == kNone || m_graph.Nodes()[c].op != Op::Const) { return false; }
            out = std::bit_cast<std::uint32_t>(m_graph.Nodes()[c].value[std::size_t(l)]);
            return true;
        };
        std::uint32_t k = 0;
        switch (n.op) {
            case Op::Const: return (std::bit_cast<std::uint32_t>(n.value[std::size_t(lane)]) & 3u) == 0;
            case Op::Swizzle: return Aligned4(n.a, n.swz[std::size_t(lane)], depth + 1);
            case Op::IMul: return Aligned4(n.a, lane, depth + 1) || Aligned4(n.b, lane, depth + 1);
            case Op::IAdd: case Op::ISub: return Aligned4(n.a, lane, depth + 1) && Aligned4(n.b, lane, depth + 1);
            case Op::IShl: return (constBits(n.b, lane, k) && (k & 31u) >= 2) || Aligned4(n.a, lane, depth + 1);
            case Op::IAnd: return (constBits(n.b, lane, k) && (k & 3u) == 0) || Aligned4(n.a, lane, depth + 1) || Aligned4(n.b, lane, depth + 1);
            default: return false;
        }
    }
    std::uint32_t Param(std::uint32_t k) { return LoadWord(m_m.Inst(OpIAdd, tUint, {m_root, U(k)})); }
    std::uint32_t AsInt(std::uint32_t u) { return m_m.Inst(OpBitcast, tInt, {u}); }
    std::uint32_t AsFloat(std::uint32_t u) { return m_m.Inst(OpBitcast, tFloat, {u}); }

    /// Texel (x, y) of input i (ints, already clamped) decoded to vec4.
    bool Native(std::uint32_t i) const { return i < 32 && ((m_native >> i) & 1u) != 0; }
    std::uint32_t NativeImage(std::uint32_t i) {
        Module& m = m_m;
        return m.Inst(OpLoad, m_tImage, {m.Inst(OpAccessChain, m_tPtrImage, {m_textures, m_inOffset[i]})});
    }

    std::uint32_t Texel(std::uint32_t i, std::uint32_t x, std::uint32_t y) {
        Module& m = m_m;
        if (Native(i)) { // the texel, decoded by the hardware (sRGB views: to linear)
            const std::uint32_t xy = m.Inst(OpCompositeConstruct, tIvec2, {x, y});
            const std::uint32_t image = NativeImage(i), lod = I(0); // (operands first: they emit code too)
            return m.Inst(OpImageFetch, tVec4, {image, xy, ImageOperandsLod, lod});
        }
        const std::uint32_t pixel = m.Inst(OpBitcast, tUint, {m.Inst(OpIAdd, tInt, {m.Inst(OpIMul, tInt, {y, AsInt(m_inW[i])}), x})});
        const Format f = m_inputs[i];
        const std::uint32_t first = m.Inst(OpIAdd, tUint, {m_inOffset[i], m.Inst(OpIMul, tUint, {pixel, U(WordsPerPixel(f))})});
        if (f == Format::RGBA8) { return Ext(tVec4, GlslUnpackUnorm4x8, {LoadWord(first)}); }
        if (f == Format::SRGBA8) { // sRGB -> linear per colour channel (the same formula as the CPU tables)
            const std::uint32_t c = Ext(tVec4, GlslUnpackUnorm4x8, {LoadWord(first)});
            std::uint32_t ch[4];
            for (std::uint32_t k = 0; k < 4; ++k) { ch[k] = m.Inst(OpCompositeExtract, tFloat, {c, k}); }
            for (std::uint32_t k = 0; k < 3; ++k) {
                const std::uint32_t low = m.Inst(OpFDiv, tFloat, {ch[k], F(12.92f)});
                const std::uint32_t high = Ext(tFloat, GlslPow, {m.Inst(OpFDiv, tFloat, {m.Inst(OpFAdd, tFloat, {ch[k], F(0.055f)}), F(1.055f)}), F(2.4f)});
                ch[k] = m.Inst(OpSelect, tFloat, {m.Inst(OpFOrdGreaterThan, tBool, {ch[k], F(0.04045f)}), high, low});
            }
            return m.Inst(OpCompositeConstruct, tVec4, {ch[0], ch[1], ch[2], ch[3]});
        }
        if (f == Format::RGBA16F) {
            const std::uint32_t lo = Ext(tVec2, GlslUnpackHalf2x16, {LoadWord(first)});
            const std::uint32_t hi = Ext(tVec2, GlslUnpackHalf2x16, {LoadWord(m.Inst(OpIAdd, tUint, {first, U(1)}))});
            return m.Inst(OpVectorShuffle, tVec4, {lo, hi, 0, 1, 2, 3});
        }
        return m.Inst(OpBitcast, tVec4, {LoadWord4(first)}); // (4 words a pixel, offsets multiples of 4: one 128-bit load)
    }

    std::uint32_t Clamp(std::uint32_t v, std::uint32_t sizeMinusOne) { return Ext(tInt, GlslSClamp, {v, I(0), sizeMinusOne}); }

    /// Integer coordinate of the current pixel, or of `base` (a node holding integer-valued x, y).
    void Coord(std::uint32_t baseNode, std::uint32_t& x, std::uint32_t& y) {
        Module& m = m_m;
        if (baseNode == kNone) {
            x = AsInt(m_gx), y = AsInt(m_gy);
        } else {
            x = m.Inst(OpConvertFToS, tInt, {X(m_values[baseNode], 0)});
            y = m.Inst(OpConvertFToS, tInt, {X(m_values[baseNode], 1)});
        }
    }

    std::uint32_t Node_(const Node& n) {
        Module& m = m_m;
        auto v = [&](std::uint32_t id) { return m_values[id]; };
        if (m_vertex) { // vertex programs read only their instance record and the corner
            switch (n.op) {
                case Op::Instance: return Splat(AsFloat(LoadWord(m.Inst(OpIAdd, tUint, {m_record, U(n.input)}))));
                case Op::Corner: return m.Inst(OpCompositeConstruct, tVec4, {m_cornerX, m_cornerY, F(0.0f), F(0.0f)});
                case Op::Attribute: return Splat(AsFloat(LoadWord(m.Inst(OpIAdd, tUint, {m_attributes, U(n.input)}))));
                case Op::InstanceId: return Splat(m_instanceIdF ? m_instanceIdF : F(0.0f));
                case Op::Uniform: case Op::Pixel: case Op::ClampCoord: case Op::Sample: case Op::SampleUV: case Op::SampleNearest:
                case Op::Varying: case Op::Fwidth: return F4(0, 0, 0, 0);
                default: break;
            }
        }
        auto glsl = [&](std::uint32_t fn) { return Ext(tVec4, fn, {v(n.a)}); };
        switch (n.op) {
            case Op::Const: return F4(n.value[0], n.value[1], n.value[2], n.value[3]);
            case Op::Uniform: {
                std::uint32_t slot = 0;
                while (slot < m_uniformTable.size() && m_uniformTable[slot] != n.uniform) { ++slot; }
                const std::uint32_t first = m.Inst(OpIAdd, tUint, {m_root, U(m_uniformBase + 4 * slot)});
                std::uint32_t c[4];
                for (std::uint32_t k = 0; k < 4; ++k) { c[k] = AsFloat(LoadWord(m.Inst(OpIAdd, tUint, {first, U(k)}))); }
                return m.Inst(OpCompositeConstruct, tVec4, {c[0], c[1], c[2], c[3]});
            }
            case Op::Pixel: {
                std::uint32_t px, py;
                if (n.base == kNone && m_fragment) { // FragCoord already sits on the pixel centre
                    return m.Inst(OpCompositeConstruct, tVec4, {m_fx, m_fy, m.Inst(OpConvertUToF, tFloat, {m_outW}), m.Inst(OpConvertUToF, tFloat, {m_outH})});
                }
                if (n.base == kNone) {
                    px = m.Inst(OpConvertUToF, tFloat, {m_gx}), py = m.Inst(OpConvertUToF, tFloat, {m_gy});
                } else {
                    px = X(v(n.base), 0), py = X(v(n.base), 1);
                }
                return m.Inst(OpCompositeConstruct, tVec4, {m.Inst(OpFAdd, tFloat, {px, F(0.5f)}), m.Inst(OpFAdd, tFloat, {py, F(0.5f)}),
                                                           m.Inst(OpConvertUToF, tFloat, {m_outW}), m.Inst(OpConvertUToF, tFloat, {m_outH})});
            }
            case Op::ClampCoord: {
                std::uint32_t x, y;
                Coord(n.a, x, y);
                x = Clamp(m.Inst(OpIAdd, tInt, {x, I(n.dx)}), m.Inst(OpIAdd, tInt, {AsInt(m_outW), I(-1)}));
                y = Clamp(m.Inst(OpIAdd, tInt, {y, I(n.dy)}), m.Inst(OpIAdd, tInt, {AsInt(m_outH), I(-1)}));
                return m.Inst(OpCompositeConstruct, tVec4, {m.Inst(OpConvertSToF, tFloat, {x}), m.Inst(OpConvertSToF, tFloat, {y}), F(0.0f), F(0.0f)});
            }
            case Op::Sample: {
                std::uint32_t x, y;
                Coord(n.base, x, y);
                const std::uint32_t i = n.input;
                x = Clamp(m.Inst(OpIAdd, tInt, {x, I(n.dx)}), m.Inst(OpIAdd, tInt, {AsInt(m_inW[i]), I(-1)}));
                y = Clamp(m.Inst(OpIAdd, tInt, {y, I(n.dy)}), m.Inst(OpIAdd, tInt, {AsInt(m_inH[i]), I(-1)}));
                return Texel(i, x, y);
            }
            case Op::SampleUV: { // bilinear with clamped taps, exactly like the software backend
                const std::uint32_t i = n.input;
                if (Native(i)) { // hardware: trilinear from the mipmaps (fragment: implicit level; else level 0)
                    const std::uint32_t si = m.Inst(OpSampledImage, m_tSampledImage, {NativeImage(i), m.Inst(OpLoad, m_tSampler, {m_sampler})});
                    const std::uint32_t uv = m.Inst(OpVectorShuffle, tVec2, {v(n.a), v(n.a), 0, 1});
                    if (m_fragment) {
                        // Fract(x) (a repeating texture): the level from x's derivatives - the wrapped coordinate jumps at
                        // the seams, which would pick the smallest level there (a line of blur along every seam).
                        const Node& coord = m_graph.Nodes()[n.a];
                        if (coord.op == Op::Fract) {
                            const std::uint32_t x = m.Inst(OpVectorShuffle, tVec2, {v(coord.a), v(coord.a), 0, 1});
                            const std::uint32_t dx = m.Inst(OpDPdx, tVec2, {x}), dy = m.Inst(OpDPdy, tVec2, {x});
                            return m.Inst(OpImageSampleExplicitLod, tVec4, {si, uv, ImageOperandsGrad, dx, dy});
                        }
                        return m.Inst(OpImageSampleImplicitLod, tVec4, {si, uv});
                    }
                    return m.Inst(OpImageSampleExplicitLod, tVec4, {si, uv, ImageOperandsLod, F(0.0f)});
                }
                const std::uint32_t w = m.Inst(OpConvertUToF, tFloat, {m_inW[i]}), h = m.Inst(OpConvertUToF, tFloat, {m_inH[i]});
                const std::uint32_t fx = m.Inst(OpFSub, tFloat, {m.Inst(OpFMul, tFloat, {X(v(n.a), 0), w}), F(0.5f)});
                const std::uint32_t fy = m.Inst(OpFSub, tFloat, {m.Inst(OpFMul, tFloat, {X(v(n.a), 1), h}), F(0.5f)});
                const std::uint32_t flx = Ext(tFloat, GlslFloor, {fx}), fly = Ext(tFloat, GlslFloor, {fy});
                const std::uint32_t tx = m.Inst(OpFSub, tFloat, {fx, flx}), ty = m.Inst(OpFSub, tFloat, {fy, fly});
                const std::uint32_t ix = m.Inst(OpConvertFToS, tInt, {flx}), iy = m.Inst(OpConvertFToS, tInt, {fly});
                const std::uint32_t wm1 = m.Inst(OpIAdd, tInt, {AsInt(m_inW[i]), I(-1)}), hm1 = m.Inst(OpIAdd, tInt, {AsInt(m_inH[i]), I(-1)});
                const std::uint32_t x0 = Clamp(ix, wm1), x1 = Clamp(m.Inst(OpIAdd, tInt, {ix, I(1)}), wm1);
                const std::uint32_t y0 = Clamp(iy, hm1), y1 = Clamp(m.Inst(OpIAdd, tInt, {iy, I(1)}), hm1);
                const std::uint32_t t00 = Texel(i, x0, y0), t10 = Texel(i, x1, y0), t01 = Texel(i, x0, y1), t11 = Texel(i, x1, y1);
                const std::uint32_t sx = Splat(tx), sy = Splat(ty);
                const std::uint32_t top = m.Inst(OpFAdd, tVec4, {t00, m.Inst(OpFMul, tVec4, {m.Inst(OpFSub, tVec4, {t10, t00}), sx})});
                const std::uint32_t bot = m.Inst(OpFAdd, tVec4, {t01, m.Inst(OpFMul, tVec4, {m.Inst(OpFSub, tVec4, {t11, t01}), sx})});
                return m.Inst(OpFAdd, tVec4, {top, m.Inst(OpFMul, tVec4, {m.Inst(OpFSub, tVec4, {bot, top}), sy})});
            }
            case Op::Add: return m.Inst(OpFAdd, tVec4, {v(n.a), v(n.b)});
            case Op::Sub: return m.Inst(OpFSub, tVec4, {v(n.a), v(n.b)});
            case Op::Mul: return m.Inst(OpFMul, tVec4, {v(n.a), v(n.b)});
            case Op::Div: return m.Inst(OpFDiv, tVec4, {v(n.a), v(n.b)});
            case Op::Min: return Ext(tVec4, GlslFMin, {v(n.a), v(n.b)});
            case Op::Max: return Ext(tVec4, GlslFMax, {v(n.a), v(n.b)});
            case Op::Pow: return Ext(tVec4, GlslPow, {v(n.a), v(n.b)});
            case Op::Neg: return m.Inst(OpFNegate, tVec4, {v(n.a)});
            case Op::Abs: return glsl(GlslFAbs);
            case Op::Floor: return glsl(GlslFloor);
            case Op::Fract: return glsl(GlslFract);
            case Op::Sqrt: return glsl(GlslSqrt);
            case Op::Exp: return glsl(GlslExp);
            case Op::Log: return glsl(GlslLog);
            case Op::Sin: return glsl(GlslSin);
            case Op::Cos: return glsl(GlslCos);
            case Op::Less: return m.Inst(OpSelect, tVec4, {m.Inst(OpFOrdLessThan, tBvec4, {v(n.a), v(n.b)}), F4(1, 1, 1, 1), F4(0, 0, 0, 0)});
            case Op::Select: return m.Inst(OpSelect, tVec4, {m.Inst(OpFOrdGreaterThan, tBvec4, {v(n.a), F4(0, 0, 0, 0)}), v(n.b), v(n.c)});
            case Op::Mix: // a + (b - a) * c, written out (not FMix) to match the software backend's rounding
                return m.Inst(OpFAdd, tVec4, {v(n.a), m.Inst(OpFMul, tVec4, {m.Inst(OpFSub, tVec4, {v(n.b), v(n.a)}), v(n.c)})});
            case Op::Dot3: {
                const std::uint32_t a3 = m.Inst(OpVectorShuffle, tVec3, {v(n.a), v(n.a), 0, 1, 2});
                const std::uint32_t b3 = m.Inst(OpVectorShuffle, tVec3, {v(n.b), v(n.b), 0, 1, 2});
                return Splat(m.Inst(OpDot, tFloat, {a3, b3}));
            }
            case Op::Dot4: return Splat(m.Inst(OpDot, tFloat, {v(n.a), v(n.b)}));
            case Op::Swizzle: return m.Inst(OpVectorShuffle, tVec4, {v(n.a), v(n.a), n.swz[0], n.swz[1], n.swz[2], n.swz[3]});
            case Op::Combine: return m.Inst(OpCompositeConstruct, tVec4, {X(v(n.a), 0), X(v(n.b), 0), X(v(n.c), 0), X(v(n.d), 0)});
            case Op::Atan2: return Ext(tVec4, GlslAtan2, {v(n.a), v(n.b)});
            case Op::IAdd: case Op::ISub: case Op::IMul: case Op::IAnd: case Op::IOr: case Op::IXor: case Op::IShl: case Op::IShr: case Op::IDiv: case Op::IMod: {
                const std::uint32_t a = UV4(m_graph.Nodes(), n.a);
                std::uint32_t b = UV4(m_graph.Nodes(), n.b);
                if (n.op == Op::IShl || n.op == Op::IShr) { b = m.Inst(OpBitwiseAnd, tUvec4, {b, m.Global(OpConstantComposite, {tUvec4, U(31), U(31), U(31), U(31)}, true)}); }
                const std::uint16_t op = n.op == Op::IAdd ? OpIAdd : n.op == Op::ISub ? OpISub : n.op == Op::IMul ? OpIMul : n.op == Op::IAnd ? OpBitwiseAnd
                                       : n.op == Op::IOr ? OpBitwiseOr : n.op == Op::IXor ? OpBitwiseXor : n.op == Op::IShl ? OpShiftLeftLogical : OpShiftRightLogical;
                if (n.op == Op::IDiv || n.op == Op::IMod) { // b = 0 -> 0 (undefined in SPIR-V): divide by max(b, 1), then select
                    const std::uint32_t zeros = m.Global(OpConstantComposite, {tUvec4, U(0), U(0), U(0), U(0)}, true);
                    const std::uint32_t ones = m.Global(OpConstantComposite, {tUvec4, U(1), U(1), U(1), U(1)}, true);
                    const std::uint32_t isZero = m.Inst(OpIEqual, tBvec4, {b, zeros});
                    const std::uint32_t q = m.Inst(n.op == Op::IDiv ? OpUDiv : OpUMod, tUvec4, {a, m.Inst(OpSelect, tUvec4, {isZero, ones, b})});
                    return m.Inst(OpBitcast, tVec4, {m.Inst(OpSelect, tUvec4, {isZero, zeros, q})});
                }
                return m.Inst(OpBitcast, tVec4, {m.Inst(op, tUvec4, {a, b})});
            }
            case Op::ToInt: return m.Inst(OpBitcast, tVec4, {m.Inst(OpConvertFToS, tIvec4, {v(n.a)})});
            case Op::LoopStart: return m.Inst(OpLoad, tVec4, {m_accVar[NodeId(n)]});
            case Op::LoopIndex: return Splat(m.Inst(OpConvertUToF, tFloat, {m.Inst(OpLoad, tUint, {m_counterVar[n.a]})}));
            case Op::LoopEnd: return m.Inst(OpLoad, tVec4, {m_accVar[n.a]});
            case Op::LoopCarry:
                if (m_tileCoop && m_inM[NodeId(n)]) { return F4(0, 0, 0, 0); } // (held as a matrix: only its chain reads it)
                return m.Inst(OpLoad, tVec4, {m_accVar[NodeId(n)]});
            case Op::LoopCarryNext:
                if (m_tileCoop && m_inM[n.a]) { // the owner subgroup's matrix moves on
                    OwnerBranch(m_tileOwner[n.a], [&] { Emit(m.code, OpStore, {m_matVar[n.a], m.Inst(OpLoad, m_tMatC, {m_matVar[n.b]})}); });
                    return F4(0, 0, 0, 0);
                }
                Emit(m.code, OpStore, {m_accVar[n.a], m_values[n.b]});
                return F4(0, 0, 0, 0);
            case Op::LoopCarryResult:
                if (m_tileCoop && m_inM[n.a]) { return FromMatrix(m_matVar[n.a], m_tileOwner[n.a]); }
                return m.Inst(OpLoad, tVec4, {m_accVar[n.a]});
            case Op::MatMulTile:
                if (!m_shared) { return m_values[n.a]; }
                return m_tileCoop && m_inM[NodeId(n)] ? TileCoop(n) : TileMatMulPortable(n);
            case Op::Then: return v(n.a);
            case Op::Interlock: // OpBeginInvocationInterlockEXT / OpEndInvocationInterlockEXT
                if (m_interlock) { Emit(m_m.code, std::uint16_t(n.dx ? 5364 : 5365), {}); }
                return F4(0, 0, 0, 0);
            case Op::BufLoad: case Op::BufStore: case Op::BufAtomic: return Memory(n);
            case Op::RayQuery: return RayQuery(n);
            case Op::SubgroupAdd: { // OpGroupNonUniform{F,I}Add, subgroup scope, reduce / inclusive scan
                const std::uint32_t scope = U(3u), operation = n.dy == 1 ? 1u : 0u;
                if (n.dx == 1) {
                    const std::uint32_t bits = m.Inst(OpBitcast, tUvec4, {v(n.a)});
                    return m.Inst(OpBitcast, tVec4, {m.Inst(349 /* OpGroupNonUniformIAdd */, tUvec4, {scope, operation, bits})});
                }
                return m.Inst(350 /* OpGroupNonUniformFAdd */, tVec4, {scope, operation, v(n.a)});
            }
            case Op::MatMulAcc: return !m_shared ? F4(0, 0, 0, 0) : m_coopK > 0 && n.dy == 1 && n.dx % 16 == 0 ? CoopMatMul(n) : SharedMatMul(n);
            case Op::PackHalf2: { // round to nearest even on the bits: RADV lowers GLSL packHalf2x16 to round-towards-zero
                const std::uint32_t lo = HalfRne(X(v(n.a), 0)), hi = HalfRne(X(v(n.a), 1));
                const std::uint32_t word = m.Inst(197 /* OpBitwiseOr */, tUint, {lo, m.Inst(196 /* OpShiftLeftLogical */, tUint, {hi, U(16)})});
                return m.Inst(OpCompositeConstruct, tVec4, {AsFloat(word), F(0.0f), F(0.0f), F(0.0f)});
            }
            case Op::UnpackHalf2: {
                const std::uint32_t v2 = Ext(tVec2, GlslUnpackHalf2x16, {m.Inst(OpBitcast, tUint, {X(v(n.a), 0)})});
                return m.Inst(OpCompositeConstruct, tVec4, {m.Inst(OpCompositeExtract, tFloat, {v2, 0}), m.Inst(OpCompositeExtract, tFloat, {v2, 1}), F(0.0f), F(0.0f)});
            }
            case Op::ToFloat: return m.Inst(OpConvertSToF, tVec4, {m.Inst(OpBitcast, tIvec4, {UV4(m_graph.Nodes(), n.a)})});
            case Op::Fwidth: return m_fragment ? m.Inst(OpFwidth, tVec4, {v(n.a)}) : F4(0, 0, 0, 0);
            case Op::Clip: // the value passes through; the discard waits until the end (derivatives stay valid)
                if (m_fragment) { m_clips.push_back(v(n.a)); }
                return v(n.b);
            case Op::Varying: return n.input < m_varyingValues.size() ? m_varyingValues[n.input] : F4(0, 0, 0, 0);
            case Op::SampleNearest: { // floor(uv * size), clamped
                const std::uint32_t i = n.input;
                const std::uint32_t w = m.Inst(OpConvertUToF, tFloat, {m_inW[i]}), h = m.Inst(OpConvertUToF, tFloat, {m_inH[i]});
                const std::uint32_t ix = m.Inst(OpConvertFToS, tInt, {Ext(tFloat, GlslFloor, {m.Inst(OpFMul, tFloat, {X(v(n.a), 0), w})})});
                const std::uint32_t iy = m.Inst(OpConvertFToS, tInt, {Ext(tFloat, GlslFloor, {m.Inst(OpFMul, tFloat, {X(v(n.a), 1), h})})});
                return Texel(i, Clamp(ix, m.Inst(OpIAdd, tInt, {AsInt(m_inW[i]), I(-1)})), Clamp(iy, m.Inst(OpIAdd, tInt, {AsInt(m_inH[i]), I(-1)})));
            }
            case Op::Instance: case Op::Corner: case Op::Attribute: case Op::InstanceId: case Op::Count: break;
        }
        return F4(0, 0, 0, 0);
    }

    /// Storage buffer ops (KernelContext::Load / Store / Atomic). Buffer b is parameter-block entry (inputs - storage
    /// + b): offset, size in words. Bounds checks are branch-free: an out-of-range address becomes heap word 0 (the
    /// sink, HeapLayout.hpp) and a load from it is replaced by 0.
    /// Workgroup execution + memory barrier (OpControlBarrier: Workgroup scopes, acquire-release on workgroup memory).
    void Barrier() {
        Emit(m_m.code, kOpControlBarrier, {U(2), U(2), U(0x108)});
        m_sharedPending = 0;
    }
    /// KernelContext::kShared: the group's array; out of range -> the extra sink word. Barriers where needed.
    std::uint32_t SharedMemory(const Node& n) {
        Module& m = m_m;
        const bool load = n.op == Op::BufLoad, store = n.op == Op::BufStore;
        if ((load && (m_sharedPending & 2)) || (!load && (m_sharedPending & 1))) { Barrier(); }
        m_sharedPending |= load ? 1 : store ? 2 : 3;
        if (!load) { m_tileConverted = false; } // (MatMulTile's half copies of A and B are stale)
        const std::uint32_t words = U(m_graph.sharedWords), idx = m.Inst(OpBitcast, tUint, {X(m_values[n.a], 0)});
        auto address = [&](std::uint32_t k) {
            const std::uint32_t at = k == 0 ? idx : m.Inst(OpIAdd, tUint, {idx, U(k)});
            if (n.base != kNone) { return at; }
            return m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {at, words}), at, words}); // (k < words - idx, without wrap: idx < 2^32 - 4)
        };
        auto pointer = [&](std::uint32_t k) { return m.Inst(OpAccessChain, m_tPtrShared, {m_shared, address(k)}); };
        if (load) {
            std::uint32_t c[4];
            for (std::uint32_t k = 0; k < (n.dx == 1 ? 1u : 4u); ++k) {
                const std::uint32_t at = k == 0 ? idx : m.Inst(OpIAdd, tUint, {idx, U(k)});
                const std::uint32_t w = m.Inst(OpLoad, tUint, {pointer(k)});
                c[k] = AsFloat(n.base != kNone ? w : m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {at, words}), w, U(0)}));
            }
            return n.dx == 1 ? Splat(c[0]) : m.Inst(OpCompositeConstruct, tVec4, {c[0], c[1], c[2], c[3]});
        }
        if (store) {
            for (std::uint32_t k = 0; k < std::uint32_t(n.dx); ++k) { Emit(m.code, OpStore, {pointer(k), m.Inst(OpBitcast, tUint, {X(m_values[n.b], k)})}); }
            return F4(0, 0, 0, 0);
        }
        const std::uint32_t ptr = pointer(0), value = m.Inst(OpBitcast, tUint, {X(m_values[n.b], 0)});
        const std::uint32_t scope = U(2), relaxed = U(0); // Workgroup scope
        std::uint32_t old = 0;
        const AtomicOp op = AtomicOp(n.dy);
        if (op == AtomicOp::CompareExchange) {
            old = m.Inst(OpAtomicCompareExchange, tUint, {ptr, scope, relaxed, relaxed, value, m.Inst(OpBitcast, tUint, {X(m_values[n.d], 0)})});
        } else {
            const std::uint16_t code = op == AtomicOp::Add ? OpAtomicIAdd : op == AtomicOp::Min ? OpAtomicUMin : op == AtomicOp::Max ? OpAtomicUMax
                                     : op == AtomicOp::And ? OpAtomicAnd : op == AtomicOp::Or ? OpAtomicOr : op == AtomicOp::Xor ? OpAtomicXor : OpAtomicExchange;
            old = m.Inst(code, tUint, {ptr, scope, relaxed, value});
        }
        return Splat(AsFloat(old));
    }

    /// KernelContext::MatMulAcc on matrix units (VK_KHR_cooperative_matrix, 16x16x16 f16*f16+f32): the group stages A
    /// and B as halves and C as floats (each thread a share), the first subgroup loads them as matrices and does K / 16
    /// multiply-adds, and the group copies C back.
    std::uint32_t CoopMatMul(const Node& n) {
        Module& m = m_m;
        if (m_sharedPending) { Barrier(); }
        const std::uint32_t A = std::bit_cast<std::uint32_t>(n.value[0]), B = std::bit_cast<std::uint32_t>(n.value[1]), C = std::bit_cast<std::uint32_t>(n.value[2]);
        const std::uint32_t K = std::uint32_t(n.dx), last = m_graph.sharedWords;
        const std::uint32_t l = m.Inst(OpBitwiseAnd, tUint, {m_gx, U(63)});
        auto word = [&](std::uint32_t index) { // shared word (out of range -> the sink word)
            const std::uint32_t safe = m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {index, U(last)}), index, U(last)});
            return m.Inst(OpAccessChain, m_tPtrShared, {m_shared, safe});
        };
        auto half = [&](std::uint32_t index) { return m.Inst(OpAccessChain, m_tPtrHalfW, {m_halfStage, index}); };
        auto single = [&](std::uint32_t index) { return m.Inst(OpAccessChain, m_tPtrFloatW, {m_floatStage, index}); };
        for (std::uint32_t j = 0; j < K / 4; ++j) { // A then B: 16 K words each, K / 4 per thread
            const std::uint32_t i = m.Inst(OpIAdd, tUint, {l, U(64 * j)});
            for (std::uint32_t part = 0; part < 2; ++part) {
                const std::uint32_t value = AsFloat(m.Inst(OpLoad, tUint, {word(m.Inst(OpIAdd, tUint, {i, U(part ? B : A)}))}));
                Emit(m.code, OpStore, {half(m.Inst(OpIAdd, tUint, {i, U(part * 16 * K)})), m.Inst(OpFConvert, m_tHalf, {value})});
            }
        }
        for (std::uint32_t j = 0; j < 4; ++j) {
            const std::uint32_t i = m.Inst(OpIAdd, tUint, {l, U(64 * j)});
            Emit(m.code, OpStore, {single(i), AsFloat(m.Inst(OpLoad, tUint, {word(m.Inst(OpIAdd, tUint, {i, U(C)}))}))});
        }
        Barrier();
        const std::uint32_t first = m.Inst(OpIEqual, tBool, {m.Inst(OpLoad, tUint, {m_subgroupId}), U(0)});
        const std::uint32_t body = m.Id(), merge = m.Id();
        Emit(m.code, OpSelectionMerge, {merge, 0});
        Emit(m.code, OpBranchConditional, {first, body, merge});
        Emit(m.code, OpLabel, {body});
        std::uint32_t c = m.Inst(4457 /* OpCooperativeMatrixLoadKHR */, m_tMatC, {single(U(0)), U(0) /* row major */, U(16)});
        for (std::uint32_t kk = 0; kk < K; kk += 16) {
            const std::uint32_t a = m.Inst(4457, m_tMatA, {half(U(kk)), U(0), U(K)});
            const std::uint32_t b = m.Inst(4457, m_tMatB, {half(U(16 * K + kk * 16)), U(0), U(16)});
            c = m.Inst(4459 /* OpCooperativeMatrixMulAddKHR */, m_tMatC, {a, b, c});
        }
        Emit(m.code, 4458 /* OpCooperativeMatrixStoreKHR */, {single(U(0)), c, U(0), U(16)});
        Emit(m.code, OpBranch, {merge});
        Emit(m.code, OpLabel, {merge});
        Barrier();
        for (std::uint32_t j = 0; j < 4; ++j) {
            const std::uint32_t i = m.Inst(OpIAdd, tUint, {l, U(64 * j)});
            Emit(m.code, OpStore, {word(m.Inst(OpIAdd, tUint, {i, U(C)})), m.Inst(OpBitcast, tUint, {m.Inst(OpLoad, tFloat, {single(i)})})});
        }
        m_sharedPending = 2;
        return F4(0, 0, 0, 0);
    }

    /// KernelContext::MatMulAcc, portable form: thread l of the group computes C[l / 4][4 (l % 4) .. + 3] (unrolled over K).
    /// (Matrix units: CoopMatMul, for nodes that allow half inputs.)
    std::uint32_t SharedMatMul(const Node& n) {
        Module& m = m_m;
        if (m_sharedPending) { Barrier(); }
        m_sharedPending = 3;
        const std::uint32_t A = std::bit_cast<std::uint32_t>(n.value[0]), B = std::bit_cast<std::uint32_t>(n.value[1]), C = std::bit_cast<std::uint32_t>(n.value[2]);
        const std::uint32_t K = std::uint32_t(n.dx), last = m_graph.sharedWords; // (out of range -> the sink word)
        const std::uint32_t l = m.Inst(OpBitwiseAnd, tUint, {m_gx, U(63)});
        const std::uint32_t row = m.Inst(OpShiftRightLogical, tUint, {l, U(2)}), c0 = m.Inst(OpIMul, tUint, {m.Inst(OpBitwiseAnd, tUint, {l, U(3)}), U(4)});
        auto ptr = [&](std::uint32_t index) {
            const std::uint32_t safe = m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {index, U(last)}), index, U(last)});
            return m.Inst(OpAccessChain, m_tPtrShared, {m_shared, safe});
        };
        auto load = [&](std::uint32_t index) { return AsFloat(m.Inst(OpLoad, tUint, {ptr(index)})); };
        const std::uint32_t aRow = m.Inst(OpIAdd, tUint, {U(A), m.Inst(OpIMul, tUint, {row, U(K)})});
        const std::uint32_t cRow = m.Inst(OpIAdd, tUint, {U(C), m.Inst(OpIMul, tUint, {row, U(16)})});
        std::vector<std::uint32_t> a(K);
        for (std::uint32_t kk = 0; kk < K; ++kk) { a[kk] = load(m.Inst(OpIAdd, tUint, {aRow, U(kk)})); }
        for (std::uint32_t i = 0; i < 4; ++i) {
            const std::uint32_t col = m.Inst(OpIAdd, tUint, {c0, U(i)}), cAt = m.Inst(OpIAdd, tUint, {cRow, col});
            std::uint32_t sum = load(cAt);
            for (std::uint32_t kk = 0; kk < K; ++kk) {
                sum = m.Inst(OpFAdd, tFloat, {sum, m.Inst(OpFMul, tFloat, {a[kk], load(m.Inst(OpIAdd, tUint, {U(B + kk * 16), col}))})});
            }
            Emit(m.code, OpStore, {ptr(cAt), m.Inst(OpBitcast, tUint, {sum})});
        }
        return F4(0, 0, 0, 0);
    }

    // ---- MatMulTile on matrix units (VK_KHR_cooperative_matrix 16x16x16, f16 x f16 + f32)
    // A tile carried through a loop (LoopCarry -> MatMulTile -> LoopCarryNext) lives in a Function variable of the
    // accumulator matrix type, owned by one subgroup (tile index % NumSubgroups): it never goes through memory inside
    // the loop. A and B blocks are copied as halves once per change of workgroup memory (all threads, then a barrier).
    // A float4 <-> matrix conversion (an init, a result after the loop, any other reader) goes through the 256-float
    // staging area.
    struct TileBlock { std::uint32_t offset, words, half; };
    void TileAnalysis() {
        Module& m = m_m;
        TileCarries t = AnalyseTileCarries(m_graph, 16, true);
        m_inM = std::move(t.matrix), m_tileOwner = std::move(t.owner);
        m_matVar.assign(m_graph.Nodes().size(), 0);
        const std::uint32_t tPtr = m.Global(OpTypePointer, {ScFunction, m_tMatC});
        for (std::uint32_t i = 0; i < m_matVar.size(); ++i) {
            if (!m_inM[i]) { continue; }
            m_matVar[i] = m.Id();
            Emit(m.code, OpVariable, {tPtr, m_matVar[i], ScFunction});
        }
        // A / B operand matrices, loaded once per workgroup-memory change and reused by every tile that reads the
        // same block (a 64x64 group tile: 4 + 4 loads for 16 multiply-adds instead of 32)
        const std::uint32_t tPtrA = m.Global(OpTypePointer, {ScFunction, m_tMatA}), tPtrB = m.Global(OpTypePointer, {ScFunction, m_tMatB});
        for (const TileBlock& b : m_tileBlocks) {
            for (std::uint32_t sub = 0; sub < b.words / 256; ++sub) {
                for (std::uint32_t role = 0; role < 2; ++role) {
                    const std::uint32_t v = m.Id();
                    Emit(m.code, OpVariable, {role ? tPtrB : tPtrA, v, ScFunction});
                    m_frags.push_back({b.half, sub, role, v});
                }
            }
        }
        m_fragValid.assign(m_frags.size(), false);
    }
    struct Frag { std::uint32_t half, sub, role, var; };
    /// The A (role 0) or B (role 1) operand at half offset `at` of a block: from its cache variable, loaded first.
    std::uint32_t Operand(std::uint32_t blockHalf, std::uint32_t sub, std::uint32_t role, std::uint32_t at, std::uint32_t stride) {
        Module& m = m_m;
        for (std::size_t i = 0; i < m_frags.size(); ++i) {
            const Frag& f = m_frags[i];
            if (f.half != blockHalf || f.sub != sub || f.role != role) { continue; }
            if (!m_fragValid[i]) {
                Emit(m.code, OpStore, {f.var, m.Inst(4457, role ? m_tMatB : m_tMatA, {m.Inst(OpAccessChain, m_tPtrHalfW, {m_tileHalf, U(at)}), U(0), U(stride)})});
                m_fragValid[i] = true;
            }
            return m.Inst(OpLoad, role ? m_tMatB : m_tMatA, {f.var});
        }
        return m.Inst(4457, role ? m_tMatB : m_tMatA, {m.Inst(OpAccessChain, m_tPtrHalfW, {m_tileHalf, U(at)}), U(0), U(stride)});
    }
    /// if (SubgroupId == owner % NumSubgroups) { body }
    template <typename F>
    void OwnerBranch(std::uint32_t owner, F&& body) {
        Module& m = m_m;
        // Every tile is subgroup 0's: correct for any subgroup size, and the A / B operands it loaded stay valid for the
        // next tile (with 32-wide subgroups the second one idles here; other groups keep the matrix units busy).
        (void)owner;
        const std::uint32_t sg = m.Inst(OpLoad, tUint, {m_subgroupId});
        const std::uint32_t mine = m.Inst(OpIEqual, tBool, {sg, U(0)});
        const std::uint32_t inside = m.Id(), merge = m.Id();
        Emit(m.code, OpSelectionMerge, {merge, 0});
        Emit(m.code, OpBranchConditional, {mine, inside, merge});
        Emit(m.code, OpLabel, {inside});
        body();
        Emit(m.code, OpBranch, {merge});
        Emit(m.code, OpLabel, {merge});
    }
    std::uint32_t FloatStage(std::uint32_t index) { return m_m.Inst(OpAccessChain, m_tPtrFloatW, {m_floatStage, index}); }
    /// This thread's float4 of a tile, by its place (row l / 4, columns 4 (l % 4) ..), into the owner's matrix.
    void ToMatrix(std::uint32_t valueNode, std::uint32_t var, std::uint32_t owner) {
        Module& m = m_m;
        const Node& v = m_graph.Nodes()[valueNode];
        if (v.op == Op::Const && v.value == std::array<float, 4>{0, 0, 0, 0}) { // zeros: a constant matrix, no staging
            Emit(m.code, OpStore, {var, m.Global(OpConstantComposite, {m_tMatC, F(0.0f)}, true)});
            return;
        }
        if (m_stageRead) { Barrier(), m_stageRead = false; }
        const std::uint32_t l = m.Inst(OpBitwiseAnd, tUint, {m_gx, U(63)});
        const std::uint32_t at = m.Inst(OpIAdd, tUint, {m.Inst(OpIMul, tUint, {m.Inst(OpShiftRightLogical, tUint, {l, U(2)}), U(16)}), m.Inst(OpIMul, tUint, {m.Inst(OpBitwiseAnd, tUint, {l, U(3)}), U(4)})});
        for (std::uint32_t q = 0; q < 4; ++q) { Emit(m.code, OpStore, {FloatStage(m.Inst(OpIAdd, tUint, {at, U(q)})), X(m_values[valueNode], q)}); }
        Barrier();
        OwnerBranch(owner, [&] { Emit(m.code, OpStore, {var, m.Inst(4457 /* OpCooperativeMatrixLoadKHR */, m_tMatC, {FloatStage(U(0)), U(0), U(16)})}); });
        m_stageRead = true;
    }
    /// The owner's matrix back to a float4 per thread (same places).
    std::uint32_t FromMatrix(std::uint32_t var, std::uint32_t owner) {
        Module& m = m_m;
        if (m_stageRead) { Barrier(), m_stageRead = false; }
        OwnerBranch(owner, [&] { Emit(m.code, 4458 /* OpCooperativeMatrixStoreKHR */, {FloatStage(U(0)), m.Inst(OpLoad, m_tMatC, {var}), U(0), U(16)}); });
        Barrier();
        const std::uint32_t l = m.Inst(OpBitwiseAnd, tUint, {m_gx, U(63)});
        const std::uint32_t at = m.Inst(OpIAdd, tUint, {m.Inst(OpIMul, tUint, {m.Inst(OpShiftRightLogical, tUint, {l, U(2)}), U(16)}), m.Inst(OpIMul, tUint, {m.Inst(OpBitwiseAnd, tUint, {l, U(3)}), U(4)})});
        std::uint32_t c[4];
        for (std::uint32_t q = 0; q < 4; ++q) { c[q] = m.Inst(OpLoad, tFloat, {FloatStage(m.Inst(OpIAdd, tUint, {at, U(q)}))}); }
        m_stageRead = true;
        return m.Inst(OpCompositeConstruct, tVec4, {c[0], c[1], c[2], c[3]});
    }
    /// Every A / B block as halves (all threads; barriers around), once per change of workgroup memory.
    void TileBlocks() {
        Module& m = m_m;
        if (m_tileConverted) { return; }
        if (m_sharedPending & 2) { Barrier(); }
        m_sharedPending |= 1;
        const std::uint32_t l = m.Inst(OpBitwiseAnd, tUint, {m_gx, U(63)}), last = m_graph.sharedWords;
        for (const TileBlock& b : m_tileBlocks) {
            for (std::uint32_t j = 0; j < (b.words + 63) / 64; ++j) {
                const std::uint32_t i = m.Inst(OpIAdd, tUint, {l, U(64 * j)});
                const std::uint32_t src = m.Inst(OpIAdd, tUint, {i, U(b.offset)});
                const std::uint32_t safe = m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {src, U(last)}), src, U(last)});
                const std::uint32_t value = AsFloat(m.Inst(OpLoad, tUint, {m.Inst(OpAccessChain, m_tPtrShared, {m_shared, safe})}));
                if (64 * (j + 1) > b.words) { // (a block whose size is not a multiple of 64 words: the last threads skip)
                    const std::uint32_t dst = m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {i, U(b.words)}), m.Inst(OpIAdd, tUint, {i, U(b.half)}), U(b.half)});
                    const std::uint32_t keep = m.Inst(OpULessThan, tBool, {i, U(b.words)});
                    const std::uint32_t inside = m.Id(), merge = m.Id();
                    Emit(m.code, OpSelectionMerge, {merge, 0});
                    Emit(m.code, OpBranchConditional, {keep, inside, merge});
                    Emit(m.code, OpLabel, {inside});
                    Emit(m.code, OpStore, {m.Inst(OpAccessChain, m_tPtrHalfW, {m_tileHalf, dst}), m.Inst(OpFConvert, m_tHalf, {value})});
                    Emit(m.code, OpBranch, {merge});
                    Emit(m.code, OpLabel, {merge});
                } else {
                    Emit(m.code, OpStore, {m.Inst(OpAccessChain, m_tPtrHalfW, {m_tileHalf, m.Inst(OpIAdd, tUint, {i, U(b.half)})}), m.Inst(OpFConvert, m_tHalf, {value})});
                }
            }
        }
        Barrier();
        m_tileConverted = true;
        m_fragValid.assign(m_frags.size(), false); // (new halves: the operand matrices load again)
    }
    std::uint32_t HalfOf(std::uint32_t offset, std::uint32_t words) const {
        for (const TileBlock& b : m_tileBlocks) { if (b.offset == offset && b.words == words) { return b.half; } }
        return 0;
    }
    std::uint32_t TileCoop(const Node& n) {
        Module& m = m_m;
        const std::uint32_t id = NodeId(n), owner = m_tileOwner[id], K = std::uint32_t(n.dx);
        TileBlocks();
        const bool chained = n.a != kNone && m_inM[n.a];
        if (!chained) { ToMatrix(n.a, m_matVar[id], owner); } // (C starts as this node's own matrix)
        const std::uint32_t aHalf = HalfOf(std::bit_cast<std::uint32_t>(n.value[0]), 16 * K), bHalf = HalfOf(std::bit_cast<std::uint32_t>(n.value[1]), 16 * K);
        OwnerBranch(owner, [&] {
            std::uint32_t c = m.Inst(OpLoad, m_tMatC, {chained ? m_matVar[n.a] : m_matVar[id]});
            for (std::uint32_t kk = 0; kk < K; kk += 16) {
                const std::uint32_t a = Operand(aHalf, kk / 16, 0, aHalf + kk, K), b = Operand(bHalf, kk / 16, 1, bHalf + kk * 16, 16);
                c = m.Inst(4459 /* OpCooperativeMatrixMulAddKHR */, m_tMatC, {a, b, c});
            }
            Emit(m.code, OpStore, {m_matVar[id], c});
        });
        return m_needFloat[id] ? FromMatrix(m_matVar[id], owner) : F4(0, 0, 0, 0);
    }

    /// KernelContext::MatMulTile, portable form: thread l adds row l / 4 of A times columns 4 (l % 4) .. + 3 of B to its
    /// float4 of C (a read of workgroup memory: a barrier first after writes).
    std::uint32_t TileMatMulPortable(const Node& n) {
        Module& m = m_m;
        if (m_sharedPending & 2) { Barrier(); }
        m_sharedPending |= 1;
        const std::uint32_t A = std::bit_cast<std::uint32_t>(n.value[0]), B = std::bit_cast<std::uint32_t>(n.value[1]);
        const std::uint32_t K = std::uint32_t(n.dx), last = m_graph.sharedWords;
        const std::uint32_t l = m.Inst(OpBitwiseAnd, tUint, {m_gx, U(63)});
        const std::uint32_t row = m.Inst(OpShiftRightLogical, tUint, {l, U(2)}), c0 = m.Inst(OpIMul, tUint, {m.Inst(OpBitwiseAnd, tUint, {l, U(3)}), U(4)});
        auto load = [&](std::uint32_t index) {
            const std::uint32_t safe = m.Inst(OpSelect, tUint, {m.Inst(OpULessThan, tBool, {index, U(last)}), index, U(last)});
            return AsFloat(m.Inst(OpLoad, tUint, {m.Inst(OpAccessChain, m_tPtrShared, {m_shared, safe})}));
        };
        const std::uint32_t aRow = m.Inst(OpIAdd, tUint, {U(A), m.Inst(OpIMul, tUint, {row, U(K)})}), bCol = m.Inst(OpIAdd, tUint, {U(B), c0});
        std::uint32_t sum = m_values[n.a];
        for (std::uint32_t kk = 0; kk < K; ++kk) {
            const std::uint32_t x = load(m.Inst(OpIAdd, tUint, {aRow, U(kk)}));
            std::uint32_t b[4];
            for (std::uint32_t q = 0; q < 4; ++q) { b[q] = load(m.Inst(OpIAdd, tUint, {bCol, U(kk * 16 + q)})); }
            sum = m.Inst(OpFAdd, tVec4, {sum, m.Inst(OpVectorTimesScalar, tVec4, {m.Inst(OpCompositeConstruct, tVec4, {b[0], b[1], b[2], b[3]}), x})});
        }
        return sum;
    }

    std::uint32_t Memory(const Node& n) {
        Module& m = m_m;
        if (n.input == std::uint8_t(KernelContext::kShared) && m_shared) { return SharedMemory(n); }
        const std::uint32_t e = std::uint32_t(m_inputs.size()) - m_storage + n.input;
        if (n.input >= m_storage) { return F4(0, 0, 0, 0); }
        const std::uint32_t offset = m_inOffset[e], words = m_inW[e];
        const std::uint32_t idx = m.Inst(OpBitcast, tUint, {X(m_values[n.a], 0)});
        const std::uint32_t room = m.Inst(OpISub, tUint, {words, idx}); // words - idx (wraps when idx >= words: checked first)
        const bool checked = StorageBoundsChecks() && n.base == kNone; // (base 0: the range analysis proved it in range)
        const std::uint32_t inside = checked ? m.Inst(OpULessThan, tBool, {idx, words}) : m.Inst(OpULessThan, tBool, {U(0), U(1)});
        auto inRange = [&](std::uint32_t k) { return k == 0 || !checked ? inside : m.Inst(OpLogicalAnd, tBool, {inside, m.Inst(OpULessThan, tBool, {U(k), room})}); };
        auto address = [&](std::uint32_t k, std::uint32_t ok) {
            return m.Inst(OpSelect, tUint, {ok, m.Inst(OpIAdd, tUint, {offset, k == 0 ? idx : m.Inst(OpIAdd, tUint, {idx, U(k)})}), U(0)});
        };
        if ((n.op == Op::BufLoad || n.op == Op::BufStore) && n.dx == 4 && Aligned4(n.a)) {
            // One 128-bit access (heap offsets are multiples of 4 words, the index is too). In range when the first
            // word is: a buffer's allocation is padded to whole uvec4s, so the rest of the vector is its own; loads
            // zero the words past its end as the scalar form does.
            const std::uint32_t at = m.Inst(OpSelect, tUint, {inside, m.Inst(OpIAdd, tUint, {offset, idx}), U(0)});
            if (n.op == Op::BufLoad) {
                std::uint32_t v = m.Inst(OpBitcast, tVec4, {LoadWord4(at)});
                if (checked) {
                    std::uint32_t c[4];
                    for (std::uint32_t k = 0; k < 4; ++k) { c[k] = m.Inst(OpSelect, tFloat, {inRange(k), m.Inst(OpCompositeExtract, tFloat, {v, k}), F(0.0f)}); }
                    v = m.Inst(OpCompositeConstruct, tVec4, {c[0], c[1], c[2], c[3]});
                }
                return v;
            }
            if (!checked) {
                StoreWord4(at, m.Inst(OpBitcast, tUvec4, {m_values[n.b]}));
                return F4(0, 0, 0, 0);
            }
            // (checked stores: whole vectors only where all 4 words are inside; the scalar form below otherwise -
            // out-of-range stores are dropped, the sink word 0 must not see a vector)
        }
        if (n.op == Op::BufLoad) {
            std::uint32_t c[4];
            for (std::uint32_t k = 0; k < (n.dx == 1 ? 1u : 4u); ++k) {
                const std::uint32_t ok = inRange(k);
                c[k] = AsFloat(m.Inst(OpSelect, tUint, {ok, LoadWord(address(k, ok)), U(0)}));
            }
            return n.dx == 1 ? Splat(c[0]) : m.Inst(OpCompositeConstruct, tVec4, {c[0], c[1], c[2], c[3]});
        }
        if (n.op == Op::BufStore) {
            for (std::uint32_t k = 0; k < std::uint32_t(n.dx); ++k) {
                const std::uint32_t ok = inRange(k);
                StoreWord(address(k, ok), m.Inst(OpBitcast, tUint, {X(m_values[n.b], k)}));
            }
            return F4(0, 0, 0, 0);
        }
        const std::uint32_t ptr = m.Inst(OpAccessChain, m_tPtrWord, {m_heap, U(0), address(0, inside)});
        const std::uint32_t value = m.Inst(OpBitcast, tUint, {X(m_values[n.b], 0)});
        const std::uint32_t scope = U(1), relaxed = U(0); // Device scope, no ordering beyond the word itself
        std::uint32_t old = 0;
        switch (AtomicOp(n.dy)) {
            case AtomicOp::CompareExchange:
                old = m.Inst(OpAtomicCompareExchange, tUint, {ptr, scope, relaxed, relaxed, value, m.Inst(OpBitcast, tUint, {X(m_values[n.d], 0)})});
                break;
            default: {
                const AtomicOp op = AtomicOp(n.dy);
                const std::uint16_t code = op == AtomicOp::Add ? OpAtomicIAdd : op == AtomicOp::Min ? OpAtomicUMin : op == AtomicOp::Max ? OpAtomicUMax
                                         : op == AtomicOp::And ? OpAtomicAnd : op == AtomicOp::Or ? OpAtomicOr : op == AtomicOp::Xor ? OpAtomicXor : OpAtomicExchange;
                old = m.Inst(code, tUint, {ptr, scope, relaxed, value});
                break;
            }
        }
        return Splat(AsFloat(m.Inst(OpSelect, tUint, {inside, old, U(0)})));
    }

    void Store(std::uint32_t value) {
        Module& m = m_m;
        const std::uint32_t pixel = m.Inst(OpIAdd, tUint, {m.Inst(OpIMul, tUint, {m_gy, m_outW}), m_gx});
        const std::uint32_t first = m.Inst(OpIAdd, tUint, {m_outOffset, m.Inst(OpIMul, tUint, {pixel, U(WordsPerPixel(m_output))})});
        if (m_output == Format::RGBA8) {
            StoreWord(first, Ext(tUint, GlslPackUnorm4x8, {value})); // clamps to 0..1 and rounds, like RoundTo<RGBA8>
        } else if (m_output == Format::RGBA16F) {
            StoreWord(first, Ext(tUint, GlslPackHalf2x16, {m.Inst(OpVectorShuffle, tVec2, {value, value, 0, 1})}));
            StoreWord(m.Inst(OpIAdd, tUint, {first, U(1)}), Ext(tUint, GlslPackHalf2x16, {m.Inst(OpVectorShuffle, tVec2, {value, value, 2, 3})}));
        } else { // (image offsets are multiples of 4 words: one 128-bit store)
            StoreWord4(first, m.Inst(OpBitcast, tUvec4, {value}));
        }
    }

    const KernelGraph& m_graph;
    std::span<const Format> m_inputs;
    Format m_output;
public:
    std::uint32_t m_flatFrom = ~0u; ///< varyings from here on are Flat (both stages: KernelGraph::flatFrom)
    bool m_points = false;       ///< vertex stage of a Topology::Points pass (writes PointSize)
    std::uint32_t m_storage = 0; ///< the last m_storage inputs are storage buffers
    bool m_compute = false;      ///< no image output
    std::uint32_t m_native = 0;  ///< bit i: input i is a native texture (set 1)
    std::uint32_t m_tImage = 0, m_tSampledImage = 0, m_tSampler = 0, m_tPtrImage = 0, m_textures = 0, m_sampler = 0;
private:
    bool m_fragment = false, m_vertex = false;
    std::uint32_t m_vertexIndex = 0, m_position = 0, m_record = 0, m_cornerX = 0, m_cornerY = 0;
    std::uint32_t m_instanceIndex = 0, m_attributes = 0, m_instanceIdF = 0, m_pointSize = 0;
    bool m_mesh = false;
    std::uint32_t m_varyingCount = 0, m_fragCoord = 0, m_colourOut = 0, m_fx = 0, m_fy = 0;
    std::vector<std::uint32_t> m_varyingVars, m_varyingValues;
    Module m_m;
    std::uint32_t m_glsl = 0;
    LoopInfo m_loops;
    std::vector<std::uint32_t> m_accVar, m_counterVar; ///< per LoopStart node: Function variables
    std::uint32_t NodeId(const Node& n) const { return std::uint32_t(&n - m_graph.Nodes().data()); }
    std::uint32_t tVoid = 0, tBool = 0, tUint = 0, tInt = 0, tFloat = 0, tVec2 = 0, tVec3 = 0, tVec4 = 0, tBvec4 = 0, tUvec3 = 0, tIvec2 = 0, tUvec4 = 0, tIvec4 = 0;
    std::uint32_t m_heap4 = 0, m_tPtrWord4 = 0;
    std::uint32_t m_gid = 0, m_heap = 0, m_tPtrWord = 0, m_root = 0, m_gx = 0, m_gy = 0;
    bool m_rayQuery = false;
    std::uint32_t m_tRayQuery = 0, m_tAccel = 0, m_rayQueryVar = 0;
    bool m_tileCoop = false, m_tileConverted = false, m_stageRead = false;
    std::uint32_t m_numSubgroups = 0, m_tileHalf = 0;
    std::vector<TileBlock> m_tileBlocks;
    std::vector<Frag> m_frags;
    std::vector<bool> m_fragValid;
    std::vector<bool> m_inM, m_needFloat;
    std::vector<std::uint32_t> m_tileOwner, m_matVar;
    std::uint32_t m_coopK = 0, m_subgroupId = 0, m_tHalf = 0, m_tPtrHalfW = 0, m_tPtrFloatW = 0, m_halfStage = 0, m_floatStage = 0, m_tMatA = 0, m_tMatB = 0, m_tMatC = 0;
    std::uint32_t m_shared = 0, m_tPtrShared = 0, m_sharedPending = 0; ///< workgroup memory; 1 = read, 2 = written since the last barrier
    static constexpr std::uint32_t kScWorkgroup = 4;
    static constexpr std::uint16_t kOpControlBarrier = 224;
    std::uint32_t m_outOffset = 0, m_outW = 0, m_outH = 0, m_uniformBase = 0;
    std::vector<std::uint32_t> m_inOffset, m_inW, m_inH, m_values, m_uniformTable, m_clips;
};

/// The vertex stage of raster programs: pulls vertex `gl_VertexIndex` from the heap (stride 2 + 4V words at
/// parameter word 0, stride in word 3) and passes its V float4s on. Image row r = framebuffer row r (Vulkan's clip
/// y points down), so the fragment stage's FragCoord is the image pixel.
std::vector<std::uint32_t> RasterVertex(std::uint32_t varyings) {
    Module m;
    Emit(m.capabilities, OpCapability, {CapShader});
    Emit(m.memoryModel, OpMemoryModel, {AddressingLogical, MemoryGlsl450});
    const std::uint32_t tVoid = m.Global(OpTypeVoid, {}), tUint = m.Global(OpTypeInt, {32, 0}), tInt = m.Global(OpTypeInt, {32, 1});
    const std::uint32_t tFloat = m.Global(OpTypeFloat, {32}), tVec4 = m.Global(OpTypeVector, {tFloat, 4});
    auto U = [&](std::uint32_t v) { return m.Global(OpConstant, {tUint, v}, true); };
    auto F = [&](float v) { return m.Global(OpConstant, {tFloat, std::bit_cast<std::uint32_t>(v)}, true); };
    const std::uint32_t tPtrInInt = m.Global(OpTypePointer, {ScInput, tInt}), tPtrOutVec4 = m.Global(OpTypePointer, {ScOutput, tVec4});
    const std::uint32_t vertexIndex = m.Id(), position = m.Id();
    Emit(m.globals, OpVariable, {tPtrInInt, vertexIndex, ScInput});
    Emit(m.globals, OpVariable, {tPtrOutVec4, position, ScOutput});
    Emit(m.annotations, OpDecorate, {vertexIndex, DecBuiltIn, BuiltInVertexIndex});
    Emit(m.annotations, OpDecorate, {position, DecBuiltIn, BuiltInPosition});
    Emit(m.annotations, OpDecorate, {position, 18u}); // Invariant (as above)
    std::vector<std::uint32_t> outs;
    for (std::uint32_t i = 0; i < varyings; ++i) {
        outs.push_back(m.Id());
        Emit(m.globals, OpVariable, {tPtrOutVec4, outs.back(), ScOutput});
        Emit(m.annotations, OpDecorate, {outs.back(), DecLocation, i});
    }
    const std::uint32_t tWords = m.Id(), tHeap = m.Id();
    Emit(m.globals, OpTypeRuntimeArray, {tWords, tUint});
    Emit(m.globals, OpTypeStruct, {tHeap, tWords});
    const std::uint32_t tPtrHeap = m.Global(OpTypePointer, {ScStorageBuffer, tHeap}), tPtrWord = m.Global(OpTypePointer, {ScStorageBuffer, tUint});
    const std::uint32_t heap = m.Id();
    Emit(m.globals, OpVariable, {tPtrHeap, heap, ScStorageBuffer});
    const std::uint32_t tRoot = m.Id();
    Emit(m.globals, OpTypeStruct, {tRoot, tUint});
    const std::uint32_t tPtrRoot = m.Global(OpTypePointer, {ScPushConstant, tRoot}), tPtrPcUint = m.Global(OpTypePointer, {ScPushConstant, tUint});
    const std::uint32_t root = m.Id();
    Emit(m.globals, OpVariable, {tPtrRoot, root, ScPushConstant});
    Emit(m.annotations, OpDecorate, {tWords, DecArrayStride, 4});
    Emit(m.annotations, OpMemberDecorate, {tHeap, 0, DecOffset, 0});
    Emit(m.annotations, OpMemberDecorate, {tHeap, 0, DecNonWritable});
    Emit(m.annotations, OpDecorate, {tHeap, DecBlock});
    Emit(m.annotations, OpDecorate, {heap, DecDescriptorSet, 0});
    Emit(m.annotations, OpDecorate, {heap, DecBinding, 0});
    Emit(m.annotations, OpMemberDecorate, {tRoot, 0, DecOffset, 0});
    Emit(m.annotations, OpDecorate, {tRoot, DecBlock});

    const std::uint32_t tFn = m.Global(OpTypeFunction, {tVoid});
    const std::uint32_t main = m.Id();
    EmitString(m.entryPoints, OpEntryPoint, {ModelVertex, main}, "main");
    for (std::uint32_t v : {vertexIndex, position}) { m.entryPoints.push_back(v), m.entryPoints[0] += 1u << 16; }
    for (std::uint32_t v : outs) { m.entryPoints.push_back(v), m.entryPoints[0] += 1u << 16; }
    Emit(m.code, OpFunction, {tVoid, main, 0, tFn});
    Emit(m.code, OpLabel, {m.Id()});
    auto word = [&](std::uint32_t index) { return m.Inst(OpLoad, tUint, {m.Inst(OpAccessChain, tPtrWord, {heap, U(0), index})}); };
    auto add = [&](std::uint32_t a, std::uint32_t b) { return m.Inst(OpIAdd, tUint, {a, b}); };
    auto fl = [&](std::uint32_t index) { return m.Inst(OpBitcast, tFloat, {word(index)}); };
    const std::uint32_t r = m.Inst(OpLoad, tUint, {m.Inst(OpAccessChain, tPtrPcUint, {root, U(0)})});
    const std::uint32_t vi = m.Inst(OpBitcast, tUint, {m.Inst(OpLoad, tInt, {vertexIndex})});
    const std::uint32_t at = add(word(r), m.Inst(OpIMul, tUint, {vi, word(add(r, U(3)))}));
    const std::uint32_t w = m.Inst(OpConvertUToF, tFloat, {word(add(r, U(1)))}), h = m.Inst(OpConvertUToF, tFloat, {word(add(r, U(2)))});
    const std::uint32_t nx = m.Inst(OpFSub, tFloat, {m.Inst(OpFMul, tFloat, {m.Inst(OpFDiv, tFloat, {fl(at), w}), F(2.0f)}), F(1.0f)});
    const std::uint32_t ny = m.Inst(OpFSub, tFloat, {m.Inst(OpFMul, tFloat, {m.Inst(OpFDiv, tFloat, {fl(add(at, U(1))), h}), F(2.0f)}), F(1.0f)});
    Emit(m.code, OpStore, {position, m.Inst(OpCompositeConstruct, tVec4, {nx, ny, F(0.0f), F(1.0f)})});
    for (std::uint32_t i = 0; i < varyings; ++i) {
        const std::uint32_t b = add(at, U(2 + 4 * i));
        Emit(m.code, OpStore, {outs[i], m.Inst(OpCompositeConstruct, tVec4, {fl(b), fl(add(b, U(1))), fl(add(b, U(2))), fl(add(b, U(3)))})});
    }
    Emit(m.code, OpReturn, {});
    Emit(m.code, OpFunctionEnd, {});
    return m.Finish();
}

} // namespace

RasterSpirv EmitRasterSpirv(const KernelGraph& program, std::span<const Format> textureFormats, std::uint32_t varyings,
                            const KernelGraph* vertexProgram, bool mesh, std::uint32_t native, std::uint32_t storage, bool points) {
    KernelEmitter fe(program, textureFormats, Format::RGBA32F, true, varyings);
    fe.m_native = native, fe.m_storage = storage;
    if (vertexProgram) { fe.m_flatFrom = vertexProgram->flatFrom; }
    KernelSpirv fragment = fe.Run();
    std::vector<std::uint32_t> vertex;
    if (vertexProgram) {
        KernelEmitter ve = KernelEmitter::Vertex(*vertexProgram, varyings, mesh, textureFormats, storage);
        ve.m_points = points, ve.m_flatFrom = vertexProgram->flatFrom;
        vertex = ve.Run().words;
    } else {
        vertex = RasterVertex(varyings);
    }
    return {std::move(vertex), std::move(fragment.words), std::move(fragment.uniforms)};
}

KernelSpirv EmitKernelSpirv(const KernelGraph& graph, std::span<const Format> inputFormats, Format outputFormat, std::uint32_t storage, bool compute,
                            std::uint32_t native) {
    KernelEmitter e(graph, inputFormats, outputFormat);
    e.m_storage = storage, e.m_compute = compute, e.m_native = native;
    return e.Run();
}

} // namespace macro::gfx

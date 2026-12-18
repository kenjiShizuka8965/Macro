#pragma once
// The GPU heap model shared by the GPU backends (Vulkan, WebGPU, later Metal): what goes where in the one big
// buffer each frame, and the CPU side of the pixel formats. The backends only turn the result into API calls.
//
// Heap (32-bit words): [histories + textures | plan buffers | pending history stores | frame data]
//   - histories and textures persist across frames (HeapState); everything after them is laid out per frame;
//   - frame data = what the CPU writes this frame: uploads, texture updates, parameter blocks, vertices.
// Parameter blocks ("root offset" = the block's word index, given to the shader per dispatch/draw):
//   kernel: [0] out offset [1] out width [2] out height [3] 0, per input i: [4+4i] offset, width, height, 0,
//           then 4 words per uniform slot (KernelUniformTable order)
//   raster: [0] vertex offset (absolute words) [1] target width [2] target height [3] texture offset
//           [4] texture width [5] texture height [6] texture format (0 none, 1 RGBA8, 2 RGBA16F, 3 RGBA32F)
//           [7] filters (bit 0 mag linear, bit 1 min linear), then the vertices (8 floats each)
//   raster program: a kernel's block for its textures and uniforms with [0] vertex offset (absolute words) and
//           [3] vertex stride (2 + 4 * varyings words), then the vertices
//   mesh pass: the same block with [0] = the draw records (absolute), [3] = instanceFloats | vertexFloats << 16, then
//           the records, then the meshes' vertices aligned so that vertex index * vertexFloats is their heap word
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include "Plan.hpp"

namespace macro::gfx {

inline std::uint32_t HeapWordsPerPixel(Format f) { return f == Format::RGBA8 || f == Format::SRGBA8 ? 1u : f == Format::RGBA16F ? 2u : 4u; }
/// Images are at most 16384 x 16384 (Renderer::EndFrame refuses bigger ones), so this fits 32 bits.
inline std::uint32_t ImageWords(const ImageDesc& d) { return d.width * d.height * HeapWordsPerPixel(d.format); }
inline std::uint32_t Align4(std::uint32_t words) { return (words + 3u) & ~3u; } // 16 bytes: RGBA32F texels need it

std::uint16_t FloatToHalf(float f); ///< round to nearest even, like GPUs
const float* SrgbDecodeTable();     ///< 256 linear values of the 8-bit sRGB codes (the format SRGBA8)
std::uint32_t SrgbByte(float linear); ///< nearest 8-bit sRGB code of a linear value
float HalfToFloat(std::uint16_t h);
void PackPixels(Format f, const float* rgba, std::size_t pixels, std::uint32_t* out);
void UnpackPixels(Format f, const std::uint32_t* in, std::size_t pixels, float* rgba);

/// Frame-uniform index for each uniform slot of a kernel's parameter block: Uniform nodes reachable from the root,
/// in node order. Every emitter (SPIR-V, WGSL, ...) reads the slots in this order.
std::vector<std::uint32_t> KernelUniformTable(const KernelGraph& graph);

struct HeapHistory {
    std::uint32_t offset = 0; // words
    ImageDesc desc{};
    bool valid = false;       // false: reads as zeros (first frame, size change)
    std::uint32_t allocated = 0; // words reserved at offset (0: none yet)
};
inline constexpr std::uint32_t kHeapSinkWords = 4;
/// Native textures a backend holds at most (the size of the shaders' texture array); later Filtered ones are Exact.
inline constexpr std::uint32_t kNativeTextureSlots = 1024;
/// A storage buffer (FrameBuilder::Storage) kept in the heap; its data is sent when the version changes.
struct HeapStorage {
    std::uint32_t offset = 0, words = 0, allocated = 0;
    std::uint64_t version = 0;
    bool loaded = false;
};
struct HeapTexture {
    std::uint32_t offset = 0; // words; native textures: the backend's texture index
    ImageDesc desc{};
    std::uint64_t version = 0;
    bool loaded = false;
    bool native = false;      // a native GPU texture (TextureMode::Filtered, HeapState::nativeTextures): no heap room
    std::uint32_t allocated = 0; // heap words reserved at offset (not native)
};
/// A mesh pass's mesh kept in the heap between frames (MeshDraw key != 0), re-sent only when its version changes.
struct HeapMesh {
    std::uint32_t offset = 0, words = 0, vertexFloats = 0; // offset: a multiple of vertexFloats
    std::uint32_t indexOffset = 0, indexWords = 0;          // indexed meshes: the indices after the vertices (0 words: none)
    std::uint32_t allocOffset = 0, allocated = 0;           // the reserved block (offset is aligned inside it)
    std::uint64_t version = 0;
    bool loaded = false;
};
/// Frame data copied into a persistent place at the start of the frame (mesh uploads).
struct HeapCopy { std::uint32_t from = 0, to = 0, words = 0; }; // from: absolute (frame data), to: absolute
/// Caller data that goes as it is into a persistent heap slot (texture words, kept mesh vertices / indices): the
/// backend writes it straight into its upload buffer - no copy in `staged`, no room in the frame part of the heap.
/// `src` is the caller's span, valid until the frame is executed.
struct HeapBulk {
    const void* src = nullptr;
    std::uint32_t words = 0, to = 0;
    std::uint32_t texture = ~0u; ///< a native texture's index (then `to` is unused): its level-0 pixels, desc below
    ImageDesc desc{};
};

/// What outlives a frame: owned by the backend.
struct HeapState {
    std::map<std::string, HeapHistory> histories;
    std::map<std::string, HeapTexture> textures;
    std::map<std::uint64_t, HeapMesh> meshes;
    std::map<std::string, HeapStorage> storage;
    /// The backend draws indexed meshes from the heap (index buffer = the heap). Otherwise indices are expanded here.
    bool indexedMeshes = false;
    /// Words used by histories, textures, kept meshes and storage buffers at the start of the heap. Words 0..3 are
    /// a sink: storage stores / atomics out of range go there (branch-free bounds checks; never read as data).
    std::uint32_t persistentEnd = kHeapSinkWords;
    bool nativeTextures = false;         // the backend makes native textures for TextureMode::Filtered (set it at creation)
    std::uint32_t nativeCount = 0;       // native texture indices handed out
    std::vector<std::uint32_t> freeNative; // native indices given back (ReleaseTexture), used first
    /// Persistent space given back (released or resized textures, meshes, histories, buffers): (offset, words),
    /// sorted, merged; AllocatePersistent takes the first block that fits before growing persistentEnd.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> freeSpace;
};

struct HeapFrame;
/// The frame `frame` will not run (an allocation or submit failed after LayoutHeapFrame): what it marked resident
/// is not, and the histories it marked valid (newlyValid: the backend's list) are not either.
void AbandonHeapFrame(HeapState& state, const HeapFrame& frame, const std::vector<std::string>& newlyValid = {});

struct HeapFrame {
    /// Residency flags this layout set (textures, storage buffers, meshes now "on the GPU"): if the backend abandons
    /// the frame before its uploads run, AbandonHeapFrame clears them so the next frame uploads again.
    std::vector<bool*> madeResident;
    std::vector<std::uint32_t> slotOffset;    ///< per plan buffer slot (textures: their persistent offset)
    std::vector<std::uint8_t> nativeSlot;     ///< per plan buffer slot: a native texture (slotOffset = its index)
    std::vector<std::uint32_t> pendingOffset; ///< per step: HistoryStore needing a pending copy, else ~0u
    std::vector<std::uint32_t> stepData;      ///< per step: its data in `staged` (word index), else ~0u
    std::vector<std::vector<std::uint32_t>> meshFirst; ///< per mesh pass step, per draw: its first vertex index (indexed: the base vertex)
    std::vector<std::vector<std::uint32_t>> meshIndex; ///< per mesh pass step, per draw: heap word of its first index, ~0u = not indexed
    std::vector<HeapCopy> uploads;            ///< copies to make before the frame's steps (meshes)
    std::vector<HeapBulk> bulk;               ///< caller data for persistent slots, uploaded before the steps
    std::uint64_t bulkWords = 0;              ///< upload-buffer room for bulk: each piece rounded up to 4 words
    std::vector<std::vector<std::uint32_t>> owned; ///< bulk data made here (a Filtered texture given as floats, packed)
    std::vector<std::uint32_t> staged;        ///< frame data, copied to the heap at `frameBase`
    std::uint32_t frameBase = 0;
    std::uint64_t heapBytes = 0;              ///< heap size this frame needs
    std::vector<std::uint64_t> readOffset;    ///< per Readback (and read-back Present) step: bytes into the readback area
    std::uint64_t readBytes = 0;
    std::uint32_t texturesUploaded = 0;
    std::uint32_t Root(std::size_t step) const { return frameBase + stepData[step]; } ///< parameter block's word index
};

/// True when raster step i's result is only drawn onto by raster step i + 1, in place (layered 2D drawing): GPU
/// backends then keep the render target between the two - no copy out of it into the heap, no copy back in.
/// `meshes`: also chain consecutive mesh passes that keep the same depth buffer (the backend must then keep the depth
/// attachment and skip per-pass depth barriers inside the chain). Every pass boundary otherwise reloads the base from
/// the heap and copies the target back: ~0.7 ms per pass on an M1 for Sponza's 25 material passes.
bool RasterChainsToNext(const Plan& plan, const FrameBuilder& frame, std::size_t i, bool meshes = false);

/// True when raster step i's image is only presented, with no other raster step before that present (which could
/// reuse its render target): a backend can present straight from the render target and skip copying it into the heap.
bool RasterOnlyPresented(const Plan& plan, std::size_t i);

/// Lays out one frame. `presentReadsBack`: Present steps go to the readback area (no window attached).
HeapFrame LayoutHeapFrame(const Plan& plan, const FrameBuilder& frame, HeapState& state, bool presentReadsBack);

/// Persistent heap space: `words` at a multiple of `align` words, from given-back space first. FreePersistent gives
/// a block back (merged with its neighbours; the end of the persistent part shrinks when it was the last block).
std::uint32_t AllocatePersistent(HeapState& state, std::uint32_t words, std::uint32_t align, std::uint32_t& blockStart, std::uint32_t& blockWords);
void FreePersistent(HeapState& state, std::uint32_t start, std::uint32_t words);
/// Forget a texture / kept mesh (the caller destroyed it): its space is reused. Returns the native index the backend
/// must release, or ~0u. Call between frames.
std::uint32_t ReleaseTexture(HeapState& state, const std::string& name);
void ReleaseMesh(HeapState& state, std::uint64_t key);

/// Upload buffer contents: `staged` at word 0, then each bulk piece at a multiple of 4 words (UploadWords in all).
/// `upload` receives the copies to make into the heap: (upload word, heap word, words), staged first.
std::uint64_t UploadWords(const HeapFrame& h);
/// `textures`: native texture uploads as (upload word, texture index, words) - in the order of their HeapBulk.
void WriteUploads(const HeapFrame& h, std::uint32_t* upload, std::vector<HeapCopy>& copies, std::vector<HeapCopy>* textures = nullptr);
/// Plan slot `slot` may be a native texture on this backend (TextureMode::Filtered, 8-bit, nativeTextures on).
bool NativeTextureSlot(const HeapState& state, const Plan& plan, std::uint32_t slot);
/// Bit i: program input i (s.inputs[i]) is a native texture - what the emitters sample with the hardware.
std::uint32_t NativeInputMask(const HeapFrame& h, const Step& s, std::size_t inputs);
/// For backends that send only `staged`: moves the bulk pieces into it (as `uploads`; heapBytes grows to match).
void InlineBulk(HeapFrame& h);

} // namespace macro::gfx

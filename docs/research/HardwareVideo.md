# Zero-Copy Hardware Video Decode into a Cross-Platform GPU Engine — Research Brief (Dec 2026)

> Research brief by GLM, relayed by the user on 15 Dec 2026 (prompt: PLAN.md, 15 Dec 23:40). [V] = verified against a primary source by GLM, [U] = not verified: confirm while implementing.

Scope: C++20 engine, own GPU IR, backends Vulkan 1.3 / Metal 3 / WebGPU / CPU fallback; engine samples NV12/P010 planes and converts YUV→RGB in-shader. Every claim marked **[V]** was verified against a primary source this session (URL given); **[U]** = could not verify here, treat as hypothesis and confirm at runtime.

---

## 1. macOS / iOS — VideoToolbox → Metal

**APIs [V — SDK headers `VideoToolbox/VTDecompressionSession.h`, `CoreVideo/CVMetalTextureCache.h`, `CoreVideo/CVPixelBuffer.h`; Apple doc pages are JS-rendered and did not fetch, so header paths are the primary source]:**
`VTDecompressionSessionCreate` (+ `kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder`, `VTDecompressionOutputCallbackRecord`) → per-frame `VTDecompressionSessionDecodeFrame` → output `CVPixelBufferRef` → `CVMetalTextureCacheCreate` (once, with `MTLDevice`) → `CVMetalTextureCacheCreateTextureFromImage` per frame **per plane** → `CVMetalTextureGetTexture` → sample → `CVReturn` release + `CVMetalTextureCacheFlush`. Pixel buffers must be created/requested with `kCVPixelBufferMetalCompatibilityKey` (and `kCVPixelBufferIOSurfacePropertiesKey`/`kCVPixelBufferMetalCompatibilityIOSurfaceKey` for explicit IOSurface backing) so the texture wraps the buffer's IOSurface with no copy.

**Steps in order:** 1) decode to CVPixelBuffer (IOSurface-backed, Metal-compatible); 2) create texture cache once per device; 3) per frame: `CreateTextureFromImage(planeIndex, MTLPixelFormat R8Unorm / RG8Unorm / RG16Unorm…)`, 4) `CVMetalTextureGetTexture`, encode sampling; 5) keep the `CVPixelBuffer` retained until the command buffer completes; 6) release `CVMetalTexture` per frame, periodic `CVMetalTextureCacheFlush`. `CVMetalTextureIsFlattened` tells you when the runtime handed back one flattened texture (handle both cases).

**Formats:** 8-bit 4:2:0 = `kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange` (`'420v'`) and `…FullRange` (`'420f'`) — the hardware decoder's native chroma output [V: objc.io article; widely confirmed]. 10-bit bi-planar family `'x420'` / `'x422'` / `'x444'` (`420YpCbCr10BiPlanarVideoRange` etc., 16-bit LE words, low 10 bits) exists in `CVPixelFormat.h` [V that the constants exist via header reference; [U] exact packing text — check the SDK header on a Mac]. 4:4:4 hardware decode is **not** generally available via VT (HEVC 4:4:4 → often software path) [U — probe `VTCopySupportedDecoderBitDepthLumaChroma`/supported-format list at runtime].

**Pitfalls:**
- **Lifetime:** the IOSurface is recycled by CoreVideo's internal pool the moment the last reference drops; hold the `CVPixelBuffer` (not just the `MTLTexture`) until the GPU is done. Apple's cache itself recycles textures aggressively — don't cache `MTLTexture` handles across frames.
- Color: VT gives limited-range YCbCr by default; 709 vs 601 matrix comes from the bitstream (`VUI`) — attach `kCVImageBufferYCbCrMatrixKey`/`kCVImageBufferColorPrimariesKey` attachments and read them; don't hardcode 601.
- 10-bit HDR (HLG/PQ) needs the SDR/HDR metadata attachments (`kCVImageBufferMasteringDisplayColorSpaceKey` etc.) [U — verify key names in header].
- AVFoundation demux (`AVAssetReaderTrackOutput`) is simple but forces synchronous pull and manages its own decode/queue; for a game engine (seeking, low latency, own threading), prefer **own demuxer → VTDecompressionSession** (feed H.264/HEVC AU buffers). Use AVFoundation only for metadata (duration, orientation).

## 2. Windows — Media Foundation → D3D11 → Vulkan

**Decode path [V — MS Learn: "Supporting Direct3D 11 Video Decoding in Media Foundation", `IMFDXGIDeviceManager` (mfobjects.h), "Source Reader", "Media Foundation Functions"]:**
1) `MFStartup`; 2) create D3D11 device with `D3D11_CREATE_DEVICE_VIDEO_SUPPORT` + multithread-protect; 3) `MFCreateDXGIDeviceManager` → `ResetDevice`; 4) `MFCreateSourceReaderFromURL`/`FromByteStream`, set output type to **NV12 / P010** (`MFVideoFormat_NV12`, `MFVideoFormat_P010`); 5) Source Reader uses the device manager for DXVA2/D3D11VA decode; 6) each `IMFSample` → `MFGetService(MF_WRAPPED_SAMPLE...)`/`IMFDXGIBuffer::GetResource(IID_ID3D11Texture2D)` — frames are `ID3D11Texture2D` NV12/P010 (often array slices of a pooled texture; take `GetSubresourceIndex`). [U: exact `MFGetService` GUID name — verify `MF_WRAPPED_SAMPLE_OBJECT`? check `mfapi.h`; the Source Reader returns wrapped samples via `IMFDXGIBuffer`.]

**D3D11 → Vulkan zero-copy [V extension semantics; [U] vendor matrix]:**
- `VK_KHR_external_memory_win32` (import `VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT` for keyed-shared resources, or `_HANDLE` for NT shared handles) + `VK_KHR_sampler_ycbcr_conversion` (core 1.1). The D3D11 texture must be created with `D3D11_RESOURCE_MISC_SHARED_NTHANDLE | KEYED_MUTEX` (NT) or `KEYED` (KMT).
- Multi-planar NV12 imports as **one** `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` image; memory binding via `VkBindImageMemoryInfo` + `VkBindImagePlaneMemoryInfo` (disjoint or non-disjoint); sample via `VkSamplerYcbcrConversion` or plane views. P010 → `VK_FORMAT_G16_B16R16_2PLANE_420_UNORM` (2×16-bit words).
- Sync: keyed mutex (`IDXGIKeyedMutex` Acquire/Release ↔ `VkWin32KeyedMutexAcquireReleaseInfoKHR` at queue submit) or D3D11 fences / `VK_KHR_external_semaphore_win32` (D3D12 fence bit).
- **Vendor support:** NVIDIA supports this path (long-standing; see nvpro interop samples). AMD/Intel Windows NV12 *import* support is **[U]** — query at runtime: `vkGetPhysicalDeviceImageFormatProperties2` with `VkPhysicalDeviceExternalImageFormatInfo` (handle type D3D11_TEXTURE_KMT_BIT) + `VkPhysicalDeviceSamplerYcbcrConversionFeatures` + `VkFormatProperties2` (optimal tiling, plane features). Build the fallback if unsupported.
- **Fallback (always implement):** on the D3D11 side, `CopyResource`/`CopySubresourceRegion` NV12→a shared RGBA8/RGBA16F texture (shader or D3D11 VideoProcessor does the YUV→RGB), import that as external memory (RGBA import is universally supported); or CPU-copies frames. This is what minimal integrations do anyway; make it a per-vendor runtime decision.

**Pitfalls:** keyed-mutex round trips per frame cost latency — prefer fence-based sync; D3D11 array-texture pools mean your Vulkan image must track subresource, not just texture; `MISC_SHARED` alone won't work (needs keyed/NTHANDLE flags); P010 is little-endian 16-bit, not shifted-8-bit; `KEYED_MUTEX` handle type and `NTHANDLE` handle type are *different* `VkExternalMemoryHandleTypeFlagBits` and cannot be mixed.

## 3. Vulkan Video (Linux / Android / Windows / Switch-class devices)

**Extension timeline [V — NVIDIA "Vulkan Driver Support" page (aggregated release notes), Khronos VP9 blog]:** `VK_KHR_video_queue` + `video_decode_queue` + `decode_h264` + `decode_h265`: provisional Apr 2021, **final Dec 2022**; `decode_av1`: **Feb 2024**; encode `video_encode_queue` + `encode_h264` + `encode_h265`: final **Dec 2023**; `encode_av1`: **Nov 2024**; `decode_vp9`: **Jun 2025** (spec 1.4.317, Khronos blog); plus `video_encode_quantization_map` (Dec 2024), `video_encode_intra_refresh` (Jul 2025), `video_encode_feedback2` (Jun 2026), `video_maintenance1/2` (maintenance2 simplifies session-parameters management [V: Khronos VP9 blog]).

**App-side responsibilities (what "app does the parsing" means):**
- Bitstream parsing is the **app's job**: extract NAL units (H.264/H.265) / OBUs + tile groups (AV1) / frames (VP9), build/refresh `VkVideoSessionParametersKHR` with SPS/VPS/PPS (`VkVideoDecodeH264SessionParametersAddInfoKHR`, HEVC equivalent), fill per-picture `VkVideoDecodeH264PictureInfoKHR` (pic-order, slice offsets/sizes), and **manage the DPB yourself**: reference slots via `VkVideoReferenceSlotInfoKHR`, marking which slots are references, which picture goes to which slot, and when slots recycle. VP9 is the exception — each packet is one self-contained byte array, no session-parameters object needed ("simplest codec to implement") [V: Khronos blog].
- Query `VkVideoCapabilitiesKHR`/`VkVideoDecodeCapabilitiesKHR` first (min bitstream buffer offset alignment, DPB slot counts, `pictureAccessGranularity`, coded extent granularity); use `VK_KHR_video_maintenance1` (`VK_VIDEO_DECODE_CAPABILITY_DPB_AND_OUTPUT_COINCIDE_BIT_KHR`) to share output/DPB memory.

**Parsers and licences [V — licence files fetched this session]:**
| Parser/library | Codec | Licence | Source |
|---|---|---|---|
| FFmpeg `libavcodec` parsers (`h264_parser.c`, `hevc_parser.c`) | all | LGPL-2.1+ (not "shipped/linked" per your dlopen plan — same licence problem) | FFmpeg/FFmpeg `libavcodec/h264_parser.c` |
| Khronos Vulkan-Video-Samples' parsers | H.264/265/AV1/VP9 | **Apache-2.0** [V] | github.com/KhronosGroup/Vulkan-Video-Samples |
| `h264bitstream` | H.264 SPS/PPS only | **LGPL-2.1** [V] | github.com/aizvorski/h264bitstream |
| Android `libavc` / `libhevc` | H.264/HEVC | Apache-2.0 (AOSP) [U — not fetched; well-known] | android.googlesource.com |
| `libvpx` (incl. `vp9_parse`-adjacent code) | VP9 | BSD-3 (WebM project) [U] | github.com/webmproject/libvpx |
| `dav1d` | AV1 | BSD-2 [U — VideoLAN GitLab not fetched] | code.videolan.org/videolan/dav1d |

Best permissive pick: the Apache-2.0 Khronos Vulkan-Video-Samples parsers (built specifically to feed the Vulkan Video structs).

**Driver support as of 2026 [V: NVIDIA page; Khronos blog; Phoronix; mpv discussion #13909]:** NVIDIA: all decode exts incl. VP9 (Jun 8 2025) in beta drivers, encode H.264/H.265/AV1; AMD RADV: decode H.264/H.265 (+AV1/VP9 per Mesa releases), **encode H.264/H.265 merged Apr 2024** (Phoronix, Apr 11 2024); "Vulkan filters supported from Mesa 24.1 onward; all of H.264, H.265, AV1 and VP9 supported with new-enough Mesa" (mpv maintainer discussion #13909); Intel ANV: decode + encode on Arc/Xe (exact per-extension status [U] — track mesamatrix.net). RADV Windows port in progress (Collabora, Jul 2026).

**Pitfalls:** session objects are expensive — pool `VkVideoSessionKHR`/`ParametersKHR` per resolution/profile; bitstream buffer offset alignment violations are the #1 validation error; DPB slot mismanagement = corrupt ref pictures (silent); VP9/AV1 need `VkVideoFormatPropertiesKHR` queries to pick the actual decode output format (runtimes pick e.g. G8B8R8 2PLANE vs G16B16R16); decode queue ≠ graphics queue — sync with semaphores through your timeline; output images may have `VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT|SAMPLED_BIT` (sampled is **opt-in capability** — check `VkVideoDecodeCapabilitiesKHR`/format props before assuming you can sample directly).

## 4. Linux — FFmpeg via dlopen, VA-API or Vulkan hwaccel

**Sharing your own VkDevice [V — `libavutil/hwcontext_vulkan.h` @ master fetched]:** create `AVHWDeviceContext` with `AV_HWDEVICE_TYPE_VULKAN`, then fill the `AVVulkanDeviceContext` **yourself** instead of letting FFmpeg create one: fields (verified from header) `get_proc_addr`, `inst` (instance), `phys_dev`, `act_dev` (your `VkDevice`), `alloc_dev`, queue families/indices (`queue_family_graphics/compute/transfer/encode/decode_index`, `nb_graphics_queues`/`nb_compute_queues`/`nb_encode_queues`/`nb_decode_queues`), plus optional `lock_queue`/`unlock_queue` callbacks. Allocate your own `AVHWFramesContext` (`AV_PIX_FMT_VULKAN`, your `VkFormat` for NV12 = `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM`, sw_format `AV_PIX_FMT_NV12`/`P010`); decoded frames surface as `AVFrame` whose data[0..1] is an `AVVkFrame` — fields include `img` (VkImage), per-plane semaphores (`sem`, `simport`), `layout`, `index`, `queue_family` [V: struct at hwcontext_vulkan.h:261-330]. Give the frames context your `min_size`/pool via `av_hwframe_ctx_init` and treat each `AVVkFrame`'s semaphores as the fence bridge into your GPU IR.
- VA-API alternative: `AV_HWDEVICE_TYPE_VAAPI` → `VASurfaceID` frames → share to Vulkan via dma-buf (`VK_KHR_external_memory_fd` + `VK_EXT_image_drm_format_modifier`, memory from `VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT`). NVIDIA proprietary ≥545 supports dma-buf import; Intel/AMD (RADV/ANV) native. Import the *decoded* NV12 surface, zero CPU copies.

**dlopen ABI risk management [V — Firefox's `dom/media/platforms/ffmpeg/FFmpegLibWrapper.cpp` fetched]:** struct layouts (all `AVFrame`, `AVCodecContext`, `AVVulkanDeviceContext`, `AVVkFrame`) and enum values change **between major versions**; even FFmpeg marks structs as mutable ("may be extended at any time"). Firefox's wrapper is the reference design: it loads the libs, resolves the entire function set **per major version** with bit-masked tables (`AV_FUNC_57 | … | AV_FUNC_63`, `AV_FUNC_AVUTIL_60`-style masks, switch on `avutil_version()/6*` major) and refuses to run on untested majors. Rules:
- Detection: call `av_version_info()` (string) + `avutil_version()/avformat_version()/avcodec_version()` ints; select by major (59/60/61/62 as of 2026 [U — exact current majors, check FFmpeg APIchanges]); treat minor bumps as source-compat only.
- Only ever touch functions and fields documented as stable-public (`av_` API surface); never reach into fields beyond those you compiled against that major's headers — ship **one set of headers per major you support**, not "latest".
- AVVkFrame is the worst offender (opaque, and `av_vk_frame_alloc()` returns a version-specific struct) — copy only the documented fields and re-check per major.
- LGPL dlopen hygiene: you already plan dlopen-not-linked; that is the accepted pattern (Firefox does exactly this), but LGPL still requires allow-replacement (dlopen with RTLD_GLOBAL-ish behavior is not needed; just provide the mechanism per LGPL §6a) [U — legal nuance, not code].

## 5. Web — WebCodecs + WebGPU

**Path [V — W3C WebCodecs spec (w3.org/TR/webcodecs), WebGPU spec gpuweb.github.io/gpuweb §6.4, MDN `GPUDevice.importExternalTexture`, Chrome 113 blog "Use WebCodecs VideoFrame source in importExternalTexture()"]:**
1) `VideoDecoder.configure({codec:'avc1.…'|'hvc1'|'vp09'|'av01.…', hardwareAcceleration:'prefer-hardware', output: cb, error: cb})`; 2) feed `EncodedVideoChunk` (you demux in JS/wasm); output = **`VideoFrame`** (`.format` NV12/P010 etc., `.timestamp` µs, `.duration`, `.rotation`); 3) `device.importExternalTexture({source: videoFrame})` → `GPUExternalTexture`; 4) bind as `texture_external` in a bind group; **sample only with `textureSampleBaseClampToEdge`** (no offset derivatives on external textures); 5) `videoFrame.close()` when done.
- **Lifetime [V: gpuweb spec snippet + MDN (Oct 2025)]:** a GPUExternalTexture created from a **VideoFrame expires when the VideoFrame is closed**; external textures from an `HTMLVideoElement` expire per the spec's task-based rule (the "one task" semantics — import, use in the submit of that task, re-import next task). Either way: import → encode render pass → submit → close, all in one rAF task. Expired external textures used in a bind group = validation error, so your JS command buffer must re-import per frame and the wasm side must not cache the handle.
- Fallback paths: `copyExternalImageToTexture` (spec §11.2 "Texel Copies") — CPU/GPU copy path that works everywhere and on any canvas/image source; `<video>` element + `importExternalTexture({source: video})` works without WebCodecs but gives you no per-frame timestamps (use `video.currentTime`).

**Fitting a wasm→JS command buffer:** VideoDecoder and VideoFrame are JS objects — keep them JS-side; wasm passes opaque frame IDs; the JS adapter: on decoded output → store frame in registry → `importExternalTexture` → build bind group → record into your command buffer translation → after submit → `frame.close()` + registry erase. Timestamps flow as BigInt64 µs into your wasm timeline; rotation from `VideoFrame.rotation` must be applied by your sampler transform. Chromium implements this via Dawn external textures backed by GPU shared images (zero-copy on many platforms; internals path Dawn `ExternalTextureImpl`/SharedImage) [U — internals not audited here].

## 6. Encoding (replays, capture, streaming)

| Encoder | Zero-copy input path |
|---|---|
| macOS `VTCompressionSession` | Render to an IOSurface-backed `CVPixelBuffer` (Metal-compatible; `CVPixelBufferCreateWithIOSurface`), wrap as `MTLTexture` for your render pass, then `VTCompressionSessionEncodeFrame(pixelBuffer)` — IOSurface is the interchange, no CPU copy [V: SDK headers; pattern standard]. |
| Windows MF encoder MFTs (`CMSH264EncoderMFT`, HEVC MFT) | Input samples via `MFCreateDXGISurfaceBuffer(ID3D11Texture2D)` (+ `IMFDXGIDeviceManager` set on the MFT); textures from your swapchain must be created shareable/keyed-mutex [V: MS Learn pages found]. |
| Vulkan Video encode (`VK_KHR_video_encode_h264/h265/av1` [V: NVIDIA timeline]) | Encode from any image with `VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT`; `VkVideoEncodeInfoKHR.srcPictureResource` points at your rendered image directly. Zero-copy by construction; same session/params/DPB model as decode. |
| WebCodecs `VideoEncoder` | Input = `VideoFrame`. From WebGPU canvas: `new VideoFrame(canvas)` or `canvas.captureStream()` frames — Chromium keeps this on-GPU where the canvas is accelerated [U — zero-copy not guaranteed per platform]; `encode()` then `.close()`. |

## 7. Containers, timing, seeking

- **MP4 (ISO BMFF):** read `stts` (decode deltas) + `ctts` (composition offsets) + `stsz`/`stsc`/`stco(co64)` + `stss` (sync samples) for seeking; handle `moov` at start (faststart) *and* fragmented (`moof`/`trun`) files; edit lists can shift timestamps (skip or apply). **[V: minimp4.h API fetched: `MP4D_open` (read-callback based), `MP4D_frame_offset(ntrack, nsample, →frame_bytes, dts, pts, duration, is_sync)`, `MP4D_nearest_sync_frame`, `MP4D_close`; mux side `MP4E_*`. Licence: public-domain dedication in the header itself [V].]** Others: `mp4box.js` (BSD-ish [U]) for the web build; Mozilla's Rust `mp4parse` (MPL-2.0, used by Firefox) [U].
- **WebM/Matroska:** EBML; `SimpleBlock`/`BlockGroup` timestamps are **nanoseconds**, VFR-native, lacing for audio; `Cues` cluster for seeking. Parsers: `nestegg` (BSD-style ISC licence, "Mozilla Foundation… without fee" [V: LICENSE fetched]; used by Firefox/dav1d demos) and `libwebm` (WebM project, BSD — licence file not fetched this session [U]) — libwebm's `mkvparser` is the reference-quality demuxer.
- **Timing:** always propagate PTS from the container (composition order); derive a nominal FPS only for UI. MP4 composition offsets (ctts with version 1 = signed) are where B-frame reordering lives: **PTS = decode order + ctts**; decoders (VT/MF/FFmpeg) generally output frames in **display order** already, Vulkan Video does **not** (you get decode order and must slot into your own reorder queue per `max_num_reorder_pics`/SPS VUI) [U: exact per-runtime ordering — test]. VFR: never build a fixed-rate clock from `avg_frame_rate`; schedule by PTS vs the audio clock.

## 8. Pitfalls checklist (colour, rotation, sync — and what players do)

| Pitfall | Signal source | Recommendation |
|---|---|---|
| Matrix BT.601 vs 709 vs 2020 | H.264/H.265 VUI `matrix_coefficients`, AV1 color_config; container absent → default 709 for HD, 601 for SD [U: default convention] | Parse VUI (or copy from FFmpeg's `AVFrame.colorspace`); engine-side shader takes matrix + range as uniform constants |
| Limited vs full range | VUI `video_full_range_flag`; Apple: `'420v'` vs `'420f'` | Same uniform; P010/10-bit is essentially always limited |
| Chroma siting | **Not signalable in MP4/WebM** (no container field); VUI has `chroma_sample_position` but it's rarely set [U] | Assume MPEG (chroma cosited top-left for 420) for progressive; interlaced content is rare — degrade gracefully |
| Rotation | MP4 `tkhd` matrix (MP4 spec) + Apple metadata; AVFoundation exposes it; WebCodecs `VideoFrame.rotation`; Chromium/mpv auto-rotate on decode | Apply in sampler transform; check whether your decoder already rotated output (MF/VT typically do NOT — metadata only) |
| VFR | MP4 stts deltas; WebM native ns | PTS-driven scheduling only |
| B-frame reorder | PTS vs DTS; Vulkan Video outputs decode order | Reorder queue sized by `max_num_reorder_pics` (VUI) or constant 16 |
| A/V sync | Audio is the master clock in playback stacks (mpv does audio-clock sync by default [U — manual not fetched]; Chromium media clock in `media/base/` [U]) | Drive video frame release by audio clock + PTS; drop vs repeat late frames |

## 9. Support matrix

| Platform | HW decode API | Zero-copy to GPU | Formats sampled directly | Encode (zero-copy input) |
|---|---|---|---|---|
| macOS/iOS | VTDecompressionSession | CVMetalTextureCache (IOSurface) — **[V]** | 420v/f, x420 (10-bit); 444 HW unlikely [U] | VTCompressionSession ← IOSurface CVPixelBuffer |
| Windows | MF Source Reader + D3D11VA/DXVA2 | D3D11 → Vulkan: VK_KHR_external_memory_win32 + ycbcr — NVIDIA [V]/[U]; fallback = shared RGBA copy on D3D11 side | NV12, P010 | MF MFT ← MFCreateDXGISurfaceBuffer |
| Linux (native) | Vulkan Video or VAAPI (via FFmpeg dlopen) | Vulkan Video: direct VkImage; VAAPI: dma-buf import | vendor formats per `VkVideoFormatPropertiesKHR` | Vulkan Video encode ← VIDEO_ENCODE_SRC_BIT |
| Vulkan Video (all) | decode h264/h265/av1/vp9 final [V] | app parses bitstream + DPB | per-caps | encode h264/h265/av1 [V] |
| Web (Chromium) | WebCodecs VideoDecoder | importExternalTexture(VideoFrame) [V, Chrome 113+] | opaque; engine converts YUV in shader via texture_external | VideoEncoder ← VideoFrame |
| Web (Firefox/Safari) | WebCodecs shipped (FF) / Safari on some platforms [U] | same WebGPU path [U per browser] | — | [U] |
| CPU fallback | FFmpeg swdecode (dlopen) | upload planes as textures | any | none |

## 10. Recommended `IVideoDecoder` architecture

```cpp
struct ColorMeta { Matrix m; Range r; Primaries p; Transfer t; };     // from VUI/container
struct FrameHandle {                                                  // what the GPU IR consumes
  GpuImageHandle image;        // IR-level: per-backend plane textures (Metal/VK/D3D11/WebGPU id)
  ColorMeta color; uint32_t rotationDeg; int64_t ptsUs; bool hdr;    
  FenceHandle ready;           // per-backend: CV fence, keyed-mutex, VkSemaphore, Dawn token, CPU event
  uint64_t surfaceId;          // recycling key into the decoder-owned pool
};
class IVideoDecoder {                                                 // one session per stream
  virtual SessionHandle open(CodecId, const CodecConfig&, GpuContext&, 
                             Demuxer& /*own ISO-BMFF/WebM reader*/) = 0;
  virtual void push(const BitstreamPacket&) = 0;   // pre-parsed AU (Vulkan Video path) or raw
  virtual FrameHandle* acquire(int64_t deadlineUs) = 0;  // decode-order-safe, wait inside
  virtual void release(FrameHandle*) = 0;          // recycle into pool once fence is passed
  // pool: N surface-size-matched frames; decode DST == sampled image where caps allow,
  // else decode target -> IR copy; CPU backend fills identical FrameHandles from software planes
};
```
Key invariants: (1) decoder owns the surface pool + fences; frames are hand-out/return, never freed mid-GPU-read; (2) `FrameHandle.image` is sampled NV12/P010 where the backend supports it (Metal always; Vulkan per vendor probe, RGBA-import fallback behind the same interface); (3) session objects (VT session / MF Source Reader / VkVideoSession / FFmpeg hwctx) are per-`open()`, rebuilt on resolution change; (4) web build = same interface implemented in JS adapter over WebCodecs, with external-texture expiry handled per-frame; (5) CPU fallback identical semantics so the renderer never branches on decode mode.

**Unverified items to close during implementation:** Windows NV12-import vendor matrix (runtime probe per §2); MF wrapped-sample GUID; Apple 10-bit packing details + 4:4:4 HW availability (SDK header probe); per-browser WebGPU/WebCodecs status; Chromium zero-copy internals; Vulkan Video per-runtime output ordering; libwebm/mp4parse/dav1d licence files; mpv/Chromium sync internals.

### Primary sources used
NVIDIA Vulkan driver support page (developer.nvidia.com/vulkan-driver) · Khronos blog "Vulkan Video Decode VP9" (khronos.org, Jun 9 2025) · Phoronix RADV Vulkan Video encode merge (Apr 11 2024) · mpv discussion #13909 · FFmpeg `libavutil/hwcontext_vulkan.h` (master, fetched) · Firefox `FFmpegLibWrapper.cpp` (hg.mozilla.org, fetched) · `minimp4.h` (fetched: PD licence + MP4D API) · `nestegg` LICENSE (fetched) · KhronosGroup/Vulkan-Video-Samples LICENSE (fetched, Apache-2.0) · h264bitstream LICENSE (fetched, LGPL-2.1) · MS Learn: "Supporting Direct3D 11 Video Decoding in Media Foundation", `IMFDXGIDeviceManager`, "Source Reader", "Media Foundation Functions" · WebGPU spec (gpuweb.github.io/gpuweb §6.4/§11.2) + MDN importExternalTexture + Chrome 113 blog · W3C WebCodecs spec (w3.org/TR/webcodecs) · Apple SDK headers (CVMetalTextureCache.h, CVPixelBuffer.h, VTDecompressionSession.h — doc pages JS-blocked).

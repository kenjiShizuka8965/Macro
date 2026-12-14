# Audit status (docs/audit/2026-12-14-glm-audit.md)

Each finding was checked against the code before fixing. Fixed (14 Dec):

| ID | Fix |
|---|---|
| F-001 | .hrir: 64-bit size maths, 16 M sample cap, rate cap, Read() results checked; regression test with the wrapping header |
| F-005 | Fft refuses non-power-of-two sizes (Size() 0, transforms no-op); PartitionedConvolver rounds blocks up (192 -> 256); test |
| F-006 | glTF accessors: stride <= 256, offset checked, bounds in 64-bit; count x components capped; sparse count <= count, 64-bit bound |
| F-007 | gfx Renderer::EndFrame refuses frames with images over 16384 x 16384 (heap layout counts 32-bit words) |
| F-011 | WebGPU timings loop bounded by the returned word count and the buffer |
| F-016 | GL UpdateVertices refuses more vertices than the mesh was created with |
| F-017 | GL joint upload clamped to view.joints; gfx skinning falls back to the bind pose when out of range |
| F-020 | host: executable directory from the OS (/proc/self/exe, GetModuleFileNameW, _NSGetExecutablePath), not argv[0] |
| F-022 | check.sh smoke server binds 127.0.0.1 |
| F-025 | Replay: at most 4096 chunks per frame (memory was already bounded by the file size) |
| F-026 | Fluent parser: placeables nested at most 32 deep |
| F-027 | DirectoryMount::Read: size from the opened file, 1 GiB cap (256 MiB on 32-bit) |
| F-028 | AcousticScene::AddMesh skips triangles with out-of-range indices (materials are never empty: a default exists) |
| F-036 | Terminal title: control bytes replaced before the OSC |
| F-054 | Replay fixedHz must be 1..1000 (NaN rejected) |
| F-056 | VBAP: coincident speakers share equally instead of dividing by ~0 |
| F-069 | shot.sh tag sanitised |

Fuzzing: tests/fuzz_parsers.cpp now also feeds the .hrir and Fluent parsers (UBSan + hardened libc++): 300 000 inputs, no crash.
Next: Phase 2 (Vulkan / OpenXR result checks), F-019 (audio node teardown race), F-038..F-040 (per-frame allocations),
F-048 (sanitizers in Debug), F-024 (job handle double Wait).

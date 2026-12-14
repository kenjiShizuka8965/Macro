# MacroEngine — Compilation Speed Improvements

**Context:** Based on `zig build -Doptimize=fast --time-report` output showing 58 steps, ~370s total compile time across 22 targets.
**Date:** 2026-12-14

---

## Diagnosis: where the time goes

From the `--time-report`, mapping compile times to their root causes:

| Step | Time | Root cause |
|---|---|---|
| `macro_audio` (38s) | **`miniaudio.h` is 96,949 lines** compiled via the 2-line `miniaudio_impl.c` shim | Single-TU amalgamation tax |
| `gltf_info` (37s) | 72-line `.cpp` but links `macro_core` (40+ object files); likely link/symbol-resolution overhead under `-O3` | Anomaly — see below |
| `macro_gfx` (31s) | `VulkanBackend.cpp` 1,516 lines + `SoftwareKernels.cpp` 858 + `MetalBackend.cpp` 788 + `SpirvEmitter.cpp` 621, all heavy-template C++ under `-O3` | Genuine code volume |
| `macro_physics3d` (31s) | Box3D: **54 vendored .c files** compiled from source every clean build | Vendored-from-source tax |
| `macro_vr` (30s) | OpenXrVr.cpp 886 lines + **15 OpenXR loader C++ files + jsoncpp** compiled from source | Vendored-from-source tax |
| `macro_physics` (30s) | Box2D: **41 vendored .c files** compiled from source every clean build | Vendored-from-source tax |
| `macro_runtime` (29s) | 6 files, 1,503 lines — Engine.cpp (573) is the bulk; `-O3` on template-heavy code | Genuine |
| `macro_platform` (25s) | **`RGFW.h` is 17,493 lines** compiled via the 14-line `rgfw_impl.c` shim + `TerminalWindow.cpp` 681 | Single-TU amalgamation tax |
| `macro_core` (18s) | 8,187 lines across 40+ files | Reasonable |
| `macro_input` (17s) | **`minigamepad.h` is 5,269 lines** via 6-line shim | Single-TU amalgamation tax |

### The three structural problems

1. **Vendor single-TU amalgamation shims** (`miniaudio_impl.c`, `rgfw_impl.c`, `stb_impl.c`, `stb_media_impl.c`, `minigamepad_impl.c`) force the entire vendor header to be parsed and compiled in one translation unit. miniaudio alone is 97k lines. These five shims total ~135k lines of header expansion, compiled every clean build, and they're coupled into the module build so a one-line change to engine code can invalidate them.

2. **Box2D (41 .c files) + Box3D (54 .c files) + OpenXR loader (15 C++ files) + jsoncpp (3 files)** — ~113 stable vendored source files compiled from source on every clean build. They almost never change, but they're rebuilt whenever the build cache is busted (flag change, Zig upgrade, `rm -rf zig-cache`).

3. **`-Doptimize=fast` (ReleaseFast = `-O3`)** on every target including dev builds. `-O3` is expensive on template-heavy C++ (Vulkan, ECS, std::unordered_map). Your `cpp_flags` also include `-fno-sanitize=undefined` globally (as flagged in the code audit, F-048) — flipping that is both a correctness win and a compile-speed win (UBSan instrumentation adds compile time).

---

## Quick wins (do today, no code changes)

### 1. Use `Debug` for iteration, `fast` only for release

```bash
zig build -Doptimize=Debug          # development: -O0, no inlining, ~2-3x faster compile
zig build -Doptimize=ReleaseSafe    # if you want optimised + checks
zig build -Doptimize=fast           # only for final release/testing
```

Expect 2-3x improvement on the heavy-template modules (gfx, runtime, core).

### 2. Enable ccache as an outer wrapper around Zig's C++ driver

```bash
sudo apt install ccache
# Tell Zig's clang frontend to route through ccache
export CC="ccache zig cc"
export CXX="ccache zig c++"
zig build -Doptimize=fast
```

Zig's own cache handles clean builds well, but ccache survives across `rm -rf zig-out` / Zig version bumps / flag toggles. On a second build, the 113 vendored source files + the 5 amalgamation shims come back instantly. This is the single highest-leverage change.

### 3. Don't build every app when you only need one

Your `build.zig` always builds all 22 targets. If you're iterating on the host, you don't need `model_viewer`, `audio_lab`, `ui_demo`, `gfx_crt_demo`, `gfx_raster_bench`, and `gltf_info` rebuilt each time. Add a `--app` option or just comment out the unused `installArtifact` calls during dev. That alone saves the ~37s `gltf_info` step and ~25s of the other demos.

### 4. Parallelism check — confirm Zig is using all cores

```bash
nproc                                  # how many cores you have
zig build -Doptimize=fast -j$(nproc)   # explicit job count
```

Zig defaults to CPU count, but if you're in a container with cgroup-limited CPUs, `nproc` may report more than you actually have. Check with `cat /sys/fs/cgroup/cpu.max` (cgroups v2) — if it's lower than `nproc`, use that number for `-j`.

---

## Medium-term fixes (build.zig changes)

### 5. Split the vendor amalgamation shims into their own cached static libraries

The pattern today couples `miniaudio_impl.c` into `macro_audio`, so the 97k-line header gets re-parsed whenever any audio source file changes (because the module rebuilds). Instead, build each vendor amalgamation as its own tiny static lib that only rebuilds when the vendor header changes:

```zig
// In build.zig, before the audio module:
const miniaudio_lib = staticLib(ctx, "vendor_miniaudio");
miniaudio_lib.root_module.addIncludePath(b.path("vendor/miniaudio"));
miniaudio_lib.root_module.addCSourceFiles(.{
    .root = b.path("modules/audio/src/miniaudio"),
    .files = &.{"miniaudio_impl.c"},
    .flags = &c_flags,
});
b.installArtifact(miniaudio_lib);
// then: audio.root_module.linkLibrary(miniaudio_lib);
```

Do the same for `stb_impl.c` → `vendor_stb`, `rgfw_impl.c` → `vendor_rgfw`, `stb_media_impl.c` → `vendor_stb_media`, `minigamepad_impl.c` → `vendor_minigamepad`. This means a one-line change to `AudioModule.cpp` no longer re-parses 97k lines of miniaudio. Combined with ccache, the vendor shims compile exactly once and never again.

### 6. Pre-build Box2D / Box3D / OpenXR as independent cached libs

Same idea — these are upstream code that changes only when you bump the vendor version. Today they're compiled as part of `macro_physics` / `macro_physics3d` / `macro_vr`, so a change to `Box2DPhysicsWorld.cpp` (your wrapper) can trigger a rebuild of all 41 Box2D .c files if the cache key shifts. Split them out:

```zig
const box2d_lib = staticLib(ctx, "vendor_box2d");
box2d_lib.root_module.addIncludePath(b.path("vendor/box2d/include"));
box2d_lib.root_module.addCSourceFiles(.{
    .root = b.path("vendor/box2d/src"),
    .files = &box2d_sources,
    .flags = &c_flags,
});
b.installArtifact(box2d_lib);
// then: physics.root_module.linkLibrary(box2d_lib);
```

Now `zig build` after editing `PhysicsModule.cpp` skips 41 .c files. With ccache, even a cache wipe is survived.

### 7. Add a precompiled header (PCH) for the core headers

`Gltf.hpp`, `FileSystem.hpp`, `Math3D.hpp`, `Json.hpp`, `Math.hpp`, `Threading.hpp`, `Ecs.hpp` are included (directly or transitively) by almost every engine .cpp. A single PCH cuts the per-file header-parse cost:

```zig
// In build.zig, create a PCH from a header that includes the common set:
const pch = b.addStaticLibrary(.{ .name = "macro_pch", .root_module = newModule(ctx) });
pch.root_module.addIncludePath(b.path("core/include"));
// Compile a PCH: clang -x c++-header core/pch.h -o build/macro.pch
// Then pass -include-pch build/macro.pch in cpp_flags for all engine modules.
```

In practice with Zig's C++ integration this requires a custom build step; the easier alternative is to add `-include macro/core/Gltf.hpp` to `cpp_flags` (forces the header into every TU without PCH — slower than PCH but still avoids re-parsing per file when combined with ccache). The true PCH approach can cut 20-30% off module compile times.

### 8. Drop `-fno-sanitize=undefined` from Debug builds (also audit finding F-048)

```zig
const cpp_flags_base = [_][]const u8{
    "-std=c++20", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-fno-math-errno",
};
// In build():
const cpp_flags = if (ctx.optimize == .Debug or ctx.optimize == .ReleaseSafe)
    cpp_flags_base ++ [_][]const u8{ "-fsanitize=undefined", "-fsanitize-trap=undefined", "-fstack-protector-strong" }
else
    cpp_flags_base ++ [_][]const u8{ "-fno-sanitize=undefined" };
```

UBSan instrumentation does add a small compile-time cost (~5-10%), but for Debug builds the trade is worth it because you catch the parser OOB bugs the audit found. For ReleaseFast, dropping the explicit `-fno-sanitize=undefined` is a no-op (it's off by default) but makes the intent clear.

---

## Long-term fixes (code restructuring)

### 9. Investigate the `gltf_info` 37s anomaly

A 72-line `.cpp` that includes one light header chain and links one static lib should not take 37s. Likely causes to check:

- Run `zig build -Doptimize=fast --time-report -j1 2>&1 | grep gltf_info` to see if the time persists with single-threaded build (rules out scheduling artifacts).
- Check if `macro_core` is being linked with `--whole-archive` (which forces all 40+ object files to be processed). If so, and only `Gltf.cpp`'s symbols are needed, dropping `--whole-archive` would cut the link time.
- Try `zig build -Doptimize=Debug gltf_info` — if it drops to ~2s, the time is `-O3` on the libc++ template instantiations from `<unordered_map>` / `<vector>` in the expanded headers.
- As a workaround, split `gltf_info` into its own tiny translation unit that only includes `<cstdio>` and forward-declares the glTF loader, or compile it with `-O1` instead of `-O3`.

### 10. Reduce header weight in the hot include path

`FileSystem.hpp` pulls in `<unordered_map>` and `<functional>` — both are heavy libc++ headers. If `Gltf.hpp` only needs `ByteBuffer` and a few path functions, consider splitting `FileSystem.hpp` into a light `ByteBuffer.hpp` (just `<vector>` + `<byte>`) and keeping the mount machinery in `FileSystem.hpp` only where needed. Every file that includes `Gltf.hpp` currently pays for `<unordered_map>`.

Similarly, `Math3D.hpp` → `Math.hpp` — check if `Math.hpp` pulls in anything heavy. If it's just `<cmath>`, that's fine.

### 11. Consider splitting `macro_gfx` (31s)

`VulkanBackend.cpp` (1,516 lines) + `SoftwareKernels.cpp` (858) + `MetalBackend.cpp` (788) are each large and self-contained. Splitting `macro_gfx` into `macro_gfx_core` (Frame, Compiler, HeapLayout, emitters) + `macro_gfx_vulkan` + `macro_gfx_metal` + `macro_gfx_software` means editing the Vulkan backend doesn't recompile the Metal backend. This mirrors the engine's own architecture rule ("separate features are separate modules") and also improves incremental build times.

---

## Expected impact

| Change | Effort | Clean-build speedup | Incremental-build speedup |
|---|---|---:|---:|
| `-Doptimize=Debug` for dev | none | 2-3x | 2-3x |
| ccache wrapper | 5 min | 1x (same) | **instant** on unchanged files |
| Build only the app you need | 10 min | ~1.5x (fewer targets) | ~2x |
| Split vendor amalgamation shims | 30 min | same | **3-5x** (miniaudio no longer re-parsed) |
| Split Box2D/Box3D/OpenXR libs | 30 min | same | **2-3x** (vendored C not recompiled) |
| PCH for core headers | 1 hour | 1.2-1.3x | 1.2-1.3x |
| Drop `-fno-sanitize=undefined` in Debug | 5 min | 0.9x (slightly slower) | 0.9x (but catches bugs) |

### The combination that gives the biggest win for the least effort

**`ccache` + `-Doptimize=Debug` for iteration + splitting the 5 vendor amalgamation shims into their own libs.**

That takes your incremental build (the one that matters during development) from ~60-90s down to ~10-15s, because the 135k lines of vendor headers + 113 vendored .c files all come from cache and only your changed .cpp gets recompiled.

---

## Data: vendored header sizes (the hidden compile tax)

| Vendor header | Lines | Compiled via | Into module | Module time |
|---|---:|---|---|---|
| `miniaudio.h` | 96,949 | `miniaudio_impl.c` (2 lines) | `macro_audio` | 38s |
| `RGFW.h` | 17,493 | `rgfw_impl.c` (14 lines) | `macro_platform` | 25s |
| `stb_image.h` + `stb_image_write.h` + `stb_truetype.h` | ~15,165 | `stb_impl.c` (13 lines) | `macro_render` | 8s |
| `minigamepad.h` | 5,269 | `minigamepad_impl.c` (6 lines) | `macro_input` | 17s |
| `stb_image.h` (again) | 7,812 | `stb_media_impl.c` (7 lines) | `macro_media` | 13s |
| **Total** | **~135k** | **42 lines of shim** | | **~101s** |

## Data: vendored source compiled from scratch each clean build

| Vendored library | Source files | Compiled into | Module time |
|---|---:|---|---|
| Box2D | 41 .c files | `macro_physics` | 30s |
| Box3D | 54 .c files | `macro_physics3d` | 31s |
| OpenXR loader + jsoncpp | 18 C++/C files | `macro_vr` | 30s |
| **Total** | **113 files** | | **~91s** |

These ~91s vanish entirely with ccache on a second build, or with item 6 (split into independent cached libs) on any build where the vendor code hasn't changed.

---

*Companion document to the MacroEngine code audit report. Cross-references audit finding F-048 (UBSan disabled in Debug builds).*

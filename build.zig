//! MacroEngine build (Zig 0.17).
//!
//!   zig build                      build engine libraries, host and headless sim library
//!   zig build test                 run core unit tests
//!   zig build -Dtarget=x86_64-windows-gnu    cross-compile for Windows
//!   zig build -Doptimize=fast
//!
//! Module boundaries are ENFORCED here: every engine module is its own static library whose include
//! path contains only `core` and its own public headers. Including another module's header fails to
//! compile, so cross-module coupling (and circular dependencies) cannot be introduced by accident.
const std = @import("std");

// -fno-math-errno: sqrt/floor can then compile to SIMD instructions (results are identical; only errno is not set).
const cpp_flags = [_][]const u8{ "-std=c++20", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-fno-sanitize=undefined", "-fno-math-errno", "-D_LIBCPP_REMOVE_TRANSITIVE_INCLUDES", "-ffunction-sections", "-fdata-sections" }; // (sections per function: the linker drops what nothing calls) // (libc++ only: fewer headers per file, faster builds; MSVC ignores it)
const draco_sources = [_][]const u8{ "attributes/attribute_octahedron_transform.cc", "attributes/attribute_quantization_transform.cc", "attributes/attribute_transform.cc", "attributes/geometry_attribute.cc", "attributes/point_attribute.cc", "compression/attributes/attributes_decoder.cc", "compression/attributes/kd_tree_attributes_decoder.cc", "compression/attributes/sequential_attribute_decoder.cc", "compression/attributes/sequential_attribute_decoders_controller.cc", "compression/attributes/sequential_integer_attribute_decoder.cc", "compression/attributes/sequential_normal_attribute_decoder.cc", "compression/attributes/sequential_quantization_attribute_decoder.cc", "compression/bit_coders/adaptive_rans_bit_decoder.cc", "compression/bit_coders/direct_bit_decoder.cc", "compression/bit_coders/rans_bit_decoder.cc", "compression/bit_coders/symbol_bit_decoder.cc", "compression/decode.cc", "compression/draco_compression_options.cc", "compression/entropy/symbol_decoding.cc", "compression/mesh/mesh_decoder.cc", "compression/mesh/mesh_edgebreaker_decoder.cc", "compression/mesh/mesh_edgebreaker_decoder_impl.cc", "compression/mesh/mesh_sequential_decoder.cc", "compression/pmc/pmc_draco_mesh_decoder.cc", "compression/pmc/pmc_utils.cc", "compression/point_cloud/algorithms/dynamic_integer_points_kd_tree_decoder.cc", "compression/point_cloud/algorithms/float_points_tree_decoder.cc", "compression/point_cloud/algorithms/integer_points_kd_tree_decoder.cc", "compression/point_cloud/point_cloud_decoder.cc", "compression/point_cloud/point_cloud_kd_tree_decoder.cc", "compression/point_cloud/point_cloud_sequential_decoder.cc", "core/bit_utils.cc", "core/data_buffer.cc", "core/decoder_buffer.cc", "core/divide.cc", "core/draco_types.cc", "core/hash_utils.cc", "core/options.cc", "core/quantization_utils.cc", "core/status.cc", "mesh/corner_table.cc", "mesh/mesh.cc", "mesh/mesh_attribute_corner_table.cc", "mesh/mesh_features.cc", "mesh/mesh_misc_functions.cc", "metadata/geometry_metadata.cc", "metadata/metadata.cc", "metadata/metadata_decoder.cc", "point_cloud/point_cloud.cc" };
const recast_sources = [_][]const u8{ "Recast.cpp", "RecastAlloc.cpp", "RecastArea.cpp", "RecastAssert.cpp", "RecastContour.cpp", "RecastFilter.cpp", "RecastLayers.cpp", "RecastMesh.cpp", "RecastMeshDetail.cpp", "RecastRasterization.cpp", "RecastRegion.cpp" };
const detour_sources = [_][]const u8{ "DetourAlloc.cpp", "DetourAssert.cpp", "DetourCommon.cpp", "DetourNavMesh.cpp", "DetourNavMeshBuilder.cpp", "DetourNavMeshQuery.cpp", "DetourNode.cpp" };
const meshopt_sources = [_][]const u8{ "vertexcodec.cpp", "indexcodec.cpp", "vertexfilter.cpp" };
const opus_sources = [_][]const u8{
    "celt/bands.c",
    "celt/celt.c",
    "celt/celt_encoder.c",
    "celt/celt_decoder.c",
    "celt/cwrs.c",
    "celt/entcode.c",
    "celt/entdec.c",
    "celt/entenc.c",
    "celt/kiss_fft.c",
    "celt/laplace.c",
    "celt/mathops.c",
    "celt/mdct.c",
    "celt/modes.c",
    "celt/pitch.c",
    "celt/celt_lpc.c",
    "celt/quant_bands.c",
    "celt/rate.c",
    "celt/vq.c",
    "silk/CNG.c",
    "silk/code_signs.c",
    "silk/init_decoder.c",
    "silk/decode_core.c",
    "silk/decode_frame.c",
    "silk/decode_parameters.c",
    "silk/decode_indices.c",
    "silk/decode_pulses.c",
    "silk/decoder_set_fs.c",
    "silk/dec_API.c",
    "silk/enc_API.c",
    "silk/encode_indices.c",
    "silk/encode_pulses.c",
    "silk/gain_quant.c",
    "silk/interpolate.c",
    "silk/LP_variable_cutoff.c",
    "silk/NLSF_decode.c",
    "silk/NSQ.c",
    "silk/NSQ_del_dec.c",
    "silk/PLC.c",
    "silk/shell_coder.c",
    "silk/tables_gain.c",
    "silk/tables_LTP.c",
    "silk/tables_NLSF_CB_NB_MB.c",
    "silk/tables_NLSF_CB_WB.c",
    "silk/tables_other.c",
    "silk/tables_pitch_lag.c",
    "silk/tables_pulses_per_block.c",
    "silk/VAD.c",
    "silk/control_audio_bandwidth.c",
    "silk/quant_LTP_gains.c",
    "silk/VQ_WMat_EC.c",
    "silk/HP_variable_cutoff.c",
    "silk/NLSF_encode.c",
    "silk/NLSF_VQ.c",
    "silk/NLSF_unpack.c",
    "silk/NLSF_del_dec_quant.c",
    "silk/process_NLSFs.c",
    "silk/stereo_LR_to_MS.c",
    "silk/stereo_MS_to_LR.c",
    "silk/check_control_input.c",
    "silk/control_SNR.c",
    "silk/init_encoder.c",
    "silk/control_codec.c",
    "silk/A2NLSF.c",
    "silk/ana_filt_bank_1.c",
    "silk/biquad_alt.c",
    "silk/bwexpander_32.c",
    "silk/bwexpander.c",
    "silk/debug.c",
    "silk/decode_pitch.c",
    "silk/inner_prod_aligned.c",
    "silk/lin2log.c",
    "silk/log2lin.c",
    "silk/LPC_analysis_filter.c",
    "silk/LPC_inv_pred_gain.c",
    "silk/table_LSF_cos.c",
    "silk/NLSF2A.c",
    "silk/NLSF_stabilize.c",
    "silk/NLSF_VQ_weights_laroia.c",
    "silk/pitch_est_tables.c",
    "silk/resampler.c",
    "silk/resampler_down2_3.c",
    "silk/resampler_down2.c",
    "silk/resampler_private_AR2.c",
    "silk/resampler_private_down_FIR.c",
    "silk/resampler_private_IIR_FIR.c",
    "silk/resampler_private_up2_HQ.c",
    "silk/resampler_rom.c",
    "silk/sigm_Q15.c",
    "silk/sort.c",
    "silk/sum_sqr_shift.c",
    "silk/stereo_decode_pred.c",
    "silk/stereo_encode_pred.c",
    "silk/stereo_find_predictor.c",
    "silk/stereo_quant_pred.c",
    "silk/LPC_fit.c",
    "silk/float/apply_sine_window_FLP.c",
    "silk/float/corrMatrix_FLP.c",
    "silk/float/encode_frame_FLP.c",
    "silk/float/find_LPC_FLP.c",
    "silk/float/find_LTP_FLP.c",
    "silk/float/find_pitch_lags_FLP.c",
    "silk/float/find_pred_coefs_FLP.c",
    "silk/float/LPC_analysis_filter_FLP.c",
    "silk/float/LTP_analysis_filter_FLP.c",
    "silk/float/LTP_scale_ctrl_FLP.c",
    "silk/float/noise_shape_analysis_FLP.c",
    "silk/float/process_gains_FLP.c",
    "silk/float/regularize_correlations_FLP.c",
    "silk/float/residual_energy_FLP.c",
    "silk/float/warped_autocorrelation_FLP.c",
    "silk/float/wrappers_FLP.c",
    "silk/float/autocorrelation_FLP.c",
    "silk/float/burg_modified_FLP.c",
    "silk/float/bwexpander_FLP.c",
    "silk/float/energy_FLP.c",
    "silk/float/inner_product_FLP.c",
    "silk/float/k2a_FLP.c",
    "silk/float/LPC_inv_pred_gain_FLP.c",
    "silk/float/pitch_analysis_core_FLP.c",
    "silk/float/scale_copy_vector_FLP.c",
    "silk/float/scale_vector_FLP.c",
    "silk/float/schur_FLP.c",
    "silk/float/sort_FLP.c",
    "src/opus.c",
    "src/opus_decoder.c",
    "src/opus_encoder.c",
    "src/extensions.c",
    "src/opus_multistream.c",
    "src/opus_multistream_encoder.c",
    "src/opus_multistream_decoder.c",
    "src/repacketizer.c",
    "src/opus_projection_encoder.c",
    "src/opus_projection_decoder.c",
    "src/mapping_matrix.c",
    "src/analysis.c",
    "src/mlp.c",
    "src/mlp_data.c",
};

const c_flags = [_][]const u8{ "-std=c17", "-fno-sanitize=undefined", "-ffunction-sections", "-fdata-sections" };
// WebAssembly (wasm32-wasi) has no C++ exception runtime; nothing in the engine relies on exceptions.
// SIMD128: every current browser (Chrome 91, Firefox 89, Safari 16.4); core/simd uses it for F32x4.
const cpp_flags_web = cpp_flags ++ [_][]const u8{ "-fno-exceptions", "-msimd128" };

const Ctx = struct {
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    cpp: []const []const u8 = &cpp_flags,
    graphics: Graphics = .{},
    strip: ?bool = null,
};

/// The graphics APIs compiled in (-Dgraphics=...): only these backends' code and system libraries are built and
/// linked. The software rasteriser is gfx's reference executor and always present (headless runs, tests, last resort).
const Graphics = struct {
    opengl: bool = true, // OpenGL 3.3 / GLES 3 / WebGL 2 (the GL render device)
    vulkan: bool = true,
    metal: bool = true,
    webgpu: bool = true,

    /// What each platform actually offers: macOS only Metal (its OpenGL is deprecated, Vulkan only via a translation
    /// layer); the web WebGPU with WebGL 2 as the fallback; Windows / Linux Vulkan with OpenGL as the fallback.
    fn defaults(target: std.Target) []const u8 {
        if (target.cpu.arch.isWasm()) return "webgpu,opengl";
        return switch (target.os.tag) {
            .macos, .ios => "metal",
            else => "vulkan,opengl",
        };
    }

    fn parse(list: []const u8, target: std.Target) Graphics {
        var g = Graphics{ .opengl = false, .vulkan = false, .metal = false, .webgpu = false };
        var names = std.mem.tokenizeAny(u8, list, ", ");
        while (names.next()) |name| {
            if (std.mem.eql(u8, name, "opengl") or std.mem.eql(u8, name, "gl") or std.mem.eql(u8, name, "webgl")) {
                g.opengl = true;
            } else if (std.mem.eql(u8, name, "vulkan")) {
                g.vulkan = true;
            } else if (std.mem.eql(u8, name, "metal")) {
                g.metal = true;
            } else if (std.mem.eql(u8, name, "webgpu")) {
                g.webgpu = true;
            } else if (!std.mem.eql(u8, name, "software")) {
                std.debug.panic("graphics: unknown API '{s}' (opengl, vulkan, metal, webgpu, software)", .{name});
            }
        }
        // (what the target cannot have is dropped, so one list can serve several targets)
        const wasm = target.cpu.arch.isWasm();
        const apple = target.os.tag == .macos or target.os.tag == .ios;
        if (wasm) g.vulkan = false;
        if (wasm) g.metal = false;
        if (!wasm) g.webgpu = false;
        if (!apple) g.metal = false;
        return g;
    }

    fn define(g: Graphics, m: *std.Build.Module) void {
        m.addCMacro("MACRO_GRAPHICS_OPENGL", if (g.opengl) "1" else "0");
        m.addCMacro("MACRO_GRAPHICS_VULKAN", if (g.vulkan) "1" else "0");
        m.addCMacro("MACRO_GRAPHICS_METAL", if (g.metal) "1" else "0");
        m.addCMacro("MACRO_GRAPHICS_WEBGPU", if (g.webgpu) "1" else "0");
    }
};

fn newModule(ctx: Ctx) *std.Build.Module {
    const m = ctx.b.createModule(.{
        .target = ctx.target,
        .optimize = ctx.optimize,
        .link_libc = true,
        .link_libcpp = true,
        .pic = true, // game libraries link macro_core into a shared object
        .strip = ctx.strip,
    });
    ctx.graphics.define(m);
    return m;
}

fn staticLib(ctx: Ctx, name: []const u8) *std.Build.Step.Compile {
    return ctx.b.addLibrary(.{ .name = name, .linkage = .static, .root_module = newModule(ctx) });
}

/// One engine module: public headers + sources + (optional) vendored third-party code.
fn engineModule(ctx: Ctx, core: *std.Build.Step.Compile, comptime name: []const u8, sources: []const []const u8, vendor_include: ?[]const u8) *std.Build.Step.Compile {
    const lib = staticLib(ctx, "macro_" ++ name);
    lib.root_module.addIncludePath(ctx.b.path("core/include"));
    lib.root_module.addIncludePath(ctx.b.path("modules/" ++ name ++ "/include"));
    if (vendor_include) |inc| lib.root_module.addIncludePath(ctx.b.path(inc));
    lib.root_module.addCSourceFiles(.{ .root = ctx.b.path("modules/" ++ name ++ "/src"), .files = sources, .flags = ctx.cpp });
    // No linkLibrary(core): a static library only needs core's headers (added above), and linking it would make this
    // step wait for core's whole step - the libraries now compile side by side. Executables link core themselves.
    _ = core;
    lib.installHeadersDirectory(ctx.b.path("modules/" ++ name ++ "/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    ctx.b.installArtifact(lib);
    return lib;
}

/// An engine library under lib/ (no IModule, no services): code that modules' backends build on, like vendor code
/// but ours. Depends only on core.
fn engineLib(ctx: Ctx, core: *std.Build.Step.Compile, comptime name: []const u8, sources: []const []const u8, vendor_include: ?[]const u8) *std.Build.Step.Compile {
    const lib = staticLib(ctx, "macro_" ++ name);
    lib.root_module.addIncludePath(ctx.b.path("core/include"));
    lib.root_module.addIncludePath(ctx.b.path("lib/" ++ name ++ "/include"));
    if (vendor_include) |inc| lib.root_module.addIncludePath(ctx.b.path(inc));
    lib.root_module.addCSourceFiles(.{ .root = ctx.b.path("lib/" ++ name ++ "/src"), .files = sources, .flags = ctx.cpp });
    _ = core; // headers only (see engineModule)
    lib.installHeadersDirectory(ctx.b.path("lib/" ++ name ++ "/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    ctx.b.installArtifact(lib);
    return lib;
}

/// Vendored C in its own static library ("vendor_<module>"), linked into the module. Its own build step depends on
/// nothing of ours, so editing engine code - even a core header - never re-examines the vendor files (measured: a
/// one-file change in the audio module re-checked the 97k-line miniaudio for ~3 s while it lived in macro_audio).
fn addVendorC(ctx: Ctx, lib: *std.Build.Step.Compile, root: []const u8, files: []const []const u8, include: []const u8) *std.Build.Step.Compile {
    const v = staticLib(ctx, ctx.b.fmt("vendor_{s}", .{lib.name}));
    v.root_module.addCSourceFiles(.{ .root = ctx.b.path(root), .files = files, .flags = &c_flags });
    v.root_module.addIncludePath(ctx.b.path(include));
    lib.root_module.addIncludePath(ctx.b.path(include));
    lib.root_module.linkLibrary(v);
    return v;
}

fn addAllPublicIncludes(b: *std.Build, m: *std.Build.Module) void {
    for ([_][]const u8{ "core/include", "runtime/include", "modules/platform/include", "modules/render/include", "lib/gfx/include", "modules/audio/include", "modules/physics/include", "modules/physics3d/include", "modules/models/include", "modules/media/include", "modules/vr/include", "modules/spatial_audio/include", "modules/input/include", "modules/ui/include", "modules/mods/include", "modules/steam/include", "lib/wasm/include" }) |p|
        m.addIncludePath(b.path(p));
}

fn linkPlatformLibraries(ctx: Ctx, m: *std.Build.Module) void {
    const os = ctx.target.result.os.tag;
    switch (os) {
        .windows => {
            for ([_][]const u8{ "gdi32", "user32", "shell32", "winmm", "ole32", "uuid", "psapi", "windowscodecs", "shlwapi", "mfplat", "mfreadwrite", "mfuuid" }) |l|
                m.linkSystemLibrary(l, .{});
            if (ctx.graphics.opengl) m.linkSystemLibrary("opengl32", .{});
        },
        .macos => {
            for ([_][]const u8{ "Cocoa", "CoreVideo", "IOKit", "CoreAudio", "AudioToolbox", "CoreFoundation", "Foundation", "GameController", "CoreHaptics", "UniformTypeIdentifiers", "QuartzCore", "ImageIO", "CoreGraphics", "Accelerate" }) |f|
                m.linkFramework(f, .{});
            if (ctx.graphics.opengl) m.linkFramework("OpenGL", .{});
            if (ctx.graphics.metal) m.linkFramework("Metal", .{});
        },
        .linux => {
            // X11/GL are loaded at runtime (RGFW XDL, miniaudio backends): only libdl/libm/pthread needed.
            for ([_][]const u8{ "dl", "m", "pthread" }) |l| m.linkSystemLibrary(l, .{});
        },
        else => {},
    }
}

pub fn build(b: *std.Build) void {
    var ctx = Ctx{
        .b = b,
        .target = b.standardTargetOptions(.{}),
        .optimize = b.standardOptimizeOption(.{}),
    };
    if (ctx.target.result.cpu.arch.isWasm()) ctx.cpp = &cpp_flags_web;
    const graphics_list = b.option([]const u8, "graphics", "Graphics APIs to compile in, comma-separated: opengl, vulkan, metal, webgpu (software is always in). Default: what the target offers (macOS metal; web webgpu,opengl; else vulkan,opengl)") orelse Graphics.defaults(ctx.target.result);
    ctx.graphics = Graphics.parse(graphics_list, ctx.target.result);
    // Release builds leave out debug info by default: ELF and PE binaries carry it inside (a 58 MB Linux host was
    // 5 MB stripped), while macOS keeps it in the object files, so the sizes differed tenfold between machines.
    // -Dstrip=false keeps symbols (perf report, debuggers, crash stacks).
    ctx.strip = b.option(bool, "strip", "Leave out debug info (default: on for release builds, off for Debug)") orelse (ctx.optimize != .debug);

    // ---------------------------------------------------------------- core (no dependencies)
    const core = staticLib(ctx, "macro_core");
    if (ctx.target.result.os.tag == .macos) core.root_module.linkFramework("Accelerate", .{}); // core/simd/Gemm (cblas_sgemm): every executable that links core
    core.root_module.addIncludePath(b.path("core/include"));
    core.root_module.addCSourceFiles(.{
        .root = b.path("core/src"),
        .files = &.{ "Assets.cpp", "DataChannels.cpp", "DynamicLibrary.cpp", "Ecs.cpp", "Events.cpp", "DirectoryMount.cpp", "FileSystem.cpp", "Format.cpp", "Json.cpp", "Gguf.cpp", "Gltf.cpp", "GltfDraco.cpp", "MeshFormats.cpp", "Usd.cpp", "Fbx.cpp", "Dialogue.cpp", "SpringBones.cpp", "input/Bindings.cpp", "gfx/Kernel.cpp", "render/Mesh3D.cpp", "render/Unwrap.cpp", "render/Shapes.cpp", "render/Environment.cpp", "online/OfflineOnlineService.cpp", "render/Model3D.cpp", "render/Morph.cpp", "render/SoftBody.cpp", "render/Scene3D.cpp", "render/Splats.cpp", "render/NativeGraphics.cpp", "audio/Dsp.cpp", "audio/Hrtf.cpp", "audio/AcousticModem.cpp", "audio/Acoustics.cpp", "audio/AcousticResponse.cpp", "audio/Shockwaves.cpp", "world/EnvironmentField.cpp", "audio/Vbap.cpp", "audio/Voice.cpp", "audio/Viseme.cpp", "anim/Pose.cpp", "anim/AnimGraph.cpp", "anim/AnimGraphFile.cpp", "anim/Procedural.cpp", "anim/Locomotion.cpp", "anim/Inertialize.cpp", "anim/Contacts.cpp", "anim/AvatarState.cpp", "anim/Social.cpp", "anim/BodyIk.cpp", "anim/Retarget.cpp", "Bvh.cpp", "Projectiles.cpp", "CrashReport.cpp", "SaveGame.cpp", "media/ImageOps.cpp", "media/SpriteSheet.cpp", "Tilemap.cpp", "ai/Pathfinding.cpp", "ai/Navigation.cpp", "ai/NavMesh.cpp", "ai/Steering.cpp", "ai/Behaviour.cpp", "CameraRigs.cpp", "Sequencer.cpp", "physics/Vehicle.cpp", "physics/Aero.cpp", "physics/Rope.cpp", "physics/SoftGround.cpp", "Pack.cpp", "Accessibility.cpp", "Celestial.cpp", "Cpu.cpp", "FramePacer.cpp", "simd/Fft.cpp", "simd/Gemm.cpp", "simd/Convert.cpp", "vr/VrBody.cpp", "vr/ControllerAnimator.cpp", "JobSystem.cpp", "Log.cpp", "Uri.cpp", "QrCode.cpp", "ModFiles.cpp", "PlatformEvents.cpp", "Profiler.cpp", "Tas.cpp", "Localisation.cpp", "Replay.cpp", "Scheduler.cpp", "Settings.cpp", "Subtitles.cpp", "TextEdit.cpp", "Svg.cpp", "ui/Imui.cpp", "Reflect.cpp", "SceneFile.cpp", "text/OpenType.cpp", "text/Shaping.cpp", "text/Msdf.cpp", "text/LineBreak.cpp", "text/Bidi.cpp", "text/ColorGlyphs.cpp", "ThreadBudget.cpp", "Utf8Path.cpp" },
        .flags = ctx.cpp,
    });
    // meshoptimizer (MIT): glTF meshopt decoding now; simplification (LODs) later.
    core.root_module.addIncludePath(b.path("vendor/meshoptimizer"));
    core.root_module.addCSourceFiles(.{ .root = b.path("vendor/meshoptimizer"), .files = &meshopt_sources, .flags = ctx.cpp });
    // Recast + Detour (zlib): navigation meshes (core/src/ai/NavMesh.cpp only sees their headers).
    for ([_][]const u8{ "vendor/recastnavigation/Recast/Include", "vendor/recastnavigation/Detour/Include" }) |dir| core.root_module.addIncludePath(b.path(dir));
    core.root_module.addCSourceFiles(.{ .root = b.path("vendor/recastnavigation/Recast/Source"), .files = &recast_sources, .flags = std.mem.concat(b.allocator, []const u8, &.{ ctx.cpp, &.{"-Wno-everything"} }) catch @panic("oom") });
    core.root_module.addCSourceFiles(.{ .root = b.path("vendor/recastnavigation/Detour/Source"), .files = &detour_sources, .flags = std.mem.concat(b.allocator, []const u8, &.{ ctx.cpp, &.{"-Wno-everything"} }) catch @panic("oom") });
    // ufbx (MIT / public domain): FBX import (core/src/Fbx.cpp).
    core.root_module.addIncludePath(b.path("vendor/ufbx"));
    core.root_module.addCSourceFiles(.{ .root = b.path("vendor/ufbx"), .files = &.{"ufbx.c"}, .flags = &(c_flags ++ [_][]const u8{ "-DUFBX_NO_STDIO", "-O2" }) });
    // Draco decoder (Apache-2.0): KHR_draco_mesh_compression (core/src/GltfDraco.cpp only sees its headers).
    for ([_][]const u8{ "vendor/draco/src", "vendor/draco/gen" }) |dir| core.root_module.addIncludePath(b.path(dir));
    core.root_module.addCSourceFiles(.{ .root = b.path("vendor/draco/src/draco"), .files = &draco_sources, .flags = std.mem.concat(b.allocator, []const u8, &.{ ctx.cpp, &.{"-Wno-everything"} }) catch @panic("oom") });
    core.installHeadersDirectory(b.path("core/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    b.installArtifact(core);

    // ---------------------------------------------------------------- runtime (core only)
    const runtime = staticLib(ctx, "macro_runtime");
    runtime.root_module.addIncludePath(b.path("core/include"));
    runtime.root_module.addIncludePath(b.path("runtime/include"));
    runtime.root_module.addCSourceFiles(.{ .root = b.path("runtime/src"), .files = &.{ "CommandLine.cpp", "Engine.cpp", "GameModuleHost.cpp", "PowerSampler.cpp", "ThreadCalibrator.cpp", "UserFolders.cpp" }, .flags = ctx.cpp });
    runtime.installHeadersDirectory(b.path("runtime/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    b.installArtifact(runtime);

    // ---------------------------------------------------------------- engine modules (core only)
    // Web (wasm32-wasi, no Emscripten): the same modules with web backends instead of RGFW/minigamepad,
    // and miniaudio mixing without its own device (the page's Web Audio pulls samples).
    const web = ctx.target.result.cpu.arch.isWasm();

    // File dialogs: one backend per OS (IFileDialog COM, NSOpenPanel, zenity/kdialog, <input type=file>).
    const os_tag = ctx.target.result.os.tag;
    const dialogs: []const u8 = if (web) "dialogs/WebFileDialogs.cpp" else switch (os_tag) {
        .windows => "dialogs/Win32FileDialogs.cpp",
        .macos => "dialogs/MacFileDialogs.mm",
        else => "dialogs/LinuxFileDialogs.cpp",
    };
    const platform = if (web)
        engineModule(ctx, core, "platform", &.{ "PlatformModule.cpp", "FileDialogs.cpp", dialogs, "web/WebWindow.cpp" }, null)
    else
        engineModule(ctx, core, "platform", &.{ "PlatformModule.cpp", "FileDialogs.cpp", dialogs, "rgfw/RgfwWindow.cpp", "terminal/TerminalWindow.cpp" }, "vendor/rgfw");
    if (!web) _ = addVendorC(ctx, platform, "modules/platform/src/rgfw", &.{"rgfw_impl.c"}, "vendor/rgfw");

    // gfx: the next-generation renderer (frame description -> frame compiler -> backends). Prototype stage: the
    // software backend runs it; Metal / Vulkan / WebGPU backends come next. Not used by the current hosts yet.
    // Backends: software everywhere; Vulkan wherever a loader may exist (loaded at run time, so no link dependency).
    const gfx_sources = [_][]const u8{ "Frame.cpp", "Switches.cpp", "Compiler.cpp", "RangeAnalysis.cpp", "MemoryCheck.cpp", "lib/Autotune.cpp", "SlangGen.cpp", "Renderer.cpp", "SoftwareBackend.cpp", "SoftwareKernels.cpp", "SoftwareRaster.cpp", "Png.cpp", "effects/Crt.cpp", "effects/CrtSignal.cpp", "effects/Antialias.cpp", "effects/Bloom.cpp", "sim/Particles.cpp", "sim/Xpbd.cpp", "lib/RayTracing.cpp", "lib/Lightmap.cpp", "lib/NeuralField.cpp", "sim/Fluid.cpp", "effects/Fog.cpp", "effects/Video.cpp", "sim/Nedo.cpp", "lib/Nn.cpp", "lib/Kernels.cpp", "lib/RadianceSweep.cpp", "lib/Dtypes.cpp", "SpirvEmitter.cpp", "HeapLayout.cpp", "WgslEmitter.cpp", "MslEmitter.cpp", "metal/MetalBackend.cpp" };
    // Each GPU API: its backend, or a stub that reports it unavailable (-Dgraphics; Metal's file is a stub without it).
    const gfx_vulkan: []const []const u8 = if (ctx.graphics.vulkan) &.{ "vulkan/VulkanApi.cpp", "vulkan/VulkanBackend.cpp" } else &.{"vulkan/VulkanUnavailable.cpp"};
    const gfx_webgpu: []const []const u8 = if (ctx.graphics.webgpu) &.{"webgpu/WebGpuBackend.cpp"} else &.{"webgpu/WebGpuUnavailable.cpp"};
    const gfx = engineLib(ctx, core, "gfx", std.mem.concat(b.allocator, []const u8, &.{ &gfx_sources, gfx_vulkan, gfx_webgpu }) catch @panic("oom"), if (ctx.graphics.vulkan) "vendor/vulkan" else null);
    // WebAssembly runtime (decoder, interpreter, x86-64 / AArch64 JITs, fuel, browser bridge): its own library, so a
    // game without mods does not carry it and another scripting runtime could sit behind IModSystem instead.
    const wasm_lib = engineLib(ctx, core, "wasm", &.{ "WasmDecode.cpp", "WasmInstance.cpp", "WasmJit.cpp", "WasmJitX64.cpp", "WasmJitArm64.cpp", "WasmFuel.cpp", "WasmBrowser.cpp" }, null);
    // Mods: manager (IModSystem), host API, engine integration - on top of the wasm runtime.
    // Steamworks (modules/steam): the Steam API library is loaded at run time; nothing of the SDK is needed to build.
    const steam = engineModule(ctx, core, "steam", &.{ "SteamApi.cpp", "SteamModule.cpp" }, null);
    steam.root_module.addIncludePath(b.path("modules/net/include"));
    const mods = engineModule(ctx, core, "mods", &.{ "ModApi.cpp", "ModManager.cpp", "ModsModule.cpp" }, null);
    mods.root_module.addIncludePath(b.path("lib/wasm/include"));

    gfx.root_module.addIncludePath(b.path("vendor/smaa")); // SMAA lookup textures (MIT)
    // The render module: one device per graphics API family (GL; gfx = Vulkan / Metal / WebGPU / software), each drawing
    // 2D and 3D. The GL device is compiled only with -Dgraphics containing opengl.
    const render_gl: []const []const u8 = if (ctx.graphics.opengl) &.{ "gl/GLLoader.cpp", "gl/GLRenderDevice.cpp", "gl/GLScene3D.cpp", "gl/GLSplats.cpp", "gl/GlslMaterial.cpp" } else &.{};
    const render = engineModule(ctx, core, "render", std.mem.concat(b.allocator, []const u8, &.{ &.{ "BatchRenderer2D.cpp", "Font.cpp", "RenderModule.cpp", "RenderDevices.cpp", "Renderer3D.cpp", "ReflectionProbes.cpp", "Lights2D.cpp", "gfx/GfxRenderDevice.cpp", "gfx/GfxScene3D.cpp", "gfx/Atmosphere.cpp", "gfx/BakeAo.cpp", "gfx/BakeLightmap.cpp", "gfx/NeuralRenderer.cpp", "gfx/GfxSwitchSettings.cpp" }, render_gl }) catch @panic("oom"), "vendor/stb");
    _ = addVendorC(ctx, render, "modules/render/src", &.{"stb_impl.c"}, "vendor/stb");
    render.root_module.addIncludePath(b.path("lib/gfx/include")); // materials are gfx op graphs; GfxRenderDevice


    const audio = engineModule(ctx, core, "audio", &.{ "AudioModule.cpp", "AudioEmbed.cpp", "miniaudio/MiniaudioDevice.cpp", "miniaudio/AudioInput.cpp", "miniaudio/ControllerHaptics.cpp" }, "vendor/miniaudio");
    const miniaudio = addVendorC(ctx, audio, "modules/audio/src/miniaudio", &.{"miniaudio_impl.c"}, "vendor/miniaudio");
    if (web) { // the same configuration for miniaudio itself and for our code that includes its header
        for ([_][]const u8{ "MA_NO_DEVICE_IO", "MA_NO_THREADING", "MA_NO_RUNTIME_LINKING", "MA_NO_ENCODING" }) |m| {
            audio.root_module.addCMacro(m, "1");
            miniaudio.root_module.addCMacro(m, "1");
        }
    }

    const physics = engineModule(ctx, core, "physics", &.{ "PhysicsModule.cpp", "box2d/Box2DPhysicsWorld.cpp" }, "vendor/box2d/include");
    _ = addVendorC(ctx, physics, "vendor/box2d/src", &box2d_sources, "vendor/box2d/include");
    // glTF models (Model3D assets) through the IRenderer3D service: only 3D games / scenes link it.
    const models = engineModule(ctx, core, "models", &.{ "ModelsModule.cpp", "ModelEmbed.cpp" }, null);
    // Media codecs (IMediaCodecs: image decode / encode) - the one place codec libraries live.
    const media = engineModule(ctx, core, "media", &.{ "MediaModule.cpp", "PlatformCodecs.cpp", "VideoEmbed.cpp", "Animation.cpp", "OggOpus.cpp" }, "vendor/stb");
    // Audio decoding (IMediaCodecs::DecodeAudio) uses miniaudio's decoders: the audio module's build of the library.
    media.root_module.addIncludePath(b.path("vendor/miniaudio"));
    media.root_module.linkLibrary(miniaudio);
    if (web) {
        for ([_][]const u8{ "MA_NO_DEVICE_IO", "MA_NO_THREADING", "MA_NO_RUNTIME_LINKING", "MA_NO_ENCODING" }) |m| media.root_module.addCMacro(m, "1");
    }
    // Opus voice codec (vendor/opus, BSD-3-Clause; portable float C): IMediaCodecs voice encoders / decoders.
    const use_opus = b.option(bool, "opus", "Opus voice codec in the media module (vendor/opus; default: on)") orelse true;
    if (use_opus) {
        const opus = staticLib(ctx, "vendor_opus"); // own step: engine edits never re-check it (see addVendorC)
        opus.root_module.addCSourceFiles(.{ .root = b.path("vendor/opus"), .files = &opus_sources, .flags = &.{ "-std=c11", "-fno-sanitize=undefined", "-w", "-DOPUS_BUILD", "-DVAR_ARRAYS", "-DHAVE_LRINTF", "-DHAVE_LRINT" } });
        for ([_][]const u8{ "vendor/opus/include", "vendor/opus/celt", "vendor/opus/silk", "vendor/opus/silk/float", "vendor/opus/src", "vendor/opus" }) |p| opus.root_module.addIncludePath(b.path(p));
        media.root_module.addIncludePath(b.path("vendor/opus/include"));
        media.root_module.addCSourceFiles(.{ .root = b.path("modules/media/src"), .files = &.{"OpusCodec.cpp"}, .flags = ctx.cpp });
        media.root_module.addCMacro("MACRO_HAS_OPUS", "1");
        media.root_module.linkLibrary(opus);
    }
    const vr = engineModule(ctx, core, "vr", &.{"VrModule.cpp"}, null);
    const spatial_audio = engineModule(ctx, core, "spatial_audio", &.{"SpatialAudioModule.cpp"}, null);
    if (!web) { // OpenXR backend + the OpenXR loader, linked statically (vendor/openxr: OpenXR SDK sources, Apache-2.0)
        vr.root_module.addIncludePath(b.path("vendor/openxr/include"));
        vr.root_module.addIncludePath(b.path("vendor/vulkan")); // types for XR_KHR_vulkan_enable (no Vulkan library linked)
        vr.root_module.addCSourceFiles(.{ .root = b.path("modules/vr/src"), .files = &.{"openxr/OpenXrVr.cpp"}, .flags = ctx.cpp });
        const xr_os: []const u8 = if (os_tag == .windows) "-DXR_OS_WINDOWS" else if (os_tag == .macos) "-DXR_OS_APPLE" else "-DXR_OS_LINUX";
        const xr_flags = [_][]const u8{ "-std=c++17", "-fno-sanitize=undefined", "-w", xr_os, "-DXRLOADER_DISABLE_EXCEPTION_HANDLING", "-DJSON_USE_EXCEPTION=0",
            "-DXR_CURRENT_API_MAJOR_VERSION=1", "-DXR_CURRENT_API_MINOR_VERSION=1", "-DXR_CURRENT_API_PATCH_VERSION=65", "-DFALLBACK_CONFIG_DIRS=\"/etc/xdg\"",
            "-DFALLBACK_DATA_DIRS=\"/usr/local/share:/usr/share\"", "-DSYSCONFDIR=\"/etc\"" };
        const xr_win = [_][]const u8{ "-DXR_USE_PLATFORM_WIN32", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX" };
        const flags = if (os_tag == .windows) &(xr_flags ++ xr_win) else &xr_flags;
        const xr_loader = staticLib(ctx, "vendor_openxr"); // own step: engine edits never re-check the loader (see addVendorC)
        xr_loader.root_module.addCSourceFiles(.{ .root = b.path("vendor/openxr/src"), .files = &openxr_loader_sources, .flags = flags });
        xr_loader.root_module.addCSourceFiles(.{ .root = b.path("vendor/openxr/src"), .files = &.{"xr_generated_dispatch_table_core.c"}, .flags = &c_flags });
        for ([_][]const u8{ "vendor/openxr/include", "vendor/openxr/src", "vendor/openxr/src/loader", "vendor/openxr/src/common", "vendor/openxr/src/jsoncpp/include" }) |p| xr_loader.root_module.addIncludePath(b.path(p));
        if (os_tag == .windows) xr_loader.root_module.linkSystemLibrary("advapi32", .{});
        vr.root_module.linkLibrary(xr_loader);
        if (os_tag == .windows) {
            vr.root_module.linkSystemLibrary("opengl32", .{});
            vr.root_module.linkSystemLibrary("advapi32", .{});
        }
    }
    const stb_media = addVendorC(ctx, media, "modules/media/src", &.{"stb_media_impl.c"}, "vendor/stb");
    var basis_lib: *std.Build.Step.Compile = undefined; // (also linked by the fuzzer)
    { // KTX2 / Basis Universal textures (Apache-2.0 + zstd BSD: vendor/basisu): transcoded on the CPU for now
        const basis = staticLib(ctx, "vendor_basisu");
        // Its own flags: vendor code needs libc++'s transitive includes (macOS: <random> without INFINITY otherwise).
        const basis_cpp: []const []const u8 = if (ctx.target.result.cpu.arch.isWasm()) &.{ "-std=c++20", "-fno-sanitize=undefined", "-fno-exceptions", "-msimd128" } else &.{ "-std=c++20", "-fno-sanitize=undefined" };
        // NDEBUG: its asserts are debug checks that a damaged file trips (sanity checks after them return false) - fuzz on xtx-win.
        const defs = [_][]const u8{ "-DNDEBUG", "-DBASISD_SUPPORT_KTX2_ZSTD=1", "-DBASISD_SUPPORT_PVRTC1=0", "-DBASISD_SUPPORT_PVRTC2=0", "-DBASISD_SUPPORT_ATC=0", "-DBASISD_SUPPORT_FXT1=0", "-Wno-everything" };
        basis.root_module.addCSourceFiles(.{ .root = b.path("modules/media/src"), .files = &.{"basisu_transcoder_unit.cpp"}, .flags = std.mem.concat(b.allocator, []const u8, &.{ basis_cpp, &defs }) catch @panic("oom") });
        basis.root_module.addCSourceFiles(.{ .root = b.path("vendor/basisu"), .files = &.{"zstd/zstddeclib.c"}, .flags = &c_flags });
        media.root_module.addIncludePath(b.path("vendor/basisu/transcoder"));
        media.root_module.addCSourceFiles(.{ .root = b.path("modules/media/src"), .files = &.{ "Ktx2.cpp", "Tiff.cpp", "Mp4Demux.cpp" }, .flags = ctx.cpp });
        media.root_module.linkLibrary(basis);
        basis_lib = basis;
    }
    { // OpenEXR (tinyexr, BSD-3: vendor/tinyexr): HDR images (skies, light probes); zlib from stb_media_impl.c
        const exr = staticLib(ctx, "vendor_tinyexr");
        const exr_cpp: []const []const u8 = if (ctx.target.result.cpu.arch.isWasm()) &.{ "-std=c++20", "-fno-sanitize=undefined", "-fno-exceptions", "-Wno-everything" } else &.{ "-std=c++20", "-fno-sanitize=undefined", "-Wno-everything" };
        exr.root_module.addCSourceFiles(.{ .root = b.path("modules/media/src"), .files = &.{"tinyexr_unit.cpp"}, .flags = exr_cpp });
        exr.root_module.addIncludePath(b.path("vendor/tinyexr"));
        media.root_module.addIncludePath(b.path("vendor/tinyexr"));
        media.root_module.linkLibrary(exr);
    }
    // 3D physics is its own module (Box3D): only 3D games / scenes link it.
    const physics3d = engineModule(ctx, core, "physics3d", &.{ "Physics3DModule.cpp", "CharacterController3D.cpp", "Ragdoll.cpp", "box3d/Box3DPhysicsWorld.cpp" }, "vendor/box3d/include");
    _ = addVendorC(ctx, physics3d, "vendor/box3d/src", &box3d_sources, "vendor/box3d/include");

    // Gamepads: the page's Gamepad API on the Web, Apple's GameController framework on macOS (maps DualSense,
    // DualShock and Xbox pads natively), minigamepad (XInput / evdev) elsewhere.
    const macos = ctx.target.result.os.tag == .macos;
    const input = if (web)
        engineModule(ctx, core, "input", &.{ "InputModule.cpp", "web/WebGamepadBackend.cpp" }, null)
    else if (macos)
        engineModule(ctx, core, "input", &.{ "InputModule.cpp", "macos/GameControllerBackend.mm" }, null)
    else
        engineModule(ctx, core, "input", &.{ "InputModule.cpp", "minigamepad/MinigamepadBackend.cpp" }, "vendor/minigamepad");
    if (!web and !macos) _ = addVendorC(ctx, input, "modules/input/src/minigamepad", &.{"minigamepad_impl.c"}, "vendor/minigamepad");

    // Networking: transports (loopback, our UDP stack), sessions, ECS replication.
    const net = engineModule(ctx, core, "net", if (ctx.target.result.cpu.arch.isWasm()) &.{ "loopback/LoopbackTransport.cpp", "EcsReplicator.cpp", "NetSession.cpp", "NetModule.cpp", "RollbackSession.cpp", "Mesh.cpp", "Rendezvous.cpp", "ChatRoom.cpp", "WebSocketTransport.cpp", "HttpClient.cpp", "tls/TlsOpenSsl.cpp", "AvatarSync.cpp" } else &.{ "loopback/LoopbackTransport.cpp", "EcsReplicator.cpp", "NetSession.cpp", "NetModule.cpp", "RollbackSession.cpp", "Mesh.cpp", "BlobTransfer.cpp", "Invite.cpp", "Rendezvous.cpp", "ChatRoom.cpp", "WebSocketTransport.cpp", "HttpClient.cpp", "Resolver.cpp", "tls/TlsOpenSsl.cpp", "tls/TlsApple.cpp", "tls/TlsWindows.cpp", "udp/Datagram.cpp", "udp/PeerTransport.cpp", "udp/Aead.cpp", "udp/LanDiscovery.cpp", "udp/PortMapping.cpp", "AvatarSync.cpp", "udp/Osc.cpp", "ModSigning.cpp", "PackCrypto.cpp" }, null);
    if (!ctx.target.result.cpu.arch.isWasm()) { // our UDP transport (udp/): sockets + crypto
        if (ctx.target.result.os.tag == .macos) { net.root_module.linkFramework("Security", .{}); net.root_module.linkFramework("CoreFoundation", .{}); } // https (tls/TlsApple.cpp)
        if (ctx.target.result.os.tag == .windows) { net.root_module.linkSystemLibrary("ws2_32", .{}); net.root_module.linkSystemLibrary("advapi32", .{}); net.root_module.linkSystemLibrary("iphlpapi", .{}); net.root_module.linkSystemLibrary("secur32", .{}); net.root_module.linkSystemLibrary("crypt32", .{}); }
        // Monocypher (BSD-2 / CC0): X25519, BLAKE2b, XChaCha20-Poly1305 for our transport (udp/PeerTransport.cpp)
        net.root_module.addIncludePath(b.path("vendor/monocypher"));
        net.root_module.addCSourceFiles(.{ .root = b.path("vendor/monocypher"), .files = &.{"monocypher.c"}, .flags = &.{ "-std=c99", "-O3" } });
    }

    // UI: retained tree + flexbox layout + CSS/HTML subsets, drawn through IRenderer2D.
    const ui = engineModule(ctx, core, "ui", &.{ "CssSyntax.cpp", "Document.cpp", "Widgets.cpp", "Draw.cpp", "Markup.cpp", "Media.cpp", "ScenePlayer.cpp", "SceneModule.cpp", "UiModule.cpp", "PauseMenu.cpp" }, null);

    if (web) {
        // WebGPU backend tests for the browser: zig build -Dtarget=wasm32-wasi -> zig-out/web/gfx_web_tests.html
        // (serve the folder over HTTP; tools/web/run_gfx_web_tests.py runs it in headless Chrome).
        const web_tests = b.addExecutable(.{ .name = "gfx_web_tests", .root_module = newModule(ctx) });
        web_tests.wasi_exec_model = .reactor;
        web_tests.entry = .disabled;
        web_tests.rdynamic = true;
        web_tests.initial_memory = 64 * 1024 * 1024;
        web_tests.max_memory = 512 * 1024 * 1024;
        web_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"gfx_web_tests.cpp"}, .flags = ctx.cpp });
        web_tests.root_module.addIncludePath(b.path("core/include"));
        web_tests.root_module.addIncludePath(b.path("lib/gfx/include"));
        for ([_]*std.Build.Step.Compile{ gfx, core }) |lib| web_tests.root_module.linkLibrary(lib);
        b.getInstallStep().dependOn(&b.addInstallArtifact(web_tests, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("apps/web/macro_webgpu.js", "web/macro_webgpu.js");
        b.installFile("tools/web/gfx_web_tests.html", "web/gfx_web_tests.html");
        // File system storage tests for the browser (save:// through IndexedDB / localStorage, a reload apart):
        // zig-out/web/fs_web_tests.html, run by tools/web/run_gfx_web_tests.py --fs.
        const fs_tests = b.addExecutable(.{ .name = "fs_web_tests", .root_module = newModule(ctx) });
        fs_tests.wasi_exec_model = .reactor;
        fs_tests.entry = .disabled;
        fs_tests.rdynamic = true;
        fs_tests.initial_memory = 64 * 1024 * 1024;
        fs_tests.max_memory = 512 * 1024 * 1024;
        fs_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"fs_web_tests.cpp"}, .flags = ctx.cpp });
        fs_tests.root_module.addIncludePath(b.path("core/include"));
        fs_tests.root_module.linkLibrary(core);
        b.getInstallStep().dependOn(&b.addInstallArtifact(fs_tests, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("tools/web/fs_web_tests.html", "web/fs_web_tests.html");
        b.installFile("apps/web/macro_web.js", "web/macro_web.js"); // (the fs page uses its storage mirror: a 404 failed every browser run)
        // Mods in the browser's own WebAssembly engine: zig-out/web/mods_web_tests.html, run by run_gfx_web_tests.py --mods.
        const mods_tests = b.addExecutable(.{ .name = "mods_web_tests", .root_module = newModule(ctx) });
        mods_tests.wasi_exec_model = .reactor;
        mods_tests.entry = .disabled;
        mods_tests.rdynamic = true;
        mods_tests.initial_memory = 32 * 1024 * 1024;
        mods_tests.max_memory = 256 * 1024 * 1024;
        mods_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"mods_web_tests.cpp"}, .flags = ctx.cpp });
        mods_tests.root_module.addIncludePath(b.path("core/include"));
        mods_tests.root_module.addIncludePath(b.path("lib/wasm/include"));
        mods_tests.root_module.addIncludePath(b.path("modules/mods/include"));
        for ([_]*std.Build.Step.Compile{ mods, wasm_lib, core }) |lib| mods_tests.root_module.linkLibrary(lib);
        b.getInstallStep().dependOn(&b.addInstallArtifact(mods_tests, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("tools/web/mods_web_tests.html", "web/mods_web_tests.html");
        b.installFile("tests/mods/hello.wasm", "web/mods/hello.wasm");
        b.installFile("tests/mods/greedy.wasm", "web/mods/greedy.wasm");
        // net::HttpClient over fetch() in the browser: zig-out/web/net_web_tests.html, run by tools/web/run_gfx_web_tests.py --net.
        const net_tests = b.addExecutable(.{ .name = "net_web_tests", .root_module = newModule(ctx) });
        net_tests.wasi_exec_model = .reactor;
        net_tests.entry = .disabled;
        net_tests.rdynamic = true;
        net_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"net_web_tests.cpp"}, .flags = ctx.cpp });
        addAllPublicIncludes(b, net_tests.root_module);
        for ([_]*std.Build.Step.Compile{ net, core }) |lib| net_tests.root_module.linkLibrary(lib);
        b.getInstallStep().dependOn(&b.addInstallArtifact(net_tests, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("tools/web/net_web_tests.html", "web/net_web_tests.html");
        // The browser's image decoder behind IMediaCodecs: zig-out/web/media_web_tests.html, run by run_gfx_web_tests.py --media.
        const media_tests = b.addExecutable(.{ .name = "media_web_tests", .root_module = newModule(ctx) });
        media_tests.wasi_exec_model = .reactor;
        media_tests.entry = .disabled;
        media_tests.rdynamic = true;
        media_tests.initial_memory = 64 * 1024 * 1024;
        media_tests.max_memory = 512 * 1024 * 1024;
        media_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"media_web_tests.cpp"}, .flags = ctx.cpp });
        addAllPublicIncludes(b, media_tests.root_module);
        for ([_]*std.Build.Step.Compile{ media, core }) |lib| media_tests.root_module.linkLibrary(lib);
        b.getInstallStep().dependOn(&b.addInstallArtifact(media_tests, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("tools/web/media_web_tests.html", "web/media_web_tests.html");
        b.installFile("tests/data/anim/dot.gif", "web/media/dot.gif");
        b.installFile("tests/data/anim/dot.webp", "web/media/dot.webp");
        b.installFile("tests/data/anim/dot.avif", "web/media/dot.avif");
        b.installFile("tests/data/tls/README.txt", "web/media/README.txt");
        // The voice / text chat in the browser (apps/voice_chat): zig-out/web/voice_chat.html, joins over WebSocket.
        const chat_web = b.addExecutable(.{ .name = "voice_chat", .root_module = newModule(ctx) });
        chat_web.wasi_exec_model = .reactor;
        chat_web.entry = .disabled;
        chat_web.rdynamic = true;
        chat_web.initial_memory = 64 * 1024 * 1024;
        chat_web.max_memory = 512 * 1024 * 1024;
        chat_web.root_module.addCSourceFiles(.{ .root = b.path("apps"), .files = &.{ "web/web_main.cpp", "voice_chat/main.cpp" }, .flags = ctx.cpp });
        addAllPublicIncludes(b, chat_web.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, input, physics, audio, media, render, ui, net, gfx, core }) |lib| chat_web.root_module.linkLibrary(lib);
        b.getInstallStep().dependOn(&b.addInstallArtifact(chat_web, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("apps/voice_chat/voice_chat.html", "web/voice_chat.html");
        // The Twitch chat viewer in the browser (apps/twitch_chat): zig-out/web/twitch_chat.html?channel=NAME.
        const twitch_web = b.addExecutable(.{ .name = "twitch_chat", .root_module = newModule(ctx) });
        twitch_web.wasi_exec_model = .reactor;
        twitch_web.entry = .disabled;
        twitch_web.rdynamic = true;
        twitch_web.initial_memory = 64 * 1024 * 1024;
        twitch_web.max_memory = 512 * 1024 * 1024;
        twitch_web.root_module.addCSourceFiles(.{ .root = b.path("apps"), .files = &.{ "web/web_main.cpp", "twitch_chat/main.cpp" }, .flags = ctx.cpp });
        addAllPublicIncludes(b, twitch_web.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, input, physics, audio, media, render, ui, net, gfx, core }) |lib| twitch_web.root_module.linkLibrary(lib);
        b.getInstallStep().dependOn(&b.addInstallArtifact(twitch_web, .{ .dest_dir = .{ .override = .{ .custom = "web" } } }).step);
        b.installFile("apps/twitch_chat/twitch_chat.html", "web/twitch_chat.html");
        // The UI font for the web pages (engine:// on the web = preloaded files under assets/engine/; without it the
        // chat drew in the pixel debug font). assets/files.txt lists what the page fetches.
        b.installFile("assets/fonts/NotoSans-Regular.ttf", "web/assets/engine/fonts/NotoSans-Regular.ttf");
        b.installFile("assets/fonts/OFL-NotoSans.txt", "web/assets/engine/fonts/OFL-NotoSans.txt");
        b.installFile("apps/web/files.txt", "web/assets/files.txt");
        return; // the Web host (apps/web) is linked by the game's build together with the game code
    }

    // ---------------------------------------------------------------- host executable (composition root)
    // A game package can brand the host: `b.dependency("macro_engine", .{ .host_name = "TurboRacers",
    // .default_game = "turbo_racers" })` -> an executable named after the game that loads it without --game.
    const host_name = b.option([]const u8, "host_name", "File name of the host executable") orelse "macro_host";
    const default_game = b.option([]const u8, "default_game", "Game module the host loads when --game is omitted") orelse "";
    const host = b.addExecutable(.{ .name = host_name, .root_module = newModule(ctx) });
    host.root_module.addCMacro("MACRO_DEFAULT_GAME", b.fmt("\"{s}\"", .{default_game}));
    // Identity for the per-user folders (save://, config://, ...): never change it after release.
    const app_name = b.option([]const u8, "app_name", "Name used for the window title and per-user folders") orelse "";
    const organization = b.option([]const u8, "organization", "Organisation folder for per-user files (Windows)") orelse "MacroEngine";
    host.root_module.addCMacro("MACRO_APP_NAME", b.fmt("\"{s}\"", .{app_name}));
    host.root_module.addCMacro("MACRO_ORGANIZATION", b.fmt("\"{s}\"", .{organization}));
    host.root_module.addCSourceFiles(.{ .root = b.path("apps/host"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
    addAllPublicIncludes(b, host.root_module); // only the composition root may see every module
    // Which engine modules the host carries: a game names what it uses, e.g. `.host_modules = "input,audio,render"`
    // (a 2D game without networking or physics), and only those libraries are compiled and linked (Zig builds only
    // what an artifact reaches). What a module needs comes with it: input and render bring the platform (window),
    // render brings media (image codecs). Default: all of them.
    const host_modules = b.option([]const u8, "host_modules", "Engine modules in the host, comma-separated: platform,input,physics,net,audio,media,render,ui (default: all but ui)") orelse "platform,input,physics,net,audio,media,render";
    // assets: what of the engine's assets/ the module reads at run time (engine://...), shipped only with it
    const HostModule = struct { name: []const u8, lib: *std.Build.Step.Compile, needs: []const []const u8 = &.{}, assets: []const []const u8 = &.{} };
    const host_choices = [_]HostModule{
        .{ .name = "platform", .lib = platform },
        .{ .name = "input", .lib = input, .needs = &.{"platform"} },
        .{ .name = "physics", .lib = physics },
        .{ .name = "net", .lib = net },
        .{ .name = "audio", .lib = audio },
        .{ .name = "media", .lib = media },
        .{ .name = "render", .lib = render, .needs = &.{ "platform", "media" } },
        .{ .name = "ui", .lib = ui, .needs = &.{ "platform", "input", "render", "media" }, .assets = &.{"fonts"} }, // the default UI font (Noto Sans)
    };
    var wanted: [host_choices.len]bool = @splat(false);
    var names = std.mem.tokenizeAny(u8, host_modules, ", ");
    while (names.next()) |name| {
        var found = false;
        for (host_choices, 0..) |m, i| {
            if (!std.mem.eql(u8, m.name, name)) continue;
            found = true;
            wanted[i] = true;
            for (m.needs) |need| for (host_choices, 0..) |n, j| {
                if (std.mem.eql(u8, n.name, need)) wanted[j] = true;
            };
        }
        if (!found) std.debug.panic("host_modules: unknown engine module '{s}' (platform, input, physics, net, audio, media, render, ui)", .{name});
    }
    // The engine assets the host's modules use, as one folder a game installs next to the host as engine_assets/
    // (engine.namedWriteFiles("engine_assets")): a game without the UI ships no fonts, one without VR no controller
    // models.
    const engine_assets = b.addNamedWriteFiles("engine_assets");
    for (host_choices, wanted) |m, on| {
        if (!on) continue;
        for (m.assets) |dir| _ = engine_assets.addCopyDirectory(b.path(b.fmt("assets/{s}", .{dir})), dir, .{});
    }
    // The notices shipped builds must carry (THIRD_PARTY.md, "What shipping a game requires"): installed by a game
    // as licenses/ next to its host.
    const licenses = b.addNamedWriteFiles("licenses");
    _ = licenses.addCopyFile(b.path("LICENSE"), "MacroEngine-LICENSE.txt");
    _ = licenses.addCopyFile(b.path("THIRD_PARTY.md"), "THIRD_PARTY.md");
    for ([_][2][]const u8{
        .{ "vendor/basisu/LICENSE", "basisu-LICENSE.txt" },      .{ "vendor/basisu/NOTICE", "basisu-NOTICE.txt" },
        .{ "vendor/basisu/zstd/LICENSE", "zstd-LICENSE.txt" },   .{ "vendor/box2d/LICENSE", "box2d-LICENSE.txt" },        .{ "vendor/box3d/LICENSE", "box3d-LICENSE.txt" },
        .{ "vendor/draco/LICENSE", "draco-LICENSE.txt" },        .{ "vendor/monocypher/LICENCE.md", "monocypher-LICENCE.txt" },
        .{ "vendor/opus/COPYING", "opus-LICENSE.txt" },
        .{ "vendor/meshoptimizer/LICENSE.md", "meshoptimizer-LICENSE.txt" }, .{ "vendor/miniaudio/LICENSE", "miniaudio-LICENSE.txt" },
        .{ "vendor/minigamepad/LICENSE", "minigamepad-LICENSE.txt" }, .{ "vendor/openxr/LICENSE", "openxr-LICENSE.txt" },
        .{ "vendor/rgfw/LICENSE", "rgfw-LICENSE.txt" },          .{ "vendor/smaa/LICENSE.txt", "smaa-LICENSE.txt" },
        .{ "vendor/stb/LICENSE", "stb-LICENSE.txt" }, .{ "vendor/ufbx/LICENSE", "ufbx-LICENSE.txt" },            .{ "vendor/vulkan/LICENSE.md", "vulkan-LICENSE.txt" },
        .{ "assets/fonts/OFL-NotoSans.txt", "NotoSans-OFL.txt" }, .{ "assets/nedo/LICENSE-NeDO.txt", "NeDO-LICENSE.txt" },
        .{ "assets/vr/controllers/LICENSE-webxr-input-profiles.md", "webxr-input-profiles-LICENSE.txt" },
    }) |f| _ = licenses.addCopyFile(b.path(f[0]), f[1]);
    for (host_choices, wanted) |m, on| {
        if (!on) continue;
        host.root_module.linkLibrary(m.lib);
        host.root_module.addCMacro(b.fmt("MACRO_HOST_{s}", .{std.ascii.allocUpperString(b.allocator, m.name) catch @panic("oom")}), "1");
    }
    if (wanted[6]) host.root_module.linkLibrary(gfx); // (the renderer's backends)
    for ([_]*std.Build.Step.Compile{ runtime, core }) |lib| host.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, host.root_module);
    if (ctx.target.result.os.tag == .windows) host.subsystem = .console;
    b.installArtifact(host);

    // ---------------------------------------------------------------- examples/stars (the guide's example game)
    // A game library like any game's: links macro_core only and reaches the modules through their interfaces.
    // `zig build stars` runs it in the host; the hot reload picks up a rebuilt library while it runs.
    {
        const stars = b.addLibrary(.{ .name = "stars", .linkage = .dynamic, .root_module = newModule(ctx) });
        stars.root_module.addCSourceFiles(.{ .root = b.path("examples/stars"), .files = &.{"stars.cpp"}, .flags = &cpp_flags });
        stars.root_module.addIncludePath(b.path("core/include"));
        stars.root_module.linkLibrary(core);
        const install_stars = b.addInstallArtifact(stars, .{ .dest_dir = .{ .override = .bin } });
        b.getInstallStep().dependOn(&install_stars.step);
        const run_stars = b.addRunArtifact(host);
        run_stars.addArgs(&.{ "--game", "stars", "--dir", "." });
        run_stars.setCwd(b.path("zig-out/bin")); // (the default install prefix)
        run_stars.addPassthruArgs();
        run_stars.step.dependOn(&install_stars.step);
        run_stars.step.dependOn(b.getInstallStep());
        b.step("stars", "Run the example game (examples/stars; extra options after --)").dependOn(&run_stars.step);
    }

    // ---------------------------------------------------------------- headless simulation library (RL / tests)
    const sim = b.addLibrary(.{ .name = "macro_sim", .linkage = .dynamic, .root_module = newModule(ctx) });
    sim.root_module.addCSourceFiles(.{ .root = b.path("apps/sim"), .files = &.{"macro_sim.cpp"}, .flags = &cpp_flags });
    sim.root_module.addIncludePath(b.path("apps/sim"));
    addAllPublicIncludes(b, sim.root_module);
    for ([_]*std.Build.Step.Compile{ runtime, physics, core }) |lib| sim.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, sim.root_module);
    sim.installHeader(b.path("apps/sim/macro_sim.h"), "macro_sim.h");
    b.installArtifact(sim);

    // ---------------------------------------------------------------- model_viewer (glTF, 3D renderer)
    {
        const viewer = b.addExecutable(.{ .name = "model_viewer", .root_module = newModule(ctx) });
        viewer.root_module.addCSourceFiles(.{ .root = b.path("apps/model_viewer"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, viewer.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, ui, platform, input, media, render, models, vr, gfx, core }) |lib| viewer.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, viewer.root_module);
        b.installArtifact(viewer);
    }
    // ---------------------------------------------------------------- vr_lab (VR test app: docs/testing/vr-psvr2-steamvr.md)
    if (!web) {
        const vrlab = b.addExecutable(.{ .name = "vr_lab", .root_module = newModule(ctx) });
        vrlab.root_module.addCSourceFiles(.{ .root = b.path("apps/vr_lab"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, vrlab.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, ui, platform, input, media, render, models, vr, gfx, core }) |lib| vrlab.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, vrlab.root_module);
        b.installArtifact(vrlab);
    }
    // ---------------------------------------------------------------- net_test (two processes over UDP; CI "net" job)
    if (!web) {
        const nt = b.addExecutable(.{ .name = "net_test", .root_module = newModule(ctx) });
        nt.root_module.addCSourceFiles(.{ .root = b.path("apps/net_test"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, nt.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, net, core }) |lib| nt.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, nt.root_module);
        b.installArtifact(nt);
    }
    // ---------------------------------------------------------------- editor (hierarchy, inspector, scene view, prefabs, play-in-editor)
    if (!web) {
        const editor = b.addExecutable(.{ .name = "editor", .root_module = newModule(ctx) });
        editor.root_module.addCSourceFiles(.{ .root = b.path("apps/editor"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, editor.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, input, media, render, gfx, core }) |lib| editor.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, editor.root_module);
        b.installArtifact(editor);
    }

    // ---------------------------------------------------------------- input_lab (keys, combos, gamepads, motion, rumble, haptics)
    if (!web) {
        const ilab = b.addExecutable(.{ .name = "input_lab", .root_module = newModule(ctx) });
        ilab.root_module.addCSourceFiles(.{ .root = b.path("apps/input_lab"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, ilab.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, input, media, render, audio, gfx, core }) |lib| ilab.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, ilab.root_module);
        b.installArtifact(ilab);
    }
    // ---------------------------------------------------------------- audio_lab (spatial audio + DSP listening test)
    if (!web) {
        const lab = b.addExecutable(.{ .name = "audio_lab", .root_module = newModule(ctx) });
        lab.root_module.addCSourceFiles(.{ .root = b.path("apps/audio_lab"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, lab.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, ui, platform, input, render, audio, spatial_audio, gfx, core }) |lib| lab.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, lab.root_module);
        b.installArtifact(lab);
    }
    // ---------------------------------------------------------------- lab3d (manual test scenes: physics, rendering, audio room)
    if (!web) {
        const lab3d = b.addExecutable(.{ .name = "lab3d", .root_module = newModule(ctx) });
        lab3d.root_module.addCSourceFiles(.{ .root = b.path("apps/lab3d"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, lab3d.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, ui, platform, input, media, render, models, physics3d, audio, spatial_audio, gfx, core }) |lib| lab3d.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, lab3d.root_module);
        b.installArtifact(lab3d);
    }
    // ---------------------------------------------------------------- drive_range (vehicle + soft ground + ropes demo)
    if (!web) {
        const drive_range = b.addExecutable(.{ .name = "drive_range", .root_module = newModule(ctx) });
        drive_range.root_module.addCSourceFiles(.{ .root = b.path("apps/drive_range"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, drive_range.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, ui, platform, input, media, render, gfx, core }) |lib| drive_range.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, drive_range.root_module);
        b.installArtifact(drive_range);
    }
    // ---------------------------------------------------------------- voice_chat (the p2p voice / text chat demo)
    if (!web) {
        const voice_chat = b.addExecutable(.{ .name = "voice_chat", .root_module = newModule(ctx) });
        voice_chat.root_module.addCSourceFiles(.{ .root = b.path("apps/voice_chat"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, voice_chat.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, ui, input, media, render, models, audio, gfx, net, core }) |lib| voice_chat.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, voice_chat.root_module);
        b.installArtifact(voice_chat);
    }
    // ---------------------------------------------------------------- twitch_chat (demo app: chat + 7TV / BTTV / FFZ emotes)
    if (!web) {
        const twitch_chat = b.addExecutable(.{ .name = "twitch_chat", .root_module = newModule(ctx) });
        twitch_chat.root_module.addCSourceFiles(.{ .root = b.path("apps/twitch_chat"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, twitch_chat.root_module);
        twitch_chat.root_module.addIncludePath(b.path("modules/net/include"));
        for ([_]*std.Build.Step.Compile{ runtime, platform, ui, input, media, render, models, audio, gfx, net, core }) |lib| twitch_chat.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, twitch_chat.root_module);
        b.installArtifact(twitch_chat);
    }
    // ---------------------------------------------------------------- ui_demo (HTML/CSS screens)
    if (!web) {
        const ui_demo = b.addExecutable(.{ .name = "ui_demo", .root_module = newModule(ctx) });
        ui_demo.root_module.addCSourceFiles(.{ .root = b.path("apps/ui_demo"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, ui_demo.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, ui, input, media, render, models, audio, gfx, core }) |lib| ui_demo.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, ui_demo.root_module);
        b.installArtifact(ui_demo);
    }

    // ---------------------------------------------------------------- stress (engine stress scenarios)
    if (!web) {
        const stress = b.addExecutable(.{ .name = "stress", .root_module = newModule(ctx) });
        stress.root_module.addCSourceFiles(.{ .root = b.path("apps/stress"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, stress.root_module);
        for ([_]*std.Build.Step.Compile{ runtime, platform, input, media, render, models, physics, physics3d, audio, spatial_audio, gfx, core }) |lib| stress.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, stress.root_module);
        b.installArtifact(stress);
    }

    // ---------------------------------------------------------------- fuzz (zig build fuzz)
    // The engine's own text parsers (bindings, threads.txt, URIs, command line) with mutated inputs, compiled from
    // source with libc++ bounds checks and UBSan traps: any out-of-range access aborts.
    const fuzz = b.addExecutable(.{ .name = "fuzz_parsers", .root_module = newModule(ctx) });
    const fuzz_flags = [_][]const u8{ "-std=c++20", "-g", "-Wno-macro-redefined", "-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG", "-fsanitize=undefined", "-fsanitize-trap=undefined" };
    fuzz.root_module.addCSourceFiles(.{ .root = b.path("."), .files = &.{ "tests/fuzz_parsers.cpp", "core/src/Pack.cpp", "core/src/Sequencer.cpp", "core/src/Ecs.cpp", "core/src/Tilemap.cpp", "core/src/media/SpriteSheet.cpp", "core/src/media/ImageOps.cpp", "core/src/text/LineBreak.cpp", "core/src/ThreadBudget.cpp", "core/src/JobSystem.cpp", "core/src/Uri.cpp", "core/src/Format.cpp", "core/src/PlatformEvents.cpp", "core/src/input/Bindings.cpp", "runtime/src/CommandLine.cpp", "core/src/Json.cpp", "core/src/Gguf.cpp", "core/src/Gltf.cpp", "core/src/GltfDraco.cpp", "core/src/MeshFormats.cpp", "core/src/Usd.cpp", "core/src/Fbx.cpp", "core/src/render/Shapes.cpp", "core/src/render/Mesh3D.cpp", "core/src/Profiler.cpp", "core/src/render/Splats.cpp", "core/src/anim/Pose.cpp", "core/src/anim/AnimGraph.cpp", "core/src/anim/Inertialize.cpp", "core/src/anim/AnimGraphFile.cpp", "core/src/audio/Hrtf.cpp", "core/src/audio/Dsp.cpp", "core/src/simd/Fft.cpp", "core/src/Localisation.cpp", "core/src/FileSystem.cpp", "core/src/DirectoryMount.cpp", "core/src/Cpu.cpp", "core/src/Utf8Path.cpp", "vendor/meshoptimizer/vertexcodec.cpp", "vendor/meshoptimizer/indexcodec.cpp", "vendor/meshoptimizer/vertexfilter.cpp", "core/src/Dialogue.cpp", "core/src/TextEdit.cpp", "core/src/Settings.cpp", "core/src/Events.cpp", "modules/ui/src/CssSyntax.cpp", "modules/ui/src/Document.cpp", "modules/ui/src/Draw.cpp", "modules/ui/src/Markup.cpp", "modules/ui/src/Media.cpp", "modules/media/src/Tiff.cpp", "modules/media/src/Mp4Demux.cpp", "modules/media/src/Ktx2.cpp", "modules/net/src/loopback/LoopbackTransport.cpp", "modules/net/src/udp/Datagram.cpp", "modules/net/src/udp/PeerTransport.cpp", "modules/net/src/Resolver.cpp", "modules/net/src/udp/Aead.cpp", "modules/net/src/NetSession.cpp", "modules/net/src/RollbackSession.cpp", "modules/net/src/AvatarSync.cpp", "lib/wasm/src/WasmDecode.cpp", "lib/wasm/src/WasmInstance.cpp", "lib/wasm/src/WasmJit.cpp", "lib/wasm/src/WasmJitX64.cpp", "lib/wasm/src/WasmJitArm64.cpp", "lib/wasm/src/WasmFuel.cpp", "lib/wasm/src/WasmBrowser.cpp" }, .flags = &fuzz_flags });
    fuzz.root_module.addIncludePath(b.path("vendor/basisu/transcoder"));
    fuzz.root_module.linkLibrary(basis_lib);
    fuzz.root_module.linkLibrary(stb_media);
    if (ctx.target.result.os.tag == .windows) { fuzz.root_module.linkSystemLibrary("ws2_32", .{}); fuzz.root_module.linkSystemLibrary("advapi32", .{}); fuzz.root_module.linkSystemLibrary("iphlpapi", .{}); }
    fuzz.root_module.addIncludePath(b.path("vendor/meshoptimizer"));
    fuzz.root_module.addIncludePath(b.path("vendor/ufbx"));
    fuzz.root_module.addCSourceFiles(.{ .root = b.path("vendor/ufbx"), .files = &.{"ufbx.c"}, .flags = &(c_flags ++ [_][]const u8{"-DUFBX_NO_STDIO"}) });
    fuzz.root_module.addIncludePath(b.path("vendor/monocypher"));
    fuzz.root_module.addCSourceFiles(.{ .root = b.path("vendor/monocypher"), .files = &.{"monocypher.c"}, .flags = &.{"-std=c99"} });
    for ([_][]const u8{ "vendor/draco/src", "vendor/draco/gen" }) |dir| fuzz.root_module.addIncludePath(b.path(dir));
    fuzz.root_module.addCSourceFiles(.{ .root = b.path("vendor/draco/src/draco"), .files = &draco_sources, .flags = &.{ "-std=c++17", "-Wno-everything" } });
    for ([_][]const u8{ "core/include", "lib/wasm/include", "modules/input/include", "runtime/include", "modules/platform/include", "modules/ui/include", "modules/net/include", "modules/media/src" }) |dir| fuzz.root_module.addIncludePath(b.path(dir));
    b.step("fuzz", "Fuzz the engine's text parsers (bounds-checked build)").dependOn(&b.addRunArtifact(fuzz).step);
    // A short round in every test run (fixed seeds, a few seconds): a parser crash fails `zig build test` too.
    const run_fuzz_short = b.addRunArtifact(fuzz);
    run_fuzz_short.addArg("--short");
    b.step("fuzz-short", "A short fuzz round (fixed seeds; also part of zig build test)").dependOn(&run_fuzz_short.step);

    // ---------------------------------------------------------------- tas (the scripted app tests, headless)
    if (!web) {
        const tas = b.step("tas", "Run the TAS app tests headless (tests/tas/*.tas; skips without a display)");
        const run_tas = b.addSystemCommand(&.{ "python3", "tools/tas/run_tas.py" });
        run_tas.setCwd(b.path("."));
        run_tas.step.dependOn(b.getInstallStep()); // the runner needs the apps in zig-out/bin
        tas.dependOn(&run_tas.step);
    }

    // ---------------------------------------------------------------- mod SDK
    // zig-out/mods: the C header mods include and an example mod, built here for wasm32 (so the SDK always compiles).
    // What mods of this game may use (the engine's core API; a game's own functions go in its ModApi::CHeader):
    //   -Dmod-caps=core,...   host-function capabilities in the header      -Dmod-sdk-parts=vec,noise,color  C++ SDK parts
    // Either one regenerates zig-out/mods/include/macro_mod.h with mod_tool (native builds; cross builds keep the full one).
    const mod_caps = b.option([]const u8, "mod-caps", "Mod header: host-function capabilities, comma-separated (default: all the engine has)");
    const mod_parts = b.option([]const u8, "mod-sdk-parts", "Mod C++ SDK parts, comma-separated: vec, noise, color (default: all; '' = scalar maths only)");
    const host_target = ctx.target.result.os.tag == b.graph.host.result.os.tag and ctx.target.result.cpu.arch == b.graph.host.result.cpu.arch;
    const custom_mod_header = (mod_caps != null or mod_parts != null) and host_target;
    if (!custom_mod_header) b.installFile("sdk/mods/include/macro_mod.h", "mods/include/macro_mod.h");
    b.installFile("sdk/mods/example/mod.c", "mods/example/mod.c");
    b.installFile("sdk/mods/example/mod.json", "mods/example/mod.json");
    {
        const mod_module = b.createModule(.{
            .target = b.resolveTargetQuery(.{ .cpu_arch = .wasm32, .os_tag = .freestanding }),
            .optimize = .ReleaseSmall,
        });
        mod_module.addCSourceFiles(.{ .root = b.path("sdk/mods/example"), .files = &.{"mod.c"}, .flags = &.{"-std=c11"} });
        mod_module.addIncludePath(b.path("sdk/mods/include"));
        const example_mod = b.addExecutable(.{ .name = "mod", .root_module = mod_module });
        example_mod.entry = .disabled;
        const install_mod = b.addInstallFileWithDir(example_mod.getEmittedBin(), .prefix, "mods/example/mod.wasm");
        b.getInstallStep().dependOn(&install_mod.step);
        // the C++ SDK (header only, freestanding) and its example
        const cpp_module = b.createModule(.{
            .target = b.resolveTargetQuery(.{ .cpu_arch = .wasm32, .os_tag = .freestanding }),
            .optimize = .ReleaseSmall,
        });
        cpp_module.addCSourceFiles(.{ .root = b.path("sdk/mods/example_cpp"), .files = &.{"mod.cpp"}, .flags = &.{ "-std=c++20", "-fno-exceptions", "-fno-rtti" } });
        cpp_module.addIncludePath(b.path("sdk/mods/include"));
        const cpp_mod = b.addExecutable(.{ .name = "mod_cpp", .root_module = cpp_module });
        cpp_mod.entry = .disabled;
        b.getInstallStep().dependOn(&b.addInstallFileWithDir(cpp_mod.getEmittedBin(), .prefix, "mods/example_cpp/mod.wasm").step);
    }
    b.installFile("sdk/mods/include/macro_mod.hpp", "mods/include/macro_mod.hpp");
    b.installFile("sdk/mods/example_cpp/mod.cpp", "mods/example_cpp/mod.cpp");
    b.installFile("sdk/mods/example_cpp/mod.json", "mods/example_cpp/mod.json");

    // ---------------------------------------------------------------- tests
    const tests = b.addExecutable(.{ .name = "core_tests", .root_module = newModule(ctx) });
    tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"core_tests.cpp"}, .flags = &cpp_flags });
    tests.root_module.linkLibrary(core);
    tests.root_module.addIncludePath(b.path("vendor/meshoptimizer")); // (the meshopt glTF test encodes its own data)
    const run_tests = b.addRunArtifact(tests);
    run_tests.addPassthruArgs(); // (zig build ... -- --only=NAME etc.: tests/TestArgs.hpp)
    run_tests.setCwd(b.path(".")); // (reads fonts from assets/ and tests/data/)
    const core_test_step = b.step("core-test", "Run only the core unit tests (fast iteration)");
    core_test_step.dependOn(&run_tests.step);
    const test_step = b.step("test", "Run core unit tests and module integration tests (plus a short fuzz round)");
    test_step.dependOn(&run_tests.step);
    const wasm_tests = b.addExecutable(.{ .name = "wasm_tests", .root_module = newModule(ctx) });
    wasm_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"wasm_tests.cpp"}, .flags = &cpp_flags });
    wasm_tests.root_module.addIncludePath(b.path("lib/wasm/include"));
    wasm_tests.root_module.addIncludePath(b.path("modules/mods/include"));
    for ([_]*std.Build.Step.Compile{ mods, wasm_lib, core }) |lib| wasm_tests.root_module.linkLibrary(lib);
    const run_wasm_tests = b.addRunArtifact(wasm_tests);
    run_wasm_tests.addPassthruArgs(); // (zig build ... -- --only=NAME etc.: tests/TestArgs.hpp)
    run_wasm_tests.setCwd(b.path("."));
    const wasm_test_step = b.step("wasm-test", "Run the WebAssembly runtime tests (spec suite + budgets; -- --only=filter)");
    wasm_test_step.dependOn(&run_wasm_tests.step);
    test_step.dependOn(&run_wasm_tests.step);
    test_step.dependOn(&run_fuzz_short.step);

    const module_tests = b.addExecutable(.{ .name = "module_tests", .root_module = newModule(ctx) });
    module_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{ "module_tests.cpp", "interface_tests.cpp" }, .flags = &cpp_flags });
    addAllPublicIncludes(b, module_tests.root_module);
    // Designed modules (interfaces only so far): compiled by the tests so the headers stay valid.
    module_tests.root_module.addIncludePath(b.path("modules/net/include"));
    module_tests.root_module.addIncludePath(b.path("modules/spatial_audio/include"));
    module_tests.root_module.addIncludePath(b.path("modules/audio/include"));
    module_tests.root_module.addIncludePath(b.path("vendor/miniaudio"));
    for ([_]*std.Build.Step.Compile{ runtime, input, physics, physics3d, models, media, vr, spatial_audio, audio, ui, steam, net, mods, wasm_lib, render, gfx, core }) |lib| module_tests.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, module_tests.root_module);
    const run_module_tests = b.addRunArtifact(module_tests);
    run_module_tests.addPassthruArgs(); // (zig build ... -- --only=NAME etc.: tests/TestArgs.hpp)
    test_step.dependOn(&run_module_tests.step);
    b.step("module-test", "Run only the module tests").dependOn(&run_module_tests.step);

    const gfx_tests = b.addExecutable(.{ .name = "gfx_tests", .root_module = newModule(ctx) });
    gfx_tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"gfx_tests.cpp"}, .flags = &cpp_flags });
    gfx_tests.root_module.addIncludePath(b.path("core/include"));
    gfx_tests.root_module.addIncludePath(b.path("lib/gfx/include"));
    gfx_tests.root_module.addIncludePath(b.path("vendor/vulkan")); // the Export test drives Vulkan directly
    for ([_]*std.Build.Step.Compile{ gfx, core }) |lib| gfx_tests.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, gfx_tests.root_module);
    const run_gfx_tests = b.addRunArtifact(gfx_tests);
    run_gfx_tests.addPassthruArgs(); // (zig build ... -- --only=NAME etc.: tests/TestArgs.hpp)
    test_step.dependOn(&run_gfx_tests.step);
    b.step("gfx-test", "Run only the gfx (renderer) tests").dependOn(&run_gfx_tests.step);

    // ---------------------------------------------------------------- gfx demo: a CRT pipeline on the software backend
    const gfx_demo = b.addExecutable(.{ .name = "gfx_crt_demo", .root_module = newModule(ctx) });
    gfx_demo.root_module.addCSourceFiles(.{ .root = b.path("apps/gfx_demo"), .files = &.{"crt_demo.cpp"}, .flags = &cpp_flags });
    gfx_demo.root_module.addIncludePath(b.path("core/include"));
    gfx_demo.root_module.addIncludePath(b.path("lib/gfx/include"));
    gfx_demo.root_module.addIncludePath(b.path("vendor/stb"));
    gfx_demo.root_module.addIncludePath(b.path("runtime/include"));
    gfx_demo.root_module.addIncludePath(b.path("modules/platform/include"));
    for ([_]*std.Build.Step.Compile{ gfx, platform, runtime, core }) |lib| gfx_demo.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, gfx_demo.root_module);
    b.installArtifact(gfx_demo);
    const bench = b.addExecutable(.{ .name = "gfx_raster_bench", .root_module = newModule(ctx) });
    bench.root_module.addCSourceFiles(.{ .root = b.path("apps/gfx_demo"), .files = &.{"raster_bench.cpp"}, .flags = &cpp_flags });
    bench.root_module.addIncludePath(b.path("core/include"));
    bench.root_module.addIncludePath(b.path("lib/gfx/include"));
    for ([_]*std.Build.Step.Compile{ gfx, core }) |lib| bench.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, bench.root_module);
    b.installArtifact(bench);
    const op_bench = b.addExecutable(.{ .name = "op_bench", .root_module = newModule(ctx) }); // per-op perf (CI "ops" job)
    op_bench.root_module.addCSourceFiles(.{ .root = b.path("apps/gfx_demo"), .files = &.{"op_bench.cpp"}, .flags = &cpp_flags });
    op_bench.root_module.addIncludePath(b.path("core/include"));
    op_bench.root_module.addIncludePath(b.path("lib/gfx/include"));
    for ([_]*std.Build.Step.Compile{ gfx, core }) |lib| op_bench.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, op_bench.root_module);
    b.installArtifact(op_bench);
    const op_bench_run = b.addRunArtifact(op_bench);
    op_bench_run.addPassthruArgs();
    b.step("op-bench", "Time each gfx op on its own (software + GPU): `zig build op-bench -- --op rt.trace`").dependOn(&op_bench_run.step);
    const gltf_info = b.addExecutable(.{ .name = "gltf_info", .root_module = newModule(ctx) });
    gltf_info.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"gltf_info.cpp"}, .flags = &cpp_flags });
    gltf_info.root_module.addIncludePath(b.path("core/include"));
    gltf_info.root_module.linkLibrary(core);
    linkPlatformLibraries(ctx, gltf_info.root_module);
    b.installArtifact(gltf_info);
    if (!web) { // media coverage (CI): files through the engine's own image and audio decoders
        const macro_relay = b.addExecutable(.{ .name = "macro_relay", .root_module = newModule(ctx) });
        macro_relay.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"macro_relay.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, macro_relay.root_module);
        for ([_]*std.Build.Step.Compile{ net, core }) |lib| macro_relay.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, macro_relay.root_module);
        b.installArtifact(macro_relay);
        const mod_tool = b.addExecutable(.{ .name = "mod_tool", .root_module = newModule(ctx) }); // keygen / sign / verify / pack / install / check
        mod_tool.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"mod_tool.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, mod_tool.root_module);
        for ([_]*std.Build.Step.Compile{ net, mods, wasm_lib, core }) |lib| mod_tool.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, mod_tool.root_module);
        b.installArtifact(mod_tool);
        if (custom_mod_header) {
            const gen = b.addRunArtifact(mod_tool);
            gen.addArg("header");
            const header = gen.addOutputFileArg("macro_mod.h");
            if (mod_caps) |c| gen.addArgs(&.{ "--caps", c });
            if (mod_parts) |p| gen.addArgs(&.{ "--parts", p });
            b.getInstallStep().dependOn(&b.addInstallFileWithDir(header, .prefix, "mods/include/macro_mod.h").step);
        }
        const macro_pack = b.addExecutable(.{ .name = "macro_pack", .root_module = newModule(ctx) }); // keygen / build / list / verify / header
        macro_pack.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"macro_pack.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, macro_pack.root_module);
        for ([_]*std.Build.Step.Compile{ net, core }) |lib| macro_pack.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, macro_pack.root_module);
        b.installArtifact(macro_pack);
        const net_sim = b.addExecutable(.{ .name = "net_sim", .root_module = newModule(ctx) });
        net_sim.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"net_sim.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, net_sim.root_module);
        for ([_]*std.Build.Step.Compile{ net, core }) |lib| net_sim.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, net_sim.root_module);
        b.installArtifact(net_sim);
        const net_probe = b.addExecutable(.{ .name = "net_probe", .root_module = newModule(ctx) });
        net_probe.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"net_probe.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, net_probe.root_module);
        net_probe.root_module.addIncludePath(b.path("vendor/monocypher"));
        for ([_]*std.Build.Step.Compile{ net, core }) |lib| net_probe.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, net_probe.root_module);
        b.installArtifact(net_probe);
        const media_info = b.addExecutable(.{ .name = "media_info", .root_module = newModule(ctx) });
        media_info.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"media_info.cpp"}, .flags = &cpp_flags });
        addAllPublicIncludes(b, media_info.root_module);
        media_info.root_module.addIncludePath(b.path("vendor/miniaudio"));
        for ([_]*std.Build.Step.Compile{ media, audio, core }) |lib| media_info.root_module.linkLibrary(lib);
        linkPlatformLibraries(ctx, media_info.root_module);
        b.installArtifact(media_info);
        // subsystem_stress: subsystems on doubling loads until a step passes the budget; heap counts, peak RSS, leak check
        const subsystem_stress = b.addExecutable(.{ .name = "subsystem_stress", .root_module = newModule(ctx) });
        subsystem_stress.root_module.addCSourceFiles(.{ .root = b.path("apps/tools"), .files = &.{"subsystem_stress.cpp"}, .flags = &cpp_flags });
        subsystem_stress.root_module.addIncludePath(b.path("core/include"));
        subsystem_stress.root_module.addIncludePath(b.path("modules/net/include"));
        subsystem_stress.root_module.linkLibrary(net);
        subsystem_stress.root_module.linkLibrary(core);
        linkPlatformLibraries(ctx, subsystem_stress.root_module);
        b.installArtifact(subsystem_stress);
    }
    const demo_run = b.addRunArtifact(gfx_demo);
    demo_run.addPassthruArgs();
    b.step("gfx-demo", "Run the CRT pipeline demo (software, or `-- vulkan` first; writes PNGs; `-- window` shows it live)").dependOn(&demo_run.step);
}

const openxr_loader_sources = [_][]const u8{
    "loader/api_layer_interface.cpp", "loader/loader_core.cpp",        "loader/loader_init_data.cpp", "loader/loader_instance.cpp",
    "loader/loader_logger.cpp",       "loader/loader_logger_recorders.cpp", "loader/loader_properties.cpp", "loader/manifest_file.cpp",
    "loader/runtime_interface.cpp",   "loader/xr_generated_loader.cpp", "common/filesystem_utils.cpp", "common/object_info.cpp",
    "jsoncpp/json_reader.cpp",        "jsoncpp/json_value.cpp",         "jsoncpp/json_writer.cpp",
};

const box3d_sources = [_][]const u8{
    "aabb.c",
    "arena_allocator.c",
    "bitset.c",
    "block_allocator.c",
    "body.c",
    "broad_phase.c",
    "capsule.c",
    "compound.c",
    "constraint_graph.c",
    "contact.c",
    "contact_solver.c",
    "convex_manifold.c",
    "core.c",
    "distance.c",
    "distance_joint.c",
    "dynamic_tree.c",
    "height_field.c",
    "hull.c",
    "id_pool.c",
    "island.c",
    "joint.c",
    "manifold.c",
    "math_functions.c",
    "mesh.c",
    "mesh_contact.c",
    "motion_lock_joint.c",
    "motor_joint.c",
    "mover.c",
    "mover_joint.c",
    "name_cache.c",
    "parallel_for.c",
    "parallel_joint.c",
    "physics_world.c",
    "pogo_joint.c",
    "prismatic_joint.c",
    "recording.c",
    "replay.c",
    "revolute_joint.c",
    "scheduler.c",
    "sensor.c",
    "shape.c",
    "simd.c",
    "solver.c",
    "solver_set.c",
    "sphere.c",
    "spherical_joint.c",
    "table.c",
    "timer.c",
    "tire_joint.c",
    "triangle_manifold.c",
    "types.c",
    "weld_joint.c",
    "wheel_joint.c",
    "wide4.c",
    "wide8.c",
    "world_snapshot.c",
};

const box2d_sources = [_][]const u8{
    "aabb.c",            "arena_allocator.c", "bitset.c",          "body.c",             "broad_phase.c",
    "constraint_graph.c", "contact.c",        "contact_solver.c",  "contact_solver_w4.c", "contact_solver_w8.c",
    "core.c",            "distance.c",        "distance_joint.c",  "dynamic_tree.c",     "geometry.c",
    "hull.c",            "id_pool.c",         "island.c",          "joint.c",            "manifold.c",
    "math_functions.c",  "motor_joint.c",     "mover.c",           "mover_joint.c",      "parallel_for.c",
    "physics_world.c",   "pogo_joint.c",      "prismatic_joint.c", "recording.c",        "replay.c",
    "revolute_joint.c",  "scheduler.c",       "sensor.c",          "shape.c",            "simd.c",
    "snapshot.c",        "solver.c",          "solver_set.c",      "table.c",            "timer.c",
    "types.c",           "weld_joint.c",      "wheel_joint.c",
};

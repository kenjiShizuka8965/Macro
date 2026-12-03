//! MacroEngine build (Zig 0.17).
//!
//!   zig build                      build engine libraries, host and headless sim library
//!   zig build test                 run core unit tests
//!   zig build -Dtarget=x86_64-windows-gnu    cross-compile for Windows
//!   zig build -Doptimize=ReleaseFast
//!
//! Module boundaries are ENFORCED here: every engine module is its own static library whose include
//! path contains only `core` and its own public headers. Including another module's header fails to
//! compile, so cross-module coupling (and circular dependencies) cannot be introduced by accident.
const std = @import("std");

const cpp_flags = [_][]const u8{ "-std=c++23", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-fno-sanitize=undefined" };
const c_flags = [_][]const u8{ "-std=c17", "-fno-sanitize=undefined" };

const Ctx = struct {
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
};

fn newModule(ctx: Ctx) *std.Build.Module {
    return ctx.b.createModule(.{
        .target = ctx.target,
        .optimize = ctx.optimize,
        .link_libc = true,
        .link_libcpp = true,
        .pic = true, // game libraries link macro_core into a shared object
    });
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
    lib.root_module.addCSourceFiles(.{ .root = ctx.b.path("modules/" ++ name ++ "/src"), .files = sources, .flags = &cpp_flags });
    lib.root_module.linkLibrary(core);
    lib.installHeadersDirectory(ctx.b.path("modules/" ++ name ++ "/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    ctx.b.installArtifact(lib);
    return lib;
}

fn addVendorC(ctx: Ctx, lib: *std.Build.Step.Compile, root: []const u8, files: []const []const u8, include: []const u8) void {
    lib.root_module.addCSourceFiles(.{ .root = ctx.b.path(root), .files = files, .flags = &c_flags });
    lib.root_module.addIncludePath(ctx.b.path(include));
}

fn addAllPublicIncludes(b: *std.Build, m: *std.Build.Module) void {
    for ([_][]const u8{ "core/include", "runtime/include", "modules/platform/include", "modules/render/include", "modules/audio/include", "modules/physics/include", "modules/input/include" }) |p|
        m.addIncludePath(b.path(p));
}

fn linkPlatformLibraries(ctx: Ctx, m: *std.Build.Module) void {
    const os = ctx.target.result.os.tag;
    switch (os) {
        .windows => {
            for ([_][]const u8{ "gdi32", "user32", "shell32", "opengl32", "winmm", "ole32" }) |l|
                m.linkSystemLibrary(l, .{});
        },
        .macos => {
            for ([_][]const u8{ "Cocoa", "CoreVideo", "IOKit", "OpenGL", "CoreAudio", "AudioToolbox", "CoreFoundation" }) |f|
                m.linkFramework(f, .{});
        },
        .linux => {
            // X11/GL are loaded at runtime (RGFW XDL, miniaudio backends): only libdl/libm/pthread needed.
            for ([_][]const u8{ "dl", "m", "pthread" }) |l| m.linkSystemLibrary(l, .{});
        },
        else => {},
    }
}

pub fn build(b: *std.Build) void {
    const ctx = Ctx{
        .b = b,
        .target = b.standardTargetOptions(.{}),
        .optimize = b.standardOptimizeOption(.{}),
    };

    // ---------------------------------------------------------------- core (no dependencies)
    const core = staticLib(ctx, "macro_core");
    core.root_module.addIncludePath(b.path("core/include"));
    core.root_module.addCSourceFiles(.{
        .root = b.path("core/src"),
        .files = &.{ "Assets.cpp", "DataChannels.cpp", "DynamicLibrary.cpp", "Ecs.cpp", "Events.cpp", "FileSystem.cpp", "Log.cpp", "PlatformEvents.cpp", "Scheduler.cpp" },
        .flags = &cpp_flags,
    });
    core.installHeadersDirectory(b.path("core/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    b.installArtifact(core);

    // ---------------------------------------------------------------- runtime (core only)
    const runtime = staticLib(ctx, "macro_runtime");
    runtime.root_module.addIncludePath(b.path("core/include"));
    runtime.root_module.addIncludePath(b.path("runtime/include"));
    runtime.root_module.addCSourceFiles(.{ .root = b.path("runtime/src"), .files = &.{ "Engine.cpp", "GameModuleHost.cpp" }, .flags = &cpp_flags });
    runtime.root_module.linkLibrary(core);
    runtime.installHeadersDirectory(b.path("runtime/include"), "", .{ .include_extensions = &.{ ".h", ".hpp" } });
    b.installArtifact(runtime);

    // ---------------------------------------------------------------- engine modules (core only)
    const platform = engineModule(ctx, core, "platform", &.{ "PlatformModule.cpp", "rgfw/RgfwWindow.cpp" }, "vendor/rgfw");
    addVendorC(ctx, platform, "modules/platform/src/rgfw", &.{"rgfw_impl.c"}, "vendor/rgfw");

    const render = engineModule(ctx, core, "render", &.{ "BatchRenderer2D.cpp", "RenderModule.cpp", "gl/GLLoader.cpp", "gl/GLRenderDevice.cpp" }, "vendor/stb");
    addVendorC(ctx, render, "modules/render/src", &.{"stb_impl.c"}, "vendor/stb");

    const audio = engineModule(ctx, core, "audio", &.{ "AudioModule.cpp", "miniaudio/MiniaudioDevice.cpp" }, "vendor/miniaudio");
    addVendorC(ctx, audio, "modules/audio/src/miniaudio", &.{"miniaudio_impl.c"}, "vendor/miniaudio");

    const physics = engineModule(ctx, core, "physics", &.{ "PhysicsModule.cpp", "box2d/Box2DPhysicsWorld.cpp" }, "vendor/box2d/include");
    addVendorC(ctx, physics, "vendor/box2d/src", &box2d_sources, "vendor/box2d/include");

    const input = engineModule(ctx, core, "input", &.{ "InputModule.cpp", "minigamepad/MinigamepadBackend.cpp" }, "vendor/minigamepad");
    addVendorC(ctx, input, "modules/input/src/minigamepad", &.{"minigamepad_impl.c"}, "vendor/minigamepad");

    // ---------------------------------------------------------------- host executable (composition root)
    const host = b.addExecutable(.{ .name = "macro_host", .root_module = newModule(ctx) });
    host.root_module.addCSourceFiles(.{ .root = b.path("apps/host"), .files = &.{"main.cpp"}, .flags = &cpp_flags });
    addAllPublicIncludes(b, host.root_module); // only the composition root may see every module
    for ([_]*std.Build.Step.Compile{ runtime, platform, input, physics, audio, render, core }) |lib| host.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, host.root_module);
    if (ctx.target.result.os.tag == .windows) host.subsystem = .console;
    b.installArtifact(host);

    // ---------------------------------------------------------------- headless simulation library (RL / tests)
    const sim = b.addLibrary(.{ .name = "macro_sim", .linkage = .dynamic, .root_module = newModule(ctx) });
    sim.root_module.addCSourceFiles(.{ .root = b.path("apps/sim"), .files = &.{"macro_sim.cpp"}, .flags = &cpp_flags });
    sim.root_module.addIncludePath(b.path("apps/sim"));
    addAllPublicIncludes(b, sim.root_module);
    for ([_]*std.Build.Step.Compile{ runtime, physics, core }) |lib| sim.root_module.linkLibrary(lib);
    linkPlatformLibraries(ctx, sim.root_module);
    sim.installHeader(b.path("apps/sim/macro_sim.h"), "macro_sim.h");
    b.installArtifact(sim);

    // ---------------------------------------------------------------- tests
    const tests = b.addExecutable(.{ .name = "core_tests", .root_module = newModule(ctx) });
    tests.root_module.addCSourceFiles(.{ .root = b.path("tests"), .files = &.{"core_tests.cpp"}, .flags = &cpp_flags });
    tests.root_module.linkLibrary(core);
    const run_tests = b.addRunArtifact(tests);
    b.step("test", "Run core unit tests").dependOn(&run_tests.step);
}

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

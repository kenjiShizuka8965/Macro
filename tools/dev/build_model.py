#!/usr/bin/env python3
"""What build.zig builds, read from its source lists: libraries, their sources and per-file flags, executables and
what they link. build.zig stays the reference; gen_cmake.py (CMakeLists.txt) and build.py (any compiler) read this.
Desktop targets only (Linux, Windows). Flags are written GCC/Clang style; build.py translates them for MSVC.

Placeholders in source lists: ${MACRO_DIALOGS} = the platform's file dialogs (see PLATFORMS).
"""
import re, pathlib

root = pathlib.Path(__file__).resolve().parents[2]
z = (root / "build.zig").read_text()


def strings(text):
    return re.findall(r'"([^"]+)"', text)


def array(name):
    return strings(re.search(r'const %s = \[_\]\[\]const u8\{(.*?)\};' % name, z, re.S).group(1))


core = strings(re.search(r'b\.path\("core/src"\),\s*\.files = &\.\{(.*?)\}', z, re.S).group(1))
runtime = strings(re.search(r'b\.path\("runtime/src"\), \.files = &\.\{(.*?)\}', z, re.S).group(1))
wasm = strings(re.search(r'engineLib\(ctx, core, "wasm", &\.\{(.*?)\}', z).group(1))
gfx = array("gfx_sources") + ["vulkan/VulkanApi.cpp", "vulkan/VulkanBackend.cpp", "webgpu/WebGpuUnavailable.cpp"]

modules = {}
for name, files, _vendor in re.findall(r'engineModule\(ctx, core, "(\w+)", &\.\{(.*?)\}, (null|"[^"]+")\)', z):
    if "web/" in files or ".mm" in files:
        continue  # web / Apple variants
    srcs = [("${MACRO_DIALOGS}" if f == "dialogs" else f) for f in re.findall(r'"([^"]+)"|\b(dialogs)\b', files) for f in [f[0] or f[1]]]
    modules[name] = ["modules/%s/src/%s" % (name, s) for s in srcs]

# the render module joins a fixed list with the GL files (std.mem.concat): both, as the desktop build has GL
m = re.search(r'const render_gl: .*? &\.\{(.*?)\} else', z)
r = re.search(r'engineModule\(ctx, core, "render", std\.mem\.concat\(.*?&\.\{ &\.\{(.*?)\}, render_gl', z)
modules["render"] = ["modules/render/src/" + f for f in strings(r.group(1)) + strings(m.group(1))]

# the net module is chosen by target (an if-expression): the desktop list
m = re.search(r'const net = engineModule\(ctx, core, "net", .*? else &\.\{(.*?)\}, null\)', z)
modules["net"] = ["modules/net/src/" + f for f in strings(m.group(1))]
modules["media"] += ["modules/media/src/" + f for f in ("Ktx2.cpp", "Tiff.cpp", "Mp4Demux.cpp")]
meshopt = ["vendor/meshoptimizer/" + f for f in array("meshopt_sources")]
draco = ["vendor/draco/src/draco/" + f for f in array("draco_sources")]
recast = ["vendor/recastnavigation/Recast/Source/" + f for f in array("recast_sources")] + ["vendor/recastnavigation/Detour/Source/" + f for f in array("detour_sources")]

vendor_c = {}  # module -> [files]
for mod, rootdir, listed, named in re.findall(r'addVendorC\(ctx, (\w+), "([^"]+)", &(?:\.\{(.*?)\}|(\w+))', z):
    files = strings(listed) if listed else array(named)
    vendor_c.setdefault(mod, []).extend("%s/%s" % (rootdir, f) for f in files)

openxr = ["vendor/openxr/src/" + f for f in array("openxr_loader_sources")]

public = ["core/include", "runtime/include", "lib/gfx/include", "lib/wasm/include"] + ["modules/%s/include" % m for m in modules]
vendor_inc = ["vendor/stb", "vendor/rgfw", "vendor/miniaudio", "vendor/minigamepad", "vendor/box2d/include", "vendor/box3d/include",
              "vendor/vulkan", "vendor/openxr/include", "vendor/openxr/src", "vendor/openxr/src/loader", "vendor/openxr/src/common",
              "vendor/openxr/src/jsoncpp/include", "modules/net/include",
              "vendor/meshoptimizer", "vendor/ufbx", "vendor/draco/src", "vendor/draco/gen", "vendor/recastnavigation/Recast/Include", "vendor/recastnavigation/Detour/Include", "vendor/basisu/transcoder", "vendor/smaa", "vendor/tinyexr"]
includes = public + vendor_inc

# Flags everywhere (= zig -Doptimize=fast), GCC/Clang spelling.
CXX_FLAGS = ["-std=c++20", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-fno-math-errno"]
C_FLAGS = ["-std=c17", "-fno-math-errno"]
OPT_FLAGS = {"fast": ["-O3", "-DNDEBUG"], "debug": ["-O0", "-g"]}

PLATFORMS = {
    "windows": {"dialogs": "dialogs/Win32FileDialogs.cpp", "defines": ["WIN32_LEAN_AND_MEAN", "NOMINMAX"],
                "syslibs": ["gdi32", "user32", "shell32", "opengl32", "winmm", "ole32", "uuid", "psapi", "advapi32"]},
    "linux": {"dialogs": "dialogs/LinuxFileDialogs.cpp", "defines": [], "syslibs": ["dl", "m", "pthread"]},
}

XR_DEFINES = ["XRLOADER_DISABLE_EXCEPTION_HANDLING", "JSON_USE_EXCEPTION=0", "XR_CURRENT_API_MAJOR_VERSION=1", "XR_CURRENT_API_MINOR_VERSION=1",
              "XR_CURRENT_API_PATCH_VERSION=65", 'FALLBACK_CONFIG_DIRS="/etc/xdg"', 'FALLBACK_DATA_DIRS="/usr/local/share:/usr/share"', 'SYSCONFDIR="/etc"']
BASISU_DEFINES = ["BASISD_SUPPORT_KTX2_ZSTD=1", "BASISD_SUPPORT_PVRTC1=0", "BASISD_SUPPORT_PVRTC2=0", "BASISD_SUPPORT_ATC=0", "BASISD_SUPPORT_FXT1=0"]


class Lib:
    """A static library: `sources`, the libraries it needs (`deps`), and extras for its own files only."""
    def __init__(self, sources, deps=(), includes=(), defines=(), flags=(), syslibs=None):
        self.sources, self.deps = list(sources), list(deps)
        self.includes, self.defines, self.flags = list(includes), list(defines), list(flags)
        self.syslibs = syslibs or {}  # platform -> [system libraries]


# per-file extras: path -> {"flags": [...] (replace the language standard if they name one), "defines": [...]}
file_opts = {}


def opt(files, flags=(), defines=()):
    for f in files:
        o = file_opts.setdefault(f, {"flags": [], "defines": []})
        o["flags"] += list(flags)
        o["defines"] += list(defines)


libs = {}
libs["core"] = Lib(["core/src/" + f for f in core] + meshopt + draco + recast + ["vendor/ufbx/ufbx.c"])
opt(["vendor/ufbx/ufbx.c"], defines=["UFBX_NO_STDIO"])
opt(draco + recast, flags=["-w"])
libs["vendor_basisu"] = Lib(["vendor/basisu/transcoder/basisu_transcoder.cpp", "vendor/basisu/zstd/zstddeclib.c"], defines=BASISU_DEFINES, flags=["-w"])
opt(["vendor/basisu/transcoder/basisu_transcoder.cpp"], flags=["-include", "modules/media/src/basisu_prefix.h"])
libs["vendor_tinyexr"] = Lib(["modules/media/src/tinyexr_unit.cpp"], includes=["vendor/tinyexr"], flags=["-w"])
libs["runtime"] = Lib(["runtime/src/" + f for f in runtime], ["core"])
libs["gfx"] = Lib(["lib/gfx/src/" + f for f in gfx], ["core"])
libs["wasm"] = Lib(["lib/wasm/src/" + f for f in wasm], ["core"])
for name, srcs in modules.items():
    srcs = srcs + vendor_c.get(name, [])
    if name == "vr":
        srcs = srcs + ["modules/vr/src/openxr/OpenXrVr.cpp"] + openxr + ["vendor/openxr/src/xr_generated_dispatch_table_core.c"]
    libs[name] = Lib(srcs, ["core"])
libs["render"].deps.append("gfx")
libs["mods"].deps.append("wasm")
libs["media"].deps += ["vendor_basisu", "vendor_tinyexr", "audio"]  # (audio decoding: the audio module's miniaudio)
libs["net"].sources.append("vendor/monocypher/monocypher.c")
libs["net"].includes.append("vendor/monocypher")
libs["net"].syslibs["windows"] = ["ws2_32", "advapi32", "iphlpapi", "winmm", "secur32", "crypt32"]
opt(["vendor/monocypher/monocypher.c"], flags=["-std=c99", "-O3"])
opt(openxr, flags=["-std=c++17", "-w"], defines=XR_DEFINES)  # (+ the OS defines: XR_OS_DEFINES)
XR_OS_DEFINES = {"windows": ["XR_OS_WINDOWS", "XR_USE_PLATFORM_WIN32"], "linux": ["XR_OS_LINUX"]}


def linked(var):
    """The libraries build.zig links into the executable variable `var` (its `for (...) |lib| var.root_module.linkLibrary`)."""
    m = re.search(r'for \(\[_\]\*std\.Build\.Step\.Compile\{([^}]*)\}\) \|lib\| %s\.root_module\.linkLibrary' % var, z)
    if not m:
        return None
    names = [n.strip() for n in m.group(1).split(",") if n.strip()]
    return [{"wasm_lib": "wasm"}.get(n, n) for n in names]


class Exe:
    def __init__(self, sources, libs, defines=()):
        self.sources, self.libs, self.defines = list(sources), list(libs), list(defines)


def exe(name, sources, fallback, var=None, defines=()):
    return name, Exe(sources, linked(var or name) or fallback, defines)


exes = dict([
    exe("macro_host", ["apps/host/main.cpp"], ["runtime", "platform", "input", "physics", "net", "media", "audio", "render", "core"],
        defines=['MACRO_DEFAULT_GAME=""', 'MACRO_APP_NAME=""', 'MACRO_ORGANIZATION="MacroEngine"']),
    exe("model_viewer", ["apps/model_viewer/main.cpp"], ["runtime", "ui", "platform", "input", "media", "render", "models", "vr", "gfx", "core"]),
    exe("audio_lab", ["apps/audio_lab/main.cpp"], ["runtime", "ui", "platform", "input", "render", "audio", "spatial_audio", "gfx", "core"]),
    exe("ui_demo", ["apps/ui_demo/main.cpp"], ["runtime", "platform", "ui", "input", "media", "render", "gfx", "core"]),
    exe("gfx_crt_demo", ["apps/gfx_demo/crt_demo.cpp"], ["gfx", "platform", "runtime", "core"]),
    exe("gfx_raster_bench", ["apps/gfx_demo/raster_bench.cpp"], ["gfx", "core"]),
    exe("lab3d", ["apps/lab3d/main.cpp"], ["runtime", "ui", "platform", "input", "media", "render", "models", "physics3d", "audio", "spatial_audio", "gfx", "core"]),
    exe("vr_lab", ["apps/vr_lab/main.cpp"], ["runtime", "ui", "platform", "input", "media", "render", "models", "vr", "gfx", "core"]),
    exe("gltf_info", ["apps/tools/gltf_info.cpp"], ["core"]),
    exe("core_tests", ["tests/core_tests.cpp"], ["core"]),
    exe("module_tests", ["tests/module_tests.cpp", "tests/interface_tests.cpp"],
        ["runtime", "input", "physics", "physics3d", "models", "media", "vr", "spatial_audio", "audio", "ui", "net", "render", "gfx", "core"]),
    exe("gfx_tests", ["tests/gfx_tests.cpp"], ["gfx", "core"]),
])
TESTS = ["core_tests", "module_tests", "gfx_tests"]


def lib_closure(names):
    """`names` and everything they need, dependants before their dependencies (link order)."""
    order, seen = [], set()

    def visit(n):
        if n in seen:
            return
        seen.add(n)
        for d in libs[n].deps:
            visit(d)
        order.append(n)
    for n in names:
        visit(n)
    return list(reversed(order))

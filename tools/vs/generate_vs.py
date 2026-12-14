#!/usr/bin/env python3
"""Generate a Visual Studio solution (.sln + .vcxproj + .filters) for MacroEngine and a game.

    python tools/vs/generate_vs.py --game ../TurboRacers            # -> ../TurboRacers/vs/TurboRacers.sln
    python tools/vs/generate_vs.py --game ../TurboRacers --toolset v145   # pin a toolset (default: the opening VS's own)

Zig (build.zig) stays the main build; this mirrors it for MSVC (cl.exe, C++20, x64, Debug/Release):
  static libraries  macro_core, macro_runtime and one per engine module (platform, gfx, render, audio, physics, input, ui)
  game DLL          <game>.dll (links macro_core + macro_gfx), loaded by the host at run time (hot reload)
  host EXE          the composition root (apps/host/main.cpp), branded with the game's name; the startup project
Sources are found by listing the folders, minus the backends for other platforms (EXCLUDE below), so new files
are picked up by re-running the script. Output goes to vs/bin/<Configuration>/ with the game's assets copied next
to it. Paths in the projects are relative: keep MacroEngine and the game side by side as they are now.
"""
import argparse
import hashlib
import os
import sys
from pathlib import Path
from xml.sax.saxutils import escape

ENGINE = Path(__file__).resolve().parents[2]

# Backends that do not belong to Windows (they are chosen per platform in build.zig).
EXCLUDE = (
    "/web/", "/macos/", "dialogs/LinuxFileDialogs.cpp", "dialogs/MacFileDialogs.mm",
    "dialogs/WebFileDialogs.cpp", "vulkan/VulkanUnavailable.cpp", "webgpu/WebGpuBackend.cpp",
)

# name -> (source folder, include folders (besides core/include and its own include), extra C sources folder)
MODULES = {
    "platform": ["vendor/rgfw"],
    "gfx": ["vendor/vulkan"],
    "media": ["vendor/stb"],
    "render": ["vendor/stb", "lib/gfx/include"],
    "audio": ["vendor/miniaudio"],
    "physics": ["vendor/box2d/include"],
    "input": ["vendor/minigamepad"],
    "ui": [],
}
# Not generated: physics3d (Box3D) - only 3D games link it (its wide8.c needs /arch:AVX2 per file under MSVC).
LIBS = {"gfx"}
PUBLIC_INCLUDES = ["core/include", "runtime/include"] + [f"{'lib' if m in LIBS else 'modules'}/{m}/include" for m in MODULES]
SYSTEM_LIBS = ["gdi32.lib", "user32.lib", "shell32.lib", "opengl32.lib", "winmm.lib", "ole32.lib", "uuid.lib", "advapi32.lib", "psapi.lib"]
# Quiet the conversions MSVC warns about at /W3 that clang (-Wall -Wextra) accepts; C4068: clang-only pragmas.
DISABLED_WARNINGS = "4068;4244;4267;4305;4996;4146;4100;4201;4324"
DEFINES = "_CRT_SECURE_NO_WARNINGS;NOMINMAX;_USE_MATH_DEFINES"


def guid(name: str) -> str:
    h = hashlib.md5(("macro-vs:" + name).encode()).hexdigest().upper()  # stable across runs
    return f"{{{h[0:8]}-{h[8:12]}-{h[12:16]}-{h[16:20]}-{h[20:32]}}}"


def sources(folder: Path) -> list[Path]:
    out = []
    for p in sorted(folder.rglob("*")):
        rel = p.as_posix()
        if p.suffix not in (".cpp", ".c") or "/include/" in rel or any(x in rel for x in EXCLUDE):
            continue
        out.append(p)
    return out


def headers(folders: list[Path]) -> list[Path]:
    out = []
    for f in folders:
        if f.is_dir():
            out += sorted(p for p in f.rglob("*") if p.suffix in (".h", ".hpp", ".inl"))
    return out


class Project:
    def __init__(self, name, kind, srcs, hdrs, includes, defines="", libs=(), refs=(), base=ENGINE, extra_props="", post_build=""):
        self.name, self.kind, self.srcs, self.hdrs = name, kind, srcs, hdrs
        self.includes, self.defines, self.libs, self.refs = includes, defines, list(libs), list(refs)
        self.base, self.extra_props, self.post_build = base, extra_props, post_build
        self.guid = guid(name)


def rel(path: Path, frm: Path) -> str:
    return os.path.relpath(path, frm).replace("/", "\\")


def write_project(p: Project, out: Path, toolset: str, sdk: str):
    if toolset == "auto":  # set by Microsoft.Cpp.Default.props, which every Visual Studio version imports first
        toolset = "$(DefaultPlatformToolset)"
    configs = ("Debug", "Release")
    inc = ";".join(rel(i, out) for i in p.includes) + ";%(AdditionalIncludeDirectories)"
    x = ['<?xml version="1.0" encoding="utf-8"?>',
         '<Project DefaultTargets="Build" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">',
         '  <ItemGroup Label="ProjectConfigurations">']
    for c in configs:
        x += [f'    <ProjectConfiguration Include="{c}|x64"><Configuration>{c}</Configuration><Platform>x64</Platform></ProjectConfiguration>']
    x += ['  </ItemGroup>',
          '  <PropertyGroup Label="Globals">',
          f'    <ProjectGuid>{p.guid}</ProjectGuid><RootNamespace>{p.name}</RootNamespace><ProjectName>{p.name}</ProjectName>',
          f'    <WindowsTargetPlatformVersion>{sdk}</WindowsTargetPlatformVersion><Keyword>Win32Proj</Keyword>',
          '  </PropertyGroup>',
          '  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.Default.props" />']
    for c in configs:
        x += [f'  <PropertyGroup Condition="\'$(Configuration)\'==\'{c}\'" Label="Configuration">',
              f'    <ConfigurationType>{p.kind}</ConfigurationType><PlatformToolset>{toolset}</PlatformToolset>',
              f'    <UseDebugLibraries>{"true" if c == "Debug" else "false"}</UseDebugLibraries><CharacterSet>Unicode</CharacterSet>',
              ('    <WholeProgramOptimization>false</WholeProgramOptimization>' if c == "Release" else ''),
              '  </PropertyGroup>']
    x += ['  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.props" />',
          '  <PropertyGroup>',
          '    <OutDir>$(SolutionDir)bin\\$(Configuration)\\</OutDir>',
          '    <IntDir>$(SolutionDir)obj\\$(Configuration)\\$(ProjectName)\\</IntDir>',
          '    <LocalDebuggerWorkingDirectory>$(OutDir)</LocalDebuggerWorkingDirectory>',
          '    <DebuggerFlavor>WindowsLocalDebugger</DebuggerFlavor>',
          p.extra_props,
          '  </PropertyGroup>']
    for c in configs:
        d = "_DEBUG" if c == "Debug" else "NDEBUG"
        x += [f'  <ItemDefinitionGroup Condition="\'$(Configuration)\'==\'{c}\'">',
              '    <ClCompile>',
              f'      <AdditionalIncludeDirectories>{inc}</AdditionalIncludeDirectories>',
              f'      <PreprocessorDefinitions>{DEFINES};{d};{p.defines}%(PreprocessorDefinitions)</PreprocessorDefinitions>',
              '      <LanguageStandard>stdcpp20</LanguageStandard><LanguageStandard_C>stdc17</LanguageStandard_C>',
              '      <ConformanceMode>true</ConformanceMode><MultiProcessorCompilation>true</MultiProcessorCompilation>',
              f'      <WarningLevel>Level3</WarningLevel><DisableSpecificWarnings>{DISABLED_WARNINGS};%(DisableSpecificWarnings)</DisableSpecificWarnings>',
              '      <AdditionalOptions>/utf-8 /Zc:__cplusplus /Zc:preprocessor /bigobj %(AdditionalOptions)</AdditionalOptions>',
              ('      <Optimization>Disabled</Optimization><BasicRuntimeChecks>EnableFastChecks</BasicRuntimeChecks>' if c == "Debug" else
               '      <Optimization>MaxSpeed</Optimization><FunctionLevelLinking>true</FunctionLevelLinking><IntrinsicFunctions>true</IntrinsicFunctions>'),
              f'      <RuntimeLibrary>{"MultiThreadedDebugDLL" if c == "Debug" else "MultiThreadedDLL"}</RuntimeLibrary>',
              '      <DebugInformationFormat>ProgramDatabase</DebugInformationFormat>',
              '    </ClCompile>',
              '    <Link>',
              '      <SubSystem>Console</SubSystem><GenerateDebugInformation>true</GenerateDebugInformation>',
              f'      <AdditionalDependencies>{";".join(p.libs)}{";" if p.libs else ""}%(AdditionalDependencies)</AdditionalDependencies>',
              ('      <EnableCOMDATFolding>true</EnableCOMDATFolding><OptimizeReferences>true</OptimizeReferences>' if c == "Release" else ''),
              '    </Link>',
              (f'    <PostBuildEvent><Command>{escape(p.post_build)}</Command><Message>Copying assets</Message></PostBuildEvent>' if p.post_build else ''),
              '  </ItemDefinitionGroup>']
    def compile_item(src: Path) -> str:
        # Box2D's 8-wide contact solver is AVX2 code that Box2D only calls after checking the CPU (cpuid), as its
        # own CMake build does; the rest stays SSE2 so the game still runs on CPUs without AVX2.
        extra = '<EnableEnhancedInstructionSet>AdvancedVectorExtensions2</EnableEnhancedInstructionSet>' if src.name == "contact_solver_w8.c" else ''
        return f'    <ClCompile Include="{escape(rel(src, out))}">{extra}</ClCompile>' if extra else f'    <ClCompile Include="{escape(rel(src, out))}" />'
    x += ['  <ItemGroup>'] + [compile_item(s) for s in p.srcs] + ['  </ItemGroup>']
    x += ['  <ItemGroup>'] + [f'    <ClInclude Include="{escape(rel(h, out))}" />' for h in p.hdrs] + ['  </ItemGroup>']
    if p.refs:
        x += ['  <ItemGroup>']
        for r, link in p.refs:
            # A static library that "links" another one copies its objects in (MSVC's librarian), so the EXE saw
            # macro_core twice (LNK4006). Libraries only depend on each other for build order; the EXE/DLL links.
            link = link and p.kind != "StaticLibrary"
            x += [f'    <ProjectReference Include="{r.name}.vcxproj"><Project>{r.guid}</Project>'
                  f'<LinkLibraryDependencies>{"true" if link else "false"}</LinkLibraryDependencies>'
                  f'<ReferenceOutputAssembly>false</ReferenceOutputAssembly></ProjectReference>']
        x += ['  </ItemGroup>']
    x += ['  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.targets" />', '</Project>', '']
    (out / f"{p.name}.vcxproj").write_text("\n".join(l for l in x if l), encoding="utf-8")

    # .filters: the same folder tree as on disk, so Solution Explorer reads like the repository.
    folders, items = set(), []
    for tag, files in (("ClCompile", p.srcs), ("ClInclude", p.hdrs)):
        for f in files:
            parent = Path(os.path.relpath(f.parent, p.base))
            filt = "" if str(parent) == "." else str(parent).replace("/", "\\").replace("..\\", "")
            for i in range(1, len(Path(filt).parts) + 1):
                folders.add("\\".join(Path(filt).parts[:i]))
            items.append(f'    <{tag} Include="{escape(rel(f, out))}">' + (f'<Filter>{escape(filt)}</Filter>' if filt else '') + f'</{tag}>')
    fx = ['<?xml version="1.0" encoding="utf-8"?>', '<Project ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">', '  <ItemGroup>']
    fx += [f'    <Filter Include="{escape(f)}"><UniqueIdentifier>{guid(p.name + f)}</UniqueIdentifier></Filter>' for f in sorted(folders)]
    fx += ['  </ItemGroup>', '  <ItemGroup>'] + items + ['  </ItemGroup>', '</Project>', '']
    (out / f"{p.name}.vcxproj.filters").write_text("\n".join(fx), encoding="utf-8")


def write_solution(projects: list[Project], out: Path, name: str):
    cpp = "{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}"
    s = ["", "Microsoft Visual Studio Solution File, Format Version 12.00", "# Visual Studio Version 17",
         "VisualStudioVersion = 17.0.31903.59", "MinimumVisualStudioVersion = 10.0.40219.1"]
    for p in projects:  # the first project is the startup project
        s += [f'Project("{cpp}") = "{p.name}", "{p.name}.vcxproj", "{p.guid}"', "EndProject"]
    s += ["Global", "\tGlobalSection(SolutionConfigurationPlatforms) = preSolution",
          "\t\tDebug|x64 = Debug|x64", "\t\tRelease|x64 = Release|x64", "\tEndGlobalSection",
          "\tGlobalSection(ProjectConfigurationPlatforms) = postSolution"]
    for p in projects:
        for c in ("Debug", "Release"):
            s += [f"\t\t{p.guid}.{c}|x64.ActiveCfg = {c}|x64", f"\t\t{p.guid}.{c}|x64.Build.0 = {c}|x64"]
    s += ["\tEndGlobalSection", "\tGlobalSection(SolutionProperties) = preSolution", "\t\tHideSolutionNode = FALSE",
          "\tEndGlobalSection", "EndGlobal", ""]
    (out / f"{name}.sln").write_text("\r\n".join(s), encoding="utf-8-sig")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", type=Path, required=True, help="game folder (has src/ and assets/)")
    ap.add_argument("--game-name", help="module name of the game DLL (default: the folder name in snake_case)")
    ap.add_argument("--app-name", help="window title / per-user folder name (default: the folder name)")
    ap.add_argument("--out", type=Path, help="output folder (default: <game>/vs)")
    ap.add_argument("--toolset", default="auto",
                    help="auto (default) = the toolset of whichever Visual Studio opens the solution (2019 v142, 2022 v143, "
                         "2026 v145), so one set of projects works on all of them; or name one, e.g. v145")
    ap.add_argument("--sdk", default="10.0", help="Windows SDK version (10.0 = latest installed)")
    a = ap.parse_args()

    game = a.game.resolve()
    if not (game / "src").is_dir():
        sys.exit(f"{game} has no src/ folder")
    folder = game.name                                     # TurboRacers
    game_name = a.game_name or "".join("_" + ch.lower() if ch.isupper() and i else ch.lower() for i, ch in enumerate(folder))
    app_name = a.app_name or "".join(" " + ch if ch.isupper() and i else ch for i, ch in enumerate(folder))
    out = (a.out or game / "vs").resolve()
    out.mkdir(parents=True, exist_ok=True)
    E = ENGINE

    core = Project("macro_core", "StaticLibrary", sources(E / "core/src"), headers([E / "core/include", E / "core/src"]), [E / "core/include"])
    runtime = Project("macro_runtime", "StaticLibrary", sources(E / "runtime/src"), headers([E / "runtime/include", E / "runtime/src"]),
                      [E / "core/include", E / "runtime/include"], refs=[(core, True)])
    mods = []
    for m, extra in MODULES.items():
        base = "lib" if m in LIBS else "modules" # lib/ = engine libraries (gfx), modules/ = IModule subsystems
        srcs = sources(E / f"{base}/{m}/src")
        if m == "physics":
            srcs += sorted((E / "vendor/box2d/src").glob("*.c"))
        mods.append(Project(f"macro_{m}", "StaticLibrary", srcs, headers([E / f"{base}/{m}/include", E / f"{base}/{m}/src"]),
                            [E / "core/include", E / f"{base}/{m}/include"] + [E / i for i in extra], refs=[(core, True)]))
    by = {p.name: p for p in mods}
    by["macro_render"].refs.append((by["macro_gfx"], True)) # the render module's gfx backend runs on lib/gfx

    game_dll = Project(game_name, "DynamicLibrary", sources(game / "src"), headers([game / "src"]),
                       [E / i for i in PUBLIC_INCLUDES], refs=[(core, True), (by["macro_gfx"], True)], base=game)
    host_defines = f'MACRO_DEFAULT_GAME="{game_name}";MACRO_APP_NAME="{app_name}";MACRO_ORGANIZATION="MacroEngine";'
    copy_assets = f'xcopy /E /I /Y /D /Q "$(ProjectDir){rel(game / "assets", out)}" "$(OutDir)assets\\" >nul'
    host = Project(folder, "Application", [E / "apps/host/main.cpp"], [], [E / i for i in PUBLIC_INCLUDES],
                   defines=host_defines, libs=SYSTEM_LIBS,
                   refs=[(runtime, True)] + [(p, True) for p in mods] + [(core, True), (game_dll, False)],
                   post_build=copy_assets)

    projects = [host, game_dll, core, runtime] + mods
    for p in projects:
        write_project(p, out, a.toolset, a.sdk)
    write_solution(projects, out, folder)
    n = sum(len(p.srcs) for p in projects)
    print(f"Wrote {out / (folder + '.sln')} ({len(projects)} projects, {n} source files, toolset {a.toolset}).")
    print(f"Open it, pick Debug or Release (x64) and press F5: {folder}.exe runs from vs\\bin\\<Configuration> "
          f"with {game_name}.dll and assets\\ beside it.")


if __name__ == "__main__":
    main()

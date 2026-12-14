#!/usr/bin/env python3
"""Generates UML class diagrams for MacroEngine (and optionally a game) straight from the C++ code.

    python tools/uml/uml_gen.py [--game ../TurboRacers] [--out docs/uml] [--plantuml plantuml.jar]

Pipeline: libclang parses every public header *and* backend .cpp (backends live in anonymous
namespaces) -> classes, members, visibility, signatures, bases -> relationships are inferred from
member/parameter types -> one PlantUML file per package + an architecture overview -> rendered to
SVG and PNG with PlantUML (requires Java + Graphviz).

Relationship rules (UML 2):
  base is an interface (I*, pure virtual)        realization   ..|>
  other base class                                generalisation --|>
  member by value / unique_ptr / array / vector   composition   *--  (with multiplicity)
  member shared_ptr / raw pointer / reference     aggregation   o--
  parameter or return type only                   dependency    ..>
"""
import argparse, os, re, subprocess, sys
from dataclasses import dataclass, field

import clang.cindex as ci

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.normpath(os.path.join(HERE, "..", ".."))

# Types drawn as classes but never as relationship arrows (they are everywhere and add noise).
NOISE = {"Vec2", "Rect", "Color", "Transform2D", "Mat3", "Entity", "TypeId", "NameId", "OwnerId", "Uri",
         "ByteBuffer", "FrameTime", "Key", "MouseButton", "LogLevel", "Phase", "Anchor", "GraphicsApi",
         "Waveform", "AudioBus", "BodyType", "ShapeKind", "ActionType", "DrawSpace", "BlendMode",
         "PixelFormat", "TextureFilter", "TextureWrap", "GamepadButton", "GamepadAxis", "DriverKind", "RacePhase"}

@dataclass
class Member:
    access: str
    text: str
    static: bool = False
    abstract: bool = False

@dataclass
class ClassInfo:
    name: str
    package: str
    kind: str                      # class | struct | interface | enum
    fields: list = field(default_factory=list)
    methods: list = field(default_factory=list)
    bases: list = field(default_factory=list)
    field_types: list = field(default_factory=list)   # (type spelling, member name)
    param_types: list = field(default_factory=list)
    enum_values: list = field(default_factory=list)
    abstract: bool = False
    note: str = ""
    file: str = ""

VIS = {ci.AccessSpecifier.PUBLIC: "+", ci.AccessSpecifier.PROTECTED: "#", ci.AccessSpecifier.PRIVATE: "-"}

def short(t: str) -> str:
    t = re.sub(r"\b(macro|turbo|std|detail)::", "", t)
    t = t.replace("const ", "").replace(" &", "&").replace(" *", "*")
    t = re.sub(r"\s+", " ", t)
    return t.strip()

def simple_name(t: str) -> str:
    t = short(t).replace("&", "").replace("*", "").strip()
    return t.split("<")[0].split("::")[-1].strip()

def template_args(t: str):
    m = re.search(r"<(.*)>", t)
    if not m:
        return []
    depth, cur, out = 0, "", []
    for ch in m.group(1):
        if ch == "<":
            depth += 1
        elif ch == ">":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip()); cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out

def classify(t: str):
    """Returns (relationship, target simple names, multiplicity) for a member type."""
    t = short(t)
    base = t.split("<")[0].strip()
    args = template_args(t)
    if base in ("unique_ptr",):
        return "composition", [simple_name(args[0])], "1"
    if base in ("shared_ptr", "weak_ptr"):
        return "aggregation", [simple_name(args[0])], "1"
    if base in ("vector", "list", "deque", "set", "span"):
        inner_rel, names, _ = classify(args[0]) if args else ("", [], "")
        return ("composition" if inner_rel in ("composition", "value") else "aggregation"), names, "*"
    if base in ("unordered_map", "map"):
        inner_rel, names, _ = classify(args[1]) if len(args) > 1 else ("", [], "")
        return ("composition" if inner_rel in ("composition", "value") else "aggregation"), names, "*"
    if base == "array":
        inner_rel, names, _ = classify(args[0]) if args else ("", [], "")
        return "composition", names, args[1] if len(args) > 1 else "*"
    if base in ("optional",):
        return "composition", [simple_name(args[0])], "0..1"
    if t.endswith("*") or t.endswith("&"):
        return "aggregation", [simple_name(t)], "1"
    return "value", [simple_name(t)], "1"

class Collector:
    def __init__(self, roots):
        self.roots = [os.path.normpath(r) for r in roots]
        self.classes: dict[str, ClassInfo] = {}

    def owns(self, cursor):
        f = cursor.location.file
        return f is not None and any(os.path.normpath(f.name).startswith(r) for r in self.roots)

    def package_of(self, path):
        p = os.path.normpath(path).replace("\\", "/")
        for key in ("core", "runtime", "platform", "render", "spatial_audio", "audio", "physics", "input", "net", "apps"):
            if f"/{key}/" in p:
                return key
        return "game"

    def visit(self, cursor, ns_stack=()):
        for c in cursor.get_children():
            if c.kind in (ci.CursorKind.NAMESPACE,):
                if self.owns(c) or any(self.owns(x) for x in c.get_children()):
                    self.visit(c, ns_stack + (c.spelling,))
                continue
            if not self.owns(c):
                continue
            if c.kind in (ci.CursorKind.CLASS_DECL, ci.CursorKind.STRUCT_DECL) and c.is_definition() and c.spelling:
                self.add_class(c)
            elif c.kind == ci.CursorKind.ENUM_DECL and c.is_definition() and c.spelling:
                self.add_enum(c)

    def add_enum(self, c):
        info = ClassInfo(c.spelling, self.package_of(c.location.file.name), "enum", file=os.path.basename(c.location.file.name))
        info.enum_values = [e.spelling for e in c.get_children() if e.kind == ci.CursorKind.ENUM_CONSTANT_DECL]
        self.classes.setdefault(c.spelling, info)

    def add_class(self, c):
        name = c.spelling
        if name in self.classes and (self.classes[name].fields or self.classes[name].methods):
            return
        info = ClassInfo(name, self.package_of(c.location.file.name), "struct" if c.kind == ci.CursorKind.STRUCT_DECL else "class",
                         file=os.path.basename(c.location.file.name))
        pure = 0
        for m in c.get_children():
            acc = VIS.get(m.access_specifier, "+")
            if m.kind == ci.CursorKind.CXX_BASE_SPECIFIER:
                info.bases.append(simple_name(m.type.spelling))
            elif m.kind == ci.CursorKind.FIELD_DECL:
                info.fields.append(Member(acc, f"{m.spelling} : {short(m.type.spelling)}"))
                info.field_types.append((m.type.spelling, m.spelling))
            elif m.kind == ci.CursorKind.VAR_DECL:  # static data member
                info.fields.append(Member(acc, f"{m.spelling} : {short(m.type.spelling)}", static=True))
            elif m.kind in (ci.CursorKind.CXX_METHOD, ci.CursorKind.CONSTRUCTOR, ci.CursorKind.FUNCTION_TEMPLATE):
                if m.kind == ci.CursorKind.CXX_METHOD and m.is_deleted_method():
                    continue
                if m.spelling.startswith("operator="):
                    continue
                params = [p for p in m.get_children() if p.kind == ci.CursorKind.PARM_DECL]
                ptxt = ", ".join(f"{p.spelling} : {short(p.type.spelling)}" if p.spelling else short(p.type.spelling) for p in params)
                for p in params:
                    info.param_types.append(p.type.spelling)
                ret = ""
                if m.kind != ci.CursorKind.CONSTRUCTOR:
                    ret = short(m.result_type.spelling)
                    info.param_types.append(m.result_type.spelling)
                tpl = "<T>" if m.kind == ci.CursorKind.FUNCTION_TEMPLATE else ""
                is_pure = m.kind == ci.CursorKind.CXX_METHOD and m.is_pure_virtual_method()
                pure += is_pure
                text = f"{m.spelling}{tpl}({ptxt})" + (f" : {ret}" if ret else "")
                info.methods.append(Member(acc, text, static=m.kind == ci.CursorKind.CXX_METHOD and m.is_static_method(), abstract=is_pure))
            elif m.kind in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.CLASS_DECL) and m.is_definition() and m.spelling:
                self.add_class(m)  # nested types become their own boxes
            elif m.kind == ci.CursorKind.ENUM_DECL and m.is_definition() and m.spelling:
                self.add_enum(m)
        info.abstract = pure > 0
        if info.abstract and name.startswith("I") and name[1:2].isupper() and not info.fields:
            info.kind = "interface"
        self.classes[name] = info

def system_include_args():
    """Builtin + standard library headers for libclang: the system clang's resource dir if present
    (with the platform's default C++ library), otherwise Zig's bundled libc++."""
    import json, shutil
    clang = shutil.which("clang") or shutil.which("clang++")
    if clang:
        res = subprocess.run([clang, "-print-resource-dir"], capture_output=True, text=True).stdout.strip()
        if res:
            return ["-isystem", os.path.join(res, "include")]
    zig = os.environ.get("ZIG") or shutil.which("zig")
    if zig:
        env = subprocess.run([zig, "env"], capture_output=True, text=True).stdout
        m = re.search(r'lib_dir"?\s*[=:]\s*"([^"]+)"', env)
        if m:
            lib = m.group(1)
            return ["-nostdinc++", "-isystem", os.path.join(lib, "libcxx", "include"), "-isystem", os.path.join(lib, "include"),
                    "-D_LIBCPP_HARDENING_MODE_DEFAULT=_LIBCPP_HARDENING_MODE_NONE", "-D_LIBCPP_ABI_VERSION=1",
                    "-D_LIBCPP_ABI_NAMESPACE=__1", "-D_LIBCPP_HAS_THREADS=1", "-D_LIBCPP_HAS_MONOTONIC_CLOCK=1"]
    return []

def parse(files, include_dirs, roots, extra_args=()):
    index = ci.Index.create()
    col = Collector(roots)
    args = ["-x", "c++", "-std=c++2b", "-DMACRO_UML=1", "-Wno-everything"] + system_include_args() + \
           [f"-I{d}" for d in include_dirs] + list(extra_args)
    for f in files:
        tu = index.parse(f, args=args, options=ci.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES | ci.TranslationUnit.PARSE_INCOMPLETE)
        errs = [d for d in tu.diagnostics if d.severity >= ci.Diagnostic.Error]
        if errs:
            print(f"  ! {os.path.relpath(f)}: {errs[0].spelling}", file=sys.stderr)
        col.visit(tu.cursor)
    return col.classes

# ----------------------------------------------------------------------------- PlantUML output

HEADER = """@startuml
!theme plain
skinparam dpi 110
skinparam classAttributeIconSize 0
skinparam classFontStyle bold
skinparam shadowing false
skinparam linetype ortho
skinparam packageStyle rectangle
skinparam nodesep 40
skinparam ranksep 50
skinparam class {
  BackgroundColor<<interface>> #EAF2FB
  BorderColor<<interface>> #2E6DA4
  BackgroundColor<<backend>> #FFF4E0
  BackgroundColor<<planned backend>> #FDF0F6
  BorderColor<<planned backend>> #A0457A
  BorderColor<<backend>> #C07A00
  BackgroundColor<<component>> #EEF8EE
  BackgroundColor<<enumeration>> #F6F6F6
}
hide empty members
"""

BACKENDS = {"RgfwWindow", "RgfwGLContext", "GLRenderDevice", "NullRenderDevice", "MiniaudioDevice", "MaSoundEffect",
            "MaMusicTrack", "MaSynthVoice", "NullAudioDevice", "Box2DPhysicsWorld", "MinigamepadBackend",
            "NullGamepadBackend", "ConsoleLogSink", "FileLogSink", "DirectoryMount", "MemoryMount", "TextureLoader",
            "SoundClipLoader", "MusicClipLoader", "BatchRenderer2D", "WebWindow", "WebGLContext", "WebGamepadBackend",
            "GameControllerBackend", "InlineJobSystem", "ThreadPoolJobSystem", "WebJobSystem"}
# Backends of the designed interfaces: declared (so the design names a concrete class for every interface)
# but not implemented yet.
PLANNED = {"LoopbackTransport", "EnetTransport", "WebSocketTransport", "WebRtcTransport", "NetSession", "EcsReplicator",
           "InverseDistanceAttenuation", "LinearAttenuation", "StereoPanner", "HrtfPanner", "RayCastOcclusion", "ReverbEffect",
           "SpatialAudioModule", "LocalPlayerInput", "SplitScreenViewports", "AudioDeviceVoiceMixer"}

def stereotype(c: ClassInfo, components):
    if c.kind == "interface":
        return "interface"
    if c.kind == "enum":
        return "enum"
    if c.name in BACKENDS:
        return "backend"
    if c.name in PLANNED:
        return "planned"
    if c.name in components:
        return "component"
    return None

def render_class(c: ClassInfo, components, detail=True, max_members=14):
    st = stereotype(c, components)
    if c.kind == "enum":
        vals = c.enum_values[:10] + (["..."] if len(c.enum_values) > 10 else [])
        return f"enum {c.name} <<enumeration>> {{\n" + "\n".join(f"  {v}" for v in vals) + "\n}\n"
    kw = "interface" if c.kind == "interface" else ("abstract class" if c.abstract else "class")
    stereo = {"backend": " <<backend>>", "planned": " <<planned backend>>", "component": " <<component>>",
              "interface": " <<interface>>"}.get(st, "")
    if c.kind == "struct" and not stereo:
        stereo = " <<struct>>"
    lines = [f"{kw} {c.name}{stereo} {{"]
    if detail:
        fields = c.fields[:max_members]
        for f in fields:
            lines.append(f"  {f.access}{' {static}' if f.static else ''} {f.text}")
        if len(c.fields) > max_members:
            lines.append(f"  .. {len(c.fields) - max_members} more ..")
        if c.fields and c.methods:
            lines.append("  --")
        methods = [m for m in c.methods if m.access == "+" or c.kind == "interface"][:max_members]
        for m in methods:
            flags = (" {abstract}" if m.abstract else "") + (" {static}" if m.static else "")
            lines.append(f"  {m.access}{flags} {m.text}")
        hidden = len([m for m in c.methods if m.access == "+"]) - len(methods)
        if hidden > 0:
            lines.append(f"  .. {hidden} more ..")
    lines.append("}")
    if c.note:
        lines.append(f"note bottom of {c.name} : {c.note}")
    return "\n".join(lines) + "\n"

def relations(classes, names, include_dependencies=True):
    out, seen = [], set()
    for c in classes:
        for b in c.bases:
            if b in names:
                arrow = "..|>" if classes_by_name[b].kind == "interface" else "--|>"
                out.append(f"{c.name} {arrow} {b}")
        related = set()
        for t, member in c.field_types:
            rel, targets, mult = classify(t)
            for tgt in targets:
                if tgt not in names or tgt == c.name or tgt in NOISE:
                    continue
                key = (c.name, tgt)
                if key in seen:
                    continue
                seen.add(key)
                related.add(tgt)
                if rel in ("composition", "value"):
                    out.append(f'{c.name} "1" *-- "{mult}" {tgt} : {member}')
                else:
                    out.append(f'{c.name} o-- "{mult}" {tgt} : {member}')
        if include_dependencies:
            for t in c.param_types:
                for tgt in {simple_name(t)} | {simple_name(a) for a in template_args(short(t))}:
                    if tgt in names and tgt != c.name and tgt not in NOISE and tgt not in related and (c.name, tgt, "dep") not in seen:
                        seen.add((c.name, tgt, "dep"))
                        out.append(f"{c.name} ..> {tgt}")
    return out

classes_by_name: dict = {}

def write_diagram(path, title, classes, components, detail=True, include_dependencies=True, packages=None, direction=""):
    names = {c.name for c in classes}
    body = HEADER + direction + f"title {title}\n"
    if packages:
        for pkg, members in packages.items():
            body += f'package "{pkg}" {{\n' + "".join(render_class(c, components, detail) for c in members) + "}\n"
    else:
        body += "".join(render_class(c, components, detail) for c in classes)
    body += "\n".join(relations(classes, names, include_dependencies)) + "\n@enduml\n"
    with open(path, "w") as f:
        f.write(body)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", help="path to a game repo (e.g. ../TurboRacers) to include its classes")
    ap.add_argument("--out", default=os.path.join(ENGINE, "docs", "uml"))
    ap.add_argument("--plantuml", default=os.environ.get("PLANTUML_JAR", "plantuml.jar"))
    ap.add_argument("--no-render", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)

    mods = ["platform", "render", "audio", "physics", "input", "net", "spatial_audio"]
    inc = [os.path.join(ENGINE, "core/include"), os.path.join(ENGINE, "runtime/include")] + \
          [os.path.join(ENGINE, f"modules/{m}/include") for m in mods] + \
          [os.path.join(ENGINE, "vendor", v) for v in ("rgfw", "stb", "miniaudio", "box2d/include", "minigamepad")]
    files = []
    for root in ["core/include", "runtime/include"] + [f"modules/{m}/include" for m in mods] + [f"modules/{m}/src" for m in mods] + ["core/src", "runtime/src"]:
        for dirpath, _, fnames in os.walk(os.path.join(ENGINE, root)):
            files += [os.path.join(dirpath, f) for f in sorted(fnames) if f.endswith((".hpp", ".cpp"))]
    roots = [os.path.join(ENGINE, d) for d in ("core", "runtime", "modules")]
    if a.game:
        game = os.path.abspath(a.game)
        files += [os.path.join(game, "src", f) for f in sorted(os.listdir(os.path.join(game, "src"))) if f.endswith((".hpp", ".cpp"))]
        roots.append(os.path.join(game, "src"))
    print(f"parsing {len(files)} files ...")
    classes = parse(files, inc, roots)
    # Backends libclang cannot see on this machine: Objective-C++ (.mm, needs Apple's SDK) and code under
    # target-only #if blocks (WebAssembly threads). A small scan finds "class X final : public IY" there; the
    # box gets the interface's operations (it realises all of them) and a note saying where it lives.
    import re
    platform_only = [os.path.join(ENGINE, "modules/input/src/macos/GameControllerBackend.mm"),
                     os.path.join(ENGINE, "core/src/JobSystem.cpp")]
    for path in platform_only:
        if not os.path.exists(path):
            continue
        text = open(path, encoding="utf-8").read()
        for name, base in re.findall(r"class\s+(\w+)\s+final\s*:\s*public\s+(\w+)", text):
            if name in classes or base not in classes:
                continue
            iface = classes[base]
            info = ClassInfo(name, iface.package if path.endswith(".mm") else "core", "class", file=os.path.basename(path))
            info.bases = [base]
            info.methods = [Member(m.access, m.text) for m in iface.methods if m.abstract]
            info.note = "macOS only (Objective-C++)" if path.endswith(".mm") else "WebAssembly threads build only"
            classes[name] = info
    # drop internal helpers that add no architectural information
    for junk in ("NoContext", "Program", "Voice", "SynthSource", "MusicState", "Entry", "Queued", "ActionRuntime", "Command",
                 "EasyVertex", "Ctx", "StringHash", "ListenerPose", "AudioCtx", "Silent", "SilentSynth", "Info", "Options",
                 "WebState", "WebEvent", "ProcEntry", "Type", "Bench", "FileCloser", "FormatArg", "Spec"):
        classes.pop(junk, None)
    # NonCopyable is a mixin every resource-owning interface derives from: one note in the core diagram
    # says it; drawing an arrow from each interface would only add clutter.
    for c in classes.values():
        c.bases = [b for b in c.bases if b != "NonCopyable"]
    global classes_by_name
    classes_by_name = classes
    components = {"Transform", "WorldTransform", "Parent", "Name", "PendingDestroy", "Sprite", "SpriteAnimation", "CameraComponent",
                  "AudioEmitter", "AudioListener", "RigidBody", "Car", "CarControls", "CarSpec", "AiDriver", "RlAgent", "TrackBody", "RaceState"}

    by_pkg: dict[str, list] = {}
    for c in classes.values():
        by_pkg.setdefault(c.package, []).append(c)
    for pkg in by_pkg:
        by_pkg[pkg].sort(key=lambda c: (c.kind != "interface", c.kind == "enum", c.name))

    outputs = []
    titles = {"core": "Core layer (no dependencies)", "runtime": "Runtime: engine loop and game module host",
              "platform": "Platform module (window, graphics context, OS events)", "render": "Render module",
              "audio": "Audio module", "physics": "Physics module", "input": "Input module (keyboard, mouse, gamepad, action mapping)",
              "game": "Turbo Racers game module", "apps": "Applications"}
    # The core package is large: split it into three diagrams by header group.
    core_groups = {
        "core_ecs": ("Core: ECS, events, scheduling, services, module contract",
                     {"Ecs.hpp", "Ecs.cpp", "Events.hpp", "Events.cpp", "Scheduler.hpp", "Scheduler.cpp", "Services.hpp", "Module.hpp",
                      "GameModule.hpp", "Components.hpp"}),
        "core_io": ("Core: assets, virtual file system, logging, data channels, dynamic libraries",
                    {"Assets.hpp", "Assets.cpp", "FileSystem.hpp", "FileSystem.cpp", "Log.hpp", "Log.cpp", "DataChannels.hpp",
                     "DataChannels.cpp", "DynamicLibrary.hpp", "DynamicLibrary.cpp"}),
        "core_threads": ("Core: job system, threads, SIMD kernels, resource ownership, formatting",
                         {"JobSystem.hpp", "JobSystem.cpp", "SpinLock.hpp", "Threading.hpp", "Simd.hpp", "NonCopyable.hpp",
                          "Format.hpp", "Format.cpp"}),
        "core_math": ("Core: maths, compile-time units, random, hashing, platform events",
                      {"Math.hpp", "Units.hpp", "Random.hpp", "Hash.hpp", "PlatformEvents.hpp", "PlatformEvents.cpp"}),
    }
    # Designed, not yet implemented: networking, local players, split-screen, spatial audio - one diagram.
    designed_files = {"LocalPlayers.hpp", "Viewports.hpp", "AudioMix.hpp", "AudioVoiceMixer.hpp"}
    designed = by_pkg.pop("net", []) + by_pkg.pop("spatial_audio", [])
    for pkg in ("core", "input", "render", "audio"):
        if pkg in by_pkg:
            designed += [c for c in by_pkg[pkg] if c.file in designed_files]
            by_pkg[pkg] = [c for c in by_pkg[pkg] if c.file not in designed_files]
    if designed:
        net_files = {"INetTransport.hpp", "Session.hpp", "Replication.hpp"}
        by_pkg["designed_net"] = [c for c in designed if c.file in net_files]
        by_pkg["designed_local"] = [c for c in designed if c.file not in net_files]
        titles["designed_net"] = "Designed (not implemented yet): networking - transport, session, replication"
        titles["designed_local"] = "Designed (not implemented yet): local players, split-screen, spatial audio"
    if "core" in by_pkg:
        core = by_pkg.pop("core")
        for key_name, (title, files_) in core_groups.items():
            members = [c for c in core if c.file in files_]
            titles[key_name] = title
            by_pkg[key_name] = members
    for pkg, members in by_pkg.items():
        if pkg == "apps" or not members:
            continue
        # include interfaces from other packages that this package realises/uses, shown without members
        names = {c.name for c in members}
        external = set()
        for c in members:
            for b in c.bases:
                if b in classes and b not in names:
                    external.add(b)
        ext = [classes[n] for n in sorted(external)]
        path = os.path.join(a.out, f"{pkg}.puml")
        groups = {pkg: members}
        if ext:
            groups["(from other packages)"] = ext
        if pkg.startswith("designed"):
            # Few relations between these types: group by header and lay out top-to-bottom so the diagram
            # wraps instead of becoming one very wide row.
            groups = {}
            for c in members:
                groups.setdefault(c.file.replace(".hpp", ""), []).append(c)
        write_diagram(path, f"MacroEngine - {titles.get(pkg, pkg)}", members + ext, components, detail=True,
                      include_dependencies=not pkg.startswith(("core", "game")), packages=groups,
                      direction="left to right direction\n" if pkg.startswith("designed") else "")
        outputs.append(path)

    # Architecture overview: every package, interfaces + backends + module classes only, no members.
    key = [c for c in classes.values() if c.kind == "interface" or c.name in BACKENDS or c.name in PLANNED or c.name.endswith("Module") or c.name in (
        "Engine", "GameModuleHost", "World", "EventBus", "SystemScheduler", "ServiceRegistry", "AssetManager", "VirtualFileSystem",
        "EngineContext", "GameModuleApi", "DataChannels", "Logger")]
    groups: dict[str, list] = {}
    for c in key:
        groups.setdefault(c.package, []).append(c)
    path = os.path.join(a.out, "overview.puml")
    write_diagram(path, "MacroEngine - architecture overview (interfaces, backends, modules)", key, components, detail=False,
                  include_dependencies=False, packages=groups, direction="left to right direction\n")
    outputs.append(path)
    print(f"{len(classes)} types -> {len(outputs)} diagrams in {os.path.relpath(a.out)}")

    if not a.no_render:
        for fmt in ("svg", "png"):
            cmd = ["java", "-DPLANTUML_LIMIT_SIZE=16384", "-jar", a.plantuml, f"-t{fmt}", "-o", os.path.abspath(a.out)] + outputs
            subprocess.run(cmd, check=False, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        print("rendered SVG + PNG")

if __name__ == "__main__":
    main()

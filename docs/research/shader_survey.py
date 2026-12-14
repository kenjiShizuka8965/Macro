#!/usr/bin/env python3
"""Shader corpus survey: which GPU features do open-source Vulkan-era renderers actually use?"""
import collections, json, os, re, sys

ROOT = os.path.join(os.path.dirname(__file__), "corpus")
EXT = {
    ".glsl": "glsl", ".vert": "glsl", ".frag": "glsl", ".comp": "glsl", ".geom": "glsl", ".tesc": "glsl", ".tese": "glsl",
    ".mesh": "glsl", ".task": "glsl", ".rgen": "glsl", ".rchit": "glsl", ".rmiss": "glsl", ".rahit": "glsl", ".rint": "glsl",
    ".fs": "glsl", ".vs": "glsl", ".inc": "glsl",
    ".hlsl": "hlsl", ".hlsli": "hlsl", ".slang": "slang", ".wgsl": "wgsl", ".wesl": "wgsl",
}
REPOS = {  # repo -> (language override for ambiguous extensions, extra extensions)
    "libretro-crt": {".slang": "glsl"},   # RetroArch "slang" format is GLSL + #pragma stage
    "fidelityfx": {".h": "hlsl/glsl"},     # ffx_*.h are portable shader headers
}

F = {
    "subgroup/wave ops": r"subgroup[A-Z]\w*\s*\(|\bWave(?:Active|Prefix|ReadLane|GetLane|IsFirstLane)\w*\s*\(|QuadRead\w*\s*\(|\bsimd_\w+\(|FFX_WAVE",
    "fp16 / half": r"\bfloat16_t\b|\bf16vec\d|\bmin16float\d?\b|\bhalf\d?\b(?!\s*\()|\bf16\b|FFX_HALF|\bmediump\b|FfxFloat16",
    "shared memory": r"^\s*shared\s+\w|\bgroupshared\b|var<workgroup>",
    "barriers": r"\bbarrier\s*\(\s*\)|memoryBarrier\w*\s*\(|GroupMemoryBarrier\w*\s*\(|AllMemoryBarrier\w*|workgroupBarrier\s*\(|storageBarrier\s*\(",
    "atomics": r"\batomic(?:Add|Max|Min|Or|And|Exchange|CompSwap|Xor|Load|Store)\w*\s*\(|\bInterlocked\w+\s*\(|atomic<",
    "bindless (non-uniform index / unsized arrays / descriptor heap)": r"nonuniformEXT|NonUniformResourceIndex|ResourceDescriptorHeap|SamplerDescriptorHeap|binding_array<|^\s*(?:layout[^;]*\)\s*)?uniform\s+\w+\s+\w+\s*\[\s*\]\s*;|^\s*\w+<[^>]*>\s+\w+\s*\[\s*\]\s*:|^\s*Texture2D(?:<[^>]*>)?\s+\w+\s*\[\s*\]",
    "buffer device address / raw pointers": r"buffer_reference|RawBufferLoad|vk::RawBuffer|\bptr<storage|GL_EXT_buffer_reference",
    "push constants": r"push_constant|\bvar<push_constant>|var<immediate>",
    "specialization constants / pipeline overrides": r"constant_id|vk::constant_id|^\s*override\s+\w+",
    "ray queries / ray tracing": r"\brayQuery\w*|\bRayQuery<|traceRay\w*\s*\(|TraceRay\s*\(|accelerationStructureEXT|RaytracingAccelerationStructure",
    "texture gather": r"textureGather\w*\s*\(|\.Gather(?:Red|Green|Blue|Alpha|Cmp)?\s*\(",
    "explicit LOD / grad sampling": r"textureLod\w*\s*\(|textureGrad\w*|\.SampleLevel\s*\(|\.SampleGrad\s*\(|textureSampleLevel\s*\(",
    "texelFetch / Load": r"texelFetch\w*\s*\(|imageLoad\s*\(|\.Load\s*\(|textureLoad\s*\(",
    "image store / UAV write": r"imageStore\s*\(|RWTexture\w*|textureStore\s*\(|RWStructuredBuffer|RWByteAddressBuffer",
    "discard / alpha clip": r"\bdiscard\b|\bclip\s*\(",
    "loops": r"\bfor\s*\(|\bwhile\s*\(|\bloop\s*\{",
    "mesh / task shaders": r"GL_EXT_mesh_shader|EmitMeshTasks|SetMeshOutputCounts|\[outputtopology|taskPayloadSharedEXT",
    "indirect args written on GPU": r"DrawIndexedIndirect|DispatchIndirect|indirect\w*(?:Args|Buffer|Command)|drawCommands?\b|VkDrawIndexedIndirectCommand|draw_cmd",
}
WG = [r"local_size_x\s*=\s*(\d+)(?:\s*,\s*local_size_y\s*=\s*(\d+))?(?:\s*,\s*local_size_z\s*=\s*(\d+))?",
      r"numthreads\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)", r"@workgroup_size\s*\(\s*(\d+)(?:\s*,\s*(\d+))?(?:\s*,\s*(\d+))?"]
IFDEF = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef|elif)\b(.*)$", re.M)
MACRO = re.compile(r"\b([A-Z][A-Z0-9_]{2,})\b")
WGSL_IF = re.compile(r"#\s*if\s+(\w+)|@if\s*\(([^)]*)\)")


def lang_of(repo, path):
    ext = os.path.splitext(path)[1].lower()
    over = REPOS.get(repo, {})
    if ext in over:
        if ext == ".h" and not os.path.basename(path).startswith("ffx"):
            return None
        return over[ext]
    return EXT.get(ext)


def main():
    rows = []
    for repo in sorted(os.listdir(ROOT)):
        for dp, dn, fn in os.walk(os.path.join(ROOT, repo)):
            dn[:] = [d for d in dn if d != ".git"]
            for f in fn:
                path = os.path.join(dp, f)
                lang = lang_of(repo, path)
                if not lang:
                    continue
                try:
                    text = open(path, encoding="utf-8", errors="replace").read()
                except OSError:
                    continue
                code = re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)
                feats = {k: len(re.findall(v, code, re.M)) for k, v in F.items()}
                wgs = []
                for w in WG:
                    for m in re.finditer(w, code):
                        dims = [int(g) if g else 1 for g in m.groups()]
                        wgs.append(dims[0] * dims[1] * dims[2])
                macros = set()
                for m in IFDEF.finditer(code):
                    macros.update(x for x in MACRO.findall(m.group(1)) if x not in ("GL_", "VULKAN"))
                for m in WGSL_IF.finditer(code):
                    macros.update(x for x in re.findall(r"[A-Za-z_]\w+", " ".join(g for g in m.groups() if g)))
                loc = sum(1 for l in code.splitlines() if l.strip())
                rows.append({"repo": repo, "path": os.path.relpath(path, ROOT), "lang": lang, "loc": loc,
                             "feats": feats, "wg": wgs, "macros": len(macros)})
    json.dump(rows, open(os.path.join(os.path.dirname(__file__), "survey.json"), "w"))

    # ---- summary per repo
    feat_names = list(F)
    print(f"{'repo':16s} files   LOC   " + "  ".join(f"{i:>3d}" for i in range(len(feat_names))) + "  wg(median)  #if-macros(p90)")
    for repo in sorted({r["repo"] for r in rows}):
        rs = [r for r in rows if r["repo"] == repo]
        pct = [100 * sum(1 for r in rs if r["feats"][k] > 0) // len(rs) for k in feat_names]
        wgs = sorted(w for r in rs for w in r["wg"])
        mac = sorted(r["macros"] for r in rs)
        print(f"{repo:16s} {len(rs):5d} {sum(r['loc'] for r in rs):6d}  " + "  ".join(f"{p:3d}" for p in pct)
              + f"  {wgs[len(wgs)//2] if wgs else '-':>9}  {mac[int(len(mac)*0.9)] if mac else 0:>6}")
    print()
    for i, k in enumerate(feat_names):
        print(f"{i:3d} = {k}")
    allw = collections.Counter(w for r in rows for w in r["wg"])
    print("\nworkgroup sizes (threads per group), most common:", allw.most_common(8))
    print("files with the most #if permutation macros:")
    for r in sorted(rows, key=lambda r: -r["macros"])[:8]:
        print(f"   {r['macros']:4d}  {r['path']}")


if __name__ == "__main__":
    main()

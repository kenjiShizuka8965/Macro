# Brief for GLM: CPU cache misses and hot loops in MacroEngine (22 Dec 2026)

This is review and analysis only. Do not write engine code; small suggestion diffs are welcome, clearly marked.

Deliver one markdown report (under about 4,000 words). For each finding give:
- **Measured:** the CI counter line, with machine, commit and file.
- **Location:** where in the code, as file:line.
- **Why it misses:** the data layout, access pattern or allocation behind it.
- **Fix:** the change and its expected effect.
- **Confidence.**

End with a ranked top 10, ordered by (gain × frequency) ÷ effort. The priority is performance per watt, then readable
code.

## The project

- **Repository:** https://github.com/kenjiShizuka8965/Macro (public, branch `main`). A C++20 game engine (MSVC-safe).
- **CPU hot paths to examine:**
  - the ECS: `core/include/macro/core/Ecs.hpp`, `core/src/Ecs*.cpp`;
  - the UI: `modules/ui/src/` (Document.cpp at 4.8k lines: CSS cascade, layout, text);
  - the software GPU backend, which interprets kernel graphs on the CPU: `lib/gfx/src/SoftwareKernels.cpp`,
    `SoftwareBackend.cpp`, `SoftwareRaster.cpp`;
  - the frame recording in `modules/render/src/gfx/GfxScene3D.cpp` and `lib/gfx/src/Frame.cpp`, `HeapLayout.cpp`;
  - the audio mixer: `modules/audio/src/`;
  - networking: `modules/net/src/udp/PeerTransport.cpp`, `Mesh.cpp`;
  - the scene BVH: `core/src/Bvh.cpp`.
- **Where the counters are:** branch `ci-results`, files `results/<machine>/<commit>.json`. Each job's `metrics`
  includes a line such as
  `browsers counters: 1.723 G instr, IPC 1.09, branch miss 5.08%, cache miss 17.81%, L1d miss 4.78%`. These come
  from `tools/ci/counters.py`: Linux perf events `cache-references` / `cache-misses`, which on AMD Zen 3 count
  something different from Intel's LLC events, so check what they mean on Zen 3.
- **Machines:**
  - xtx-linux: Ryzen 9 5950X (Zen 3, 32 MB L3 in two 16 MB CCDs);
  - macmini: Apple M1;
  - m5-air: Apple M5 (no perf events; macOS).
- **The number to explain:** the CI averages about 30% "cache miss" across jobs.

## Questions

1. **What does the 30% mean?**
   - Explain what `cache-misses / cache-references` measures on Zen 3 under Linux perf, and whether it is a
     meaningful number at all.
   - List the events that would be meaningful instead: L1d misses per kilo-instruction, L2 misses, L3 misses / DRAM
     fills, dTLB misses. Give their perf names on Zen 3.
   - Propose the exact counter set for counters.py.
2. **Per job:** tabulate IPC, branch-miss % and cache-miss % for every job in the newest complete run. Say which jobs
   look memory-bound and which look compute-bound.
3. **Code review for layout problems**, in the paths above:
   - pointer chasing (`std::map`, `std::unordered_map` of nodes, `shared_ptr` graphs);
   - array-of-structs where hot loops touch one field;
   - per-frame heap allocations;
   - `std::function` in inner loops;
   - virtual calls per element;
   - false sharing between worker threads (the software backend runs 31 workers on the 5950X).

   Quote the code.
4. **The software backend interpreter in particular:**
   - its lane loops are 4-wide (`MACRO_ELEMENTWISE`) with per-op dispatch;
   - how do the interpreter's value arrays sit in cache across a kernel;
   - would a register-blocked tile (e.g. 64 lanes per op, structure-of-arrays) or a small JIT-free "superinstruction"
     scheme reduce misses and dispatch;
   - give expected gains.
5. **Tools:** how to attribute misses to lines on our machines:
   - `perf record -e` with the Zen 3 events, `perf mem` / IBS on AMD;
   - Instruments' counters on Apple silicon;
   - poop (github.com/andrewrk/poop).

   Give exact command lines we can put into a CI job, and say what would be safe to gate on.

## Licence rule

Only permissive code (MIT, BSD, zlib, Apache-2.0, public domain) may be adapted. GPL / LGPL / non-commercial sources
are for reading only, and must be marked as such. Give a licence note for every codebase you cite.

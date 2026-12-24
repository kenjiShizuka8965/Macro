# Code base and CI analysis (24 Dec 2026)

A snapshot after the 16 #2 / editor / mods batch: what the code base looks like, what CI has been saying, and what to
do next. Numbers are from the repository at commit d243857 and the `ci-results` branch (runs on 24 Dec, 00:30 to
15:00 UTC).

## Code base

**Size.** 119k lines of C/C++ (not counting vendor code or generated tables), from 492 commits since 3 December. The
last three days averaged about 75 commits a day.

| Area | Lines | Area | Lines |
|---|---:|---|---:|
| core | 37,000 | modules/net | 7,200 |
| lib/gfx | 16,900 | modules/platform, media, audio | 2,200 to 2,400 each |
| tests | 15,000 | runtime | 2,200 |
| modules/render | 10,100 | apps (all) | 6,900 |
| modules/ui | 9,900 | other modules | 6,700 |

**Big files** (over 2,000 lines): `tests/module_tests.cpp` (5,800), `modules/ui/src/Document.cpp` (5,200),
`tests/gfx_tests.cpp` (4,300), `tests/core_tests.cpp` (3,400), `modules/render/src/gfx/GfxScene3D.cpp` (2,500) and
`lib/gfx/src/vulkan/VulkanBackend.cpp` (2,200). Most of the churn this month is in the same files: Document.cpp, the
three test files, GfxScene3D, VulkanBackend, `tools/ci/ci_runner.py` and `build.zig` (116 of the month's commits
touch build.zig).

**Duplication is low.** Only 48 eight-line windows appear in more than one file. The biggest pairs are the Metal and
WGSL shader emitters (16 windows: they share a structure, by design), `anim/Procedural` and `anim/Retarget` (8), and
the start-up code in the lab apps. One small duplication worth removing: UTF-8 decoding is written out by hand in
7 files (text shaping, bidi, line breaking, the font atlas, the mod API, the wasm decoder, Font.hpp).

**Health.** Lint reports 0 problems and there are 21 TODO / FIXME / HACK markers. 1.2% of lines are over 160
characters. clang-tidy (bugprone and performance checks) on the files changed most recently found only minor issues:
string concatenation that builds temporaries in error messages, and a loop index type (fixed). The macOS compile
check shows three older warnings: an unused `kDebugRows` in BatchRenderer2D, member order in RenderModule's
constructor, and a missing designated initialiser in RenderModule.

**Test coverage (new measurement).** A gcov build of core, with core_tests and wasm_tests run, covers **72% of
core's lines** (10,497 of 14,538). This measures only those two test programs: `gfx/Kernel.cpp`, `text/Msdf.cpp` and
`Assets.cpp` show 0% here because the gfx and module tests exercise them, and those were not part of this run.
Within that scope:

| Lowest | Lines covered | Highest | Lines covered |
|---|---:|---|---:|
| input/Bindings.cpp | 14% of 160 | mods/WasmJitX64.cpp | 99% of 490 |
| text/OpenType.cpp | 43% of 459 | mods/WasmDecode.cpp | 99% of 1,112 |
| text/Shaping.cpp | 57% of 596 | anim/BodyIk.cpp | 98% of 211 |
| ui/Imui.cpp | 61% of 520 | Json.cpp | 97% of 219 |
| render/Splats.cpp | 64% of 230 | mods/WasmInstance.cpp | 97% of 618 |

OpenType and Shaping are well tested by comparison against HarfBuzz and fontTools, but those comparisons run as
dev-time scripts. The repository's own tests carry only a sample of them.

**A bug found by changing compiler.** The GCC coverage build failed 24 wasm spec assertions: the floor, ceil, trunc
and nearest of a signalling NaN came back still signalling, because GCC's libm returns the NaN unchanged while
clang's `roundss` quiets it. An MSVC build would have had the same bug, which matters for the coursework's
MSVC-safe rule. It is fixed (d243857): the interpreter quiets NaNs itself, testing the bits, because zig's
ReleaseFast compiles with `-Ofast` and a `x != x` check can be folded away there. That fast-math default is a wider
risk for code that must follow IEEE rules exactly (the wasm interpreter, determinism).

## CI

**Pass rate on 24 Dec:** xtx-linux 0 of 30 runs, macmini 1 of 30, m5-air 2 of 30. Almost all of it comes from three
causes.

1. **The Metal subgroup test** (`gfx_tests.cpp:2279`) failed in 25 of 26 runs on both Macs, from 3692991 until
   1eb3b83. Metal ran one-dimensional compute in 8×8 groups, so a 32-lane simdgroup held 8 live threads, and every
   1-D compute job left 7 of 8 threads idle. **Fixed:** both Macs pass the test from run #487 on.
2. **p2p relay-only through the server** loses packets in many runs, but only on routes towards the Mac residents.
   The direct routes and the normal relay mode are fine.

   | Probe → resident | Runs with ≥ 50% loss |
   |---|---:|
   | xtx-linux → macmini | 15 of 18 |
   | macmini → m5-air | 13 of 16 |
   | xtx-linux → m5-air | 10 of 17 |
   | macmini → macmini | 8 of 18 |
   | m5-air → m5-air | 5 of 15 |
   | any → xtx-linux | 2 to 3 of 15 to 24 |

   I could not reproduce it locally: a relay, residents and a relay-only probe on one machine show 0% loss, also
   with a resident that has been idle for 45 s first. Because it is intermittent and follows the resident's machine,
   the server-side path to long-lived residents on macOS is the place to look: the resident keeping its server
   session alive, the macOS firewall, or the server's member timeout.
3. **chat-web** (the browser voice chat with a page in a background tab) fails intermittently on xtx-linux
   (10 runs). This is the known hidden-tab issue.

Earlier failures (a ModManager compile error, wasi mmap and std::mutex in web builds, an undefined LineBreak symbol
on m5-air) were all fixed the same day. **xtx-win has not reported since 19 Dec.**

**Job times (median):** ops 3 to 4 min, netsim 1.5 to 3.5 min, p2p 2 min, test 1 to 1.5 min, coverage (CSS and
media) 2 to 2.5 min. The CI "coverage" job is media and CSS coverage, not code coverage.

**Performance per watt** (latest runs; energy above idle, from the machines' power telemetry):

| Op | xtx-linux | macmini | m5-air |
|---|---:|---:|---:|
| GPU matmul (tensor32), GFLOP per joule | 61 | 153 | **362** |
| GPU matmul (mu64, half inputs), GFLOP/J | 82 | 71 | **224** |
| CPU SGEMM, GFLOP/J | 6.6 | 106 | **316** |
| GPU FMA, GFLOP/J | 162 | 172 | **302** |
| GPU ray tracing, Mrays/J | 13.7 | 14.4 | **131** |
| GPU copy, GB/J | 2.1 | 16 | **40** |
| GPU matmul speed (tensor32), GFLOPS | **23,400** | 1,680 | 1,660 |

The xtx-linux is the fast machine (23 to 28 TFLOPS on matrix work, 61 TFLOPS on FMA). The m5-air does the most work
per joule on every op, by 2 to 10 times.

- **The m5-air's timings swing ±30 to 60% from run to run,** across unrelated ops at once (it is passively cooled).
  Its "regressions" and "improvements" are mostly the machine, not the code. Comparing energy, or a median of
  several runs after a cool-down, would make its numbers usable.
- **The 128×64 matmul kernel does badly on the macmini** (118 GFLOPS, 5% of peak). Automatic kernel selection does
  not pick it there (it gets 1,673 GFLOPS), so only the forced-variant benchmark is affected.
- **Software `mem.copy8`** (the copy kernel on the software backend) runs at 4.7 GB/s, against 52 GB/s for memcpy.
  The driver-copy path already uses memcpy, so this only affects the kernel benchmark.
- **Removed:** the register-prefetch matmul variant was slower (18.5 against 28.3 TFLOPS).
- **No longer skipped:** the GPU copy benchmarks, which had hit a grid-size limit.

## What to do next (in order)

1. **Relay-only to Mac residents:** have residents send keepalives on their server session and rejoin on silence;
   log the server's per-member packet counters; add a CI case with a resident that has been idle for a long time.
2. **chat-web hidden-tab test** on xtx-linux.
3. **Bring the xtx-win runner back.** Windows has had no CI for 5 days.
4. **A GCC (or MSVC) build in CI.** Building with a second compiler found a real bug today. It is cheap on xtx-linux.
5. **A line-coverage job** (gcov on xtx-linux, all test programs). Then add tests where coverage is low: input
   bindings, the OpenType and shaping edge paths (commit a few HarfBuzz goldens per script), imui.
6. **Exact float behaviour where it matters:** compile the wasm runtime (and anything deterministic) without
   fast-math, or keep NaN handling on the bits as done now.
7. **Split the biggest files:** Document.cpp (layout, style, events), and the test files by subsystem.
8. **One UTF-8 decoder** in core, used by the 7 copies.
9. **m5-air benchmarks:** compare by energy, or take the median of several runs with a cool-down.

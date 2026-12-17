# Brief for GLM: make the CSS coverage patch pass (follow-up)

Your other five patches are merged (main, after commit 0d04690; that commit lists what I fixed in review). The CSS
patch (`ui: wider CSS coverage ...`) is held back: `module_tests.cpp` did not compile, so none of its tests or the
existing UI tests had run against it.

1. Start from the latest main. Re-apply your CSS commit, then fix the two compile errors: the raw string at the
   checkbox/password test closes with `)"` instead of `)css"`, and `unpack` is unused in `TestCssColorsRotate`
   (-Werror build).
2. With those fixed, `module_tests` reports 26 failures, listed below. They include regressions in tests that
   passed before your change (lines 804, 808, 901, 1526-1528 and 1599 in the list below are existing UI
   tests). Fix the code, not the expectations, unless an expectation contradicts the CSS spec (say which, and why).
3. Run the whole of `zig build test -Doptimize=fast` and include its exit code and the last 20 lines in your
   report. Also run the wasm build (`zig build -Dtarget=wasm32-wasi -Doptimize=fast`). Don't hand the patch back
   until both pass.
4. Deliverable: one patch against latest main, plus a short report of each failure's cause.

Failures (line numbers are from your version of tests/module_tests.cpp, with the unused `unpack` line (1073) deleted: add 1 to any number above 1072):
```
FAIL tests/module_tests.cpp:1526  near(d[flow].box.min.y, 12)
FAIL tests/module_tests.cpp:1527  near(d[badge].box.min.x, 2 + 396 - 8 - 40) && near(d[badge].box.min.y, 10)
FAIL tests/module_tests.cpp:1528  near(d[bar].box.min.x, 2) && near(d[bar].box.max.x, 398) && near(d[bar].box.max.y, 198) && near(d[bar].box.min.y, 192)
FAIL tests/module_tests.cpp:1599  near(d[start].style.border.top, 4)
FAIL tests/module_tests.cpp:804  near(box("cb").max.x - box("cb").min.x, 130)
FAIL tests/module_tests.cpp:808  t.lines.size() == 1 && t.lines[0] == "ABC DEF" && near(t.box.max.y - t.box.min.y, 64)
FAIL tests/module_tests.cpp:901  !t.rects.empty() && std::fabs(t.rects[0].size.x - 0.2f) < 1e-4f && std::fabs(t.rects[0].centre.x - 0.06f) < 1e-4f
FAIL tests/module_tests.cpp:1006  near(use.style.background.r, 1) && use.style.background.g < 0.01f
FAIL tests/module_tests.cpp:1007  near(use.style.padding.top, 7) && near(use.style.padding.left, 7)
FAIL tests/module_tests.cpp:1008  near(box("use").max.x - box("use").min.x, 110)
FAIL tests/module_tests.cpp:1009  near(box("fallback").max.x - box("fallback").min.x, 60)
FAIL tests/module_tests.cpp:1014  near(box("vw").max.x - box("vw").min.x, 192) && near(box("vw").max.y - box("vw").min.y, 54)
FAIL tests/module_tests.cpp:1015  near(box("mn").max.x - box("mn").min.x, 200)
FAIL tests/module_tests.cpp:1016  near(box("mx").max.x - box("mx").min.x, 100)
FAIL tests/module_tests.cpp:1017  near(box("cl").max.x - box("cl").min.x, 90)
FAIL tests/module_tests.cpp:1019  near(box("div").max.y - box("div").min.y, 30) && near(div.style.margin.top, 25)
FAIL tests/module_tests.cpp:1021  near(sh.style.margin.top, 8) && near(sh.style.margin.left, 16)
FAIL tests/module_tests.cpp:1022  near(box("vminmax").max.x - box("vminmax").min.x, 192) && near(box("vminmax").max.y - box("vminmax").min.y, 108)
FAIL tests/module_tests.cpp:1023  near(d[d.FindById("inh")].style.color.r, 1) && d[d.FindById("inh")].style.color.g < 0.01f
FAIL tests/module_tests.cpp:1060  near(box("on").max.x - box("on").min.x, 30) && near(box("off").max.x - box("off").min.x, 0)
FAIL tests/module_tests.cpp:1063  near(box("attr").max.x - box("attr").min.x, 60) && near(box("attr").max.y - box("attr").min.y, 8)
FAIL tests/module_tests.cpp:1064  near(box("present").max.y - box("present").min.y, 14)
FAIL tests/module_tests.cpp:1088  near(d[d.FindById("f")].style.color.r, 0.4f) && near(d[d.FindById("f")].style.color.b, 0.6f)
FAIL tests/module_tests.cpp:1089  d[d.FindById("g")].style.color.g > 0.45f && d[d.FindById("g")].style.color.g < 0.55f && d[d.FindById("g")].style.color.r < 0.01f
FAIL tests/module_tests.cpp:1134  near(r2.rects[0].centre.x, 0.25f) && near(r2.rects[0].centre.y, 0.875f)
FAIL tests/module_tests.cpp:529  !grid.Live(0, 0) && grid.Live(3, 0) && live == 1 && assets.State(shared) == AssetState::Loaded
```

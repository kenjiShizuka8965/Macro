# Brief for GLM: HTML/CSS coverage for the UI module, delivered as a patch

You have a read-only clone of the Macro engine. This task is code, not research: write the change, test it, and hand
back one patch file that Claude will review and apply. Work against commit **40b967e** (or the latest main if it has
moved; say which one you used).

## Goal

Widen what the UI module (`modules/ui`) understands of HTML and CSS, so game menus and HUDs written the usual web way
work without rewriting. Every feature you add comes with a test.

## Read first

- `modules/ui/include/macro/ui/Ui.hpp`: the CSS subset it supports today (the header comment lists it), and the
  Document API.
- `modules/ui/include/macro/ui/Markup.hpp`: the HTML subset.
- `modules/ui/src/Document.cpp` (styles, selectors, layout), `Markup.cpp` (parser), `Draw.cpp` (drawing).
- `tests/module_tests.cpp`: `TestCssLayoutText`, `TestCssVisual`, `TestCssGridMotion`, `TestUi`. Copy their style:
  build a document from an HTML string, run layout, CHECK numbers (positions, sizes, colours). No screenshots.

## What to add (check each against Ui.hpp first and skip what already works)

Most useful first. Stop when the patch reaches about 1,500 changed lines and list the rest as not done.

1. **Custom properties**: `--name: value` and `var(--name, fallback)`, inherited as in CSS.
2. **`calc()`, `min()`, `max()`, `clamp()`** in lengths, mixing px, %, em, rem, vw, vh.
3. **Units**: em, rem, vw, vh, vmin, vmax, % (where missing).
4. **Selectors**: `:not()`, `:nth-child(an+b)`, `:first-child`, `:last-child`, attribute selectors (`[attr]`,
   `[attr=value]`), descendant and child combinators (` ` and `>`), and correct specificity order.
5. **Colours**: `rgb()/rgba()` with both syntaxes, `hsl()/hsla()`, `#rgb`, `#rgba`, `#rrggbbaa`, the CSS named
   colours, `currentColor`, `transparent`.
6. **Visual**: `opacity` (applied to the subtree), `box-shadow` (outer, blur approximated), `linear-gradient()`
   backgrounds, `transform: translate/scale/rotate` (drawing and hit-testing).
7. **Pseudo-elements**: `::before` / `::after` with `content: "text"`.
8. **HTML**: `<img src>` only if the Document has a texture hook already (else skip), `<input type="range">` and
   `<input type="checkbox">` mapped to the existing setting-row behaviour if that is small, `&nbsp;` and more named
   entities.

## Rules

- C++20, MSVC-safe: no compiler extensions, no `thread_local` (the web build has none), no new third-party
  dependencies. Follow RULES.md and the existing style (4-space indent, `///` doc comments, short functions).
- Behaviour must match the CSS specification for the parts you implement. Where you simplify, say so in the
  Ui.hpp header comment (as the file already does).
- **Licences**: Ladybird (BSD-2-Clause) and the W3C specifications are fine to read and to follow. Do not copy code
  from GPL or LGPL projects (WebKit, Blink, Gecko are LGPL/MPL; read them only to understand behaviour, never copy).
  Name any source you followed in a comment.
- Keep the module's dependency rule: `modules/ui` depends on `core` only.
- Don't change unrelated files. Don't reformat code you didn't change.
- Never include any personal data in the patch.

## Tests

- Add new `static void TestCss...()` functions in `tests/module_tests.cpp` and call them where the others are called.
- Each feature: at least one positive case and one edge case (fallback in `var()`, division in `calc()`, an
  invalid value that must be ignored, specificity ties resolved by order...).
- Run `zig build test -Doptimize=fast` (zig 0.17.1). All tests must pass, old and new. Also build the web target
  `zig build -Dtarget=wasm32-wasi -Doptimize=fast`. If you cannot build, say so plainly; do not claim tests passed.

## Deliverable

1. One patch file, `macro-css-coverage.patch`, made with `git format-patch` (one or a few commits, clear messages)
   or `git diff` against the commit you started from. It must apply with `git apply --check` on that commit.
2. A short report (markdown):
   - which features you added, and which you found already supported;
   - which you left out, and why;
   - the test names and what each checks;
   - the build/test commands you ran and their results (copy the final lines);
   - sources followed, with licences.

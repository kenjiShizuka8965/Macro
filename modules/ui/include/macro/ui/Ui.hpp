#pragma once
// UI module: a retained tree of boxes laid out with a CSS flexbox subset, styled by a CSS subset (custom properties
// with var(), calc() / min() / max() / clamp() lengths, em / rem / vw / vh / vmin / vmax units, the selectors below,
// the colour syntaxes below, ::before / ::after), built from code or from an HTML subset (Markup.hpp), drawn through
// IRenderer2D, driven by mouse, keyboard and gamepad.
//
// Why a retained tree: menus are hierarchies with focus, hover and layout that depends on siblings - the part of a
// game that never fit the ECS (Part 1 reflection). The tree is plain data (no virtual widgets): a Node has a tag,
// classes, text and a computed Style; behaviour is "this node is focusable and sends action X when activated".
//
// Units are CSS pixels of the reference canvas (1920x1080 by default), y down, origin top-left - the same numbers a
// designer writes in CSS. Drawing converts them to the renderer's canvas space.
//
// Layout follows the CSS Flexible Box Layout spec in simplified form (single line, no wrap):
//   1. main size of each child = flex-basis (or width/height, or its content), clamped by min/max;
//   2. free space = container inner size - children - gaps; positive -> grow by flex-grow, negative -> shrink by
//      flex-shrink * base size;
//   3. justify-content places the line, align-items / align-self place each child on the cross axis (stretch fills it);
//   4. text: measured with the renderer's font metrics, wrapped at word boundaries to the available width.
//
// CSS coverage and simplifications (beyond the flexbox above):
//   - Custom properties: "--name: value" on any rule or inline style, var(--name, fallback) in any value; a var()
//     without a value drops the declaration (CSS invalid-at-computed-value-time). Inherited; substitutions resolve in
//     cascade order (a later declaration cannot reach back into an earlier one on the same element).
//   - Lengths: px, %, em, rem, vw, vh, vmin, vmax, auto and calc() / min() / max() / clamp() mixing them (including
//     division; a division by zero drops the value). em in font-size is the parent's size, everywhere else the
//     element's own (a font-size in the same block is applied first, so the rest see the final size; a font-size in a
//     later rule does not retro-resolve earlier em lengths). Margin / padding / border / radius / gaps / shadows take
//     calc() and the new units too, but % in a margin or padding stays unsupported (it would defer to layout).
//   - Selectors: tag, .class, #id, *; [attr] and [attr=value]; :hover / :focus / :active, :not(), :nth-child(an+b),
//     :first-child, :last-child; descendant and child combinators. Specificity (ids, classes, tags) with ties broken
//     by source order; :not() counts as its most specific argument, a pseudo-element as a tag.
//   - Colours: #rgb #rgba #rrggbb #rrggbbaa, the CSS named colours, currentColor, transparent, rgb() / rgba() and
//     hsl() / hsla() in the comma and the space-slash syntax. currentColor resolves after the cascade (a keyframe's
//     currentColor resolves against the animated element's colour).
//   - Visual: opacity, box-shadow (outer, blur approximated), linear / radial gradients, clip-path: inset,
//     transform: translate / scale / rotate (composed translate -> rotate -> scale about transform-origin). Boxes,
//     gradients, images and hit tests rotate exactly; rounded corners collapse to plain rects and text does not
//     rotate (the text renderer has no angle).
//   - Pseudo-elements: ::before / ::after with a content: "text" (one generated box each, styled by their rules,
//     laid out as the first / last child; no rules -> hidden).
//   - HTML: named entities (Latin-1 + punctuation / symbols / arrows; &nbsp; is a real non-breaking space), numeric
//     entities, <input type=checkbox/range/button> as setting-row style toggles / sliders (setting="..." binds them).
#include <cstdint>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "macro/core/Math.hpp"
#include "macro/core/TextEdit.hpp"
#include "macro/core/render/RenderIds.hpp"
#include "macro/core/UiEmbeds.hpp"

namespace macro {
class IRenderer2D;
struct Font;
}

namespace macro::ui {

using NodeId = std::uint32_t;
inline constexpr NodeId kNoNode = 0xffffffffu;

/// Flex / Grid: those containers. Block, ListItem, FlowRoot (block containers) and Inline, InlineBlock (inline-level)
/// lay out in normal flow in standards-mode documents (<!DOCTYPE html>: Document::StandardsMode); elsewhere they act
/// as flex columns, the engine's default for game UI. inline-flex / inline-grid: Flex / Grid with Style::inlineLevel.
enum class Display : std::uint8_t { Flex, None, Grid, Block, Inline, InlineBlock, ListItem, FlowRoot, Table, TableRowGroup, TableRow, TableCell };
enum class VerticalAlign : std::uint8_t { Baseline, Middle, Top, Bottom, TextTop, TextBottom, Sub, Super, Length }; ///< inline-level boxes in a line
enum class Overflow : std::uint8_t { Visible, Hidden, Scroll }; ///< hidden/scroll clip the children; scroll adds the wheel
enum class Position : std::uint8_t { Static, Absolute, Relative }; ///< absolute: out of the flow, placed by top/left/right/bottom; relative: laid out in the flow, then moved by them
enum class Direction : std::uint8_t { Row, Column };
enum class Justify : std::uint8_t { Start, Center, End, SpaceBetween, SpaceAround, SpaceEvenly };
enum class Align : std::uint8_t { Auto, Stretch, Start, Center, End }; ///< Auto: align-self = the parent's align-items
enum class TextAlign : std::uint8_t { Start, Center, End };
enum class WhiteSpace : std::uint8_t { Normal, NoWrap, Pre, PreWrap, PreLine }; ///< (newlines always break, in every mode)
enum class TextTransform : std::uint8_t { None, Upper, Lower, Capitalize };     ///< (ASCII letters)
enum class ListStyle : std::uint8_t { None, Disc, Circle, Square, Decimal, LowerAlpha, UpperAlpha, LowerRoman, UpperRoman }; ///< <li> markers
enum class BorderStyle : std::uint8_t { Solid, Dashed, Dotted, Double };
struct Shadow { float x = 0, y = 0, blur = 0, spread = 0; Color color{0, 0, 0, 0.5f}; }; ///< box-shadow / text-shadow
/// One background-image layer: a gradient (stops at 0..1 along it) or an image (url, loaded by UiModule).
struct BackgroundLayer {
    enum class Kind : std::uint8_t { Linear, Radial, Image } kind = Kind::Linear;
    float angle = 180;          ///< linear: degrees, 0 = to top, 90 = to right (CSS)
    bool circle = false;        ///< radial: circle instead of ellipse
    Vec2 at{0.5f, 0.5f};        ///< radial centre, fraction of the box
    std::vector<std::pair<Color, float>> stops;
    std::string url;
};
/// A grid track size: px, % of the grid's content box, fr (share of what is left), auto (largest item content).
struct Track { enum class Kind : std::uint8_t { Px, Percent, Fr, Auto } kind = Kind::Auto; float value = 0; };
/// cubic-bezier(x1, y1, x2, y2) or steps(n) (ease = 0.25 0.1 0.25 1).
struct Easing { float x1 = 0.25f, y1 = 0.1f, x2 = 0.25f, y2 = 1.0f; int steps = 0; float operator()(float t) const; };
enum PaintBit : std::uint32_t { kPaintOpacity = 1, kPaintBackground = 2, kPaintColor = 4, kPaintBorder = 8, kPaintOutline = 16, kPaintTransform = 32 };
/// The properties transitions and animations interpolate (paint only: they never re-run layout).
struct PaintProps {
    float opacity = 1;
    Color background{}, color{}, outline{};
    std::array<Color, 4> border{};
    Vec2 translate{}, scale{1, 1};
    float rotate = 0;
};
enum Decoration : std::uint8_t { kUnderline = 1, kOverline = 2, kLineThrough = 4 };

/// One token of a calc() / min() / max() / clamp() expression, kept in reverse-Polish order (Length::expr):
/// value tokens carry their unit, the rest are operators / functions (Min / Max take two operands).
struct CalcToken {
    enum class Kind : std::uint8_t { Number, Px, Percent, Em, Rem, Vw, Vh, Vmin, Vmax, Add, Sub, Mul, Div, Min, Max };
    Kind kind = Kind::Number;
    float value = 0;
};

/// Context a length resolves against: the element's font size (em), the root's (rem) and the canvas (vw / vh /
/// vmin / vmax, canvas px - the same space the CSS pixels refer to).
struct Style;
struct CssEnv {
    float fontSize = 32, rootFontSize = 32;
    Vec2 viewport{1920, 1080};
    const Style* parent = nullptr; ///< the parent's computed style (inherit / unset); null at the root
    const Style* ua = nullptr;     ///< the style from the user-agent rules alone (revert)
};

struct Length {
    enum class Unit : std::uint8_t { Auto, Px, Percent, Em, Rem, Vw, Vh, Vmin, Vmax, Expr };
    float value = 0;
    Unit unit = Unit::Auto;
    std::shared_ptr<const std::vector<CalcToken>> expr; ///< Unit::Expr: the calc() expression, reverse Polish
    static Length Px(float v) noexcept { return {v, Unit::Px, nullptr}; }
    static Length Percent(float v) noexcept { return {v, Unit::Percent, nullptr}; }
    constexpr bool IsAuto() const noexcept { return unit == Unit::Auto; }
    /// Resolved against the parent's size on that axis; `fallback` for auto (or a percent of an unknown size).
    /// (The two-argument overload keeps the pre-calc call sites: context units resolve against the default CssEnv.)
    float Resolve(float parent, float fallback) const noexcept { return Resolve(parent, fallback, CssEnv{}); }
    float Resolve(float parent, float fallback, const CssEnv& env) const noexcept {
        switch (unit) {
            case Unit::Px: return value;
            case Unit::Percent: return parent >= 0 ? value * 0.01f * parent : fallback;
            case Unit::Em: return value * env.fontSize;
            case Unit::Rem: return value * env.rootFontSize;
            case Unit::Vw: return value * env.viewport.x * 0.01f;
            case Unit::Vh: return value * env.viewport.y * 0.01f;
            case Unit::Vmin: return value * std::min(env.viewport.x, env.viewport.y) * 0.01f;
            case Unit::Vmax: return value * std::max(env.viewport.x, env.viewport.y) * 0.01f;
            case Unit::Expr: {
                if (!expr) { return fallback; }
                float stack[16];
                int top = 0;
                for (const CalcToken& t : *expr) { // reverse-Polish evaluation; a broken expression -> fallback
                    float v = 0;
                    if (t.kind == CalcToken::Kind::Number) { v = t.value; }
                    else if (t.kind == CalcToken::Kind::Px) { v = t.value; }
                    else if (t.kind == CalcToken::Kind::Percent) { v = parent >= 0 ? t.value * 0.01f * parent : fallback; }
                    else if (t.kind == CalcToken::Kind::Em) { v = t.value * env.fontSize; }
                    else if (t.kind == CalcToken::Kind::Rem) { v = t.value * env.rootFontSize; }
                    else if (t.kind == CalcToken::Kind::Vw) { v = t.value * env.viewport.x * 0.01f; }
                    else if (t.kind == CalcToken::Kind::Vh) { v = t.value * env.viewport.y * 0.01f; }
                    else if (t.kind == CalcToken::Kind::Vmin) { v = t.value * std::min(env.viewport.x, env.viewport.y) * 0.01f; }
                    else if (t.kind == CalcToken::Kind::Vmax) { v = t.value * std::max(env.viewport.x, env.viewport.y) * 0.01f; }
                    else if (t.kind == CalcToken::Kind::Add || t.kind == CalcToken::Kind::Sub || t.kind == CalcToken::Kind::Mul || t.kind == CalcToken::Kind::Div) {
                        if (top < 2) { return fallback; }
                        const float b = stack[--top], a = stack[--top];
                        if (t.kind == CalcToken::Kind::Add) { v = a + b; }
                        else if (t.kind == CalcToken::Kind::Sub) { v = a - b; }
                        else if (t.kind == CalcToken::Kind::Mul) { v = a * b; }
                        else { v = std::fabs(b) > 1e-12f ? a / b : fallback; } // division by (near) zero: invalid, CSS drops it
                    }
                    else { // Min / Max
                        if (top < 2) { return fallback; }
                        const float b = stack[--top], a = stack[--top];
                        v = t.kind == CalcToken::Kind::Min ? std::min(a, b) : std::max(a, b);
                    }
                    if (std::isnan(v) || top >= 16) { return fallback; }
                    stack[top++] = v;
                }
                return top == 1 ? stack[0] : fallback;
            }
            default: return fallback;
        }
    }
};

struct Edges {
    float top = 0, right = 0, bottom = 0, left = 0;
    constexpr float Horizontal() const noexcept { return left + right; }
    constexpr float Vertical() const noexcept { return top + bottom; }
};

struct Style {
    Display display = Display::Flex;
    Position position = Position::Static;
    Overflow overflow = Overflow::Visible;
    Length top, left, right, bottom; ///< Position::Absolute: offsets from the parent's padding box
    Direction direction = Direction::Column;
    bool wrap = false; ///< flex-wrap: items move to a new line instead of shrinking
    Justify justify = Justify::Start;
    Align alignItems = Align::Stretch;
    Align alignSelf = Align::Auto;
    float rowGap = 0, columnGap = 0; ///< gap / row-gap / column-gap (main axis = column-gap in a row)
    Justify alignContent = Justify::Start; ///< wrapped lines along the cross axis (alignContentStretch: "normal")
    bool alignContentStretch = true;
    bool reverse = false;     ///< row-reverse / column-reverse
    int order = 0;            ///< flex order (layout only; drawing and Tab order stay in document order)
    float aspectRatio = 0;    ///< width / height, 0 = none: an auto side follows the other
    bool contentBox = false;  ///< box-sizing: content-box (px sizes grow by padding + border; % stays border-box)
    Edges margin, padding;
    Edges border;                         ///< border widths per side
    std::array<Color, 4> borderColor{Color{1, 1, 1, 1}, Color{1, 1, 1, 1}, Color{1, 1, 1, 1}, Color{1, 1, 1, 1}}; ///< top right bottom left
    BorderStyle borderStyle = BorderStyle::Solid;
    std::array<float, 4> radius{};        ///< corner radii: top-left, top-right, bottom-right, bottom-left
    float outlineWidth = 0, outlineOffset = 0;
    Color outlineColor{1, 1, 1, 1};
    BorderStyle outlineStyle = BorderStyle::Solid;
    std::vector<Shadow> boxShadows, textShadows; ///< (text-shadow is inherited)
    std::vector<BackgroundLayer> backgrounds;    ///< background-image layers, first on top
    std::uint8_t backgroundSize = 0;      ///< 0 auto, 1 cover, 2 contain, 3 backgroundSizeX/Y
    Length backgroundSizeX, backgroundSizeY;
    Vec2 backgroundPosition{0, 0};        ///< fraction (CSS %: 0 = left/top edge aligned, 1 = right/bottom)
    bool repeatX = true, repeatY = true;
    std::array<float, 20> filter{1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0}; ///< colour matrix rows (r g b a, + offset)
    bool hasFilter = false;
    Edges clipInset;                      ///< clip-path: inset(...) (px from each side)
    bool hasClip = false;
    Vec2 translate{}, scale{1, 1};        ///< transform: translate / scale (drawing and hit tests, not layout)
    float rotate = 0;                     ///< transform: rotate, degrees (CSS: positive = clockwise); composed translate -> rotate -> scale
    Length originX = Length::Percent(50), originY = Length::Percent(50);
    // ---- grid (display: grid)
    std::vector<Track> gridColumns, gridRows; ///< grid-template-columns / -rows (repeat(n, ...) expanded)
    std::vector<Track> gridAutoColumns, gridAutoRows;
    std::vector<std::string> gridAreas;  ///< grid-template-areas: one string per row (cells separated by spaces)
    std::string gridArea;                ///< grid-area: <name> (placed by the container's grid-template-areas)
    bool gridColumnFlow = false, gridDense = false; ///< grid-auto-flow: column / dense ///< grid-auto-columns / -rows: the implicit tracks' sizes (repeated)
    int gridColumnStart = 0, gridColumnSpan = 1, gridRowStart = 0, gridRowSpan = 1; ///< start 0 = auto-placed; < 0 counts from the end line
    Align justifyItems = Align::Stretch, justifySelf = Align::Auto;
    // ---- transitions / animations (of PaintProps)
    float transitionDuration = 0, transitionDelay = 0;
    std::uint32_t transitionMask = ~0u; ///< PaintBit set of transition-property
    Easing transitionEasing;
    std::string animationName;
    float animationDuration = 0, animationDelay = 0, animationIterations = 1; ///< iterations < 0: infinite
    bool animationAlternate = false, animationReverse = false, animationForwards = false, animationPaused = false;
    Easing animationEasing;
    Length width, height, minWidth, minHeight, maxWidth, maxHeight, flexBasis;
    float grow = 0, shrink = 1;
    Color background{0, 0, 0, 0};
    Color color{1, 1, 1, 1};
    float fontSize = 32;
    TextAlign textAlign = TextAlign::Start;
    float opacity = 1;
    // ---- inherited text properties
    float lineHeight = 0;     ///< multiple of fontSize (0 = the TextMeasure's lineHeight)
    float lineHeightPx = 0;   ///< line-height in px (wins over lineHeight)
    float letterSpacing = 0, wordSpacing = 0, textIndent = 0;
    WhiteSpace whiteSpace = WhiteSpace::Normal;
    TextTransform textTransform = TextTransform::None;
    bool breakWords = false;  ///< overflow-wrap: anywhere / break-word, word-break: break-all
    std::uint8_t decoration = 0; ///< Decoration bits (propagated to the text of descendants)
    Color decorationColor{0, 0, 0, 0}; ///< a = 0: the text colour
    float decorationThickness = -1, underlineOffset = -1; ///< text-decoration-thickness / text-underline-offset px (-1 auto)
    std::uint8_t textAlignLast = 0; ///< 0 auto, 1 start, 2 center, 3 end, 4 justify
    std::uint8_t tabSize = 8;       ///< tab-size (spaces)
    std::uint16_t lineClamp = 0;
    std::uint8_t backgroundClip = 0, backgroundOrigin = 1; ///< 0 border-box, 1 padding-box, 2 content-box (3 clip: text)
    bool listInside = false;        ///< list-style-position: inside
    float scrollbarWidth = 4;       ///< scrollbar-width: auto 4 px, thin 2 px, none 0
    Color scrollbarThumb{1, 1, 1, 0.35f}, scrollbarTrack{0, 0, 0, 0}; ///< scrollbar-color
    float scrollMarginTop = 0, scrollPaddingTop = 0; ///< scroll-margin / scroll-padding (top: where ScrollIntoView stops)
    bool noSynthesis = false;       ///< font-synthesis: none (no faux bold)
    bool hasClipRect = false;       ///< clip: rect(top, right, bottom, left) - offsets from the border box's top-left
    Length clipRect[4];
    std::uint8_t columnCount = 0;   ///< columns / column-count (0 = one column)
    float columnWidth = -1;         ///< column-width px (-1 auto)
    std::uint8_t containerType = 0; ///< container-type: 1 inline-size, 2 size
    std::string containerName;      ///< container-name
    std::uint8_t objectFit = 0;     ///< <img>: 0 fill, 1 contain, 2 cover, 3 none, 4 scale-down
    Vec2 objectPosition{0.5f, 0.5f}; ///< <img>: where the fitted image sits in its box (fractions)    ///< line-clamp: at most this many lines, the last ending in an ellipsis (0 none)
    bool textBalance = false;       ///< text-wrap: balance (lines of even length)
    std::string fontFamily;   ///< first family of font-family / font (Document::SetFontResolver picks the Font)
    int fontWeight = 400;     ///< 600+ without a bold font from the resolver: drawn faux bold
    bool italic = false;
    ListStyle listStyle = ListStyle::Disc;
    bool rtl = false;         ///< direction: rtl (text-align start = right, rows run right to left)
    bool visible = true;      ///< visibility: hidden keeps the space, draws nothing, ignores the pointer
    bool pointerEvents = true;
    Color caretColor{0, 0, 0, 0}, accentColor{0, 0, 0, 0}; ///< a = 0: text colour / default blue (selection)
    std::string cursor;       ///< CSS cursor name ("pointer", "text", ...): Document::CursorAt
    std::string content;      ///< ::before / ::after: the text from content: "..." ("" = no generated box)
    std::string contentRaw;   ///< content with counter() / counters() / attr() / quotes: resolved in document order (ComputeStyles)
    std::vector<std::pair<std::string, int>> counterReset, counterIncrement, counterSet; ///< CSS counters
    std::vector<std::string> quotes; ///< quotes: open / close pairs (empty = the defaults)
    /// Custom properties declared on the element, "--name" -> value, shared with the children that inherit them
    /// (copy on write: a node that declares one gets its own map). Read by var().
    std::shared_ptr<const std::map<std::string, std::string, std::less<>>> custom;
    // ---- not inherited
    bool ellipsis = false;    ///< text-overflow: ellipsis (lines cut with "..." when overflow is not visible)
    bool userSelect = true;   ///< user-select: none - fields ignore drag / double-click selection
    int zIndex = 0;           ///< drawn above (or below) siblings and their subtrees; any element, positioned or not
    bool inlineLevel = false; ///< (standards mode) placed in a line: inline, inline-block, inline-flex, inline-grid
    VerticalAlign verticalAlign = VerticalAlign::Baseline;
    float verticalAlignPx = 0; ///< VerticalAlign::Length: raised by this many px
    std::uint8_t floatSide = 0;  ///< (standards mode) float: 1 left, 2 right
    std::uint8_t clearSide = 0;  ///< clear: bit 1 left, bit 2 right
    std::uint8_t marginAuto = 0; ///< margin: auto per side - bit 1 top, 2 right, 4 bottom, 8 left (block centring, flex free space)
    float borderSpacingX = 0, borderSpacingY = 0; ///< tables: border-spacing (separated borders; border-collapse acts as 0 spacing)
    bool textJustify = false;
    bool smallCaps = false;
    // ---- effects (Draw): what the 2D renderer can do in one pass - see Document::Draw for the approximations
    float filterBlur = 0;               ///< filter: blur(px): the subtree drawn 9 times, offset, averaged
    std::vector<Shadow> dropShadows;    ///< filter: drop-shadow(...): the subtree in the shadow colour, offset (and blurred)
    float backdropBlur = 0;             ///< backdrop-filter: blur(px): a frosted veil (the backdrop is not sampled)
    std::array<float, 20> backdropMatrix{1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    bool hasBackdrop = false;
    std::uint8_t clipShape = 0;         ///< clip-path: 1 circle, 2 ellipse, 3 polygon (inset: hasClip / clipInset)
    Length clipCx = Length::Percent(50), clipCy = Length::Percent(50), clipRx, clipRy; ///< auto radius: closest side
    std::vector<std::pair<Length, Length>> clipPoints;
    BackgroundLayer mask;               ///< mask-image: a gradient (its alpha), drawn in strips across the subtree
    bool hasMask = false;
    std::uint8_t mixBlend = 0;          ///< mix-blend-mode: 1 additive (screen / lighten / plus-lighter), 2 multiply (darken / color-burn)
    std::uint8_t resize = 0;            ///< resize: 1 both, 2 horizontal, 3 vertical (with overflow other than visible: a grip)
    std::uint8_t writing = 0;           ///< writing-mode: 1 vertical-rl, 2 vertical-lr (laid out sideways and drawn turned 90 degrees)      ///< font-variant: small-caps (lower-case letters drawn as capitals at 0.7 of the size; inherited)    ///< text-align: justify (normal flow: lines but the last stretch at their spaces; textAlign stays Start)
};

/// Timeline and playback state of an element that is timed (begin / end / dur attributes) or embedded (<video>,
/// <audio>, <model>, <splat>, <canvas view>, any tag with a registered embed factory). Document::UpdateMedia drives it.
struct MediaState {
    std::unique_ptr<IEmbed> embed;  ///< the playing / rendering element (from the EmbedRegistry factory)
    bool embedTried = false, ready = false;
    std::string error;
    // playback
    bool playing = false, ended = false, loop = false, muted = false, autoplay = false, controls = false;
    float volume = 1, rate = 1;
    double time = 0, duration = -1, seekTo = -1;
    // timeline (SMIL-style): begin / end / dur, fill="freeze" keeps the element after its end
    bool timed = false, freeze = false, begun = false, active = true;
    double beginAt = -1, endAt = -1, clickedAt = -1, endedAt = -1;
    std::string beginSpec, endSpec, durSpec;
    // transitions: enter="0.4s" fades in after the begin, exit="0.4s" keeps the element that long after its end, fading
    // out ("0.4s css": no built-in fade, style :entering / :exiting instead)
    double enterDur = 0, exitDur = 0, exitStart = -1;
    bool enterCss = false, exitCss = false, exiting = false, entering = false;
    float fade = 1;           ///< the built-in fade now (opacity multiplier)
};

struct Node {
    std::string tag;   ///< "div", "button", "text", ...
    std::string id;
    std::vector<std::string> classes;
    std::string text;  ///< own text (drawn after the background, before children)
    std::string action; ///< sent by Activate (click, Enter, gamepad A) - "start", "settings", ...
    std::string inlineStyle; ///< CSS declarations from style="..." (applied after the rules)
    /// Every HTML attribute as written ("name" -> value, "" for a bare attribute), read by attribute selectors.
    std::vector<std::pair<std::string, std::string>> attributes;
    /// A generated box: 1 = ::before (first child), 2 = ::after (last child). Created by ComputeStyles when a
    /// matching ::before / ::after rule declares content; styled by that rule, invisible without one.
    std::uint8_t pseudo = 0;
    bool focusable = false; ///< buttons, inputs; Tab / arrows / D-pad move between them
    /// Bound engine setting ("audio.music", Settings.hpp): the node shows its value; left/right change it, activate
    /// toggles / cycles (UiModule does this).
    std::string setting;
    /// Bound input binding (rebinding, IInput): "Action#0" / "Action#1" show that slot's key or button ("-" when
    /// empty); activating listens for the next press and stores it there (Escape cancels). "Action#reset" resets
    /// the action to the game's defaults, "*#reset" all actions. UiModule does this.
    std::string binding;
    /// <img src="game://ui/logo.png">: the image fills the content box; its natural size (CSS px = texels) is the
    /// content size, scaled with the aspect kept when only width or height is set. UiModule loads it.
    std::string src;
    TextureId image{};
    Vec2 imageSize{};
    std::shared_ptr<MediaState> media; ///< timed / embedded elements (UpdateMedia)
    std::string backgroundSrc;   ///< the url of the style's image layer that backgroundImage holds (UiModule)
    TextureId backgroundImage{};
    Vec2 backgroundImageSize{};
    /// Localised text: the node's text is the message with this id (Fluent; "menu-start" or "menu-start.tooltip"),
    /// refreshed every frame so a language change shows at once (UiModule does this).
    std::string l10n;
    // state (set by Document's input handling, read by :hover / :focus / :active rules)
    bool hovered = false, focused = false, pressed = false;
    // tree
    NodeId parent = kNoNode;
    std::vector<NodeId> children;
    // results
    Style style;   ///< computed by Document::ComputeStyles
    Rect box{};    ///< border box in canvas px, after Layout
    std::vector<std::string> lines; ///< wrapped text, after Layout
    /// Normal flow (standards mode): a text node's pieces on each line it reaches, or an inline element's box on
    /// each line (text empty), after Layout. Text nodes have tag "#text".
    struct Fragment { std::string text; Rect rect; };
    std::vector<Fragment> fragments;
    float flowBaseline = -1;
    Vec2 staticPos{-1e9f, -1e9f}; ///< (standards mode) an absolute box's static position: where the flow would have put it
    Vec2 userSize{-1, -1};   ///< resize: the size the user dragged to (overrides width / height)
    bool vertical = false;   ///< laid out in a sideways box (writing-mode): drawn turned 90 degrees about its centre
    /// <input> / <textarea>: the editable text (caret, selection, undo) - the value is edit->Text(). Shared so
    /// Node stays copyable; each field owns its own.
    std::shared_ptr<TextEdit> edit;
    /// Transition / animation state (Document::ComputeStyles). Shared so Node stays copyable.
    struct Animated {
        PaintProps target, from, shown;
        bool has = false;
        double transitionStart = -1;
        std::uint32_t mask = ~0u;
        std::string name;
        double animationStart = 0, lastTime = 0;
    };
    std::shared_ptr<Animated> anim;
    std::string placeholder; ///< shown dimmed while the field is empty
    int rows = 1;            ///< visible lines (textarea rows="")
    float scrollX = 0;       ///< fields: horizontal scroll that keeps the caret visible
    float scrollY = 0;   ///< Overflow::Scroll: how far the content is scrolled up (px; clamped by Layout)
    float scrollMax = 0; ///< after Layout: content height beyond the box (0 = nothing to scroll)
};

/// Text metrics in canvas px: width of `text` at `fontSize`, and the line height. The default (no renderer) assumes
/// 0.55 em per character - enough for tests and headless layout.
struct TextMeasure {
    std::function<float(std::string_view text, float fontSize)> width;
    float lineHeight = 1.2f; ///< multiple of fontSize
    /// Optional: width in a given font (Document::SetFontResolver's fonts); MeasureWith sets it.
    std::function<float(std::string_view text, float fontSize, const Font* font)> fontWidth;
    float Width(std::string_view text, float fontSize, const Font* font = nullptr) const {
        if (font && fontWidth) { return fontWidth(text, fontSize, font); }
        return width ? width(text, fontSize) : 0.55f * fontSize * float(text.size());
    }
};

/// font-variant: small-caps: runs of `text`, lower-case ASCII letters upper-cased with small = true (drawn at
/// kSmallCaps of the size), everything else as written.
inline constexpr float kSmallCaps = 0.7f;
template <typename F>
void SmallCapsRuns(std::string_view text, F&& fn) {
    std::string run;
    bool small = false;
    for (char c : text) {
        const bool lower = c >= 'a' && c <= 'z';
        if (!run.empty() && lower != small) { fn(std::string_view(run), small), run.clear(); }
        small = lower;
        run += lower ? char(c - 32) : c;
    }
    if (!run.empty()) { fn(std::string_view(run), small); }
}

class Document {
public:
    Document();
    NodeId Root() const noexcept { return 0; }
    /// A child at the end of `parent`'s children.
    NodeId Add(NodeId parent, std::string tag, std::string text = {});
    /// Removes every child of `id` (and their subtrees). Their slots are reused by later Add() calls, so ids of
    /// removed nodes must not be kept.
    void ClearChildren(NodeId id);
    /// Where the pointer was last seen (PointerMove / Down / Drag / Up), canvas px.
    Vec2 PointerPosition() const noexcept { return m_pointerPos; }
    Node& operator[](NodeId id) { return m_nodes[id]; }
    const Node& operator[](NodeId id) const { return m_nodes[id]; }
    std::size_t Size() const noexcept { return m_nodes.size(); }
    NodeId FindById(std::string_view id) const;

    /// CSS rules for the whole document (Markup.hpp parses them); later rules and more specific selectors win.
    void AddStyleSheet(std::string_view css);
    /// Cascade: defaults per tag, then matching rules by specificity, then inline styles; inherited properties
    /// (color, font-size, text-align) flow down. Run after changing classes, state or rules (Layout does it).
    void ComputeStyles();
    /// @media prefers-color-scheme ("light" by default) and prefers-reduced-motion.
    void SetColorScheme(bool dark) noexcept { m_darkScheme = dark, m_styleInputsValid = false; }
    void SetReducedMotion(bool reduce) noexcept { m_reducedMotion = reduce, m_styleInputsValid = false; }
    /// Whether a media query list ("screen and (min-width: 600px), print") matches the current viewport and settings.
    bool MediaMatches(std::string_view query) const;
    /// Loads @import / <link rel="stylesheet"> sheets: (absolute url) -> text, or nullopt. Relative urls resolve against
    /// the base (the document's own url). Without a loader they are reported unsupported.
    void SetStyleSheetLoader(std::function<std::optional<std::string>(const std::string& url)> loader, std::string base = {}) {
        m_sheetLoader = std::move(loader), m_baseUrl = std::move(base);
    }
    /// Adds the sheet at `url` (relative to the base) through the loader; false when it cannot be read.
    bool ImportStyleSheet(std::string_view url);
    /// @font-face rules seen: family -> its src urls (the font resolver can load them).
    struct FontFace { std::string family, src; int weight = 400; bool italic = false; };
    const std::vector<FontFace>& FontFaces() const noexcept { return m_fontFaces; }
    /// ComputeStyles skips the cascade while nothing it reads changed (rules, viewport, ids / classes / attributes /
    /// style attributes / states / tree shape): call this after changing something else it depends on.
    void InvalidateStyles() noexcept { m_styleInputsValid = false, m_layoutValid = false; }
    /// Layout is skipped while nothing it reads changed (styles, text, fields, scroll, image sizes, viewport, the text
    /// measure); call this after changing something else it depends on (e.g. a font finished loading).
    void InvalidateLayout() noexcept { m_layoutValid = false; }
    // ---- media and the timeline (the scene orchestration a code-less frontend drives)
    /// Where <video> / <audio> / <model> / <splat> / <canvas view="x"> (tag "view:x") get their players. UiModule
    /// passes the engine's; tests pass their own.
    void SetEmbeds(EmbedRegistry* embeds) noexcept { m_embeds = embeds; }
    /// Advances the timeline by `dt` seconds: begins / ends timed elements (begin="2s", begin="intro.end+0.5s",
    /// end=..., dur=..., fill="freeze"), updates the embedded players and their textures. Call once a frame before
    /// Layout (UiModule does).
    void UpdateMedia(float dt);
    double TimelineTime() const noexcept { return m_timeline; }
    /// The game is paused: players hold (sound stops too) without changing what is "playing". UiModule sets it when
    /// the game clock stands still.
    void SetMediaPaused(bool paused) noexcept { m_mediaPaused = paused; }
    /// Back to time 0: every timed element waits for its begin again.
    void RestartTimeline();
    /// Playback commands (node or element id). Begin / End start or stop an element on the timeline now (also
    /// elements with begin="indefinite"); Play / Pause / Seek drive media.
    bool Play(NodeId id);
    bool Pause(NodeId id);
    bool Seek(NodeId id, double seconds);
    bool SetMediaVolume(NodeId id, float volume);
    bool Begin(NodeId id);
    bool End(NodeId id);
    /// The same as text, for scripts: "play intro", "pause intro", "seek intro 12.5", "volume music 0.4",
    /// "mute music", "unmute music", "loop music on", "begin alice", "end alice", "restart". False if not understood.
    bool Command(std::string_view line);
    struct TimelineEvent {
        NodeId node = kNoNode;
        std::string id;      ///< the element's id
        std::string kind;    ///< "begin", "end", "ended" (media finished), "error"
        double time = 0;     ///< timeline time it happened
        std::string detail;  ///< error text
    };
    std::vector<TimelineEvent> TakeTimelineEvents() { return std::exchange(m_timelineEvents, {}); }
    /// Styles + flex layout of the tree into `viewport` (canvas px, e.g. 1920x1080).
    void Layout(Vec2 viewport, const TextMeasure& measure = {});
    /// Standards mode (LoadHtml turns it on for <!DOCTYPE html>): browser defaults - text in its own nodes in document
    /// order, div / p block, span / b inline, normal flow with margin collapsing and line boxes. Off (the default):
    /// every element is a flex container, as game UI built in code expects.
    void SetStandardsMode(bool on) noexcept { m_standards = on; }
    bool StandardsMode() const noexcept { return m_standards; }

    // ---- text fields
    /// A field node (input / textarea) with its editing state; `multiline` for textarea.
    NodeId AddField(NodeId parent, std::string value = {}, bool multiline = false);
    /// The focused field's editor (null when the focus is not on a field).
    TextEdit* FocusedEdit() noexcept;
    /// Value of the field with this id ("" if none).
    std::string Value(std::string_view id) const;
    void SetValue(std::string_view id, std::string value);
    /// Drag after PointerDown on a field: extends its selection to `p`.
    void PointerDrag(Vec2 p);
    /// Double click on a field: selects the word under `p`.
    void PointerDoubleClick(Vec2 p);
    /// Caret blink clock (seconds; UiModule sets it). Editing or moving the caret shows it solid again.
    void SetTime(double seconds) noexcept { m_time = seconds; } ///< (also the clock of CSS transitions and animations)
    bool Animating() const; ///< a CSS transition or animation is running
    void CaretMoved() noexcept { m_caretTime = m_time; }

    // ---- input (positions in canvas px). Each returns the action of a node that was activated, or "".
    std::string PointerMove(Vec2 p);
    std::string PointerDown(Vec2 p);
    std::string PointerUp(Vec2 p);
    /// The node the last PointerUp clicked (pressed and released inside), once; kNoNode otherwise.
    NodeId TakeClicked() noexcept { const NodeId c = m_clicked; m_clicked = kNoNode; return c; }
    /// Keyboard / gamepad: move focus to the next / previous focusable node in tree order (Tab, Shift+Tab), or to the
    /// nearest one in a direction (arrows, D-pad).
    void FocusNext(bool backwards = false);
    void FocusDirection(Vec2 direction);
    std::string ActivateFocused();
    NodeId Focused() const noexcept { return m_focused; }
    void SetFocus(NodeId id);
    /// The deepest visible node under `p` (kNoNode outside every box).
    NodeId HitTest(Vec2 p) const;
    /// The laid-out tree as text, one line per box: indent, tag(#id), border box "x,y wxh" (px, 0.1 precision), and
    /// for text nodes their line fragments. For layout tests and debugging.
    std::string DumpLayout() const;
    struct Paint; ///< (drawing) colour filter + opacity, inherited down the tree - Draw.cpp
    /// CSS cursor of the node under p (inherited; "" = default).
    std::string_view CursorAt(Vec2 p) const;
    /// Fonts for font-family / font-weight / font-style: return null for "use the default font" (bold then drawn
    /// faux bold). Called while laying out and drawing.
    void SetFontResolver(std::function<const Font*(std::string_view family, int weight, bool italic)> resolver) { m_fontResolver = std::move(resolver); }
    bool HasFontResolver() const noexcept { return static_cast<bool>(m_fontResolver); }
    /// The @font-face src url for a font-family list ("Title, sans-serif"), weight and style: the closest face of the
    /// first family that has one; "" when no @font-face names it.
    std::string FontFaceUrl(std::string_view families, int weight, bool italic) const;
    /// Mouse wheel over `p`: scrolls the innermost scrollable box under it by `dy` px (positive = down). True if
    /// something scrolled.
    bool Scroll(Vec2 p, float dy);
    /// Scrolls the scrollable ancestors so `id` is visible (keyboard / gamepad focus does this itself).
    void ScrollIntoView(NodeId id);

    /// Draws the tree in canvas space (backgrounds, borders, text). `reference` = the canvas size the px refer to.
    void Draw(IRenderer2D& renderer, Vec2 reference, std::int16_t layer = 200, const Font* font = nullptr) const;
    /// TextMeasure from the renderer's font metrics (debug font, or `font`).
    static TextMeasure MeasureWith(const IRenderer2D& renderer, Vec2 reference, const Font* font = nullptr);

private:
    struct Decl { ///< one declaration, parsed once (CssSyntax): name lower-cased (custom properties as written), value canonical text
        std::string name, value;
        bool important = false;
    };
    struct Rule {
        std::string selector; ///< one complex selector ("menu .item:hover", "a>b")
        std::vector<Decl> declarations;
        int specificity = 0;
        int order = 0;
        std::vector<std::pair<std::string, std::string>> containers; ///< @container (name, condition) around the rule
        std::vector<std::string> media; ///< @media query lists around the rule (all must match; lower-cased text)
        int layer = 1 << 30; ///< @layer: its place in the layer order (unlayered rules: above every layer)
    };
    std::vector<std::string> m_layers; ///< @layer names in the order first seen (the cascade's layer order)
    static const std::vector<Rule>& UserAgentRules(bool standards); ///< kUserAgentCss (+ the HTML defaults in standards mode), parsed once
    struct GridSolution { std::vector<float> cols, rows; struct Place { int col, row, colSpan, rowSpan; }; std::vector<Place> places; };
    GridSolution SolveGrid(NodeId id, const std::vector<NodeId>& kids, float width, float height, const TextMeasure& measure);
    void LayoutGrid(NodeId id, const std::vector<NodeId>& kids, Rect content, float height, const TextMeasure& measure);
    void Animate(Node& n, Style& st);
    std::vector<std::pair<std::string, std::vector<std::pair<float, std::vector<Decl>>>>> m_keyframes; ///< @keyframes name -> (offset, declarations)
    Vec2 m_viewport{};
    void LayoutNode(NodeId id, const TextMeasure& measure);
    // ---- normal flow (standards mode; Document.cpp "normal flow")
    struct Strut { float pos = 0, neg = 0; void Add(float m) { if (m > 0) { pos = std::max(pos, m); } else { neg = std::min(neg, m); } } float Value() const { return pos + neg; } };
    bool m_standards = false;
    mutable NodeId m_skipEffects = kNoNode; ///< drawing a copy of this node's subtree (blur / shadow / mask strips)
    mutable std::uint8_t m_blend = 0;       ///< the mix-blend-mode being drawn
    NodeId m_resizing = kNoNode;            ///< the element whose resize grip is being dragged
    Vec2 m_resizeFrom{}, m_resizeSize{};
    NodeId m_orthoBusy = kNoNode; ///< writing-mode: the orthogonal root being laid out in its sideways box
    bool Orthogonal(NodeId id) const;
    void SwapAxes(NodeId id);
    struct FloatBox { Rect rect; bool left; }; ///< a float's margin box in its block formatting context
    std::vector<FloatBox>* m_floats = nullptr; ///< the floats of the block formatting context being laid out
    std::pair<float, float> FloatBand(float top, float bottom, float x0, float x1) const; ///< the line space beside the floats
    bool InFlow(NodeId c) const;
    bool BlockLevel(NodeId c) const;
    bool TextInChild(const Node& n) const;
    bool FlowContainer(NodeId c) const;
    bool CollapsesTop(NodeId c) const;
    bool CollapsesBottom(NodeId c) const;
    Strut TopStrut(NodeId c) const;
    Strut LayoutFlow(NodeId id, bool topAbsorbed, float& contentHeight, const TextMeasure& measure, bool sizeSelf = true, bool newContext = false);
    void LayoutAbsolute(NodeId id, const TextMeasure& measure);
    struct TableGrid; ///< (Document.cpp: rows, cells and their columns)
    void BuildTable(NodeId id, TableGrid& g) const;
    std::vector<float> TableColumns(NodeId id, const TableGrid& g, float available, bool fixedWidth, float& tableWidth, const TextMeasure& measure);
    float LayoutTable(NodeId id, float width, const TextMeasure& measure); ///< lays out at this border-box width, returns the height
    float TableIntrinsicWidth(NodeId id, bool maxContent, const TextMeasure& measure);
    float LayoutInline(NodeId id, const std::vector<NodeId>& run, float x, float y, float width, const TextMeasure& measure);
    float FlowIntrinsicWidth(NodeId id, bool maxContent, const TextMeasure& measure);
    float InlineRunWidth(const std::vector<NodeId>& run, bool maxContent, const TextMeasure& measure);
    void Translate(NodeId id, Vec2 by);
    void DrawNode(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font, NodeId id, const Paint& paint, int depth, int zBase) const;
    void DrawEffects(IRenderer2D& r, Vec2 reference, std::int16_t layer, const Font* font, NodeId id, const Paint& paint, int depth, int zBase) const;
    bool InsideClipShape(NodeId id, Vec2 p) const;
    NodeId ResizeGripAt(Vec2 p) const;
    void DrawLines(IRenderer2D& r, Vec2 reference, const Font* font, const Node& n, std::int16_t layer, const Paint& paint) const;
    void DrawBox(IRenderer2D& r, Vec2 reference, const Node& n, std::int16_t layer, const Paint& paint) const;
    const Font* NodeFont(const Style& st) const { return m_fontResolver && (!st.fontFamily.empty() || st.fontWeight != 400 || st.italic) ? m_fontResolver(st.fontFamily, st.fontWeight, st.italic) : nullptr; }
    float TextWidth(const Style& st, std::string_view text, const TextMeasure& measure) const;
    float LineHeight(const Style& st) const { return st.lineHeightPx > 0 ? st.lineHeightPx : st.fontSize * (st.lineHeight > 0 ? st.lineHeight : m_measure.lineHeight); }
    std::vector<std::string> WrapText(const Style& st, std::string_view text, float maxWidth, const TextMeasure& measure) const;
    NodeId HitNode(NodeId id, Vec2 p) const;
    Vec2 ContentSize(NodeId id, float availableWidth, const TextMeasure& measure);
    bool Matches(NodeId id, std::string_view selector) const;
    std::vector<Node> m_nodes;
    std::vector<Rule> m_rules;
    struct RuleIndex; ///< rules bucketed by their last compound's id / class / tag + ancestor Bloom hashes (Document.cpp)
    std::shared_ptr<const RuleIndex> m_ruleIndex; ///< built on the first restyle after AddStyleSheet
    std::vector<std::array<std::uint64_t, 2>> m_bloom; ///< per node: the ids / classes / tags of its ancestors (a 128-bit Bloom filter)
    std::vector<std::pair<std::string, std::vector<Decl>>> m_inlineCache; ///< per node: the style attribute, parsed
    bool m_darkScheme = false, m_reducedMotion = false;
    std::function<std::optional<std::string>(const std::string&)> m_sheetLoader;
    std::string m_baseUrl;
    int m_importDepth = 0;
    std::vector<FontFace> m_fontFaces;
    std::vector<std::pair<std::string, std::string>> m_propertyInitial; ///< @property --name initial-value
    std::uint64_t m_rulesVersion = 0, m_styleInputs = 0; ///< restyle skipped while StyleInputs() is unchanged
    bool m_styleInputsValid = false;
    std::uint64_t StyleInputs() const;
    std::uint64_t m_styleGeneration = 0, m_layoutGeneration = ~0ull, m_layoutInputs = 0; ///< restyles so far; LayoutInputs() after the last layout
    bool m_layoutValid = false;
    std::uint64_t LayoutInputs(Vec2 viewport, const TextMeasure& measure) const;
    void LayoutAll(Vec2 viewport, const TextMeasure& measure);
    float HeightBase(NodeId id) const;
    void ResolveGeneratedContent();
    bool ContainerMatches(NodeId id, const Rule& r) const;
    mutable Vec2 m_queryBox{-1, -1};
    mutable std::vector<std::pair<NodeId, Vec2>> m_containerSizes;
    NodeId m_multicolBusy = kNoNode;
    EmbedRegistry* m_embeds = nullptr;
    bool m_mediaPaused = false;
    NodeId m_mediaPressed = kNoNode;
    double m_timeline = 0;
    std::size_t m_mediaScanned = 0;
    std::vector<TimelineEvent> m_timelineEvents;
    void ScanMedia();
    bool ResolveTime(std::string_view spec, NodeId self, double& out) const;
    void MediaPointer(NodeId id, Vec2 p, bool down, bool pressed, bool released, float wheel);
    Strut LayoutColumns(NodeId id, bool topAbsorbed, float& contentHeight, const TextMeasure& measure, bool sizeSelf, bool newContext);
    bool HeightAuto(NodeId id) const;
    std::size_t FieldIndexAt(NodeId id, Vec2 p) const;
    void DrawField(IRenderer2D& r, Vec2 reference, const Font* font, NodeId id, std::int16_t layer, const Paint& paint) const;
    Color m_canvasBackground{0, 0, 0, 0}; ///< standards mode: the html / body background, painted over the whole canvas
    mutable Vec2 m_xfXx{1, 0}, m_xfYy{0, 1}, m_xfOffset{}; ///< the transform being drawn: columns of the linear part + translation (px -> px)
    float m_rootFontSize = 32; ///< rem resolves against the root's computed font size (updated by ComputeStyles)
    NodeId m_focused = kNoNode, m_pressed = kNoNode, m_clicked = kNoNode;
    Vec2 m_pointerPos{};
    std::vector<NodeId> m_freeNodes; ///< slots of removed nodes (ClearChildren)
    TextMeasure m_measure;
    std::function<const Font*(std::string_view, int, bool)> m_fontResolver;
    double m_time = 0, m_caretTime = 0;
};

} // namespace macro::ui

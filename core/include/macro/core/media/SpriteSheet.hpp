#pragma once
// Sprite sheets: cut a sheet into frames (a grid, or the islands of opaque pixels), pack images into an atlas
// (MaxRects, with trimming, padding and edge extrusion against bleeding), and read the JSON that Aseprite and
// TexturePacker export (frames, per-frame durations, tags) into clips the render module plays (SpriteClip).

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/Math.hpp"
#include "macro/core/media/ImageOps.hpp"

namespace macro::sprites {

using image::PixelRect;

// --- cutting --------------------------------------------------------------------------------------------------------
struct GridOptions {
    int cellWidth = 16, cellHeight = 16;
    int marginX = 0, marginY = 0;   ///< border around the whole grid
    int spacingX = 0, spacingY = 0; ///< gap between cells
    bool skipEmpty = true;          ///< leave out fully transparent cells
};
/// Cells in reading order (rows top to bottom, left to right).
std::vector<PixelRect> CutGrid(const ImageRgba8& sheet, const GridOptions& options);

struct IslandOptions {
    std::uint8_t alphaThreshold = 0; ///< a pixel is part of a sprite when its alpha is above this
    int mergeDistance = 1;           ///< islands whose boxes come within this many pixels become one (a sword and its hand)
    int minArea = 4;                 ///< boxes smaller than this (in pixels) are dropped as specks
};
/// One box per sprite: 8-connected opaque regions, merged when close; in reading order (rows found by vertical overlap).
std::vector<PixelRect> CutIslands(const ImageRgba8& sheet, const IslandOptions& options = {});

/// The cell size of a grid sheet guessed from fully transparent rows / columns between the sprites (0 when none).
struct GridGuess { int cellWidth = 0, cellHeight = 0, columns = 0, rows = 0; };
GridGuess GuessGrid(const ImageRgba8& sheet);

// --- packing --------------------------------------------------------------------------------------------------------
/// MaxRects bin packer (best short side fit): free space kept as maximal rectangles.
class RectPacker {
public:
    RectPacker(int width, int height) { Reset(width, height); }
    void Reset(int width, int height);
    /// Space for w x h, or nothing when it does not fit.
    std::optional<PixelRect> Insert(int width, int height);
    float Occupancy() const; ///< used area / bin area
    int Width() const { return m_width; }
    int Height() const { return m_height; }

private:
    void Split(const PixelRect& used);
    void Prune();
    int m_width = 0, m_height = 0;
    long long m_used = 0;
    std::vector<PixelRect> m_free;
};

struct AtlasOptions {
    int padding = 2;      ///< transparent pixels between frames
    int extrude = 1;      ///< edge pixels repeated outwards (inside the padding) so filtering never samples a neighbour
    bool trim = true;     ///< cut transparent borders (the frame remembers where it was)
    int maxSize = 4096;   ///< largest atlas side
    bool powerOfTwo = true;
};
struct AtlasFrame {
    PixelRect rect;           ///< where the (trimmed) pixels are in the atlas
    int offsetX = 0, offsetY = 0; ///< where they were in the source image (trim)
    int sourceWidth = 0, sourceHeight = 0;
    Rect uv;                  ///< rect in 0..1 atlas coordinates
};
struct Atlas {
    ImageRgba8 image;
    std::vector<AtlasFrame> frames; ///< one per input image, same order
    bool complete = true;           ///< false when something did not fit in maxSize (its frame is empty)
};
/// Packs the images into the smallest atlas it finds (growing from a square estimate).
Atlas BuildAtlas(const std::vector<ImageRgba8>& images, const AtlasOptions& options = {});

// --- clips (playback data) ----------------------------------------------------------------------------------------
enum class PlayDirection : std::uint8_t { Forward, Reverse, PingPong };
struct ClipFrame {
    Rect uv;                         ///< in the sheet texture (0..1)
    float duration = 0.1f;           ///< seconds
    Vec2 size{1, 1};                 ///< the frame's pixels / the clip's largest source size (for trimmed frames)
    Vec2 offset{0, 0};               ///< trim offset (from the top-left) as a fraction of the source size
};
struct Clip {
    std::string name;
    std::vector<ClipFrame> frames;
    PlayDirection direction = PlayDirection::Forward;
    float Length() const;            ///< one pass, seconds (a ping-pong cycle is longer: see FrameAt)
    /// The frame index shown `time` seconds in (looping or held on the last frame).
    std::size_t FrameAt(double time, bool loop) const;
};
struct SheetData {
    int width = 0, height = 0;       ///< texture size the JSON names
    std::string imageName;           ///< meta.image
    std::vector<ClipFrame> frames;   ///< every frame, file order
    std::vector<std::string> frameNames;
    std::vector<Clip> clips;         ///< one per tag (Aseprite frameTags), or one "default" clip of every frame
    const Clip* Find(std::string_view name) const;
};
/// Aseprite / TexturePacker JSON (hash or array of frames). Null on a file it cannot read (message in *error).
std::optional<SheetData> ParseSheetJson(std::string_view json, std::string* error = nullptr);
/// A clip for frames cut from a sheet image (CutGrid / CutIslands), all with the same duration.
Clip MakeClip(std::string name, const std::vector<PixelRect>& cells, int sheetWidth, int sheetHeight, float frameSeconds = 0.1f);

} // namespace macro::sprites

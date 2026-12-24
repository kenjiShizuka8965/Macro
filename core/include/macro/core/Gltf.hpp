#pragma once
// glTF 2.0 import (.gltf + .bin + images, or a single .glb) into plain arrays the renderers upload.
// Supported: meshes (positions, normals, tangents, UV0/UV1, colours, joints, weights, indices; any component type
// incl. normalized / KHR_mesh_quantization; sparse accessors; byte strides), materials (metallic-roughness PBR:
// factors + base colour / metal-rough / normal / occlusion / emissive textures, alpha modes, double-sided,
// KHR_materials_emissive_strength), images (embedded, data: URIs, external files), samplers, node hierarchy (TRS or
// matrix), cameras, skins, animations (LINEAR / STEP / CUBICSPLINE on translation, rotation, scale, morph weights).
// Morph targets (blendshapes): POSITION / NORMAL deltas per target, names from mesh.extras.targetNames, weights
// on nodes (animated by "weights" channels). KHR_lights_punctual (Model::lights, Node::light), KHR_texture_transform
// (baked into UVs), EXT_texture_webp / EXT_texture_avif / KHR_texture_basisu (Texture::image, with the core image as
// fallbackImage), Draco and meshopt compression. Not supported (reported in `warnings`): TANGENT deltas, other extensions.
//
//   auto bytes = files.ReadBytes(Uri("game://models/car.glb"));
//   gltf::Model model;
//   std::string error;
//   if (!gltf::Load(*bytes, [&](std::string_view rel) { return files.ReadBytes(Uri("game://models/" + std::string(rel))); }, model, &error)) ...
//   gltf::UpdateWorld(model);                       // world matrices from the node hierarchy
//   gltf::Animate(model, model.animations[0], t);   // poses nodes at time t
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "macro/core/FileSystem.hpp"
#include "macro/core/Math3D.hpp"
#include "macro/core/PbrExtensions.hpp"

namespace macro::gltf {

/// One morph target (blendshape) of a primitive: per-vertex offsets added with the target's weight.
struct MorphTarget {
    std::vector<Vec3> positions, normals; ///< deltas, POSITION's count (normals empty when absent)
};

struct Primitive {
    std::vector<Vec3> positions, normals;
    std::vector<Vec4> tangents;           ///< xyz + handedness w
    std::vector<Vec2> uv0, uv1;
    std::vector<Vec4> colors;             ///< linear RGBA (RGB inputs get alpha 1)
    std::vector<std::array<std::uint16_t, 4>> joints;
    std::vector<Vec4> weights;
    std::vector<std::uint32_t> indices;   ///< triangle list (strips / fans are converted); generated when absent
    /// POINTS, or LINES / LINE_LOOP / LINE_STRIP (as a line list in `indices`); tangents and normals not generated.
    enum class Topology : std::uint8_t { Triangles, Lines, Points };
    Topology topology = Topology::Triangles;
    std::vector<MorphTarget> targets;
    int material = -1;
    Aabb bounds;
    /// KHR_materials_variants: (variant, material) pairs; the variant's material replaces `material` when chosen.
    std::vector<std::pair<int, int>> variants;
};

struct Mesh {
    std::string name;
    std::vector<Primitive> primitives;
    std::vector<float> weights;           ///< default morph weights (one per target)
    std::vector<std::string> targetNames; ///< extras.targetNames (Blender, VRoid, ...); empty when absent
};

struct Image {
    std::string name, uri, mimeType;
    ByteBuffer bytes; ///< the encoded file (PNG / JPEG / ...), decoded by the renderer's image loader
};

struct Sampler {
    enum class Filter : std::uint8_t { Linear, Nearest };
    enum class Wrap : std::uint8_t { Repeat, ClampToEdge, MirroredRepeat };
    Filter magFilter = Filter::Linear, minFilter = Filter::Linear;
    bool mipmaps = true;
    Wrap wrapS = Wrap::Repeat, wrapT = Wrap::Repeat;
};

struct Texture {
    int image = -1, sampler = -1; ///< sampler -1 = the default (linear, repeat, mipmaps)
    /// The core `source` when an image extension (EXT_texture_webp / EXT_texture_avif / KHR_texture_basisu) named a
    /// preferred `image`: a loader whose codecs cannot decode `image` uses this one (-1 = none).
    int fallbackImage = -1;
};

struct TextureRef {
    int texture = -1, uvSet = 0;
    float scale = 1.0f; ///< normal scale or occlusion strength
    /// KHR_texture_transform (uv' = translate(offset) * rotate(rotation) * scale(uvScale) * uv). Load bakes it into
    /// the primitives' UVs (one transform per UV set and material; see `warnings` when textures disagree).
    bool transformed = false;
    Vec2 offset{0, 0}, uvScale{1, 1};
    float rotation = 0.0f;
};

struct Material {
    enum class Alpha : std::uint8_t { Opaque, Mask, Blend };
    std::string name;
    Vec4 baseColor{1, 1, 1, 1};
    float metallic = 1.0f, roughness = 1.0f;
    Vec3 emissive{};              ///< emissiveFactor * emissiveStrength
    float emissiveStrength = 1.0f; ///< KHR_materials_emissive_strength (already in `emissive`)
    TextureRef baseColorTexture, metallicRoughnessTexture, normalTexture, occlusionTexture, emissiveTexture;
    Alpha alphaMode = Alpha::Opaque;
    float alphaCutoff = 0.5f;
    bool doubleSided = false, unlit = false;
    /// KHR_materials_* factors: clearcoat, sheen, specular, ior, transmission, volume, diffuse_transmission;
    /// iridescence, anisotropy and dispersion are approximated (not drawn).
    PbrExtensions ext;
    /// The extensions' textures (channels as in PbrTextureSet); their factors are in `ext`.
    struct ExtensionTextures {
        TextureRef clearcoat, clearcoatRoughness, clearcoatNormal, sheenColor, sheenRoughness, specular, specularColor, transmission, thickness;
    } extTextures;
    /// KHR_materials_pbrSpecularGlossiness: the specular-glossiness texture (specular .rgb, glossiness .a) and factors.
    /// Model loaders convert it to metallic-roughness (baseColor / metallic / roughness above hold the factor estimate).
    TextureRef specularGlossinessTexture;
    Vec4 diffuseFactor{1, 1, 1, 1}; ///< the file's diffuseFactor (baseColor holds the converted factors)
    Vec3 specularFactor{1, 1, 1};
    float glossiness = 1.0f;
    bool specularGlossiness = false;
};

/// KHR_lights_punctual. Directional lights shine down the node's -Z; spots too, from the node's position.
struct Light {
    enum class Type : std::uint8_t { Directional, Point, Spot };
    std::string name;
    Type type = Type::Point;
    Vec3 color{1, 1, 1};      ///< linear RGB
    float intensity = 1.0f;   ///< directional: lux; point / spot: candela
    float range = 0.0f;       ///< 0 = unlimited
    float innerCone = 0.0f, outerCone = 0.7853982f; ///< spot half-angles, radians
};

struct Camera {
    std::string name;
    bool perspective = true;
    float yfov = 0.8f, aspect = 0.0f, znear = 0.1f, zfar = 1000.0f; ///< aspect 0 = the viewport's
    float xmag = 1.0f, ymag = 1.0f;                                   ///< orthographic half sizes
};

struct Node {
    std::string name;
    int parent = -1, mesh = -1, skin = -1, camera = -1, light = -1; ///< light: KHR_lights_punctual
    std::vector<int> children;
    Vec3 translation{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
    std::vector<float> weights; ///< morph weights of its mesh: node.weights, else the mesh's; animated
    /// EXT_mesh_gpu_instancing: the mesh drawn once per transform (relative to the node), instead of once.
    std::vector<Mat4> instances;
    Mat4 world; ///< UpdateWorld fills it
};

struct Skin {
    std::string name;
    std::vector<int> joints;        ///< node indices
    std::vector<Mat4> inverseBind;  ///< one per joint (identity when absent)
    int skeleton = -1;
};

struct AnimationSampler {
    enum class Interpolation : std::uint8_t { Linear, Step, CubicSpline };
    std::vector<float> times;
    std::vector<float> values; ///< components per key (x3 for CUBICSPLINE: in-tangent, value, out-tangent)
    int components = 0;
    Interpolation interpolation = Interpolation::Linear;
};

struct AnimationChannel {
    /// Translation..Weights: node paths. The rest: KHR_animation_pointer targets of `index` (a material, light or
    /// camera) - Model3D::Animate copies animated material values into its Material3Ds.
    enum class Path : std::uint8_t { Translation, Rotation, Scale, Weights, BaseColor, Emissive, Metallic, Roughness, AlphaCutoff,
                                     EmissiveStrength, LightColor, LightIntensity, LightRange, SpotInner, SpotOuter, CameraYfov };
    int node = -1, sampler = -1;
    Path path = Path::Translation;
    int index = -1; ///< pointer targets: the material / light / camera
};

struct Animation {
    std::string name;
    std::vector<AnimationChannel> channels;
    std::vector<AnimationSampler> samplers;
    float duration = 0.0f;
};

struct Model {
    std::vector<Mesh> meshes;
    std::vector<Material> materials;
    std::vector<Texture> textures;
    std::vector<Sampler> samplers;
    std::vector<Image> images;
    std::vector<Node> nodes;
    std::vector<Skin> skins;
    std::vector<Camera> cameras;
    std::vector<Light> lights;           ///< KHR_lights_punctual (placed by nodes' `light`)
    std::vector<Animation> animations;
    std::vector<int> roots;              ///< nodes of the default scene
    std::vector<std::string> variants;   ///< KHR_materials_variants: names (Model3D::SetVariant picks one)
    std::vector<std::string> warnings;   ///< unsupported features met (the rest still loads)
    std::string generator;
};

/// Reads a sibling file named by a relative URI ("textures/wood.png"); nullopt = missing.
using FileReader = std::function<std::optional<ByteBuffer>(std::string_view relativeUri)>;

/// Parses .gltf (JSON) or .glb (binary) bytes. External buffers and images are read through `readFile`
/// (may be empty when everything is embedded). Returns false with `error` set on a broken file.
bool Load(std::span<const std::byte> bytes, const FileReader& readFile, Model& out, std::string* error = nullptr);

/// KHR_materials_pbrSpecularGlossiness -> metallic-roughness for one colour (factors, or one texel of each texture).
struct SpecGlossToMetalRough {
    Vec3 baseColor;
    float metallic = 0.0f, roughness = 1.0f;
};
SpecGlossToMetalRough ConvertSpecGloss(Vec3 diffuse, Vec3 specular, float glossiness);
/// Sets a node's TRS from a local matrix (decomposed; shear is lost).
void SetMatrix(Node& node, const Mat4& local);
/// World matrices for every node (roots downwards).
void UpdateWorld(Model& model);
/// The same with caller-owned scratch (reused, no allocation per call) for per-frame hot paths.
void UpdateWorld(Model& model, std::vector<std::pair<int, Mat4>>& stack, std::vector<char>& done);
/// Bounds of the default scene in world space (call UpdateWorld first; skinned meshes use their bind pose).
Aabb SceneBounds(const Model& model);
/// Poses the animated nodes' TRS at `time` seconds (wrapped to the animation's duration when `loop`).
void Animate(Model& model, const Animation& animation, float time, bool loop = true);
/// Joint matrices for a skin (world(joint) * inverseBind), relative to the skinned node's world matrix, ready
/// for a vertex shader. Call after UpdateWorld.
void SkinMatrices(const Model& model, int skin, const Mat4& meshWorld, std::vector<Mat4>& out);

} // namespace macro::gltf

#include "GLScene3D.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace macro::gl {

namespace {

/// DrawInstanced copies drawn one by one (GL draws them as separate draws; the gfx renderer instances them).
template <typename Fn> void ForEachCopy(const Draw3D& d, const View3D& view, Fn&& fn) {
    if (d.vat) { return; } // (vertex-animated crowds: gfx renderer only)
    if (d.instanceCount == 0) { fn(d); return; }
    Draw3D copy = d;
    copy.instanceCount = 0;
    for (std::uint32_t i = 0; i < d.instanceCount && d.firstInstance + i < view.instances.size(); ++i) { copy.world = view.instances[d.firstInstance + i], fn(copy); }
}

// Vertex stage shared by the lit and depth-only programs: optional skinning (4 joints per vertex, joint matrices
// as 3 rows each so 64 joints fit WebGL 2's minimum uniform space; more (up to 256): a 768 x 1 RGBA32F texture).
constexpr const char* kVertex = R"(
layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec4 aTangent;
layout(location = 3) in vec2 aUv;
layout(location = 4) in vec4 aColor;
layout(location = 5) in vec4 aJoints;
layout(location = 6) in vec4 aWeights;
uniform mat4 uModel;
uniform mat4 uViewProjection;
uniform mat4 uShadowMatrix;
uniform vec4 uShadowParams;  // w: normal offset in metres (fragment shader: enabled, texel, depth bias)
uniform vec4 uJoints[192];
uniform int uSkinned;          // 0 none, 1 uJoints, 2 uJointTexture
uniform highp sampler2D uJointTexture;
out vec3 vWorld;
out vec3 vNormal;
out vec4 vTangent;
out vec2 vUv;
out vec4 vColor;
out vec4 vShadow;
mat4 Joint(float index) {
    int i = int(index) * 3;
    if (uSkinned == 2) {
        return transpose(mat4(texelFetch(uJointTexture, ivec2(i, 0), 0), texelFetch(uJointTexture, ivec2(i + 1, 0), 0),
                              texelFetch(uJointTexture, ivec2(i + 2, 0), 0), vec4(0.0, 0.0, 0.0, 1.0)));
    }
    return transpose(mat4(uJoints[i], uJoints[i + 1], uJoints[i + 2], vec4(0.0, 0.0, 0.0, 1.0)));
}
void main() {
    mat4 skin = mat4(1.0);
    if (uSkinned != 0) {
        skin = Joint(aJoints.x) * aWeights.x + Joint(aJoints.y) * aWeights.y + Joint(aJoints.z) * aWeights.z + Joint(aJoints.w) * aWeights.w;
    }
    mat4 model = uModel * skin;
    vec4 world = model * vec4(aPosition, 1.0);
    mat3 normalMatrix = mat3(model); // uniform scale assumed (non-uniform scale bends normals slightly)
    vWorld = world.xyz;
    vNormal = normalize(normalMatrix * aNormal);
    vTangent = vec4(normalize(normalMatrix * aTangent.xyz), aTangent.w);
    vUv = aUv;
    vColor = aColor;
    vShadow = uShadowMatrix * (world + vec4(vNormal * uShadowParams.w, 0.0)); // normal offset: no acne on slopes
    gl_Position = uViewProjection * world;
}
)";

// Metallic-roughness shading: GGX distribution, Smith-Schlick visibility, Schlick Fresnel (Karis 2013, "Real
// Shading in Unreal Engine 4"); hemisphere ambient with an analytic environment BRDF (Karis 2014, mobile);
// ACES fitted tone mapping (Narkowicz 2015); output gamma 2.2 like the 2D pipeline's colours.
constexpr const char* kLitFragment = R"(
in vec3 vWorld;
in vec3 vNormal;
in vec4 vTangent;
in vec2 vUv;
in vec4 vColor;
in vec4 vShadow;
out vec4 FragColor;
uniform vec4 uBaseColor;
uniform vec3 uEmissive;
uniform vec4 uMaterial;   // metallic, roughness, normal scale, occlusion strength
uniform vec4 uFlags;      // has base, metal-rough, normal, occlusion texture
uniform vec4 uFlags2;     // has emissive texture, alpha mode (0 opaque 1 mask 2 blend), cutoff, unlit
uniform vec3 uCameraPos;
uniform vec3 uAmbientSky;
uniform vec3 uAmbientGround;
uniform int uLightCount;
uniform vec4 uLightPos[8];   // xyz, type (0 directional 1 point 2 spot)
uniform vec4 uLightDir[8];   // direction travelled, range
uniform vec4 uLightColor[8]; // rgb * intensity, casts the shadow map (1)
uniform vec4 uLightCone[8];  // cos inner, cos outer
uniform vec4 uShadowParams;  // enabled, texel size, bias
uniform sampler2D uBaseTexture;
uniform sampler2D uMetalRoughTexture;
uniform sampler2D uNormalTexture;
uniform sampler2D uOcclusionTexture;
uniform sampler2D uEmissiveTexture;
uniform highp sampler2DShadow uShadowMap;
uniform vec4 uEnvSh[9];      // image lighting (View3D::Environment): irradiance (rotation and intensity applied)
uniform vec4 uEnvParams;     // cos, sin of the sky's turn, atlas levels (0: hemisphere ambient instead), intensity
uniform vec4 uEnvBlend;      // the next sky's share while crossfading
uniform sampler2D uEnvAtlas;
uniform sampler2D uEnvNext;
const float PI = 3.14159265;
vec2 EnvUv(vec3 d) { // Environment.hpp's equirect mapping, the sky turned about +Y
    float x = d.x * uEnvParams.x - d.z * uEnvParams.y, z = d.x * uEnvParams.y + d.z * uEnvParams.x;
    return vec2(atan(x, -z) / 6.2831853 + 0.5, atan(sqrt(max(x * x + z * z, 0.0)), d.y) / PI);
}
vec3 EnvLevel(sampler2D atlas, vec2 uv, float i, float total) { // level i of the stacked prefiltered atlas (256 wide)
    float scale = exp2(-i), wpx = scale * 256.0, hpx = wpx * 0.5;
    vec2 c = clamp(uv, vec2(0.5 / wpx, 0.5 / hpx), vec2(1.0 - 0.5 / wpx, 1.0 - 0.5 / hpx));
    return textureLod(atlas, vec2(c.x * scale, (1.0 - scale) / total + c.y * scale * 0.5 / total), 0.0).rgb;
}
vec3 EnvRadiance(sampler2D atlas, vec2 uv, float roughness) {
    float levels = uEnvParams.z, lod = clamp(roughness, 0.0, 1.0) * (levels - 1.0), i0 = floor(lod), total = 1.0 - exp2(-levels);
    return mix(EnvLevel(atlas, uv, i0, total), EnvLevel(atlas, uv, min(i0 + 1.0, levels - 1.0), total), lod - i0);
}
vec3 EnvIrradiance(vec3 d) {
    vec3 r = uEnvSh[0].rgb * 0.282095 + uEnvSh[1].rgb * (0.488603 * d.y) + uEnvSh[2].rgb * (0.488603 * d.z) + uEnvSh[3].rgb * (0.488603 * d.x)
           + uEnvSh[4].rgb * (1.092548 * d.x * d.y) + uEnvSh[5].rgb * (1.092548 * d.y * d.z) + uEnvSh[6].rgb * (0.315392 * (3.0 * d.z * d.z - 1.0))
           + uEnvSh[7].rgb * (1.092548 * d.x * d.z) + uEnvSh[8].rgb * (0.546274 * (d.x * d.x - d.y * d.y));
    return max(r, vec3(0.0));
}
vec3 ToLinear(vec3 c) { return pow(c, vec3(2.2)); }
float Shadow() {
    if (uShadowParams.x < 0.5) return 1.0;
    vec3 p = vShadow.xyz / vShadow.w;
    p = p * vec3(0.5, 0.5, 1.0) + vec3(0.5, 0.5, 0.0); // xy -1..1 -> 0..1; z already 0..1
    if (p.x <= 0.0 || p.x >= 1.0 || p.y <= 0.0 || p.y >= 1.0 || p.z >= 1.0) return 1.0;
    float s = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            s += texture(uShadowMap, vec3(p.xy + vec2(x, y) * uShadowParams.y, p.z - uShadowParams.z));
    return s / 9.0;
}
vec3 Aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }
void main() {
    vec4 base = vec4(ToLinear(uBaseColor.rgb), uBaseColor.a) * vec4(ToLinear(vColor.rgb), vColor.a); // authored in sRGB
    if (uFlags.x > 0.5) { vec4 t = texture(uBaseTexture, vUv); base *= vec4(ToLinear(t.rgb), t.a); }
    if (uFlags2.y > 0.5 && uFlags2.y < 1.5) { // mask: mips average alpha down, so far away cut-outs would vanish;
        float a = base.a;                       // scale alpha back up with the mip level (Golus' coverage trick)
        if (uFlags.x > 0.5) {
            vec2 texel = vUv * vec2(textureSize(uBaseTexture, 0));
            vec2 dx = dFdx(texel), dy = dFdy(texel);
            a *= 1.0 + max(0.0, 0.5 * log2(max(dot(dx, dx), dot(dy, dy)))) * 0.25;
        }
        if (a < uFlags2.z) discard;
    }
    if (uFlags2.w > 0.5) { FragColor = vec4(pow(base.rgb, vec3(1.0 / 2.2)), uFlags2.y > 1.5 ? base.a : 1.0); return; }
    float metallic = uMaterial.x, roughness = uMaterial.y;
    if (uFlags.y > 0.5) { vec4 mr = texture(uMetalRoughTexture, vUv); roughness *= mr.g; metallic *= mr.b; }
    roughness = clamp(roughness, 0.045, 1.0);
    vec3 n = normalize(vNormal);
    if (!gl_FrontFacing) n = -n;
    if (uFlags.z > 0.5) {
        vec3 t = normalize(vTangent.xyz - n * dot(n, vTangent.xyz));
        vec3 b = cross(n, t) * vTangent.w;
        vec3 m = texture(uNormalTexture, vUv).xyz * 2.0 - 1.0;
        m.xy *= uMaterial.z;
        n = normalize(mat3(t, b, n) * m);
    }
    vec3 v = normalize(uCameraPos - vWorld);
    float nv = max(dot(n, v), 1e-4);
    vec3 albedo = base.rgb * (1.0 - metallic);
    vec3 f0 = mix(vec3(0.04), base.rgb, metallic);
    float a = roughness * roughness, a2 = a * a;
    float k = (roughness + 1.0) * (roughness + 1.0) / 8.0;
    vec3 color = vec3(0.0);
    for (int i = 0; i < 8; ++i) {
        if (i >= uLightCount) break;
        vec3 l;
        float attenuation = 1.0;
        if (uLightPos[i].w < 0.5) {
            l = -uLightDir[i].xyz;
            if (uLightColor[i].w > 0.5) attenuation = Shadow();
        } else {
            vec3 d = uLightPos[i].xyz - vWorld;
            float dist = length(d);
            l = d / max(dist, 1e-4);
            float r = dist / max(uLightDir[i].w, 1e-4);
            attenuation = clamp(1.0 - r * r * r * r, 0.0, 1.0); // smooth window (Karis 2013)
            attenuation = attenuation * attenuation / (dist * dist + 1.0);
            if (uLightPos[i].w > 1.5) attenuation *= smoothstep(uLightCone[i].y, uLightCone[i].x, dot(-l, uLightDir[i].xyz));
        }
        float nl = max(dot(n, l), 0.0);
        if (nl <= 0.0 || attenuation <= 0.0) continue;
        vec3 h = normalize(l + v);
        float nh = max(dot(n, h), 0.0), vh = max(dot(v, h), 0.0);
        float dterm = a2 / (PI * pow(nh * nh * (a2 - 1.0) + 1.0, 2.0));
        float vis = 1.0 / ((nl * (1.0 - k) + k) * (nv * (1.0 - k) + k) * 4.0);
        vec3 fresnel = f0 + (1.0 - f0) * pow(1.0 - vh, 5.0);
        vec3 specular = dterm * vis * fresnel;
        vec3 diffuse = (1.0 - fresnel) * albedo / PI;
        color += (diffuse + specular) * uLightColor[i].rgb * nl * attenuation * PI;
    }
    // Ambient: sky above, ground below; specular part with the analytic environment BRDF.
    vec3 ambient = mix(uAmbientGround, uAmbientSky, n.y * 0.5 + 0.5);
    vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022), c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 rr = roughness * c0 + c1;
    float a004 = min(rr.x * rr.x, exp2(-9.28 * nv)) * rr.x + rr.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + rr.zw;
    vec3 envSpecular = f0 * ab.x + ab.y;
    float occlusion = 1.0;
    if (uFlags.w > 0.5) occlusion = 1.0 + uMaterial.w * (texture(uOcclusionTexture, vUv).r - 1.0);
    if (uEnvParams.z > 0.5) { // image lighting: irradiance for the diffuse part, the prefiltered sky for the specular
        vec2 uv = EnvUv(reflect(-v, n));
        vec3 radiance = EnvRadiance(uEnvAtlas, uv, roughness);
        if (uEnvBlend.x > 0.0) radiance = mix(radiance, EnvRadiance(uEnvNext, uv, roughness), uEnvBlend.x);
        color += (albedo * EnvIrradiance(n) + envSpecular * radiance * uEnvParams.w) * occlusion;
    } else {
        color += (albedo + envSpecular) * ambient * occlusion;
    }
    vec3 emissive = uEmissive;
    if (uFlags2.x > 0.5) emissive *= ToLinear(texture(uEmissiveTexture, vUv).rgb);
    color += emissive;
    FragColor = vec4(pow(Aces(color), vec3(1.0 / 2.2)), uFlags2.y > 1.5 ? base.a : 1.0);
}
)";

// The sky behind everything (View3D::Environment::drawBackground): one triangle over the view, each pixel's ray looked
// up in the equirect background (crossfading to the next one), tone mapped like the lit pass.
/// Render-scale upscale: a full-screen triangle sampling the low-resolution view bilinearly, with a contrast-adaptive
/// sharpen (RCAS-like: less where the neighbourhood already has contrast).
constexpr const char* kUpscaleVertex = R"(
out vec2 vUv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vUv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";
constexpr const char* kUpscaleFragment = R"(
in vec2 vUv;
out vec4 oColor;
uniform sampler2D uSource;
uniform vec2 uTexel;
void main() {
    vec4 c = texture(uSource, vUv);
    vec3 n = texture(uSource, vUv - vec2(0.0, uTexel.y)).rgb, s = texture(uSource, vUv + vec2(0.0, uTexel.y)).rgb;
    vec3 e = texture(uSource, vUv + vec2(uTexel.x, 0.0)).rgb, w = texture(uSource, vUv - vec2(uTexel.x, 0.0)).rgb;
    vec3 lo = min(min(min(n, s), min(e, w)), c.rgb), hi = max(max(max(n, s), max(e, w)), c.rgb);
    vec3 amount = clamp(min(lo, 1.0 - hi) / max(hi, vec3(1e-4)), 0.0, 1.0) * -0.15;
    oColor = vec4(max((c.rgb + (n + s + e + w) * amount) / (1.0 + amount * 4.0), 0.0), c.a);
}
)";

constexpr const char* kSkyVertex = R"(
uniform mat4 uInverseViewProjection;
out vec3 vRay;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)) * 2.0 - 1.0;
    vec4 far = uInverseViewProjection * vec4(p, 1.0, 1.0), near = uInverseViewProjection * vec4(p, -1.0, 1.0);
    vRay = far.xyz / far.w - near.xyz / near.w;
    gl_Position = vec4(p, 1.0, 1.0);
}
)";
constexpr const char* kSkyFragment = R"(
in vec3 vRay;
out vec4 FragColor;
uniform vec4 uEnvParams; // cos, sin, (unused), intensity
uniform vec4 uEnvBlend;
uniform sampler2D uSky;
uniform sampler2D uSkyNext;
vec3 Aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }
void main() {
    vec3 d = normalize(vRay);
    float x = d.x * uEnvParams.x - d.z * uEnvParams.y, z = d.x * uEnvParams.y + d.z * uEnvParams.x;
    vec2 uv = vec2(atan(x, -z) / 6.2831853 + 0.5, atan(sqrt(max(x * x + z * z, 0.0)), d.y) / 3.14159265);
    vec3 c = textureLod(uSky, uv, 0.0).rgb;
    if (uEnvBlend.x > 0.0) c = mix(c, textureLod(uSkyNext, uv, 0.0).rgb, uEnvBlend.x);
    FragColor = vec4(pow(Aces(c * uEnvParams.w), vec3(1.0 / 2.2)), 1.0);
}
)";

constexpr const char* kDepthFragment = R"(
out vec4 FragColor;
void main() { FragColor = vec4(1.0); }
)";

} // namespace

GLuint GLScene3D::Compile(GLenum type, const std::string& body) {
    const std::string source = (m_api == GraphicsApi::OpenGL33 ? "#version 330 core\n" : "#version 300 es\nprecision highp float;\nprecision highp int;\n") + body;
    const GLuint shader = CreateShader(type);
    const char* text = source.c_str();
    ShaderSource(shader, 1, &text, nullptr);
    CompileShader(shader);
    GLint ok = 0;
    GetShaderiv(shader, COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        GetShaderInfoLog(shader, sizeof(log), nullptr, log);
        m_error = std::string("3D shader: ") + log;
        DeleteShader(shader);
        return 0;
    }
    return shader;
}

GLScene3D::Program GLScene3D::Link(const std::string& vertex, const std::string& fragment) {
    Program p;
    const GLuint vs = Compile(VERTEX_SHADER, vertex), fs = Compile(FRAGMENT_SHADER, fragment);
    if (!vs || !fs) { return p; }
    p.id = CreateProgram();
    AttachShader(p.id, vs);
    AttachShader(p.id, fs);
    LinkProgram(p.id);
    DeleteShader(vs);
    DeleteShader(fs);
    GLint ok = 0;
    GetProgramiv(p.id, LINK_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        GetProgramInfoLog(p.id, sizeof(log), nullptr, log);
        m_error = std::string("3D program: ") + log;
        DeleteProgram(p.id);
        return {};
    }
    auto loc = [&](const char* name) { return GetUniformLocation(p.id, name); };
    p.model = loc("uModel"), p.viewProjection = loc("uViewProjection"), p.joints = loc("uJoints"), p.skinned = loc("uSkinned");
    p.shadowMatrix = loc("uShadowMatrix");
    p.baseColor = loc("uBaseColor"), p.emissive = loc("uEmissive"), p.material = loc("uMaterial"), p.flags = loc("uFlags"), p.flags2 = loc("uFlags2");
    p.cameraPos = loc("uCameraPos"), p.ambientSky = loc("uAmbientSky"), p.ambientGround = loc("uAmbientGround");
    p.lightCount = loc("uLightCount"), p.lightPos = loc("uLightPos"), p.lightDir = loc("uLightDir"), p.lightColor = loc("uLightColor"), p.lightCone = loc("uLightCone");
    p.shadowParams = loc("uShadowParams");
    p.envSh = loc("uEnvSh"), p.envParams = loc("uEnvParams"), p.envBlend = loc("uEnvBlend"), p.inverseViewProjection = loc("uInverseViewProjection");
    const char* samplers[6] = {"uBaseTexture", "uMetalRoughTexture", "uNormalTexture", "uOcclusionTexture", "uEmissiveTexture", "uShadowMap"};
    UseProgram(p.id);
    for (int i = 0; i < 6; ++i) {
        p.samplers[i] = loc(samplers[i]);
        if (p.samplers[i] >= 0) { Uniform1i(p.samplers[i], i); }
    }
    if (const GLint j = loc("uJointTexture"); j >= 0) { Uniform1i(j, 6); }
    for (const auto& [name, unit] : {std::pair{"uEnvAtlas", 7}, {"uEnvNext", 8}, {"uSky", 7}, {"uSkyNext", 8}}) { if (const GLint u = loc(name); u >= 0) { Uniform1i(u, unit); } }
    UseProgram(0);
    return p;
}

bool GLScene3D::Initialize(GraphicsApi api) {
    m_api = api;
    m_lit = Link(kVertex, kLitFragment);
    m_depth = Link(kVertex, kDepthFragment);
    m_sky = Link(kSkyVertex, kSkyFragment); // (0 when it fails: no background, the rest still draws)
    GenVertexArrays(1, &m_skyVao);
    m_splatProgram = Link(kSplatVertex, kSplatFragment);
    m_upscale = Link(kUpscaleVertex, kUpscaleFragment); // (0 when it fails: render scale is then ignored)
    if (m_upscale.id) { m_upscaleTexel = GetUniformLocation(m_upscale.id, "uTexel"), m_upscaleSource = GetUniformLocation(m_upscale.id, "uSource"); }
    m_splats.SetProgram(m_splatProgram.id); // 0 when it failed: splats are then skipped, meshes still draw
    // 1x1 fallbacks so unused samplers always have a texture bound.
    auto pixel = [](GLuint& id, std::uint32_t rgba) {
        GenTextures(1, &id);
        BindTexture(TEXTURE_2D, id);
        TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA8), 1, 1, 0, RGBA, UNSIGNED_BYTE, &rgba);
        TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, static_cast<GLint>(NEAREST));
        TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, static_cast<GLint>(NEAREST));
    };
    pixel(m_white, 0xFFFFFFFFu);
    pixel(m_flatNormal, 0xFFFF8080u); // (0.5, 0.5, 1) little-endian RGBA
    BindTexture(TEXTURE_2D, 0);
    return m_lit.id != 0 && m_depth.id != 0;
}

void GLScene3D::Shutdown() {
    for (auto& [id, mesh] : m_meshes) {
        DeleteVertexArrays(1, &mesh.vao);
        const GLuint buffers[2] = {mesh.vbo, mesh.ibo};
        DeleteBuffers(2, buffers);
    }
    m_meshes.clear();
    if (m_lit.id) { DeleteProgram(m_lit.id); }
    if (m_depth.id) { DeleteProgram(m_depth.id); }
    if (m_splatProgram.id) { DeleteProgram(m_splatProgram.id); }
    if (m_sky.id) { DeleteProgram(m_sky.id); }
    if (m_upscale.id) { DeleteProgram(m_upscale.id), m_upscale = {}; }
    if (m_low.framebuffer) { const GLuint c = m_low.color; DestroyTarget(m_low); DeleteTextures(1, &c); m_low = {}; }
    if (m_skyVao) { DeleteVertexArrays(1, &m_skyVao), m_skyVao = 0; }
    m_splats.Shutdown();
    m_lit = m_depth = m_splatProgram = m_sky = {};
    if (m_shadowFbo) { DeleteFramebuffers(1, &m_shadowFbo); }
    const GLuint textures[4] = {m_shadowTexture, m_white, m_flatNormal, m_jointTexture};
    DeleteTextures(m_jointTexture ? 4 : 3, textures);
    m_shadowFbo = m_shadowTexture = m_white = m_flatNormal = m_jointTexture = 0;
    m_shadowSize = 0;
}

void GLScene3D::CreateMesh(std::uint32_t id, const MeshData& data) {
    DestroyMesh(id);
    Mesh m;
    GenVertexArrays(1, &m.vao);
    GenBuffers(1, &m.vbo);
    GenBuffers(1, &m.ibo);
    BindVertexArray(m.vao);
    BindBuffer(ARRAY_BUFFER, m.vbo);
    BufferData(ARRAY_BUFFER, GLsizeiptr(data.vertices.size() * sizeof(Vertex3D)), data.vertices.data(), STATIC_DRAW);
    BindBuffer(ELEMENT_ARRAY_BUFFER, m.ibo);
    BufferData(ELEMENT_ARRAY_BUFFER, GLsizeiptr(data.indices.size() * sizeof(std::uint32_t)), data.indices.data(), STATIC_DRAW);
    const auto at = [](std::size_t offset) { return reinterpret_cast<const void*>(offset); };
    VertexAttribPointer(0, 3, FLOAT, 0, sizeof(Vertex3D), at(offsetof(Vertex3D, position)));
    VertexAttribPointer(1, 3, FLOAT, 0, sizeof(Vertex3D), at(offsetof(Vertex3D, normal)));
    VertexAttribPointer(2, 4, FLOAT, 0, sizeof(Vertex3D), at(offsetof(Vertex3D, tangent)));
    VertexAttribPointer(3, 2, FLOAT, 0, sizeof(Vertex3D), at(offsetof(Vertex3D, uv)));
    VertexAttribPointer(4, 4, UNSIGNED_BYTE, 1, sizeof(Vertex3D), at(offsetof(Vertex3D, color)));
    VertexAttribPointer(5, 4, UNSIGNED_BYTE, 0, sizeof(Vertex3D), at(offsetof(Vertex3D, joints)));  // 0..255 as floats
    VertexAttribPointer(6, 4, UNSIGNED_BYTE, 1, sizeof(Vertex3D), at(offsetof(Vertex3D, weights))); // 0..1
    for (GLuint a = 0; a < 7; ++a) { EnableVertexAttribArray(a); }
    BindVertexArray(0);
    m.indices = GLsizei(data.indices.size());
    m.mode = data.topology == MeshData::Topology::Lines ? LINES_ : data.topology == MeshData::Topology::Points ? POINTS_ : TRIANGLES;
    m.vertexCount = data.vertices.size();
    m_meshes[id] = m;
}

void GLScene3D::UpdateVertices(std::uint32_t id, std::span<const Vertex3D> vertices) {
    const auto it = m_meshes.find(id);
    if (it == m_meshes.end() || vertices.size() > it->second.vertexCount) { return; } // same count only (indices unchanged)
    BindBuffer(ARRAY_BUFFER, it->second.vbo);
    BufferSubData(ARRAY_BUFFER, 0, GLsizeiptr(vertices.size() * sizeof(Vertex3D)), vertices.data());
    BindBuffer(ARRAY_BUFFER, 0);
}

void GLScene3D::DestroyMesh(std::uint32_t id) {
    const auto it = m_meshes.find(id);
    if (it == m_meshes.end()) { return; }
    DeleteVertexArrays(1, &it->second.vao);
    const GLuint buffers[2] = {it->second.vbo, it->second.ibo};
    DeleteBuffers(2, buffers);
    m_meshes.erase(it);
}

GLScene3D::Target GLScene3D::CreateTarget(GLuint color, int width, int height) {
    Target t;
    t.color = color, t.width = width, t.height = height;
    GenFramebuffers(1, &t.framebuffer);
    GenRenderbuffers(1, &t.depth);
    BindRenderbuffer(RENDERBUFFER, t.depth);
    RenderbufferStorage(RENDERBUFFER, DEPTH_COMPONENT24, width, height);
    BindFramebuffer(FRAMEBUFFER, t.framebuffer);
    FramebufferTexture2D(FRAMEBUFFER, COLOR_ATTACHMENT0, TEXTURE_2D, color, 0);
    FramebufferRenderbuffer(FRAMEBUFFER, DEPTH_ATTACHMENT, RENDERBUFFER, t.depth);
    if (CheckFramebufferStatus(FRAMEBUFFER) != FRAMEBUFFER_COMPLETE) { m_error = "3D view target framebuffer is incomplete"; }
    BindFramebuffer(FRAMEBUFFER, 0);
    BindRenderbuffer(RENDERBUFFER, 0);
    return t;
}

void GLScene3D::DestroyTarget(Target& t) {
    if (t.framebuffer) { DeleteFramebuffers(1, &t.framebuffer); }
    if (t.depth) { DeleteRenderbuffers(1, &t.depth); }
    t = {};
}

void GLScene3D::EnsureShadowMap(int size) {
    if (size == m_shadowSize && m_shadowFbo) { return; }
    if (!m_shadowTexture) { GenTextures(1, &m_shadowTexture); }
    BindTexture(TEXTURE_2D, m_shadowTexture);
    TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(DEPTH_COMPONENT24), size, size, 0, DEPTH_COMPONENT, UNSIGNED_INT, nullptr);
    TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, static_cast<GLint>(LINEAR)); // hardware 2x2 PCF per tap
    TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, static_cast<GLint>(LINEAR));
    TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, static_cast<GLint>(CLAMP_TO_EDGE));
    TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, static_cast<GLint>(CLAMP_TO_EDGE));
    TexParameteri(TEXTURE_2D, TEXTURE_COMPARE_MODE, static_cast<GLint>(COMPARE_REF_TO_TEXTURE));
    TexParameteri(TEXTURE_2D, TEXTURE_COMPARE_FUNC, static_cast<GLint>(LEQUAL));
    if (!m_shadowFbo) { GenFramebuffers(1, &m_shadowFbo); }
    BindFramebuffer(FRAMEBUFFER, m_shadowFbo);
    FramebufferTexture2D(FRAMEBUFFER, DEPTH_ATTACHMENT, TEXTURE_2D, m_shadowTexture, 0);
    const GLenum none = NONE;
    DrawBuffers(1, &none);
    if (CheckFramebufferStatus(FRAMEBUFFER) != FRAMEBUFFER_COMPLETE) { m_error = "shadow map framebuffer is incomplete"; }
    m_shadowSize = size;
}

void GLScene3D::DrawMesh(const Program& p, const Draw3D& d, const View3D& view, const TextureLookup& texture, bool shading) {
    const auto it = m_meshes.find(d.mesh.value);
    if (it == m_meshes.end()) { return; }
    UniformMatrix4fv(p.model, 1, 0, d.world.Data());
    const bool big = d.jointCount > 64;
    Uniform1i(p.skinned, d.jointCount > 0 ? (big ? 2 : 1) : 0);
    if (d.jointCount > 0) {
        // Rows 0-2 of each joint matrix (the last row is 0 0 0 1).
        float rows[256 * 12];
        const std::uint32_t available = d.firstJoint < view.joints.size() ? std::uint32_t(view.joints.size() - d.firstJoint) : 0u;
        const std::uint32_t n = std::min<std::uint32_t>({d.jointCount, 256u, available});
        for (std::uint32_t j = 0; j < n; ++j) {
            const Mat4& m = view.joints[d.firstJoint + j];
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c) { rows[j * 12 + std::uint32_t(r) * 4 + std::uint32_t(c)] = m.m[c][r]; }
            }
        }
        if (!big) { Uniform4fv(p.joints, GLsizei(n * 3), rows); }
        else { // through the joint texture (unit 6)
            ActiveTexture(TEXTURE0 + 6);
            if (!m_jointTexture) {
                GenTextures(1, &m_jointTexture);
                BindTexture(TEXTURE_2D, m_jointTexture);
                TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA32F), 768, 1, 0, RGBA, FLOAT, nullptr);
                TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, static_cast<GLint>(NEAREST));
                TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, static_cast<GLint>(NEAREST));
            }
            BindTexture(TEXTURE_2D, m_jointTexture);
            TexSubImage2D(TEXTURE_2D, 0, 0, 0, GLsizei(n * 3), 1, RGBA, FLOAT, rows);
            ActiveTexture(TEXTURE0);
        }
    }
    if (shading) {
        const Material3D& m = d.material;
        Uniform4f(p.baseColor, m.baseColor.r, m.baseColor.g, m.baseColor.b, m.baseColor.a);
        Uniform3f(p.emissive, m.emissive.x, m.emissive.y, m.emissive.z);
        Uniform4f(p.material, m.metallic, m.roughness, m.normalScale, m.occlusionStrength);
        const TextureId textures[5] = {m.baseColorTexture, m.metallicRoughnessTexture, m.normalTexture, m.occlusionTexture, m.emissiveTexture};
        float has[5];
        for (int i = 0; i < 5; ++i) {
            const GLuint native = textures[i].IsValid() ? texture(textures[i]) : 0;
            has[i] = native ? 1.0f : 0.0f;
            ActiveTexture(TEXTURE0 + GLenum(i));
            BindTexture(TEXTURE_2D, native ? native : (i == 2 ? m_flatNormal : m_white));
        }
        Uniform4f(p.flags, has[0], has[1], has[2], has[3]);
        Uniform4f(p.flags2, has[4], float(int(m.alpha)), m.alphaCutoff, m.unlit ? 1.0f : 0.0f);
        if (m.doubleSided) { Disable(CULL_FACE); }
        else { Enable(CULL_FACE); }
        if (m.alpha == Material3D::Alpha::Blend) { Enable(BLEND), DepthMask(0); }
        else { Disable(BLEND), DepthMask(1); }
    }
    BindVertexArray(it->second.vao);
    DrawElements(it->second.mode, it->second.indices, UNSIGNED_INT, nullptr);
    ++m_drawCalls;
}

void GLScene3D::Render(const View3D& view, const Target& target, const TextureLookup& texture, int windowWidth, int windowHeight) {
    if (!m_lit.id || !target.framebuffer) { return; }
    m_drawCalls = 0;
    // GL's clip depth is -1..1 (ours 0..1), and its framebuffer row 0 is the bottom while 2D textures have row 0 at
    // the top: render upside down so the 2D pipeline samples the view the right way up. That flips the winding.
    Mat4 toGl;
    toGl.m[1][1] = -1.0f;
    toGl.m[2][2] = 2.0f, toGl.m[3][2] = -1.0f;
    Mat4 shadowToGl;
    shadowToGl.m[2][2] = 2.0f, shadowToGl.m[3][2] = -1.0f;
    Enable(DEPTH_TEST);
    DepthFunc(LEQUAL);
    CullFace(BACK);
    const bool shadows = view.hasShadows && m_depth.id;
    if (shadows) {
        EnsureShadowMap(std::clamp(view.shadows.resolution, 256, 8192));
        BindFramebuffer(FRAMEBUFFER, m_shadowFbo);
        Viewport(0, 0, m_shadowSize, m_shadowSize);
        DepthMask(1);
        Clear(DEPTH_BUFFER_BIT);
        Disable(BLEND);
        Disable(CULL_FACE); // thin geometry (leaves, planes) must cast both ways; bias handles acne
        Enable(POLYGON_OFFSET_FILL);
        PolygonOffset(1.5f, 2.0f);
        FrontFace(CCW);
        UseProgram(m_depth.id);
        const Mat4 lightVp = shadowToGl * view.shadowViewProjection;
        UniformMatrix4fv(m_depth.viewProjection, 1, 0, lightVp.Data());
        for (const Draw3D& d : view.shadowCasters) { ForEachCopy(d, view, [&](const Draw3D& c) { DrawMesh(m_depth, c, view, texture, false); }); }
        Disable(POLYGON_OFFSET_FILL);
    }
    // Render scale: draw into a smaller target, upscaled into the real one at the end
    const float scale = std::clamp(view.renderScale, 0.25f, 1.0f);
    const int lw = std::max(1, int(std::lround(float(target.width) * scale))), lh = std::max(1, int(std::lround(float(target.height) * scale)));
    const bool scaled = scale < 0.999f && m_upscale.id && m_skyVao && (lw != target.width || lh != target.height);
    if (scaled && (m_low.width != lw || m_low.height != lh)) {
        if (m_low.framebuffer) { const GLuint c = m_low.color; DestroyTarget(m_low); DeleteTextures(1, &c); }
        GLuint color = 0;
        GenTextures(1, &color);
        BindTexture(TEXTURE_2D, color);
        TexImage2D(TEXTURE_2D, 0, RGBA8, lw, lh, 0, RGBA, UNSIGNED_BYTE, nullptr);
        TexParameteri(TEXTURE_2D, TEXTURE_MIN_FILTER, LINEAR), TexParameteri(TEXTURE_2D, TEXTURE_MAG_FILTER, LINEAR);
        TexParameteri(TEXTURE_2D, TEXTURE_WRAP_S, CLAMP_TO_EDGE), TexParameteri(TEXTURE_2D, TEXTURE_WRAP_T, CLAMP_TO_EDGE);
        BindTexture(TEXTURE_2D, 0);
        m_low = CreateTarget(color, lw, lh);
    }
    const Target& drawTarget = scaled ? m_low : target;
    BindFramebuffer(FRAMEBUFFER, drawTarget.framebuffer);
    Viewport(0, 0, drawTarget.width, drawTarget.height);
    ClearColor(view.clear[0], view.clear[1], view.clear[2], view.clear[3]);
    DepthMask(1);
    Clear(COLOR_BUFFER_BIT | DEPTH_BUFFER_BIT);
    FrontFace(CW);
    const Mat4 vp = toGl * view.projection * view.view;
    const View3D::Environment& env = view.environment;
    const GLuint envAtlas = env.enabled && env.lighting && env.levels > 0 && env.reflections.IsValid() ? texture(env.reflections) : 0;
    const GLuint envNext = env.blend > 0.0f && env.nextReflections.IsValid() ? texture(env.nextReflections) : 0;
    const float envParams[4] = {std::cos(env.rotation), std::sin(env.rotation), envAtlas ? float(env.levels) : 0.0f, env.intensity};
    const float envBlend[4] = {envNext ? std::clamp(env.blend, 0.0f, 1.0f) : 0.0f, 0, 0, 0};
    if (env.enabled && env.drawBackground && m_sky.id && env.background.IsValid()) { // the sky first, behind everything
        const GLuint sky = texture(env.background), next = env.blend > 0.0f && env.nextBackground.IsValid() ? texture(env.nextBackground) : 0;
        if (sky) {
            UseProgram(m_sky.id);
            const Mat4 inverse = vp.Inverse();
            UniformMatrix4fv(m_sky.inverseViewProjection, 1, 0, inverse.Data());
            Uniform4fv(m_sky.envParams, 1, envParams);
            const float blend[4] = {next ? std::clamp(env.blend, 0.0f, 1.0f) : 0.0f, 0, 0, 0};
            Uniform4fv(m_sky.envBlend, 1, blend);
            ActiveTexture(TEXTURE0 + 7), BindTexture(TEXTURE_2D, sky);
            ActiveTexture(TEXTURE0 + 8), BindTexture(TEXTURE_2D, next ? next : sky);
            Disable(DEPTH_TEST), DepthMask(0), Disable(BLEND), Disable(CULL_FACE);
            BindVertexArray(m_skyVao);
            DrawArrays(TRIANGLES, 0, 3);
            Enable(DEPTH_TEST), DepthMask(1);
        }
    }
    UseProgram(m_lit.id);
    float sh[36] = {};
    for (int i = 0; i < 9; ++i) { sh[i * 4] = env.irradiance[i][0], sh[i * 4 + 1] = env.irradiance[i][1], sh[i * 4 + 2] = env.irradiance[i][2]; }
    Uniform4fv(m_lit.envSh, 9, sh);
    Uniform4fv(m_lit.envParams, 1, envParams);
    Uniform4fv(m_lit.envBlend, 1, envBlend);
    ActiveTexture(TEXTURE0 + 7), BindTexture(TEXTURE_2D, envAtlas ? envAtlas : m_white);
    ActiveTexture(TEXTURE0 + 8), BindTexture(TEXTURE_2D, envNext ? envNext : (envAtlas ? envAtlas : m_white));
    UniformMatrix4fv(m_lit.viewProjection, 1, 0, vp.Data());
    UniformMatrix4fv(m_lit.shadowMatrix, 1, 0, view.shadowViewProjection.Data());
    Uniform3f(m_lit.cameraPos, view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z);
    // Ambient colours are authored like the 2D pipeline's (gamma): linearise.
    auto linear = [](float c) { return std::pow(std::max(c, 0.0f), 2.2f); };
    Uniform3f(m_lit.ambientSky, linear(view.ambientSky.r), linear(view.ambientSky.g), linear(view.ambientSky.b));
    Uniform3f(m_lit.ambientGround, linear(view.ambientGround.r), linear(view.ambientGround.g), linear(view.ambientGround.b));
    float pos[32] = {}, dir[32] = {}, col[32] = {}, cone[32] = {};
    int count = 0;
    bool shadowAssigned = false;
    for (const Light3D& l : view.lights) {
        if (count == 8) { break; }
        const int i = count++ * 4;
        pos[i] = l.position.x, pos[i + 1] = l.position.y, pos[i + 2] = l.position.z, pos[i + 3] = float(int(l.type));
        const Vec3 d = l.direction.Normalized();
        dir[i] = d.x, dir[i + 1] = d.y, dir[i + 2] = d.z, dir[i + 3] = l.range;
        col[i] = linear(l.color.r) * l.intensity, col[i + 1] = linear(l.color.g) * l.intensity, col[i + 2] = linear(l.color.b) * l.intensity;
        const bool castsMap = shadows && !shadowAssigned && l.type == Light3D::Type::Directional && l.shadows;
        col[i + 3] = castsMap ? 1.0f : 0.0f;
        shadowAssigned |= castsMap;
        cone[i] = std::cos(l.innerCone), cone[i + 1] = std::cos(l.outerCone);
    }
    Uniform1i(m_lit.lightCount, count);
    if (count) {
        Uniform4fv(m_lit.lightPos, count, pos);
        Uniform4fv(m_lit.lightDir, count, dir);
        Uniform4fv(m_lit.lightColor, count, col);
        Uniform4fv(m_lit.lightCone, count, cone);
    }
    Uniform4f(m_lit.shadowParams, shadows ? 1.0f : 0.0f, shadows ? 1.0f / float(m_shadowSize) : 0.0f, view.shadowDepthBias, view.shadows.normalBias);
    ActiveTexture(TEXTURE0 + 5);
    BindTexture(TEXTURE_2D, shadows ? m_shadowTexture : 0);
    BlendFunc(SRC_ALPHA, ONE_MINUS_SRC_ALPHA);
    for (const Draw3D& d : view.draws) { ForEachCopy(d, view, [&](const Draw3D& c) { DrawMesh(m_lit, c, view, texture, true); }); }
    m_splats.Render(view, toGl);
    if (scaled) { // the low-resolution view into the target: bilinear + sharpen
        BindFramebuffer(FRAMEBUFFER, target.framebuffer);
        Viewport(0, 0, target.width, target.height);
        Disable(DEPTH_TEST), Disable(BLEND), Disable(CULL_FACE);
        UseProgram(m_upscale.id);
        ActiveTexture(TEXTURE0);
        BindTexture(TEXTURE_2D, m_low.color);
        Uniform1i(m_upscaleSource, 0);
        Uniform2f(m_upscaleTexel, 1.0f / float(lw), 1.0f / float(lh));
        BindVertexArray(m_skyVao);
        DrawArrays(TRIANGLES, 0, 3);
    }
    // Back to the 2D pipeline's state.
    for (int i = 8; i >= 7; --i) { ActiveTexture(TEXTURE0 + GLenum(i)); BindTexture(TEXTURE_2D, 0); }
    ActiveTexture(TEXTURE0 + 5);
    BindTexture(TEXTURE_2D, 0);
    for (int i = 4; i >= 1; --i) { ActiveTexture(TEXTURE0 + GLenum(i)); BindTexture(TEXTURE_2D, 0); }
    ActiveTexture(TEXTURE0);
    BindTexture(TEXTURE_2D, 0);
    DepthMask(1);
    Disable(DEPTH_TEST);
    Disable(CULL_FACE);
    FrontFace(CCW);
    Enable(BLEND);
    BindVertexArray(0);
    UseProgram(0);
    BindFramebuffer(FRAMEBUFFER, 0);
    Viewport(0, 0, std::max(windowWidth, 1), std::max(windowHeight, 1));
}

} // namespace macro::gl

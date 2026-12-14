// Raster step on GPU backends: triangles from the heap (vertex pulling, no vertex input state), optional texture
// read from the heap with the software backend's sampling rules. Compiled ahead of time by
// tools/gfx/build_shaders.py into src/vulkan/RasterShaders.inl (committed, so building the engine needs no slangc).
//
// Parameter block (word index in the push constant, GpuInterface.md "root offset"):
//   [0] vertex offset (words; 8 floats per vertex: x y u v r g b a)   [1] target width   [2] target height
//   [3] texture offset   [4] texture width   [5] texture height
//   [6] texture format: 0 none, 1 RGBA8, 2 RGBA16F, 3 RGBA32F     [7] filters: bit 0 mag linear, bit 1 min linear

struct Root { uint params; };
[[vk::push_constant]] ConstantBuffer<Root> root;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> heap;

uint P(uint k) { return heap[root.params + k]; }
float Word(uint i) { return asfloat(heap[i]); }

struct VertexOut {
    float4 position : SV_Position;
    float4 colour : COLOR0;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VertexOut vertexMain(uint vertex : SV_VulkanVertexID) { // gl_VertexIndex: no DrawParameters capability needed
    const uint b = P(0) + vertex * 8;
    const float2 size = float2(float(P(1)), float(P(2)));
    VertexOut o;
    // Target pixel coordinates (0,0 = first row) to clip space; image row r is framebuffer row r.
    o.position = float4(float2(Word(b), Word(b + 1)) / size * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(Word(b + 2), Word(b + 3));
    o.colour = float4(Word(b + 4), Word(b + 5), Word(b + 6), Word(b + 7));
    return o;
}

// Half floats decoded with integer maths: f16tof32 would require the Float16/Int16 capabilities (not on every GPU).
float Half(uint h) {
    const uint e = (h >> 10) & 31u, m = h & 1023u, s = (h & 0x8000u) << 16;
    if (e == 0u) { return (s != 0u ? -1.0 : 1.0) * float(m) * (1.0 / 16777216.0); }
    if (e == 31u) { return asfloat(s | 0x7f800000u | (m << 13)); }
    return asfloat(s | ((e + 112u) << 23) | (m << 13));
}

float4 Texel(uint format, uint offset, int w, int x, int y) {
    const uint pixel = uint(y * w + x);
    if (format == 1) {
        const uint v = heap[offset + pixel];
        return float4(float(v & 255u), float((v >> 8) & 255u), float((v >> 16) & 255u), float(v >> 24)) / 255.0;
    }
    if (format == 2) {
        const uint lo = heap[offset + pixel * 2], hi = heap[offset + pixel * 2 + 1];
        return float4(Half(lo & 0xffffu), Half(lo >> 16), Half(hi & 0xffffu), Half(hi >> 16));
    }
    const uint f = offset + pixel * 4;
    return float4(Word(f), Word(f + 1), Word(f + 2), Word(f + 3));
}

[shader("fragment")]
float4 fragmentMain(VertexOut i) : SV_Target {
    const uint format = P(6);
    if (format == 0) { return i.colour; }
    const uint offset = P(3);
    const int w = int(P(4)), h = int(P(5));
    // OpenGL-style min/mag choice from the uv derivatives in texels (squared): the software backend does this once
    // per triangle; derivatives are constant across a triangle, so the result is the same.
    const float2 dx = ddx(i.uv) * float2(w, h), dy = ddy(i.uv) * float2(w, h);
    const bool minified = max(dx.x * dx.x + dy.x * dy.x, dx.y * dx.y + dy.y * dy.y) > 1.0;
    const bool linear = ((P(7) >> (minified ? 1u : 0u)) & 1u) != 0u;
    float4 t;
    if (!linear) {
        const int x = clamp(int(floor(i.uv.x * float(w))), 0, w - 1), y = clamp(int(floor(i.uv.y * float(h))), 0, h - 1);
        t = Texel(format, offset, w, x, y);
    } else {
        const float fx = i.uv.x * float(w) - 0.5, fy = i.uv.y * float(h) - 0.5;
        const float flx = floor(fx), fly = floor(fy), ax = fx - flx, ay = fy - fly;
        const int x0 = clamp(int(flx), 0, w - 1), x1 = clamp(int(flx) + 1, 0, w - 1);
        const int y0 = clamp(int(fly), 0, h - 1), y1 = clamp(int(fly) + 1, 0, h - 1);
        const float4 top = lerp(Texel(format, offset, w, x0, y0), Texel(format, offset, w, x1, y0), ax);
        const float4 bot = lerp(Texel(format, offset, w, x0, y1), Texel(format, offset, w, x1, y1), ax);
        t = lerp(top, bot, ay);
    }
    return i.colour * t;
}

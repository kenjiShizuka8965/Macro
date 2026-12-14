// Portable "GPU pointer": an offset into one big storage buffer (the heap). Same shader source for
// Vulkan, Metal, WebGPU and D3D12; generics hide the addressing.
struct Instance { float2 center; float2 halfSize; float rotation; uint texture; uint color; uint pad; };
struct Root { uint instances; uint pad0, pad1, pad2; float4x4 viewProjection; };   // 'instances' is a heap offset

[[vk::binding(0, 0)]] ByteAddressBuffer heap;                    // every buffer is a range of this
struct Bindless { Texture2D textures[4096]; SamplerState linearSampler; };
ParameterBlock<Bindless> gBindless;                       // bindless table (tier: array/atlas on WebGPU)


struct RootIndex { uint offset; };
[[vk::push_constant]] ConstantBuffer<RootIndex> rootIndex;       // 4 bytes per draw: offset of the Root

struct GpuPtr<T> { uint offset; T load(uint i) { return heap.Load<T>(offset + i * sizeof(T)); } };

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; nointerpolation uint tex : TEXCOORD1; };

[shader("vertex")]
VSOut vsMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    Root root = heap.Load<Root>(rootIndex.offset);
    GpuPtr<Instance> instances = { root.instances };
    Instance inst = instances.load(iid);
    float2 corner = float2((vid & 1u) != 0 ? 1.0 : -1.0, (vid & 2u) != 0 ? 1.0 : -1.0);
    float s = sin(inst.rotation), c = cos(inst.rotation);
    float2 local = corner * inst.halfSize;
    float2 world = inst.center + float2(local.x * c - local.y * s, local.x * s + local.y * c);
    VSOut o;
    o.pos = mul(root.viewProjection, float4(world, 0.0, 1.0));
    o.uv = corner * 0.5 + 0.5;
    o.tex = inst.texture;
    return o;
}

[shader("fragment")]
float4 fsMain(VSOut i) : SV_Target {
    return gBindless.textures[NonUniformResourceIndex(i.tex)].Sample(gBindless.linearSampler, i.uv);
}

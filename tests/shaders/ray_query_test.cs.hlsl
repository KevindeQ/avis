// RHI ray-tracing tests (docs/tasks/17-rhi-ray-tracing.md §17.4, docs/design/19-rhi-ray-tracing.md §4): one inline ray
// query per thread against a TLAS reached through ResourceDescriptorHeap. Root signature: 4 root constants at b0, the
// RHI's usual bindless conventions; nothing else.
//
// rays: a raw buffer of 32 bytes per ray: origin (f32x3), instance mask (u32, low 8 bits), direction (f32x3), t max (f32).
// t min is 0. hits: a raw buffer of 16 bytes per ray: t (f32), instance id, primitive index, hit (1) or miss (0). A miss
// writes t = -1 and ids of 0xFFFFFFFF.

struct ray_query_constants
{
    uint acceleration_structure; // bindless SRV index of the TLAS
    uint rays; // bindless SRV index of the rays
    uint hits; // bindless UAV index of the hits
    uint count;
};

ConstantBuffer<ray_query_constants> constants : register(b0);

[numthreads(64, 1, 1)]
void main(uint3 thread : SV_DispatchThreadID)
{
    if (thread.x >= constants.count)
    {
        return;
    }
    RaytracingAccelerationStructure scene = ResourceDescriptorHeap[constants.acceleration_structure];
    ByteAddressBuffer rays = ResourceDescriptorHeap[constants.rays];
    RWByteAddressBuffer hits = ResourceDescriptorHeap[constants.hits];

    const uint offset = thread.x * 32;
    RayDesc ray;
    ray.Origin = asfloat(rays.Load3(offset));
    const uint mask = rays.Load(offset + 12) & 0xFF;
    ray.Direction = asfloat(rays.Load3(offset + 16));
    ray.TMin = 0.0f;
    ray.TMax = asfloat(rays.Load(offset + 28));

    RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, mask, ray);
    // Opaque triangles only, so there are no candidates to decide on
    while (query.Proceed())
    {
    }

    uint4 result = uint4(asuint(-1.0f), 0xFFFFFFFF, 0xFFFFFFFF, 0);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        result = uint4(asuint(query.CommittedRayT()), query.CommittedInstanceID(), query.CommittedPrimitiveIndex(), 1);
    }
    hits.Store4(thread.x * 16, result);
}

// @avis-shader entry=main stage=cs
//
// raycast_mesh (docs/design/05-world.md §8.1, docs/design/19-rhi-ray-tracing.md §4): one thread per beam, one inline ray
// query against the step's top-level structure (apps/world/sensors/acceleration_scene.h). The CPU makes the points from
// the ranges and the same beam tables, so no angle function shapes the beams here.
//
// Bindings: b0, a root CBV; everything else by bindless index.

// Mirrors trace_constants in apps/world/sensors/raycast_mesh.cpp
struct trace_constants
{
    uint top_level; // SRV of the TLAS
    uint instances; // SRV: a raw buffer of instance records
    uint rings; // SRV: a raw buffer, per ring cos and sin of the elevation, the gain, 0
    uint azimuths; // SRV: a raw buffer, per azimuth cos and sin

    uint returns; // UAV: a raw buffer of 16 bytes per beam
    uint ring_count;
    uint azimuth_count;
    uint ray_mask;

    float3 origin; // the sensor in the run frame
    float max_range;

    float4 rotation_0; // rows of the rotation, sensor frame to run frame; w: min_range
    float4 rotation_1; // w: the range noise's sigma
    float4 rotation_2; // w: the dropout probability

    uint2 seed; // of the sensor and step
    float gain; // of the intensity, on top of the ring's
    float range_exponent;

    uint own_host; // the host whose vehicle isn't seen; no_index for none
    uint group; // the sensor's visibility group
    uint reject_candidates; // 1: vehicles share mask bits and aren't opaque, so each candidate is decided here
    uint padding;
};

ConstantBuffer<trace_constants> constants : register(b0);

static const uint no_index = 0xFFFFFFFF;
static const uint every_group = 0xFFFF; // visibility_group::every_index

// Mirrors instance_record in apps/world/sensors/acceleration_scene.cpp
struct instance_record
{
    uint faces; // SRV: a raw buffer of 8 bytes per face
    uint attributes; // of every face, instead of the faces' own; no_index: the faces'
    uint host; // a vehicle's host index; no_index for anything else
    uint group; // a vehicle's visibility group
};

instance_record load_instance(uint instance_id)
{
    ByteAddressBuffer buffer = ResourceDescriptorHeap[constants.instances];
    return buffer.Load<instance_record>(instance_id * 16);
}

// Two snorm16 of the octahedral map, x in the low half
float3 decode_normal(uint packed)
{
    const int2 values = int2(asint(packed << 16), asint(packed)) >> 16;
    const float2 e = max(float2(values) / 32767.0f, -1.0f);
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
    {
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    }
    return normalize(n);
}

// Jarzynski and Olano, "Hash Functions for GPU Rendering", pcg4d
uint4 pcg4d(uint4 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    v ^= v >> 16;
    v.x += v.y * v.w;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v.w += v.y * v.z;
    return v;
}

// [0, 1)
float unit_value(uint word)
{
    return float(word >> 8) * (1.0f / 16777216.0f);
}

[numthreads(64, 1, 1)]
void main(uint3 thread : SV_DispatchThreadID)
{
    const uint beam = thread.x;
    if (beam >= constants.ring_count * constants.azimuth_count)
    {
        return;
    }
    const uint ring = beam % constants.ring_count;

    ByteAddressBuffer rings = ResourceDescriptorHeap[constants.rings];
    ByteAddressBuffer azimuths = ResourceDescriptorHeap[constants.azimuths];
    RWByteAddressBuffer returns = ResourceDescriptorHeap[constants.returns];
    RaytracingAccelerationStructure scene = ResourceDescriptorHeap[constants.top_level];

    const float4 elevation = asfloat(rings.Load4(ring * 16)); // cos, sin, gain
    const float2 azimuth = asfloat(azimuths.Load2((beam / constants.ring_count) * 8)); // cos, sin
    const float3 in_sensor = float3(elevation.x * azimuth.x, elevation.x * azimuth.y, elevation.y);

    RayDesc ray;
    ray.Origin = constants.origin;
    ray.Direction = float3(
        dot(constants.rotation_0.xyz, in_sensor),
        dot(constants.rotation_1.xyz, in_sensor),
        dot(constants.rotation_2.xyz, in_sensor));
    // From 0: a surface nearer than min_range blocks the beam and gives no return
    ray.TMin = 0.0f;
    ray.TMax = constants.max_range;

    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(
        scene,
        constants.reject_candidates != 0 ? RAY_FLAG_NONE : RAY_FLAG_CULL_NON_OPAQUE,
        constants.ray_mask,
        ray);
    while (query.Proceed())
    {
        // Only vehicles are non-opaque, and only when they share mask bits
        const instance_record candidate = load_instance(query.CandidateInstanceID());
        const bool seen = candidate.group == constants.group || candidate.group == every_group ||
                          constants.group == every_group;
        if (seen && candidate.host != constants.own_host)
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    const float min_range = constants.rotation_0.w;
    const float sigma = constants.rotation_1.w;
    const float dropout = constants.rotation_2.w;
    uint4 result = uint4(asuint(-1.0f), no_index, no_index, 0);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT && query.CommittedRayT() >= min_range)
    {
        const uint4 random = pcg4d(uint4(constants.seed, beam, 0));
        if (dropout <= 0.0f || unit_value(random.x) >= dropout)
        {
            const uint instance_id = query.CommittedInstanceID();
            const uint face = query.CommittedPrimitiveIndex();
            const instance_record instance = load_instance(instance_id);
            ByteAddressBuffer faces = ResourceDescriptorHeap[NonUniformResourceIndex(instance.faces)];
            const uint2 face_data = faces.Load2(face * 8);
            const uint attributes = instance.attributes != no_index ? instance.attributes : face_data.x;
            const uint label = attributes & 0xFF;
            const float reflectivity = float((attributes >> 8) & 0xFF) / 255.0f;
            const float3 normal =
                normalize(mul((float3x3)query.CommittedObjectToWorld3x4(), decode_normal(face_data.y)));

            const float true_range = query.CommittedRayT();
            const float cosine = abs(dot(normal, ray.Direction));
            float intensity = constants.gain * elevation.z * reflectivity * cosine;
            if (constants.range_exponent != 0.0f)
            {
                intensity *= pow(max(true_range, 1e-3f), -constants.range_exponent);
            }

            float range = true_range;
            if (sigma > 0.0f)
            {
                // Box-Muller
                const float u = 1.0f - unit_value(random.y); // (0, 1]
                const float gaussian = sqrt(-2.0f * log(u)) * cos(6.28318530718f * unit_value(random.z));
                range = clamp(true_range + sigma * gaussian, 0.0f, constants.max_range);
            }
            result = uint4(
                asuint(range), instance_id, face, label | (uint(round(saturate(intensity) * 255.0f)) << 16));
        }
    }
    returns.Store4(beam * 16, result);
}

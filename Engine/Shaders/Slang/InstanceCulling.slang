module InstanceCulling;

struct CullingUniform
{
    float4 planes[6];
    float4 worldOriginAndRelativeTolerance;
    float4 viewOriginLow; // xyz origin, w first unculled output slot
    uint4 counts; // candidate count, planes, first argument, first visible instance
};

struct InstanceRun
{
    uint firstInstance;
    uint packedOffsets;
};

struct CullingGroup
{
    uint firstCandidate;
    uint firstRun;
    uint endRun;
    uint viewIndex;
};

StructuredBuffer<InstanceRun> InstanceRuns;
StructuredBuffer<CullingGroup> CullingGroups;
StructuredBuffer<CullingUniform> CullingViews;
RWStructuredBuffer<uint> VisibleInstances;
RWByteAddressBuffer IndirectArguments;
StructuredBuffer<float4> InstanceSceneData;

float4 ReadInstanceData(uint instanceId, uint offset)
{
    uint index = instanceId * 18 + offset;
    return InstanceSceneData[index];
}

void CullInstance(uint instanceId, uint drawArgumentIndex, CullingUniform view)
{
    const float3 instanceHigh = ReadInstanceData(instanceId, 12).xyz;
    const float3 instanceLow = ReadInstanceData(instanceId, 13).xyz;
    const float4 packedMin = ReadInstanceData(instanceId, 14);
    const float3 packedMax = ReadInstanceData(instanceId, 15).xyz;
    const float3 relativeOrigin = (instanceHigh - view.worldOriginAndRelativeTolerance.xyz)
        + (instanceLow - view.viewOriginLow.xyz);
    const float3 boundsMin = relativeOrigin + packedMin.xyz;
    const float3 boundsMax = relativeOrigin + packedMax;
    // Only tolerance uses world magnitudes. Plane distances and bounds stay camera-relative.
    const float3 origin = view.worldOriginAndRelativeTolerance.xyz;
    const float3 magnitude = max(abs(origin + boundsMin), abs(origin + boundsMax));
    const float tolerance = view.worldOriginAndRelativeTolerance.w * max(1.0, max(magnitude.x, max(magnitude.y, magnitude.z)));
    for (uint i = 0; i < (packedMin.w != 0.0 ? view.counts.y : 0); ++i)
    {
        const float4 plane = view.planes[i];
        const float3 support = select(plane.xyz >= 0.0, boundsMax, boundsMin);
        // Retain borderline boxes when the packed plane or dot product rounds.
        const float roundoff = 8.0 * 1.1920929e-7 * (dot(abs(plane.xyz), abs(support)) + abs(plane.w));
        if (dot(plane.xyz, support) + plane.w < -(tolerance + roundoff))
            return;
    }

    const uint argumentIndex = view.counts.z + drawArgumentIndex;
    uint visibleSlot = 0;
    IndirectArguments.InterlockedAdd(
        argumentIndex * 20 + 4, 1, visibleSlot);
    const uint firstInstance =
        IndirectArguments.Load(argumentIndex * 20 + 16);
    VisibleInstances[view.counts.w + firstInstance + visibleSlot] = instanceId;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CullMain(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    const CullingGroup group = CullingGroups[groupId.x];
    const CullingUniform view = CullingViews[group.viewIndex];
    const uint candidate = group.firstCandidate + lane;
    if (candidate >= view.counts.x)
        return;

    // The CPU supplies the runs intersecting this workgroup. Most workgroups
    // belong to one run, including interior groups of long ISM ranges.
    uint first = group.firstRun;
    uint end = group.endRun;
    while (first + 1u < end)
    {
        const uint middle = first + (end - first) / 2u;
        if ((InstanceRuns[middle].packedOffsets & 0xffffu) <= candidate)
            first = middle;
        else
            end = middle;
    }
    const InstanceRun run = InstanceRuns[first];
    const uint firstCandidate = run.packedOffsets & 0xffffu;
    const uint instanceId = run.firstInstance + candidate - firstCandidate;
    if (candidate < uint(view.viewOriginLow.w))
        CullInstance(instanceId, run.packedOffsets >> 16u, view);
    else
        VisibleInstances[view.counts.w + candidate] = instanceId;
}

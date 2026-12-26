module InstanceCulling;

#include "ComputeShaderUtils.inl"

#define INSTANCE_CULLING_CONSTANT(Name, Value) static const uint Name = Value;
#include "InstanceCullingLoadBalancer.inl"
#undef INSTANCE_CULLING_CONSTANT

struct CullingUniform
{
    float4 planes[6];
    float4 worldOriginAndRelativeTolerance;
    float4 viewOriginLow; // xyz origin, w visibility-tested instance count
    uint4 counts; // first batch, planes, first argument, first visible instance
};

// Matches FInstanceCullingLoadBalancer and the merged batch view index.
StructuredBuffer<uint2> ItemBuffer;
StructuredBuffer<uint2> BatchBuffer;
groupshared uint2 BatchItems[ThreadGroupSize];
groupshared uint ItemIndex[ThreadGroupSize];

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

uint2 LoadWorkItem(uint packedBatch, uint lane)
{
    const uint first = packedBatch >> CountBits;
    const uint count = packedBatch & CountMask;
    // Both paths are uniform across the group, including a short final item.
    if (count == ThreadGroupSize)
        return ItemBuffer[first + lane];
    if (count == 1u)
        return ItemBuffer[first];

    ItemIndex[lane] = 0u;
    GroupMemoryBarrierWithGroupSync();
    if (lane < count)
    {
        const uint2 item = ItemBuffer[first + lane];
        BatchItems[lane] = item;
        ItemIndex[item.y & PrefixMask] = lane;
    }
    GroupMemoryBarrierWithGroupSync();

    if (count < 4u)
    {
        uint index = count - 1u;
        while (index > 0u && (BatchItems[index].y & PrefixMask) > lane)
            --index;
        return BatchItems[index];
    }

    // Propagate the most recent item start to all lanes. Padding lanes
    // must participate until the last group barrier.
    uint index = ItemIndex[lane];
    [unroll]
    for (uint step = 1u; step < (ThreadGroupSize / 2u); step *= 2u)
    {
        if (lane >= step)
            index = max(index, ItemIndex[lane - step]);
        GroupMemoryBarrierWithGroupSync();
        ItemIndex[lane] = index;
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane >= (ThreadGroupSize / 2u))
        index = max(index, ItemIndex[lane - (ThreadGroupSize / 2u)]);
    return BatchItems[index];
}

[shader("compute")]
[numthreads(ThreadGroupSize, 1, 1)]
void CullMain(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint batchIndex = GetUnWrappedDispatchGroupId(groupId);
    if (batchIndex >= Dispatch.NumBatches)
        return;
    const uint2 batch = BatchBuffer[batchIndex];
    const uint2 item = LoadWorkItem(batch.x, lane);
    const uint local = lane - (item.y & PrefixMask);
    if (local >= (item.x & CountMask))
        return;

    const CullingUniform view = CullingViews[batch.y];
    const uint candidate = (batchIndex - view.counts.x) * ThreadGroupSize + lane;
    const uint instanceId = (item.x >> CountBits) + local;
    if (candidate < uint(view.viewOriginLow.w))
        CullInstance(instanceId, item.y >> PrefixBits, view);
    else
        VisibleInstances[view.counts.w + candidate] = instanceId;
}

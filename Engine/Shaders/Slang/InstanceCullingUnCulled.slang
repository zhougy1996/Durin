module InstanceCullingUnCulled;

#define INSTANCE_CULLING_CONSTANT(Name, Value) static const uint Name = Value;
#include "InstanceCullingLoadBalancer.inl"
#undef INSTANCE_CULLING_CONSTANT

StructuredBuffer<uint2> ItemBuffer;
StructuredBuffer<uint2> BatchBuffer;
RWStructuredBuffer<uint> VisibleInstances;

// One item per lane. The merged header carries the absolute output base.
// This entry point needs no view, scene, group-shared scan or indirect UAV.
[shader("compute")]
[numthreads(ThreadGroupSize, 1, 1)]
void UnCulledMain(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint2 batch = BatchBuffer[groupId.x];
    if (lane >= (batch.x & CountMask))
        return;
    const uint first = batch.x >> CountBits;
    VisibleInstances[batch.y + lane] = ItemBuffer[first + lane].x >> CountBits;
}

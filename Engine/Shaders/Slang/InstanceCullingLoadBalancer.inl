INSTANCE_CULLING_CONSTANT(PrefixBits, 6u)
INSTANCE_CULLING_CONSTANT(ThreadGroupSize, 1u << PrefixBits)
INSTANCE_CULLING_CONSTANT(PrefixMask, ThreadGroupSize - 1u)
INSTANCE_CULLING_CONSTANT(CountBits, PrefixBits + 1u)
INSTANCE_CULLING_CONSTANT(CountMask, (1u << CountBits) - 1u)

#ifndef __cplusplus
struct FCullingDispatch
{
    uint NumBatches;
};
ConstantBuffer<FCullingDispatch> Dispatch;
#endif

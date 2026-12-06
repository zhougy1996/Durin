#define INSTANCE_CULLING_DRAW_OFFSET(Name) MATERIAL_PARAMETER(InstanceCulling, Name, ConstantBuffer<InstanceCullingOffsetUniform>, UniformBuffer, UniformBuffer, true, Pass)
#define INSTANCE_CULLING_ID_SRV(Name) MATERIAL_PARAMETER(InstanceCulling, Name, StructuredBuffer<uint>, StorageBuffer, StorageBuffer, true, Pass)
#include "InstanceCullingStaticSlot.inl"
#undef INSTANCE_CULLING_ID_SRV
#undef INSTANCE_CULLING_DRAW_OFFSET

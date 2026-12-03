// Owner parameter declarations; compiler allocation is deliberately absent.
MATERIAL_PARAMETER(Scene, GPUScenePrimitiveSceneData, StructuredBuffer<float4>, StorageBuffer, StorageBuffer, true, Pass)
MATERIAL_PARAMETER(Scene, GPUSceneInstanceSceneData, StructuredBuffer<float4>, StorageBuffer, StorageBuffer, true, Pass)
MATERIAL_PARAMETER(Scene, GPUSceneInstancePayloadData, StructuredBuffer<float4>, StorageBuffer, StorageBuffer, true, Pass)
MATERIAL_PARAMETER(Scene, GPUSceneInstanceIds, StructuredBuffer<uint>, StorageBuffer, StorageBuffer, true, Pass)

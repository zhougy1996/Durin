// Owner parameter declarations; compiler allocation is deliberately absent.
MATERIAL_PARAMETER(View, MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, UniformBufferDynamic, true, Pass)
MATERIAL_PARAMETER(WaterScene, WaterData, StructuredBuffer<float4>, StorageBuffer, StorageBuffer, true, Pass)

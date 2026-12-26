// Owner parameter declarations; compiler allocation is deliberately absent.
MATERIAL_PARAMETER(View, MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, true, Pass)
MATERIAL_PARAMETER(View, WaterData, StructuredBuffer<float4>, BufferSRV, true, Pass)

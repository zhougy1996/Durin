MATERIAL_PARAMETER(WaterBackgroundColor, Texture2D<float4>, Texture, false)
MATERIAL_PARAMETER(WaterBackgroundDepth, Texture2D<float>, Texture, false)
MATERIAL_PARAMETER(WaterCoverage, Texture2D<float>, Texture, false)
MATERIAL_PARAMETER(WaterView, ConstantBuffer<FWaterViewUniform>, UniformBuffer, false)

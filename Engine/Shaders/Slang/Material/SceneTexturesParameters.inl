// Owner parameter declarations; compiler allocation is deliberately absent.
MATERIAL_PARAMETER(SceneTextures, MaterialSceneTextures, ConstantBuffer<FMaterialSceneTextureUniform>, UniformBuffer, UniformBuffer, false, Pass)
MATERIAL_PARAMETER(SceneTextures, PostProcessInput0, Texture2D<float4>, Texture, Texture, false, Pass)
MATERIAL_PARAMETER(SceneTextures, MaterialSceneDepth, Texture2D<float>, Texture, Texture, true, Pass)
MATERIAL_PARAMETER(SceneTextures, MaterialScenePointSampler, SamplerState, Sampler, Sampler, true, Pass)
MATERIAL_PARAMETER(SceneTextures, MaterialSceneLinearSampler, SamplerState, Sampler, Sampler, false, Pass)

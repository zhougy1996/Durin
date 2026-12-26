#include "Renderers/MaterialShaderInputs.h"
#include "RHIStaticStates.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshVertexFactory.h"

#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderCompilerCore.h"
#include "SceneView.h"

namespace Durin
{
	namespace
	{

		class FGBufferFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::GBuffer,
				.GetRequiredProperties = MaterialShaderInputs::LitSurface, .GeometryUsage = 255, .PassUsage = 2,
				.PassSource = "Material/GBufferPass"}; }

			BEGIN_SHADER_PARAMETERS(FGBufferFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_MESH_MATERIAL_SHADER(FGBufferFragmentShader, RendererPrivate::ResolveSurfaceBinding,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"GeometryFragmentMain");
		};

		DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FGBufferFragmentShader);

	} // namespace

} // namespace Durin

namespace Durin::RendererPrivate
{
	namespace
	{
		class FGBufferPassMeshProcessor final : public FMeshPassProcessor
		{
		public:
			using FMeshPassProcessor::FMeshPassProcessor;
			static constexpr EMeshPipelinePass PassType = EMeshPipelinePass::GBuffer;
			auto GetPass() const -> EMeshPipelinePass override { return PassType; }
			auto IsMaterialRelevant(const FMaterialStaticProperties& Material, bool bSupportsGBuffer) const -> bool override
			{
				return bSupportsGBuffer && Material.BlendMode != EMaterialBlendMode::Translucent
					&& (Material.ShadingModel == EMaterialShadingModel::DefaultLit
						|| Material.ShadingModel == EMaterialShadingModel::ClearCoat
						|| Material.ShadingModel == EMaterialShadingModel::Unlit);
			}
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override { return Config.Settings.bHybrid; }
			auto GetVertexFactoryPass() const -> uint32 override { return MaterialMeshPassGBuffer; }
			auto GetFragmentShader(EMaterialBlendMode) const -> FMeshPassFragmentShader override {
				return {&FGBufferFragmentShader::StaticType()};
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{
				return RasterVariants(Config, Params, 4);
			}
			auto GetRenderState(const FMaterialStaticProperties& Material,
				const FMeshPipelineRasterOptions& Raster) const -> FMeshPassProcessorRenderState override
			{
				return {GetMeshRasterizerState(Material, Raster),
					GetStaticDepthStencilState<true, true, ERHIDepthCompareOp::DepthNearOrEqual>()};
			}
			auto GetPSOPrecacheRenderTargets() const -> FRHIRenderTargetLayout override
			{
				return RenderTargetLayouts::MakeGBufferTargets();
			}
		};
		const TRegisterMeshPassProcessor<FGBufferPassMeshProcessor> RegisterGBuffer;

	}
}

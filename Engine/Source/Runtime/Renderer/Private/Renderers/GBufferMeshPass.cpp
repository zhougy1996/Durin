#include "Renderers/MaterialShaderInputs.h"
#include "RHIStaticStates.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshRendererShared.h"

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
			DURIN_DECLARE_MESH_MATERIAL_SHADER(FGBufferFragmentShader, RendererPrivate::ResolveSurfaceStaticUniform,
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
			static auto ShouldDraw(const FMaterialStaticProperties& Material) -> bool
			{
				return !Material.bIsSky && Material.BlendMode != EMaterialBlendMode::Translucent
					&& (Material.ShadingModel == EMaterialShadingModel::DefaultLit
						|| Material.ShadingModel == EMaterialShadingModel::ClearCoat
						|| Material.ShadingModel == EMaterialShadingModel::Unlit);
			}
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override { return Config.Settings.bHybrid; }
			auto TryAddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner,
				const FMaterialRenderProxy& Proxy, const FMaterial& Material) const -> bool override
			{
				const auto& Properties = Material.GetEffectiveProperties();
				if (!ShouldDraw(Properties)) return true;
				const auto State = GetRenderState(Properties, ComputeMeshOverrideSettings(Mesh, StaticOwner));
				return Process(Mesh, Mask, Proxy, Material, FGBufferFragmentShader::StaticType(), State);
			}
			auto CollectPSOInitializers(const FMaterialPSOPrecacheParams& Input, FPSOPrecacheDataArray& Out) -> void override
			{
				if (!Input.Material || !Input.PrecachePSOParams.Participation.bRenderInMainPass) return;
				const auto& Properties = Input.Material->GetEffectiveProperties();
				if (!ShouldDraw(Properties)) return;
				const auto State = GetRenderState(Properties, ComputeMeshOverrideSettings(Input.PrecachePSOParams));
				FMaterialShaders Shaders;
				if (!TryGetPrecacheShaders(Input, *Input.Material, FGBufferFragmentShader::StaticType(), Shaders)) return;
				AddGraphicsPipelineStateInitializer(Input, Shaders, State, RenderTargetLayouts::MakeGBufferTargets(), Out);
			}
		private:
			static auto GetRenderState(const FMaterialStaticProperties& Material,
				const FMeshDrawingPolicyOverrideSettings& Raster) -> FMeshPassProcessorRenderState
			{
				return {GetMeshRasterizerState(Material, Raster),
					GetStaticDepthStencilState<true, true, ERHIDepthCompareOp::DepthNearOrEqual>()};
			}
		};
		const TRegisterMeshPassProcessor<FGBufferPassMeshProcessor> RegisterGBuffer;

	}
}

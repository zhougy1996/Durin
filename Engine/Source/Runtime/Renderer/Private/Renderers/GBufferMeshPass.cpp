#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/GBufferMeshPass.h"
#include "RHICapabilities.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshVertexFactory.h"

#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/ShaderCookedLibrary.h"
#include "SceneView.h"

namespace Durin
{
	namespace
	{

		class FGBufferFragmentShader final : public RendererPrivate::FCompiledSurfaceMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::GBuffer,
				.GetRequiredProperties = MaterialShaderInputs::LitSurface, .GeometryUsage = 255, .PassUsage = 2,
				.PassSource = "Material/GBufferPass"}; }

			BEGIN_SHADER_PARAMETERS(FGBufferFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/PrimitiveParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_MATERIAL_SHADER(FGBufferFragmentShader, RendererPrivate::FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"GeometryFragmentMain");
		};

		DURIN_IMPLEMENT_MATERIAL_SHADER(FGBufferFragmentShader);
		const FShaderProgramRegistration GGBufferRequest("SurfaceMaterial", "Surface.GBuffer",
			EShaderRequestEligibility::GameAndEditor, {&FGBufferFragmentShader::StaticType()});

	} // namespace

} // namespace Durin

namespace Durin::RendererPrivate
{
	auto IsGBufferLayoutSupported(const FMaterialPlanningPassIdentity& Material, bool bModelData) -> bool
	{
		if (!bModelData) return Material.ShaderMap.ShadingModel != EMaterialShadingModel::ClearCoat;
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		return Caps && Caps->MaxColorAttachments >= 5;
	}

	auto ResolveGBufferPipeline(const FMeshDrawDescription& Draw, FRHIVertexDeclaration* Declaration,
		bool bModelData) -> FMeshPassShaderBindings
	{
		const auto& Key = Draw.PipelineKey;
		if (!Declaration || !IsGBufferLayoutSupported(Key.Material, bModelData)) return {};
		const auto Factory = FindMeshVertexFactory(Key.FactoryKey);
		if (!Factory || Factory->GetLayoutKey() != Key.LayoutKey) return {};
		const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
		const FMeshPassProcessorBatch Batch{Key.Material, *Factory, {Key.Rasterizer, Key.Depth, {}, bModelData},
			Key.Topology, {}, Draw.bSupportsGBuffer};
		if (!Processor.ShouldDrawBatch(Batch)) return {};
		return Processor.ResolvePipeline(Batch, Draw.Material.ShaderMap, Declaration);
	}

	namespace
	{
		class FGBufferPassMeshProcessor final : public FMeshPassProcessor
		{
		public:
			using FMeshPassProcessor::FMeshPassProcessor;
			auto GetPass() const -> EMeshPipelinePass override { return EMeshPipelinePass::GBuffer; }
			auto IsMaterialRelevant(const FMaterialPlanningPassIdentity& Material, bool bSupportsGBuffer) const -> bool override
			{
				return bSupportsGBuffer && Material.ShaderMap.BlendMode != EMaterialBlendMode::Translucent
					&& (Material.ShaderMap.ShadingModel == EMaterialShadingModel::DefaultLit
						|| Material.ShaderMap.ShadingModel == EMaterialShadingModel::ClearCoat
						|| Material.ShaderMap.ShadingModel == EMaterialShadingModel::Unlit);
			}
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override { return Config.Settings.bHybrid; }
			auto GetVertexFactoryPass() const -> uint32 override { return MaterialMeshPassGBuffer; }
			auto GetFragmentShader(FMaterialShaderBlendModeKey) const -> FMeshPassFragmentShader override {
				return {&FGBufferFragmentShader::StaticType(), "Surface.GBuffer"};
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{
				auto Result = RasterVariants(Config, Params, 8);
				const auto Base = Result;
				for (auto Variant : Base)
				{
					Variant.bGBufferModelData = true;
					Result.push_back(Variant);
				}
				return Result;
			}
			auto DescribeMeshDraw(const FMeshPipelineState& State, FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
				FMaterialShaderBlendModeKey, bool) const -> FMeshPipelineDescription override
			{
				auto Depth = State.Depth;
				Depth.bEnableWrite = true;
				return {.RenderTargets = RenderTargetLayouts::MakeGBufferTargets(State.bGBufferModelData), .Topology = Topology, .Rasterizer = State.Rasterizer, .Depth = Depth};
			}
		};
		auto CreateGBufferMeshPassProcessor(int32 PSOCollectorIndex) -> std::unique_ptr<FMeshPassProcessor>
		{ return std::make_unique<FGBufferPassMeshProcessor>(PSOCollectorIndex); }
		auto CreateGBufferPSOCollector(ERHIFeatureLevel) -> std::unique_ptr<IPSOCollector>
		{ return CreateGBufferMeshPassProcessor(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "GBuffer")); }
		const FRegisterPSOCollectorCreateFunction RegisterGBufferPSO(&CreateGBufferPSOCollector, EShadingPath::Deferred, "GBuffer");
		const FRegisterPassProcessorCreateFunction RegisterGBufferMeshPass(&CreateGBufferMeshPassProcessor, EShadingPath::Deferred, EMeshPipelinePass::GBuffer, EMeshPassFlags::CachedMeshCommands, RegisterGBufferPSO.GetIndex());

	}
}

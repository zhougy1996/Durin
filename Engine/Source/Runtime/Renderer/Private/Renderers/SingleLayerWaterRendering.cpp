#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ScreenPass.h"
#include "RenderPipelineCreation.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/TextureSubresourceRange.h"
#include "Shader/ShaderCompilerCore.h"

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Math/Operations.h"
#include "RHICommandList.h"
#include "Renderers/SceneEnvironment.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/SceneRendererProfiling.h"
#include "SceneView.h"

namespace Durin
{
	class FWaterSnapshotFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FWaterSnapshotFragmentShader,
			"FWaterSnapshotParameters", ERDGPassType::Graphics)
			RDG_SHADER_VALUE_READ(Base, FSceneColorPassResult)
			RDG_SHADER_TEXTURE_SRV(SceneColor, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterSnapshotDepth, "Texture2D")
			RDG_SHADER_COLOR_ATTACHMENT_BINDING(ColorOutput)
			RDG_SHADER_COLOR_ATTACHMENT_BINDING(DepthOutput)
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FWaterSnapshotFragmentShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "WaterSnapshotFragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FWaterSnapshotFragmentShader);

	class FWaterReflectionFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FWaterReflectionFragmentShader,
			"FWaterReflectionParameters", ERDGPassType::Graphics)
			RDG_SHADER_VALUE_READ(Shading, FSceneColorPassResult)
			RDG_SHADER_TEXTURE_SRV(WaterReflectionCoverage, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionDepth, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionNormalRoughness, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionSpecularF0, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionEnvironment, "TextureCube")
			RDG_SHADER_TEXTURE_SRV(WaterReflectionBrdfLut, "Texture2D")
			RDG_SHADER_SAMPLER(WaterReflectionSampler)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(WaterReflectionView)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(WaterReflectionLighting)
			RDG_SHADER_COLOR_ATTACHMENT_BINDING(Color)
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FWaterReflectionFragmentShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "WaterReflectionFragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FWaterReflectionFragmentShader);

	namespace
	{
		using namespace RendererPrivate;
		const FGlobalShaderSetRegistration GWaterSnapshotShaderSet("Renderer", "Water.Snapshot",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FWaterSnapshotFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GWaterReflectionShaderSet("Renderer", "Water.SkyReflection",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FWaterReflectionFragmentShader::StaticType()});

		auto PrecacheWaterPipeline(const FGraphicsPipelineStateInitializer& Pipeline) -> bool
		{
			if (!FRenderPipelinePreparationBatch::ShouldPrecachePipelines()) return true;
			auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Pipeline);
			if (!Request) return false;
			FRenderPipelinePreparationBatch::Add(Request);
			return Request->GetState() != ERHIPipelineState::Failed && Request->GetState() != ERHIPipelineState::Canceled;
		}

		auto PrepareWaterSnapshot_RenderThread(FRHICommandListImmediate& Commands,
			FFullscreenGeometryResources& Geometry, FPreparedWaterSnapshot& Out) -> bool
		{
			if (!Geometry.EnsureResources_RenderThread(Commands)) return false;
			const auto& Map = GetGlobalShaderMap();
			Out.VertexShader = Map.GetShader<FPostProcessVertexShader>();
			Out.FragmentShader = Map.GetShader<FWaterSnapshotFragmentShader>();
			auto* Vertex = Out.VertexShader.GetRHIShader(false);
			auto* Fragment = Out.FragmentShader.GetRHIShader(false);
			if (!Vertex || !Fragment) return false;
			FRHIRenderTargetLayout Targets;
			Targets.NumColorRenderTargets = 2;
			Targets.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::RGBA16_FLOAT,
				ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::DontCare);
			Targets.ColorAttachments[1].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::R32_FLOAT,
				ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::DontCare);
			Out.VertexDeclaration = Geometry.GetVertexDeclaration_RenderThread();
			Out.Pipeline = CreateScreenPassPipeline(Vertex, Fragment, Out.VertexDeclaration,
				Out.FragmentShader.GetPipelineLayout(), Targets);
			return PrecacheWaterPipeline(Out.Pipeline);
		}

		auto PrepareWaterReflection_RenderThread(const FFullscreenGeometryResources& Geometry) -> std::optional<FPreparedWaterReflection>
		{
			FPreparedWaterReflection Out;
			const auto& Map = GetGlobalShaderMap();
			Out.VertexShader = Map.GetShader<FPostProcessVertexShader>();
			Out.FragmentShader = Map.GetShader<FWaterReflectionFragmentShader>();
			auto* Vertex = Out.VertexShader.GetRHIShader(false);
			auto* Fragment = Out.FragmentShader.GetRHIShader(false);
			if (!Vertex || !Fragment) return {};
			Out.VertexDeclaration = Geometry.GetVertexDeclaration_RenderThread();
			Out.Pipeline = CreateScreenPassPipeline(Vertex, Fragment, Out.VertexDeclaration,
				Out.FragmentShader.GetPipelineLayout(), RenderTargetLayouts::MakeGraphHybridDeferredOutput());
			Out.Pipeline.BlendState = RHICreateBlendState({FRHIColorBlendState{
				.bEnable = true, .SrcColorFactor = ERHIBlendFactor::One, .DstColorFactor = ERHIBlendFactor::One,
				.ColorWriteMask = ERHIColorWriteMask::Red | ERHIColorWriteMask::Green | ERHIColorWriteMask::Blue}});
			// A failed optional PSO must not fail the view's required preparation requests.
			const auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Out.Pipeline);
			if (!Request) return {};
			const auto Status = Request->GetState();
			if (Status == ERHIPipelineState::Pending && FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
				FRenderPipelinePreparationBatch::MarkResourcePending();
			if (Status == ERHIPipelineState::Failed || Status == ERHIPipelineState::Canceled) return {};
			return Out;
		}

		auto CreateWaterReflectionViewUniform(FRHICommandListImmediate& Commands, const FSceneView& View)
			-> FRHIUniformBufferRange
		{
			FMatrix ViewToWorld;
			if (!Math::TryInverse(View.GetTranslatedWorldToView(), ViewToWorld, 1.0e-12)) return {};
			struct alignas(16) FViewUniform
			{
				FMatrix4f ViewToWorld;
				std::array<FVector4f, 4> Projection;
				FVector4f DepthParameters;
				FVector4f Viewport;
			};
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			const FViewUniform Data{Math::TransposeToFloat(ViewToWorld),
				{Projection[0], Projection[1], Projection[2], Projection[3]},
				{View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f, 0.f, 0.f, 0.f},
				{float(View.ViewRect.X), float(View.ViewRect.Y), float(View.ViewRect.Width), float(View.ViewRect.Height)}};
			return Commands.CreateUniformBufferRange(&Data, sizeof(Data));
		}

		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange DepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		void SetWaterViewRect(FRHICommandListImmediate& Commands, const FSceneView& View)
		{
			RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
		}

		BEGIN_RDG_PARAMETERS(FWaterDepthParameters)
			RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Base, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
			RDG_PARAMETER_FIELD(Depth, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(Coverage, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FWaterDepthParameters)

		template<typename P, typename T>
		constexpr auto WaterTextureSRV(const char* Name, uint32 Offset)
		{
			return MakeRDGTextureSRVMetadata<P, T, ERDGPassType::Graphics>(Name, Offset);
		}

		BEGIN_RDG_PARAMETERS(FWaterSceneTextures)
			RDG_PARAMETER_FIELD(WaterBackgroundColor, (FRDGTextureSRVRef), WaterTextureSRV)
			RDG_PARAMETER_FIELD(WaterBackgroundDepth, (FRDGTextureSRVRef), WaterTextureSRV)
			RDG_PARAMETER_FIELD(WaterCoverage, (FRDGTextureSRVRef), WaterTextureSRV)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FWaterSceneTextures)

		BEGIN_RDG_PARAMETERS(FWaterShadingParameters)
			RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Nearest, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
			RDG_PARAMETER_FIELD(WaterScene, (FWaterSceneTextures), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(LocalLights, (FRDGBufferSRVRef), MakeMeshShaderBufferReadMetadata)
			RDG_PARAMETER_FIELD(EnvironmentIrradiance, (FRDGTextureSRVRef), WaterTextureSRV)
			RDG_PARAMETER_FIELD(EnvironmentBrdfLut, (FRDGTextureSRVRef), WaterTextureSRV)
			RDG_PARAMETER_FIELD(DirectionalShadowTexture, (FRDGTextureSRVRef), WaterTextureSRV)
			RDG_PARAMETER_FIELD(SceneDepth, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(Color, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(NormalRoughness, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(SpecularF0, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FWaterShadingParameters)

		auto DrawWaterSurfaces(FRHICommandListImmediate& Commands, const FSceneView& View, const FParallelMeshDrawCommandPass& Draws,
			const FWaterSceneTextures& WaterScene, EWaterVolumeReadback Readback, const FInstanceCullingDrawParams& PassParameters) -> bool
		{
			struct alignas(16) FWaterViewUniform
			{
				std::array<FVector4f, 4> Projection;
				FVector4f DepthParameters;
			};
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			const FWaterViewUniform ViewData{{Projection[0], Projection[1], Projection[2], Projection[3]},
				FVector4f(View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f,
					float(Readback), View.Settings.Mode.bEnableWaterRefractionMask ? 1.0f : 0.0f, 0.0f)};
			const auto ViewBuffer = Commands.CreateUniformBufferRange(&ViewData, sizeof(ViewData));
			if (!ViewBuffer.Buffer) return false;
			// Material permutations supply the descriptor locations. The pass fields
			// supply both the dependency and the exact native view for each name.
			std::map<std::string_view, FTextureViewRHIRef> Textures;
			for (const auto& Field : WaterScene.GetRDGParametersMetadata()->Members)
			{
				require(Field.Kind == ERDGParameterMemberKind::TextureSRV);
				const auto& SRV = *reinterpret_cast<const FRDGTextureSRVRef*>(
					reinterpret_cast<const std::byte*>(&WaterScene) + Field.Offset);
				auto* ViewRHI = SRV ? SRV->GetRHI() : nullptr;
				if (!ViewRHI) return false;
				Textures.emplace(Field.ShaderBindingName, ViewRHI);
			}
			FMeshDrawCommandStateCache Cache;
			std::map<const FMeshPassBindings*, FMeshDrawShaderBindings> PassBindings;
			for (const auto& Draw : Draws.GetMeshDrawCommands())
			{
				auto [Found, Inserted] = PassBindings.try_emplace(Draw.Pass, Draw.Pass->Fragment);
				if (Inserted)
				{
					const auto& Layout = *Draw.Command->Pipeline->GetInitializer().FragmentLayout;
					for (const auto& Entry : Layout.GetEntries())
					{
						if (Entry.OwnerName != "WaterScene") continue;
						if (Entry.Name == "WaterView")
						{
							if (Entry.ArraySize != 1 || Entry.RuntimeType != ERHIBindingType::UniformBufferDynamic) return false;
							Found->second.Parameters.push_back({ViewBuffer.Buffer, Entry.SetIndex, Entry.BindingIndex, 0,
								Entry.RuntimeType, ViewBuffer.Offset, ViewBuffer.Size});
							continue;
						}
						const auto Texture = Textures.find(Entry.Name);
						if (Texture == Textures.end() || Entry.ArraySize != 1 || Entry.RuntimeType != ERHIBindingType::Texture) return false;
						Found->second.Parameters.push_back({Texture->second.GetReference(), Entry.SetIndex, Entry.BindingIndex, 0, Entry.RuntimeType});
					}
				}
				if (!Draw.SubmitDraw(Commands, &Cache, {.PassParameters = &PassParameters}, &Found->second)) return false;
			}
			return true;
		}
	}

	auto PrepareSingleLayerWaterResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
		const FPreparedStaticMeshView& Meshes, FResolvedSceneResources& Resolved,
		const FRendererQualificationPolicy& Qualification) -> bool
	{
		const auto IsReadyWater = [&](const FPreparedStaticMeshDraw& Draw) {
			return Resolved.Receiver.StaticMeshes.IsReady(Draw)
				&& Draw.Command->Material.PlanningPassIdentity.ShaderMap.ShadingModel == EMaterialShadingModel::SingleLayerWater;
		};
		if (!std::ranges::any_of(Meshes.Opaque, IsReadyWater) && !std::ranges::any_of(Meshes.Masked, IsReadyWater))
			return true;
		if (!PrepareWaterSnapshot_RenderThread(Commands, Geometry, Resolved.WaterSnapshot.emplace())) return false;
		if (Resolved.Receiver.StaticMeshes.Environment && !Qualification.bDisableWaterReflections
			&& Qualification.WaterVolumeReadback == EWaterVolumeReadback::None)
			Resolved.WaterReflection = PrepareWaterReflection_RenderThread(Geometry);
		return true;
	}

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FSceneView& View,
		const FSceneColorGraphOutput& Base,
		const FResolvedSceneResources& Resolved, const FFullscreenGeometryResources& Geometry,
		const FSceneEnvironmentInputs& Environment, FRDGTextureRef DirectionalShadow,
		FSceneTextureExtent Extent, const FRendererQualificationPolicy& Qualification) -> FSceneColorGraphOutput
	{
		using namespace RendererPrivate;
		const auto& Meshes = Resolved.Receiver.StaticMeshes;
		const auto& Draws = Meshes.GetMeshDrawCommandPass({EMeshPipelinePass::SingleLayerWater});
		if (!Resolved.WaterSnapshot || Draws.GetMeshDrawCommands().empty()) return Base;
		const auto& DepthDraws = Meshes.GetMeshDrawCommandPass({EMeshPipelinePass::SingleLayerWaterDepth});
		const auto Readback = Qualification.WaterVolumeReadback;

		auto Texture = [&](const char* Name, EPixelFormat Format) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Extent.Width, Extent.Height, Format)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
				.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f))}, Name);
		};
		const auto BackgroundColor = Texture("Water.BackgroundColor", EPixelFormat::RGBA16_FLOAT);
		const auto BackgroundDepth = Texture("Water.BackgroundDeviceZ", EPixelFormat::R32_FLOAT);
		const auto Coverage = Texture("Water.Coverage", EPixelFormat::R8_UNORM);
		const auto NormalRoughness = Texture("Water.NormalRoughness", EPixelFormat::RGBA16_FLOAT);
		const auto SpecularF0 = Texture("Water.SpecularF0", EPixelFormat::RGBA16_FLOAT);
		const auto DepthDone = Graph.CreateValue<FSceneColorPassResult>("Water.DepthResult", "scene-color-result");
		const auto ShadingDone = Graph.CreateValue<FSceneColorPassResult>("Water.ShadingResult", "scene-color-result");
		auto Snapshot = Graph.AllocParameters<FWaterSnapshotFragmentShader::FParameters>();
		Snapshot->Base = {Base.Completion};
		Snapshot->SceneColor = Graph.CreateSRV(Base.Color.Texture, ColorRange);
		Snapshot->WaterSnapshotDepth = Graph.CreateSRV(Base.Depth, DepthRange);
		Snapshot->ColorOutput = {BackgroundColor, ColorRange, ERHIRenderTargetLoadAction::DontCare};
		Snapshot->DepthOutput = {BackgroundDepth, ColorRange, ERHIRenderTargetLoadAction::DontCare};
		(void)AddFullscreenPass(Graph, "Water.Snapshot", Snapshot,
			Geometry, *Resolved.WaterSnapshot, View.ViewRect,
			[](const FWaterSnapshotFragmentShader::FParameters& P, const FRDGParameterResolver& R) {
				return R.ReadValue(P.Base).IsSuccess();
			});

		const auto InstanceCulling = Meshes.GetInstanceCullingDrawParams(Graph);
		auto Depth = Graph.AllocParameters<FWaterDepthParameters>();
		Depth->InstanceCulling = InstanceCulling;
		Depth->Base = {Base.Completion};
		Depth->Depth = {Base.Depth, DepthRange};
		Depth->Coverage = {Coverage, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Depth->Completion = {DepthDone};
		(void)Graph.AddRasterPass("Water.NearestDepth", Depth,
			[&View, &DepthDraws](FRHICommandListImmediate& Commands, const FWaterDepthParameters& P, const FRDGParameterResolver& R) {
				auto& Result = R.WriteValue(P.Completion);
				Result = R.ReadValue(P.Base);
				if (!Result.IsSuccess()) return;
				SetWaterViewRect(Commands, View);
				FMeshDrawCommandStateCache Cache;
				for (const auto& Draw : DepthDraws.GetMeshDrawCommands())
					if (!Draw.SubmitDraw(Commands, &Cache, {.PassParameters = &P.InstanceCulling})) { Result.Result = ERenderViewResult::RendererResourcesUnavailable; break; }
			});

		auto Shading = Graph.AllocParameters<FWaterShadingParameters>();
		Shading->InstanceCulling = InstanceCulling;
		Shading->Nearest = {DepthDone};
		Shading->WaterScene.WaterBackgroundColor = Graph.CreateSRV(BackgroundColor, ColorRange);
		Shading->WaterScene.WaterBackgroundDepth = Graph.CreateSRV(BackgroundDepth, ColorRange);
		Shading->WaterScene.WaterCoverage = Graph.CreateSRV(Coverage, ColorRange);
		// The accepted surface bindings already reference these textures.
		Shading->LocalLights = GetMeshLocalLightsSRV(Graph, Resolved, {EMeshPipelinePass::SingleLayerWater});
		if (Environment.Irradiance.Texture)
			Shading->EnvironmentIrradiance = Graph.CreateSRV(Environment.Irradiance.Texture, Environment.Irradiance.Range);
		if (Environment.BrdfLut.Texture)
			Shading->EnvironmentBrdfLut = Graph.CreateSRV(Environment.BrdfLut.Texture, Environment.BrdfLut.Range);
		if (const auto* Shadow = Meshes.DirectionalShadowTexture; DirectionalShadow && Shadow)
			Shading->DirectionalShadowTexture = Graph.CreateSRV(DirectionalShadow, GetFullTextureSubresourceRange(*Shadow));
		Shading->SceneDepth = {Base.Depth, DepthRange};
		Shading->Color = {Base.Color.Texture, ColorRange};
		Shading->NormalRoughness = {NormalRoughness, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Shading->SpecularF0 = {SpecularF0, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Shading->Completion = {ShadingDone};
		FRDGRasterPassOptions ShadingOptions;
		ShadingOptions.ShouldExecute = [&P = Shading.Get()](const FRDGParameterResolver& R) {
			auto& Result = R.WriteValue(P.Completion);
			Result = R.ReadValue(P.Nearest);
			return Result.IsSuccess();
		};
		(void)Graph.AddRasterPass("Water.Shading", Shading,
			[&View, &Draws, Readback, bFailShading = Qualification.bFailWaterShading](FRHICommandListImmediate& Commands, const FWaterShadingParameters& P, const FRDGParameterResolver& R) {
				SetWaterViewRect(Commands, View);
				if (bFailShading || !DrawWaterSurfaces(Commands, View, Draws, P.WaterScene, Readback, P.InstanceCulling))
					R.WriteValue(P.Completion).Result = ERenderViewResult::RendererResourcesUnavailable;
			}, ShadingOptions);
		const FSceneColorGraphOutput ShadedWater{.Completion = ShadingDone, .Color = Base.Color, .Depth = Base.Depth};
		if (!Resolved.WaterReflection || !Environment.Sampler || !Environment.Prefiltered.Texture
			|| !Environment.BrdfLut.Texture || !Resolved.Lighting.UniformBuffer.Buffer)
			return ShadedWater;
		const auto ViewUniform = Qualification.bFailWaterReflectionUniform
			? FRHIUniformBufferRange{} : CreateWaterReflectionViewUniform(Commands, View);
		if (!ViewUniform.Buffer) return ShadedWater;

		using FReflectionParameters = FWaterReflectionFragmentShader::FParameters;
		auto Reflection = Graph.AllocParameters<FReflectionParameters>();
		Reflection->Shading = {ShadingDone};
		Reflection->WaterReflectionCoverage = Graph.CreateSRV(Coverage, ColorRange);
		Reflection->WaterReflectionDepth = Graph.CreateSRV(Base.Depth, DepthRange);
		Reflection->WaterReflectionNormalRoughness = Graph.CreateSRV(NormalRoughness, ColorRange);
		Reflection->WaterReflectionSpecularF0 = Graph.CreateSRV(SpecularF0, ColorRange);
		Reflection->WaterReflectionEnvironment = Graph.CreateSRV(Environment.Prefiltered.Texture, Environment.Prefiltered.Range);
		Reflection->WaterReflectionBrdfLut = Graph.CreateSRV(Environment.BrdfLut.Texture, Environment.BrdfLut.Range);
		Reflection->WaterReflectionSampler = Environment.Sampler;
		Reflection->WaterReflectionView = ViewUniform;
		Reflection->WaterReflectionLighting = Resolved.Lighting.UniformBuffer;
		Reflection->Color = {Base.Color.Texture, ColorRange};
		(void)AddFullscreenPass(Graph, "Water.SkyReflection", Reflection,
			Geometry, *Resolved.WaterReflection, View.ViewRect,
			[](const FReflectionParameters& P, const FRDGParameterResolver& R) {
				return R.ReadValue(P.Shading).IsSuccess();
			});
		return ShadedWater;
	}
}

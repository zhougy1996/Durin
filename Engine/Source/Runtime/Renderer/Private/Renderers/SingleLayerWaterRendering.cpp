#include "Renderers/SingleLayerWaterRendering.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ScreenPass.h"
#include "RenderPipelineCreation.h"
#include "Resources/RenderTargetLayouts.h"
#include "Shader/ShaderCompilerCore.h"

#include "RDG/RDG.h"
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
		DURIN_BEGIN_SHADER_PARAMETERS(FWaterSnapshotFragmentShader)
			DURIN_SHADER_PARAMETER_TEXTURE(SceneColor);
			DURIN_SHADER_PARAMETER_TEXTURE(WaterSnapshotDepth);
		DURIN_END_SHADER_PARAMETERS();
		DURIN_DECLARE_GLOBAL_SHADER(FWaterSnapshotFragmentShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "WaterSnapshotFragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FWaterSnapshotFragmentShader);

	class FWaterReflectionFragmentShader final : public FGlobalShader
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FWaterReflectionFragmentShader)
			DURIN_SHADER_PARAMETER_TEXTURE(WaterReflectionCoverage);
			DURIN_SHADER_PARAMETER_TEXTURE(WaterReflectionDepth);
			DURIN_SHADER_PARAMETER_TEXTURE(WaterReflectionNormalRoughness);
			DURIN_SHADER_PARAMETER_TEXTURE(WaterReflectionSpecularF0);
			DURIN_SHADER_PARAMETER_TEXTURE(WaterReflectionEnvironment);
			DURIN_SHADER_PARAMETER_TEXTURE(WaterReflectionBrdfLut);
			DURIN_SHADER_PARAMETER_SAMPLER(WaterReflectionSampler);
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(WaterReflectionView);
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(WaterReflectionLighting);
		DURIN_END_SHADER_PARAMETERS();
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

		auto DrawWaterSnapshot_RenderThread(FRHICommandListImmediate& Commands, const FSceneView& View,
			const FFullscreenGeometryResources& Geometry, const FPreparedWaterSnapshot& Draw, FRHITexture* Color, FRHITexture* Depth) -> void
		{
			DrawScreenPass(Commands, Geometry, View.ViewRect, View.ViewRect, Draw.Pipeline, [&](const FSceneViewRect&) {
				FWaterSnapshotFragmentShader::FParameters Parameters;
				Parameters.SceneColor = Color;
				Parameters.WaterSnapshotDepth = Depth;
				SetShaderParameters(Commands, Draw.FragmentShader, Parameters);
			});
		}

		auto PrepareWaterReflection_RenderThread(const FFullscreenGeometryResources& Geometry, FPreparedWaterReflection& Out) -> bool
		{
			const auto& Map = GetGlobalShaderMap();
			Out.VertexShader = Map.GetShader<FPostProcessVertexShader>();
			Out.FragmentShader = Map.GetShader<FWaterReflectionFragmentShader>();
			auto* Vertex = Out.VertexShader.GetRHIShader(false);
			auto* Fragment = Out.FragmentShader.GetRHIShader(false);
			if (!Vertex || !Fragment) return false;
			Out.VertexDeclaration = Geometry.GetVertexDeclaration_RenderThread();
			Out.Pipeline = CreateScreenPassPipeline(Vertex, Fragment, Out.VertexDeclaration,
				Out.FragmentShader.GetPipelineLayout(), RenderTargetLayouts::MakeGraphHybridDeferredOutput());
			Out.Pipeline.BlendState = RHICreateBlendState({FRHIColorBlendState{
				.bEnable = true, .SrcColorFactor = ERHIBlendFactor::One, .DstColorFactor = ERHIBlendFactor::One,
				.ColorWriteMask = ERHIColorWriteMask::Red | ERHIColorWriteMask::Green | ERHIColorWriteMask::Blue}});
			return PrecacheWaterPipeline(Out.Pipeline);
		}

		auto DrawWaterReflection_RenderThread(FRHICommandListImmediate& Commands, const FSceneView& View,
			const FFullscreenGeometryResources& Geometry, const FPreparedWaterReflection& Draw,
			FWaterReflectionFragmentShader::FParameters& Parameters) -> bool
		{
			FMatrix ViewToWorld;
			if (!Math::TryInverse(View.GetTranslatedWorldToView(), ViewToWorld, 1.0e-12)) return false;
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
			const auto Uniform = Commands.CreateUniformBufferRange(&Data, sizeof(Data));
			if (!Uniform.Buffer) return false;
			DrawScreenPass(Commands, Geometry, View.ViewRect, View.ViewRect, Draw.Pipeline, [&](const FSceneViewRect&) {
				Parameters.WaterReflectionView = Uniform;
				SetShaderParameters(Commands, Draw.FragmentShader, Parameters);
			});
			return true;
		}

		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange DepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		void SetWaterViewRect(FRHICommandListImmediate& Commands, const FSceneView& View)
		{
			RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
		}

#define WATER_READ(Field) MakeRDGTextureAccessMetadata<FParameters, decltype(FParameters::Field)>(#Field, offsetof(FParameters, Field))
#define WATER_TEXTURE(Field) MakeRDGTextureReadMetadata<FParameters, decltype(FParameters::Field)>(#Field, offsetof(FParameters, Field))
#define WATER_COLOR(Field) MakeRDGColorAttachmentBindingMetadata<FParameters, decltype(FParameters::Field)>(#Field, offsetof(FParameters, Field))
#define WATER_DEPTH(Field) MakeRDGDepthStencilAttachmentBindingMetadata<FParameters, decltype(FParameters::Field)>(#Field, offsetof(FParameters, Field))
#define WATER_VALUE(Field, Type) MakeRDGValueParameterMemberMetadata<FParameters, decltype(FParameters::Field), Type>(#Field, offsetof(FParameters, Field))

		struct FSnapshotParameters
		{
			TRDGValueRead<FSceneColorPassResult> Base;
			FRDGTextureAccess Color;
			FRDGTextureAccess Depth;
			FRDGColorAttachmentBinding ColorOutput, DepthOutput;
			TRDGValueWrite<FSceneColorPassResult> Completion;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using FParameters = FSnapshotParameters;
				static const std::array Members{WATER_VALUE(Base, FSceneColorPassResult),
					WATER_READ(Color),
					WATER_READ(Depth), WATER_COLOR(ColorOutput), WATER_COLOR(DepthOutput), WATER_VALUE(Completion, FSceneColorPassResult)};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("FWaterSnapshotParameters", Members);
				return &Metadata;
			}
		};

		struct FDepthParameters
		{
			TRDGValueRead<FSceneColorPassResult> Snapshot;
			FRDGDepthStencilAttachmentBinding Depth;
			FRDGColorAttachmentBinding Coverage;
			TRDGValueWrite<FSceneColorPassResult> Completion;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using FParameters = FDepthParameters;
				static const std::array Members{WATER_VALUE(Snapshot, FSceneColorPassResult),
					WATER_DEPTH(Depth), WATER_COLOR(Coverage), WATER_VALUE(Completion, FSceneColorPassResult)};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("FWaterDepthParameters", Members);
				return &Metadata;
			}
		};

		struct FShadingParameters
		{
			TRDGValueRead<FSceneColorPassResult> Nearest;
			FRDGTextureAccess BackgroundColor, BackgroundDepth, Coverage;
			std::optional<FRDGTextureParameter> Irradiance, BrdfLut;
			std::optional<FRDGTextureAccess> DirectionalShadow;
			FRDGDepthStencilAttachmentBinding SceneDepth;
			FRDGColorAttachmentBinding Color, NormalRoughness, SpecularF0;
			TRDGValueWrite<FSceneColorPassResult> Completion;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using FParameters = FShadingParameters;
				static const std::array Members{WATER_VALUE(Nearest, FSceneColorPassResult), WATER_READ(BackgroundColor),
					WATER_READ(BackgroundDepth), WATER_READ(Coverage), WATER_TEXTURE(Irradiance), WATER_TEXTURE(BrdfLut),
					WATER_READ(DirectionalShadow), WATER_DEPTH(SceneDepth), WATER_COLOR(Color),
					WATER_COLOR(NormalRoughness), WATER_COLOR(SpecularF0), WATER_VALUE(Completion, FSceneColorPassResult)};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("FWaterShadingParameters", Members);
				return &Metadata;
			}
		};

		struct FReflectionParameters
		{
			TRDGValueRead<FSceneColorPassResult> Shading;
			FRDGTextureAccess Coverage, Depth, NormalRoughness, SpecularF0;
			FRDGTextureParameter Environment, BrdfLut;
			FRDGColorAttachmentBinding Color;
			TRDGValueWrite<FSceneColorPassResult> Completion;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using FParameters = FReflectionParameters;
				static const std::array Members{WATER_VALUE(Shading, FSceneColorPassResult),
					WATER_READ(Coverage), WATER_READ(Depth), WATER_READ(NormalRoughness), WATER_READ(SpecularF0),
					WATER_TEXTURE(Environment), WATER_TEXTURE(BrdfLut), WATER_COLOR(Color),
					WATER_VALUE(Completion, FSceneColorPassResult)};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("FWaterReflectionParameters", Members);
				return &Metadata;
			}
		};

#undef WATER_TEXTURE
#undef WATER_READ
#undef WATER_COLOR
#undef WATER_DEPTH
#undef WATER_VALUE

		auto DrawWaterSurfaces(FRHICommandListImmediate& Commands, const FSceneView& View, const FParallelMeshDrawCommandPass& Draws,
			FRHITexture* BackgroundColor, FRHITexture* BackgroundDepth, FRHITexture* Coverage, EWaterVolumeReadback Readback) -> bool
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
						FRHITexture* Texture = nullptr;
						if (Entry.Name == "WaterBackgroundColor") Texture = BackgroundColor;
						else if (Entry.Name == "WaterBackgroundDepth") Texture = BackgroundDepth;
						else if (Entry.Name == "WaterCoverage") Texture = Coverage;
						if (!Texture || Entry.ArraySize != 1 || Entry.RuntimeType != ERHIBindingType::Texture) return false;
						Found->second.Parameters.push_back({Texture, Entry.SetIndex, Entry.BindingIndex, 0, Entry.RuntimeType});
					}
				}
				if (!Draw.SubmitDraw(Commands, &Cache, {}, &Found->second)) return false;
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
			return PrepareWaterReflection_RenderThread(Geometry, Resolved.WaterReflection.emplace());
		return true;
	}

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, const FSceneView& View,
		const FSceneColorGraphOutput& Base,
		const FResolvedSceneResources& Resolved, const FFullscreenGeometryResources& Geometry,
		const FSceneEnvironmentInputs& Environment, std::optional<FRDGTextureHandle> DirectionalShadow,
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
		const auto Read = [](FRDGTextureHandle Handle, FRHITextureSubresourceRange Range = ColorRange) {
			return FRDGTextureAccess{Handle, Range, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
		};
		const auto SnapshotDone = Graph.CreateValue<FSceneColorPassResult>("Water.SnapshotResult", "scene-color-result");
		const auto DepthDone = Graph.CreateValue<FSceneColorPassResult>("Water.DepthResult", "scene-color-result");
		const auto ShadingDone = Graph.CreateValue<FSceneColorPassResult>("Water.ShadingResult", "scene-color-result");
		auto Snapshot = Graph.AllocParameters<FSnapshotParameters>();
		Snapshot->Base = {Base.Completion};
		Snapshot->Color = Read(Base.Color.Texture);
		Snapshot->Depth = Read(Base.Depth, DepthRange);
		Snapshot->ColorOutput = {BackgroundColor, ColorRange, ERHIRenderTargetLoadAction::DontCare};
		Snapshot->DepthOutput = {BackgroundDepth, ColorRange, ERHIRenderTargetLoadAction::DontCare};
		Snapshot->Completion = {SnapshotDone};
		(void)Graph.AddRasterPass("Water.Snapshot", std::move(Snapshot),
			[&View, &Geometry, &Draw = *Resolved.WaterSnapshot](FRHICommandListImmediate& Commands,
				const FSnapshotParameters& P, const FRDGParameterResolver& R) {
				auto& Result = R.WriteValue(P.Completion);
				Result = R.ReadValue(P.Base);
				if (!Result.IsSuccess()) return;
				auto* SceneColor = R.GetTexture(P.Color);
				DrawWaterSnapshot_RenderThread(Commands, View, Geometry, Draw, SceneColor, R.GetTexture(P.Depth));
			});

		auto Depth = Graph.AllocParameters<FDepthParameters>();
		Depth->Snapshot = {SnapshotDone};
		Depth->Depth = {Base.Depth, DepthRange};
		Depth->Coverage = {Coverage, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Depth->Completion = {DepthDone};
		(void)Graph.AddRasterPass("Water.NearestDepth", std::move(Depth),
			[&View, &DepthDraws](FRHICommandListImmediate& Commands, const FDepthParameters& P, const FRDGParameterResolver& R) {
				auto& Result = R.WriteValue(P.Completion);
				Result = R.ReadValue(P.Snapshot);
				if (!Result.IsSuccess()) return;
				SetWaterViewRect(Commands, View);
				FMeshDrawCommandStateCache Cache;
				for (const auto& Draw : DepthDraws.GetMeshDrawCommands())
					if (!Draw.SubmitDraw(Commands, &Cache)) { Result.Result = ERenderViewResult::RendererResourcesUnavailable; break; }
			});

		auto Shading = Graph.AllocParameters<FShadingParameters>();
		Shading->Nearest = {DepthDone};
		Shading->BackgroundColor = Read(BackgroundColor);
		Shading->BackgroundDepth = Read(BackgroundDepth);
		Shading->Coverage = Read(Coverage);
		// The accepted surface bindings already reference these textures.
		Shading->Irradiance = Environment.Irradiance;
		Shading->BrdfLut = Environment.BrdfLut;
		if (const auto* Shadow = Meshes.DirectionalShadowTexture; DirectionalShadow && Shadow)
			Shading->DirectionalShadow = Read(*DirectionalShadow,
				{GetTextureAspects(Shadow->GetFormat()), 0, Shadow->GetNumMips(), 0, Shadow->GetArraySize()});
		Shading->SceneDepth = {Base.Depth, DepthRange};
		Shading->Color = {Base.Color.Texture, ColorRange};
		Shading->NormalRoughness = {NormalRoughness, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Shading->SpecularF0 = {SpecularF0, ColorRange, ERHIRenderTargetLoadAction::Clear};
		Shading->Completion = {ShadingDone};
		(void)Graph.AddPass("Water.Shading", ERDGPassType::Graphics, std::move(Shading),
			[&View, &Draws, Readback](FRHICommandListImmediate& Commands, const FShadingParameters& P, const FRDGParameterResolver& R) {
				auto& Result = R.WriteValue(P.Completion);
				Result = R.ReadValue(P.Nearest);
				if (!Result.IsSuccess()) return;
				const auto Color = MakeRDGNativeAttachmentBinding(R.GetColorAttachment(P.Color));
				const auto Normal = MakeRDGNativeAttachmentBinding(R.GetColorAttachment(P.NormalRoughness));
				const auto Specular = MakeRDGNativeAttachmentBinding(R.GetColorAttachment(P.SpecularF0));
				const auto Depth = MakeRDGNativeAttachmentBinding(R.GetDepthStencilAttachment(P.SceneDepth));
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 3;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget = Color.Layout;
				Pass.RenderTargetLayout.ColorAttachments[1].RenderTarget = Normal.Layout;
				Pass.RenderTargetLayout.ColorAttachments[2].RenderTarget = Specular.Layout;
				Pass.RenderTargetLayout.bHasDepthStencil = true;
				Pass.RenderTargetLayout.DepthStencilAttachment = Depth.Layout;
				Color.BindColor(Pass, 0);
				Normal.BindColor(Pass, 1);
				Specular.BindColor(Pass, 2);
				Depth.BindDepthStencil(Pass);
				Commands.BeginRenderPass(Pass, "Water.Shading");
				SetWaterViewRect(Commands, View);
				if (!DrawWaterSurfaces(Commands, View, Draws, R.GetTexture(P.BackgroundColor),
					R.GetTexture(P.BackgroundDepth), R.GetTexture(P.Coverage), Readback))
					Result.Result = ERenderViewResult::RendererResourcesUnavailable;
				Commands.EndRenderPass();
			});
		if (!Resolved.WaterReflection || !Environment.Sampler || !Environment.Prefiltered || !Environment.BrdfLut)
			return {.Completion = ShadingDone, .Color = Base.Color, .Depth = Base.Depth};

		const auto ReflectionDone = Graph.CreateValue<FSceneColorPassResult>("Water.ReflectionResult", "scene-color-result");
		auto Reflection = Graph.AllocParameters<FReflectionParameters>();
		Reflection->Shading = {ShadingDone};
		Reflection->Coverage = Read(Coverage);
		Reflection->Depth = Read(Base.Depth, DepthRange);
		Reflection->NormalRoughness = Read(NormalRoughness);
		Reflection->SpecularF0 = Read(SpecularF0);
		Reflection->Environment = *Environment.Prefiltered;
		Reflection->BrdfLut = *Environment.BrdfLut;
		Reflection->Color = {Base.Color.Texture, ColorRange};
		Reflection->Completion = {ReflectionDone};
		(void)Graph.AddPass("Water.SkyReflection", ERDGPassType::Graphics, std::move(Reflection),
			[&View, &Geometry, &Draw = *Resolved.WaterReflection, Lighting = Resolved.Lighting.UniformBuffer,
				Sampler = Environment.Sampler](FRHICommandListImmediate& Commands, const FReflectionParameters& P, const FRDGParameterResolver& R) {
				auto& Result = R.WriteValue(P.Completion);
				Result = R.ReadValue(P.Shading);
				if (!Result.IsSuccess()) return;
				const auto Color = MakeRDGNativeAttachmentBinding(R.GetColorAttachment(P.Color));
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget = Color.Layout;
				Color.BindColor(Pass, 0);
				Commands.BeginRenderPass(Pass, "Water.SkyReflection");
				FWaterReflectionFragmentShader::FParameters Parameters;
				Parameters.WaterReflectionCoverage = R.GetTexture(P.Coverage);
				Parameters.WaterReflectionDepth = R.GetTexture(P.Depth);
				Parameters.WaterReflectionNormalRoughness = R.GetTexture(P.NormalRoughness);
				Parameters.WaterReflectionSpecularF0 = R.GetTexture(P.SpecularF0);
				Parameters.WaterReflectionEnvironment = R.GetTexture(P.Environment);
				Parameters.WaterReflectionBrdfLut = R.GetTexture(P.BrdfLut);
				Parameters.WaterReflectionSampler = Sampler;
				Parameters.WaterReflectionLighting = Lighting;
				if (!DrawWaterReflection_RenderThread(Commands, View, Geometry, Draw, Parameters))
					Result.Result = ERenderViewResult::RendererResourcesUnavailable;
				Commands.EndRenderPass();
			});
		return {.Completion = ReflectionDone, .Color = Base.Color, .Depth = Base.Depth};
	}
}

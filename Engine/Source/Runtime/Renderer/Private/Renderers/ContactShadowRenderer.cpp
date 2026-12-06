#include "Renderers/ContactShadowRenderer.h"
#include "Renderers/ComputePass.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/ScreenPass.h"

#include "RDG/RDG.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RenderPipelineCreation.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "Math/Operations.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	namespace
	{
		std::atomic<FContactShadowVisibilityRenderer::FTimingQuerySink>
			GContactVisibilityTimingQuerySink = nullptr;
		struct alignas(16) FContactVisibilityUniform
		{
			float InverseViewProjection[16]{};
			float ViewProjection[16]{};
			float ToLightMaxDistance[4]{0.0f, 0.0f, 0.0f, 0.20f};
			float SurfaceBiasReversedZ[4]{1.5f, 0.0005f, 0.0f, 0.0f};
			float Viewport[4]{1.0f, 1.0f, 0.0f, 0.0f};
			float Trace[4]{48.0f, 0.0f, 0.0f, 0.0f};
			static auto GetShaderConstantMembers() -> std::span<const FShaderConstantMember>;
		};
		static_assert(sizeof(FContactVisibilityUniform) == 192);

		auto FContactVisibilityUniform::GetShaderConstantMembers()
			-> std::span<const FShaderConstantMember>
		{
			static const std::array Members{
				FShaderConstantMember{"InverseViewProjection", offsetof(FContactVisibilityUniform, InverseViewProjection), 64},
				FShaderConstantMember{"ViewProjection", offsetof(FContactVisibilityUniform, ViewProjection), 64},
				FShaderConstantMember{"ToLightMaxDistance", offsetof(FContactVisibilityUniform, ToLightMaxDistance), 16},
				FShaderConstantMember{"SurfaceBiasReversedZ", offsetof(FContactVisibilityUniform, SurfaceBiasReversedZ), 16},
				FShaderConstantMember{"Viewport", offsetof(FContactVisibilityUniform, Viewport), 16},
				FShaderConstantMember{"Trace", offsetof(FContactVisibilityUniform, Trace), 16}};
			return Members;
		}

		class FContactVisibilityVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FContactVisibilityVertexShader, FGlobalShader,
				"/Engine/ContactShadow", EShaderFrequency::Vertex, "VertexMain");
		};

		class FContactVisibilityFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FContactVisibilityFragmentShader,
				"FContactShadowGraphicsPassParameters", ERDGPassType::Graphics)
				RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				RDG_SHADER_UNIFORM_BUFFER_LAYOUT(Params, FContactVisibilityUniform, ERHIBindingType::UniformBufferDynamic)
				RDG_SHADER_COLOR_ATTACHMENT_BINDING(Output)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FContactVisibilityFragmentShader, FGlobalShader,
				"/Engine/ContactShadow", EShaderFrequency::Fragment,
				"ContactVisibilityFragmentMain");
		};

		class FContactVisibilityComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FContactVisibilityComputeShader,
				"FContactShadowComputePassParameters", ERDGPassType::Compute)
				RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				RDG_SHADER_UNIFORM_BUFFER_LAYOUT(Params, FContactVisibilityUniform, ERHIBindingType::UniformBuffer)
				RDG_SHADER_TEXTURE_UAV(ContactVisibilityOutput, "RWTexture2D", ERDGUse::Write, true)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FContactVisibilityComputeShader, FGlobalShader,
				"/Engine/ContactShadow", EShaderFrequency::Compute,
				"ContactVisibilityComputeMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FContactVisibilityVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FContactVisibilityFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FContactVisibilityComputeShader);
		const FGlobalShaderSetRegistration GContactComputeShaderSet(
			"Renderer", "ContactVisibility.Compute",
			EShaderRequestEligibility::GameAndEditor,
			{&FContactVisibilityComputeShader::StaticType()});
		const FGlobalShaderSetRegistration GContactFragmentShaderSet(
			"Renderer", "ContactVisibility.Fragment",
			EShaderRequestEligibility::GameAndEditor,
			{&FContactVisibilityVertexShader::StaticType(),
			 &FContactVisibilityFragmentShader::StaticType()});


		auto CreateContactVisibilityUniformBuffer(FRHICommandListImmediate& CommandList,
			const FSceneView& View, const FVector3& LightDirection) -> FRHIUniformBufferRange
		{
			FMatrix InverseViewProjection;
			if (!Math::TryInverse(View.GetTranslatedWorldToClip(), InverseViewProjection, 1.0e-8))
				return {};
			FContactVisibilityUniform Uniform;
			for (uint32 Row = 0; Row < 4; ++Row)
				for (uint32 Col = 0; Col < 4; ++Col)
				{
					Uniform.InverseViewProjection[Row * 4 + Col] =
						static_cast<float>(InverseViewProjection[Col][Row]);
					Uniform.ViewProjection[Row * 4 + Col] =
						static_cast<float>(View.GetTranslatedWorldToClip()[Col][Row]);
				}
			const FVector3 ToLight = -Math::Normalize(LightDirection);
			Uniform.ToLightMaxDistance[0] = static_cast<float>(ToLight.x);
			Uniform.ToLightMaxDistance[1] = static_cast<float>(ToLight.y);
			Uniform.ToLightMaxDistance[2] = static_cast<float>(ToLight.z);
			Uniform.SurfaceBiasReversedZ[2] =
				View.DepthConvention == ESceneDepthConvention::ReversedZ ? 1.0f : 0.0f;
			Uniform.Viewport[0] = 1.0f / static_cast<float>(View.ViewRect.Width);
			Uniform.Viewport[1] = 1.0f / static_cast<float>(View.ViewRect.Height);
			Uniform.Viewport[2] = static_cast<float>(View.ViewRect.X);
			Uniform.Viewport[3] = static_cast<float>(View.ViewRect.Y);

			return CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		}

	} // namespace

	struct FContactShadowVisibilityRenderer::FState
	{
		struct FFragmentPayload
		{
			TShaderMapRef<FContactVisibilityVertexShader> VertexShader;
			TShaderMapRef<FContactVisibilityFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};
		struct FComputePayload
		{
			TShaderMapRef<FContactVisibilityComputeShader> ComputeShader;
			FComputePipelineStateInitializer PipelineInitializer;
		};
		std::optional<FFragmentPayload> FragmentResources;
		std::optional<FComputePayload> ComputeResources;
	};

	FContactShadowVisibilityRenderer::FContactShadowVisibilityRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: FullscreenGeometry(InFullscreenGeometry),
		  State(std::make_unique<FState>()) {}

	FContactShadowVisibilityRenderer::~FContactShadowVisibilityRenderer() = default;

	auto FContactShadowVisibilityRenderer::SetTimingQuerySink(FTimingQuerySink Sink)
		-> void
	{
		GContactVisibilityTimingQuerySink.store(Sink, std::memory_order_release);
	}

	auto FContactShadowVisibilityRenderer::SelectRoute(const FRouteInputs& Inputs)
		-> FRouteDecision
	{
		if (!Inputs.bRequested)
			return {ERoute::FactorOne, ERouteReason::DisabledOrUnneeded};
		if (!Inputs.bInputsValid)
			return {ERoute::FactorOne, ERouteReason::InvalidInputs};
		if (Inputs.Width == 0 || Inputs.Height == 0)
			return {ERoute::FactorOne, ERouteReason::InvalidExtent};
		const uint32 GroupCountX = CalculateGroupCount(Inputs.Width);
		const uint32 GroupCountY = CalculateGroupCount(Inputs.Height);
		const bool bComputeExtentSupported = Inputs.MaxGroupCountX != 0
			&& Inputs.MaxGroupCountY != 0 && GroupCountX <= Inputs.MaxGroupCountX
			&& GroupCountY <= Inputs.MaxGroupCountY;
		if (Inputs.bComputePayloadReady && Inputs.bComputeTargetReady
			&& bComputeExtentSupported)
			return {ERoute::Compute, ERouteReason::Compute};
		ERouteReason FragmentReason = ERouteReason::ComputePayloadUnavailable;
		if (Inputs.bComputePayloadReady && !Inputs.bComputeTargetReady)
			FragmentReason = ERouteReason::ComputeTargetUnavailable;
		else if (Inputs.bComputePayloadReady && Inputs.bComputeTargetReady
			&& !bComputeExtentSupported)
			FragmentReason = ERouteReason::ComputeExtentUnsupported;
		if (Inputs.bFragmentReady)
			return {ERoute::Fragment, FragmentReason};
		return {ERoute::FactorOne, ERouteReason::FragmentUnavailable};
	}

	auto FContactShadowVisibilityRenderer::DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"DirectionalContactVisibility", Width, Height, EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
			.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f));
	}
	auto FContactShadowVisibilityRenderer::DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"DirectionalContactVisibilityCompute", Width, Height,
			EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::Storage
				| ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::SourceCopy);
	}

	auto FContactShadowVisibilityRenderer::EnsureComputeResources_RenderThread()
		-> bool
	{
		using FPayload = FState::FComputePayload;
		State->ComputeResources.reset();
		FPayload Candidate;
		Candidate.ComputeShader =
			GetGlobalShaderMap().GetShader<FContactVisibilityComputeShader>();
		FRHIShader* ComputeRHI = Candidate.ComputeShader.GetRHIShader(false);
		if (ComputeRHI == nullptr)
			return false;
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = ComputeRHI;
		Initializer.PipelineLayout = Candidate.ComputeShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Pipeline = PipelineStateCache::PrecacheComputePipelineState(Candidate.PipelineInitializer);
			if (!Pipeline) return false;
			FRenderPipelinePreparationBatch::Add(Pipeline);
			if (Pipeline->GetState() == ERHIPipelineState::Failed || Pipeline->GetState() == ERHIPipelineState::Canceled) return false;
		}
		State->ComputeResources.emplace(std::move(Candidate));
		return true;
	}

	auto FContactShadowVisibilityRenderer::EnsureFragmentResources_RenderThread(
		FRHICommandListImmediate& CommandList) -> bool
	{
		using FPayload = FState::FFragmentPayload;
		State->FragmentResources.reset();
		FPayload Candidate;
		Candidate.VertexShader =
			GetGlobalShaderMap().GetShader<FContactVisibilityVertexShader>();
		Candidate.FragmentShader =
			GetGlobalShaderMap().GetShader<FContactVisibilityFragmentShader>();
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList))
			return false;
		FRHIShader* VertexRHI = Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI = Candidate.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr)
			return false;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeContactVisibilityOutput();
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration =
			Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout = Candidate.FragmentShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Candidate.PipelineInitializer);
			if (!Pipeline) return false;
			FRenderPipelinePreparationBatch::Add(Pipeline);
			if (Pipeline->GetState() == ERHIPipelineState::Failed || Pipeline->GetState() == ERHIPipelineState::Canceled) return false;
		}
		State->FragmentResources.emplace(std::move(Candidate));
		return true;
	}

	auto FContactShadowVisibilityRenderer::PrepareRoute_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneView& View,
		const FVector3& LightDirection,
		uint32 Width,
		uint32 Height, bool bForceFragment) -> FRouteDecision
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const auto Preference = bForceFragment ? EContactShadowRoutePreference::Fragment
			: View.Settings.DirectionalShadow.ContactRoutePreference;
		const double LightLengthSquared = Math::Dot(LightDirection, LightDirection);
		const bool bViewFits = View.ViewRect.X <= Width && View.ViewRect.Y <= Height
			&& View.ViewRect.Width <= Width - View.ViewRect.X
			&& View.ViewRect.Height <= Height - View.ViewRect.Y;
		const bool bInputsValid = View.ViewRect.Width != 0
			&& View.ViewRect.Height != 0 && bViewFits
			&& std::isfinite(LightLengthSquared) && LightLengthSquared > 1.0e-8;
		if (bInputsValid)
			EnsureComputeResources_RenderThread();
		const FRHICapabilities* Capabilities =
			GDynamicRHI != nullptr ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		FRouteInputs Inputs{
			.bRequested = true,
			.bInputsValid = bInputsValid,
			.bComputePayloadReady = State->ComputeResources.has_value(),
			.bComputeTargetReady = Preference != EContactShadowRoutePreference::Fragment,
			.bFragmentReady = false,
			.Width = Width,
			.Height = Height,
			.MaxGroupCountX = Capabilities != nullptr
				? Capabilities->MaxComputeWorkGroupCount[0] : 0,
			.MaxGroupCountY = Capabilities != nullptr
				? Capabilities->MaxComputeWorkGroupCount[1] : 0};
		FRouteDecision Decision = SelectRoute(Inputs);
		if (Decision.Route != ERoute::Compute && bInputsValid
			&& Preference != EContactShadowRoutePreference::Compute)
			EnsureFragmentResources_RenderThread(CommandList);
		Inputs.bFragmentReady = Preference != EContactShadowRoutePreference::Compute
			&& State->FragmentResources.has_value()
			&& FullscreenGeometry.GetVertexBuffer_RenderThread() != nullptr
			&& FullscreenGeometry.GetIndexBuffer_RenderThread() != nullptr;
		return SelectRoute(Inputs);
	}

	auto FContactShadowVisibilityRenderer::ReleaseResources_RenderThread() -> void
	{
		State->FragmentResources.reset();
		State->ComputeResources.reset();
	}

	auto GetContactShadowRDGParametersMetadata(FContactShadowVisibilityRenderer::ERoute Route)
		-> const FRDGParametersMetadata*
	{
		switch (Route)
		{
		case FContactShadowVisibilityRenderer::ERoute::Compute:
			return FContactVisibilityComputeShader::FParameters::GetRDGParametersMetadata();
		case FContactShadowVisibilityRenderer::ERoute::Fragment:
			return FContactVisibilityFragmentShader::FParameters::GetRDGParametersMetadata();
		default:
			return nullptr;
		}
	}

	auto AnalyzeContactShadowRequest(const FSceneView& View, const FPreparedDirectionalShadow* Shadow,
		const FRendererQualificationPolicy& Qualification, bool bProductionDeferred) -> std::optional<FContactShadowRequest>
	{
		if (!bProductionDeferred || !View.Settings.DirectionalShadow.bEnableContactShadows || !Shadow || !Shadow->View.bEnabled)
			return std::nullopt;
		return FContactShadowRequest{Shadow->View.LightDirection, Qualification.bForceFragmentContactVisibility};
	}

	auto PrepareContactShadow_RenderThread(FRHICommandListImmediate& Commands, FContactShadowVisibilityRenderer& Renderer,
		const FSceneView& View, FSceneTextureExtent Extent, const std::optional<FContactShadowRequest>& Request)
		-> std::optional<FContactShadowVisibilityRenderer::FRouteDecision>
	{
		if (!Request) return std::nullopt;
		return Renderer.PrepareRoute_RenderThread(Commands, View, Request->LightDirection, Extent.Width, Extent.Height,
			Request->bForceFragment);
	}

	auto AddContactShadowVisibilityPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FContactShadowFeatureInputs& Inputs) -> FContactShadowGraphOutput
	{
		using ERoute = FContactShadowVisibilityRenderer::ERoute;
		using EReason = FContactShadowVisibilityRenderer::ERouteReason;
		if (!Inputs.Prepared || !Inputs.Shadow || !Inputs.Resolved.DirectionalShadow
			|| !Inputs.Resolved.DirectionalShadow->bEnabled || !Inputs.GBuffer.bHasDrawCommands) return {};

		const auto PreparedContactRoute = *Inputs.Prepared;
		const auto Route = PreparedContactRoute.Route;
		const auto [Width, Height] = Inputs.Extent;
		auto& Renderer = Inputs.Renderer;
		auto& Stats = Inputs.Telemetry.View.ContactShadow;
		const auto& GBuffer = Inputs.GBuffer;
		const auto& Textures = GBuffer.Textures;
		const bool bHasInputs = Textures && GBuffer.Depth
			&& std::ranges::all_of(Textures->Colors, [](auto Color) { return Color != nullptr; });
		const auto UniformBuffer = Route != ERoute::FactorOne && bHasInputs
			? CreateContactVisibilityUniformBuffer(Commands, Inputs.View, Inputs.Shadow->View.LightDirection)
			: FRHIUniformBufferRange{};
		std::optional<EReason> Failure;
		if (Route == ERoute::FactorOne)
			Failure = PreparedContactRoute.Reason;
		else if (!UniformBuffer.Buffer)
			Failure = EReason::InvalidInputs;
		else if (Route == ERoute::Compute && !Renderer.State->ComputeResources)
			Failure = EReason::ComputePayloadUnavailable;
		else if (Route == ERoute::Fragment && (!Renderer.State->FragmentResources
			|| !Renderer.FullscreenGeometry.GetVertexBuffer_RenderThread() || !Renderer.FullscreenGeometry.GetIndexBuffer_RenderThread()))
			Failure = EReason::FragmentUnavailable;

		auto UpdateRetainedBytes = [&Stats, &Allocator = Inputs.Allocator] {
			Stats.ContactShadowRetainedBytes = Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::ContactFragment)
				+ Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::ContactCompute);
		};
		if (Failure)
		{
			UpdateRetainedBytes();
			++Stats.ContactShadowRouteReasons[static_cast<size_t>(*Failure)];
			++Stats.ContactShadowPassFailures;
			++Stats.ContactShadowFactorOneViews;
			return {};
		}

		const bool bCompute = Route == ERoute::Compute;
		const auto Visibility = Graph.CreateTexture({
			.Texture = bCompute ? Renderer.DescribeComputeTarget(Width, Height) : Renderer.DescribeFragmentTarget(Width, Height),
			.ObservationTag = static_cast<uint32>(bCompute ? ERDGAllocationObservation::ContactCompute : ERDGAllocationObservation::ContactFragment)},
			bCompute ? "Scene.ContactShadowVisibility.Compute" : "Scene.ContactShadowVisibility.Fragment");
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		auto FillCommonParameters = [&](auto& Parameters) {
			Parameters.Params = UniformBuffer;
			Parameters.GBufferMaterial = Graph.CreateSRV(Textures->Colors[0], ColorRange);
			Parameters.GBufferNormals = Graph.CreateSRV(Textures->Colors[1], ColorRange);
			Parameters.GBufferSurface = Graph.CreateSRV(Textures->Colors[2], ColorRange);
			Parameters.SceneDepth = Graph.CreateSRV(GBuffer.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
		};
		auto Execute = [&Renderer = Inputs.Renderer, &View = Inputs.View, &Stats = Inputs.Telemetry.View.ContactShadow,
			PreparedContactRoute, Width, Height, UpdateRetainedBytes](FRHICommandListImmediate& PassCommands, const auto& Parameters, const auto& Draw) {
			using FParameters = std::remove_cvref_t<decltype(Parameters)>;
			constexpr bool bCompute = std::same_as<FParameters, FContactVisibilityComputeShader::FParameters>;
			UpdateRetainedBytes();
			auto BeginTiming = [&PassCommands](FContactShadowVisibilityRenderer::FTimingQuerySink Sink) {
				FGPUTimingQueryRHIRef Query;
				if (Sink != nullptr && ShouldSampleRHIGPUTiming())
				{
					Query = GDynamicRHI->RHICreateGPUTimingQuery();
					if (Query) PassCommands.BeginGPUTimingQuery(Query);
				}
				return Query;
			};
			const auto TimingSink = GContactVisibilityTimingQuerySink.load(std::memory_order_acquire);
			FGPUTimingQueryRHIRef TimingQuery;
			if constexpr (bCompute)
			{
				TimingQuery = BeginTiming(TimingSink);
				RendererPrivate::DispatchComputeShader(PassCommands, Draw.PipelineInitializer, Draw.ComputeShader, Parameters,
					{FContactShadowVisibilityRenderer::CalculateGroupCount(Width), FContactShadowVisibilityRenderer::CalculateGroupCount(Height), 1});
				++Stats.ContactShadowComputeViews;
				++Stats.ContactShadowDispatches;
			}
			else
			{
				TimingQuery = BeginTiming(TimingSink);
				RendererPrivate::DrawScreenPass(PassCommands, Renderer.FullscreenGeometry, View.ViewRect, Draw.PipelineInitializer,
					[&] { SetShaderParameters(PassCommands, Draw.FragmentShader, Parameters); });
				++Stats.ContactShadowFragmentViews;
				++Stats.ContactShadowDraws;
			}

			if (TimingQuery)
			{
				PassCommands.EndGPUTimingQuery(TimingQuery);
				TimingSink(TimingQuery, PreparedContactRoute.Route);
			}
			Stats.ContactShadowActiveBytes = FContactShadowVisibilityRenderer::CalculateTargetBytes(Width, Height);
			++Stats.ContactShadowRouteReasons[static_cast<size_t>(PreparedContactRoute.Reason)];
			++Stats.ContactShadowEnabledViews;
		};

		if (bCompute)
		{
			auto P = Graph.AllocParameters<FContactVisibilityComputeShader::FParameters>();
			FillCommonParameters(P.Get());
			P->ContactVisibilityOutput = Graph.CreateUAV(Visibility, ColorRange);
			const auto& Draw = *Renderer.State->ComputeResources;
			ClearUnusedGraphResources(P, Draw.ComputeShader);
			const auto Pass = Graph.AddPass(ContactShadowVisibilityPassName, ERDGPassType::Compute, P,
				[Execute, Draw](FRHICommandListImmediate& Cmd, const auto& Params, const FRDGParameterResolver&) {
					Execute(Cmd, Params, Draw);
				});
			Graph.SetPassAsyncComputeEligible(Pass);
		}
		else
		{
			auto P = Graph.AllocParameters<FContactVisibilityFragmentShader::FParameters>();
			FillCommonParameters(P.Get());
			P->Output = {Visibility, ColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			const auto& Draw = *Renderer.State->FragmentResources;
			ClearUnusedGraphResources(P, {Draw.VertexShader.GetShader(), Draw.FragmentShader.GetShader()});
			FRDGRasterPassOptions Options;
			Options.ColorClearValues[0] = FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f);
			Graph.AddRasterPass(ContactShadowVisibilityPassName, P,
				[Execute, Draw](FRHICommandListImmediate& Cmd, const auto& Params, const FRDGParameterResolver&) {
					Execute(Cmd, Params, Draw);
				}, Options);
		}
		return {.Visibility = Visibility};
	}
} // namespace Durin

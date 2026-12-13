#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/ComputePass.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/ScreenPass.h"

#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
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
				RENDER_TARGET_BINDING_SLOTS()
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

	struct FPreparedContactShadow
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
		ContactShadow::FRouteDecision Decision;
		std::variant<std::monostate, FComputePayload, FFragmentPayload> Draw;
	};

	TRendererSampleChannel<ContactShadow::FTimingQuerySink> ContactShadow::TimingSamples;

	auto ContactShadow::SelectRoute(const FRouteInputs& Inputs)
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

	static auto DescribeFragmentTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"DirectionalContactVisibility", Width, Height, EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
			.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f));
	}
	static auto DescribeComputeTarget(
		uint32 Width, uint32 Height) -> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"DirectionalContactVisibilityCompute", Width, Height,
			EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::Storage
				| ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::SourceCopy);
	}

	static auto PrepareContactComputeDraw() -> std::optional<FPreparedContactShadow::FComputePayload>
	{
		FPreparedContactShadow::FComputePayload Candidate;
		Candidate.ComputeShader =
			GetGlobalShaderMap().GetShader<FContactVisibilityComputeShader>();
		FRHIShader* ComputeRHI = Candidate.ComputeShader.GetRHIShader(false);
		if (ComputeRHI == nullptr)
			return std::nullopt;
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = ComputeRHI;
		Initializer.PipelineLayout = Candidate.ComputeShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines()
			&& !FRenderPipelinePreparationBatch::PrecacheComputePipeline(Candidate.PipelineInitializer)) return std::nullopt;
		return Candidate;
	}

	static auto PrepareContactFragmentDraw(
		FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry) -> std::optional<FPreparedContactShadow::FFragmentPayload>
	{
		FPreparedContactShadow::FFragmentPayload Candidate;
		Candidate.VertexShader =
			GetGlobalShaderMap().GetShader<FContactVisibilityVertexShader>();
		Candidate.FragmentShader =
			GetGlobalShaderMap().GetShader<FContactVisibilityFragmentShader>();
		FullscreenGeometry.EnsureResources_RenderThread(CommandList);
		FRHIShader* VertexRHI = Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI = Candidate.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr)
			return std::nullopt;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeContactVisibilityOutput();
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration =
			Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = FullscreenGeometry.GetRasterizerState_RenderThread();
		Initializer.PipelineLayout = Candidate.FragmentShader.GetPipelineLayout();
		Candidate.PipelineInitializer = Initializer;
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines()
			&& !FRenderPipelinePreparationBatch::PrecacheGraphicsPipeline(Candidate.PipelineInitializer)) return std::nullopt;
		return Candidate;
	}

	auto PrepareContactShadow_RenderThread(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
		const FSceneView& View, FSceneTextureExtent Extent, const std::optional<FContactShadowRequest>& Request)
		-> std::shared_ptr<const FPreparedContactShadow>
	{
		if (!Request) return {};
		const auto [Width, Height] = Extent;
		const auto& LightDirection = Request->LightDirection;
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		const auto Preference = View.Settings.DirectionalShadow.ContactRoutePreference;
		const double LightLengthSquared = Math::Dot(LightDirection, LightDirection);
		const bool bViewFits = View.ViewRect.X <= Width && View.ViewRect.Y <= Height
			&& View.ViewRect.Width <= Width - View.ViewRect.X
			&& View.ViewRect.Height <= Height - View.ViewRect.Y;
		const bool bInputsValid = View.ViewRect.Width != 0
			&& View.ViewRect.Height != 0 && bViewFits
			&& std::isfinite(LightLengthSquared) && LightLengthSquared > 1.0e-8;
		auto Compute = bInputsValid ? PrepareContactComputeDraw() : std::nullopt;
		const FRHICapabilities* Capabilities =
			GDynamicRHI != nullptr ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		ContactShadow::FRouteInputs Inputs{
			.bRequested = true,
			.bInputsValid = bInputsValid,
			.bComputePayloadReady = Compute.has_value(),
			.bComputeTargetReady = Preference != EContactShadowRoutePreference::Fragment,
			.bFragmentReady = false,
			.Width = Width,
			.Height = Height,
			.MaxGroupCountX = Capabilities != nullptr
				? Capabilities->MaxComputeWorkGroupCount[0] : 0,
			.MaxGroupCountY = Capabilities != nullptr
				? Capabilities->MaxComputeWorkGroupCount[1] : 0};
		auto Prepared = std::make_shared<FPreparedContactShadow>();
		Prepared->Decision = ContactShadow::SelectRoute(Inputs);
		if (Prepared->Decision.Route == ContactShadow::ERoute::Compute)
			Prepared->Draw = std::move(*Compute);
		else if (bInputsValid && Preference != EContactShadowRoutePreference::Compute)
		{
			auto Fragment = PrepareContactFragmentDraw(CommandList, FullscreenGeometry);
			Inputs.bFragmentReady = Fragment && FullscreenGeometry.GetVertexBuffer_RenderThread()
				&& FullscreenGeometry.GetIndexBuffer_RenderThread();
			Prepared->Decision = ContactShadow::SelectRoute(Inputs);
			if (Prepared->Decision.Route == ContactShadow::ERoute::Fragment)
				Prepared->Draw = std::move(*Fragment);
		}
		return Prepared;
	}

	auto GetContactShadowRDGParametersMetadata(ContactShadow::ERoute Route)
		-> const FRDGParametersMetadata*
	{
		switch (Route)
		{
		case ContactShadow::ERoute::Compute:
			return FContactVisibilityComputeShader::FParameters::GetRDGParametersMetadata();
		case ContactShadow::ERoute::Fragment:
			return FContactVisibilityFragmentShader::FParameters::GetRDGParametersMetadata();
		default:
			return nullptr;
		}
	}

	auto AnalyzeContactShadowRequest(const FSceneView& View, const FPreparedDirectionalShadow* Shadow,
		bool bProductionDeferred) -> std::optional<FContactShadowRequest>
	{
		if (!bProductionDeferred || !View.Settings.DirectionalShadow.bEnableContactShadows || !Shadow || !Shadow->View.bEnabled)
			return std::nullopt;
		return FContactShadowRequest{Shadow->View.LightDirection};
	}

	auto AddContactShadowVisibilityPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FContactShadowFeatureInputs& Inputs) -> FContactShadowGraphOutput
	{
		using ERoute = ContactShadow::ERoute;
		using EReason = ContactShadow::ERouteReason;
		const auto& Prepared = Inputs.Resolved.ContactShadow;
		if (!Prepared || !Inputs.Shadow || !Inputs.Resolved.DirectionalShadow
			|| !Inputs.Resolved.DirectionalShadow->bEnabled || !Inputs.GBuffer.bHasDrawCommands) return {};

		const auto PreparedContactRoute = Prepared->Decision;
		const auto Route = PreparedContactRoute.Route;
		const auto [Width, Height] = Inputs.Extent;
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

		auto GetRetainedBytes = [&Allocator = Inputs.Allocator] {
			return Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::ContactFragment)
				+ Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::ContactCompute);
		};
		if (Failure)
		{
			Stats.ContactShadowRetainedBytes = GetRetainedBytes();
			++Stats.ContactShadowRouteReasons[static_cast<size_t>(*Failure)];
			++Stats.ContactShadowPassFailures;
			++Stats.ContactShadowFactorOneViews;
			return {};
		}

		const bool bCompute = Route == ERoute::Compute;
		const auto Visibility = Graph.CreateTexture({
			.Texture = bCompute ? DescribeComputeTarget(Width, Height) : DescribeFragmentTarget(Width, Height),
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
		auto WithTimingAndStats = [&](auto Record) {
			return [Record = std::move(Record), &Stats, PreparedContactRoute, GetRetainedBytes,
				TargetBytes = ContactShadow::CalculateTargetBytes(Width, Height)](FRHICommandListImmediate& Cmd) {
				Stats.ContactShadowRetainedBytes = GetRetainedBytes();
				const auto TimingSink = ContactShadow::TimingSamples.Get();
				FGPUTimingQueryRHIRef Query;
				if (TimingSink && ShouldSampleRHIGPUTiming())
				{
					Query = GDynamicRHI->RHICreateGPUTimingQuery();
					if (Query) Cmd.BeginGPUTimingQuery(Query);
				}

				Record(Cmd);
				if (PreparedContactRoute.Route == ERoute::Compute)
				{
					++Stats.ContactShadowDispatches;
				}
				else
				{
					++Stats.ContactShadowDraws;
				}
				if (Query)
				{
					Cmd.EndGPUTimingQuery(Query);
					TimingSink(Query, PreparedContactRoute.Route);
				}
				Stats.ContactShadowActiveBytes = TargetBytes;
				++Stats.ContactShadowRouteReasons[static_cast<size_t>(PreparedContactRoute.Reason)];
			};
		};

		if (bCompute)
		{
			auto P = Graph.AllocParameters<FContactVisibilityComputeShader::FParameters>();
			FillCommonParameters(P.Get());
			P->ContactVisibilityOutput = Graph.CreateUAV(Visibility, ColorRange);
			const auto& Draw = std::get<FPreparedContactShadow::FComputePayload>(Prepared->Draw);
			ClearUnusedGraphResources(P, Draw.ComputeShader);
			const auto* Params = &P.Get();
			const std::array<uint32, 3> GroupCount{ContactShadow::CalculateGroupCount(Width), ContactShadow::CalculateGroupCount(Height), 1};
			const auto Pass = Graph.AddPass(RDG_EVENT_NAME(ContactShadowVisibilityPassName), ERDGPassType::Compute, P,
				WithTimingAndStats([Draw, Params, GroupCount](FRHICommandListImmediate& Cmd) {
					RendererPrivate::DispatchComputeShader(Cmd, Draw.PipelineInitializer, Draw.ComputeShader, *Params, GroupCount);
				}));
			Graph.SetPassAsyncComputeEligible(Pass);
		}
		else
		{
			auto P = Graph.AllocParameters<FContactVisibilityFragmentShader::FParameters>();
			FillCommonParameters(P.Get());
			P->RenderTargets[0] = {Visibility, ColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			const auto& Draw = std::get<FPreparedContactShadow::FFragmentPayload>(Prepared->Draw);
			ClearUnusedGraphResources(P, {Draw.VertexShader.GetShader(), Draw.FragmentShader.GetShader()});
			FRDGRasterPassOptions Options;
			Options.ColorClearValues[0] = FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f);
			const auto* Params = &P.Get();
			Graph.AddRasterPass(RDG_EVENT_NAME(ContactShadowVisibilityPassName), P,
				WithTimingAndStats([Draw, Params, &Geometry = Inputs.FullscreenGeometry, Rect = Inputs.View.ViewRect](FRHICommandListImmediate& Cmd) {
					RendererPrivate::DrawScreenPass(Cmd, Geometry, Rect, Draw.PipelineInitializer,
						[&] { SetShaderParameters(Cmd, Draw.FragmentShader, *Params); });
				}), Options);
		}
		return {.Visibility = Visibility};
	}
} // namespace Durin

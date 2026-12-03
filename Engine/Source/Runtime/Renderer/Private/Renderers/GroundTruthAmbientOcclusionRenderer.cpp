#include "Renderers/GroundTruthAmbientOcclusionRenderer.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ScreenPass.h"
#include "Math/Operations.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameterStruct.h"

#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	namespace
	{
		class FGTAOVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOVertexShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion",
				EShaderFrequency::Vertex, "VertexMain");
		};

		enum class EGTAOStageResult : uint8 { Unavailable, RawFailed, FilterFailed, ResolveFailed, Complete };
		enum class EGTAOStage : uint8 { Selector, Raw, Horizontal, Vertical, Resolve, RawDiagnostic };

		#define DURIN_GTAO_STAGE_PARAMETERS \
			DURIN_RDG_SHADER_OPTIONAL_VALUE_READ(GBufferReady, FGBufferPassResult) \
			DURIN_RDG_SHADER_OPTIONAL_VALUE_READ(Previous, EGTAOStageResult) \
			DURIN_RDG_SHADER_VALUE_WRITE(Completion, EGTAOStageResult) \
			DURIN_RDG_SHADER_MANAGED_COLOR_ATTACHMENT(Output, ERHIRenderTargetLoadAction::Clear, \
				ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)

		#define DURIN_GTAO_RAW_PARAMETERS(ShaderType) \
			DURIN_BEGIN_RDG_SHADER_PARAMETER_STRUCT(ShaderType, #ShaderType, ERDGPassType::Graphics) \
				DURIN_RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D") \
				DURIN_RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D") \
				DURIN_RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D") \
				DURIN_RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(View) \
				DURIN_RDG_SHADER_TEXTURE_SRV(RawSelector, "Texture2D") \
				DURIN_GTAO_STAGE_PARAMETERS \
			DURIN_END_RDG_SHADER_PARAMETER_STRUCT()

		#define DURIN_GTAO_FILTER_PARAMETERS(ShaderType) \
			DURIN_BEGIN_RDG_SHADER_PARAMETER_STRUCT(ShaderType, #ShaderType, ERDGPassType::Graphics) \
				DURIN_RDG_SHADER_REQUIRED_TEXTURE_SRV(FilterInputVisibility, "Texture2D") \
				DURIN_RDG_SHADER_TEXTURE_SRV(FilterGBufferNormals, "Texture2D") \
				DURIN_RDG_SHADER_TEXTURE_SRV(FilterGBufferSurface, "Texture2D") \
				DURIN_RDG_SHADER_TEXTURE_SRV(FilterSceneDepth, "Texture2D") \
				DURIN_RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Filter) \
				DURIN_RDG_SHADER_REQUIRED_TEXTURE_SRV(FilterSelector, "Texture2D") \
				DURIN_GTAO_STAGE_PARAMETERS \
			DURIN_END_RDG_SHADER_PARAMETER_STRUCT()

		class FGTAORawFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_GTAO_RAW_PARAMETERS(FGTAORawFragmentShader)
			DURIN_DECLARE_GLOBAL_SHADER(FGTAORawFragmentShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion", EShaderFrequency::Fragment, "RawFragmentMain");
		};

		class FGTAOSelectorFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_GTAO_RAW_PARAMETERS(FGTAOSelectorFragmentShader)
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOSelectorFragmentShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion", EShaderFrequency::Fragment, "SelectorFragmentMain");
		};

		class FGTAOHalfRawFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_GTAO_RAW_PARAMETERS(FGTAOHalfRawFragmentShader)
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOHalfRawFragmentShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion", EShaderFrequency::Fragment, "HalfRawFragmentMain");
		};

		class FGTAOFilterFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_GTAO_FILTER_PARAMETERS(FGTAOFilterFragmentShader)
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOFilterFragmentShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion", EShaderFrequency::Fragment, "BilateralFragmentMain");
		};

		class FGTAOHalfFilterFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_GTAO_FILTER_PARAMETERS(FGTAOHalfFilterFragmentShader)
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOHalfFilterFragmentShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion", EShaderFrequency::Fragment, "HalfBilateralFragmentMain");
		};

		class FGTAOResolveFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_GTAO_FILTER_PARAMETERS(FGTAOResolveFragmentShader)
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOResolveFragmentShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion", EShaderFrequency::Fragment, "ResolveFragmentMain");
		};

		#undef DURIN_GTAO_RAW_PARAMETERS
		#undef DURIN_GTAO_FILTER_PARAMETERS
		#undef DURIN_GTAO_STAGE_PARAMETERS
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAOVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAORawFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAOSelectorFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAOHalfRawFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAOFilterFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAOHalfFilterFragmentShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGTAOResolveFragmentShader);
		const FGlobalShaderSetRegistration GGtaoRawShaderSet(
			"Renderer", "GroundTruthAmbientOcclusion.Raw",
			EShaderRequestEligibility::GameAndEditor,
			{&FGTAOVertexShader::StaticType(),
			 &FGTAORawFragmentShader::StaticType(),
			 &FGTAOSelectorFragmentShader::StaticType(),
			 &FGTAOHalfRawFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GGtaoFilterShaderSet(
			"Renderer", "GroundTruthAmbientOcclusion.Filter",
			EShaderRequestEligibility::GameAndEditor,
			{&FGTAOVertexShader::StaticType(),
			 &FGTAOFilterFragmentShader::StaticType(),
			 &FGTAOHalfFilterFragmentShader::StaticType(),
			 &FGTAOResolveFragmentShader::StaticType()});
	}

	namespace
	{
		template<typename TPixelShader>
		auto MakeGTAOPipeline(const TShaderMapRef<FGTAOVertexShader>& Vertex, const TShaderMapRef<TPixelShader>& Pixel,
			const FVertexDeclarationRHIRef& Declaration, const FRasterizerStateRHIRef& Rasterizer,
			FGraphicsPipelineStateInitializer& Pipeline) -> bool
		{
			Pipeline.BoundShaders.VertexShader = Vertex.GetRHIShader(false);
			Pipeline.BoundShaders.FragmentShader = Pixel.GetRHIShader(false);
			if (!Pipeline.BoundShaders.VertexShader || !Pipeline.BoundShaders.FragmentShader) return false;
			Pipeline.VertexDeclaration = Declaration;
			Pipeline.RasterizerState = Rasterizer;
			Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeGroundTruthAmbientOcclusionOutput();
			Pipeline.PipelineLayout = Pixel.GetPipelineLayout();
			return true;
		}
	}

	FGroundTruthAmbientOcclusionRenderer::FGroundTruthAmbientOcclusionRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: FullscreenGeometry(InFullscreenGeometry)
	{
	}

	FGroundTruthAmbientOcclusionRenderer::~FGroundTruthAmbientOcclusionRenderer() = default;

	auto FGroundTruthAmbientOcclusionRenderer::EnsureGeometry_RenderThread(FRHICommandListImmediate& CommandList) -> bool
	{
		if (!Rasterizer) Rasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		return Rasterizer && FullscreenGeometry.EnsureResources_RenderThread(CommandList)
			&& FullscreenGeometry.GetVertexBuffer_RenderThread() && FullscreenGeometry.GetIndexBuffer_RenderThread();
	}

	auto FGroundTruthAmbientOcclusionRenderer::EnsureResources_RenderThread(
		FRHICommandListImmediate& CommandList, FViewResourcePreparation::FBatch& Preparation, std::optional<EGroundTruthAmbientOcclusionQuality> Quality) -> bool
	{
		if (!Preparation.Observe(EnsureGeometry_RenderThread(CommandList))) return false;
		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FGTAOVertexShader>();
		if (!Preparation.Observe(Vertex.GetRHIShader(false) != nullptr)) return false;
		const auto Check = [&](const auto& Pixel, const char* Name) {
			if (!Preparation.IsPrecaching()) return Pixel.GetRHIShader(false) != nullptr;
			FGraphicsPipelineStateInitializer Pipeline;
			if (!MakeGTAOPipeline(Vertex, Pixel, FullscreenGeometry.GetVertexDeclaration_RenderThread(), Rasterizer, Pipeline))
				return false;
			return Preparation.PrecacheGraphicsPipeline(Pipeline, Name);
		};
		const bool bFull = Quality != EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const bool bHalf = Quality != EGroundTruthAmbientOcclusionQuality::FullResolution;
		const bool bFullReady = Preparation.PrepareVariant(bFull, [&] {
			return Check(Map.GetShader<FGTAORawFragmentShader>(), "GroundTruthAmbientOcclusionRawPipeline")
				&& Check(Map.GetShader<FGTAOFilterFragmentShader>(), "GroundTruthAmbientOcclusionFilterPipeline");
		});
		const bool bHalfReady = Preparation.PrepareVariant(bHalf, [&] {
			return Check(Map.GetShader<FGTAOSelectorFragmentShader>(), "GroundTruthAmbientOcclusionSelectorPipeline")
				&& Check(Map.GetShader<FGTAOHalfRawFragmentShader>(), "GroundTruthAmbientOcclusionHalfRawPipeline")
				&& Check(Map.GetShader<FGTAOHalfFilterFragmentShader>(), "GroundTruthAmbientOcclusionHalfFilterPipeline")
				&& Check(Map.GetShader<FGTAOResolveFragmentShader>(), "GroundTruthAmbientOcclusionResolvePipeline");
		});
		return bFullReady && bHalfReady;
	}

	auto FGroundTruthAmbientOcclusionRenderer::DescribeTargets(
		uint32 Width, uint32 Height,
		EGroundTruthAmbientOcclusionQuality Quality)
		-> std::vector<FRHITextureCreateDesc>
	{
		const bool bHalf =
			Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const uint32 NativeWidth = bHalf ? CalculateHalfExtent(Width) : Width;
		const uint32 NativeHeight = bHalf ? CalculateHalfExtent(Height) : Height;
		const auto Desc = FRHITextureCreateDesc::Create2D(
			bHalf ? "GroundTruthAmbientOcclusionHalfRaw"
				: "GroundTruthAmbientOcclusionRaw",
			NativeWidth, NativeHeight,
			EPixelFormat::R8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::SourceCopy)
			.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f));
		auto ScratchDesc = Desc;
		ScratchDesc.DebugName = bHalf
			? "GroundTruthAmbientOcclusionHalfScratch"
			: "GroundTruthAmbientOcclusionScratch";
		std::vector<FRHITextureCreateDesc> Descriptions{Desc, ScratchDesc};
		if (bHalf)
		{
			auto SelectorDesc = Desc;
			SelectorDesc.DebugName =
				"GroundTruthAmbientOcclusionRepresentativeSelector";
			SelectorDesc.ClearValue =
				FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f);
			auto ResolvedDesc = FRHITextureCreateDesc::Create2D(
				"GroundTruthAmbientOcclusionResolved", Width, Height,
				EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy)
				.SetClearValue(FClearValueBinding(1.0f, 1.0f, 1.0f, 1.0f));
			Descriptions.push_back(SelectorDesc);
			Descriptions.push_back(ResolvedDesc);
		}
		return Descriptions;
	}

	namespace
	{
		constexpr FRHITextureSubresourceRange GTAOColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange GTAODepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		using FGTAOQuery = TScopedRendererGPUTimingQuery<FGroundTruthAmbientOcclusionTimingQuerySink>;

		// All GTAO stages record on the graphics command list. The raw, filter,
		// and feature samples each span more than one pass on the half route.
		struct FGTAOTiming
		{
			std::optional<FGTAOQuery> Feature, Raw, Filter, Resolve;

			auto Begin(FRHICommandListImmediate& Commands, EGTAOStage Stage) -> void
			{
				switch (Stage)
				{
				case EGTAOStage::Selector:
				case EGTAOStage::Raw:
					if (!Raw)
					{
						Feature.emplace(Commands, GetGroundTruthAmbientOcclusionFeatureTimingQuerySink());
						Raw.emplace(Commands, GetGroundTruthAmbientOcclusionTimingQuerySink());
					}
					break;
				case EGTAOStage::Horizontal:
					Filter.emplace(Commands, GetGroundTruthAmbientOcclusionFilterTimingQuerySink());
					break;
				case EGTAOStage::Resolve:
					Resolve.emplace(Commands, GetGroundTruthAmbientOcclusionResolveTimingQuerySink());
					break;
				default: break;
				}
			}

			auto EndStage(FRHICommandListImmediate& Commands, EGTAOStage Stage, bool bHalf) -> void
			{
				switch (Stage)
				{
				case EGTAOStage::Raw:
					Raw->Commit();
					break;
				case EGTAOStage::Vertical:
					Filter->End();
					if (!bHalf)
					{
						// Keep the zero-work resolve timing sample for the full route.
						Resolve.emplace(Commands, GetGroundTruthAmbientOcclusionResolveTimingQuerySink());
						Resolve->Commit();
						Feature->End();
					}
					break;
				case EGTAOStage::Resolve:
					Resolve->Commit();
					Feature->End();
					break;
				default: break;
				}
			}

			auto Finish(bool bSucceeded) -> void
			{
				if (Raw) Raw->End();
				if (Filter) Filter->End();
				if (Resolve) Resolve->End();
				if (Feature) Feature->End();
				if (bSucceeded)
				{
					Feature->Commit();
					Filter->Commit();
				}
				Resolve.reset();
				Filter.reset();
				Raw.reset();
				Feature.reset();
			}
		};

		struct FGTAOCompletionParameters
		{
			TRDGValueRead<EGTAOStageResult> FilteredOrResolved;
			std::optional<TRDGValueRead<EGTAOStageResult>> RawDiagnostic;
			FRDGTextureParameter Filtered;
			TRDGValueWrite<FGroundTruthAmbientOcclusionPassResult> Completion;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using P = FGTAOCompletionParameters;
				static const std::array Members{
					MakeRDGValueParameterMemberMetadata<P, decltype(FilteredOrResolved), EGTAOStageResult>(
						"FilteredOrResolved", offsetof(P, FilteredOrResolved)),
					MakeRDGValueParameterMemberMetadata<P, decltype(RawDiagnostic), EGTAOStageResult>(
						"RawDiagnostic", offsetof(P, RawDiagnostic)),
					MakeRDGTextureReadMetadata<P, decltype(Filtered)>("Filtered", offsetof(P, Filtered)),
					MakeRDGValueParameterMemberMetadata<P, decltype(Completion), FGroundTruthAmbientOcclusionPassResult>(
						"Completion", offsetof(P, Completion))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FGTAOCompletionParameters", Members);
				return &Metadata;
			}
		};

		auto StageFailure(EGTAOStage Stage) -> EGTAOStageResult
		{
			switch (Stage)
			{
			case EGTAOStage::Horizontal:
			case EGTAOStage::Vertical:
				return EGTAOStageResult::FilterFailed;
			case EGTAOStage::Resolve:
				return EGTAOStageResult::ResolveFailed;
			default:
				return EGTAOStageResult::RawFailed;
			}
		}

		auto ToViewport(FGroundTruthAmbientOcclusionRenderer::FRectangle Rect) -> FVector4f
		{
			return {static_cast<float>(Rect.X), static_cast<float>(Rect.Y),
				static_cast<float>(Rect.Width), static_cast<float>(Rect.Height)};
		}
	}

	auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FAmbientOcclusionFeatureInputs& Inputs) -> FAmbientOcclusionGraphOutput
	{
		if (!Inputs.Feature.bEnabled) return {};
		using FRenderer = FGroundTruthAmbientOcclusionRenderer;
		const auto& View = Inputs.View;
		auto& Renderer = Inputs.Renderer;
		const auto [Width, Height] = Inputs.Extent;
		const auto Quality = Inputs.Feature.Quality;
		const bool bHalf = Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const auto Debug = Inputs.Options.GroundTruthAmbientOcclusionDebugMode;
		const FRenderer::FRectangle FullRect{View.ViewRect.X, View.ViewRect.Y, View.ViewRect.Width, View.ViewRect.Height};
		const auto HalfRect = FRenderer::MapFullRectangleToHalf(FullRect);
		const auto DrawRect = bHalf ? HalfRect : FullRect;
		const uint32 NativeWidth = bHalf ? FRenderer::CalculateHalfExtent(Width) : Width;
		const uint32 NativeHeight = bHalf ? FRenderer::CalculateHalfExtent(Height) : Height;

		auto CreateTarget = [&](const char* Name, uint32 TargetWidth, uint32 TargetHeight, float Clear) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				Name, TargetWidth, TargetHeight, EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
				.SetClearValue(FClearValueBinding(Clear, Clear, Clear, Clear)),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GroundTruthAmbientOcclusion)}, Name);
		};
		const auto Raw = CreateTarget("Scene.AmbientOcclusion.Raw", NativeWidth, NativeHeight, 1.f);
		const auto Scratch = CreateTarget("Scene.AmbientOcclusion.Scratch", NativeWidth, NativeHeight, 1.f);
		FRDGTextureHandle Selector, Resolved;
		FAmbientOcclusionLightingParameters Lighting;
		Lighting.Filtered = {Raw, GTAOColorRange};
		if (bHalf)
		{
			Selector = CreateTarget("Scene.AmbientOcclusion.Selector", NativeWidth, NativeHeight, 0.f);
			Resolved = CreateTarget("Scene.AmbientOcclusion.Resolved", Width, Height, 1.f);
			Lighting.Selector = {Selector, GTAOColorRange};
			Lighting.Resolved = {Resolved, GTAOColorRange};
		}

		std::optional<FRDGTextureSRVHandle> Normals, Surface, Depth;
		if (Inputs.GBuffer.Textures && Inputs.GBuffer.Depth.IsValid())
		{
			Normals = Graph.CreateSRV(Inputs.GBuffer.Textures->Colors[1], GTAOColorRange);
			Surface = Graph.CreateSRV(Inputs.GBuffer.Textures->Colors[2], GTAOColorRange);
			Depth = Graph.CreateSRV(Inputs.GBuffer.Depth, GTAODepthRange);
		}
		const bool bHasGBuffer = Normals && Surface && Depth;
		const bool bGeometryReady = bHasGBuffer && FullRect.Width && FullRect.Height
			&& Renderer.EnsureGeometry_RenderThread(Commands);

		FRHIUniformBufferRange ViewBuffer, HorizontalBuffer, VerticalBuffer, ResolveBuffer;
		if (bGeometryReady)
		{
			FRenderer::FViewUniform Uniform;
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			const auto WorldToView = Math::TransposeToFloat(View.GetTranslatedWorldToView());
			Uniform.ProjectionRows = {Projection[0], Projection[1], Projection[2], Projection[3]};
			Uniform.WorldToViewRows = {WorldToView[0], WorldToView[1], WorldToView[2], WorldToView[3]};
			Uniform.Viewport = ToViewport(FullRect);
			Uniform.HalfViewport = ToViewport(HalfRect);
			Uniform.Controls[2] = bHalf ? 48.f : 96.f;
			ViewBuffer = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));

			FRenderer::FFilterUniform Filter;
			Filter.ProjectionRows = Uniform.ProjectionRows;
			Filter.Viewport = Uniform.Viewport;
			Filter.HalfViewport = Uniform.HalfViewport;
			Filter.DirectionAndThresholds = {1.f, 0.f, 0.90f, 0.01f};
			HorizontalBuffer = Commands.CreateUniformBufferRange(&Filter, sizeof(Filter));
			Filter.DirectionAndThresholds.x = 0.f;
			Filter.DirectionAndThresholds.y = 1.f;
			VerticalBuffer = Commands.CreateUniformBufferRange(&Filter, sizeof(Filter));
			if (bHalf)
			{
				Filter.DirectionAndThresholds.y = 0.f;
				ResolveBuffer = Commands.CreateUniformBufferRange(&Filter, sizeof(Filter));
			}
		}

		const auto Timing = std::make_shared<FGTAOTiming>();
		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FGTAOVertexShader>();
		auto AddStage = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, const TShaderMapRef<Shader>& Pixel,
			TRDGParametersRef<typename Shader::FParameters> Parameters, FRDGTextureHandle Output,
			const FRHIUniformBufferRange& Uniform, std::optional<TRDGValueHandle<EGTAOStageResult>> Previous,
			FRenderer::FRectangle Rect, float Clear) {
			using FParameters = typename Shader::FParameters;
			const auto Completion = Graph.CreateValue<EGTAOStageResult>(std::format("{}.Result", Name), "gtao-stage-result");
			Parameters->Output = FRDGColorAttachmentParameter{Output, GTAOColorRange};
			if (Previous) Parameters->Previous = TRDGValueRead<EGTAOStageResult>{*Previous};
			else if (Inputs.GBuffer.Completion) Parameters->GBufferReady = TRDGValueRead<FGBufferPassResult>{*Inputs.GBuffer.Completion};
			Parameters->Completion = {Completion};
			FGraphicsPipelineStateInitializer Pipeline;
			const bool bDrawReady = bGeometryReady && Uniform.Buffer
				&& MakeGTAOPipeline(Vertex, Pixel, Renderer.FullscreenGeometry.GetVertexDeclaration_RenderThread(),
					Renderer.Rasterizer, Pipeline);

			(void)Graph.AddPass(Name, ERDGPassType::Graphics, std::move(Parameters),
				[&Geometry = Renderer.FullscreenGeometry, Timing, Pixel, Pipeline,
				 Stage, Rect, Clear, bHalf, bHasGBuffer, bDrawReady](
					FRHICommandListImmediate& PassCommands, const FParameters& P, const FRDGParameterResolver& R) {
					auto& Result = R.WriteValue(P.Completion);
					const auto* Prev = R.ReadValue(P.Previous);
					const auto* GBufferReady = R.ReadValue(P.GBufferReady);
					if (Prev && *Prev != EGTAOStageResult::Complete)
						Result = *Prev;
					else if (!bHasGBuffer || (GBufferReady && !GBufferReady->IsComplete()))
						Result = EGTAOStageResult::Unavailable;
					else
						Result = bDrawReady ? EGTAOStageResult::Complete : StageFailure(Stage);

					const auto Target = R.GetColorAttachment(P.Output);
					const bool bDraw = Result == EGTAOStageResult::Complete;
					if (bDraw) Timing->Begin(PassCommands, Stage);

					// Clear/store even when the stage is skipped so its declared
					// shader-read exit layout is still published to the graph.
					FRHIRenderPassInfo Pass{};
					Pass.RenderTargetLayout = RenderTargetLayouts::MakeGroundTruthAmbientOcclusionOutput();
					Pass.ColorRenderTargets[0] = Target.Texture;
					Pass.ColorClearValues[0] = FClearValueBinding(Clear, Clear, Clear, Clear);
					PassCommands.BeginRenderPass(Pass, "GroundTruthAmbientOcclusion");
					if (bDraw)
					{
						RendererPrivate::DrawScreenPass(PassCommands, Geometry, {Rect.X, Rect.Y, Rect.Width, Rect.Height},
							{Rect.X, Rect.Y, Rect.Width, Rect.Height}, Pipeline,
							[&](const FSceneViewRect&) { SetShaderParameters(PassCommands, Pixel, P, R); });
					}
					PassCommands.EndRenderPass();

					if (bDraw)
					{
						Timing->EndStage(PassCommands, Stage, bHalf);
						if (Stage == EGTAOStage::Raw)
							if (const auto Capture = GetGroundTruthAmbientOcclusionCaptureSink())
								Capture(PassCommands, Target.Texture, false);
					}
				});
			return Completion;
		};

		auto AddRaw = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, FRDGTextureHandle Output,
			std::optional<TRDGValueHandle<EGTAOStageResult>> Previous = {}) {
			auto Parameters = Graph.AllocParameters<typename Shader::FParameters>();
			Parameters->GBufferNormals = Normals;
			Parameters->GBufferSurface = Surface;
			Parameters->SceneDepth = Depth;
			Parameters->RawSelector = bHalf && Stage != EGTAOStage::Selector
				? std::optional{Graph.CreateSRV(Selector, GTAOColorRange)} : Surface;
			Parameters->View = ViewBuffer;
			return AddStage(Name, Stage, Map.GetShader<Shader>(), std::move(Parameters), Output,
				ViewBuffer, Previous, DrawRect, Stage == EGTAOStage::Selector ? 0.f : 1.f);
		};
		auto AddFilter = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, FRDGTextureHandle Input,
			FRDGTextureHandle Output, TRDGValueHandle<EGTAOStageResult> Previous, const FRHIUniformBufferRange& Uniform) {
			auto Parameters = Graph.AllocParameters<typename Shader::FParameters>();
			Parameters->FilterInputVisibility = Graph.CreateSRV(Input, GTAOColorRange);
			Parameters->FilterGBufferNormals = Normals;
			Parameters->FilterGBufferSurface = Surface;
			Parameters->FilterSceneDepth = Depth;
			Parameters->FilterSelector = bHalf ? Graph.CreateSRV(Selector, GTAOColorRange) : Parameters->FilterInputVisibility;
			Parameters->Filter = Uniform;
			return AddStage(Name, Stage, Map.GetShader<Shader>(), std::move(Parameters), Output,
				Uniform, Previous, Stage == EGTAOStage::Resolve ? FullRect : DrawRect, 1.f);
		};

		TRDGValueHandle<EGTAOStageResult> Ready;
		if (bHalf)
		{
			const auto SelectorReady = AddRaw.template operator()<FGTAOSelectorFragmentShader>(
				"Scene.AmbientOcclusion.Select", EGTAOStage::Selector, Selector);
			Ready = AddRaw.template operator()<FGTAOHalfRawFragmentShader>(
				"Scene.AmbientOcclusion.Evaluate", EGTAOStage::Raw, Raw, SelectorReady);
			Ready = AddFilter.template operator()<FGTAOHalfFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterHorizontal", EGTAOStage::Horizontal, Raw, Scratch, Ready, HorizontalBuffer);
			Ready = AddFilter.template operator()<FGTAOHalfFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, Scratch, Raw, Ready, VerticalBuffer);
			Ready = AddFilter.template operator()<FGTAOResolveFragmentShader>(
				"Scene.AmbientOcclusion.Resolve", EGTAOStage::Resolve, Raw, Resolved, Ready, ResolveBuffer);
		}
		else
		{
			Ready = AddRaw.template operator()<FGTAORawFragmentShader>(
				"Scene.AmbientOcclusion.Evaluate", EGTAOStage::Raw, Raw);
			Ready = AddFilter.template operator()<FGTAOFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterHorizontal", EGTAOStage::Horizontal, Raw, Scratch, Ready, HorizontalBuffer);
			Ready = AddFilter.template operator()<FGTAOFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, Scratch, Raw, Ready, VerticalBuffer);
		}

		const auto Completion = Graph.CreateValue<FGroundTruthAmbientOcclusionPassResult>(
			"Scene.AmbientOcclusionValue", "ambient-occlusion-result");
		auto Finish = Graph.AllocParameters<FGTAOCompletionParameters>();
		Finish->Completion = {Completion};
		Finish->FilteredOrResolved = {Ready};
		Finish->Filtered = {Raw, GTAOColorRange};
		if (Debug == EGroundTruthAmbientOcclusionDebugMode::Raw)
		{
			Lighting.RawDiagnostic = {Scratch, GTAOColorRange};
			const auto DiagnosticReady = bHalf ? AddRaw.template operator()<FGTAOHalfRawFragmentShader>(
				"Scene.AmbientOcclusion.RawDiagnostic", EGTAOStage::RawDiagnostic, Scratch, Ready)
				: AddRaw.template operator()<FGTAORawFragmentShader>(
					"Scene.AmbientOcclusion.RawDiagnostic", EGTAOStage::RawDiagnostic, Scratch, Ready);
			Finish->RawDiagnostic = TRDGValueRead<EGTAOStageResult>{DiagnosticReady};
		}
		(void)Graph.AddPass(AmbientOcclusionPassName, ERDGPassType::Graphics, std::move(Finish),
			[&Allocator = Inputs.Allocator, &Telemetry = Inputs.Telemetry, Timing, Quality, bHalf, Width, Height, Debug](
				FRHICommandListImmediate& PassCommands, const FGTAOCompletionParameters& P, const FRDGParameterResolver& R) {
				auto& Stats = Telemetry.View.AmbientOcclusion;
				++Stats.GroundTruthAmbientOcclusionAttemptedViews;
				Stats.GroundTruthAmbientOcclusionRetainedBytes =
					Allocator.GetObservedRetainedBytes_RenderThread(ERDGAllocationObservation::GroundTruthAmbientOcclusion);
				const auto Status = R.ReadValue(P.FilteredOrResolved);
				Timing->Finish(Status == EGTAOStageResult::Complete);
				auto& Result = R.WriteValue(P.Completion);
				Result.Status = EScenePassStatus::Failed;
				switch (Status)
				{
				case EGTAOStageResult::Unavailable: ++Stats.GroundTruthAmbientOcclusionUnavailableViews; return;
				case EGTAOStageResult::RawFailed: ++Stats.GroundTruthAmbientOcclusionRawPassFailures; return;
				case EGTAOStageResult::FilterFailed: ++Stats.GroundTruthAmbientOcclusionFilterPassFailures; return;
				case EGTAOStageResult::ResolveFailed: ++Stats.GroundTruthAmbientOcclusionResolvePassFailures; return;
				case EGTAOStageResult::Complete: break;
				}
				const auto* Diagnostic = R.ReadValue(P.RawDiagnostic);
				Result.bRawDiagnosticUsesScratch = Diagnostic && *Diagnostic == EGTAOStageResult::Complete;
				Result.Status = EScenePassStatus::Complete;
				++Stats.GroundTruthAmbientOcclusionEnabledViews;
				if (bHalf) ++Stats.GroundTruthAmbientOcclusionHalfResolutionViews;
				else ++Stats.GroundTruthAmbientOcclusionFullResolutionViews;
				Stats.GroundTruthAmbientOcclusionActiveBytes = FRenderer::CalculateTargetBytes(Width, Height, Quality);
				if (Debug != EGroundTruthAmbientOcclusionDebugMode::Disabled)
					++Stats.GroundTruthAmbientOcclusionDebugViews;
				if (const auto Capture = GetGroundTruthAmbientOcclusionCaptureSink())
					Capture(PassCommands, R.GetTexture(P.Filtered), true);
			});
		return {.Completion = Completion, .Lighting = Lighting};
	}

	auto FGroundTruthAmbientOcclusionRenderer::ReleaseResources_RenderThread()
		-> void
	{
		Rasterizer.reset();
	}
}

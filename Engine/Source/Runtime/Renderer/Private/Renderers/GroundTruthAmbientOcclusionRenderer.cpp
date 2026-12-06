#include "Renderers/GroundTruthAmbientOcclusionRenderer.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/GBufferRendering.h"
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
	BEGIN_RDG_PARAMETERS(FGTAOCaptureParameters)
		RDG_PARAMETER_FIELD(Visibility, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FGTAOCaptureParameters)

	namespace
	{
		class FGTAOVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOVertexShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion",
				EShaderFrequency::Vertex, "VertexMain");
		};

		enum class EGTAOStage : uint8 { Selector, Raw, Horizontal, Vertical, Resolve, RawDiagnostic };

		#define DURIN_GTAO_RAW_PARAMETERS(ShaderType) \
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(ShaderType, #ShaderType, ERDGPassType::Graphics) \
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D") \
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(View) \
				RDG_SHADER_TEXTURE_SRV(RawSelector, "Texture2D") \
				RENDER_TARGET_BINDING_SLOTS() \
			END_RDG_SHADER_PARAMETER_STRUCT()

		#define DURIN_GTAO_FILTER_PARAMETERS(ShaderType) \
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(ShaderType, #ShaderType, ERDGPassType::Graphics) \
				RDG_SHADER_TEXTURE_SRV(FilterInputVisibility, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(FilterGBufferNormals, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(FilterGBufferSurface, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(FilterSceneDepth, "Texture2D") \
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Filter) \
				RDG_SHADER_TEXTURE_SRV(FilterSelector, "Texture2D") \
				RENDER_TARGET_BINDING_SLOTS() \
			END_RDG_SHADER_PARAMETER_STRUCT()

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
					Filter->Commit();
					if (!bHalf)
					{
						// Keep the zero-work resolve timing sample for the full route.
						Resolve.emplace(Commands, GetGroundTruthAmbientOcclusionResolveTimingQuerySink());
						Resolve->Commit();
						Feature->Commit();
					}
					break;
				case EGTAOStage::Resolve:
					Resolve->Commit();
					Feature->Commit();
					break;
				default: break;
				}
			}

		};

		auto ToViewport(FGroundTruthAmbientOcclusionRenderer::FRectangle Rect) -> FVector4f
		{
			return {static_cast<float>(Rect.X), static_cast<float>(Rect.Y),
				static_cast<float>(Rect.Width), static_cast<float>(Rect.Height)};
		}
	}

	auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FAmbientOcclusionFeatureInputs& Inputs) -> FAmbientOcclusionGraphOutput
	{
		if (!Inputs.Prepared) return {};
		using FRenderer = FGroundTruthAmbientOcclusionRenderer;
		const auto& View = Inputs.View;
		auto& Renderer = Inputs.Renderer;
		const auto [Width, Height] = Inputs.Extent;
		const auto Quality = Inputs.Prepared->Quality;
		const bool bHalf = Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const auto Debug = Inputs.Prepared->DebugMode;
		const FRenderer::FRectangle FullRect{View.ViewRect.X, View.ViewRect.Y, View.ViewRect.Width, View.ViewRect.Height};
		const auto HalfRect = FRenderer::MapFullRectangleToHalf(FullRect);
		const auto DrawRect = bHalf ? HalfRect : FullRect;
		const uint32 NativeWidth = bHalf ? FRenderer::CalculateHalfExtent(Width) : Width;
		const uint32 NativeHeight = bHalf ? FRenderer::CalculateHalfExtent(Height) : Height;

		FRDGTextureSRVRef Normals = nullptr;
		FRDGTextureSRVRef Surface = nullptr;
		FRDGTextureSRVRef Depth = nullptr;
		if (Inputs.GBuffer.Textures && Inputs.GBuffer.Textures->Colors[1] && Inputs.GBuffer.Textures->Colors[2] && Inputs.GBuffer.Depth)
		{
			Normals = Graph.CreateSRV(Inputs.GBuffer.Textures->Colors[1], GTAOColorRange);
			Surface = Graph.CreateSRV(Inputs.GBuffer.Textures->Colors[2], GTAOColorRange);
			Depth = Graph.CreateSRV(Inputs.GBuffer.Depth, GTAODepthRange);
		}
		const bool bHasGBuffer = Normals && Surface && Depth;
		const bool bGeometryReady = bHasGBuffer && Width && Height && FullRect.Width && FullRect.Height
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

		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FGTAOVertexShader>();
		const auto MakePipeline = [&](const auto& Pixel, FGraphicsPipelineStateInitializer& Pipeline) {
			return MakeGTAOPipeline(Vertex, Pixel, Renderer.FullscreenGeometry.GetVertexDeclaration_RenderThread(),
				Renderer.Rasterizer, Pipeline);
		};
		FGraphicsPipelineStateInitializer RawPipeline, FilterPipeline, SelectorPipeline, ResolvePipeline;
		const bool bRawReady = bGeometryReady && ViewBuffer.Buffer
			&& (bHalf ? MakePipeline(Map.GetShader<FGTAOSelectorFragmentShader>(), SelectorPipeline)
				&& MakePipeline(Map.GetShader<FGTAOHalfRawFragmentShader>(), RawPipeline)
				: MakePipeline(Map.GetShader<FGTAORawFragmentShader>(), RawPipeline));
		const bool bFilterReady = bRawReady && HorizontalBuffer.Buffer && VerticalBuffer.Buffer
			&& (bHalf ? MakePipeline(Map.GetShader<FGTAOHalfFilterFragmentShader>(), FilterPipeline)
				: MakePipeline(Map.GetShader<FGTAOFilterFragmentShader>(), FilterPipeline));
		const bool bReady = bFilterReady && (!bHalf || (ResolveBuffer.Buffer
			&& MakePipeline(Map.GetShader<FGTAOResolveFragmentShader>(), ResolvePipeline)));
		if (!bReady)
		{
			auto& Stats = Inputs.Telemetry.View.AmbientOcclusion;
			++Stats.GroundTruthAmbientOcclusionAttemptedViews;
			Stats.GroundTruthAmbientOcclusionRetainedBytes = Inputs.Allocator.GetObservedRetainedBytes_RenderThread(
				ERDGAllocationObservation::GroundTruthAmbientOcclusion);
			if (!bHasGBuffer) ++Stats.GroundTruthAmbientOcclusionUnavailableViews;
			else if (!bRawReady) ++Stats.GroundTruthAmbientOcclusionRawPassFailures;
			else if (!bFilterReady) ++Stats.GroundTruthAmbientOcclusionFilterPassFailures;
			else ++Stats.GroundTruthAmbientOcclusionResolvePassFailures;
			return {};
		}

		auto CreateTarget = [&](const char* Name, uint32 TargetWidth, uint32 TargetHeight, float Clear) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				Name, TargetWidth, TargetHeight, EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
				.SetClearValue(FClearValueBinding(Clear, Clear, Clear, Clear)),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GroundTruthAmbientOcclusion)}, Name);
		};
		const auto Raw = CreateTarget("Scene.AmbientOcclusion.Raw", NativeWidth, NativeHeight, 1.f);
		const auto Scratch = CreateTarget("Scene.AmbientOcclusion.Scratch", NativeWidth, NativeHeight, 1.f);
		FRDGTextureRef Selector = nullptr;
		FRDGTextureRef Resolved = nullptr;
		FAmbientOcclusionGraphOutput Lighting;
		Lighting.Filtered = Graph.CreateSRV(Raw, GTAOColorRange);
		const auto ScratchView = Graph.CreateSRV(Scratch, GTAOColorRange);
		if (bHalf)
		{
			Selector = CreateTarget("Scene.AmbientOcclusion.Selector", NativeWidth, NativeHeight, 0.f);
			Resolved = CreateTarget("Scene.AmbientOcclusion.Resolved", Width, Height, 1.f);
			Lighting.Selector = Graph.CreateSRV(Selector, GTAOColorRange);
			Lighting.Resolved = Graph.CreateSRV(Resolved, GTAOColorRange);
		}

		const auto Timing = std::make_shared<FGTAOTiming>();
		auto AddStage = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, const TShaderMapRef<Shader>& Pixel,
			TRDGParametersRef<typename Shader::FParameters>& Parameters, FRDGTextureRef Output,
			const FGraphicsPipelineStateInitializer& Pipeline, FRenderer::FRectangle Rect) {
			Parameters->RenderTargets[0] = {Output, GTAOColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			FRDGRasterPassOptions Options;
			Options.ColorClearValues[0] = Output->Desc.ClearValue;
			const auto* Params = &Parameters.Get();
			Graph.AddRasterPass(Name, Parameters,
				[&Geometry = Renderer.FullscreenGeometry, Timing, Pixel, Pipeline, Params,
				 Stage, Rect, bHalf, Quality, Width, Height, Debug,
				 &Stats = Inputs.Telemetry.View.AmbientOcclusion, &Allocator = Inputs.Allocator](
					FRHICommandListImmediate& PassCommands) {
					Timing->Begin(PassCommands, Stage);
					RendererPrivate::DrawScreenPass(PassCommands, Geometry, {Rect.X, Rect.Y, Rect.Width, Rect.Height},
						Pipeline, [&] { SetShaderParameters(PassCommands, Pixel, *Params); });

					Timing->EndStage(PassCommands, Stage, bHalf);
					if (Stage == (bHalf ? EGTAOStage::Resolve : EGTAOStage::Vertical))
					{
						++Stats.GroundTruthAmbientOcclusionAttemptedViews;
						Stats.GroundTruthAmbientOcclusionRetainedBytes = Allocator.GetObservedRetainedBytes_RenderThread(
							ERDGAllocationObservation::GroundTruthAmbientOcclusion);
						++Stats.GroundTruthAmbientOcclusionEnabledViews;
						if (bHalf) ++Stats.GroundTruthAmbientOcclusionHalfResolutionViews;
						else ++Stats.GroundTruthAmbientOcclusionFullResolutionViews;
						Stats.GroundTruthAmbientOcclusionActiveBytes = FRenderer::CalculateTargetBytes(Width, Height, Quality);
						if (Debug != EGroundTruthAmbientOcclusionDebugMode::Disabled) ++Stats.GroundTruthAmbientOcclusionDebugViews;
					}
				}, Options);
			const bool bFiltered = Stage == EGTAOStage::Vertical;
			const auto Capture = GetGroundTruthAmbientOcclusionCaptureSink();
			if (Capture && (Stage == EGTAOStage::Raw || bFiltered))
			{
				auto Reads = Graph.AllocParameters<FGTAOCaptureParameters>();
				Reads->Visibility = {Output, GTAOColorRange};
				const auto* CaptureParams = &Reads.Get();
				const auto Pass = Graph.AddPass(bFiltered ? "Scene.AmbientOcclusion.CaptureFiltered" : "Scene.AmbientOcclusion.CaptureRaw",
					ERDGPassType::Graphics, Reads, [Capture, CaptureParams, bFiltered](FRHICommandListImmediate& Cmd) {
						Capture(Cmd, CaptureParams->Visibility.Texture->GetRHI(), bFiltered);
					});
				Graph.MarkPassRoot(Pass, "GTAO qualification capture");
			}
		};

		auto AddRaw = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, FRDGTextureRef Output) {
			auto Parameters = Graph.AllocParameters<typename Shader::FParameters>();
			Parameters->GBufferNormals = Normals;
			Parameters->GBufferSurface = Surface;
			Parameters->SceneDepth = Depth;
			Parameters->RawSelector = bHalf && Stage != EGTAOStage::Selector
				? Lighting.Selector : Surface;
			Parameters->View = ViewBuffer;
			return AddStage(Name, Stage, Map.GetShader<Shader>(), Parameters, Output,
				Stage == EGTAOStage::Selector ? SelectorPipeline : RawPipeline, DrawRect);
		};
		auto AddFilter = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, FRDGTextureSRVRef Input,
			FRDGTextureRef Output, const FRHIUniformBufferRange& Uniform) {
			auto Parameters = Graph.AllocParameters<typename Shader::FParameters>();
			Parameters->FilterInputVisibility = Input;
			Parameters->FilterGBufferNormals = Normals;
			Parameters->FilterGBufferSurface = Surface;
			Parameters->FilterSceneDepth = Depth;
			Parameters->FilterSelector = bHalf ? Lighting.Selector : Parameters->FilterInputVisibility;
			Parameters->Filter = Uniform;
			return AddStage(Name, Stage, Map.GetShader<Shader>(), Parameters, Output,
				Stage == EGTAOStage::Resolve ? ResolvePipeline : FilterPipeline, Stage == EGTAOStage::Resolve ? FullRect : DrawRect);
		};

		if (bHalf)
		{
			AddRaw.template operator()<FGTAOSelectorFragmentShader>(
				"Scene.AmbientOcclusion.Select", EGTAOStage::Selector, Selector);
			AddRaw.template operator()<FGTAOHalfRawFragmentShader>(
				AmbientOcclusionPassName, EGTAOStage::Raw, Raw);
			AddFilter.template operator()<FGTAOHalfFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterHorizontal", EGTAOStage::Horizontal, Lighting.Filtered, Scratch, HorizontalBuffer);
			AddFilter.template operator()<FGTAOHalfFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, ScratchView, Raw, VerticalBuffer);
			AddFilter.template operator()<FGTAOResolveFragmentShader>(
				"Scene.AmbientOcclusion.Resolve", EGTAOStage::Resolve, Lighting.Filtered, Resolved, ResolveBuffer);
		}
		else
		{
			AddRaw.template operator()<FGTAORawFragmentShader>(
				AmbientOcclusionPassName, EGTAOStage::Raw, Raw);
			AddFilter.template operator()<FGTAOFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterHorizontal", EGTAOStage::Horizontal, Lighting.Filtered, Scratch, HorizontalBuffer);
			AddFilter.template operator()<FGTAOFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, ScratchView, Raw, VerticalBuffer);
		}

		if (Debug == EGroundTruthAmbientOcclusionDebugMode::Raw)
		{
			Lighting.RawDiagnostic = ScratchView;
			if (bHalf) AddRaw.template operator()<FGTAOHalfRawFragmentShader>(
				"Scene.AmbientOcclusion.RawDiagnostic", EGTAOStage::RawDiagnostic, Scratch);
			else AddRaw.template operator()<FGTAORawFragmentShader>(
				"Scene.AmbientOcclusion.RawDiagnostic", EGTAOStage::RawDiagnostic, Scratch);
		}
		return Lighting;
	}

	auto FGroundTruthAmbientOcclusionRenderer::ReleaseResources_RenderThread()
		-> void
	{
		Rasterizer.reset();
	}
}

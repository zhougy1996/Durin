#include "Renderers/GroundTruthAmbientOcclusion.h"
#include "Math/DurinMath.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/DeferredLighting.h"
#include "Renderers/PostProcessVisualizeBuffer.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ScreenPass.h"
#include "Math/Operations.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RDG/RDGShaderParameters.h"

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
		struct alignas(16) FGTAOViewUniform
		{
			std::array<FVector4f, 4> ProjectionRows{};
			std::array<FVector4f, 4> WorldToViewRows{};
			FVector4f Viewport{};
			FVector4f HalfViewport{};
			FVector4f Controls{0.75f, 0.60f, 96.0f, 0.05f};
		};

		struct alignas(16) FGTAOFilterUniform
		{
			std::array<FVector4f, 4> ProjectionRows{};
			FVector4f Viewport{};
			FVector4f HalfViewport{};
			FVector4f DirectionAndThresholds{};
		};

		static_assert(sizeof(FGTAOViewUniform) == 176 && alignof(FGTAOViewUniform) == 16);
		static_assert(sizeof(FGTAOFilterUniform) == 112 && alignof(FGTAOFilterUniform) == 16);

		class FGTAOVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FGTAOVertexShader, FGlobalShader,
				"/Engine/GroundTruthAmbientOcclusion",
				EShaderFrequency::Vertex, "VertexMain");
		};

		enum class EGTAOStage : uint8 { Selector, Raw, Horizontal, Vertical, Resolve };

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

	auto AnalyzeAmbientOcclusionRequest(const FSceneView& View,
		bool bProductionDeferred)
		-> std::optional<FAmbientOcclusionPassSettings>
	{
		const auto& Settings = View.Settings.AmbientOcclusion;
		FAmbientOcclusionPassSettings Request{.Quality = Settings.Quality};
		if (!bProductionDeferred) return std::nullopt;
		for (const auto& Target : View.GetBufferVisualizationTargets())
		{
			Request.bDiagnostic |= Target.Occlusion != EGroundTruthAmbientOcclusionDebugMode::Disabled;
			Request.bKeepRaw |= Target.Occlusion == EGroundTruthAmbientOcclusionDebugMode::Raw;
		}
		if (!Request.bDiagnostic && !Settings.bEnabled) return std::nullopt;
		return Request;
	}

	auto PrepareAmbientOcclusion_RenderThread(FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry,
		const std::optional<FAmbientOcclusionPassSettings>& Request)
		-> std::optional<FAmbientOcclusionPassSettings>
	{
		if (!Request) return std::nullopt;
		FullscreenGeometry.EnsureResources_RenderThread(Commands);
		const auto& Rasterizer = FullscreenGeometry.GetRasterizerState_RenderThread();
		const auto& Map = GetGlobalShaderMap();
		if (!Rasterizer || !Map.GetShader<FGTAOVertexShader>().GetRHIShader(false)) return std::nullopt;
		const bool bFullReady = Request->Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution
			|| (Map.GetShader<FGTAORawFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOFilterFragmentShader>().GetRHIShader(false));
		const bool bHalfReady = Request->Quality == EGroundTruthAmbientOcclusionQuality::FullResolution
			|| (Map.GetShader<FGTAOSelectorFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOHalfRawFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOHalfFilterFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOResolveFragmentShader>().GetRHIShader(false));
		return bFullReady && bHalfReady ? Request : std::nullopt;
	}

	namespace
	{
		constexpr FRHITextureSubresourceRange GTAOColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange GTAODepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};

		using FGTAOQuery = TScopedRendererGPUTimingQuery<FGPUQuerySample>;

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
						Feature.emplace(Commands, RendererSamples::GroundTruthAmbientOcclusionFeature.Get());
						Raw.emplace(Commands, RendererSamples::GroundTruthAmbientOcclusion.Get());
					}
					break;
				case EGTAOStage::Horizontal:
					Filter.emplace(Commands, RendererSamples::GroundTruthAmbientOcclusionFilter.Get());
					break;
				case EGTAOStage::Resolve:
					Resolve.emplace(Commands, RendererSamples::GroundTruthAmbientOcclusionResolve.Get());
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
						Resolve.emplace(Commands, RendererSamples::GroundTruthAmbientOcclusionResolve.Get());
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

		auto ToViewport(GTAO::FRectangle Rect) -> FVector4f
		{
			return {static_cast<float>(Rect.X), static_cast<float>(Rect.Y),
				static_cast<float>(Rect.Width), static_cast<float>(Rect.Height)};
		}
	}

	auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FAmbientOcclusionFeatureInputs& Inputs) -> FAmbientOcclusionGraphOutput
	{
		if (!Inputs.Prepared) return {};
		const auto& View = Inputs.View;
		auto& Geometry = Inputs.FullscreenGeometry;
		const auto [Width, Height] = Inputs.Extent;
		const auto Quality = Inputs.Prepared->Quality;
		const bool bHalf = Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const bool bDiagnostic = Inputs.Prepared->bDiagnostic;
		const GTAO::FRectangle FullRect{View.ViewRect.X, View.ViewRect.Y, View.ViewRect.Width, View.ViewRect.Height};
		const auto HalfRect = GTAO::MapFullRectangleToHalf(FullRect);
		const auto DrawRect = bHalf ? HalfRect : FullRect;
		const uint32 NativeWidth = bHalf ? GTAO::CalculateHalfExtent(Width) : Width;
		const uint32 NativeHeight = bHalf ? GTAO::CalculateHalfExtent(Height) : Height;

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
			&& Geometry.GetVertexDeclaration_RenderThread() && Geometry.GetRasterizerState_RenderThread();

		FRHIUniformBufferRange ViewBuffer, HorizontalBuffer, VerticalBuffer, ResolveBuffer;
		if (bGeometryReady)
		{
			FGTAOViewUniform Uniform;
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			const auto WorldToView = Math::TransposeToFloat(View.GetTranslatedWorldToView());
			Uniform.ProjectionRows = {Projection[0], Projection[1], Projection[2], Projection[3]};
			Uniform.WorldToViewRows = {WorldToView[0], WorldToView[1], WorldToView[2], WorldToView[3]};
			Uniform.Viewport = ToViewport(FullRect);
			Uniform.HalfViewport = ToViewport(HalfRect);
			Uniform.Controls[2] = bHalf ? 48.f : 96.f;
			ViewBuffer = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));

			FGTAOFilterUniform Filter;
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
			return MakeGTAOPipeline(Vertex, Pixel, Geometry.GetVertexDeclaration_RenderThread(),
				Geometry.GetRasterizerState_RenderThread(), Pipeline);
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
		const auto RawView = Graph.CreateSRV(Raw, GTAOColorRange);
		const bool bKeepRaw = Inputs.Prepared->bKeepRaw;
		const auto Filtered = bKeepRaw ? CreateTarget("Scene.AmbientOcclusion.Filtered", NativeWidth, NativeHeight, 1.f) : Raw;
		Lighting.Filtered = bKeepRaw ? Graph.CreateSRV(Filtered, GTAOColorRange) : RawView;
		if (bKeepRaw) Lighting.RawDiagnostic = RawView;
		const auto ScratchView = Graph.CreateSRV(Scratch, GTAOColorRange);
		if (bHalf)
		{
			Selector = CreateTarget("Scene.AmbientOcclusion.Selector", NativeWidth, NativeHeight, 0.f);
			Resolved = CreateTarget("Scene.AmbientOcclusion.Resolved", Width, Height, 1.f);
			Lighting.Selector = Graph.CreateSRV(Selector, GTAOColorRange);
			Lighting.Resolved = Graph.CreateSRV(Resolved, GTAOColorRange);
		}

		// A timing interval can span multiple stages and must stay on one list.
		const bool bTiming = RendererSamples::GroundTruthAmbientOcclusionFeature.Get()
			|| RendererSamples::GroundTruthAmbientOcclusion.Get()
			|| RendererSamples::GroundTruthAmbientOcclusionFilter.Get()
			|| RendererSamples::GroundTruthAmbientOcclusionResolve.Get();
		const auto Timing = bTiming ? std::make_shared<FGTAOTiming>() : nullptr;
		auto AddStage = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, const TShaderMapRef<Shader>& Pixel,
			TRDGParametersRef<typename Shader::FParameters>& Parameters, FRDGTextureRef Output,
			const FGraphicsPipelineStateInitializer& Pipeline, GTAO::FRectangle Rect) {
			Parameters->RenderTargets[0] = {Output, GTAOColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			FRDGRasterPassOptions Options;
			Options.ColorClearValues[0] = Output->Desc.ClearValue;
			const bool bReport = Stage == (bHalf ? EGTAOStage::Resolve : EGTAOStage::Vertical);
			const FSceneViewRect OutputRect{Rect.X, Rect.Y, Rect.Width, Rect.Height};
			if (!Timing && !bReport)
			{
				const RendererPrivate::TPreparedFullscreenPass<Shader, FGTAOVertexShader> Draw{
					Vertex, Pixel, Geometry.GetVertexDeclaration_RenderThread(), Pipeline};
				RendererPrivate::AddFullscreenPass(Graph, Name, Parameters, Geometry, Draw, OutputRect, Options);
				return;
			}
			Graph.AddRasterPass(Name, Parameters,
				[&Geometry, Timing, Pixel, Pipeline, OutputRect,
				 Stage, bReport, bHalf, Quality, Width, Height, bDiagnostic, bKeepRaw, NativeWidth, NativeHeight,
				 &Stats = Inputs.Telemetry.View.AmbientOcclusion, &Allocator = Inputs.Allocator](
					FRHICommandListImmediate& PassCommands, const typename Shader::FParameters& Params) {
					if (Timing) Timing->Begin(PassCommands, Stage);
					RendererPrivate::DrawScreenPass(PassCommands, Geometry, OutputRect,
						Pipeline, [&] { SetShaderParameters(PassCommands, Pixel, Params); });
					if (Timing) Timing->EndStage(PassCommands, Stage, bHalf);
					if (bReport)
					{
						++Stats.GroundTruthAmbientOcclusionAttemptedViews;
						Stats.GroundTruthAmbientOcclusionRetainedBytes = Allocator.GetObservedRetainedBytes_RenderThread(
							ERDGAllocationObservation::GroundTruthAmbientOcclusion);
						++Stats.GroundTruthAmbientOcclusionEnabledViews;
						if (bHalf) ++Stats.GroundTruthAmbientOcclusionHalfResolutionViews;
						else ++Stats.GroundTruthAmbientOcclusionFullResolutionViews;
						Stats.GroundTruthAmbientOcclusionActiveBytes = GTAO::CalculateTargetBytes(Width, Height, Quality);
						if (bKeepRaw) Stats.GroundTruthAmbientOcclusionActiveBytes += uint64(NativeWidth) * NativeHeight;
						if (bDiagnostic) ++Stats.GroundTruthAmbientOcclusionDebugViews;
					}
				}, Options);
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
				"Scene.AmbientOcclusion.FilterHorizontal", EGTAOStage::Horizontal, RawView, Scratch, HorizontalBuffer);
			AddFilter.template operator()<FGTAOHalfFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, ScratchView, Filtered, VerticalBuffer);
			AddFilter.template operator()<FGTAOResolveFragmentShader>(
				"Scene.AmbientOcclusion.Resolve", EGTAOStage::Resolve, Lighting.Filtered, Resolved, ResolveBuffer);
		}
		else
		{
			AddRaw.template operator()<FGTAORawFragmentShader>(
				AmbientOcclusionPassName, EGTAOStage::Raw, Raw);
			AddFilter.template operator()<FGTAOFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterHorizontal", EGTAOStage::Horizontal, RawView, Scratch, HorizontalBuffer);
			AddFilter.template operator()<FGTAOFilterFragmentShader>(
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, ScratchView, Filtered, VerticalBuffer);
		}

		return Lighting;
	}

	class FVisualizeGTAOVS final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FVisualizeGTAOVS, FGlobalShader, "/Engine/VisualizeGTAO", EShaderFrequency::Vertex, "VertexMain");
	};

	class FVisualizeGTAOPS final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FVisualizeGTAOPS, "FVisualizeGTAOParameters", ERDGPassType::Graphics)
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Visualization)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer)
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionRaw, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionFiltered, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionResolved, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionSelector, "Texture2D<float>")
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FVisualizeGTAOPS, FGlobalShader, "/Engine/VisualizeGTAO", EShaderFrequency::Fragment, "FragmentMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FVisualizeGTAOVS);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FVisualizeGTAOPS);
	const FGlobalShaderSetRegistration GVisualizeGTAOShaderSet("Renderer", "VisualizeGTAO",
		EShaderRequestEligibility::GameAndEditor, {&FVisualizeGTAOVS::StaticType(), &FVisualizeGTAOPS::StaticType()});

	void AddGTAOVisualizationPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FViewInfo& View, const FAmbientOcclusionGraphOutput& AO, FFullscreenGeometryResources& Geometry, FSceneTextureExtent Extent)
	{
		const auto Targets = View.GetBufferVisualizationTargets();
		const auto& Map = GetGlobalShaderMap();
		const auto VS = Map.GetShader<FVisualizeGTAOVS>();
		const auto PS = Map.GetShader<FVisualizeGTAOPS>();
		if (!AO.Filtered || !VS.GetRHIShader(false) || !PS.GetRHIShader(false))
			return;
		const auto Declaration = Geometry.GetVertexDeclaration_RenderThread();
		RendererPrivate::TPreparedFullscreenPass<FVisualizeGTAOPS, FVisualizeGTAOVS> Draw{VS, PS, Declaration,
			RendererPrivate::CreateScreenPassPipeline(VS.GetRHIShader(false), PS.GetRHIShader(false), Declaration,
				PS.GetPipelineLayout(), {})};
		const auto& Lighting = View.DeferredLightingInputs;
		const auto Rect = View.ViewRect;
		for (size_t Slot = 0; Slot < Targets.size(); ++Slot)
		{
			const auto& Target = Targets[Slot];
			if (Target.SourceSlot != Slot || Target.Occlusion == EGroundTruthAmbientOcclusionDebugMode::Disabled) continue;
			const auto Format = GetVisualizationOutputFormat(View, Target);
			Draw.Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeScenePostProcessOutput(Format);
			auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"GTAOVisualization", Extent.Width, Extent.Height, Format)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)}, "Scene.GTAOVisualization");
			auto Params = Graph.AllocParameters<FVisualizeGTAOPS::FParameters>();
			const uint32 Uniform[4]{uint32(Target.Occlusion), AO.Resolved ? 2u : 1u};
			Params->View = View.GetShaderParameters();
			Params->Visualization = Commands.CreateUniformBufferRange(Uniform, sizeof(Uniform));
			Params->GBuffer = Lighting.Composition.GBuffer;
			Params->GroundTruthAmbientOcclusionRaw = AO.RawDiagnostic ? AO.RawDiagnostic : AO.Filtered;
			Params->GroundTruthAmbientOcclusionFiltered = AO.Filtered;
			Params->GroundTruthAmbientOcclusionResolved = AO.Resolved ? AO.Resolved : AO.Filtered;
			Params->GroundTruthAmbientOcclusionSelector = AO.Selector ? AO.Selector : Lighting.White;
			Params->RenderTargets[0] = {Output, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
			RendererPrivate::AddFullscreenPass(Graph, "Scene.VisualizeGTAO", Params, Geometry, Draw, Rect);
			AddVisualizeBufferResult(Graph, Commands, View, View.Visualization, Slot,
				{Output, {int32(Rect.X), int32(Rect.Y)}, {int32(Rect.Width), int32(Rect.Height)}});
		}
	}
} // namespace Durin

#include "Shader/MaterialShader.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/PostProcessRenderer.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/ScreenPass.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/ViewInfo.h"

#include "Renderers/DisplayMapping.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MaterialBindingResolution.h"
#include "Renderers/MaterialSceneTextures.h"
#include "Renderers/SceneViewPreparation.h"
#include "Materials/MaterialShaderMap.h"
#include "Resources/DefaultTextureResources.h"
#include "Scene.h"
#include "SceneView.h"
#include "DynamicRHI.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Renderers/RendererResourceDiagnostics.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Resources/RenderTargetLayouts.h"
#include "CoreGlobals.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "Math/Operations.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	class FPostProcessInputParameters
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FPostProcessInputParameters)
			DURIN_SHADER_PARAMETER_TEXTURE(SceneColor);
			DURIN_SHADER_PARAMETER_TEXTURE(Bloom);
			DURIN_SHADER_PARAMETER_SAMPLER(SceneColorSampler);
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(View);
		DURIN_END_SHADER_PARAMETERS();
	};

	class FCopySceneColorFragmentShader : public FGlobalShader
	{
	public:
		using FParameters = FPostProcessInputParameters::FParameters;
		DURIN_INCLUDE_SHADER_PARAMETERS_FOR(FCopySceneColorFragmentShader, FPostProcessInputParameters);

		DURIN_DECLARE_GLOBAL_SHADER(
			FCopySceneColorFragmentShader,
			FGlobalShader,
			"/Engine/PostProcess",
			EShaderFrequency::Fragment,
			"CopyFragmentMain");
	};

	class FPostProcessMaterialFallbackShader final : public FGlobalShader
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FPostProcessMaterialFallbackShader)
			DURIN_SHADER_PARAMETER_TEXTURE(SceneColor);
		DURIN_END_SHADER_PARAMETERS();
		DURIN_DECLARE_GLOBAL_SHADER(FPostProcessMaterialFallbackShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "MaterialFallbackMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FPostProcessMaterialFallbackShader);

	class FFXAAFragmentShader : public FGlobalShader
	{
	public:
		using FParameters = FPostProcessInputParameters::FParameters;
		DURIN_INCLUDE_SHADER_PARAMETERS_FOR(FFXAAFragmentShader, FPostProcessInputParameters);

		DURIN_DECLARE_GLOBAL_SHADER(
			FFXAAFragmentShader,
			FGlobalShader,
			"/Engine/PostProcess",
			EShaderFrequency::Fragment,
			"FXAAFragmentMain");
	};

	class FBloomFragmentShader : public FGlobalShader
	{
	public:
		DURIN_BEGIN_RDG_SHADER_PARAMETER_STRUCT(FBloomFragmentShader, "FBloomPassParameters", ERDGPassType::Graphics)
			DURIN_RDG_SHADER_REQUIRED_TEXTURE_SRV(BloomSource, "Texture2D")
			DURIN_RDG_SHADER_REQUIRED_TEXTURE_SRV(BloomDetail, "Texture2D")
			DURIN_RDG_SHADER_OPTIONAL_VALUE_READ(SceneReady, FSceneColorPassResult)
			DURIN_RDG_SHADER_SAMPLER(SceneColorSampler)
			DURIN_RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(BloomPass)
			DURIN_RDG_SHADER_COLOR_ATTACHMENT_BINDING(Output)
		DURIN_END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FBloomFragmentShader, FGlobalShader,
			"/Engine/PostProcess", EShaderFrequency::Fragment, "BloomFragmentMain");
	};

	DURIN_IMPLEMENT_GLOBAL_SHADER(FPostProcessVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FCopySceneColorFragmentShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FFXAAFragmentShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FBloomFragmentShader);

	class FSceneRectClearShader final : public FGlobalShader
	{
	public:
		DURIN_BEGIN_SHADER_PARAMETERS(FSceneRectClearShader)
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(RectClear);
		DURIN_END_SHADER_PARAMETERS();
		DURIN_DECLARE_GLOBAL_SHADER(FSceneRectClearShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "ClearSceneRect");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FSceneRectClearShader);

	namespace
	{
		class FPostProcessMaterialShader final : public FMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::PostProcess,
				.GetRequiredProperties = MaterialShaderInputs::Emissive, .Domain = EMaterialDomain::PostProcess,
				.PassSource = "Material/PostProcessPass"}; }
			DURIN_BEGIN_SHADER_PARAMETERS(FPostProcessMaterialShader)
				DURIN_MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBuffer, true, Draw);
				DURIN_MATERIAL_PARAMETER(View, MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, UniformBuffer, true, Pass);
#include "Material/SceneTexturesParameters.inl"
			DURIN_END_SHADER_PARAMETERS();
			DURIN_DECLARE_MATERIAL_SHADER(FPostProcessMaterialShader, FMaterialShader,
				"/Engine/PostProcess", EShaderFrequency::Fragment, "PostProcessMaterialMain");
		};
		DURIN_IMPLEMENT_MATERIAL_SHADER(FPostProcessMaterialShader);
		const FGlobalShaderSetRegistration GSceneRectClearShaderSet(
			"Renderer", "Scene.ClearRect", EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FSceneRectClearShader::StaticType()});
		const FGlobalShaderSetRegistration GPostProcessMaterialFallbackShaderSet("Renderer", "PostProcess.MaterialFallback",
			EShaderRequestEligibility::GameAndEditor, {&FPostProcessMaterialFallbackShader::StaticType()});
		const FGlobalShaderSetRegistration GPostProcessCopyShaderSet(
			"Renderer", "PostProcess.Copy",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(),
			 &FCopySceneColorFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GPostProcessFxaaShaderSet(
			"Renderer", "PostProcess.FXAA",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(),
			 &FFXAAFragmentShader::StaticType()});
		const FGlobalShaderSetRegistration GPostProcessBloomShaderSet(
			"Renderer", "PostProcess.Bloom",
			EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FBloomFragmentShader::StaticType()});
		struct FPostProcessViewUniform
		{
			FVector2f InvRenderTargetSize{1.0f, 1.0f};
			float ExposureScale = 1.0f;
			float BloomIntensity = 0.0f;
			FVector4f BloomRect{};
			FVector4f SourceRect{};
		};
		static_assert(sizeof(FPostProcessViewUniform) == 48);
		static_assert(alignof(FPostProcessViewUniform) == alignof(float));

		enum class EBloomStage : uint32 { Extract, Downsample, Upsample, ExtractQuarter };

		constexpr auto IsBloomExtractStage(EBloomStage Stage) -> bool
		{
			return Stage == EBloomStage::Extract || Stage == EBloomStage::ExtractQuarter;
		}

		struct FBloomPassUniform
		{
			FVector4f SourceRect;
			FVector2f InvSourceSize;
			float ExposureScale;
			uint32 Stage;
		};
		static_assert(sizeof(FBloomPassUniform) == 32);

		auto GetViewRectUV(const FSceneViewRect& Rect, const FVector2f& InvSize) -> FVector4f
		{
			return {Rect.X * InvSize.x, Rect.Y * InvSize.y, Rect.Width * InvSize.x, Rect.Height * InvSize.y};
		}

		auto HasPostProcessDiagnostic(const FSceneView& View, const FSceneViewRenderOptions& Options) -> bool
		{
			return Options.GBufferDebugMode != EGBufferDebugMode::Disabled
				|| Options.DeferredDirectionalDebugMode != EDeferredDirectionalDebugMode::Disabled
				|| Options.GroundTruthAmbientOcclusionDebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled
				|| View.Settings.DirectionalShadow.bShowContactDebug
				|| View.Settings.DirectionalShadow.DiagnosticMode != EDirectionalShadowDiagnosticMode::Lit
				|| View.Settings.VolumetricCloud.DebugMode != EVolumetricCloudDebugMode::Lit;
		}

	} // namespace

	struct FPostProcessRenderer::FState
	{
		FSamplerRHIRef SceneColorSampler;
		struct FMaterialPipeline { FShaderRHIRef Vertex, Fragment; FVertexDeclarationRHIRef PipelineVertexDeclaration; FGraphicsPipelineStateInitializer PipelineInitializer; };
		using FMaterialSlot = TRenderResourceCreationSlot<FMaterialPipeline>;
		struct FMaterialEntry
		{
			std::shared_ptr<const FMaterialShaderMap> Program;
			FShaderRHIRef Vertex;
			FMaterialSlot Slot{ERenderResourceGenerationDependency::Device};
		};
		std::vector<std::unique_ptr<FMaterialEntry>> MaterialSlots;
		std::unique_ptr<RendererPrivate::FSurfaceMaterialResources> MaterialResources;
		std::string MaterialDiagnostic;
	};

	FPostProcessRenderer::FPostProcessRenderer(
		FRendererResourceCoordinator& InCoordinator,
		FFullscreenGeometryResources& InFullscreenGeometry)
		: Coordinator(InCoordinator)
		, FullscreenGeometry(InFullscreenGeometry)
		, State(std::make_unique<FState>())
	{
	}

	FPostProcessRenderer::~FPostProcessRenderer() = default;

	auto FPostProcessRenderer::AddFamilyClearPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		std::span<const FViewInfo> Views, FRDGTextureHandle Color, FRDGTextureHandle Depth) -> bool
	{
		const auto& First = Views.front();
		const auto DifferentClear = [&First](const FViewInfo& Entry) {
			return Entry.ClearColor != First.ClearColor || Entry.DepthConvention != First.DepthConvention;
		};
		// A single attachment clear covers the usual case. Mixed clear values need
		// a rectangle draw only for the views whose background or depth differs.
		const bool bDrawRects = std::ranges::any_of(Views, DifferentClear);
		FGraphicsPipelineStateInitializer Pipeline;
		TShaderMapRef<FSceneRectClearShader> Fragment;
		if (bDrawRects)
		{
			if (!FullscreenGeometry.EnsureResources_RenderThread(Commands)) return false;
			const auto Vertex = GetGlobalShaderMap().GetShader<FPostProcessVertexShader>();
			Fragment = GetGlobalShaderMap().GetShader<FSceneRectClearShader>();
			if (!Vertex.GetRHIShader(false) || !Fragment.GetRHIShader(false)) return false;
			Pipeline = RendererPrivate::CreateScreenPassPipeline(Vertex.GetRHIShader(false), Fragment.GetRHIShader(false),
				FullscreenGeometry.GetVertexDeclaration_RenderThread(), Fragment.GetPipelineLayout(), RenderTargetLayouts::MakeGraphSceneTargets());
			Pipeline.DepthStencilState = RHICreateDepthStencilState({.bEnableTest = true, .bEnableWrite = true,
				.CompareOp = ERHIDepthCompareOp::Always});
		}
		auto P = Graph.AllocParameters<FBaseScenePassResources>();
		P->SceneColorOutput = {Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		P->SceneDepthOutput = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = FClearValueBinding(First.ClearColor.r, First.ClearColor.g, First.ClearColor.b, First.ClearColor.a);
		Raster.DepthStencilClearValue = FClearValueBinding(First.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f, 0u);
		(void)Graph.AddRasterPass("Scene.ClearFamily", std::move(P), [this, Views, DifferentClear, bDrawRects, Pipeline, Fragment]
			(FRHICommandListImmediate& Cmd, const FBaseScenePassResources&, const FRDGParameterResolver&) {
			if (!bDrawRects) return;
			SetGraphicsPipelineState(Cmd, Pipeline);
			Cmd.BindVertexBuffer(0, FullscreenGeometry.GetVertexBuffer_RenderThread(), 0);
			Cmd.BindIndexBuffer(FullscreenGeometry.GetIndexBuffer_RenderThread(), 0);
			for (const auto& Entry : Views)
			{
				if (!DifferentClear(Entry)) continue;
				RendererPrivate::SetViewportAndScissor(Cmd, Entry.UnconstrainedViewRect);
				const std::array<FVector4f, 2> Values{FVector4f(Entry.ClearColor),
					FVector4f(Entry.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f)};
				FSceneRectClearShader::FParameters Params;
				Params.RectClear = Cmd.CreateUniformBufferRange(Values.data(), sizeof(Values));
				SetShaderParameters(Cmd, Fragment, Params);
				Cmd.DrawIndexed(3, 0, 0);
			}
		}, Raster);
		return true;
	}

	auto FPostProcessRenderer::Prepare_RenderThread(
		FRHICommandListImmediate& CommandList, const FViewInfo& View, const FScene* Scene,
			const FSceneViewRenderOptions& Options, EPixelFormat OutputFormat, EPostProcessOutputLoad OutputLoad, FPreparedPostProcess& OutDraw)
		-> bool
	{
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList)) return false;
		if (!State->SceneColorSampler)
			State->SceneColorSampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
		if (!State->SceneColorSampler) return false;

		const auto& Map = GetGlobalShaderMap();
		FPreparedPostProcess Draw;
		const bool bEnableFXAA = View.Settings.PostProcess.bEnableFXAA;
		Draw.bClearFamilyOutput = OutputLoad == EPostProcessOutputLoad::ClearFamily;
		const auto LoadAction = OutputLoad == EPostProcessOutputLoad::Load
			? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear;
		const auto Targets = RenderTargetLayouts::MakeScenePostProcessOutput(OutputFormat, LoadAction);
		Draw.VertexShader = Map.GetShader<FPostProcessVertexShader>();
		if (bEnableFXAA) Draw.FXAAFragmentShader = Map.GetShader<FFXAAFragmentShader>();
		else Draw.CopyFragmentShader = Map.GetShader<FCopySceneColorFragmentShader>();
		auto* Vertex = Draw.VertexShader.GetRHIShader(false);
		auto* Fragment = bEnableFXAA ? Draw.FXAAFragmentShader.GetRHIShader(false) : Draw.CopyFragmentShader.GetRHIShader(false);
		if (!Vertex || !Fragment) return false;

		Draw.SceneColorSampler = State->SceneColorSampler;
		Draw.VertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Draw.PipelineInitializer = RendererPrivate::CreateScreenPassPipeline(Vertex, Fragment, Draw.VertexDeclaration,
			bEnableFXAA ? Draw.FXAAFragmentShader.GetPipelineLayout() : Draw.CopyFragmentShader.GetPipelineLayout(), Targets);
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Draw.PipelineInitializer);
			if (!Request) return false;
			FRenderPipelinePreparationBatch::Add(Request);
			if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled) return false;
		}
		if (!HasPostProcessDiagnostic(View, Options))
		{
			PrepareBloom_RenderThread(View, Draw);
			Draw.Material = PrepareMaterial_RenderThread(CommandList, View, Scene);
		}
		OutDraw = std::move(Draw);
		return true;
	}

	auto FPostProcessRenderer::PrepareBloom_RenderThread(const FSceneView& View, FPreparedPostProcess& Draw) -> void
	{
		if (!View.Settings.PostProcess.bEnableBloom)
			return;

		auto Shader = GetGlobalShaderMap().GetShader<FBloomFragmentShader>();
		auto* Fragment = Shader.GetRHIShader(false);
		if (!Fragment) return;
		FRHIRenderTargetLayout Targets;
		Targets.NumColorRenderTargets = 1;
		Targets.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			EPixelFormat::RGBA16_FLOAT, ERHIAccess::ColorAttachmentReadWrite,
			ERHIRenderTargetLoadAction::Clear);
		auto Pipeline = RendererPrivate::CreateScreenPassPipeline(Draw.VertexShader.GetRHIShader(false), Fragment,
			Draw.VertexDeclaration, Shader.GetPipelineLayout(), Targets);
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Pipeline);
			if (!Request || Request->GetState() == ERHIPipelineState::Failed
				|| Request->GetState() == ERHIPipelineState::Canceled) return;
			FRenderPipelinePreparationBatch::Add(Request);
		}
		Draw.Bloom = std::make_shared<FPreparedBloom>(FPreparedBloom{
			std::move(Shader), std::move(Pipeline), Draw.SceneColorSampler});
	}

	auto FPostProcessRenderer::AddBloomPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const std::shared_ptr<const FPreparedBloom>& Draw, const FSceneView& View,
		const FSceneColorGraphOutput& SceneColor) -> FRDGTextureParameter
	{
		using FParameters = FBloomFragmentShader::FParameters;
		constexpr uint32 MaxLevels = 5;
		const bool bQuarter = View.Settings.PostProcess.BloomResolution == EBloomResolution::Quarter;
		const uint32 LevelLimit = bQuarter ? MaxLevels - 1 : MaxLevels;
		const EBloomStage ExtractStage = bQuarter ? EBloomStage::ExtractQuarter : EBloomStage::Extract;
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const float ExposureScale = DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV);
		auto AddPass = [&](std::string Name, EBloomStage Stage, FIntPoint Extent,
			FRDGTextureParameter Source, std::optional<FRDGTextureParameter> Detail = std::nullopt) -> FRDGTextureParameter
		{
			const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"Bloom", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
				.SetClearValue(FClearValueBinding(0, 0, 0, 0))}, Name + ".Color");
			auto Parameters = Graph.AllocParameters<FParameters>();
			Parameters->BloomSource = Graph.CreateSRV(Source.Texture, Source.Range);
			Parameters->BloomDetail = Detail ? Graph.CreateSRV(Detail->Texture, Detail->Range) : Parameters->BloomSource;
			Parameters->SceneColorSampler = Draw->Sampler;
			Parameters->Output = {Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
			const bool bExtract = IsBloomExtractStage(Stage);
			if (bExtract) Parameters->SceneReady = {SceneColor.Completion};
			const auto SourceExtent = Graph.GetTextureDesc(Source.Texture)->Extent;
			const auto SourceRect = bExtract ? View.ViewRect : FSceneViewRect{0, 0,
				static_cast<uint32>(SourceExtent.x), static_cast<uint32>(SourceExtent.y)};
			const FVector2f InvSourceSize(1.0f / SourceExtent.x, 1.0f / SourceExtent.y);
			const FBloomPassUniform Uniform{GetViewRectUV(SourceRect, InvSourceSize), InvSourceSize,
				ExposureScale, static_cast<uint32>(Stage)};
			Parameters->BloomPass = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));

			(void)Graph.AddRasterPass(Name, std::move(Parameters),
				[&Geometry = FullscreenGeometry, Draw, SourceRect, Extent](FRHICommandListImmediate& PassCommands,
					const FParameters& P, const FRDGParameterResolver& Resolver) {
					const auto* SceneReady = Resolver.ReadValue(P.SceneReady);
					if (SceneReady && !SceneReady->IsSuccess()) return;
					RendererPrivate::DrawScreenPass(PassCommands, Geometry, SourceRect,
						{0, 0, static_cast<uint32>(Extent.x), static_cast<uint32>(Extent.y)}, Draw->PipelineInitializer,
						[&](const FSceneViewRect&) {
							SetShaderParameters(PassCommands, Draw->FragmentShader, P, Resolver);
						});
				});
			return {Output, ColorRange};
		};

		std::array<FIntPoint, MaxLevels> Extents;
		std::array<FRDGTextureParameter, MaxLevels> Levels;
		FIntPoint Extent(static_cast<int32>(View.ViewRect.Width), static_cast<int32>(View.ViewRect.Height));
		FRDGTextureParameter Result{SceneColor.Color.Texture, ColorRange};
		uint32 NumLevels = 0;
		for (; NumLevels < LevelLimit; ++NumLevels)
		{
			const int32 Divisor = NumLevels == 0 && bQuarter ? 4 : 2;
			Extent = {(Extent.x + Divisor - 1) / Divisor, (Extent.y + Divisor - 1) / Divisor};
			Extents[NumLevels] = Extent;
			const bool bExtract = NumLevels == 0;
			Result = AddPass(bExtract ? "Scene.Bloom.Extract" : "Scene.Bloom.Downsample." + std::to_string(NumLevels),
				bExtract ? ExtractStage : EBloomStage::Downsample, Extent, Result);
			Levels[NumLevels] = Result;
			if (Extent.x == 1 && Extent.y == 1)
			{
				++NumLevels;
				break;
			}
		}
		for (uint32 Level = NumLevels - 1; Level > 0; --Level)
			Result = AddPass("Scene.Bloom.Upsample." + std::to_string(Level - 1),
				EBloomStage::Upsample, Extents[Level - 1], Result, Levels[Level - 1]);
		return Result;
	}

	auto FPostProcessRenderer::DescribeSceneTargets(uint32 Width, uint32 Height)
		-> std::array<FRHITextureCreateDesc, 2>
	{
		return {
			FRHITextureCreateDesc::Create2D("SceneColor", Width, Height,
				EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy)
				.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f)),
			FRHITextureCreateDesc::Create2D("SceneDepth", Width, Height,
				EPixelFormat::D32)
				.SetFlags(ETextureCreateFlags::DepthStencilTargetable
					| ETextureCreateFlags::ShaderResource)
				.SetClearValue(FClearValueBinding(0.0f, 0u))};
	}
	auto FPostProcessRenderer::Draw_RenderThread(
		FRHICommandListImmediate& CommandList,
		FRHITexture* SceneColor, FRHITexture* Output,
		const FPreparedPostProcess& Draw, const FClearValueBinding& ClearColor,
		bool bPresentOutput, const FSceneView& View, FRHITexture* Bloom) -> void
	{
		if (FullscreenGeometry.GetVertexBuffer_RenderThread() == nullptr
			|| FullscreenGeometry.GetIndexBuffer_RenderThread() == nullptr)
		{
			return;
		}

		const uint32 Width = SceneColor->GetSizeX();
		const uint32 Height = SceneColor->GetSizeY();
		FRHIRenderPassInfo Pass{};
		Pass.RenderTargetLayout = Draw.PipelineInitializer.RenderTargetLayout;
		Pass.ColorRenderTargets[0] = Output;
		Pass.ColorClearValues[0] = Draw.bClearFamilyOutput ? FClearValueBinding(0.f, 0.f, 0.f, 1.f) : ClearColor;
		CommandList.BeginRenderPass(Pass, bPresentOutput ? "PostProcessPresentRenderPass" : "PostProcessOffscreenRenderPass");
		const auto OutputRect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect
			: FSceneViewRect{0, 0, Output->GetSizeX(), Output->GetSizeY()};
		RendererPrivate::DrawScreenPass(CommandList, FullscreenGeometry, OutputRect, OutputRect, Draw.PipelineInitializer,
			[&](const FSceneViewRect& InputRect) {
				FPostProcessViewUniform ViewUniform;
				ViewUniform.InvRenderTargetSize = FVector2f(
					1.0f / static_cast<float>(Width),
					1.0f / static_cast<float>(Height));
				ViewUniform.SourceRect = GetViewRectUV(InputRect, ViewUniform.InvRenderTargetSize);
				ViewUniform.ExposureScale =
					DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV);
				if (Bloom)
				{
					ViewUniform.BloomIntensity = 0.15f;
					ViewUniform.BloomRect = GetViewRectUV(View.ViewRect, ViewUniform.InvRenderTargetSize);
				}
				const FRHIUniformBufferRange ViewUniformBuffer =
					CommandList.CreateUniformBufferRange(
						&ViewUniform,
						sizeof(ViewUniform));

				FPostProcessInputParameters::FParameters Parameters;
				Parameters.SceneColor = SceneColor;
				Parameters.Bloom = Bloom ? Bloom : SceneColor;
				Parameters.SceneColorSampler = Draw.SceneColorSampler;
				Parameters.View = ViewUniformBuffer;
				if (Draw.FXAAFragmentShader) SetShaderParameters(CommandList, Draw.FXAAFragmentShader, Parameters);
				else SetShaderParameters(CommandList, Draw.CopyFragmentShader, Parameters);
			});
		CommandList.EndRenderPass();
	}

	auto FPostProcessRenderer::PrepareMaterial_RenderThread(FRHICommandListImmediate& Commands,
		const FViewInfo& View, const FScene* Scene)
		-> std::shared_ptr<const FPreparedPostProcessMaterial>
	{
		using namespace RendererPrivate;
		const auto& Proxy = View.Settings.PostProcess.Material;
		if (!Proxy) return {};
		if (View.Logical.Qualification.bFailPostProcessMaterialPreparation) return {};
		const auto* Data = &Proxy->QueryMaterial_RenderThread();
		if (!Data->ShaderMap)
		{
			const std::string Diagnostic = Data->bPending
				? "pending without an accepted program" : "missing or failed accepted program";
			if (State->MaterialDiagnostic != Diagnostic)
				DURIN_WARN("PostProcess material bypassed: {}. Material compiler diagnostics remain on the material.", Diagnostic);
			State->MaterialDiagnostic = Diagnostic;
			return {};
		}
		State->MaterialDiagnostic.clear();
		const auto Program = Data->ShaderMap;
		const auto& Map = *Program;
		if (Map.GetCompilationOutput().Domain != EMaterialDomain::PostProcess || Map.GetCompilationOutput().Entries.size() != 1
			|| Map.CompiledShaders.size() != 1 || Map.GetCompilationOutput().Entries[0].Mesh
			|| Map.GetCompilationOutput().Entries[0].Shader.ShaderType != "FPostProcessMaterialShader"
			|| Map.PassContractVersion != MaterialProgramFormatVersion) return {};
		auto* Vertex = GetGlobalShaderMap().GetShader<FPostProcessVertexShader>().GetRHIShader(false);
		if (!Vertex) return {};
		auto Found = std::ranges::find_if(State->MaterialSlots, [&](const auto& Item) {
			return Item->Program == Program && Item->Vertex.GetReference() == Vertex;
		});
		if (Found == State->MaterialSlots.end())
		{
			if (State->MaterialSlots.size() == 8) State->MaterialSlots.erase(State->MaterialSlots.begin());
			auto Entry = std::make_unique<FState::FMaterialEntry>();
			Entry->Program = Program;
			Entry->Vertex = Vertex;
			State->MaterialSlots.push_back(std::move(Entry));
			Found = std::prev(State->MaterialSlots.end());
		}
		using FResult = TRenderResourceCreateResult<FState::FMaterialPipeline>;
		const auto* Pipeline = (*Found)->Slot.Resolve(Coordinator.GetGeneration_RenderThread(), [&]() -> FResult {
			FState::FMaterialPipeline Candidate;
			Candidate.Vertex = Vertex;
			const FShaderCode& Code = Map.CompiledShaders[0];
			auto Desc = FRHIShaderCreateDesc::Create("FPostProcessMaterialShader", Code.Frequency, Code.Code, Code.CodeHash);
			Desc.SetEntryPoint(Code.BinaryEntryPoint.c_str());
			Candidate.Fragment = GDynamicRHI->RHICreateShader(Desc);
			FPipelineLayoutDesc Layout;
			if (Candidate.Vertex && Candidate.Fragment && BuildPipelineLayoutFromShaders(std::span(&Code, 1), Layout))
			{
				FRHIRenderTargetLayout Targets;
				Targets.NumColorRenderTargets = 1;
				Targets.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::RGBA16_FLOAT,
					ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
				Candidate.PipelineInitializer = RendererPrivate::CreateScreenPassPipeline(Candidate.Vertex, Candidate.Fragment,
					Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread(), Layout, Targets);
			}
			else return FResult::Failure(MakeRendererResourceCreateError(
				ERenderResourceCreateErrorCategory::GraphicsPipeline, "FPostProcessMaterialShader", "optional-effect",
				ERenderResourceCreateErrorReason::PipelinePreparationRejected,
				ERenderResourceGenerationDependency::Shader | ERenderResourceGenerationDependency::Device | ERenderResourceGenerationDependency::Manual));
			return FResult::Success(std::move(Candidate));
		}, ReportRendererResourceCreateDiagnostic);
		if (!Pipeline) return {};
		auto Prepared = std::make_shared<FPreparedPostProcessMaterial>();
		if (!IsPreparedMaterialReady(*Data, "FPostProcessMaterialShader")) return {};
		Prepared->FallbackShader = GetGlobalShaderMap().GetShader<FPostProcessMaterialFallbackShader>();
		auto* FallbackFragment = Prepared->FallbackShader.GetRHIShader(false);
		if (!FallbackFragment) return {};
		Prepared->FallbackPipeline = Pipeline->PipelineInitializer;
		Prepared->FallbackPipeline.BoundShaders.FragmentShader = FallbackFragment;
		Prepared->FallbackPipeline.PipelineLayout = Prepared->FallbackShader.GetPipelineLayout();
		Prepared->Material = *Data;
		Prepared->bRejectBindings = View.Logical.Qualification.bFailPostProcessMaterialBindings;
		Prepared->PipelineVertexDeclaration = Pipeline->PipelineVertexDeclaration;
		Prepared->Vertex = Pipeline->Vertex; Prepared->Fragment = Pipeline->Fragment; Prepared->PipelineInitializer = Pipeline->PipelineInitializer;
		if (!State->MaterialResources) State->MaterialResources = std::make_unique<FSurfaceMaterialResources>(Coordinator, GetDefaultTextureResources());
		FResolvedSurfaceMaterial Material;
		if (!State->MaterialResources->Ensure_RenderThread(Prepared->Material, ESurfaceMaterialPass::PostProcess)
			|| !State->MaterialResources->Resolve_RenderThread(Prepared->Material, ESurfaceMaterialPass::PostProcess, {}, nullptr, nullptr, Material)) return {};
		const auto Layout = FCompiledSurfaceBindingLayout(Map.GetCompilationOutput().Entries[0].Bindings).WithoutSceneInputs();
		if (!Layout.IsValid()) return {};

		const auto RetainUniform = [&](FByteView Payload) {
			const auto Range = Payload.empty() ? FRHIUniformBufferRange{} : Commands.CreateUniformBufferRange(Payload.data(), Payload.size());
			if (Range.Buffer) Prepared->Resources.emplace_back(Range.Buffer);
			return Range;
		};
		const auto MaterialBuffer = RetainUniform(Prepared->Material.Representation.GetUniformPayload());
		const auto ViewBuffer = PrepareMeshViewUniform(Commands, View, false);
		if (!ViewBuffer.Buffer) return {};
		Prepared->Resources.emplace_back(ViewBuffer.Buffer);
		std::vector<FRHIUniformBufferRange> Collections;
		for (const auto& Required : Data->GetActiveCollections())
		{
			const auto Snapshot = Scene ? Scene->GetMaterialParameterCollection_RenderThread(Required.CollectionId) : nullptr;
			if (Snapshot && !Snapshot->Layout.HasCompatibleSchema(Required)) return {};
			const FByteView Payload = Snapshot ? FByteView(Snapshot->Payload) : FByteView(Required.DefaultPayload);
			if (Payload.size() != Required.UniformLayout.UniformPayloadSize) return {};
			Collections.push_back(RetainUniform(Payload));
			if (!Collections.back().Buffer) return {};
		}
		FMeshDrawShaderBindings Bindings;
		if (!PrepareCompiledSurfaceMaterial(Prepared->Fragment, Layout, Material, MaterialBuffer, {}, {}, ViewBuffer, {}, Collections, Bindings)) return {};
		Prepared->Bindings = std::move(Bindings.Parameters);
		for (auto& Binding : Prepared->Bindings)
		{
			if (Binding.Resource) Prepared->Resources.emplace_back(Binding.Resource);
		}
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			for (const auto* Initializer : {&Prepared->PipelineInitializer, &Prepared->FallbackPipeline})
			{
				auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(*Initializer);
				if (!Request) return {};
				FRenderPipelinePreparationBatch::Add(Request);
				if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled)
					return {};
			}
		}
		return Prepared;
	}

	auto FPostProcessRenderer::DrawMaterial_RenderThread(FRHICommandListImmediate& Commands,
		const FPreparedPostProcessMaterial& Prepared, const FSceneView& View, FRHITexture* Input0, FRHITexture* Depth,
		const FMaterialSceneTextureUniform& Uniform) -> void
	{
		check(Input0);
		const auto DrawFallback = [&] {
			FPostProcessMaterialFallbackShader::FParameters Parameters;
			Parameters.SceneColor = Input0;
			const auto Rect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect
				: FSceneViewRect{0, 0, Input0->GetSizeX(), Input0->GetSizeY()};
			RendererPrivate::DrawScreenPass(Commands, FullscreenGeometry, Rect, Rect, Prepared.FallbackPipeline,
				[&](const FSceneViewRect&) { SetShaderParameters(Commands, Prepared.FallbackShader, Parameters); });
		};
		if (Prepared.bRejectBindings) return DrawFallback();
		auto Scene = ResolveMaterialSceneTextureBindings(Commands, std::span<const FMaterialShaderBinding>(Prepared.Material.ShaderMap->GetCompilationOutput().Entries[0].Bindings), Input0, Depth, Uniform);
		if (!Scene) return DrawFallback();
		auto Bindings = Prepared.Bindings;
		Bindings.insert(Bindings.end(), Scene->Parameters.begin(), Scene->Parameters.end());
		RendererPrivate::DrawScreenPass(Commands, FullscreenGeometry, View.ViewRect, View.ViewRect, Prepared.PipelineInitializer,
			[&](const FSceneViewRect&) { Commands.SetShaderParameters(Prepared.Fragment, Bindings); });
	}

	auto FPostProcessRenderer::ReleaseResources_RenderThread() -> void
	{
		State->SceneColorSampler = nullptr;
		State->MaterialSlots.clear();
		if (State->MaterialResources) State->MaterialResources->ReleaseResources_RenderThread();
	}
} // namespace Durin

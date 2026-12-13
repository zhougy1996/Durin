#include "Shader/MaterialShader.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/ScreenPass.h"
#include "Renderers/ViewInfo.h"

#include "Renderers/DisplayMapping.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MaterialBindingResolution.h"
#include "Renderers/MaterialSceneTextures.h"
#include "Renderers/SceneViewPreparation.h"
#include "Materials/MaterialShaderMap.h"
#include "Scene.h"
#include "SceneView.h"
#include "DynamicRHI.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Resources/FullscreenGeometryResources.h"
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
		BEGIN_SHADER_PARAMETERS(FPostProcessInputParameters)
			SHADER_PARAMETER_TEXTURE_VIEW(SceneColor);
			SHADER_PARAMETER_TEXTURE_VIEW(Bloom);
			SHADER_PARAMETER_SAMPLER(SceneColorSampler);
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(View);
		END_SHADER_PARAMETERS();
	};

	class FCopySceneColorFragmentShader : public FGlobalShader
	{
	public:
		using FParameters = FPostProcessInputParameters::FParameters;
		INCLUDE_SHADER_PARAMETERS_FOR(FCopySceneColorFragmentShader, FPostProcessInputParameters);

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
		BEGIN_SHADER_PARAMETERS(FPostProcessMaterialFallbackShader)
			SHADER_PARAMETER_TEXTURE(SceneColor);
		END_SHADER_PARAMETERS();
		DURIN_DECLARE_GLOBAL_SHADER(FPostProcessMaterialFallbackShader, FGlobalShader, "/Engine/PostProcess",
			EShaderFrequency::Fragment, "MaterialFallbackMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FPostProcessMaterialFallbackShader);

	class FFXAAFragmentShader : public FGlobalShader
	{
	public:
		using FParameters = FPostProcessInputParameters::FParameters;
		INCLUDE_SHADER_PARAMETERS_FOR(FFXAAFragmentShader, FPostProcessInputParameters);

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
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FBloomFragmentShader, "FBloomPassParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(BloomSource, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(BloomDetail, "Texture2D")
			RDG_SHADER_SAMPLER(SceneColorSampler)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(BloomPass)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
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
		BEGIN_SHADER_PARAMETERS(FSceneRectClearShader)
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(RectClear);
		END_SHADER_PARAMETERS();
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
			BEGIN_SHADER_PARAMETERS(FPostProcessMaterialShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBuffer, true, Draw);
				MATERIAL_PARAMETER(View, MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, UniformBuffer, true, Pass);
#include "Material/SceneTexturesParameters.inl"
			END_SHADER_PARAMETERS();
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

} // namespace Durin

namespace Durin::PostProcess
{
	auto AddFamilyClearPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
		std::span<const FViewInfo> Views, FRDGTextureRef Color, FRDGTextureRef Depth) -> bool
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
			FullscreenGeometry.EnsureResources_RenderThread(Commands);
			const auto Vertex = GetGlobalShaderMap().GetShader<FPostProcessVertexShader>();
			Fragment = GetGlobalShaderMap().GetShader<FSceneRectClearShader>();
			if (!Vertex.GetRHIShader(false) || !Fragment.GetRHIShader(false)) return false;
			Pipeline = RendererPrivate::CreateScreenPassPipeline(Vertex.GetRHIShader(false), Fragment.GetRHIShader(false),
				FullscreenGeometry.GetVertexDeclaration_RenderThread(), Fragment.GetPipelineLayout(), RenderTargetLayouts::MakeGraphSceneTargets());
			Pipeline.DepthStencilState = RHICreateDepthStencilState({.bEnableTest = true, .bEnableWrite = true,
				.CompareOp = ERHIDepthCompareOp::Always});
		}
		auto P = Graph.AllocParameters<FBaseScenePassResources>();
		P->RenderTargets[0] = {Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		P->RenderTargets.DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = FClearValueBinding(First.ClearColor.r, First.ClearColor.g, First.ClearColor.b, First.ClearColor.a);
		Raster.DepthStencilClearValue = FClearValueBinding(First.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f, 0u);
		(void)Graph.AddRasterPass(RDG_EVENT_NAME("Scene.ClearFamily"), P, [&FullscreenGeometry, Views, DifferentClear, bDrawRects, Pipeline, Fragment]
			(FRHICommandListImmediate& Cmd) {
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

	static auto PrepareBloom(const FSceneView& View, FPreparedPostProcess& Draw) -> void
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
			{Draw.VertexShader, std::move(Shader), Draw.VertexDeclaration, std::move(Pipeline)}, Draw.SceneColorSampler});
	}

	static auto PrepareMaterial(FRHICommandListImmediate& Commands, const FPreparedPostProcess& Draw,
		FPostProcessResources& Resources, RendererPrivate::FSurfaceMaterialResources& SurfaceMaterials,
		const FRenderResourceGeneration& Generation,
		const FViewInfo& View, const FScene* Scene)
		-> std::shared_ptr<const FPreparedPostProcessMaterial>
	{
		using namespace RendererPrivate;
		const auto& Proxy = View.Settings.PostProcess.Material;
		if (!Proxy) return {};
		const auto* Data = &Proxy->QueryMaterial_RenderThread();
		if (!Data->ShaderMap)
		{
			const std::string Diagnostic = Data->bPending
				? "pending without an accepted program" : "missing or failed accepted program";
			if (Resources.MaterialDiagnostic != Diagnostic)
				DURIN_WARN("PostProcess material bypassed: {}. Material compiler diagnostics remain on the material.", Diagnostic);
			Resources.MaterialDiagnostic = Diagnostic;
			return {};
		}
		Resources.MaterialDiagnostic.clear();
		const auto& Program = Data->ShaderMap;
		if (Program->GetCompilationOutput().Domain != EMaterialDomain::PostProcess
			|| Program->GetCompilationOutput().Entries.size() != 1 || Program->CompiledShaders.size() != 1
			|| !IsPreparedMaterialReady(*Data, "FPostProcessMaterialShader")) return {};
		FMaterialShaders Shaders;
		FMaterialShaderQuery Query{.Identity = Data->PlanningPassIdentity.ShaderMap};
		Query.Types.AddShaderType<FPostProcessMaterialShader>();
		if (!FMaterialShaderMap::TryGetShaders(Program, Query, Generation, Shaders)) return {};
		TMaterialShaderRef<FPostProcessMaterialShader> Pixel;
		if (!Shaders.TryGetShader(EShaderFrequency::Fragment, Pixel)) return {};
		auto MaterialDraw = std::make_shared<FPreparedPostProcessMaterial>();
		MaterialDraw->Vertex = Draw.VertexShader.GetRHIShader(false);
		MaterialDraw->Fragment = Pixel.GetRHIShader(false);
		if (!MaterialDraw->Vertex || !MaterialDraw->Fragment) return {};
		MaterialDraw->PipelineVertexDeclaration = Draw.VertexDeclaration;
		FRHIRenderTargetLayout Targets;
		Targets.NumColorRenderTargets = 1;
		Targets.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::RGBA16_FLOAT,
			ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
		MaterialDraw->PipelineInitializer = CreateScreenPassPipeline(MaterialDraw->Vertex, MaterialDraw->Fragment,
			Draw.VertexDeclaration, Shaders.GetPipelineLayout(), Targets);
		MaterialDraw->FallbackShader = GetGlobalShaderMap().GetShader<FPostProcessMaterialFallbackShader>();
		auto* FallbackFragment = MaterialDraw->FallbackShader.GetRHIShader(false);
		if (!FallbackFragment) return {};
		MaterialDraw->FallbackPipeline = MaterialDraw->PipelineInitializer;
		MaterialDraw->FallbackPipeline.BoundShaders.FragmentShader = FallbackFragment;
		MaterialDraw->FallbackPipeline.PipelineLayout = MaterialDraw->FallbackShader.GetPipelineLayout();
		MaterialDraw->Material = *Data;
		FResolvedSurfaceMaterial Material;
		if (!SurfaceMaterials.Ensure_RenderThread(MaterialDraw->Material, ESurfaceMaterialPass::PostProcess)
			|| !SurfaceMaterials.Resolve_RenderThread(MaterialDraw->Material, ESurfaceMaterialPass::PostProcess, {}, nullptr, nullptr, Material)) return {};
		const auto Layout = FCompiledSurfaceBindingLayout(Pixel.GetShader()->GetAcceptedParameterBindings()).WithoutSceneInputs();
		if (!Layout.IsValid()) return {};

		const auto RetainUniform = [&](FByteView Payload) {
			const auto Range = Payload.empty() ? FRHIUniformBufferRange{} : Commands.CreateUniformBufferRange(Payload.data(), Payload.size());
			if (Range.Buffer) MaterialDraw->Resources.emplace_back(Range.Buffer);
			return Range;
		};
		const auto MaterialBuffer = RetainUniform(MaterialDraw->Material.Representation.GetUniformPayload());
		const auto ViewBuffer = PrepareMeshViewUniform(Commands, View, false);
		if (!ViewBuffer.Buffer) return {};
		MaterialDraw->Resources.emplace_back(ViewBuffer.Buffer);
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
		if (!PrepareCompiledSurfaceMaterial(MaterialDraw->Fragment, Layout, Material, MaterialBuffer, {}, {}, ViewBuffer, {}, Collections, Bindings)) return {};
		MaterialDraw->Bindings = std::move(Bindings.Parameters);
		for (auto& Binding : MaterialDraw->Bindings)
		{
			if (Binding.Resource) MaterialDraw->Resources.emplace_back(Binding.Resource);
		}
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			for (const auto* Initializer : {&MaterialDraw->PipelineInitializer, &MaterialDraw->FallbackPipeline})
			{
				if (!FRenderPipelinePreparationBatch::PrecacheGraphicsPipeline(*Initializer)) return {};
			}
		}
		return MaterialDraw;
	}

	auto Prepare(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
		FPostProcessResources& Resources, RendererPrivate::FSurfaceMaterialResources& SurfaceMaterials,
		const FRenderResourceGeneration& Generation, const FViewInfo& View, const FScene* Scene,
		const FSceneViewRenderOptions& Options, EPixelFormat OutputFormat, EPostProcessOutputLoad OutputLoad,
		FPreparedPostProcess& OutDraw) -> bool
	{
		FullscreenGeometry.EnsureResources_RenderThread(CommandList);
		if (!Resources.SceneColorSampler)
			Resources.SceneColorSampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
		if (!Resources.SceneColorSampler) return false;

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

		Draw.SceneColorSampler = Resources.SceneColorSampler;
		Draw.VertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Draw.PipelineInitializer = RendererPrivate::CreateScreenPassPipeline(Vertex, Fragment, Draw.VertexDeclaration,
			bEnableFXAA ? Draw.FXAAFragmentShader.GetPipelineLayout() : Draw.CopyFragmentShader.GetPipelineLayout(), Targets);
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines()
			&& !FRenderPipelinePreparationBatch::PrecacheGraphicsPipeline(Draw.PipelineInitializer)) return false;
		if (!HasPostProcessDiagnostic(View, Options))
		{
			PrepareBloom(View, Draw);
			Draw.Material = PrepareMaterial(CommandList, Draw, Resources, SurfaceMaterials, Generation, View, Scene);
		}
		OutDraw = std::move(Draw);
		return true;
	}

	auto AddBloomPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
		const std::shared_ptr<const FPreparedBloom>& Draw, const FSceneView& View,
		FRDGTextureRef SceneColor) -> FRDGTextureSRVRef
	{
		using FParameters = FBloomFragmentShader::FParameters;
		constexpr uint32 MaxLevels = 5;
		const bool bQuarter = View.Settings.PostProcess.BloomResolution == EBloomResolution::Quarter;
		const uint32 LevelLimit = bQuarter ? MaxLevels - 1 : MaxLevels;
		const EBloomStage ExtractStage = bQuarter ? EBloomStage::ExtractQuarter : EBloomStage::Extract;
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const float ExposureScale = DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV);
		auto AddPass = [&](std::string Name, EBloomStage Stage, FIntPoint Extent,
			FRDGTextureSRVRef Source, FRDGTextureSRVRef Detail = nullptr) -> FRDGTextureSRVRef
		{
			const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"Bloom", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
				.SetClearValue(FClearValueBinding(0, 0, 0, 0))}, Name + ".Color");
			auto Parameters = Graph.AllocParameters<FParameters>();
			Parameters->BloomSource = Source;
			Parameters->BloomDetail = Detail ? Detail : Source;
			Parameters->SceneColorSampler = Draw->Sampler;
			Parameters->RenderTargets[0] = {Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
			const bool bExtract = IsBloomExtractStage(Stage);
			const auto SourceExtent = Source->Texture->Desc.Extent;
			const auto SourceRect = bExtract ? View.ViewRect : FSceneViewRect{0, 0,
				static_cast<uint32>(SourceExtent.x), static_cast<uint32>(SourceExtent.y)};
			const FVector2f InvSourceSize(1.0f / SourceExtent.x, 1.0f / SourceExtent.y);
			const FBloomPassUniform Uniform{GetViewRectUV(SourceRect, InvSourceSize), InvSourceSize,
				ExposureScale, static_cast<uint32>(Stage)};
			Parameters->BloomPass = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));

			const FSceneViewRect Rect{0, 0, static_cast<uint32>(Extent.x), static_cast<uint32>(Extent.y)};
			(void)RendererPrivate::AddFullscreenPass(Graph, Name, Parameters, FullscreenGeometry, Draw->Pass, Rect);
			return Graph.CreateSRV(Output, ColorRange);
		};

		std::array<FIntPoint, MaxLevels> Extents;
		std::array<FRDGTextureSRVRef, MaxLevels> Levels{};
		FIntPoint Extent(static_cast<int32>(View.ViewRect.Width), static_cast<int32>(View.ViewRect.Height));
		auto Result = Graph.CreateSRV(SceneColor, ColorRange);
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

	auto DescribeSceneTargets(uint32 Width, uint32 Height)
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
	auto Draw(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
		FRDGTextureSRVRef SceneColor,
		const FPreparedPostProcess& Draw, const FSceneViewRect& OutputRect,
		const FSceneView& View, FRDGTextureSRVRef Bloom) -> void
	{
		if (FullscreenGeometry.GetVertexBuffer_RenderThread() == nullptr
			|| FullscreenGeometry.GetIndexBuffer_RenderThread() == nullptr)
		{
			return;
		}

		auto* ColorInput = SceneColor->GetRHI();
		auto* BloomInput = Bloom ? Bloom->GetRHI() : ColorInput;
		requiref(ColorInput && BloomInput, "Display mapping requires prepared scene color and Bloom views.");
		const auto Extent = SceneColor->Texture->Desc.Extent;

		RendererPrivate::DrawScreenPass(CommandList, FullscreenGeometry, OutputRect, Draw.PipelineInitializer,
			[&] {
				FPostProcessViewUniform ViewUniform;
				ViewUniform.InvRenderTargetSize = FVector2f(
					1.0f / static_cast<float>(Extent.x),
					1.0f / static_cast<float>(Extent.y));
				ViewUniform.SourceRect = GetViewRectUV(OutputRect, ViewUniform.InvRenderTargetSize);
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
				Parameters.SceneColor = ColorInput;
				Parameters.Bloom = BloomInput;
				Parameters.SceneColorSampler = Draw.SceneColorSampler;
				Parameters.View = ViewUniformBuffer;
				if (Draw.FXAAFragmentShader) SetShaderParameters(CommandList, Draw.FXAAFragmentShader, Parameters);
				else SetShaderParameters(CommandList, Draw.CopyFragmentShader, Parameters);
			});
	}

	auto DrawMaterial(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
		const FPreparedPostProcessMaterial& MaterialDraw, const FSceneView& View, const FMaterialSceneTextureBindings& SceneBindings,
		const FMaterialSceneTexturePassParameters& SceneInputs) -> void
	{
		const auto& Input0 = SceneInputs.PostProcessInput0;
		check(Input0);
		const auto DrawFallback = [&] {
			FPostProcessMaterialFallbackShader::FParameters Parameters;
			// The copy loads mip zero directly, including when a sampled view could not be created.
			Parameters.SceneColor = Input0->GetParentRHI();
			const auto Extent = Input0->Texture->Desc.Extent;
			const auto Rect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect
				: FSceneViewRect{0, 0, static_cast<uint32>(Extent.x), static_cast<uint32>(Extent.y)};
			RendererPrivate::DrawScreenPass(Commands, FullscreenGeometry, Rect, MaterialDraw.FallbackPipeline,
				[&] { SetShaderParameters(Commands, MaterialDraw.FallbackShader, Parameters); });
		};
		auto Bindings = MaterialDraw.Bindings;
		if (!ResolveMaterialSceneTextureViews(SceneBindings, SceneInputs, Bindings))
			return DrawFallback();
		RendererPrivate::DrawScreenPass(Commands, FullscreenGeometry, View.ViewRect, MaterialDraw.PipelineInitializer,
			[&] { Commands.SetShaderParameters(MaterialDraw.Fragment, Bindings); });
	}
} // namespace Durin::PostProcess

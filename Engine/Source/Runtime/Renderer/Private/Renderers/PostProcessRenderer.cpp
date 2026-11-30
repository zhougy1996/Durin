#include "Shader/MaterialShader.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/PostProcessRenderer.h"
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
		DURIN_BEGIN_SHADER_PARAMETERS(FBloomFragmentShader)
			DURIN_SHADER_PARAMETER_TEXTURE(BloomSource);
			DURIN_SHADER_PARAMETER_TEXTURE(BloomDetail);
			DURIN_SHADER_PARAMETER_SAMPLER(SceneColorSampler);
			DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(BloomPass);
		DURIN_END_SHADER_PARAMETERS();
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
			std::shared_ptr<const FMaterialProgram> Program;
			FShaderRHIRef Vertex;
			FMaterialSlot Slot{ERenderResourceGenerationDependency::Device};
		};
		std::vector<std::unique_ptr<FMaterialEntry>> MaterialSlots;
		std::unique_ptr<RendererPrivate::FSurfaceMaterialResources> MaterialResources;
		FTextureRHIRef MaterialOutput;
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
		FRHICommandListImmediate& CommandList, bool bEnableFXAA, const FRHIRenderTargetLayout& Targets, FPreparedPostProcess& OutDraw)
		-> bool
	{
		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList)) return false;
		if (!State->SceneColorSampler)
			State->SceneColorSampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
		if (!State->SceneColorSampler) return false;

		const auto& Map = GetGlobalShaderMap();
		FPreparedPostProcess Draw;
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
		OutDraw = std::move(Draw);
		return true;
	}

	auto FPostProcessRenderer::PrepareBloom_RenderThread(const FSceneView& View,
		const FSceneViewRenderOptions& Options, FPreparedPostProcess& Draw) -> void
	{
		if (!View.Settings.PostProcess.bEnableBloom || HasPostProcessDiagnostic(View, Options))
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

	auto FPostProcessRenderer::DrawBloom_RenderThread(FRHICommandListImmediate& Commands,
		const FPreparedBloom& Draw, EBloomStage Stage, FRHITexture* Source,
		FRHITexture* Detail, FRHITexture* Output, const FSceneView& View) -> void
	{
		const auto SourceRect = IsBloomExtractStage(Stage) ? View.ViewRect : FSceneViewRect{0, 0, Source->GetSizeX(), Source->GetSizeY()};
		RendererPrivate::DrawScreenPass(Commands, FullscreenGeometry, SourceRect, {0, 0, Output->GetSizeX(), Output->GetSizeY()},
			Draw.PipelineInitializer, [&](const FSceneViewRect& InputRect) {
				const FVector2f InvSourceSize(1.0f / Source->GetSizeX(), 1.0f / Source->GetSizeY());
				const FBloomPassUniform Uniform{
					GetViewRectUV(InputRect, InvSourceSize),
					InvSourceSize, DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV),
					static_cast<uint32>(Stage)};
				FBloomFragmentShader::FParameters Parameters;
				Parameters.BloomSource = Source;
				Parameters.BloomDetail = Detail ? Detail : Source;
				Parameters.SceneColorSampler = Draw.Sampler;
				Parameters.BloomPass = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
				SetShaderParameters(Commands, Draw.FragmentShader, Parameters);
			});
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
		const FSceneView& View, const FSceneViewRenderOptions& Options, FScene* Scene, uint32 Width, uint32 Height,
		bool bRejectPreparation, bool bRejectBindings)
		-> std::shared_ptr<const FPreparedPostProcessMaterial>
	{
		using namespace RendererPrivate;
		const auto& Proxy = View.Settings.PostProcess.Material;
		if (!Proxy || HasPostProcessDiagnostic(View, Options))
		{
			State->MaterialOutput = nullptr;
			return {};
		}
		if (bRejectPreparation) return {};
		const auto* Data = &Proxy->QueryMaterial_RenderThread();
		if (!Data->CompiledProgram)
		{
			const std::string Diagnostic = Data->bPending
				? "pending without an accepted program" : "missing or failed accepted program";
			if (State->MaterialDiagnostic != Diagnostic)
				DURIN_WARN("PostProcess material bypassed: {}. Material compiler diagnostics remain on the material.", Diagnostic);
			State->MaterialDiagnostic = Diagnostic;
			State->MaterialOutput = nullptr;
			return {};
		}
		State->MaterialDiagnostic.clear();
		const auto Program = Data->CompiledProgram;
		const auto& Map = Program->GetShaderMap();
		if (Map.Domain != EMaterialDomain::PostProcess || Map.Entries.size() != 1
			|| Map.CompiledShaders.size() != 1 || Map.Entries[0].Mesh
			|| Map.Entries[0].Shader.ShaderType != "FPostProcessMaterialShader"
			|| Map.PassContractVersion != CurrentMaterialPassContractVersion) return {};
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
		if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
		{
			auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Pipeline->PipelineInitializer);
			if (!Request) return {};
			FRenderPipelinePreparationBatch::Add(Request);
			if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled) return {};
		}
		auto Prepared = std::make_shared<FPreparedPostProcessMaterial>();
		if (!IsPreparedMaterialReady(*Data, "FPostProcessMaterialShader")) return {};
		Prepared->Material = *Data;
		Prepared->bRejectBindings = bRejectBindings;
		Prepared->PipelineVertexDeclaration = Pipeline->PipelineVertexDeclaration;
		Prepared->Vertex = Pipeline->Vertex; Prepared->Fragment = Pipeline->Fragment; Prepared->PipelineInitializer = Pipeline->PipelineInitializer;
		if (!State->MaterialResources) State->MaterialResources = std::make_unique<FSurfaceMaterialResources>(Coordinator, GetDefaultTextureResources());
		FResolvedSurfaceMaterial Material;
		if (!State->MaterialResources->Ensure_RenderThread(Prepared->Material, ESurfaceMaterialPass::PostProcess)
			|| !State->MaterialResources->Resolve_RenderThread(Prepared->Material, ESurfaceMaterialPass::PostProcess, {}, nullptr, nullptr, Material)) return {};
		const auto Layout = FCompiledSurfaceBindingLayout(Map.Entries[0].Bindings).WithoutSceneInputs();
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
		for (const auto& Required : Program->ActiveCollections)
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
		if (!State->MaterialOutput || State->MaterialOutput->GetSizeX() != Width || State->MaterialOutput->GetSizeY() != Height)
		{
			State->MaterialOutput = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
				"PostProcessMaterialOutput", Width, Height, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			if (State->MaterialOutput) Commands.TransitionTextures(std::array{FRHITextureTransition{State->MaterialOutput,
				{ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead}});
		}
		if (!State->MaterialOutput) return {};
		Prepared->Output = State->MaterialOutput;
		return Prepared;
	}

	auto FPostProcessRenderer::DrawMaterial_RenderThread(FRHICommandListImmediate& Commands,
		const FPreparedPostProcessMaterial& Prepared, const FSceneView& View, FRHITexture* Input0, FRHITexture* Depth,
		const FMaterialSceneTextureUniform& Uniform) -> bool
	{
		if (Prepared.bRejectBindings || !Input0 || Input0 == Prepared.Output.GetReference() || !Prepared.Output) return false;
		auto Scene = ResolveMaterialSceneTextureBindings(Commands, std::span<const FMaterialShaderBinding>(Prepared.Material.CompiledProgram->GetShaderMap().Entries[0].Bindings), Input0, Depth, Uniform);
		if (!Scene) return false;
		auto Bindings = Prepared.Bindings;
		Bindings.insert(Bindings.end(), Scene->Parameters.begin(), Scene->Parameters.end());
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(EPixelFormat::RGBA16_FLOAT,
			ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
		Pass.ColorRenderTargets[0] = Prepared.Output;
		Pass.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		Commands.BeginRenderPass(Pass, "Scene.PostProcessMaterial");
		SetGraphicsPipelineState(Commands, Prepared.PipelineInitializer);
		RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
		Commands.SetShaderParameters(Prepared.Fragment, Bindings);
		Commands.BindVertexBuffer(0, FullscreenGeometry.GetVertexBuffer_RenderThread(), 0);
		Commands.BindIndexBuffer(FullscreenGeometry.GetIndexBuffer_RenderThread(), 0);
		Commands.DrawIndexed(3, 0, 0);
		Commands.EndRenderPass();
		return true;
	}

	auto FPostProcessRenderer::ReleaseResources_RenderThread() -> void
	{
		State->SceneColorSampler = nullptr;
		State->MaterialSlots.clear();
		State->MaterialOutput = nullptr;
		if (State->MaterialResources) State->MaterialResources->ReleaseResources_RenderThread();
	}
} // namespace Durin

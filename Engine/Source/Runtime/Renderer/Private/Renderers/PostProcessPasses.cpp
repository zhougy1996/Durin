#include "Shader/MaterialShader.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/PostProcessRendering.h"
#include "Renderers/ScreenPass.h"
#include "Renderers/ViewInfo.h"

#include "Renderers/DisplayMapping.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MaterialSceneTextures.h"
#include "Renderers/SceneViewPreparation.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Scene.h"
#include "SceneView.h"
#include "DynamicRHI.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Resources/FullscreenGeometryResources.h"
#include "CoreGlobals.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "Math/Operations.h"
#include "Shader/GlobalShader.h"

namespace Durin
{
	class FPostProcessInputParameters
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FPostProcessInputParameters, "DisplayMapping", ERDGAccessDomain::Graphics)
			RDG_SHADER_TEXTURE_SRV(SceneColor, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(Bloom, "Texture2D<float4>")
			RDG_SHADER_SAMPLER(SceneColorSampler)
			RDG_SHADER_UNIFORM_BUFFER(View)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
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
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FBloomFragmentShader, "FBloomPassParameters", ERDGAccessDomain::Graphics)
			RDG_SHADER_TEXTURE_SRV(BloomSource, "Texture2D")
			RDG_SHADER_TEXTURE_SRV(BloomDetail, "Texture2D")
			RDG_SHADER_SAMPLER(SceneColorSampler)
			RDG_SHADER_UNIFORM_BUFFER(BloomPass)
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
			SHADER_PARAMETER_UNIFORM_BUFFER(RectClear);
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
				.GetRequiredProperties = MaterialShaderInputs::PostProcess, .Domain = EMaterialDomain::PostProcess,
				.PassSource = "Material/PostProcessPass",
				.ResolvePassProvider = &FMaterialSceneTexturePassParameters::ResolveProvider}; }
			BEGIN_SHADER_PARAMETERS(FPostProcessMaterialShader)
				MATERIAL_PARAMETER(View, MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, true, Pass);
#include "Material/SceneTexturesParameters.inl"
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_MATERIAL_SHADER(FPostProcessMaterialShader, nullptr,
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
			FVector4f DisplayReferred{};
		};
		static_assert(sizeof(FPostProcessViewUniform) == 64);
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

		auto HasPostProcessDiagnostic(const FSceneView& View) -> bool
		{
			return View.Settings.DirectionalShadow.DiagnosticMode != EDirectionalShadowDiagnosticMode::Lit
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
			return Entry.ClearColor != First.ClearColor;
		};
		// A single attachment clear covers the usual case. Mixed clear values need
		// a rectangle draw only for the views whose background or depth differs.
		const bool bDrawRects = std::ranges::any_of(Views, DifferentClear);
		RendererPrivate::FScreenPassViewInfo Screen;
		std::optional<RendererPrivate::TGlobalScreenPass<FPostProcessVertexShader, FSceneRectClearShader>> State;
		if (bDrawRects)
		{
			Screen = RendererPrivate::FScreenPassViewInfo::Prepare(Commands, FullscreenGeometry);
			State = RendererPrivate::TryPrepareScreenPass<FPostProcessVertexShader, FSceneRectClearShader>(Screen);
			if (!State) return false;
			State->DepthStencil = RHICreateDepthStencilState({.bEnableTest = true, .bEnableWrite = true,
				.CompareOp = ERHIDepthCompareOp::Always});
		}
		auto P = Graph.AllocParameters<FBaseScenePassResources>();
		P->RenderTargets[0] = {Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		P->RenderTargets.DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		P->RenderTargets[0].ClearValue = FClearValueBinding(First.ClearColor.r, First.ClearColor.g, First.ClearColor.b, First.ClearColor.a);
		P->RenderTargets.DepthStencil.ClearValue = FClearValueBinding(SceneDepthFar, 0u);
		(void)Graph.AddPass(RDG_EVENT_NAME("Scene.ClearFamily"), P, ERDGPassFlags::Raster, [Screen, Views, DifferentClear, State]
			(FRHICommandList& Cmd, const FBaseScenePassResources&) {
			if (!State) return;
			for (const auto& Entry : Views)
			{
				if (!DifferentClear(Entry)) continue;
				RendererPrivate::DrawScreenPass(Cmd, Screen, Entry.UnconstrainedViewRect, *State, [&] {
					const std::array<FVector4f, 2> Values{FVector4f(Entry.ClearColor), FVector4f(SceneDepthFar)};
					FSceneRectClearShader::FParameters Params;
					Params.RectClear = Cmd.CreateUniformBufferRange(Values.data(), sizeof(Values));
					SetShaderParameters(Cmd, State->PixelShader, Params);
				});
			}
		});
		return true;
	}

	static auto PrepareMaterial(FRHICommandListImmediate& Commands, FPostProcessResources& Resources,
		const FSceneView& View, const FScene* Scene, const FMaterialRenderBinding* Proxy)
		-> std::shared_ptr<const FPreparedPostProcessMaterial>
	{
		using namespace RendererPrivate;
		if (!Proxy) return {};
		const auto* Material = Proxy->GetMaterialNoFallback(View.GetFeatureLevel());
		if (!Material || !Material->IsRenderingThreadShaderMapComplete() || !Proxy->EvaluateUniformExpressions_RenderThread())
		{
			const std::string Diagnostic = "no complete material with valid uniform parameters";
			if (Resources.MaterialDiagnostic != Diagnostic)
				DURIN_WARN("PostProcess material bypassed: {}. Material compiler diagnostics remain on the material.", Diagnostic);
			Resources.MaterialDiagnostic = Diagnostic;
			return {};
		}
		Resources.MaterialDiagnostic.clear();
		const auto& Program = Material->GetRenderingThreadShaderMap();
		if (Program->GetCompilationOutput().FeatureLevel != View.GetFeatureLevel()
			|| Program->GetCompilationOutput().Domain != EMaterialDomain::PostProcess
			|| Program->GetCompilationOutput().Entries.size() != 1) return {};
		FMaterialShaders Shaders;
		FMaterialShaderTypes Types;
		Types.AddShaderType<FPostProcessMaterialShader>();
		if (!Program->TryGetShaders(Types, nullptr, Shaders)) return {};
		TMaterialShaderRef<FPostProcessMaterialShader> Pixel;
		if (!Shaders.TryGetShader(EShaderFrequency::Fragment, Pixel)) return {};
		const auto Vertex = GetGlobalShaderMap().GetShader<FPostProcessVertexShader>();
		auto MaterialDraw = std::make_shared<FPreparedPostProcessMaterial>();
		MaterialDraw->ShaderMap = Program;
		MaterialDraw->Vertex = Vertex.GetRHIShader(false);
		MaterialDraw->Fragment = Pixel.GetRHIShader(false);
		if (!MaterialDraw->Vertex || !MaterialDraw->Fragment) return {};
		const auto& Cache = Proxy->GetUniformExpressionCache();
		const auto Uniform = Cache.GetRetainedUniformRange(Program.get());
		if (!Uniform.Buffer) return {};
		const auto& Layout = Pixel.GetShader()->GetMaterialBindingLayout();
		MaterialDraw->Layout = &Layout;

		const auto ViewBuffer = PrepareDirectViewUniform(Commands, View);
		if (!ViewBuffer.Buffer) return {};
		MaterialDraw->Resources.emplace_back(ViewBuffer.Buffer);
		std::vector<FRHIUniformBufferRange> Collections;
		if (!FSurfaceMaterialResources::ResolveCollectionUniforms(Scene, *Program, Collections)) return {};
		if (!PrepareCompiledSurfaceMaterial(Layout, Uniform, ViewBuffer, Collections, MaterialDraw->Bindings)) return {};
		for (auto& Binding : MaterialDraw->Bindings)
		{
			if (Binding.Resource) MaterialDraw->Resources.emplace_back(Binding.Resource);
		}
		return MaterialDraw;
	}

	auto ConfigureDisplay(FPreparedPostProcess& Draw, bool bEnableFXAA) -> bool
	{
		const auto Select = [&]<typename Pixel>() {
			auto State = RendererPrivate::TryPrepareScreenPass<FPostProcessVertexShader, Pixel>(Draw.Screen);
			if (!State) return false;
			Draw.Display = std::move(*State);
			return true;
		};
		return bEnableFXAA ? Select.operator()<FFXAAFragmentShader>() : Select.operator()<FCopySceneColorFragmentShader>();
	}

	auto Prepare(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
		FPostProcessResources& Resources,
		const FViewInfo& View, const FScene* Scene,
		EPostProcessOutputLoad OutputLoad,
		FPreparedPostProcess& OutDraw) -> bool
	{
		if (!Resources.SceneColorSampler)
			Resources.SceneColorSampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());

		FPreparedPostProcess Draw;
		Draw.ExposureScale = DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV);
		const bool bEnableFXAA = View.Settings.PostProcess.bEnableFXAA;
		Draw.bClearFamilyOutput = OutputLoad == EPostProcessOutputLoad::ClearFamily;
		Draw.LoadAction = OutputLoad == EPostProcessOutputLoad::Load
			? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear;
		Draw.SceneColorSampler = Resources.SceneColorSampler;
		Draw.Screen = RendererPrivate::FScreenPassViewInfo::Prepare(CommandList, FullscreenGeometry);
		if (!Draw.SceneColorSampler || !ConfigureDisplay(Draw, bEnableFXAA)) return false;
		const auto& Materials = View.GetBufferVisualizationSettings().Materials;
		Draw.Visualization.resize(Materials.size());
		for (size_t Index = 0; Index < Materials.size(); ++Index)
			if (const auto* Material = Materials[Index].Material)
				Draw.Visualization[Index] = PrepareMaterial(CommandList, Resources, View, Scene, Material);
		if (!HasPostProcessDiagnostic(View))
		{
			if (View.Settings.PostProcess.bEnableBloom)
			{
				auto Bloom = GetGlobalShaderMap().GetShader<FBloomFragmentShader>();
				if (Bloom.GetRHIShader(false)) Draw.Bloom = std::move(Bloom);
			}
			for (const auto& Node : View.GetPostProcessMaterials())
				if (Node.Location != EBlendableLocation::BL_SceneColorBeforeBloom &&
					Node.Location != EBlendableLocation::BL_SceneColorAfterTonemapping &&
					Node.Location != EBlendableLocation::BL_ReplacingTonemapper)
					DURIN_WARN("Skipping unsupported post-process blendable location {}", uint32(Node.Location));
			const auto PrepareChain = [&](EBlendableLocation Location, FPostProcessMaterialChain& Chain) {
				for (const auto& Node : GetPostProcessMaterialChain(View, Location))
					if (auto Prepared = PrepareMaterial(CommandList, Resources, View, Scene, Node.Material))
						Chain.push_back(std::move(Prepared));
			};
			PrepareChain(EBlendableLocation::BL_SceneColorBeforeBloom, Draw.BeforeBloom);
			PrepareChain(EBlendableLocation::BL_SceneColorAfterTonemapping, Draw.AfterTonemapping);
			const auto Replacements = GetPostProcessMaterialChain(View, EBlendableLocation::BL_ReplacingTonemapper);
			if (!Replacements.empty())
				Draw.ReplacingTonemapper = PrepareMaterial(CommandList, Resources, View, Scene, Replacements.front().Material);
		}
		OutDraw = std::move(Draw);
		return true;
	}

	auto AddBloomPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPreparedPostProcess& Prepared, const FSceneView& View,
		FScreenPassTexture SceneColor) -> FRDGTextureSRVRef
	{
		using FParameters = FBloomFragmentShader::FParameters;
		constexpr uint32 MaxLevels = 5;
		const bool bQuarter = View.Settings.PostProcess.BloomResolution == EBloomResolution::Quarter;
		const uint32 LevelLimit = bQuarter ? MaxLevels - 1 : MaxLevels;
		const EBloomStage ExtractStage = bQuarter ? EBloomStage::ExtractQuarter : EBloomStage::Extract;
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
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
			Parameters->SceneColorSampler = Prepared.SceneColorSampler;
			const auto Target = FScreenPassRenderTarget::FromRect(Output, {0, 0, uint32(Extent.x), uint32(Extent.y)},
				ERHIRenderTargetLoadAction::Clear);
			Parameters->RenderTargets[0] = Target.GetRenderTargetBinding();
			const auto Input = IsBloomExtractStage(Stage) ? SceneColor.GetViewport()
				: FScreenPassTexture{Source->Texture, {0, 0}, Source->Texture->Desc.Extent}.GetViewport();
			const FBloomPassUniform Uniform{Input.GetUVRect(), Input.GetInvExtent(),
				Prepared.ExposureScale, static_cast<uint32>(Stage)};
			Parameters->BloomPass = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
			RendererPrivate::AddDrawScreenPass(Graph, Name, Prepared.Screen, Target.GetViewport(),
				Prepared.Bloom, Parameters);
			return Graph.CreateSRV(Output, ColorRange);
		};

		std::array<FIntPoint, MaxLevels> Extents;
		std::array<FRDGTextureSRVRef, MaxLevels> Levels{};
		FIntPoint Extent = SceneColor.ViewSize;
		auto Result = Graph.CreateSRV(SceneColor.Texture, ColorRange);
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

	auto AddDisplayPass(FRDGBuilder& Graph, FRHIEventNameView Name, FRHICommandListImmediate& Commands,
		const FPreparedPostProcess& Draw, const FScreenPassRenderTarget& Output, FRDGTextureRef SceneColor,
		FSceneViewRect BloomRect, FRDGTextureSRVRef Bloom) -> FRDGPassHandle
	{
		const auto Target = Output.GetViewport();
		const FScreenPassTextureViewport Source{SceneColor->Desc.Extent, Target.Rect};
		FPostProcessViewUniform Uniform;
		Uniform.InvRenderTargetSize = Source.GetInvExtent();
		Uniform.SourceRect = Source.GetUVRect();
		Uniform.DisplayReferred = {Draw.bDisplayReferred ? 1.f : 0.f, Draw.DisplayRange.x, Draw.DisplayRange.y, 0.f};
		Uniform.ExposureScale = Draw.ExposureScale;
		if (Bloom)
		{
			Uniform.BloomIntensity = 0.15f;
			Uniform.BloomRect = FScreenPassTextureViewport{Source.Extent, BloomRect}.GetUVRect();
		}
		auto* P = Graph.AllocParameters<FPostProcessInputParameters::FParameters>();
		P->SceneColor = Graph.CreateSRV(SceneColor, {ERHITextureAspect::Color, 0, 1, 0, 1});
		P->Bloom = Bloom ? Bloom : P->SceneColor;
		P->SceneColorSampler = Draw.SceneColorSampler;
		P->View = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		P->RenderTargets[0] = Output.GetRenderTargetBinding();
		return std::visit([&](const auto& State) {
			return RendererPrivate::AddDrawScreenPass(Graph, Name, Draw.Screen, Target, State, P);
		}, Draw.Display);
	}
} // namespace Durin::PostProcess

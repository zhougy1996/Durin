#include "Renderers/GroundTruthAmbientOcclusion.h"
#include "Math/DurinMath.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/AmbientOcclusionRendering.h"
#include "GBufferGraphOutput.h"
#include "Renderers/ScreenPass.h"
#include "Math/Operations.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RDG/RDGShaderParameters.h"

#include "DynamicRHI.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"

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
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(ShaderType, #ShaderType, ERDGAccessDomain::Graphics) \
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D") \
				RDG_SHADER_UNIFORM_BUFFER(View) \
				RDG_SHADER_TEXTURE_SRV(RawSelector, "Texture2D") \
				RENDER_TARGET_BINDING_SLOTS() \
			END_RDG_SHADER_PARAMETER_STRUCT()

		#define DURIN_GTAO_FILTER_PARAMETERS(ShaderType) \
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(ShaderType, #ShaderType, ERDGAccessDomain::Graphics) \
				RDG_SHADER_TEXTURE_SRV(FilterInputVisibility, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(FilterGBufferNormals, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(FilterGBufferSurface, "Texture2D") \
				RDG_SHADER_TEXTURE_SRV(FilterSceneDepth, "Texture2D") \
				RDG_SHADER_UNIFORM_BUFFER(Filter) \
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

	static bool PrepareAmbientOcclusion(EGroundTruthAmbientOcclusionQuality Quality)
	{
		const auto& Map = GetGlobalShaderMap();
		if (!Map.GetShader<FGTAOVertexShader>().GetRHIShader(false)) return false;
		const bool bFullReady = Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution
			|| (Map.GetShader<FGTAORawFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOFilterFragmentShader>().GetRHIShader(false));
		const bool bHalfReady = Quality == EGroundTruthAmbientOcclusionQuality::FullResolution
			|| (Map.GetShader<FGTAOSelectorFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOHalfRawFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOHalfFilterFragmentShader>().GetRHIShader(false)
				&& Map.GetShader<FGTAOResolveFragmentShader>().GetRHIShader(false));
		return bFullReady && bHalfReady;
	}

	namespace
	{
		constexpr FRHITextureSubresourceRange GTAOColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		constexpr FRHITextureSubresourceRange GTAODepthRange{ERHITextureAspect::Depth, 0, 1, 0, 1};
	}

	auto AddAmbientOcclusionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FAmbientOcclusionFeatureInputs& Inputs) -> FAmbientOcclusionGraphOutput
	{
		const auto& View = Inputs.View;
		const auto& Settings = View.Settings.AmbientOcclusion;
		if (!Settings.bEnabled || !PrepareAmbientOcclusion(Settings.Quality)) return {};
		const auto [Width, Height] = Inputs.Extent;
		const auto Quality = Settings.Quality;
		const bool bHalf = Quality == EGroundTruthAmbientOcclusionQuality::HalfResolution;
		const auto FullRect = View.ViewRect;
		const auto HalfRect = FScreenPassTextureViewport::DownsampleRect(FullRect, 2);
		const FScreenPassTextureViewport Full{{int32(Width), int32(Height)}, FullRect};
		const FScreenPassTextureViewport Half{{int32(GTAO::CalculateHalfExtent(Width)), int32(GTAO::CalculateHalfExtent(Height))}, HalfRect};
		const auto& Native = bHalf ? Half : Full;
		const auto DrawRect = Native.Rect;
		const uint32 NativeWidth = Native.Extent.x;
		const uint32 NativeHeight = Native.Extent.y;

		FRDGTextureSRVRef Normals = nullptr;
		FRDGTextureSRVRef Surface = nullptr;
		FRDGTextureSRVRef Depth = nullptr;
		if (Inputs.GBuffer.Textures && Inputs.GBuffer.Textures->Colors[1] && Inputs.GBuffer.Textures->Colors[2] && Inputs.GBuffer.Depth)
		{
			Normals = Graph.CreateSRV(Inputs.GBuffer.Textures->Colors[1], GTAOColorRange);
			Surface = Graph.CreateSRV(Inputs.GBuffer.Textures->Colors[2], GTAOColorRange);
			Depth = Graph.CreateSRV(Inputs.GBuffer.Depth, GTAODepthRange);
		}
		const auto DescribeTarget = [](const char* Name, uint32 TargetWidth, uint32 TargetHeight, float Clear) -> FRHITextureCreateDesc {
			return FRHITextureCreateDesc::Create2D(
				Name, TargetWidth, TargetHeight, EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
				.SetClearValue(FClearValueBinding(Clear, Clear, Clear, Clear));
		};
		const bool bHasGBuffer = Normals && Surface && Depth;
		const bool bGeometryReady = bHasGBuffer && Width && Height && FullRect.Width && FullRect.Height
			&& Inputs.Screen.VertexDeclaration && Inputs.Screen.Vertices && Inputs.Screen.Indices
			&& GDynamicRHI && GDynamicRHI->RHIIsTextureSupported(DescribeTarget("Scene.AmbientOcclusion.Raw", NativeWidth, NativeHeight, 1.f))
			&& (!bHalf || GDynamicRHI->RHIIsTextureSupported(DescribeTarget("Scene.AmbientOcclusion.Resolved", Width, Height, 1.f)));

		FRHIUniformBufferRange ViewBuffer, HorizontalBuffer, VerticalBuffer, ResolveBuffer;
		if (bGeometryReady)
		{
			FGTAOViewUniform Uniform;
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			const auto WorldToView = Math::TransposeToFloat(View.GetTranslatedWorldToView());
			Uniform.ProjectionRows = {Projection[0], Projection[1], Projection[2], Projection[3]};
			Uniform.WorldToViewRows = {WorldToView[0], WorldToView[1], WorldToView[2], WorldToView[3]};
			Uniform.Viewport = Full.GetPixelRect();
			Uniform.HalfViewport = Half.GetPixelRect();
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
		if (!bGeometryReady || !ViewBuffer.Buffer || !HorizontalBuffer.Buffer || !VerticalBuffer.Buffer
			|| (bHalf && !ResolveBuffer.Buffer)) return {};

		auto CreateTarget = [&](const char* Name, uint32 TargetWidth, uint32 TargetHeight, float Clear) {
			return Graph.CreateTexture({.Texture = DescribeTarget(Name, TargetWidth, TargetHeight, Clear)}, Name);
		};
		const auto Raw = CreateTarget("Scene.AmbientOcclusion.Raw", NativeWidth, NativeHeight, 1.f);
		const auto Scratch = CreateTarget("Scene.AmbientOcclusion.Scratch", NativeWidth, NativeHeight, 1.f);
		FRDGTextureRef Selector = nullptr;
		FRDGTextureRef Resolved = nullptr;
		FAmbientOcclusionGraphOutput Lighting;
		const auto RawView = Graph.CreateSRV(Raw, GTAOColorRange);
		// The vertical filter can overwrite the raw input after the horizontal pass.
		Lighting.Filtered = RawView;
		const auto ScratchView = Graph.CreateSRV(Scratch, GTAOColorRange);
		if (bHalf)
		{
			Selector = CreateTarget("Scene.AmbientOcclusion.Selector", NativeWidth, NativeHeight, 0.f);
			Resolved = CreateTarget("Scene.AmbientOcclusion.Resolved", Width, Height, 1.f);
			Lighting.Selector = Graph.CreateSRV(Selector, GTAOColorRange);
			Lighting.Resolved = Graph.CreateSRV(Resolved, GTAOColorRange);
		}

		auto AddStage = [&]<typename Shader>(std::string_view Name, const TShaderMapRef<Shader>& Pixel,
			typename Shader::FParameters* Parameters, FRDGTextureRef Output,
			FSceneViewRect Rect) {
			const auto Target = FScreenPassRenderTarget::FromRect(Output, Rect, ERHIRenderTargetLoadAction::Clear);
			Parameters->RenderTargets[0] = Target.GetRenderTargetBinding();
			RendererPrivate::AddDrawScreenPass(Graph, Name, Inputs.Screen, Target.GetViewport(), Vertex, Pixel, Parameters);
		};

		auto AddRaw = [&]<typename Shader>(std::string_view Name, EGTAOStage Stage, FRDGTextureRef Output) {
			auto Parameters = Graph.AllocParameters<typename Shader::FParameters>();
			Parameters->GBufferNormals = Normals;
			Parameters->GBufferSurface = Surface;
			Parameters->SceneDepth = Depth;
			Parameters->RawSelector = bHalf && Stage != EGTAOStage::Selector
				? Lighting.Selector : Surface;
			Parameters->View = ViewBuffer;
			return AddStage(Name, Map.GetShader<Shader>(), Parameters, Output,
				DrawRect);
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
			return AddStage(Name, Map.GetShader<Shader>(), Parameters, Output,
				Stage == EGTAOStage::Resolve ? FullRect : DrawRect);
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
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, ScratchView, Raw, VerticalBuffer);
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
				"Scene.AmbientOcclusion.FilterVertical", EGTAOStage::Vertical, ScratchView, Raw, VerticalBuffer);
		}

		return Lighting;
	}
} // namespace Durin

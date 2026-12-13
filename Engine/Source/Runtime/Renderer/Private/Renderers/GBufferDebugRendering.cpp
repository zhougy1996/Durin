#include "Renderers/SceneViewPreparation.h"
#include "Renderers/GBufferDebugRendering.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ScreenPass.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"

#include "RenderPipelineCreation.h"
#include "Resources/FullscreenGeometryResources.h"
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
		class FGBufferDebugVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FGBufferDebugVertexShader, FGlobalShader,
				"/Engine/GBufferDebug", EShaderFrequency::Vertex, "VertexMain");
		};

		class FGBufferDebugFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FGBufferDebugFragmentShader,
				"FGBufferDebugParameters", ERDGPassType::Graphics)
				RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(DebugColor, "Texture2D")
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Params)
				RENDER_TARGET_BINDING_SLOTS()
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FGBufferDebugFragmentShader, FGlobalShader,
				"/Engine/GBufferDebug", EShaderFrequency::Fragment,
				"DebugFragmentMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGBufferDebugVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGBufferDebugFragmentShader);
		const FGlobalShaderSetRegistration GGBufferDebugShaderSet(
			"Renderer", "GBufferDebug.Debug",
			EShaderRequestEligibility::GameAndEditor,
			{&FGBufferDebugVertexShader::StaticType(),
			 &FGBufferDebugFragmentShader::StaticType()});

		struct alignas(16) FGBufferDebugUniform
		{
			float ProjectionRows[16]{};
			float InverseProjection[16]{};
			float Mode = 0.0f;
			float ViewMinX = 0.0f;
			float ViewMinY = 0.0f;
			float PositionScale = 0.01f;
			FVector4f InvViewSize{};
		};
		static_assert(sizeof(FGBufferDebugUniform) == 160);

		auto CreateGBufferDebugUniform(FRHICommandListImmediate& Commands, const FSceneView& View,
			EGBufferDebugMode Mode, const FSceneViewRect& Rect, bool bHasGBuffer) -> FRHIUniformBufferRange
		{
			FMatrix InverseProjection;
			if (!Math::TryInverse(View.ProjectionMatrix, InverseProjection, 1.0e-12))
				return {};
			FGBufferDebugUniform Uniform;
			for (uint32 Row = 0; Row < 4; ++Row)
			{
				for (uint32 Col = 0; Col < 4; ++Col)
				{
					Uniform.ProjectionRows[Row * 4 + Col] =
						static_cast<float>(View.ProjectionMatrix[Col][Row]);
					Uniform.InverseProjection[Row * 4 + Col] =
						static_cast<float>(InverseProjection[Col][Row]);
				}
			}
			Uniform.Mode = static_cast<float>(Mode);
			Uniform.ViewMinX = float(Rect.X);
			Uniform.ViewMinY = float(Rect.Y);
			Uniform.InvViewSize = {1.f / Rect.Width, 1.f / Rect.Height, bHasGBuffer ? 1.f : 0.f, 0.f};
			return Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		}

		struct FGBufferDebugDraw
		{
			TShaderMapRef<FGBufferDebugVertexShader> VertexShader;
			TShaderMapRef<FGBufferDebugFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};
	} // namespace

	auto UsesBasePassDebugColor(EGBufferDebugMode Mode) -> bool
	{
		return Mode == EGBufferDebugMode::Emissive || Mode == EGBufferDebugMode::MaterialInputs;
	}

	static auto BuildGBufferDebugDraw(FRHICommandListImmediate& CommandList,
		FFullscreenGeometryResources& FullscreenGeometry) -> std::optional<FGBufferDebugDraw>
	{
		FGBufferDebugDraw Candidate;
		Candidate.VertexShader = GetGlobalShaderMap().GetShader<FGBufferDebugVertexShader>();
		Candidate.FragmentShader = GetGlobalShaderMap().GetShader<FGBufferDebugFragmentShader>();

		FullscreenGeometry.EnsureResources_RenderThread(CommandList);
		FRHIShader* VertexRHI =
			Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI =
			Candidate.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr)
		{
			return std::nullopt;
		}

		auto& Initializer = Candidate.PipelineInitializer;
		Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
		Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			EPixelFormat::RGBA16_FLOAT, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration =
			Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = FullscreenGeometry.GetRasterizerState_RenderThread();
		Initializer.PipelineLayout =
			Candidate.FragmentShader.GetPipelineLayout();
		return Candidate;
	}

	auto PrepareGBufferDebug_RenderThread(FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry, bool bPrecachePipeline) -> bool
	{
		const auto Draw = BuildGBufferDebugDraw(Commands, FullscreenGeometry);
		return Draw && (!bPrecachePipeline || FRenderPipelinePreparationBatch::PrecacheGraphicsPipeline(
			Draw->PipelineInitializer, "GBufferDebugPipeline"));
	}

	auto AddVisualizeGBufferPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FFullscreenGeometryResources& FullscreenGeometry, std::string_view Name,
		const FGBufferDebugPassInputs& Inputs) -> FRDGTextureRef
	{
		using FParameters = FGBufferDebugFragmentShader::FParameters;
		const auto [Width, Height] = Inputs.Extent;
		const auto& View = Inputs.View;
		const auto Mode = Inputs.Mode;
		const bool bHasGBuffer = Inputs.GBuffer != nullptr;
		const bool bUsesDepthOnly = Mode == EGBufferDebugMode::Depth || Mode == EGBufferDebugMode::ViewPosition
			|| Mode == EGBufferDebugMode::ReconstructionError;
		const bool bUnavailableChannel = (!bHasGBuffer && !bUsesDepthOnly) || !Inputs.DebugColor;
		if (!Inputs.Depth || !Width || !Height || Mode == EGBufferDebugMode::Disabled || Mode >= EGBufferDebugMode::Count)
			return nullptr;
		const auto Rect = View.ViewRect.Width && View.ViewRect.Height ? View.ViewRect : FSceneViewRect{0, 0, Width, Height};
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		std::optional<FGBufferDebugDraw> Draw;
		FRHIUniformBufferRange Uniform;
		if (!bUnavailableChannel)
		{
			Draw = BuildGBufferDebugDraw(Commands, FullscreenGeometry);
			if (!Draw) return nullptr;
			Uniform = CreateGBufferDebugUniform(Commands, View, Mode, Rect, bHasGBuffer);
			if (!Uniform.Buffer) return nullptr;
		}
		const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("GBufferDebugColor",
			Width, Height, EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GBufferDebug)}, Name);
		auto Parameters = Graph.AllocParameters<FParameters>();
		Parameters->RenderTargets[0] = {Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
		if (!bUnavailableChannel)
		{
			Parameters->Params = Uniform;
			const auto Seed = Graph.CreateSRV(Inputs.DebugColor, ColorRange);
			Parameters->DebugColor = Seed;
			Parameters->GBufferMaterial = bHasGBuffer ? Graph.CreateSRV(Inputs.GBuffer->Colors[0], ColorRange) : Seed;
			Parameters->GBufferNormals = bHasGBuffer ? Graph.CreateSRV(Inputs.GBuffer->Colors[1], ColorRange) : Seed;
			Parameters->GBufferSurface = bHasGBuffer ? Graph.CreateSRV(Inputs.GBuffer->Colors[2], ColorRange) : Seed;
			Parameters->SceneDepth = Graph.CreateSRV(Inputs.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
		}

		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = bUnavailableChannel
			? FClearValueBinding(1.f, 0.f, 1.f, 1.f)
			: FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		(void)Graph.AddRasterPass(Name, Parameters,
			[&FullscreenGeometry, Draw = std::move(Draw), Rect](FRHICommandListImmediate& PassCommands,
				const FParameters& P) {
				if (!Draw) return;
				RendererPrivate::DrawScreenPass(PassCommands, FullscreenGeometry, Rect, Draw->PipelineInitializer,
					[&] { SetShaderParameters(PassCommands, Draw->FragmentShader, P); }, "GBufferDebugPipeline");
			}, Raster);
		return Output;
	}
} // namespace Durin

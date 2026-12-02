#include "Renderers/SceneViewPreparation.h"
#include "Renderers/GBufferDebugRenderer.h"
#include "Renderers/ScreenPass.h"

#include "RenderPipelineCreation.h"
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
		class FGBufferDebugVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FGBufferDebugVertexShader, FGlobalShader,
				"/Engine/GBufferDebug", EShaderFrequency::Vertex, "VertexMain");
		};

		class FGBufferDebugFragmentShader final : public FGlobalShader
		{
		public:
			DURIN_BEGIN_SHADER_PARAMETERS(FGBufferDebugFragmentShader)
				DURIN_SHADER_PARAMETER_TEXTURE(GBufferMaterial);
				DURIN_SHADER_PARAMETER_TEXTURE(GBufferNormals);
				DURIN_SHADER_PARAMETER_TEXTURE(GBufferSurface);
				DURIN_SHADER_PARAMETER_TEXTURE(DebugColor);
				DURIN_SHADER_PARAMETER_TEXTURE(SceneDepth);
				DURIN_SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Params);
			DURIN_END_SHADER_PARAMETERS();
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
	} // namespace

	struct FGBufferDebugRenderer::FState
	{
		struct FPayload
		{
			TShaderMapRef<FGBufferDebugVertexShader> VertexShader;
			TShaderMapRef<FGBufferDebugFragmentShader> FragmentShader;
			FVertexDeclarationRHIRef PipelineVertexDeclaration;
			FGraphicsPipelineStateInitializer PipelineInitializer;
		};

		std::optional<FPayload> Slot;
	};

	FGBufferDebugRenderer::FGBufferDebugRenderer(
		FFullscreenGeometryResources& InFullscreenGeometry)
		: FullscreenGeometry(InFullscreenGeometry)
		, State(std::make_unique<FState>())
	{
	}

	FGBufferDebugRenderer::~FGBufferDebugRenderer() = default;

	auto FGBufferDebugRenderer::DescribeTarget(uint32 Width, uint32 Height)
		-> FRHITextureCreateDesc
	{
		return FRHITextureCreateDesc::Create2D(
			"GBufferDebugColor", Width, Height, EPixelFormat::RGBA16_FLOAT)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
			.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f));
	}

	auto FGBufferDebugRenderer::EnsureResources_RenderThread(FRHICommandListImmediate& CommandList, bool bPrecachePipeline) -> bool
	{
		using FPayload = FState::FPayload;
		State->Slot.reset();
		FPayload Candidate;
		Candidate.VertexShader = GetGlobalShaderMap().GetShader<FGBufferDebugVertexShader>();
		Candidate.FragmentShader = GetGlobalShaderMap().GetShader<FGBufferDebugFragmentShader>();

		if (!FullscreenGeometry.EnsureResources_RenderThread(CommandList))
		{
			return false;
		}
		FRHIShader* VertexRHI =
			Candidate.VertexShader.GetRHIShader(false);
		FRHIShader* FragmentRHI =
			Candidate.FragmentShader.GetRHIShader(false);
		if (VertexRHI == nullptr || FragmentRHI == nullptr)
		{
			return false;
		}

		auto& Initializer = Candidate.PipelineInitializer;
		Initializer.RenderTargetLayout =
			RenderTargetLayouts::MakeGBufferDebugOutput();
		Initializer.BoundShaders.VertexShader = VertexRHI;
		Initializer.BoundShaders.FragmentShader = FragmentRHI;
		Initializer.VertexDeclaration =
			Candidate.PipelineVertexDeclaration = FullscreenGeometry.GetVertexDeclaration_RenderThread();
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout =
			Candidate.FragmentShader.GetPipelineLayout();
		const auto& Payload = State->Slot.emplace(std::move(Candidate));
		if (!bPrecachePipeline) return true;
		auto Pipeline = PipelineStateCache::PrecacheGraphicsPipelineState(Payload.PipelineInitializer, "GBufferDebugPipeline");
		if (!Pipeline) return false;
		FRenderPipelinePreparationBatch::Add(Pipeline);
		const auto Status = Pipeline->GetState();
		return Status != ERHIPipelineState::Failed && Status != ERHIPipelineState::Canceled;
	}

	auto FGBufferDebugRenderer::Render_RenderThread(
		FRHICommandListImmediate& CommandList,
		FRHITexture* Material,
		FRHITexture* Normals,
		FRHITexture* Surface,
		FRHITexture* DebugColor,
		FRHITexture* Depth,
		FRHITexture* Output,
		const FSceneView& View,
		EGBufferDebugMode Mode,
		uint32 Width,
		uint32 Height) -> bool
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		if (Depth == nullptr || Output == nullptr
			|| Width == 0 || Height == 0
			|| Mode == EGBufferDebugMode::Disabled
			|| Mode >= EGBufferDebugMode::Count)
		{
			return false;
		}

		const bool bHasGBuffer = Material && Normals && Surface;
		const bool bUsesDepthOnly = Mode == EGBufferDebugMode::Depth || Mode == EGBufferDebugMode::ViewPosition
			|| Mode == EGBufferDebugMode::ReconstructionError;
		if ((!bHasGBuffer && !bUsesDepthOnly) || !DebugColor)
		{
			// The debug texture is private to this view. Magenta marks an unavailable channel.
			FRHIRenderPassInfo Clear{};
			Clear.RenderTargetLayout = RenderTargetLayouts::MakeGBufferDebugOutput();
			Clear.ColorRenderTargets[0] = Output;
			Clear.ColorClearValues[0] = FClearValueBinding(1.f, 0.f, 1.f, 1.f);
			CommandList.BeginRenderPass(Clear, "UnavailableGBufferChannel");
			CommandList.EndRenderPass();
			return true;
		}

		EnsureResources_RenderThread(CommandList);
		const auto& Payload = State->Slot;
		if (!Payload
			|| FullscreenGeometry.GetVertexBuffer_RenderThread() == nullptr
			|| FullscreenGeometry.GetIndexBuffer_RenderThread() == nullptr)
		{
			return false;
		}

		FMatrix InverseProjection;
		if (!Math::TryInverse(View.ProjectionMatrix, InverseProjection, 1.0e-12))
			return false;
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
		const auto Rect = View.ViewRect.Width && View.ViewRect.Height ? View.ViewRect : FSceneViewRect{0, 0, Width, Height};

		FRHIRenderPassInfo PassInfo{};
		PassInfo.RenderTargetLayout =
			RenderTargetLayouts::MakeGBufferDebugOutput();
		PassInfo.ColorRenderTargets[0] = Output;
		PassInfo.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		CommandList.BeginRenderPass(PassInfo, "GBufferDebugRenderPass");
		RendererPrivate::DrawScreenPass(CommandList, FullscreenGeometry, Rect, Rect, Payload->PipelineInitializer,
			[&](const FSceneViewRect& InputRect) {
				Uniform.ViewMinX = float(InputRect.X);
				Uniform.ViewMinY = float(InputRect.Y);
				Uniform.InvViewSize = {1.f / InputRect.Width, 1.f / InputRect.Height, bHasGBuffer ? 1.f : 0.f, 0.f};
				const FRHIUniformBufferRange UniformBuffer =
					CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
				FGBufferDebugFragmentShader::FParameters Parameters;
				Parameters.GBufferMaterial = Material ? Material : DebugColor;
				Parameters.GBufferNormals = Normals ? Normals : DebugColor;
				Parameters.GBufferSurface = Surface ? Surface : DebugColor;
				Parameters.DebugColor = DebugColor;
				Parameters.SceneDepth = Depth;
				Parameters.Params = UniformBuffer;
				SetShaderParameters(CommandList, Payload->FragmentShader, Parameters);
			}, "GBufferDebugPipeline");
		CommandList.EndRenderPass();

		return true;
	}

	auto FGBufferDebugRenderer::ReleaseResources_RenderThread() -> void
	{
		State->Slot.reset();
	}
} // namespace Durin

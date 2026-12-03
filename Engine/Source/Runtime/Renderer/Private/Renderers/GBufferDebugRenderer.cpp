#include "Renderers/SceneViewPreparation.h"
#include "Renderers/GBufferDebugRenderer.h"
#include "Renderers/ScreenPass.h"
#include "Renderers/SceneRenderResults.h"
#include "RDG/RDG.h"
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
			DURIN_BEGIN_RDG_SHADER_PARAMETER_STRUCT(FGBufferDebugFragmentShader,
				"FGBufferDebugParameters", ERDGPassType::Graphics)
				DURIN_RDG_SHADER_OPTIONAL_VALUE_READ(GBufferReady, FGBufferPassResult)
				DURIN_RDG_SHADER_OPTIONAL_VALUE_READ(SceneReady, FSceneColorPassResult)
				DURIN_RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D")
				DURIN_RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D")
				DURIN_RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D")
				DURIN_RDG_SHADER_TEXTURE_SRV(DebugColor, "Texture2D")
				DURIN_RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				DURIN_RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Params)
				DURIN_RDG_SHADER_COLOR_ATTACHMENT_BINDING(Output)
				DURIN_RDG_SHADER_VALUE_WRITE(Completion, FGBufferPassResult)
			DURIN_END_RDG_SHADER_PARAMETER_STRUCT()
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
		Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
		Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			EPixelFormat::RGBA16_FLOAT, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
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

	auto FGBufferDebugRenderer::AddPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		std::string_view Name, const FGBufferDebugPassInputs& Inputs) -> TRDGValueHandle<FGBufferPassResult>
	{
		using FParameters = FGBufferDebugFragmentShader::FParameters;
		const auto Completion = Graph.CreateValue<FGBufferPassResult>(std::format("{}.Result", Name), "gbuffer-result");
		auto Parameters = Graph.AllocParameters<FParameters>();
		Parameters->Completion = {Completion};
		if (Inputs.GBufferReady) Parameters->GBufferReady = TRDGValueRead<FGBufferPassResult>{*Inputs.GBufferReady};
		if (Inputs.SceneReady) Parameters->SceneReady = TRDGValueRead<FSceneColorPassResult>{*Inputs.SceneReady};

		const auto [Width, Height] = Inputs.Extent;
		const auto& View = Inputs.View;
		const auto Mode = Inputs.Mode;
		const bool bHasGBuffer = Inputs.GBuffer != nullptr;
		const bool bUsesDepthOnly = Mode == EGBufferDebugMode::Depth || Mode == EGBufferDebugMode::ViewPosition
			|| Mode == EGBufferDebugMode::ReconstructionError;
		const bool bUnavailableChannel = (!bHasGBuffer && !bUsesDepthOnly) || !Inputs.DebugColor;
		const bool bCanRender = Inputs.Depth.IsValid() && Width != 0 && Height != 0
			&& Mode != EGBufferDebugMode::Disabled && Mode < EGBufferDebugMode::Count;
		const auto Rect = View.ViewRect.Width && View.ViewRect.Height ? View.ViewRect : FSceneViewRect{0, 0, Width, Height};
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		Parameters->Output = {Inputs.Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
		if (bCanRender && !bUnavailableChannel)
		{
			const auto Seed = Graph.CreateSRV(*Inputs.DebugColor, ColorRange);
			Parameters->DebugColor = Seed;
			Parameters->GBufferMaterial = bHasGBuffer ? Graph.CreateSRV(Inputs.GBuffer->Colors[0], ColorRange) : Seed;
			Parameters->GBufferNormals = bHasGBuffer ? Graph.CreateSRV(Inputs.GBuffer->Colors[1], ColorRange) : Seed;
			Parameters->GBufferSurface = bHasGBuffer ? Graph.CreateSRV(Inputs.GBuffer->Colors[2], ColorRange) : Seed;
			Parameters->SceneDepth = Graph.CreateSRV(Inputs.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
			if (EnsureResources_RenderThread(Commands) && FullscreenGeometry.GetVertexBuffer_RenderThread()
				&& FullscreenGeometry.GetIndexBuffer_RenderThread())
				Parameters->Params = CreateGBufferDebugUniform(Commands, View, Mode, Rect, bHasGBuffer);
		}

		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = bUnavailableChannel
			? FClearValueBinding(1.f, 0.f, 1.f, 1.f)
			: FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		(void)Graph.AddRasterPass(Name, std::move(Parameters),
			[this, bCanRender, bUnavailableChannel, Rect](FRHICommandListImmediate& PassCommands,
				const FParameters& P, const FRDGParameterResolver& R) {
				auto& Result = R.WriteValue(P.Completion);
				Result.Status = EScenePassStatus::Failed;
				const auto* GBufferReady = R.ReadValue(P.GBufferReady);
				const auto* SceneReady = R.ReadValue(P.SceneReady);
				if (!bCanRender || (GBufferReady && !GBufferReady->IsComplete())
					|| (SceneReady && !SceneReady->IsSuccess()))
					return;
				if (!bUnavailableChannel)
				{
					if (!P.Params.Buffer || !State->Slot) return;
					const auto& Draw = *State->Slot;
					RendererPrivate::DrawScreenPass(PassCommands, FullscreenGeometry, Rect, Rect, Draw.PipelineInitializer,
						[&](const FSceneViewRect&) { SetShaderParameters(PassCommands, Draw.FragmentShader, P, R); },
						"GBufferDebugPipeline");
				}
				Result.Status = EScenePassStatus::Complete;
			}, Raster);
		return Completion;
	}

	auto FGBufferDebugRenderer::ReleaseResources_RenderThread() -> void
	{
		State->Slot.reset();
	}
} // namespace Durin

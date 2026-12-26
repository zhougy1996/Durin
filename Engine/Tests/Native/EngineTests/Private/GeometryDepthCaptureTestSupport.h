#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

#include "Shader/ShaderMapPreparation.h"

#include "Shader/GlobalShader.h"
#include "Resources/RenderTargetLayouts.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"

namespace Durin::Tests
{
	class FDepthCaptureVertexShader final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FDepthCaptureVertexShader, FGlobalShader,
			"/GeometryQualification/Depth", EShaderFrequency::Vertex, "VertexMain");
	};
	class FDepthCaptureFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FDepthCaptureFragmentShader)
			SHADER_PARAMETER_TEXTURE(SceneDepth);
		END_SHADER_PARAMETERS();
		DURIN_DECLARE_GLOBAL_SHADER(FDepthCaptureFragmentShader, FGlobalShader,
			"/GeometryQualification/Depth", EShaderFrequency::Fragment, "FragmentMain");
	};
	inline constexpr std::string_view DepthCaptureSource = R"SLANG(
Texture2D<float> SceneDepth;
[shader("vertex")]
float4 VertexMain(uint id : SV_VertexID) : SV_Position {
 float2 p = float2((id << 1) & 2, id & 2);
 return float4(p * 2.0 - 1.0, 0, 1);
}
[shader("fragment")]
float FragmentMain(float4 p : SV_Position) : SV_Target0 {
 return SceneDepth.Load(int3(int2(p.xy), 0));
}
)SLANG";
	// CPU outputs belong to the test environment; render readback only consumes them.
	inline FShaderCompilerOutput GeometryDepthCaptureOutput;
	inline auto PrepareGeometryDepthCaptureShadersSync() -> FShaderCompletion
	{
		const std::array<const FShaderType*, 2> Types{&FDepthCaptureVertexShader::StaticType(), &FDepthCaptureFragmentShader::StaticType()};
		FShaderMapBase Map;
		if (auto Result = InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)); !Result) return Result;
		GeometryDepthCaptureOutput = {.Status = EShaderBuildStatus::Ok};
		for (const auto* Type : Types)
			GeometryDepthCaptureOutput.CompiledShaders.push_back(Map.GetCode()->GetCompiledShader(Map.GetShader(Type)->GetResourceIndex()));
		return {};
	}
	inline auto DrawGeometryDepth(FRHICommandListImmediate& CommandList, FRHITexture* Source) -> FTextureRHIRef
	{
		check(Source->GetDimension() == ETextureDimension::Texture2D);
		FShaderMapBase Map;
		const std::array<const FShaderType*, 2> Types{&FDepthCaptureVertexShader::StaticType(), &FDepthCaptureFragmentShader::StaticType()};
		FShaderCompletion Error;
		check((Error = Map.Initialize(Types, GeometryDepthCaptureOutput)));
		const auto FloatTexture = GDynamicRHI->RHICreateTexture(CommandList,
			FRHITextureCreateDesc::Create2D("GeometryDepthReadback", Source->GetSizeX(), Source->GetSizeY(), EPixelFormat::R32_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout = RenderTargetLayouts::MakeScenePostProcessOutput(EPixelFormat::RGBA16_FLOAT);
		Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::R32_FLOAT;
		Initializer.BoundShaders.VertexShader = Map.GetShader(Types[0])->GetOrCreateRHIShader();
		Initializer.BoundShaders.FragmentShader = Map.GetShader(Types[1])->GetOrCreateRHIShader();
		const auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
		Initializer.VertexDeclaration = Declaration;
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.PipelineLayout = Map.GetMergedPipelineLayout();
		const auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState("GeometryDepthCapture", Initializer);
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout = Initializer.RenderTargetLayout;
		Pass.ColorRenderTargets[0] = FloatTexture;
		CommandList.Transition({Pass.ColorRenderTargets[0],
			ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		CommandList.BeginRenderPass(Pass, "GeometryDepthCapture");
		CommandList.SetGraphicsPipelineState(*Pipeline);
		CommandList.SetViewport(0, 0, 0, Source->GetSizeX(), Source->GetSizeY(), 1);
		CommandList.SetScissor(0, 0, Source->GetSizeX(), Source->GetSizeY());
		{
			TShaderRef<FDepthCaptureFragmentShader> Fragment(static_cast<FDepthCaptureFragmentShader*>(Map.GetShader(Types[1])), &Map);
			FDepthCaptureFragmentShader::FParameters Parameters;
			Parameters.SceneDepth = Source;
			SetShaderParameters(CommandList, Fragment, Parameters);
		}
		CommandList.Draw(FRHIDrawArguments{.VertexCount = 3});
		CommandList.EndRenderPass();
		return FloatTexture;
	}

	inline auto ReadGeometryTexture(FRHICommandListImmediate& CommandList, FRHITexture* Source, FByteBuffer& Pixels, bool bDepth = false) -> void
	{
		if (bDepth)
		{
			const auto FloatTexture = DrawGeometryDepth(CommandList, Source);
			check(GDynamicRHI->RHIReadTexture2D(CommandList, FloatTexture, 0, 0, Pixels));
			return;
		}

		const auto Desc = FRHITextureCreateDesc::Create2D("GeometryReadback", Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat())
			.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource);
		const auto Readback = GDynamicRHI->RHICreateTexture(CommandList, Desc);
		const FRHITextureSubresourceRange Whole{bDepth ? ERHITextureAspect::Depth : ERHITextureAspect::Color, 0, 1, 0, 1};
		CommandList.Transition(std::array{
			FRHITransitionInfo{Source, Whole, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
			FRHITransitionInfo{Readback, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
		FRHITextureCopyRegion Region;
		Region.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1};
		CommandList.CopyTexture(Source, Readback, std::array{Region});
		CommandList.Transition(std::array{
			FRHITransitionInfo{Source, Whole, ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead},
			FRHITransitionInfo{Readback, Whole, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
		check(GDynamicRHI->RHIReadTexture2D(CommandList, Readback, 0, 0, Pixels));
	}

	BEGIN_RDG_PARAMETERS(FDepthReadbackParameters)
		RDG_PARAMETER_FIELD(Depth, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FDepthReadbackParameters)

	template<class TOutput>
	inline auto AddDepthReadbackPass(FRDGBuilder& Graph, FRDGTextureRef Depth, TOutput& Pixels) -> void
	{
		auto Parameters = Graph.AllocParameters<FDepthReadbackParameters>();
		Parameters->Depth = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Test.ReadDepth"), ERDGPassType::Graphics, Parameters,
			[&Pixels](FRHICommandListImmediate& Commands, const FDepthReadbackParameters& Reads) {
				if constexpr (std::is_same_v<TOutput, FByteBuffer>)
					ReadGeometryTexture(Commands, Reads.Depth.Texture->GetRHI(), Pixels, true);
				else
					Pixels = Commands.EnqueueTextureReadback(DrawGeometryDepth(Commands, Reads.Depth.Texture->GetRHI()));
			});
		Graph.MarkPassRoot(Pass, "Depth readback");
	}
}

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
	class FShadowCaptureFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_SHADER_PARAMETERS(FShadowCaptureFragmentShader)
			SHADER_PARAMETER_TEXTURE_VIEW(ShadowDepth);
		END_SHADER_PARAMETERS();
		DURIN_DECLARE_GLOBAL_SHADER(FShadowCaptureFragmentShader, FGlobalShader,
			"/GeometryQualification/Depth", EShaderFrequency::Fragment, "ShadowMain");
	};
	inline constexpr std::string_view DepthCaptureSource = R"SLANG(
Texture2D<float> SceneDepth;
Texture2DArray<float> ShadowDepth;
[shader("vertex")]
float4 VertexMain(uint id : SV_VertexID) : SV_Position {
 float2 p = float2((id << 1) & 2, id & 2);
 return float4(p * 2.0 - 1.0, 0, 1);
}
[shader("fragment")]
float FragmentMain(float4 p : SV_Position) : SV_Target0 {
 return SceneDepth.Load(int3(int2(p.xy), 0));
}
[shader("fragment")]
float ShadowMain(float4 p : SV_Position) : SV_Target0 {
 return ShadowDepth.Load(int4(int2(p.xy), 0, 0));
}
)SLANG";
	// CPU outputs belong to the test environment; render readback only consumes them.
	inline std::array<FShaderCompilerOutput, 2> GeometryDepthCaptureOutputs;
	inline auto PrepareGeometryDepthCaptureShadersSync() -> FShaderCompletion
	{
		for (size_t Index = 0; Index < GeometryDepthCaptureOutputs.size(); ++Index)
		{
			const std::array<const FShaderType*, 2> Types{&FDepthCaptureVertexShader::StaticType(), Index
				? static_cast<const FShaderType*>(&FShadowCaptureFragmentShader::StaticType()) : &FDepthCaptureFragmentShader::StaticType()};
			FShaderMapBase Map;
			if (auto Result = InitializeShaderMapFromTypesSync(Map, Types, {}); !Result) return Result;
			auto& Output = GeometryDepthCaptureOutputs[Index];
			Output = {.Status = EShaderBuildStatus::Ok};
			for (const auto* Type : Types) Output.CompiledShaders.push_back(Map.GetCode()->GetCompiledShader(*Map.FindShaderIndex(Type)));
		}
		return {};
	}
	inline auto ReadGeometryTexture(FRHICommandListImmediate& CommandList, FRHITexture* Source, FByteBuffer& Pixels, bool bDepth = false, uint32 ArrayLayer = 0) -> void
	{
		if (bDepth)
		{
			FShaderMapBase Map;
			const std::array<const FShaderType*, 2> Types{&FDepthCaptureVertexShader::StaticType(), Source->GetArraySize() > 1 ? static_cast<const FShaderType*>(&FShadowCaptureFragmentShader::StaticType()) : &FDepthCaptureFragmentShader::StaticType()};
			FShaderCompletion Error;
			check((Error = Map.Initialize(Types, GeometryDepthCaptureOutputs[Source->GetArraySize() > 1])));
			const auto FloatTexture = GDynamicRHI->RHICreateTexture(CommandList,
				FRHITextureCreateDesc::Create2D("GeometryDepthReadback", Source->GetSizeX(), Source->GetSizeY(), EPixelFormat::R32_FLOAT)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
			FGraphicsPipelineStateInitializer Initializer;
			Initializer.RenderTargetLayout = RenderTargetLayouts::MakeGBufferDebugOutput();
			Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::R32_FLOAT;
			Initializer.BoundShaders.VertexShader = Map.GetOrCreateShaderRHI(Types[0]);
			Initializer.BoundShaders.FragmentShader = Map.GetOrCreateShaderRHI(Types[1]);
			const auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			Initializer.VertexDeclaration = Declaration;
			Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
			Initializer.PipelineLayout = Map.GetMergedPipelineLayout();
			const auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState("GeometryDepthCapture", Initializer);
			FTextureViewRHIRef ShadowView;
			if (Source->GetArraySize() > 1)
			{
				auto ViewDesc = MakeDefaultTextureViewDesc(*Source, ERHITextureViewUsage::Sampled);
				ViewDesc.Range.FirstArrayLayer = ArrayLayer;
				ViewDesc.Range.NumArrayLayers = 1;
				ShadowView = GDynamicRHI->RHICreateTextureView(Source, ViewDesc);
				check(ShadowView);
			}
			FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout = Initializer.RenderTargetLayout;
			Pass.ColorRenderTargets[0] = FloatTexture;
			CommandList.BeginRenderPass(Pass, "GeometryDepthCapture");
			CommandList.SetGraphicsPipelineState(*Pipeline);
			CommandList.SetViewport(0, 0, 0, Source->GetSizeX(), Source->GetSizeY(), 1);
			CommandList.SetScissor(0, 0, Source->GetSizeX(), Source->GetSizeY());
			if (Source->GetArraySize() > 1)
			{
				TShaderRef<FShadowCaptureFragmentShader> Fragment(static_cast<FShadowCaptureFragmentShader*>(Map.GetShader(Types[1])), &Map);
				FShadowCaptureFragmentShader::FParameters Parameters;
				Parameters.ShadowDepth = ShadowView.GetReference();
				SetShaderParameters(CommandList, Fragment, Parameters);
			}
			else
			{
				TShaderRef<FDepthCaptureFragmentShader> Fragment(static_cast<FDepthCaptureFragmentShader*>(Map.GetShader(Types[1])), &Map);
				FDepthCaptureFragmentShader::FParameters Parameters;
				Parameters.SceneDepth = Source;
				SetShaderParameters(CommandList, Fragment, Parameters);
			}
			CommandList.Draw(FRHIDrawArguments{.VertexCount = 3});
			CommandList.EndRenderPass();
			check(GDynamicRHI->RHIReadTexture2D(CommandList, FloatTexture, 0, 0, Pixels));
			return;
		}

		const auto Desc = FRHITextureCreateDesc::Create2D("GeometryReadback", Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat())
			.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource);
		const auto Readback = GDynamicRHI->RHICreateTexture(CommandList, Desc);
		const FRHITextureSubresourceRange Whole{bDepth ? ERHITextureAspect::Depth : ERHITextureAspect::Color, 0, 1, 0, 1};
		CommandList.TransitionTextures(std::array{
			FRHITextureTransition{Source, Whole, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
			FRHITextureTransition{Readback, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
		FRHITextureCopyRegion Region;
		Region.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1};
		CommandList.CopyTexture(Source, Readback, std::array{Region});
		CommandList.TransitionTextures(std::array{
			FRHITextureTransition{Source, Whole, ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead},
			FRHITextureTransition{Readback, Whole, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
		check(GDynamicRHI->RHIReadTexture2D(CommandList, Readback, 0, 0, Pixels));
	}

	BEGIN_RDG_PARAMETERS(FDepthReadbackParameters)
		RDG_PARAMETER_FIELD(Depth, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FDepthReadbackParameters)

	inline auto AddDepthReadbackPass(FRDGBuilder& Graph, FRDGTextureRef Depth, FByteBuffer& Pixels, uint32 ArrayLayer = 0) -> void
	{
		auto Parameters = Graph.AllocParameters<FDepthReadbackParameters>();
		Parameters->Depth = {Depth, {ERHITextureAspect::Depth, 0, 1, ArrayLayer, 1}};
		const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Test.ReadDepth"), ERDGPassType::Graphics, Parameters,
			[&Pixels](FRHICommandListImmediate& Commands, const FDepthReadbackParameters& Reads) {
				ReadGeometryTexture(Commands, Reads.Depth.Texture->GetRHI(), Pixels, true, Reads.Depth.Range.FirstArrayLayer);
			});
		Graph.MarkPassRoot(Pass, "Depth readback");
	}
}

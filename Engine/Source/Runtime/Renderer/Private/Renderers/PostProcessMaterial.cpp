#include "Renderers/PostProcessMaterial.h"
#include "Renderers/PostProcessMaterialInputs.h"
#include "Renderers/MaterialSceneTextures.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/ScreenPass.h"
#include "Materials/MaterialShaderMap.h"
#include "RDG/RDGParameterStruct.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "SceneView.h"

namespace Durin
{
	namespace
	{
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};

		BEGIN_RDG_PARAMETERS(FMaterialCopyParameters)
			RDG_PARAMETER_FIELD(Source, (TRDGTextureAccess<ERHIAccess::TransferRead>))
			RDG_PARAMETER_FIELD(Destination, (TRDGTextureAccess<ERHIAccess::TransferWrite>))
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FMaterialCopyParameters)

		auto ValidRect(const FScreenPassTexture& Input, const FRHITextureDesc& Desc) -> bool
		{
			return Desc.Dimension == ETextureDimension::Texture2D && Desc.ArraySize == 1 && Desc.NumSamples == 1
				&& Input.GetViewport().IsValid();
		}
	}

	auto FPostProcessMaterialInputs::Validate(FRDGBuilder& Graph) const -> bool
	{
		const auto Color = GetSceneColorOutput();
		if (!Color.Texture) return false;
		const auto Source = Graph.GetTextureDesc(Color.Texture);
		if (!Source || !ValidRect(Color, *Source) || (Source->Format != EPixelFormat::RGBA16_FLOAT
				&& !(Context == EPostProcessMaterialInputContext::AfterTonemap && Source->Format == EPixelFormat::RGBA32_FLOAT))
			|| !(Source->Flags & ETextureCreateFlags::ShaderResource)) return false;
		if (SceneTextures.PostProcessInput2 && Context == EPostProcessMaterialInputContext::Scene) return false;
		if (SceneTextures.PostProcessInput3 && Context != EPostProcessMaterialInputContext::AfterTonemap) return false;
		if (!OverrideOutput.Texture)
			return OutputFormat == EPixelFormat::Unknown || OutputFormat == EPixelFormat::RGBA16_FLOAT
				|| OutputFormat == EPixelFormat::RGBA32_FLOAT;
		if (OverrideOutput.Mip || OverrideOutput.Slice || OutputFormat != EPixelFormat::Unknown || OverrideOutput.ViewMin != Color.ViewMin
			|| OverrideOutput.ViewSize != Color.ViewSize) return false;
		const auto Target = Graph.GetTextureDesc(OverrideOutput.Texture);
		if (!Target || !ValidRect(OverrideOutput, *Target) || !(Target->Flags & ETextureCreateFlags::RenderTargetable)
			|| Target->Format != Source->Format) return false;
		if (OverrideOutput.LoadAction != ERHIRenderTargetLoadAction::Load &&
			(OverrideOutput.ViewMin != FIntPoint(0) || Target->Extent.x != Color.ViewSize.x || Target->Extent.y != Color.ViewSize.y))
			return false;
		return Color.Texture != OverrideOutput.Texture;
	}

	auto FPostProcessMaterialInputs::ReturnUntouchedSceneColorForPostProcessing(FRDGBuilder& Graph) const -> FScreenPassTexture
	{
		const auto Color = GetSceneColorOutput();
		if (!OverrideOutput.Texture) return Color;
		if (!Validate(Graph) || !(Color.Texture->Desc.Flags & ETextureCreateFlags::SourceCopy)
			|| !(OverrideOutput.Texture->Desc.Flags & ETextureCreateFlags::DestinationCopy)) return {};
		auto Copy = Graph.AllocParameters<FMaterialCopyParameters>();
		Copy->Source = {Color.Texture, ColorRange};
		Copy->Destination = {OverrideOutput.Texture, ColorRange, OverrideOutput.LoadAction != ERHIRenderTargetLoadAction::Load};
		Graph.AddPass(RDG_EVENT_NAME("Scene.PostProcessMaterial.Copy"), Copy, ERDGPassFlags::Copy,
			[Color](FRHICommandListImmediate& Cmd, const FMaterialCopyParameters& P) {
				FRHITextureCopyRegion Region;
				Region.SourceOffset = Region.DestinationOffset = {Color.ViewMin.x, Color.ViewMin.y, 0};
				Region.Extent = {uint32(Color.ViewSize.x), uint32(Color.ViewSize.y), 1};
				Cmd.CopyTexture(P.Source.Texture->GetRHI(), P.Destination.Texture->GetRHI(), std::array{Region});
			});
		return OverrideOutput;
	}

	auto GetPostProcessMaterialChain(const FSceneView& View, EBlendableLocation Location)
		-> std::vector<FPostProcessMaterialPass>
	{
		std::vector<FPostProcessMaterialPass> Nodes;
		for (const auto& Node : View.GetPostProcessMaterials())
			if (Node.Location == Location && Node.Material) Nodes.push_back(Node);
		std::ranges::stable_sort(Nodes, {}, &FPostProcessMaterialPass::Priority);
		return Nodes;
	}

	auto TryCreatePostProcessIntermediate(FRDGBuilder& Graph, const char* Name,
		FIntPoint Extent, EPixelFormat Format) -> FRDGTextureRef
	{
		const auto Desc = FRHITextureCreateDesc::Create2D(Name, Extent.x, Extent.y, Format)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		if (!GDynamicRHI || !GDynamicRHI->RHIIsTextureSupported(Desc)) return {};
		return Graph.CreateTexture({.Texture = Desc}, Name);
	}

	auto AddPostProcessMaterialChain(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const RendererPrivate::FScreenPassViewInfo& Screen, const FSceneView& View, FPostProcessMaterialInputs Inputs,
		const FPostProcessMaterialChain& Chain) -> FScreenPassTexture
	{
		if (!Inputs.Validate(Graph)) return {};
		const auto Override = Inputs.OverrideOutput;
		for (size_t Index = 0; Index < Chain.size(); ++Index)
		{
			Inputs.OverrideOutput = Index + 1 == Chain.size() ? Override : FScreenPassRenderTarget{};
			auto Result = AddPostProcessMaterialPass(Graph, Commands, Screen, View, Inputs, Chain[Index]);
			if (!Result)
			{
				DURIN_WARN("Post-process material {} skipped: {}", Index, Result.error());
				continue;
			}
			if (Index + 1 == Chain.size()) return *Result;
			Inputs.SetInput(EPostProcessMaterialInput::SceneColor, *Result);
		}
		Inputs.OverrideOutput = Override;
		return Inputs.ReturnUntouchedSceneColorForPostProcessing(Graph);
	}

	auto AddPostProcessMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const RendererPrivate::FScreenPassViewInfo& Screen, const FSceneView& View, const FPostProcessMaterialInputs& Inputs,
		std::shared_ptr<const FPreparedPostProcessMaterial> Material) -> std::expected<FScreenPassTexture, std::string>
	{
		if (!Screen || !Material || !Material->PassBindings || !Material->ShaderMap || !Material->Fragment || !Material->Vertex)
			return std::unexpected("Missing prepared post-process material");
		const auto Color = Inputs.GetSceneColorOutput();
		if (!Inputs.Validate(Graph) || Color.ViewMin != FIntPoint(View.ViewRect.X, View.ViewRect.Y)
			|| Color.ViewSize != FIntPoint(View.ViewRect.Width, View.ViewRect.Height))
			return std::unexpected("Invalid post-process input or output rectangle");
		using FParameters = FPostProcessMaterialParameters::FParameters;
		auto* Effect = Graph.AllocParameters<FParameters>();
		Effect->MaterialView = Material->View;
		if (!TryFillMaterialSceneTextureParameters(Graph, Commands, *Material->PassBindings,
			Inputs.SceneTextures, Inputs.OverrideOutput.Texture, *Effect))
			return std::unexpected("Unavailable or conflicting post-process scene texture");

		auto Output = Inputs.OverrideOutput;
		if (!Output.Texture)
		{
			const auto Extent = Color.Texture->Desc.Extent;
			const auto Format = Inputs.OutputFormat == EPixelFormat::Unknown ? EPixelFormat::RGBA16_FLOAT : Inputs.OutputFormat;
			Output.Texture = TryCreatePostProcessIntermediate(Graph, "Material.PostProcessOutput", Extent, Format);
			if (!Output.Texture) return std::unexpected("Unsupported post-process material target");
			Output.ViewMin = Color.ViewMin;
			Output.ViewSize = Color.ViewSize;
			Output.LoadAction = ERHIRenderTargetLoadAction::Clear;
		}
		const auto& Clear = View.ClearColor;
		if (!Output.ClearValue) Output.ClearValue = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Effect->RenderTargets[0] = Output.GetRenderTargetBinding();
		const RendererPrivate::FScreenPassPipelineState State{Material->Vertex, Material->Fragment};
		RendererPrivate::AddDrawScreenPass(Graph, RDG_EVENT_NAME("Scene.PostProcessMaterial"), Screen,
			Output.GetViewport(), State, Effect,
			[Material = std::move(Material)](FRHICommandList& Cmd, const FParameters& P) {
				auto Resources = ResolveShaderParameterResources(*FParameters::GetStructMetadata(), *Material->PassBindings, &P);
				Resources.insert(Resources.end(), Material->GeneratedBindings.begin(), Material->GeneratedBindings.end());
				Cmd.SetShaderParameters(Material->Fragment, Resources);
			});
		return FScreenPassTexture{Output.Texture, Output.ViewMin, Output.ViewSize};
	}
}

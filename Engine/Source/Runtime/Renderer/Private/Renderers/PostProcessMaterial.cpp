#include "Renderers/PostProcessMaterial.h"
#include "Renderers/PostProcessPasses.h"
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

		BEGIN_RDG_PARAMETERS(FMaterialEffectParameters)
			RDG_PARAMETER_FIELD(Scene, (FMaterialSceneTexturePassParameters), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FMaterialEffectParameters)

		BEGIN_RDG_PARAMETERS(FMaterialCopyParameters)
			RDG_PARAMETER_FIELD(Source, (TRDGTextureAccess<ERHIAccess::TransferRead>), MakeRDGTextureAccessMetadata)
			RDG_PARAMETER_FIELD(Destination, (TRDGTextureAccess<ERHIAccess::TransferWrite>), MakeRDGTextureAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FMaterialCopyParameters)

		auto ValidRect(const FScreenPassTexture& Input, const FRHITextureDesc& Desc) -> bool
		{
			return Desc.Dimension == ETextureDimension::Texture2D && Desc.ArraySize == 1 && Desc.NumSamples == 1
				&& Input.ViewMin.x >= 0 && Input.ViewMin.y >= 0 && Input.ViewSize.x > 0 && Input.ViewSize.y > 0
				&& Input.ViewMin.x <= Desc.Extent.x - Input.ViewSize.x && Input.ViewMin.y <= Desc.Extent.y - Input.ViewSize.y;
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
		if (OutputFormat != EPixelFormat::Unknown || OverrideOutput.ViewMin != Color.ViewMin
			|| OverrideOutput.ViewSize != Color.ViewSize) return false;
		const auto Target = Graph.GetTextureDesc(OverrideOutput.Texture);
		if (!Target || !ValidRect(OverrideOutput, *Target) || !(Target->Flags & ETextureCreateFlags::RenderTargetable)
			|| Target->Format != Source->Format) return false;
		if (OverrideOutput.LoadAction != ERHIRenderTargetLoadAction::Load &&
			(OverrideOutput.ViewMin != FIntPoint(0) || Target->Extent.x != Color.ViewSize.x || Target->Extent.y != Color.ViewSize.y))
			return false;
		// Even a constant graph reads Input0 for alpha. Reuse permission cannot override a real read.
		for (const auto* Input : {&SceneTextures.PostProcessInput0, &SceneTextures.PostProcessInput2,
			&SceneTextures.PostProcessInput3, &SceneTextures.SceneDepth, &SceneTextures.GBufferMaterial,
			&SceneTextures.GBufferSurface, &SceneTextures.GBufferNormals, &SceneTextures.AmbientOcclusion})
			if (*Input && (*Input)->Texture == OverrideOutput.Texture) return false;
		return true;
	}

	auto FPostProcessMaterialInputs::ReturnUntouchedSceneColorForPostProcessing(FRDGBuilder& Graph) const -> FScreenPassTexture
	{
		const auto Color = GetSceneColorOutput();
		if (!OverrideOutput.Texture) return Color;
		if (!Validate(Graph) || !(Color.Texture->Desc.Flags & ETextureCreateFlags::SourceCopy)
			|| !(OverrideOutput.Texture->Desc.Flags & ETextureCreateFlags::DestinationCopy)) return {};
		auto Copy = Graph.AllocParameters<FMaterialCopyParameters>();
		Copy->Source = {Color.Texture, ColorRange};
		Copy->Destination = {OverrideOutput.Texture, ColorRange};
		Graph.AddPass(RDG_EVENT_NAME("Scene.PostProcessMaterial.Copy"), ERDGPassType::Copy, Copy,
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
		FFullscreenGeometryResources& Geometry, const FSceneView& View, FPostProcessMaterialInputs Inputs,
		const FPostProcessMaterialChain& Chain) -> FScreenPassTexture
	{
		if (!Inputs.Validate(Graph)) return {};
		const auto Override = Inputs.OverrideOutput;
		for (size_t Index = 0; Index < Chain.size(); ++Index)
		{
			Inputs.OverrideOutput = Index + 1 == Chain.size() ? Override : FScreenPassRenderTarget{};
			auto Result = AddPostProcessMaterialPass(Graph, Commands, Geometry, View, Inputs, Chain[Index]);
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
		FFullscreenGeometryResources& Geometry, const FSceneView& View, const FPostProcessMaterialInputs& Inputs,
		std::shared_ptr<const FPreparedPostProcessMaterial> Material) -> std::expected<FScreenPassTexture, std::string>
	{
		if (!Material || !Material->ShaderMap || !Material->Fragment || !Material->Vertex)
			return std::unexpected("Missing prepared post-process material");
		const auto Color = Inputs.GetSceneColorOutput();
		if (!Inputs.Validate(Graph) || Color.ViewMin != FIntPoint(View.ViewRect.X, View.ViewRect.Y)
			|| Color.ViewSize != FIntPoint(View.ViewRect.Width, View.ViewRect.Height))
			return std::unexpected("Invalid post-process input or output rectangle");
		const auto& Entries = Material->ShaderMap->GetCompilationOutput().Entries;
		auto Effect = Graph.AllocParameters<FMaterialEffectParameters>();
		if (Entries.size() != 1 || !TryFillMaterialSceneTextureParameters(Graph, Entries.front(), Inputs.SceneTextures, Effect->Scene))
			return std::unexpected("Unavailable post-process scene texture");
		auto Bindings = PrepareMaterialSceneTextureBindings(Commands, Entries.front().Bindings, Effect->Scene);
		if (!Bindings) return std::unexpected(Bindings.error());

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
		Effect->RenderTargets[0] = {Output.Texture, ColorRange, Output.LoadAction};
		FRDGRasterPassOptions Raster;
		const auto& Clear = View.ClearColor;
		Raster.ColorClearValues[0] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Graph.AddRasterPass(RDG_EVENT_NAME("Scene.PostProcessMaterial"), Effect,
			[Material = std::move(Material), Bindings = std::move(*Bindings), &View, &Geometry,
			 Format = Output.Texture->Desc.Format, Load = Output.LoadAction](FRHICommandListImmediate& Cmd,
				const FMaterialEffectParameters& P) {
				PostProcess::DrawMaterial(Cmd, Geometry, *Material, View, Bindings, P.Scene, Format, Load);
			}, Raster);
		return FScreenPassTexture{Output.Texture, Output.ViewMin, Output.ViewSize};
	}
}

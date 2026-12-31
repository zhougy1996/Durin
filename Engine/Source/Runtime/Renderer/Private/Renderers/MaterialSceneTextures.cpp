#include "Renderers/MaterialSceneTextures.h"
#include "RenderResource.h"
#include "RHICommandList.h"

namespace Durin
{
	auto TryFillMaterialSceneTextureParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FShaderParameterBindings& Bindings, const FMaterialSceneTextureInputs& Inputs,
		FRDGTextureRef Target, FPostProcessMaterialParameters::FParameters& Parameters) -> bool
	{
		using P = FPostProcessMaterialParameters::FParameters;
		FMaterialSceneTextureUniform Uniform;
		const auto Bind = [&](const std::optional<FScreenPassTexture>& Input, EPixelFormat Format,
			FVector4f& Viewport, FVector4f& Size, FRDGTextureSRVRef& Output) {
			if (!Input || !Input->Texture || Input->Texture == Target) return false;
			const auto& Source = *Input;
			const auto Desc = Graph.GetTextureDesc(Source.Texture);
			if (!Desc || Desc->Dimension != ETextureDimension::Texture2D || Desc->NumSamples != 1 || Desc->ArraySize != 1
				|| !(Desc->Flags & ETextureCreateFlags::ShaderResource) || Desc->Format != Format) return false;
			const auto SourceViewport = Source.GetViewport();
			if (!SourceViewport.IsValid()) return false;
			const auto Rect = SourceViewport.GetPixelRect();
			const FVector4f Dimensions(FVector2f(Desc->Extent), SourceViewport.GetInvExtent());
			// All packed records must describe the same pixels.
			if (Viewport.z && (Viewport != Rect || Size != Dimensions)) return false;
			Viewport = Rect;
			Size = Dimensions;
			Output = Graph.CreateSRV(Source.Texture, {Format == EPixelFormat::D32 ? ERHITextureAspect::Depth : ERHITextureAspect::Color, 0, 1, 0, 1});
			return true;
		};
		if (!Inputs.PostProcessInput0 || !Inputs.PostProcessInput0->Texture) return false;
		const auto Color = Graph.GetTextureDesc(Inputs.PostProcessInput0->Texture);
		if (!Color || (Color->Format != EPixelFormat::RGBA16_FLOAT && Color->Format != EPixelFormat::RGBA32_FLOAT)
			|| !Bind(Inputs.PostProcessInput0, Color->Format, Uniform.Input0Viewport, Uniform.Input0TextureSize, Parameters.PostProcessInput0))
			return false;
		if (Bindings.IsBound(offsetof(P, PostProcessInput2)))
		{
			if (!Inputs.PostProcessInput2) return false;
			const auto Desc = Graph.GetTextureDesc(Inputs.PostProcessInput2->Texture);
			if (!Desc) return false;
			const bool Black = Desc->Format == EPixelFormat::RGBA8_UNORM && Desc->Extent.x == 1 && Desc->Extent.y == 1;
			if (!Bind(Inputs.PostProcessInput2, Black ? EPixelFormat::RGBA8_UNORM : EPixelFormat::RGBA16_FLOAT,
				Uniform.Input2Viewport, Uniform.Input2TextureSize, Parameters.PostProcessInput2)) return false;
		}
		if (Bindings.IsBound(offsetof(P, PostProcessInput3))
			&& !Bind(Inputs.PostProcessInput3, EPixelFormat::RGBA16_FLOAT, Uniform.Input3Viewport, Uniform.Input3TextureSize, Parameters.PostProcessInput3))
			return false;
		if (Bindings.IsBound(offsetof(P, MaterialSceneDepth)))
		{
			if (!Bind(Inputs.SceneDepth, EPixelFormat::D32, Uniform.DepthViewport, Uniform.DepthTextureSize, Parameters.MaterialSceneDepth)) return false;
			const FMatrix4f Projection(Inputs.ProjectionRows[0], Inputs.ProjectionRows[1], Inputs.ProjectionRows[2], Inputs.ProjectionRows[3]);
			const auto Determinant = glm::determinant(Projection);
			if (!std::isfinite(Determinant) || std::abs(Determinant) <= 1.e-30f) return false;
			Uniform.ProjectionRows = Inputs.ProjectionRows;
		}
		const auto Packed = [&](const auto& Input, auto& Output) {
			return Bind(Input, EPixelFormat::RGBA8_UNORM, Uniform.GBufferViewport, Uniform.GBufferTextureSize, Output);
		};
		if (Bindings.IsBound(offsetof(P, MaterialGBufferSurface)) && !Packed(Inputs.GBufferSurface, Parameters.MaterialGBufferSurface)) return false;
		if (Bindings.IsBound(offsetof(P, MaterialGBufferMaterial)) && !Packed(Inputs.GBufferMaterial, Parameters.MaterialGBufferMaterial)) return false;
		if (Bindings.IsBound(offsetof(P, MaterialGBufferNormals)) && !Packed(Inputs.GBufferNormals, Parameters.MaterialGBufferNormals)) return false;
		if (Bindings.IsBound(offsetof(P, MaterialAmbientOcclusion)))
		{
			if (!Inputs.AmbientOcclusion) return false;
			const auto Desc = Graph.GetTextureDesc(Inputs.AmbientOcclusion->Texture);
			if (!Desc) return false;
			const bool WhiteFallback = Desc->Format == EPixelFormat::RGBA8_UNORM && Desc->Extent.x == 1 && Desc->Extent.y == 1;
			if (!Bind(Inputs.AmbientOcclusion, WhiteFallback ? EPixelFormat::RGBA8_UNORM : EPixelFormat::R8_UNORM,
				Uniform.AOViewport, Uniform.AOTextureSize, Parameters.MaterialAmbientOcclusion)) return false;
		}
		if (Bindings.IsBound(offsetof(P, MaterialSceneTextures)))
			Parameters.MaterialSceneTextures = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
		if (Bindings.IsBound(offsetof(P, MaterialScenePointSampler)))
			Parameters.MaterialScenePointSampler = FTextureResource::GetOrCreateSamplerState(FRHISamplerDesc::PointClamp());
		if (Bindings.IsBound(offsetof(P, MaterialSceneLinearSampler)))
		{
			auto Desc = FRHISamplerDesc::PointClamp();
			Desc.MinFilter = Desc.MagFilter = ESamplerFilter::Linear;
			Parameters.MaterialSceneLinearSampler = FTextureResource::GetOrCreateSamplerState(Desc);
		}
		return true;
	}
}

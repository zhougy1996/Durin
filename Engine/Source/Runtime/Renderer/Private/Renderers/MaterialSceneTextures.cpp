#include "Renderers/MaterialSceneTextures.h"
#include "Materials/MaterialShaderMap.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"

namespace Durin
{
	auto FMaterialSceneTexturePassParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FMaterialSceneTexturePassParameters;
		static const std::array Members{
			MakeRDGTextureSRVMetadata<P, decltype(P::PostProcessInput0)>("PostProcessInput0", offsetof(P, PostProcessInput0)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("PostProcessInput2", offsetof(P, PostProcessInput2)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("PostProcessInput3", offsetof(P, PostProcessInput3)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("MaterialSceneDepth", offsetof(P, MaterialSceneDepth)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("MaterialGBufferMaterial", offsetof(P, MaterialGBufferMaterial)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("MaterialGBufferNormals", offsetof(P, MaterialGBufferNormals)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("MaterialGBufferSurface", offsetof(P, MaterialGBufferSurface)),
			MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>("MaterialAmbientOcclusion", offsetof(P, MaterialAmbientOcclusion))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FMaterialSceneTexturePassParameters", Members);
		return &Metadata;
	}
	auto MaterialSceneTextureUV(FVector2f UV, FIntPoint Extent, FIntPoint Min, FIntPoint Size) -> FVector2f
	{
		const auto Pixel = FVector2f(Min) + glm::clamp(UV, FVector2f(0), FVector2f(1)) * FVector2f(Size);
		return glm::clamp(Pixel, FVector2f(Min) + .5f, FVector2f(Min + Size) - .5f) / FVector2f(Extent);
	}
	auto PrepareMaterialSceneTextureBindings(FRHICommandListImmediate& Commands,
		std::span<const FMaterialShaderBinding> Bindings, const FMaterialSceneTexturePassParameters& Scene)
		-> std::expected<FMaterialSceneTextureBindings, std::string>
	{
		FMaterialSceneTextureBindings Result;
		const auto Members = Scene.GetRDGParametersMetadata()->Members;
		for (const auto& Binding : Bindings)
		{
			if (Binding.OwnerName != "SceneTextures") continue;
			if (Binding.ArraySize != 1) return std::unexpected("Scene textures require scalar bindings");
			if (Binding.Type == ERHIBindingType::Texture)
			{
				const auto Field = std::ranges::find(Members, Binding.Name, &FRDGParameterMemberMetadata::Name);
				if (Field == Members.end() || Field->Kind != ERDGParameterMemberKind::TextureSRV)
					return std::unexpected("Unknown scene texture");
				const auto View = *reinterpret_cast<const FRDGTextureSRVRef*>(
					reinterpret_cast<const std::byte*>(&Scene) + Field->Offset);
				if (!View) return std::unexpected("A required scene texture provider is unavailable");
				Result.Textures.push_back({Binding.SetIndex, Binding.BindingIndex, View});
				continue;
			}

			FRHIShaderParameterResource Parameter{
				.SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex, .Type = Binding.Type};
			if (Binding.Type == ERHIBindingType::UniformBuffer && Binding.Name == "MaterialSceneTextures")
			{
				Result.Uniform = Commands.CreateUniformBufferRange(&Scene.Uniform, sizeof(Scene.Uniform));
				Parameter.Resource = Result.Uniform.Buffer;
				Parameter.Offset = Result.Uniform.Offset;
				Parameter.Size = Result.Uniform.Size;
			}
			else if (Binding.Type == ERHIBindingType::Sampler
				&& (Binding.Name == "MaterialScenePointSampler" || Binding.Name == "MaterialSceneLinearSampler"))
			{
				const bool Linear = Binding.Name == "MaterialSceneLinearSampler";
				auto Desc = FRHISamplerDesc::PointClamp();
				if (Linear) Desc.MinFilter = Desc.MagFilter = ESamplerFilter::Linear;
				auto& Sampler = Result.Samplers[Linear];
				Sampler = GDynamicRHI->RHICreateSampler(Desc);
				Parameter.Resource = Sampler.GetReference();
			}
			else return std::unexpected("Invalid scene texture binding");
			Result.Parameters.push_back(Parameter);
		}
		return Result;
	}

	auto ResolveMaterialSceneTextureViews(const FMaterialSceneTextureBindings& Bindings,
		std::vector<FRHIShaderParameterResource>& Parameters) -> void
	{
		Parameters.insert(Parameters.end(), Bindings.Parameters.begin(), Bindings.Parameters.end());
		for (const auto& [SetIndex, BindingIndex, View] : Bindings.Textures)
		{
			auto* Resource = View->GetRHI();
			require(Resource);
			Parameters.push_back({.Resource = Resource, .SetIndex = SetIndex, .BindingIndex = BindingIndex,
				.Type = ERHIBindingType::Texture});
		}
	}

	auto TryFillMaterialSceneTextureParameters(FRDGBuilder& Graph, const FMaterialShaderEntryRequest& Entry,
		const FMaterialSceneTextureInputs& Inputs, FMaterialSceneTexturePassParameters& OutParameters) -> bool
	{
		if (Entry.Shader.ShaderType != "FPostProcessMaterialShader" || Entry.Shader.EntryPoint != "PostProcessMaterialMain"
			|| Entry.Shader.Frequency != EShaderFrequency::Fragment || Entry.Shader.PassContractVersion != MaterialPassContractVersion || Entry.Mesh || Entry.Requirements.SceneTextures.empty())
			return false;
		bool Depth = false, Material = false, Normals = false, Surface = false, AO = false;
		bool bReadsInput0 = false;
		bool Input2 = false, Input3 = false;
		std::optional<std::pair<EMaterialSceneTextureId, EMaterialSceneTextureFilter>> Previous;
		for (const auto& Read : Entry.Requirements.SceneTextures)
		{
			const auto Key = std::pair{Read.InputId, Read.Filter};
			if (!Read.bRequired || !IsValidMaterialSceneTextureRead(Read.InputId, Read.Filter)
				|| (Previous && *Previous >= Key)) return false;
			Previous = Key;
			const auto Source = MaterialSceneTextures[size_t(Read.InputId)].GBuffer;
			Surface |= Source != EMaterialGBufferRead::None;
			Material |= Source == EMaterialGBufferRead::Material;
			Normals |= Source == EMaterialGBufferRead::Normals;
			Depth |= IsMaterialDepthTexture(Read.InputId);
			AO |= Read.InputId == EMaterialSceneTextureId::AmbientOcclusion;
			Input2 |= Read.InputId == EMaterialSceneTextureId::PostProcessInput2;
			Input3 |= Read.InputId == EMaterialSceneTextureId::PostProcessInput3;
			bReadsInput0 |= Read.InputId == EMaterialSceneTextureId::PostProcessInput0;
		}
		if (!bReadsInput0) return false;
		FMaterialSceneTexturePassParameters Parameters;
		auto& Uniform = Parameters.Uniform;
		const auto Bind = [&](const std::optional<FScreenPassTexture>& Input, EPixelFormat Format,
			FVector4f& Viewport, FVector4f& Size, FRDGTextureSRVRef& Output) {
			if (!Input || !Input->Texture) return false;
			const auto& Source = *Input;
			const auto Desc = Graph.GetTextureDesc(Source.Texture);
			if (!Desc || Desc->Dimension != ETextureDimension::Texture2D || Desc->NumSamples != 1 || Desc->ArraySize != 1
				|| !(Desc->Flags & ETextureCreateFlags::ShaderResource) || Source.ViewMin.x < 0 || Source.ViewMin.y < 0
				|| Source.ViewSize.x <= 0 || Source.ViewSize.y <= 0 || Source.ViewMin.x > Desc->Extent.x - Source.ViewSize.x
				|| Source.ViewMin.y > Desc->Extent.y - Source.ViewSize.y || Desc->Format != Format) return false;
			const FVector4f Rect(Source.ViewMin.x, Source.ViewMin.y, Source.ViewSize.x, Source.ViewSize.y);
			const FVector4f Dimensions(Desc->Extent.x, Desc->Extent.y, 1.f / Desc->Extent.x, 1.f / Desc->Extent.y);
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
		if (Input2)
		{
			if (!Inputs.PostProcessInput2) return false;
			const auto Desc = Graph.GetTextureDesc(Inputs.PostProcessInput2->Texture);
			if (!Desc) return false;
			const bool Black = Desc->Format == EPixelFormat::RGBA8_UNORM && Desc->Extent.x == 1 && Desc->Extent.y == 1;
			if (!Bind(Inputs.PostProcessInput2, Black ? EPixelFormat::RGBA8_UNORM : EPixelFormat::RGBA16_FLOAT,
				Uniform.Input2Viewport, Uniform.Input2TextureSize, Parameters.PostProcessInput2)) return false;
		}
		if (Input3 && !Bind(Inputs.PostProcessInput3, EPixelFormat::RGBA16_FLOAT, Uniform.Input3Viewport, Uniform.Input3TextureSize, Parameters.PostProcessInput3))
			return false;
		if (Depth)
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
		if (Surface && !Packed(Inputs.GBufferSurface, Parameters.MaterialGBufferSurface)) return false;
		if (Material && !Packed(Inputs.GBufferMaterial, Parameters.MaterialGBufferMaterial)) return false;
		if (Normals && !Packed(Inputs.GBufferNormals, Parameters.MaterialGBufferNormals)) return false;
		if (AO)
		{
			if (!Inputs.AmbientOcclusion) return false;
			const auto Desc = Graph.GetTextureDesc(Inputs.AmbientOcclusion->Texture);
			if (!Desc) return false;
			const bool WhiteFallback = Desc->Format == EPixelFormat::RGBA8_UNORM && Desc->Extent.x == 1 && Desc->Extent.y == 1;
			if (!Bind(Inputs.AmbientOcclusion, WhiteFallback ? EPixelFormat::RGBA8_UNORM : EPixelFormat::R8_UNORM,
				Uniform.AOViewport, Uniform.AOTextureSize, Parameters.MaterialAmbientOcclusion)) return false;
		}
		OutParameters = Parameters;
		return true;
	}
}

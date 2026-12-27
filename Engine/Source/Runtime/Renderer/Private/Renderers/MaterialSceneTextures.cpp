#include "Renderers/MaterialSceneTextures.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"

namespace Durin
{
	namespace
	{
		using P = FMaterialSceneTexturePassParameters;
		using Role = EMaterialPassProvider;
		struct FSceneMember
		{
			FRDGParameterMemberMetadata Field;
			Role Provider;
		};
		auto SceneMembers()
		{
#define SCENE_MEMBER(Name) FSceneMember{MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>(#Name, offsetof(P, Name)), Role::Name}
			return std::array{
				SCENE_MEMBER(PostProcessInput0), SCENE_MEMBER(PostProcessInput2), SCENE_MEMBER(PostProcessInput3),
				SCENE_MEMBER(MaterialSceneDepth), SCENE_MEMBER(MaterialGBufferMaterial), SCENE_MEMBER(MaterialGBufferNormals),
				SCENE_MEMBER(MaterialGBufferSurface), SCENE_MEMBER(MaterialAmbientOcclusion)};
#undef SCENE_MEMBER
		}
	}

	auto FMaterialSceneTexturePassParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		static const auto Members = [] {
			const auto Scene = SceneMembers();
			std::array<FRDGParameterMemberMetadata, Scene.size()> Fields{};
			std::ranges::transform(Scene, Fields.begin(), &FSceneMember::Field);
			return Fields;
		}();
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FMaterialSceneTexturePassParameters", Members);
		return &Metadata;
	}

	auto FMaterialSceneTexturePassParameters::ResolveProvider(const FShaderParameterField& Field) -> FMaterialPassProvider
	{
		if (Field.Scope != EShaderParameterBindingScope::Pass || Field.ArraySize != 1) return {};
		if (GetBindingType(Field.Type) == ERHIBindingType::UniformBuffer && Field.ShaderName == "MaterialView") return {Role::View};
		if (GetBindingType(Field.Type) == ERHIBindingType::UniformBuffer && Field.ShaderName == "MaterialSceneTextures") return {Role::Uniform};
		if (GetBindingType(Field.Type) == ERHIBindingType::Sampler && Field.ShaderName == "MaterialScenePointSampler") return {Role::PointSampler};
		if (GetBindingType(Field.Type) == ERHIBindingType::Sampler && Field.ShaderName == "MaterialSceneLinearSampler") return {Role::LinearSampler};
		if (GetBindingType(Field.Type) == ERHIBindingType::Texture)
			for (const auto& Member : SceneMembers())
				if (Field.ShaderName == Member.Field.Name) return {Member.Provider, Member.Field.Offset};
		return {};
	}

	auto MaterialSceneTextureUV(FVector2f UV, FIntPoint Extent, FIntPoint Min, FIntPoint Size) -> FVector2f
	{
		const auto Pixel = FVector2f(Min) + glm::clamp(UV, FVector2f(0), FVector2f(1)) * FVector2f(Size);
		return glm::clamp(Pixel, FVector2f(Min) + .5f, FVector2f(Min + Size) - .5f) / FVector2f(Extent);
	}
	auto PrepareMaterialSceneTextureBindings(FRHICommandListImmediate& Commands,
		const FMaterialShaderBindingLayout& Layout, const FMaterialSceneTexturePassParameters& Scene)
		-> std::expected<FMaterialSceneTextureBindings, std::string>
	{
		FMaterialSceneTextureBindings Result;
		for (const auto& Binding : Layout.GetSceneEntries())
		{
			if (Binding.Type == ERHIBindingType::Texture)
			{
				const auto View = *reinterpret_cast<const FRDGTextureSRVRef*>(
					reinterpret_cast<const std::byte*>(&Scene) + Binding.Provider.Offset);
				if (!View) return std::unexpected("A required scene texture provider is unavailable");
				Result.Textures.push_back({Binding.SetIndex, Binding.BindingIndex, View});
				continue;
			}

			FRHIShaderParameterResource Parameter{
				.SetIndex = Binding.SetIndex, .BindingIndex = Binding.BindingIndex, .Type = Binding.Type};
			if (Binding.Provider.Role == Role::Uniform)
			{
				Result.Uniform = Commands.CreateUniformBufferRange(&Scene.Uniform, sizeof(Scene.Uniform));
				Parameter.Resource = Result.Uniform.Buffer;
				Parameter.Offset = Result.Uniform.Offset;
				Parameter.Size = Result.Uniform.Size;
			}
			else if (Binding.Provider.Role == Role::PointSampler || Binding.Provider.Role == Role::LinearSampler)
			{
				const bool Linear = Binding.Provider.Role == Role::LinearSampler;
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

	auto TryFillMaterialSceneTextureParameters(FRDGBuilder& Graph, const FMaterialShaderBindingLayout& Layout,
		const FMaterialSceneTextureInputs& Inputs, FMaterialSceneTexturePassParameters& OutParameters) -> bool
	{
		if (!Layout.UsesSceneProvider(Role::PostProcessInput0)) return false;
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
		if (Layout.UsesSceneProvider(Role::PostProcessInput2))
		{
			if (!Inputs.PostProcessInput2) return false;
			const auto Desc = Graph.GetTextureDesc(Inputs.PostProcessInput2->Texture);
			if (!Desc) return false;
			const bool Black = Desc->Format == EPixelFormat::RGBA8_UNORM && Desc->Extent.x == 1 && Desc->Extent.y == 1;
			if (!Bind(Inputs.PostProcessInput2, Black ? EPixelFormat::RGBA8_UNORM : EPixelFormat::RGBA16_FLOAT,
				Uniform.Input2Viewport, Uniform.Input2TextureSize, Parameters.PostProcessInput2)) return false;
		}
		if (Layout.UsesSceneProvider(Role::PostProcessInput3) && !Bind(Inputs.PostProcessInput3, EPixelFormat::RGBA16_FLOAT, Uniform.Input3Viewport, Uniform.Input3TextureSize, Parameters.PostProcessInput3))
			return false;
		if (Layout.UsesSceneProvider(Role::MaterialSceneDepth))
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
		if (Layout.UsesSceneProvider(Role::MaterialGBufferSurface) && !Packed(Inputs.GBufferSurface, Parameters.MaterialGBufferSurface)) return false;
		if (Layout.UsesSceneProvider(Role::MaterialGBufferMaterial) && !Packed(Inputs.GBufferMaterial, Parameters.MaterialGBufferMaterial)) return false;
		if (Layout.UsesSceneProvider(Role::MaterialGBufferNormals) && !Packed(Inputs.GBufferNormals, Parameters.MaterialGBufferNormals)) return false;
		if (Layout.UsesSceneProvider(Role::MaterialAmbientOcclusion))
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

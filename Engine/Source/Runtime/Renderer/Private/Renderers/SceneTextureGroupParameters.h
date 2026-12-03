#pragma once

#include "CoreMinimal.h"

#include "Renderers/GBufferRenderer.h"
#include "Renderers/SceneEnvironment.h"
#include "Resources/TextureSubresourceRange.h"

namespace Durin::SceneTextureGroups
{
	// Return the original pass member because the resolver authorizes reads by address.
	template<typename Resources>
	auto FindPersistentTextureRead(const Resources& Parameters, FRDGTextureHandle Handle,
		const FRDGTextureParameter* AdditionalRead = nullptr)
		-> const FRDGTextureParameter*
	{
		if (!Handle) return nullptr;
		for (const auto* Field : {&Parameters.DirectionalShadow, &Parameters.DefaultWhite,
			&Parameters.DefaultShadowArray, &Parameters.EnvironmentIrradiance,
			&Parameters.EnvironmentPrefiltered, &Parameters.EnvironmentBrdfLut, AdditionalRead})
			if (Field && Field->Texture == Handle) return Field;
		return nullptr;
	}

	// Declares each persistent handle once, including shared fallback textures.
	template<typename Resources>
	class FPersistentTextureReads final
	{
	public:
		struct FTextureInput final
		{
			FRDGTextureHandle Handle;
			const FRHITexture* Texture = nullptr;
		};

		explicit FPersistentTextureReads(Resources& InParameters) : Parameters(InParameters) {}

		auto AssignLighting(FTextureInput DirectionalShadow, FTextureInput DefaultWhite, FTextureInput DefaultShadowArray,
			const FSceneEnvironmentInputs& Environment) -> void
		{
			Assign(Parameters.DirectionalShadow, DirectionalShadow);
			Assign(Parameters.DefaultWhite, DefaultWhite);
			Assign(Parameters.DefaultShadowArray, DefaultShadowArray);
			Assign(Parameters.EnvironmentIrradiance, Environment.Irradiance);
			Assign(Parameters.EnvironmentPrefiltered, Environment.Prefiltered);
			Assign(Parameters.EnvironmentBrdfLut, Environment.BrdfLut);
		}

	private:
		auto Assign(FRDGTextureParameter& Parameter, FTextureInput Input) -> void
		{
			if (Input.Handle && Input.Texture)
				Assign(Parameter, FRDGTextureParameter{Input.Handle, GetFullTextureSubresourceRange(*Input.Texture)});
		}

		auto Assign(FRDGTextureParameter& Parameter, const FRDGTextureParameter& Read) -> void
		{
			if (!Read.Texture || FindPersistentTextureRead(Parameters, Read.Texture)) return;
			Parameter = Read;
		}

		Resources& Parameters;
	};

	template<typename Resources>
	auto ResolvePersistentTexture(const FRDGParameterResolver& Resolver, const Resources& Parameters,
		FRDGTextureHandle Handle, const FRDGTextureParameter* AdditionalRead = nullptr) -> FRHITexture*
	{
		const auto* Field = FindPersistentTextureRead(Parameters, Handle, AdditionalRead);
		return Field ? Resolver.GetTexture(*Field) : nullptr;
	}

	template<typename Resources>
	auto AssignSkyRead(Resources& Parameters, FRDGTextureHandle Sky, FRHITexture* Texture) -> void
	{
		if (!Sky || !Texture || FindPersistentTextureRead(Parameters, Sky)) return;
		Parameters.EnvironmentSky = FRDGTextureParameter{Sky, GetFullTextureSubresourceRange(*Texture)};
	}

	template<typename Resources, typename Environment>
	auto ResolveSky(const FRDGParameterResolver& Resolver, const Resources& Parameters, FRDGTextureHandle Sky, const Environment* Input) -> std::optional<Environment>
	{
		if (!Input) return std::nullopt;
		auto Result = *Input;
		if (Sky)
			Result.Texture = ResolvePersistentTexture(Resolver, Parameters, Sky, &Parameters.EnvironmentSky);
		return Result;
	}

	// These helpers borrow the original parameter members; resolver authority is address-based.
	template<typename Wrapper>
	auto ResolveTexture(const FRDGParameterResolver& Resolver, const Wrapper& Parameter) -> FRHITexture*
	{
		if constexpr (std::same_as<Wrapper, FRDGColorAttachmentParameter>)
			return Resolver.GetColorAttachment(Parameter).Texture;
		else
			return Resolver.GetTexture(Parameter);
	}

	template<typename Wrapper>
	auto FillGBuffer(const std::optional<FGBufferTextureHandles>& Textures, Wrapper& Material, Wrapper& Normals, Wrapper& Surface) -> void
	{
		const std::array Members{&Material, &Normals, &Surface};
		for (size_t Index = 0; Index < Members.size(); ++Index)
		{
			*Members[Index] = {};
			if (Textures)
				*Members[Index] = Wrapper{Textures->Colors[Index], {ERHITextureAspect::Color, 0, 1, 0, 1}};
		}
	}

	template<typename Wrapper>
	auto FillGBuffer(const std::optional<FGBufferTextureHandles>& Textures, std::array<Wrapper, 3>& Parameters) -> void
	{
		FillGBuffer(Textures, Parameters[0], Parameters[1], Parameters[2]);
	}

	template<typename Wrapper>
	auto ResolveGBuffer(const FRDGParameterResolver& Resolver, const Wrapper& Material, const Wrapper& Normals, const Wrapper& Surface)
		-> std::optional<FGBufferRenderer::FTargets>
	{
		FRHITexture* MaterialTexture = ResolveTexture(Resolver, Material);
		if (MaterialTexture == nullptr) return std::nullopt;
		return FGBufferRenderer::FTargets{
			.Material = MaterialTexture, .Normals = ResolveTexture(Resolver, Normals), .Surface = ResolveTexture(Resolver, Surface)
		};
	}

	template<typename Wrapper>
	auto ResolveGBuffer(const FRDGParameterResolver& Resolver, const std::array<Wrapper, 3>& Parameters)
		-> std::optional<FGBufferRenderer::FTargets>
	{
		return ResolveGBuffer(Resolver, Parameters[0], Parameters[1], Parameters[2]);
	}

} // namespace Durin::SceneTextureGroups

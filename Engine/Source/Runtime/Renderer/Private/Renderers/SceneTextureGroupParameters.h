#pragma once

#include "CoreMinimal.h"

#include "Renderers/GBufferRenderer.h"
#include "Renderers/SceneEnvironment.h"
#include "Resources/TextureSubresourceRange.h"

namespace Durin::SceneTextureGroups
{
	template<typename Resources>
	auto FindPersistentTextureRead(const Resources& Parameters, FRDGTextureRef Handle)
		-> const FRDGTextureParameter*
	{
		if (!Handle) return nullptr;
		for (const auto* Field : {&Parameters.DirectionalShadow, &Parameters.DefaultShadowArray, &Parameters.DefaultWhite,
			&Parameters.EnvironmentIrradiance,
			&Parameters.EnvironmentPrefiltered, &Parameters.EnvironmentBrdfLut})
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
			FRDGTextureRef Handle = nullptr;
			const FRHITexture* Texture = nullptr;
		};

		explicit FPersistentTextureReads(Resources& InParameters) : Parameters(InParameters) {}

		auto AssignLighting(FTextureInput DirectionalShadow, FTextureInput DefaultWhite, FTextureInput DefaultShadowArray,
			const FSceneEnvironmentInputs& Environment) -> void
		{
			Assign(Parameters.DirectionalShadow, DirectionalShadow);
			Assign(Parameters.DefaultShadowArray, DefaultShadowArray);
			Assign(Parameters.DefaultWhite, DefaultWhite);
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
	auto AssignSkyRead(Resources& Parameters, FRDGTextureRef Sky, FRHITexture* Texture) -> void
	{
		if (!Sky || !Texture || FindPersistentTextureRead(Parameters, Sky)) return;
		Parameters.EnvironmentSky = FRDGTextureParameter{Sky, GetFullTextureSubresourceRange(*Texture)};
	}

} // namespace Durin::SceneTextureGroups

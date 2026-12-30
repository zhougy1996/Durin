#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"
#include "BlendableInterface.h"
#include "Materials/MaterialDomain.h"

#include "MaterialProperties.gen.h"

namespace Durin
{
	// Selects the render-pass policy required by a material.
	DENUM()
	enum class EMaterialBlendMode : uint8
	{
		Opaque,
		Masked,
		Translucent,
	};

	// Selects the lighting contract implemented by a material shader map.
	DENUM()
	enum class EMaterialShadingModel : uint8
	{
		DefaultLit = 0,
		Unlit = 1,
		ClearCoat = 2,
		SingleLayerWater = 3,
	};

	DENUM()
	enum class EMaterialRefractionMethod : uint8
	{
		None = 0,
		IndexOfRefraction = 1,
		IndexOfRefractionFromF0 = 2,
		PixelNormalOffset = 3,
	};

	// Controls depth writes independently from the blend-mode default.
	DENUM()
	enum class EMaterialDepthWritePolicy : uint8
	{
		Automatic,
		Enabled,
		Disabled,
	};

	// Base-material settings. Canonicalization removes scheduling fields from shader identity.
	DSTRUCT()
	struct FMaterialStaticProperties
	{
		GENERATED_BODY()

		DPROPERTY()
		EMaterialBlendMode BlendMode = EMaterialBlendMode::Opaque;

		DPROPERTY()
		EMaterialShadingModel ShadingModel = EMaterialShadingModel::DefaultLit;

		DPROPERTY()
		bool bTwoSided = false;

		DPROPERTY()
		bool bIsSky = false;

		DPROPERTY()
		EMaterialDepthWritePolicy DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;

		// Local=1, Spline=2. Legacy bit 4 is ignored; culling does not select a shader.
		DPROPERTY()
		uint8 GeometryUsage = 3;

		// Forward=1, GBuffer=2, Shadow=4, HitProxy=8 (editor only), SingleLayerWater=16.
		DPROPERTY()
		uint8 PassUsage = 15;

		// Alpha values below this threshold are discarded by masked passes.
		DPROPERTY()
		float OpacityMaskThreshold = 0.333f;

		DPROPERTY()
		EMaterialRefractionMethod RefractionMethod = EMaterialRefractionMethod::None;

		DPROPERTY()
		float RefractionDepthBias = 0.0f;

		DPROPERTY()
		EBlendableLocation BlendableLocation = EBlendableLocation::BL_SceneColorAfterTonemapping;

		DPROPERTY()
		int32 BlendablePriority = 0;

		DPROPERTY()
		bool bIsBlendable = true;

		DPROPERTY()
		bool bBlendableOutputAlpha = false;

		auto operator==(const FMaterialStaticProperties&) const -> bool = default;
	};

	// The two draw decisions excluded from shader identity.
	struct FMaterialDrawPolicy
	{
		EMaterialDepthWritePolicy DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;
		bool bIsSky = false;

		auto Apply(FMaterialStaticProperties Compiled) const -> FMaterialStaticProperties
		{
			Compiled.DepthWritePolicy = DepthWritePolicy;
			Compiled.bIsSky = bIsSky;
			return Compiled;
		}
		auto operator==(const FMaterialDrawPolicy&) const -> bool = default;
	};

	// Validate authored values first. This projection never changes authored inactive values.
	ENGINE_API auto CanonicalizeMaterialShaderProperties(FMaterialStaticProperties Properties)
		-> FMaterialStaticProperties;

	[[nodiscard]] ENGINE_API auto ValidateMaterialStaticProperties(
		const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>;
	[[nodiscard]] ENGINE_API auto ValidateMaterialConfiguration(EMaterialDomain Domain,
		const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>;
}

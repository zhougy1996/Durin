#include "Materials/MaterialProperties.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
	auto CanonicalizeMaterialShaderProperties(FMaterialStaticProperties Properties)
		-> FMaterialStaticProperties
	{
		Properties.BlendableLocation = EBlendableLocation::BL_SceneColorAfterTonemapping;
		Properties.BlendablePriority = 0;
		Properties.bIsBlendable = true;
		Properties.GeometryUsage &= uint8(~4u);
		if (Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater)
		{
			if (Properties.PassUsage & (3u | 16u))
				Properties.PassUsage = (Properties.PassUsage & ~2u) | 1u | 16u;
		}
		else
		{
			Properties.RefractionMethod = EMaterialRefractionMethod::None;
		}
		if (Properties.RefractionMethod == EMaterialRefractionMethod::None || Properties.RefractionDepthBias == 0.0f)
			Properties.RefractionDepthBias = 0.0f;
		if (Properties.BlendMode != EMaterialBlendMode::Masked)
			Properties.OpacityMaskThreshold = FMaterialStaticProperties{}.OpacityMaskThreshold;
		else if (Properties.OpacityMaskThreshold == 0.0f)
			Properties.OpacityMaskThreshold = 0.0f;
		Properties.bIsSky = false;
		Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;
		return Properties;
	}

	auto ValidateMaterialStaticProperties(
		const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>
	{
		if (Properties.bIsSky && (Properties.BlendMode != EMaterialBlendMode::Opaque || Properties.ShadingModel != EMaterialShadingModel::Unlit))
			return std::unexpected("Sky materials must be opaque and unlit.");
		// Built-in authored usage remains valid before renderer module registration.
		uint8 GeometryMask = 7;
		for (const auto& D : GetMaterialShaderEntries()) if (D.VertexFactory) GeometryMask |= D.GeometryUsage;
		if (!Properties.GeometryUsage || (Properties.GeometryUsage & ~GeometryMask)
			|| !Properties.PassUsage || (Properties.PassUsage & ~(Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater ? 31u : 15u))
			|| ((Properties.GeometryUsage & 4) && !(Properties.GeometryUsage & 1)))
			return std::unexpected("Material geometry/pass usage masks are invalid.");
		switch (Properties.BlendMode)
		{
		case EMaterialBlendMode::Opaque:
		case EMaterialBlendMode::Masked:
		case EMaterialBlendMode::Translucent:
			break;
		default:
			return std::unexpected("Material blend mode is invalid.");
		}
		switch (Properties.ShadingModel)
		{
		case EMaterialShadingModel::DefaultLit:
		case EMaterialShadingModel::Unlit:
		case EMaterialShadingModel::ClearCoat:
		case EMaterialShadingModel::SingleLayerWater:
			break;
		default:
			return std::unexpected("Material shading model is invalid.");
		}
		if (Properties.ShadingModel == EMaterialShadingModel::ClearCoat && Properties.BlendMode == EMaterialBlendMode::Translucent)
			return std::unexpected("Translucent ClearCoat is unsupported.");
		if (Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater && Properties.BlendMode == EMaterialBlendMode::Translucent)
			return std::unexpected("Single Layer Water requires Opaque or Masked blending.");
		if (Properties.RefractionMethod > EMaterialRefractionMethod::PixelNormalOffset
			|| !std::isfinite(Properties.RefractionDepthBias))
			return std::unexpected("Material refraction settings are invalid.");
		switch (Properties.DepthWritePolicy)
		{
		case EMaterialDepthWritePolicy::Automatic:
		case EMaterialDepthWritePolicy::Enabled:
		case EMaterialDepthWritePolicy::Disabled:
			break;
		default:
			return std::unexpected("Material depth-write policy is invalid.");
		}
		if (!std::isfinite(Properties.OpacityMaskThreshold)
			|| Properties.OpacityMaskThreshold < 0.0f
			|| Properties.OpacityMaskThreshold > 1.0f)
		{
			return std::unexpected("Material opacity-mask threshold must be finite and in the inclusive range [0, 1].");
		}
		return {};
	}

	auto ValidateMaterialConfiguration(EMaterialDomain Domain, const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>
	{
		if (Properties.BlendableLocation > EBlendableLocation::BL_SceneColorBeforeBloom)
			return std::unexpected("Unknown blendable location.");
		if (Properties.bIsSky && Domain != EMaterialDomain::Surface) return std::unexpected("Sky materials require the Surface domain.");
		if (Domain > EMaterialDomain::PostProcess) return std::unexpected("Unsupported material domain.");
		if (const auto Valid = ValidateMaterialStaticProperties(Properties); !Valid) return Valid;
		if (Domain == EMaterialDomain::PostProcess && (Properties.ShadingModel != EMaterialShadingModel::Unlit || Properties.BlendMode != EMaterialBlendMode::Opaque))
			return std::unexpected("PostProcess requires opaque Unlit evaluation.");
		return {};
	}
}

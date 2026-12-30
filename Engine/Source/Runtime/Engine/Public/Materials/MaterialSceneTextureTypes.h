#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "MaterialSceneTextureTypes.gen.h"

namespace Durin
{
	DENUM()
	enum class EMaterialSceneTextureId : uint8
	{
		PostProcessInput0 = 0,
		DeviceDepth = 1, // Legacy generic depth graphs store this byte.
		SceneDepth = 2,
		BaseColor,
		MaterialAO,
		Metallic,
		Specular,
		Roughness,
		WorldNormal,
		GeometricNormal,
		ShadingModelID,
		AmbientOcclusion,
		PostProcessInput2,
		PostProcessInput3,
	};
	DENUM()
	enum class EMaterialSceneTextureFilter : uint8 { Point, Linear };

	enum class EMaterialGBufferRead : uint8 { None, Surface, Material, Normals };
	struct FMaterialSceneTextureInfo
	{
		const char* Label;
		bool bFilterable;
		// Packed channels require the surface record for receiver validity.
		EMaterialGBufferRead GBuffer = EMaterialGBufferRead::None;
	};

	inline constexpr FMaterialSceneTextureInfo MaterialSceneTextures[] = {
		{"PostProcessInput0", true},
		{"Device Depth (raw)", false},
		{"Scene Depth (linear Z)", false},
		{"Base Color", false, EMaterialGBufferRead::Material},
		{"Material AO", false, EMaterialGBufferRead::Material},
		{"Metallic", false, EMaterialGBufferRead::Surface},
		{"Specular", false, EMaterialGBufferRead::Surface},
		{"Roughness", false, EMaterialGBufferRead::Surface},
		{"World Normal", false, EMaterialGBufferRead::Normals},
		{"Geometric Normal", false, EMaterialGBufferRead::Normals},
		{"Shading Model ID", false, EMaterialGBufferRead::Surface},
		{"Ambient Occlusion", false},
		{"PostProcessInput2", true},
		{"PostProcessInput3", true},
	};

	constexpr auto IsValidMaterialSceneTextureRead(EMaterialSceneTextureId Id, EMaterialSceneTextureFilter Filter) -> bool
	{
		const auto Index = static_cast<size_t>(Id);
		return Index < std::size(MaterialSceneTextures)
			&& (Filter == EMaterialSceneTextureFilter::Point
				|| (Filter == EMaterialSceneTextureFilter::Linear && MaterialSceneTextures[Index].bFilterable));
	}

	constexpr auto IsMaterialDepthTexture(EMaterialSceneTextureId Id) -> bool
	{
		return Id == EMaterialSceneTextureId::DeviceDepth || Id == EMaterialSceneTextureId::SceneDepth;
	}
}

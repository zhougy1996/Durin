#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "MaterialParameterTypes.gen.h"

namespace Durin
{
	DENUM()
	enum class EMaterialParameterAssociation : uint8
	{
		LayerParameter,
		BlendParameter,
		GlobalParameter,
	};

	DSTRUCT()
	struct FMaterialParameterInfo
	{
		GENERATED_BODY()

		DPROPERTY()
		FName Name;

		DPROPERTY()
		EMaterialParameterAssociation Association = EMaterialParameterAssociation::GlobalParameter;

		DPROPERTY()
		int32 Index = -1;

		auto IsGlobal() const -> bool
		{
			return !Name.IsNone() && Association == EMaterialParameterAssociation::GlobalParameter && Index == -1;
		}
		auto operator==(const FMaterialParameterInfo&) const -> bool = default;
	};

	// Logical parameter type used in declarations and serialized records.
	DENUM()
	enum class EMaterialParameterType : uint8
	{
		Scalar,
		Vector,
		Texture,
		// Appended to preserve the serialized values of the original alternatives.
		Vector2,
		Vector4,
		StaticSwitch,
	};

	// Short vector values are expression or collection data. Material overrides use four lanes.
	constexpr auto IsDynamicMaterialParameterType(EMaterialParameterType Type) -> bool
	{
		return Type == EMaterialParameterType::Scalar || Type == EMaterialParameterType::Vector4
			|| Type == EMaterialParameterType::Texture;
	}

	constexpr auto IsMaterialParameterType(EMaterialParameterType Type) -> bool
	{
		return IsDynamicMaterialParameterType(Type) || Type == EMaterialParameterType::StaticSwitch;
	}

	// Transient identity for global parameters. Serialized records already carry the type through their array.
	struct FMaterialParameterKey
	{
		EMaterialParameterType Type;
		FName Name;

		auto operator==(const FMaterialParameterKey&) const -> bool = default;
		struct FHash
		{
			auto operator()(const FMaterialParameterKey& Key) const -> size_t
			{
				return std::hash<FName>{}(Key.Name) * 31 + static_cast<size_t>(Key.Type);
			}
		};
	};

	DENUM()
	enum class EMaterialTextureDimension : uint8 { Texture2D, TextureCube };

	DENUM()
	enum class ESamplerSourceMode : uint8
	{
		FromTextureAsset,
		SharedWrap,
		SharedClamp
	};

	DENUM()
	enum class EMaterialTextureFallback : uint8
	{
		White,
		Black,
		FlatRGNormal,
	};

	ENGINE_API auto IsValidMaterialSampling(ESamplerSourceMode State, EMaterialTextureFallback Fallback) -> bool;

	inline constexpr uint32 MaterialMaxParameterDefinitionCount = 128;
	inline constexpr uint32 MaterialMaxParameterTextBytes = 128;
}

#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialProgramTypes.h"

namespace Durin
{
	namespace MaterialPins
	{
		using FTypes = uint16;

		constexpr auto Type(EMaterialProgramValueType Value) -> FTypes
		{
			return Value <= EMaterialProgramValueType::StaticBool ? FTypes(1u << uint8(Value)) : 0;
		}

		inline constexpr auto Float = Type(EMaterialProgramValueType::Float);
		inline constexpr auto Float2 = Type(EMaterialProgramValueType::Float2);
		inline constexpr auto Float3 = Type(EMaterialProgramValueType::Float3);
		inline constexpr auto Float4 = Type(EMaterialProgramValueType::Float4);
		inline constexpr auto Texture2D = Type(EMaterialProgramValueType::Texture2D);
		inline constexpr auto TextureCube = Type(EMaterialProgramValueType::TextureCube);
		inline constexpr auto Attributes = Type(EMaterialProgramValueType::MaterialAttributes);
		inline constexpr auto StaticBool = Type(EMaterialProgramValueType::StaticBool);
		inline constexpr FTypes Vector = Float2 | Float3 | Float4;
		inline constexpr FTypes Numeric = Float | Vector;
		inline constexpr FTypes FloatThroughFloat3 = Float | Float2 | Float3;
		inline constexpr FTypes Texture = Texture2D | TextureCube;
	}

	struct FMaterialExpressionTextureSample
	{
		EMaterialTextureDimension Dimension;
		bool bParameter;
		constexpr auto CoordinatesInput() const -> uint32 { return bParameter ? 0 : 1; }
	};

	ENGINE_API auto GetMaterialSampleOutputs(FMaterialExpressionTextureSample Sample)
		-> std::span<const FMaterialSampleOutputDefinition>;

	inline auto MaterialAttributeAllowsImplicitCast(EMaterialProperty Property) -> bool
	{
		return Property != EMaterialProperty::MP_Normal && Property != EMaterialProperty::MP_WorldPositionOffset;
	}
}

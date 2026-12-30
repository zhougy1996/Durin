#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "MaterialExpressionTypes.gen.h"

namespace Durin
{
	inline constexpr uint32 MaterialProgramMaxVertexInterpolators = 8;
	inline constexpr uint32 MaterialProgramMaxNodeInputCount = 16;
	inline constexpr uint32 MaterialProgramMaxDepth = 64;
	inline constexpr uint32 MaterialProgramMaxStringBytes = 16 * 1024;

	DENUM()
	enum class EMaterialProgramValueType : uint8
	{
		Float,
		Float2,
		Float3,
		Float4,
		Texture2D,
		TextureCube,
		MaterialAttributes,
		// The graph builder resolves selectors before value emission.
		StaticBool,
	};

	constexpr auto CanValidCast(EMaterialProgramValueType SourceType,
		EMaterialProgramValueType DestType) -> bool
	{
		using Type = EMaterialProgramValueType;
		return SourceType == DestType || (SourceType <= Type::Float4 && DestType <= Type::Float4
			&& (SourceType == Type::Float || SourceType > DestType));
	}

	// A value is legal in every stage represented by this mask. Both is not an
	// interpolation request: the consuming root still selects one exact stage.
	DENUM()
	enum class EMaterialEvaluationStage : uint8
	{
		None = 0,
		Vertex = 1,
		Pixel = 2,
		Both = 3,
	};

	DENUM()
	enum class EMaterialSpatialKind : uint8
	{
		None,
		Position,
		Direction,
		Normal,
		ScreenCoordinate,
	};

	DENUM()
	enum class EMaterialCoordinateSpace : uint8
	{
		None,
		Object,
		World,
		View,
		Tangent,
		Screen,
	};

	// Numeric shape and the shader stages in which this value can be evaluated.
	struct FMaterialValueSemantics
	{
		EMaterialProgramValueType Type = EMaterialProgramValueType::Float;
		EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both;

		auto operator==(const FMaterialValueSemantics&) const -> bool = default;
	};

	constexpr auto IntersectMaterialStages(
		EMaterialEvaluationStage Left, EMaterialEvaluationStage Right)
		-> EMaterialEvaluationStage
	{
		return static_cast<EMaterialEvaluationStage>(
			static_cast<uint8>(Left) & static_cast<uint8>(Right));
	}

	constexpr auto MaterialStagesContain(
		EMaterialEvaluationStage Mask, EMaterialEvaluationStage Stage) -> bool
	{
		return (static_cast<uint8>(Mask) & static_cast<uint8>(Stage))
			== static_cast<uint8>(Stage);
	}

	ENGINE_API auto IsValidMaterialValueSemantics(
		const FMaterialValueSemantics& Value) -> bool;
	ENGINE_API auto GetMaterialValueSemanticsName(
		const FMaterialValueSemantics& Value) -> std::string;

	DENUM()
	enum class EMaterialTextureReadMode : uint8
	{
		Implicit, Level, Bias, Grad,
	};

	DSTRUCT()
	struct FMaterialProgramLiteral
	{
		GENERATED_BODY()

		DPROPERTY()
		float X = 0.0f;

		DPROPERTY()
		float Y = 0.0f;

		DPROPERTY()
		float Z = 0.0f;

		DPROPERTY()
		float W = 0.0f;

		auto operator==(const FMaterialProgramLiteral&) const -> bool = default;
	};

	// Serialized output identities; retired index 6 must not be reused.
	enum class EMaterialSampleOutput : uint8
	{
		RGBA = 0, RGB = 1, R = 2, G = 3, B = 4, A = 5, Texture = 7,
	};
}

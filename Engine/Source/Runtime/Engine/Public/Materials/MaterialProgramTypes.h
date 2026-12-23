#pragma once

#include "CoreMinimal.h"

#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "Misc/Guid.h"
#include "EngineAPI.h"
#include "Materials/MaterialTypes.h"

#include "MaterialProgramTypes.gen.h"

namespace Durin
{
	struct FMaterialParameterDefinition;
	struct FMaterialProgramValidationResult;
	enum class EMaterialProperty : uint8;

	// Bump when MIR semantics, program identity, or pass contracts invalidate compiled materials.
	inline constexpr uint32 MaterialProgramFormatVersion = 36;

	inline constexpr uint32 MaterialProgramMaxVertexInterpolators = 8;
	inline constexpr uint32 MaterialProgramMaxNodeCount = 256;
	inline constexpr uint32 MaterialProgramMaxLinkCount = 1024;
	inline constexpr uint32 MaterialProgramMaxReferencedParameterCount = 128;
	inline constexpr uint32 MaterialProgramMaxNodeInputCount = 16;
	inline constexpr uint32 MaterialProgramMaxDepth = 64;
	inline constexpr uint32 MaterialProgramMaxDisplayNameBytes = 128;
	inline constexpr uint32 MaterialProgramMaxStringBytes = 16 * 1024;
	inline constexpr uint32 MaterialProgramMaxCanonicalBytes = 1024 * 1024;
	inline constexpr uint32 MaterialProgramMaxDiagnosticCount = 64;
	inline constexpr uint32 MaterialProgramMaxDiagnosticMessageBytes = 512;
	inline constexpr uint32 CurrentMaterialGraphPresentationSchemaVersion = 2;
	inline constexpr int32 MaterialGraphPresentationCoordinateLimit = 1024 * 1024;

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
		// Authoring-only selector value. Normalization must eliminate it.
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


	struct FMaterialTransformPayload
	{
		EMaterialCoordinateSpace Source = EMaterialCoordinateSpace::None;
		EMaterialCoordinateSpace Destination = EMaterialCoordinateSpace::None;
		auto operator==(const FMaterialTransformPayload&) const -> bool = default;
	};

	DENUM()
	enum class EMaterialProperty : uint8
	{
		MP_BaseColor = 0, MP_Normal = 1, MP_Metallic = 2, MP_Roughness = 3,
		MP_AmbientOcclusion = 4, MP_EmissiveColor = 5, MP_Opacity = 6, MP_OpacityMask = 7,
		MP_WorldPositionOffset = 8, MP_Specular = 9, MP_ClearCoat = 10, MP_ClearCoatRoughness = 11,
		MP_Refraction = 12,
		MP_MaterialAttributes = 255,
	};

	ENGINE_API auto GetMaterialSurfaceOutputSemantics(EMaterialProperty Output)
		-> FMaterialValueSemantics;

	DSTRUCT()
	struct FMaterialProgramLink
	{
		GENERATED_BODY()

		DPROPERTY()
		FGuid SourceNodeId;

		DPROPERTY()
		uint8 SourceOutputIndex = 0;

		DPROPERTY()
		FGuid SourceOutputId;

		auto operator==(const FMaterialProgramLink&) const -> bool = default;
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

	DENUM()
	enum class EMaterialInputDefaultKind : uint8
	{
		None,
		Literal,
	};

	// Retained numeric input value. Connections override it without erasing author intent.
	DSTRUCT()
	struct FMaterialInputDefault
	{
		GENERATED_BODY()

		DPROPERTY()
		EMaterialInputDefaultKind Kind = EMaterialInputDefaultKind::None;

		DPROPERTY()
		EMaterialProgramValueType Type = EMaterialProgramValueType::Float;

		DPROPERTY()
		FMaterialProgramLiteral Literal;

		auto operator==(const FMaterialInputDefault&) const -> bool = default;
	};

	// A sample's local coordinates, replaced in full by its connected UV expression.




	// Serialized output identities; retired index 6 must not be reused.
	enum class EMaterialSampleOutput : uint8
	{
		RGBA = 0, RGB = 1, R = 2, G = 3, B = 4, A = 5, Texture = 7,
	};

	struct FMaterialSampleOutputDefinition
	{
		EMaterialSampleOutput Id;
		const char* Name;
		EMaterialProgramValueType Type;
		uint8 FirstComponent = 0;
	};

	// Definitions are in display order, independent of serialized identities.


	DSTRUCT()
	struct FMaterialAttributeValue
	{
		GENERATED_BODY()
		DPROPERTY()
		FGuid AttributeID;
		DPROPERTY()
		FMaterialProgramLink Connection;
		DPROPERTY()
		FMaterialProgramLiteral Literal;
		auto operator==(const FMaterialAttributeValue&) const -> bool = default;
	};
	DSTRUCT()
	struct FMaterialAttributeValues
	{
		GENERATED_BODY()
		DPROPERTY()
		FMaterialProgramLink Attributes;
		DPROPERTY()
		std::vector<FMaterialAttributeValue> Bindings;
		ENGINE_API auto Get(EMaterialProperty Property) -> FMaterialAttributeValue&;
		ENGINE_API auto Get(EMaterialProperty Property) const -> const FMaterialAttributeValue&;
		auto operator==(const FMaterialAttributeValues&) const -> bool = default;
	};

	// Stores one package-persisted editor position for a live material-program node.
	DSTRUCT()
	struct FMaterialGraphNodePresentation
	{
		GENERATED_BODY()

		DPROPERTY()
		FGuid NodeId;

		DPROPERTY()
		int32 X = 0;

		DPROPERTY()
		int32 Y = 0;

		DPROPERTY()
		std::string DisplayName;

		auto operator==(const FMaterialGraphNodePresentation&) const -> bool = default;
	};

	// Owns shared authored graph presentation without participating in shader semantics.
	DSTRUCT()
	struct FMaterialGraphPresentation
	{
		GENERATED_BODY()

		DPROPERTY()
		uint32 SchemaVersion = CurrentMaterialGraphPresentationSchemaVersion;

		DPROPERTY()
		std::vector<FMaterialGraphNodePresentation> Nodes;

		auto operator==(const FMaterialGraphPresentation&) const -> bool = default;
	};

	struct FMaterialStaticBoolValue
	{
		FGuid DeclarationId;
		bool Value = false;
		auto operator<=>(const FMaterialStaticBoolValue&) const = default;
	};

	// Registry-local stage identity within a material map and target.
	struct FMaterialShaderVariant
	{
		std::string ShaderType;
		uint32 PermutationId = 0;
		std::string VertexFactoryType;
		auto operator<=>(const FMaterialShaderVariant&) const = default;
	};
	using FMaterialShaderEntrySet = std::vector<FMaterialShaderVariant>;

	namespace MIR
	{
		// Per-input diagnostic metadata, excluded from shared artifact identity.
		struct FSource
		{
			uint32 ExpressionIndex = 0;
			FGuid NodeId;
			FGuid PortId;
			std::string FunctionAssetPath;
			std::vector<FGuid> CallPath;
			std::optional<uint32> InputIndex;
			std::optional<uint32> UVFieldIndex;
			// Position in the captured source list, assigned during normalization.
			uint32 SourceOrdinal = 0;
		};
	}

	enum class EMaterialProgramDiagnosticLocationKind : uint8
	{
		Program,
		Node,
		Input,
		SurfaceOutput,
	};

	struct FMaterialProgramDiagnostic
	{
		EMaterialProgramDiagnosticLocationKind LocationKind =
			EMaterialProgramDiagnosticLocationKind::Program;
		FGuid NodeId;
		uint32 LocationIndex = 0;
		std::string Message;
		FGuid PortId;
		std::string FunctionAssetPath;
		std::vector<FGuid> CallPath;
		std::optional<uint32> InputIndex;
		std::optional<uint32> UVFieldIndex;
		FGuid AttributeID;

		auto operator==(const FMaterialProgramDiagnostic&) const -> bool = default;
	};

	// Bounded presentation text assembled from compiler messages.
	ENGINE_API auto FormatMaterialProgramDiagnostics(
		std::span<const FMaterialProgramDiagnostic> Diagnostics, std::string_view Fallback = {}) -> std::string;

	struct FMaterialProgramValidationResult
	{
		bool bSucceeded = false;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;

		explicit operator bool() const { return bSucceeded; }
	};

	ENGINE_API auto IsMaterialSurfaceOutputActive(EMaterialProperty Output,
		const FMaterialStaticProperties& Properties) -> bool;

	ENGINE_API auto GetMaterialSurfaceOutputType(EMaterialProperty Output)
		-> EMaterialProgramValueType;
	ENGINE_API auto GetMaterialSurfaceOutputLink(
		FMaterialAttributeValues& Outputs, EMaterialProperty Output)
		-> FMaterialProgramLink&;
	ENGINE_API auto GetMaterialSurfaceOutputLink(
		const FMaterialAttributeValues& Outputs, EMaterialProperty Output)
		-> const FMaterialProgramLink&;
	ENGINE_API auto GetMaterialSurfaceOutputDefault(
		FMaterialAttributeValues& Outputs, EMaterialProperty Output)
		-> FMaterialProgramLiteral&;
	ENGINE_API auto GetMaterialSurfaceOutputDefault(
		const FMaterialAttributeValues& Outputs, EMaterialProperty Output)
		-> const FMaterialProgramLiteral&;
	ENGINE_API auto SanitizeMaterialGraphPresentation(
		const FMaterialGraphPresentation& Presentation,
		std::span<const FGuid> ExpressionIds) -> FMaterialGraphPresentation;
}

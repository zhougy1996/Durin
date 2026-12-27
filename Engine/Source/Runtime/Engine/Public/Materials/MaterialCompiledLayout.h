#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Misc/StringHelper.h"
#include "Materials/MaterialTypes.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	// Material layouts use parameter names. Collection layouts use member GUIDs.
	struct FMaterialFieldKey
	{
		std::variant<FGuid, std::string> Key;
		FMaterialFieldKey() = default;
		FMaterialFieldKey(FGuid Id) : Key(Id) {}
		FMaterialFieldKey(std::string_view Name) : Key(StringUtils::FoldAscii(Name)) {}
		FMaterialFieldKey(const std::string& Name) : FMaterialFieldKey(std::string_view(Name)) {}
		auto GetName() const -> const std::string* { return std::get_if<std::string>(&Key); }
		auto GetCollectionMemberId() const -> FGuid
		{
			const auto* Id = std::get_if<FGuid>(&Key);
			return Id ? *Id : FGuid{};
		}
		auto IsValid() const -> bool
		{
			if (const auto* Name = GetName())
				return !Name->empty() && *Name != "none" && Name->size() <= MaterialMaxParameterTextBytes
					&& Name->find('\0') == std::string::npos;
			return GetCollectionMemberId().IsValid();
		}
		auto ToString() const -> std::string { return GetName() ? *GetName() : GetCollectionMemberId().ToString(); }
		auto operator<=>(const FMaterialFieldKey&) const = default;
	};

	struct FMaterialCompilerParameterDeclaration
	{
		FMaterialFieldKey Id;
		EMaterialParameterType Type = EMaterialParameterType::Scalar;
		EMaterialTextureDimension TextureDimension = EMaterialTextureDimension::Texture2D;

		auto MatchesValue(const FMaterialParameterValue& Value) const -> bool
		{
			return Type == Value.GetType() && (Type != EMaterialParameterType::Texture || TextureDimension == Value.GetTexture().Dimension);
		}
		auto operator==(const FMaterialCompilerParameterDeclaration&) const
			-> bool = default;
	};

	inline constexpr uint32 MaterialRenderMaxResourceCount = 64;
	inline constexpr uint32 MaterialRenderMaxUniformPayloadBytes = 16 * 1024;
	inline constexpr uint32 MaterialUniformHeaderBytes = 16;

	// A queued edit retains the logical identity so a rebind cannot redirect it.
	struct FMaterialInputIndex
	{
		uint32 Index;
		EMaterialParameterType Type;
		FMaterialFieldKey Id;
		auto IsTexture() const -> bool { return Type == EMaterialParameterType::Texture; }
		auto operator==(const FMaterialInputIndex&) const -> bool = default;
	};

	constexpr auto MaterialNumericSize(EMaterialParameterType Type) -> uint32
	{
		switch (Type)
		{
		case EMaterialParameterType::Scalar: return 4;
		case EMaterialParameterType::Vector2: return 8;
		case EMaterialParameterType::Vector: return 12;
		case EMaterialParameterType::Vector4: return 16;
		default: return 0;
		}
	}

	struct FMaterialNumericParameter
	{
		FMaterialFieldKey Id;
		EMaterialParameterType Type;
		auto operator==(const FMaterialNumericParameter&) const -> bool = default;
	};

	struct FMaterialTextureParameter
	{
		FMaterialFieldKey Id;
		uint16 ResourceIndex;
		auto operator==(const FMaterialTextureParameter&) const -> bool = default;
	};

	struct FMaterialRenderLayout
	{
		FMaterialRenderLayoutIdentity Identity;
		uint32 UniformPayloadSize = MaterialUniformHeaderBytes;
		std::vector<EMaterialTextureDimension> Resources;

		auto OutputSlotCount() const -> uint32
		{
			return UniformPayloadSize < MaterialUniformHeaderBytes ? 0 : (UniformPayloadSize - MaterialUniformHeaderBytes) / 16;
		}
		auto operator==(const FMaterialRenderLayout&) const -> bool = default;
	};

	struct FMaterialCollectionField
	{
		FGuid ParameterId;
		EMaterialParameterType Type;
		uint16 CompactIndex;
		uint32 Offset;
		uint32 Size;
		auto operator==(const FMaterialCollectionField&) const -> bool = default;
	};

	struct FMaterialCollectionUniformLayout
	{
		FMaterialRenderLayoutIdentity Identity;
		uint32 UniformPayloadSize = MaterialUniformHeaderBytes;
		std::vector<FMaterialCollectionField> Fields;
		auto operator==(const FMaterialCollectionUniformLayout&) const -> bool = default;
	};

	inline constexpr uint32 MaterialParameterCollectionMaxPerMaterial = 4;
	inline constexpr uint32 CurrentMaterialParameterCollectionSchemaVersion = 1;

	struct FMaterialParameterCollectionLayout
	{
		// Exact top-level asset object path for Cook/runtime default resolution.
		// Transient compiler fixtures may leave this empty.
		std::string AssetPath;
		FGuid CollectionId;
		FMaterialCollectionUniformLayout UniformLayout;
		// Runtime fallback data; intentionally excluded from shader identity.
		FByteBuffer DefaultPayload;
		uint32 SchemaVersion = CurrentMaterialParameterCollectionSchemaVersion;

		auto HasCompatibleSchema(const FMaterialParameterCollectionLayout& Other) const -> bool
		{
			return CollectionId == Other.CollectionId
				&& UniformLayout == Other.UniformLayout
				&& SchemaVersion == Other.SchemaVersion;
		}
		auto operator==(const FMaterialParameterCollectionLayout&) const -> bool = default;
	};

	struct FMaterialParameterCollectionSnapshot
	{
		FMaterialParameterCollectionLayout Layout;
		FByteBuffer Payload;
	};

	inline constexpr uint32 CompiledMaterialRenderLayoutVersion = CurrentMaterialRenderLayoutVersion;
	// Target policy, further clamped to the active device when one is available.
	// Reserves four sampled images, two samplers and five uniform buffers for
	// view/pass controls, lighting, material, geometry and deformation/selection.
	struct FMaterialCompilerResourceLimits
	{
		uint32 SampledImages = 16;
		uint32 Samplers = 16;
		uint32 UniformBuffers = 12;
		uint32 StageResources = 128;
		uint32 UniformBufferBytes = MaterialRenderMaxUniformPayloadBytes;
		auto operator==(const FMaterialCompilerResourceLimits&) const -> bool = default;
	};

	enum class EMaterialLayoutError : uint8
	{
		None,
		InvalidParameter,
		DuplicateParameter,
		InvalidType,
		ResourceLimit,
		InvalidField,
		InvalidIdentity,
		InvalidShaderInterface,
	};

	struct FMaterialLayoutValidationResult
	{
		EMaterialLayoutError Error = EMaterialLayoutError::None;
		FMaterialFieldKey ParameterId;
		uint32 FieldIndex = 0;
		explicit operator bool() const { return Error == EMaterialLayoutError::None; }
	};

	[[nodiscard]] ENGINE_API auto CompileCollectionLayout(
		std::span<const FMaterialCompilerParameterDeclaration> Parameters)
		-> std::expected<FMaterialCollectionUniformLayout, FMaterialLayoutValidationResult>;
	[[nodiscard]] ENGINE_API auto ValidateCollectionLayout(
		const FMaterialCollectionUniformLayout& Layout,
		const FMaterialCompilerResourceLimits& Limits = {}) -> FMaterialLayoutValidationResult;
	ENGINE_API auto GetMaterialLayoutErrorText(EMaterialLayoutError Error) -> std::string_view;
}

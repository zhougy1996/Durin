#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Misc/StringHelper.h"
#include "Materials/MaterialTypes.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	// Shared by PSO precaching and draw submission without retaining a live proxy.
	struct FMaterialPlanningPassIdentity
	{
		FMeshMaterialShaderMapIdentity ShaderMap;
		bool bTwoSided = false;
		bool bIsSky = false;
		EMaterialDepthWritePolicy DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;

		auto operator==(const FMaterialPlanningPassIdentity&) const -> bool = default;
	};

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

	// Describes the transient Engine-to-Renderer material payload protocol.
	enum class EMaterialRenderFieldStorage : uint8
	{
		Uniform,
		Resource,
	};

	enum class EMaterialRenderValueType : uint8
	{
		Scalar,
		Vector3,
		Vector4,
		Texture2D,
		TextureCube,
		Vector2,
	};

	inline constexpr uint32 MaterialRenderMaxFieldCount = 256;
	inline constexpr uint32 MaterialRenderMaxResourceCount = 64;
	inline constexpr uint32 MaterialRenderMaxUniformPayloadBytes = 16 * 1024;

	struct FMaterialRenderField
	{
		// Symbol used to compile and validate the layout.
		FMaterialFieldKey ParameterId;
		EMaterialRenderFieldStorage Storage = EMaterialRenderFieldStorage::Uniform;
		EMaterialRenderValueType Type = EMaterialRenderValueType::Scalar;
		uint16 CompactIndex = 0;
		uint32 Offset = 0;
		uint32 Size = 0;

		auto operator==(const FMaterialRenderField&) const -> bool = default;
	};

	struct FMaterialRenderLayout
	{
		FMaterialRenderLayoutIdentity Identity;
		uint32 UniformPayloadSize = 0;
		uint16 UniformFieldCount = 0;
		uint16 ResourceFieldCount = 0;
		std::vector<FMaterialRenderField> Fields;

		auto operator==(const FMaterialRenderLayout&) const -> bool = default;
	};

	inline constexpr uint32 MaterialParameterCollectionMaxPerMaterial = 4;
	inline constexpr uint32 CurrentMaterialParameterCollectionSchemaVersion = 1;

	struct FMaterialParameterCollectionLayout
	{
		// Exact top-level asset object path for Cook/runtime default resolution.
		// Transient compiler fixtures may leave this empty.
		std::string AssetPath;
		FGuid CollectionId;
		FMaterialRenderLayout UniformLayout;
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
		uint64 Version = 0;
		FByteBuffer Payload;
	};

	inline constexpr uint32 CompiledMaterialRenderLayoutVersion = CurrentMaterialRenderLayoutVersion;
	// Reserved padding keeps authored offsets stable; view/pass controls are separate.
	inline constexpr uint32 MaterialUniformHeaderBytes = 16;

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
		InvalidReflection,
	};

	struct FMaterialLayoutValidationResult
	{
		EMaterialLayoutError Error = EMaterialLayoutError::None;
		FMaterialFieldKey ParameterId;
		uint32 FieldIndex = 0;
		explicit operator bool() const { return Error == EMaterialLayoutError::None; }
	};

	struct FMaterialLayoutBuildResult
	{
		FMaterialLayoutValidationResult Validation;
		FMaterialRenderLayout Layout;
		explicit operator bool() const { return static_cast<bool>(Validation); }
	};

	[[nodiscard]] ENGINE_API auto CompileMaterialLayout(
		std::span<const FMaterialCompilerParameterDeclaration> Parameters,
		const FMaterialCompilerResourceLimits& Limits = {}) -> FMaterialLayoutBuildResult;
	[[nodiscard]] ENGINE_API auto ValidateCompiledMaterialLayout(
		const FMaterialRenderLayout& Layout,
		const FMaterialCompilerResourceLimits& Limits = {}) -> FMaterialLayoutValidationResult;
	ENGINE_API auto GetMaterialLayoutErrorText(EMaterialLayoutError Error) -> std::string_view;
}

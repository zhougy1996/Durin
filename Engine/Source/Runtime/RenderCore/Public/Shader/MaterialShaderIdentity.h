#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "Misc/Guid.h"
#include "RHIDefinitions.h"

namespace Durin
{
	// Stable labels for material keys and cooked archives. Empty means unsupported.
	RENDERCORE_API auto GetMaterialTargetLabel(const FShaderTargetIdentity& Target) -> std::string_view;
	RENDERCORE_API auto ParseMaterialTargetLabel(std::string_view Label) -> std::optional<FShaderTargetIdentity>;

	// The compile target participates in this identity, including for cooked maps.
	struct FMaterialShaderMapId
	{
		FXxHash128 Digest;

		auto IsValid() const -> bool { return !Digest.IsZero(); }
		auto ToString() const -> std::string { return Digest.ToString(); }
		auto operator==(const FMaterialShaderMapId&) const -> bool = default;
		auto operator<(const FMaterialShaderMapId& Other) const -> bool
		{
			return Digest < Other.Digest;
		}
	};

	using FMaterialRenderLayoutVersion = uint32;
	inline constexpr FMaterialRenderLayoutVersion CurrentMaterialRenderLayoutVersion = 6;

	struct FMaterialRenderLayoutIdentity
	{
		FMaterialRenderLayoutVersion Version = CurrentMaterialRenderLayoutVersion;
		FGuid Id;

		auto operator<=>(const FMaterialRenderLayoutIdentity&) const = default;
	};

	template<typename Tag>
	struct TMaterialShaderEnumKey
	{
		uint8 Value = 0;

		constexpr TMaterialShaderEnumKey() = default;
		constexpr explicit TMaterialShaderEnumKey(uint8 InValue) : Value(InValue) {}

		template<typename Enum>
			requires std::is_enum_v<Enum>
		constexpr TMaterialShaderEnumKey(Enum InValue)
			: Value(static_cast<uint8>(InValue))
		{
		}

		template<typename Enum>
			requires std::is_enum_v<Enum>
		constexpr auto operator=(Enum InValue) -> TMaterialShaderEnumKey&
		{
			Value = static_cast<uint8>(InValue);
			return *this;
		}

		constexpr operator uint8() const { return Value; }
		constexpr auto operator==(const TMaterialShaderEnumKey&) const
			-> bool = default;
		auto operator<=>(const TMaterialShaderEnumKey&) const = default;

		template<typename Enum>
			requires std::is_enum_v<Enum>
		friend constexpr auto operator==(
			TMaterialShaderEnumKey Left,
			Enum Right) -> bool
		{
			return Left.Value == static_cast<uint8>(Right);
		}

		template<typename Enum>
			requires std::is_enum_v<Enum>
		friend constexpr auto operator==(
			Enum Left,
			TMaterialShaderEnumKey Right) -> bool
		{
			return Right == Left;
		}
	};

	struct FMaterialShaderBlendModeTag;
	struct FMaterialShaderShadingModelTag;
	using FMaterialShaderBlendModeKey =
		TMaterialShaderEnumKey<FMaterialShaderBlendModeTag>;
	using FMaterialShaderShadingModelKey =
		TMaterialShaderEnumKey<FMaterialShaderShadingModelTag>;

	static_assert(sizeof(FMaterialShaderBlendModeKey) == sizeof(uint8));
	static_assert(sizeof(FMaterialShaderShadingModelKey) == sizeof(uint8));

	struct FMeshMaterialShaderMapIdentity
	{
		FMaterialRenderLayoutIdentity RenderLayout;
		FMaterialShaderMapId ProgramIdentity;
		FMaterialShaderBlendModeKey BlendMode;
		FMaterialShaderShadingModelKey ShadingModel;
		float OpacityMaskThreshold = 0.333f;

		auto operator==(const FMeshMaterialShaderMapIdentity&) const -> bool = default;
	};

	struct FMaterialShaderPermutationIdentity
	{
		FMeshMaterialShaderMapIdentity Material;
		std::string ShaderType;
		std::string EntryPoint;
		FShaderTargetIdentity Target;
		uint32 PermutationId = 0;
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		uint32 PassContractVersion = 0;
		FMaterialRenderLayoutIdentity OutputLayout;

		auto operator==(const FMaterialShaderPermutationIdentity&) const
			-> bool = default;
	};

	struct FMeshMaterialShaderPermutationIdentity
	{
		FMaterialShaderPermutationIdentity Material;
		std::string VertexFactoryType;
		uint32 MeshPassKey = 0;
		uint32 MeshPermutationId = 0;

		auto operator==(const FMeshMaterialShaderPermutationIdentity&) const
			-> bool = default;
	};

	RENDERCORE_API auto GetMaterialShaderIdentityHash(
		const FMaterialShaderPermutationIdentity& Identity) -> FXxHash128;
	RENDERCORE_API auto GetMaterialShaderIdentityHash(
		const FMeshMaterialShaderPermutationIdentity& Identity) -> FXxHash128;
	RENDERCORE_API auto GetMaterialShaderIdentityText(
		const FMaterialShaderPermutationIdentity& Identity) -> std::string;
	RENDERCORE_API auto GetMaterialShaderIdentityText(
		const FMeshMaterialShaderPermutationIdentity& Identity) -> std::string;
	RENDERCORE_API auto MaterialShaderIdentityLess(
		const FMaterialShaderPermutationIdentity& Left,
		const FMaterialShaderPermutationIdentity& Right) -> bool;
	RENDERCORE_API auto MaterialShaderIdentityLess(
		const FMeshMaterialShaderPermutationIdentity& Left,
		const FMeshMaterialShaderPermutationIdentity& Right) -> bool;
}

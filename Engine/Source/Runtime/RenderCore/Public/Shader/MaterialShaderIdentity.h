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
	inline constexpr FMaterialRenderLayoutVersion CurrentMaterialRenderLayoutVersion = 8;

	struct FMaterialRenderLayoutIdentity
	{
		FMaterialRenderLayoutVersion Version = CurrentMaterialRenderLayoutVersion;
		FGuid Id;

		auto operator<=>(const FMaterialRenderLayoutIdentity&) const = default;
	};
}

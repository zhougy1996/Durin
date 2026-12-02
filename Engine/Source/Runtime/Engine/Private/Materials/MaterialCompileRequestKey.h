#pragma once

#include "CoreMinimal.h"
#include "Hash/XxHash.h"

namespace Durin
{
	// Identifies captured compile inputs before translation and source remapping.
	struct FMaterialCompileRequestKey
	{
		FXxHash128 Digest;
		auto IsValid() const -> bool { return !Digest.IsZero(); }
		auto operator==(const FMaterialCompileRequestKey&) const -> bool = default;
	};
}

template<>
struct std::hash<Durin::FMaterialCompileRequestKey>
{
	auto operator()(const Durin::FMaterialCompileRequestKey& Key) const noexcept -> size_t
	{
		return std::hash<Durin::FXxHash128>{}(Key.Digest);
	}
};

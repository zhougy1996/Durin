#pragma once

#include "CoreMinimal.h"

#include "AssetToolsAPI.h"
#include "DObject/AssetPath.h"
#include "Misc/UnifiedError.h"

namespace Durin
{
	// Distinguishes ordinary files from uniquely or ambiguously claimed companions.
	enum class EAssetCompanionOwnershipState : uint8
	{
		Unclaimed,
		Owned,
		Ambiguous,
	};

	// Owned package identities claiming one normalized physical path.
	struct FAssetCompanionOwnership
	{
		EAssetCompanionOwnershipState State =
			EAssetCompanionOwnershipState::Unclaimed;
		std::vector<FPackagePath> Owners;
	};

	// An empty error means the ownership result is valid, including Unclaimed.
	[[nodiscard]] ASSETTOOLS_API auto QueryAssetCompanionOwnership(
		const std::filesystem::path& PhysicalPath,
		FAssetCompanionOwnership& OutOwnership) -> std::optional<UnifiedError::FError>;

} // namespace Durin

#pragma once

#include "CoreMinimal.h"

#include "Asset/LoadErrors.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Publication.h"

#define DURIN_ENGINE_ASSET_INTERNAL 1
#include "Asset/Redirector.h"
#include "Asset/Mutation.h"
#include "Asset/Testing.h"
#undef DURIN_ENGINE_ASSET_INTERNAL

namespace Durin
{
	class FAssetLoadService;
	class FAssetMutationCoordinator;

	// Only failed resolutions have a diagnostic. Callers attach operation-specific context.
	template<typename TResolution>
	auto AssetPathResolutionError(const TResolution& Resolution) -> UnifiedError::FError
	{
		switch (Resolution.State)
		{
		case EAssetPathResolveState::Resolved:
			break;
		case EAssetPathResolveState::ProjectionPending:
			return UnifiedError::FError(AssetLoadErrors::ProjectionPending,
				std::format("Registry projection for package {} is pending synchronization.",
					Resolution.FinalPath.ToString()));
		case EAssetPathResolveState::NotFound:
			return UnifiedError::FError(AssetLoadErrors::NotFound,
				std::format("Asset {} is not present in the registry.", Resolution.RequestedPath.ToString()));
		case EAssetPathResolveState::MissingRedirectTarget:
			return UnifiedError::FError(AssetLoadErrors::NotFound,
				std::format("Asset redirect {} has a missing target {}.", Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString()));
		case EAssetPathResolveState::RedirectCycle:
			return UnifiedError::FError(AssetLoadErrors::CircularDependency,
				std::format("Asset redirect {} contains a cycle at {}.", Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString()));
		case EAssetPathResolveState::RedirectDepthExceeded:
			return UnifiedError::FError(AssetLoadErrors::CircularDependency,
				std::format("Asset redirect {} exceeds the maximum redirect depth at {}.", Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString()));
		case EAssetPathResolveState::UnknownTargetClass:
			return UnifiedError::FError(AssetLoadErrors::UnknownClass,
				std::format("Asset {} resolves to a target with an unavailable reflected class.", Resolution.RequestedPath.ToString()));
		case EAssetPathResolveState::RedirectTypeMismatch:
			return UnifiedError::FError(AssetLoadErrors::TypeMismatch,
				std::format("Asset {} resolves to a target with an incompatible class.", Resolution.RequestedPath.ToString()));
		case EAssetPathResolveState::CorruptRedirector:
			return UnifiedError::FError(PackageReadErrors::CorruptFile,
				std::format("CorruptRedirector: asset {} traverses invalid redirect metadata at {}.", Resolution.RequestedPath.ToString(), Resolution.FinalPath.ToString()));
		}
		return UnifiedError::FError(PackageReadErrors::CorruptFile, "Asset resolution returned an unknown state.");
	}
}

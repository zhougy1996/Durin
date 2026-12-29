#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/CookedAsset.h"
#include "DObject/AssetPath.h"
#include "Hash/XxHash.h"

namespace Durin::AssetPrivate
{
	struct FCookedPackageIdentity
	{
		FXxHash128 Digest;
		EPackageExtension Extension;
	};
	class FCookedPackageIndex
	{
	public:
		explicit FCookedPackageIndex(size_t Count) { Entries.reserve(Count); }

		auto Add(FPackageId Id, const FPackagePath& Path, FCookedPackageIdentity Identity)
			-> std::expected<void, std::string>
		{
			if (!Id.IsValid()) return std::unexpected("Invalid cooked package ID for " + Path.ToString());
			auto [It, Added] = Entries.try_emplace(Id, Path, Identity);
			if (Added) return {};
			if (It->second.Path == Path) return std::unexpected("Duplicate cooked package " + Path.ToString());
			return std::unexpected(std::format("Cooked package ID collision between '{}' and '{}'.",
				It->second.Path.GetView(), Path.GetView()));
		}

		auto Find(const FPackagePath& Path) const -> std::optional<FCookedPackageIdentity>
		{
			const auto It = Entries.find(Path.GetPackageId());
			if (It == Entries.end() || It->second.Path != Path) return {};
			return It->second.Identity;
		}

	private:
		struct FEntry
		{
			FPackagePath Path;
			FCookedPackageIdentity Identity;
		};
		std::unordered_map<FPackageId, FEntry> Entries;
	};

	// Publishes the complete catalog before handing its package identities to the loader.
	auto InitializeCookedAssetRegistry(const FAssetRuntimeConfiguration& Configuration, std::shared_ptr<const FCookedPackageIndex>& OutPackageIndex) -> std::expected<void, Durin::UnifiedError::FError>;
}

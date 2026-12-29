#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/Publication.h"
#include "AssetRegistry/References.h"

namespace Durin::AssetToolsPrivate
{
	// Every requested path has a bucket, including absent targets and targets
	// with no incoming edges. Comparing only the old sources misses new ones.
	inline auto RevalidateReferencers(FAssetReferencerQuery& Expected) -> bool
	{
		if (Expected.Revision != GetAssetCatalogRevision())
		{
			std::vector<FPackagePath> Targets;
			Targets.reserve(Expected.Incoming.size());
			for (const auto& [Target, Edges] : Expected.Incoming) Targets.push_back(Target);
			// For an upstream closure every visited alias is already a target.
			// Any expansion or contraction first changes one of those buckets.
			const auto Current = CaptureAssetReferencers(Targets);
			if (Current.Incoming != Expected.Incoming || Current.Packages != Expected.Packages) return false;
			Expected.Revision = Current.Revision;
		}
		// Fences can change independently of publication.
		for (const auto& [Path, Data] : Expected.Packages)
			if (IsAssetRegistryProjectionFenced(Path)) return false;
		for (const auto& [Target, Edges] : Expected.Incoming)
			if (!Expected.FindExact(Target) && IsAssetRegistryProjectionFenced(Target)) return false;
		return true;
	}
}

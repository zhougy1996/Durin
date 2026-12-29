#pragma once

#include "CoreMinimal.h"

#include "AssetRegistryAPI.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/PackageTypes.h"

namespace Durin
{
	enum class EAssetReferenceKind : uint8
	{
		HardObject,
		SoftObject,
		Redirect
	};

	// Aggregates every asset's redirects. Mixed packages retain hard edges even when
	// an ordinary reference and a redirect share the same destination package.
	template <typename TVisitor>
	auto VisitAssetPackageReferences(const FPackageData& Data, TVisitor&& Visitor) -> void
	{
		const bool bOnlyRedirectors = !Data.TopLevelAssets.empty()
			&& std::ranges::all_of(Data.TopLevelAssets, &FAssetData::IsRedirector);
		for (const FPackagePath& Target : Data.Dependencies)
			if (!bOnlyRedirectors || std::ranges::none_of(Data.TopLevelAssets,
				[&](const FAssetData& Asset) {
					return Asset.RedirectDestination.GetPackagePath() == Target;
				})) Visitor(EAssetReferenceKind::HardObject, Target);
		for (const FPackagePath& Target : Data.SoftDependencies)
			Visitor(EAssetReferenceKind::SoftObject, Target);
		for (const FAssetData& Asset : Data.TopLevelAssets)
			if (Asset.IsRedirector())
				Visitor(EAssetReferenceKind::Redirect, Asset.RedirectDestination.GetPackagePath());
	}

	// Persistent package-level dependency; exact object/property occurrences are transient tooling data.
	struct FAssetPackageReferenceEdge
	{
		FPackagePath SourcePackage;
		EAssetReferenceKind Kind = EAssetReferenceKind::HardObject;
		FPackagePath TargetPath;

		auto operator==(const FAssetPackageReferenceEdge&) const -> bool = default;
	};

	enum class EAssetReferencerScope : uint8 { Direct, UpstreamRedirectors };

	struct FPackageReferenceCounts
	{
		size_t HardDependencies = 0;
		size_t SoftDependencies = 0;
		size_t HardReferencers = 0;
		size_t SoftReferencers = 0;
		size_t RedirectReferencers = 0;
	};

	enum class EAssetReferencerRecords : uint8
	{
		None,
		Targets,
		// Keep every edge. Only hard and redirect edges require source records.
		TargetsAndNonSoftSources,
		TargetsAndSources
	};

	// Incoming includes an empty bucket for each covered target with no referencers.
	// Packages contains only the requested records present at the same revision.
	// Upstream aliases visited during traversal are themselves targets.
	struct FAssetReferencerQuery
	{
		uint64 Revision = 0;
		EAssetReferencerRecords Records = EAssetReferencerRecords::None;
		FAssetPackageMap Packages;
		std::unordered_map<FPackagePath, std::vector<FAssetPackageReferenceEdge>> Incoming;

		auto FindExact(const FPackagePath& Path) const -> const FPackageData*
		{
			const auto It = Packages.find(Path);
			return It == Packages.end() ? nullptr : &It->second;
		}
	};

	// Counts require a registered target. Incoming paths also cover missing targets.
	ASSETREGISTRY_API auto GetPackageReferenceCounts(const FPackagePath& Target)
		-> std::optional<FPackageReferenceCounts>;
	ASSETREGISTRY_API auto GetAssetReferencerPaths(const FPackagePath& Target) -> std::vector<FPackagePath>;
	ASSETREGISTRY_API auto GetAssetReferencers(const FPackagePath& Target)
		-> std::vector<FAssetPackageReferenceEdge>;
	// Advance only if the captured edges, requested records and target absence
	// still agree. Fenced targets and retained packages prevent admission.
	ASSETREGISTRY_API auto RevalidateAssetReferencers(FAssetReferencerQuery& Query) -> bool;
	ASSETREGISTRY_API auto CaptureAssetReferencers(std::span<const FPackagePath> Targets,
		EAssetReferencerRecords Records, EAssetReferencerScope Scope = EAssetReferencerScope::Direct) -> FAssetReferencerQuery;
}

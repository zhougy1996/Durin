#include "Asset/PackageCollection.h"

#include "Asset/Load.h"
#include "AssetLiveLoadGuard.h"
#include "AssetRuntimeStateInternal.h"
#include "CoreGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "PackageLoadTransaction.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto CheckPackageCollectionAllowed() -> std::expected<void, UnifiedError::FError>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!AssetPrivate::FAssetLiveLoadGuard::Check())
			return std::unexpected(AssetPrivate::FAssetLiveLoadGuard::RejectionError("UnloadPackages"));
		if (IsGarbageCollecting())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Cannot unload packages during garbage collection."});
		if (!FAssetRuntimeState::Get().GetLoadService().IsIdle())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "A package load is still in progress."});
		return {};
	}

	auto CollectPackageExports(std::span<const TWeakObjectPtr<DPackage>> Packages) -> FPackageCollectionResult
	{
		FPackageCollectionResult Result;
		Result.Admission = CheckPackageCollectionAllowed();
		if (!Result.Admission) return Result;

		std::unordered_map<FPackagePath, TWeakObjectPtr<DPackage>> Candidates;
		std::vector<TWeakObjectPtr<DObject>> Cleared;
		for (const auto& Weak : Packages)
		{
			auto* Package = Weak.Get();
			if (!Package || !Package->IsAssetPackage()) continue;
			const auto& Path = Package->GetPackagePathIdentity();
			if (FindResidentPackage(Path) != Package || !Candidates.emplace(Path, Weak).second) continue;
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::IncludeUnpublished))
				if (Object->HasAnyObjectFlags(EObjectFlags::Standalone)) Cleared.emplace_back(Object);
		}
		if (Candidates.empty()) return Result;

		for (const auto& Weak : Cleared) Weak.Get()->ClearFlags(EObjectFlags::Standalone);
		Private::CollectGarbageWithPostReachability(EObjectFlags::Standalone, true, [&] {
			for (const auto& Weak : Cleared)
				if (auto* Object = Weak.Get(); Object && Object->HasAnyInternalFlags(EObjectInternalFlags::Reachable))
					Object->SetFlags(EObjectFlags::Standalone);
		});

		for (const auto& [Path, Weak] : Candidates)
			if (Weak.IsValid()) Result.ReferencedPackages.push_back(Path);
			else ++Result.CollectedCount;
		return Result;
	}

	auto FPackageLoadTransaction::Unload() -> std::expected<void, UnifiedError::FError>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		std::erase_if(Packages, [](const auto& Weak) {
			auto* Package = Weak.Get();
			return !Package || Package->IsGraphPrivate();
		});
		// A global collection could also reclaim unsaved siblings. Leave the whole batch for retry.
		for (const auto& Weak : Packages)
			if (auto* Package = Weak.Get(); Package->IsDirty() || Package->IsNewlyCreated())
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Packages have unsaved changes."});

		auto Result = CollectPackageExports(Packages);
		if (!Result.Admission) return std::move(Result.Admission);
		if (!Result.ReferencedPackages.empty())
			return std::unexpected(UnifiedError::FError{AssetLoadErrors::InUse, "Packages remain referenced."});
		Packages.clear();
		return {};
	}
}

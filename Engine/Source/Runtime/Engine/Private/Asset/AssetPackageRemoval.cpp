#include "Asset/AssetWriteErrors.h"
#include "Asset/Load.h"
#include "AssetRegistry/RegistryResult.h"
#include "AssetRegistry/PackageReadInfo.h"
#include "AssetRegistry/Publication.h"
#include "AssetRuntimeStateInternal.h"
#include "Asset/PackageRemoval.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ReferencerInformation.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Function.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Level.h"
#include "Threading/RunnableThread.h"
#include "HAL/PlatformFile.h"

namespace Durin
{
	auto OnPackageDeleted() -> TMulticastDelegate<void(DPackage&)>&
	{
		static TMulticastDelegate<void(DPackage&)> Event;
		return Event;
	}

	namespace
	{
		auto WriteFailure(UnifiedError::FErrorId Code, std::string Message) -> std::expected<void, UnifiedError::FError>
		{ return std::unexpected(UnifiedError::FError{Code, std::move(Message)});
		}
	}

	auto ValidatePackageRemovalReferences(std::span<const FPackagePath> Paths,
		FPackagePath* OutBlockedPackage, std::span<const TStrongObjectPtr<DObject>* const> ExcludedOwners) -> std::expected<void, UnifiedError::FError>
	{
		CheckGameThread();
		if (OutBlockedPackage) *OutBlockedPackage = {};
		std::unordered_set<DPackage*> Packages;
		for (const auto& Path : Paths)
			if (auto* Package = FindResidentPackage(Path)) Packages.insert(Package);
		if (Packages.empty()) return {};
		auto Reject = [&](DPackage& Package, std::string Reason) {
			if (OutBlockedPackage) *OutBlockedPackage = Package.GetPackagePathIdentity();
			return WriteFailure(AssetWriteErrors::InUse, std::move(Reason));
		};
		for (auto* Package : Packages)
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::LiveOnly))
			{
				if (!IsValid(Object)) continue;
				if (const auto* Level = Cast<DLevel>(Object); Level && Level->GetWorld())
					return Reject(*Package, std::format("Level {} is open in a world. Close the level before deleting it.", Object->GetObjectPath()));
				if (Object->HasAnyInternalFlags(EObjectInternalFlags::RootSet))
					return Reject(*Package, std::format("Asset {} contains rooted object {} and cannot be deleted.", Package->GetPackagePath(), Object->GetObjectPath()));
			}
		std::vector<DObject*> Roots(Packages.begin(), Packages.end());
		for (auto* Package : Packages)
		{
			FReferencerInformationList References;
			if (FindObjectReferencers(Package, Roots, References, ExcludedOwners)
				|| !References.ExternalReferences.empty())
				return Reject(*Package, "The deletion is retained by an external live or native owner.");
		}
		return {};
	}

	auto FAssetMutationCoordinator::ValidatePackageRemoval(
		std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>
	{
		if (RuntimeConfiguration.IsCooked())
			return WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be removed.");
		const std::unordered_set<FPackagePath> Selection(Paths.begin(), Paths.end());
		if (Selection.size() != Paths.size())
			return WriteFailure(AssetWriteErrors::InvalidData, "Duplicate package in removal selection.");

		// Release and publication can be called independently. Check both directly
		// against the index without retaining records or copying incoming buckets.
		FPackageSourceReadScope Sources;
		if (Sources.GetRevision() != ExpectedRevision)
			return WriteFailure(AssetWriteErrors::StaleData, "The package catalog changed before removal.");
		for (const auto& Path : Paths)
		{
			const auto It = Expected.find(Path);
			if (It == Expected.end() || It->second.PackagePath != Path || !Sources.Matches(It->second))
				return WriteFailure(AssetWriteErrors::InUse, std::format(
					"Asset {} changed before registry removal.", Path.ToString()));
		}
		for (const auto& Path : Paths)
			if (const auto Source = Sources.FindExternalNonSoftReferencer(Path, Selection))
				return WriteFailure(AssetWriteErrors::InUse, std::format(
					"Asset {} gained external referencer {}.", Path.ToString(), Source->ToString()));
		return {};
	}

	auto FAssetMutationCoordinator::ReleasePackagesForRemoval(
		std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision,
			std::span<const TStrongObjectPtr<DObject>* const> ExcludedOwners, bool bAllowDirty) -> std::expected<void, UnifiedError::FError>
	{
		const auto Validated = ValidatePackageRemoval(Paths, Expected, ExpectedRevision);
		if (!Validated) return Validated;
		std::vector<DPackage*> Packages;
		for (const auto& Path : Paths)
		{
			if (Loader.IsPackageLoading(Path))
				return WriteFailure(AssetWriteErrors::InUse, std::format(
					"Asset {} is currently loading.", Path.ToString()));
			DPackage* Loaded = FindResidentPackage(Path);
			if (!Loaded) continue;
			if (!bAllowDirty && Loaded->IsDirty())
				return WriteFailure(AssetWriteErrors::InUse, std::format(
					"Asset {} has unsaved changes.", Path.ToString()));
			Packages.push_back(Loaded);
		}
		const auto References = ValidatePackageRemovalReferences(Paths, nullptr, ExcludedOwners);
		if (!References) return References;
		for (DPackage* Package : Packages)
		{
			OnPackageDeleted().Broadcast(*Package);
			MarkObjectHierarchyAsGarbage(Package);
			Package->RetireGarbageRegistration();
		}
		if (!Packages.empty()) RequestGarbageCollection();
		return {};
	}

	auto FAssetMutationCoordinator::PublishPackageRemoval(
		std::span<const FPackagePath> Paths, const FAssetPackageMap& Expected, uint64 ExpectedRevision) -> std::expected<void, UnifiedError::FError>
	{
		const auto Validated = ValidatePackageRemoval(Paths, Expected, ExpectedRevision);
		if (!Validated) return Validated;
		for (const auto& Path : Paths)
		{
			const auto& Entry = Expected.at(Path);
			std::error_code Ec;
			const bool bExists = std::filesystem::exists(Entry.PhysicalPath, Ec);
			if (Ec) return std::unexpected(ToError(FFileSystemError{std::format("Failed to inspect: {}.", FFilePath(Entry.PhysicalPath).generic_string()), Ec}));
			if (bExists)
				return WriteFailure(AssetWriteErrors::StaleData, "The removed package file is still present.");
		}
		FAssetRegistryDelta Delta{.ExpectedRevision = ExpectedRevision};
		Delta.Removes.assign_range(Paths);
		Delta.ReferenceInvalidations.assign_range(Paths);
		if (auto Published = PublishAssetRegistryDelta(std::move(Delta)); !Published)
			return std::unexpected(Durin::ToError(Published));
		return {};
	}

}

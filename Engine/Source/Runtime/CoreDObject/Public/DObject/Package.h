#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "Delegates/Delegate.h"
#include "DObject/AssetPath.h"
#include "DObject/Object.h"
#include "DObject/ObjectKey.h"
#include "Hash/XxHash.h"
#include "Misc/UnifiedError.h"
#include "DObject/ObjectPtr.h"
#include "DObject/PackagePersistence.h"
#include "DObject/PackageFlags.h"
#include "DObject/ObjectThumbnail.h"

#include "Package.gen.h"

namespace Durin
{
	class DPackage;
	struct FDObjectItem;
	COREDOBJECT_API auto GetLiveAssetPackages() -> std::vector<DPackage*>;
	// Broadcast on the game thread after a persistent save, including saves of an older edit revision.
	COREDOBJECT_API auto OnPackageSaved() -> TMulticastDelegate<void(DPackage&)>&;
	// Single-package residency, dirty edits and export membership changes supply their package path. Cross-package invalidations pass nullptr.
	COREDOBJECT_API auto OnAssetPackagesChanged() -> TMulticastDelegate<void(const FPackagePath*)>&;
	namespace Private
	{
		struct FObjectPurge;
		COREDOBJECT_API auto NotifyAssetPackageChanged() -> void;
	}

	// Indexes every direct asset export or a module's reflected metadata under one registered path.
	DCLASS(NoClassDefaultObject)
	class DPackage : public DObject
	{
		GENERATED_BODY()
	public:
		COREDOBJECT_API explicit DPackage(const FObjectInitializer& ObjectInitializer);
		COREDOBJECT_API ~DPackage() override;

#if DURIN_WITH_EDITORONLY_DATA
		auto HasThumbnailMap() const -> bool { return ThumbnailMap != nullptr; }
		auto GetThumbnailMap() const -> const FThumbnailMap& { check(ThumbnailMap); return *ThumbnailMap; }
		auto AccessThumbnailMap() -> FThumbnailMap& { check(ThumbnailMap); return *ThumbnailMap; }
		auto SetThumbnailMap(std::unique_ptr<FThumbnailMap> Map) -> void { ThumbnailMap = std::move(Map); }
#endif

		// Persists package files only. Use Engine save entry points for asset publication.
		COREDOBJECT_API auto Save(const FPackageSaveOptions& Options) -> FSavePackageResult;
		COREDOBJECT_API auto SaveAsync(const FPackageSaveOptions& Options) -> Tasks::TTask<FSavePackageResult>;
		// Host lifecycle. Closing admission leaves accepted saves running.
		COREDOBJECT_API static auto OpenAsyncSaves(FAsyncSaveLimits Limits = {}) -> void;
		COREDOBJECT_API static auto CloseAsyncSaves() -> void;
		COREDOBJECT_API static auto PollAsyncSaves() -> void;
		COREDOBJECT_API static auto HasAsyncFileWrites() -> bool;
		// Waits for all disk tasks admitted at entry.
		COREDOBJECT_API static auto WaitForAsyncFileWrites() -> void;
		// Call on the GameThread outside queue callbacks when a GameThread publication may be pending.
		// Reentry during save publication or another drain returns Busy.
		COREDOBJECT_API static auto DrainAsyncSaves(std::optional<UnifiedError::FError>* OutError = nullptr) -> bool;

		// Temporary string spelling shared with compiled-in packages during migration.
		auto GetPackagePath() const -> const std::string& { return RegisteredPath; }
		auto GetPackagePathIdentity() const -> const FPackagePath& { return PackagePath; }
		// Borrowed in name order until export membership, names or reachability change.
		COREDOBJECT_API auto GetTopLevelAssets() const -> std::span<DObject* const>;
		COREDOBJECT_API auto FindTopLevelAsset(FName Name) const -> DObject*;
		COREDOBJECT_API auto IsFullyLoaded() const -> bool;
		COREDOBJECT_API auto RecordDiskExports(FPackageExportSnapshot&& Exports, FXxHash128 MainDigest, EPackageFlags DiskFlags) -> void;
		auto GetDiskImageDigest() const -> FXxHash128 { return DiskImageDigest; }
		COREDOBJECT_API auto HasDiskExport(FObjectKey Key) const -> bool;
		auto GetModificationRevision() const -> uint64 { return ModificationRevision; }
		auto IsDirty() const -> bool { return bDirty; }
		auto IsCanonicalResaveRecommended() const -> bool { return bCanonicalResaveRecommended; }
		auto GetMapAsset() const -> DObject* { return MapAsset && !MapAsset->IsGarbage() ? MapAsset : nullptr; }
		auto ContainsMap() const -> bool { return GetMapAsset() != nullptr; }
		auto GetPreferredExtension() const -> EPackageExtension
		{
			return PackageExtension(GetPackageFlags());
		}
		auto GetPackageFlags() const -> EPackageFlags
		{
			return ContainsMap() ? PackageFlags | EPackageFlags::ContainsMap : PackageFlags;
		}
		auto IsAssetPackage() const -> bool { return EnumHasAnyFlags(PackageFlags, EPackageFlags::Asset); }
		auto GetCppModuleName() const -> FName { return IsCppPackage() ? FName(std::string_view(RegisteredPath).substr(5)) : NAME_None; }
		auto IsCppPackage() const -> bool { return EnumHasAnyFlags(PackageFlags, EPackageFlags::Cpp); }
		auto IsTransientPackage() const -> bool { return EnumHasAnyFlags(PackageFlags, EPackageFlags::Transient); }
		auto IsPlayInEditor() const -> bool { return EnumHasAnyFlags(PackageFlags, EPackageFlags::PlayInEditor); }
		auto SetPlayInEditor(bool bValue) -> void
		{
			if (IsPlayInEditor() == bValue) return;
			Private::NotifyAssetPackageChanged();
			if (bValue) PackageFlags |= EPackageFlags::PlayInEditor;
			else PackageFlags &= ~EPackageFlags::PlayInEditor;
		}
		auto IsNewlyCreated() const -> bool
		{
			return IsAssetPackage()
				&& EnumHasAnyFlags(PackageFlags, EPackageFlags::NewlyCreated);
		}

		// Initialization is one-shot and requires an unparented package with no existing kind.
		COREDOBJECT_API auto InitializeAssetPackage(const FPackagePath& InPath, EPackageFlags Flags = EPackageFlags::None) -> void;
		// Withdraw a garbage-marked asset generation before physical GC.
		// Keeps its diagnostic identity; later destruction cannot remove a replacement.
		COREDOBJECT_API auto RetireGarbageRegistration() -> void;
		// Registration owns the name and resources even before public lookup is enabled.
		COREDOBJECT_API auto OwnsPackageRegistration() const -> bool;
		auto IsGraphPrivate() const -> bool { return bGraphPrivate; }
		auto IsPreparedAssetPackage() const -> bool { return bPrepared; }
		COREDOBJECT_API auto RelocateAssetPackage(const FPackagePath& InPath, ERenameFlags Flags = ERenameFlags::None) -> bool;
		COREDOBJECT_API auto InitializeCppPackage(FName ModuleName) -> void;
		COREDOBJECT_API auto MarkAsNewlyCreated() -> void;
		COREDOBJECT_API auto MarkAsPublished() -> void;
		COREDOBJECT_API auto MarkDirty() -> void;
		COREDOBJECT_API auto SetDirtyFlag(bool bNewDirty) -> void;
		// Restore a transaction checkpoint without recording another package edit.
		COREDOBJECT_API auto RestoreDirtyFlag(bool bNewDirty) -> void;
		// Clear after saving without enrolling the package in an active transaction.
		COREDOBJECT_API auto ClearDirty() -> void;
		auto SetCanonicalResaveRecommended(bool bRecommended) -> void
		{
			bCanonicalResaveRecommended = IsAssetPackage() && bRecommended;
		}

	private:
		auto UpdateDirtyState(bool bNewDirty) -> void;
		auto WriteDirtyFlag(bool bNewDirty) -> void;
		auto RenameRoot(FName Name) -> bool;
		auto CanPublishRootName(const DPackage* Previous) const -> bool;
#if DURIN_WITH_EDITORONLY_DATA
		std::unique_ptr<FThumbnailMap> ThumbnailMap;
#endif
		FName PreparedPublicName;
		bool bGraphPrivate = false;
		bool bPrepared = false;
		// Zero means partial until the next disk image is published.
		mutable uint64 FullyLoadedEpoch = 1;
		auto RetireDiskExport(const FDObjectItem& Item) -> void;
		friend struct Private::FObjectPurge;
		std::vector<FObjectKey> DiskExports;
		FXxHash128 DiskImageDigest{};
		friend COREDOBJECT_API auto PublishNewPackages(std::span<DPackage* const> Packages) -> std::expected<void, UnifiedError::FError>;
		auto CommitPreparedPackageRegistration(DPackage* Previous) noexcept -> void;
		friend class FObjectGraphReplacement;
		friend class FPackageLoadScope;
		// Mounted package identity; invalid only for compiled-in metadata packages.
		FPackagePath PackagePath;

		// Global registry key, including the separate /Cpp/<Module> namespace.
		DPROPERTY()
		std::string RegisteredPath;

		// Non-owning. Zero invalidates the ordered view after a membership change.
		DObject* MapAsset = nullptr;
		mutable std::vector<DObject*> SortedExports;
		mutable uint64 ExportEpoch = 0;

		EPackageFlags PackageFlags = EPackageFlags::None;

		// Tracks unsaved asset-package changes; compiled-in packages never become dirty.
		DPROPERTY(Transient, NonTransactional)
		uint64 ModificationRevision = 0;
		bool bDirty = false;

		// Maintenance state is deliberately independent from authored Dirty state.
		DPROPERTY(Transient)
		bool bCanonicalResaveRecommended = false;

		auto UnregisterTopLevelAsset(DObject* Asset, bool bUnreachable = false) -> void;
		auto RegisterTopLevelAsset(DObject* Asset) -> bool;
		auto NotifyExportsChanged() const -> void;


		friend class DObject;
		friend class FDObjectArray;
		friend COREDOBJECT_API auto StaticConstructObject(const FStaticConstructObjectParameters& Params) -> DObject*;
		friend COREDOBJECT_API auto CreatePreparedPackage(const FPackagePath& Path) -> DPackage*;
		friend COREDOBJECT_API auto GetTransientPackage() -> DPackage*;
	};

	COREDOBJECT_API auto CreatePreparedPackage(const FPackagePath& Path) -> DPackage*;
	namespace PackagePublicationErrors
	{
		inline constexpr UnifiedError::FErrorId InvalidCandidate{"PackagePublication", "InvalidCandidate"};
		inline constexpr UnifiedError::FErrorId Occupied{"PackagePublication", "Occupied"};
	}
	// Publish caller-owned prepared packages together, dirty and newly created.
	// A rejected set remains private and owned by the caller.
	[[nodiscard]] COREDOBJECT_API auto PublishNewPackages(std::span<DPackage* const> Packages) -> std::expected<void, UnifiedError::FError>;
	// Returns the live asset package or creates it if its name is available.
	COREDOBJECT_API auto CreatePackage(const FPackagePath& Path, EPackageFlags Flags = EPackageFlags::None) -> DPackage*;
	COREDOBJECT_API auto FindPackage(std::string_view PackagePath) -> DPackage*;

	inline auto LivePackageExtension(const FPackagePath& Path) -> EPackageExtension
	{
		const auto* Package = FindPackage(Path.GetView());
		return Package ? Package->GetPreferredExtension() : EPackageExtension::Asset;
	}
	COREDOBJECT_API auto FindOrCreateCppPackage(FName ModuleName) -> DPackage*;
	COREDOBJECT_API auto RegisterCompiledInPackage(const char* ModuleName) -> void;
	COREDOBJECT_API auto ProcessRegisteredCppPackages() -> void;
	COREDOBJECT_API auto AttachCoreIntrinsicTypesToCppPackage() -> void;
}

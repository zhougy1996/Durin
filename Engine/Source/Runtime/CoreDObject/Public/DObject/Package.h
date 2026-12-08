#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "Delegates/Delegate.h"
#include "DObject/AssetPath.h"
#include "DObject/Object.h"
#include "DObject/ObjectKey.h"
#include "Hash/XxHash.h"
#include "DObject/ObjectPtr.h"
#include "DObject/PackagePersistence.h"
#include "DObject/ObjectThumbnail.h"

#include "Package.gen.h"

namespace Durin
{
	// Distinguishes persistent asset packages from permanent compiled-in metadata packages.
	enum class EPackageFlags : uint8
	{
		None = 0,
		Asset = 1 << 0,
		Cpp = 1 << 1,
		// The live asset package has not completed its first persistent save.
		NewlyCreated = 1 << 2,
		// Session-only identity; never inferred from a world type or saved to disk.
		PlayInEditor = 1 << 3,
		Transient = 1 << 4,
	};
	ENUM_CLASS_FLAGS(EPackageFlags);

	class DPackage;
	COREDOBJECT_API auto GetLiveAssetPackages() -> std::vector<DPackage*>;
	// Broadcast on the game thread after a persistent save, including saves of an older edit revision.
	COREDOBJECT_API auto OnPackageSaved() -> TMulticastDelegate<void(DPackage&)>&;
	// Single-package residency, dirty edits and export membership changes supply their package path. Cross-package invalidations pass nullptr.
	COREDOBJECT_API auto OnAssetPackagesChanged() -> TMulticastDelegate<void(const FPackagePath*)>&;
	namespace Private
	{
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

		// Persists package files only. Asset publication must use the Engine coordinator.
		COREDOBJECT_API auto Save(const FPackageSaveOptions& Options = {}) -> FPackageWriteResult;
		COREDOBJECT_API static auto HasAsyncFileWrites() -> bool;
		// Waits for all disk tasks admitted at entry.
		COREDOBJECT_API static auto WaitForAsyncFileWrites() -> void;
		// Call on the GameThread outside queue callbacks when a GameThread publication may be pending.
		// Reentry during save publication or another drain returns Busy.
		COREDOBJECT_API static auto DrainAsyncSaves(std::optional<UnifiedError::FError>* OutError = nullptr) -> bool;

		// Temporary string spelling shared with compiled-in packages during migration.
		auto GetPackagePath() const -> const std::string& { return RegisteredPath; }
		auto GetPackagePathIdentity() const -> const FPackagePath& { return PackagePath; }
		COREDOBJECT_API auto UnregisterTopLevelAsset(DObject* Asset) -> void;
		auto GetTopLevelAssets() const -> std::span<DObject* const> { return TopLevelAssets; }
		COREDOBJECT_API auto FindTopLevelAsset(FName Name) const -> DObject*;
		auto IsFullyLoaded() const -> bool { return bFullyLoaded; }
		COREDOBJECT_API auto RecordDiskExports(std::vector<FObjectKey> Exports, FXxHash128 MainDigest) -> void;
		auto GetDiskImageDigest() const -> FXxHash128 { return DiskImageDigest; }
		auto HasDiskExport(const DObject* Object) const -> bool { return std::ranges::binary_search(DiskExports, FObjectKey(Object)); }
		auto MarkPartiallyLoaded() -> void { bFullyLoaded = false; }
		auto IsDirty() const -> bool { return bDirty; }
		auto IsCanonicalResaveRecommended() const -> bool { return bCanonicalResaveRecommended; }
		auto GetPackageFlags() const -> EPackageFlags { return PackageFlags; }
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
		COREDOBJECT_API auto InitializeAssetPackage(const FPackagePath& InPath) -> void;
		// Withdraw a garbage-marked asset generation before physical GC.
		// Keeps its diagnostic identity; later destruction cannot remove a replacement.
		COREDOBJECT_API auto RetireGarbageRegistration() -> void;
		auto IsGraphPrivate() const -> bool { return bGraphPrivate; }
		auto IsPreparedAssetPackage() const -> bool { return bPrepared; }
		COREDOBJECT_API auto RelocateAssetPackage(const FPackagePath& InPath, ERenameFlags Flags = ERenameFlags::None) -> bool;
		COREDOBJECT_API auto InitializeCppPackage(FName ModuleName) -> void;
		COREDOBJECT_API auto MarkAsNewlyCreated() -> void;
		COREDOBJECT_API auto MarkAsPublished() -> void;
		COREDOBJECT_API auto MarkDirty() -> void;
		COREDOBJECT_API auto SetDirtyFlag(bool bNewDirty) -> void;
		// Clear after saving without enrolling the package in an active transaction.
		COREDOBJECT_API auto ClearDirty() -> void;
		auto SetCanonicalResaveRecommended(bool bRecommended) -> void
		{
			bCanonicalResaveRecommended = IsAssetPackage() && bRecommended;
		}

	private:
		auto UpdateDirtyState(bool bNewDirty) -> void;
		auto RenameRoot(FName Name) -> bool;
		auto CanPublishRootName(const DPackage* Previous) const -> bool;
#if DURIN_WITH_EDITORONLY_DATA
		std::unique_ptr<FThumbnailMap> ThumbnailMap;
#endif
		FName PreparedPublicName;
		bool bGraphPrivate = false;
		bool bPrepared = false;
		bool bFullyLoaded = true;
		std::vector<FObjectKey> DiskExports;
		FXxHash128 DiskImageDigest{};
		auto ReservePreparedPackageRegistration() -> bool;
		auto ReleasePreparedPackageRegistration() noexcept -> void;
		auto CommitPreparedPackageRegistration(DPackage* Previous) noexcept -> void;
		friend class FObjectGraphReplacement;
		// Mounted package identity; invalid only for compiled-in metadata packages.
		FPackagePath PackagePath;

		// Global registry key, including the separate /Cpp/<Module> namespace.
		DPROPERTY()
		std::string RegisteredPath;

		// Non-owning index. Garbage marking removes entries before destruction.
		std::vector<DObject*> TopLevelAssets;

		EPackageFlags PackageFlags = EPackageFlags::None;

		// Tracks unsaved asset-package changes; compiled-in packages never become dirty.
		DPROPERTY(Transient, NonTransactional)
		bool bDirty = false;

		// Maintenance state is deliberately independent from authored Dirty state.
		DPROPERTY(Transient)
		bool bCanonicalResaveRecommended = false;

		COREDOBJECT_API auto RegisterTopLevelAsset(DObject* Asset, bool bNotifyRegistration = true) -> bool;


		friend class DObject;
		friend COREDOBJECT_API auto CreatePreparedPackage(const FPackagePath& Path) -> DPackage*;
		friend COREDOBJECT_API auto GetTransientPackage() -> DPackage*;
	};

	COREDOBJECT_API auto CreatePreparedPackage(const FPackagePath& Path) -> DPackage*;
	// Returns the live asset package or creates it if its name is available.
	COREDOBJECT_API auto CreatePackage(const FPackagePath& Path) -> DPackage*;
	COREDOBJECT_API auto FindPackage(std::string_view PackagePath) -> DPackage*;
	COREDOBJECT_API auto FindOrCreateCppPackage(FName ModuleName) -> DPackage*;
	COREDOBJECT_API auto RegisterCompiledInPackage(const char* ModuleName) -> void;
	COREDOBJECT_API auto ProcessRegisteredCppPackages() -> void;
	COREDOBJECT_API auto AttachCoreIntrinsicTypesToCppPackage() -> void;
}

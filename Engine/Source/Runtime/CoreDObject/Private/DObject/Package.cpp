#include "DObject/Internal/ObjectLoading.h"
#include "DObject/Package.h"
#include "DObject/SoftObjectPathServices.h"

#include "DObject/DObjectGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/Class.h"
#include "DObject/Internal/GarbageCollection.h"
#include "DObject/ObjectLifecycle.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Misc/StringHelper.h"
#include "Misc/ITransaction.h"
#include "Profiling/Profiling.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto OnPackageSaved() -> TMulticastDelegate<void(DPackage&)>&
	{
		static TMulticastDelegate<void(DPackage&)> Event;
		return Event;
	}

	auto OnAssetPackagesChanged() -> TMulticastDelegate<void(const FPackagePath*)>& { static TMulticastDelegate<void(const FPackagePath*)> Event; return Event; }
	auto Private::NotifyAssetPackageChanged() -> void { OnAssetPackagesChanged().Broadcast(nullptr); }

	struct FPackageRegistryHash
	{
		auto operator()(std::string_view Value) const noexcept -> size_t
		{
			size_t Hash = 1469598103934665603ull;
			for (const char Character : Value)
				Hash = (Hash ^ static_cast<uint8>(StringUtils::ToLowerAscii(Character)))
					* 1099511628211ull;
			return Hash;
		}
	};

	struct FPackageRegistryEqual
	{
		auto operator()(std::string_view Left, std::string_view Right) const noexcept -> bool
		{
			if (Left.size() != Right.size()) return false;
			for (size_t Index = 0; Index < Left.size(); ++Index)
				if (StringUtils::ToLowerAscii(Left[Index])
					!= StringUtils::ToLowerAscii(Right[Index])) return false;
			return true;
		}
	};

	using FPackageRegistry = std::unordered_map<
		std::string, DPackage*, FPackageRegistryHash, FPackageRegistryEqual>;

	static auto GetPackageRegistry() -> FPackageRegistry&
	{
		static FPackageRegistry Registry;
		return Registry;
	}

	static auto GetPendingCppPackages() -> std::vector<std::string>&
	{
		static std::vector<std::string> Packages;
		return Packages;
	}

	static auto RegisterPackage(DPackage* Package, const std::string& Path) -> void
	{
		auto [It, bInserted] = GetPackageRegistry().emplace(Path, Package);
		check((bInserted || It->second == Package) && "A different package is already registered for this path.");
	}

	static auto IsRootNameAvailable(FName Name, const DPackage* Ignore = nullptr) -> bool
	{
		const auto& Registry = GetPackageRegistry();
		const auto It = Registry.find(Name.ToString());
		return (It == Registry.end() || It->second == Ignore)
			&& GDObjectArray.IsObjectNameAvailable(nullptr, Name, Ignore);
	}

	DPackage::DPackage(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		if (!GetOuter())
		{
			const std::string Name = GetName();
			requiref(FPackagePath::IsValidPackageName(Name), "Invalid root package name '{}'.", Name);
			requiref(IsRootNameAvailable(FName(Name), this), "Root package name '{}' is occupied.", Name);
		}
	}

	DPackage::~DPackage()
	{
		if (!RegisteredPath.empty())
		{
			auto It = GetPackageRegistry().find(RegisteredPath);
			if (It != GetPackageRegistry().end() && It->second == this)
			{
				GetPackageRegistry().erase(It);
				if (!bGraphPrivate && IsAssetPackage()) OnAssetPackagesChanged().Broadcast(&PackagePath);
			}
		}
	}

	auto DPackage::InitializeAssetPackage(const FPackagePath& InPath, EPackageFlags Flags) -> void
	{
		check(GetOuter() == nullptr);
		check(PackageFlags == EPackageFlags::None);
		require(InPath.IsValid());
		const FName PublicName(InPath.GetView());
		require(IsRootNameAvailable(PublicName, this));
		GDObjectArray.UpdateObjectIdentity(this, nullptr, PublicName);
		PackagePath = InPath;
		RegisteredPath = InPath.ToString();
		require(Flags == EPackageFlags::None || Flags == EPackageFlags::CookGenerated);
		PackageFlags = EPackageFlags::Asset | Flags;
		RegisterPackage(this, RegisteredPath);
		if (!bGraphPrivate && IsAssetPackage()) OnAssetPackagesChanged().Broadcast(&PackagePath);
	}

	auto DPackage::OwnsPackageRegistration() const -> bool
	{
		if (!Private::IsObjectOwnerThread() || RegisteredPath.empty()) return false;
		const auto It = GetPackageRegistry().find(RegisteredPath);
		return It != GetPackageRegistry().end() && It->second == this;
	}

	auto DPackage::RetireGarbageRegistration() -> void
	{
		require(IsAssetPackage() && IsGarbage());
		GDObjectArray.UpdateObjectIdentity(this, nullptr, MakeUniqueObjectName(nullptr, StaticClass(), "/Temp/RetiredPackage"));
		auto It = GetPackageRegistry().find(RegisteredPath);
		if (It != GetPackageRegistry().end() && It->second == this) GetPackageRegistry().erase(It);
		if (!std::exchange(bGraphPrivate, true)) OnAssetPackagesChanged().Broadcast(&PackagePath);
		Durin::Private::InvalidateSoftObjectCaches();
	}

	auto DPackage::RelocateAssetPackage(const FPackagePath& InPath, ERenameFlags Flags) -> bool
	{
		if (!InPath.IsValid() || !IsAssetPackage() || bGraphPrivate) return false;
		std::string NewPath = InPath.ToString();
		if (NewPath == RegisteredPath) return true;
		auto& Registry = GetPackageRegistry();
		const FName NewName(NewPath);
		if (!IsRootNameAvailable(NewName, this)) return false;
		auto Old = Registry.find(RegisteredPath);
		if (Old == Registry.end() || Old->second != this) return false;
		if (Registry.emplace(NewPath, this).second) Registry.erase(RegisteredPath);
		GDObjectArray.UpdateObjectIdentity(this, nullptr, NewName);
		PackagePath = InPath;
		RegisteredPath = std::move(NewPath);
		Durin::Private::InvalidateSoftObjectCaches();
		if (!EnumHasAnyFlags(Flags, ERenameFlags::DoNotDirty)) UpdateDirtyState(true);
		Private::NotifyAssetPackageChanged();
		return true;
	}

	auto DPackage::RenameRoot(FName Name) -> bool
	{
		if (GetName() == Name.ToString()) return true;
		Name = FName(Name.ToString());
		if (!FPackagePath::IsValidPackageName(Name.ToString()) || !IsRootNameAvailable(Name, this)) return false;
		if (IsAssetPackage())
		{
			FPackagePath Path;
			return FPackagePath::TryCreate(Name.ToString(), Path) && RelocateAssetPackage(Path, ERenameFlags::DoNotDirty);
		}
		if (!RegisteredPath.empty()) return false;
		GDObjectArray.UpdateObjectIdentity(this, nullptr, Name);
		Private::InvalidateSoftObjectCaches();
		return true;
	}

	auto CreatePreparedPackage(const FPackagePath& Path) -> DPackage*
	{
		if (!Path.IsValid()) return nullptr;
		auto* Package = NewObject<DPackage>(nullptr, MakeUniqueObjectName(nullptr, DPackage::StaticClass(), "/Temp/PreparedPackage"));
		Package->PackagePath = Path;
		Package->RegisteredPath = Path.ToString();
		Package->PreparedPublicName = FName(Path.GetView());
		Package->PackageFlags = EPackageFlags::Asset;
		Package->bGraphPrivate = true;
		Package->bPrepared = true;
		return Package;
	}

	auto DPackage::CanPublishRootName(const DPackage* Previous) const -> bool
	{
		return GDObjectArray.IsObjectNameAvailable(nullptr, PreparedPublicName, Previous);
	}

	auto PublishNewPackages(std::span<DPackage* const> Packages) -> std::expected<void, UnifiedError::FError>
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Package.PublishNew");
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (Packages.empty()) return {};

		// The registry itself detects duplicate and case-equivalent paths.
		// FindPackage hides private entries. No callbacks run until the whole
		// set owns its names and all roots have switched to their public names.
		struct FReservations
		{
			std::span<DPackage* const> Input;
			size_t Count = 0;
			~FReservations()
			{
				for (auto* Package : Input.first(Count))
					GetPackageRegistry().erase(Package->GetPackagePath());
			}
		} Reserved{Packages};
		for (auto* Package : Packages)
		{
			if (!IsValid(Package) || !Package->IsPreparedAssetPackage() || !Package->IsGraphPrivate() || !Package->IsAssetPackage())
				return std::unexpected(UnifiedError::FError{PackagePublicationErrors::InvalidCandidate, "Expected a private prepared asset package."});
			if (!Package->CanPublishRootName(nullptr) || !GetPackageRegistry().emplace(Package->RegisteredPath, Package).second)
				return std::unexpected(UnifiedError::FError{PackagePublicationErrors::Occupied, "Package path occupied: " + Package->RegisteredPath});
			++Reserved.Count;
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::IncludeUnpublished, true))
				if (!IsValid(Object) || Object->IsTemplateObject())
					return std::unexpected(UnifiedError::FError{PackagePublicationErrors::InvalidCandidate, "Invalid object in " + Package->RegisteredPath});
		}

		// Notifications may reenter the caller and change its selection.
		std::vector<FPackagePath> Changed;
		Changed.reserve(Packages.size());
		for (auto* Package : Packages) Changed.push_back(Package->GetPackagePathIdentity());
		for (auto* Package : Packages)
		{
			Package->MarkAsNewlyCreated();
			Package->MarkDirty();
			Package->CommitPreparedPackageRegistration(nullptr);
		}
		Reserved.Count = 0;
		Private::InvalidateSoftObjectCaches();
		for (const auto& Path : Changed) OnAssetPackagesChanged().Broadcast(&Path);
		return {};
	}

	auto DPackage::CommitPreparedPackageRegistration(DPackage* Previous) noexcept -> void
	{
		auto It = GetPackageRegistry().find(RegisteredPath);
		require(bPrepared && It != GetPackageRegistry().end() && It->second == (Previous ? Previous : this));
		It->second = this;
		if (Previous)
		{
			GDObjectArray.UpdateObjectIdentity(Previous, nullptr, GetFName());
			Previous->bGraphPrivate = true;
		}
		GDObjectArray.UpdateObjectIdentity(this, nullptr, PreparedPublicName);
		bGraphPrivate = false;
		bPrepared = false;
	}

	auto DPackage::InitializeCppPackage(FName ModuleName) -> void
	{
		check(GetOuter() == nullptr);
		check(PackageFlags == EPackageFlags::None);
		check(!ModuleName.IsNone());
		RegisteredPath = "/Cpp/" + ModuleName.ToString();
		require(GetFName() == FName(RegisteredPath) && IsRootNameAvailable(GetFName(), this));
		PackageFlags = EPackageFlags::Cpp;
		RegisterPackage(this, RegisteredPath);
	}

	auto DPackage::MarkAsNewlyCreated() -> void
	{
		if (IsAssetPackage()) PackageFlags |= EPackageFlags::NewlyCreated;
	}

	// Immutable after construction. In multi-entry tables an empty bucket terminates a miss, so
	// insertion and lookup use the same probe and need no tombstones.
	static auto FindExportBucket(std::span<const FObjectKey> Keys, FObjectKey Key) -> size_t
	{
		if (Keys.size() == 1) return 0;
		size_t Index = Key.GetHash() % Keys.size();
		while (!Keys[Index].IsNull() && Keys[Index] != Key)
			if (++Index == Keys.size()) Index = 0;
		return Index;
	}

	FPackageExportSnapshot::FPackageExportSnapshot(std::span<DObject* const> Objects)
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		Revision = GDObjectArray.GetRevision();
		ReachabilityEpoch = GDObjectArray.ReachabilityEpoch;
		if (Objects.empty()) return;
		// Odd capacity keeps consecutive slot indices distinct even with equal
		// serials in the low 32 bits. Keep the table at most two thirds full.
		const size_t Count = Objects.size();
		const size_t Capacity = (Count + (Count + 1) / 2) | size_t{1};
		Keys.resize(Count == 1 ? 1 : Capacity);
		for (auto* Object : Objects)
		{
			const auto* Item = GDObjectArray.FindSlot(Object);
			if (!Item)
			{
				ReachabilityEpoch = 0;
				continue;
			}
			const auto Key = FDObjectArray::MakeKey(*Item);
			Keys[FindExportBucket(Keys, Key)] = Key;
			if (!GDObjectArray.IsLive(*Item)) Revision = 0;
		}
	}

	auto DPackage::HasDiskExport(FObjectKey Key) const -> bool
	{
		return !Key.IsNull() && !DiskExports.empty() && DiskExports[FindExportBucket(DiskExports, Key)] == Key;
	}

	auto DPackage::RecordDiskExports(FPackageExportSnapshot&& Exports, FXxHash128 MainDigest, EPackageFlags DiskFlags) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		DiskExports = std::move(Exports.Keys);
		DiskImageDigest = MainDigest;
		PackageFlags = (PackageFlags & ~EPackageFlags::CookGenerated) | (DiskFlags & EPackageFlags::CookGenerated);
		const uint64 Epoch = GDObjectArray.ReachabilityEpoch;
		// A detached write may span collection, object replacement or revival.
		FullyLoadedEpoch = Exports.ReachabilityEpoch ? Epoch : 0;
		if (!FullyLoadedEpoch || (Exports.Revision == GDObjectArray.GetRevision() && Exports.ReachabilityEpoch == Epoch)) return;
		for (auto Key : DiskExports)
		{
			if (Key.IsNull()) continue;
			const auto* Item = GDObjectArray.FindSlot(Key);
			if (!Item || !GDObjectArray.IsLive(*Item))
			{
				FullyLoadedEpoch = 0;
				break;
			}
		}
	}

	auto DPackage::MarkAsPublished() -> void
	{
		PackageFlags &= ~EPackageFlags::NewlyCreated;
	}

	auto DPackage::MarkDirty() -> void
	{
		if (!IsAssetPackage()) return;
		UpdateDirtyState(true);
		if (!bGraphPrivate) OnAssetPackagesChanged().Broadcast(&PackagePath);
	}

	auto DPackage::SetDirtyFlag(bool bNewDirty) -> void
	{
		if (!IsAssetPackage()) return;
		const bool bChanged = bDirty != bNewDirty;
		UpdateDirtyState(bNewDirty);
		if (bChanged && !bGraphPrivate) OnAssetPackagesChanged().Broadcast(&PackagePath);
	}

	auto DPackage::UpdateDirtyState(bool bNewDirty) -> void
	{
		if (bDirty != bNewDirty && GUndo && !bGraphPrivate && !IsPlayInEditor() && !HasAnyObjectFlags(EObjectFlags::Transient))
		{
			SetFlags(EObjectFlags::Transactional);
			GUndo->SaveObject(this);
		}
		WriteDirtyFlag(bNewDirty);
	}

	auto DPackage::RestoreDirtyFlag(bool bNewDirty) -> void
	{
		if (!IsAssetPackage()) return;
		// A restored dirty package may have changed contents even if the bit stays set.
		const bool bNotify = bDirty || bNewDirty;
		WriteDirtyFlag(bNewDirty);
		if (bNotify && !bGraphPrivate) OnAssetPackagesChanged().Broadcast(&PackagePath);
	}

	auto DPackage::WriteDirtyFlag(bool bNewDirty) -> void
	{
		// Repeated edits and transaction replay can change content without toggling Dirty.
		++ModificationRevision;
		bDirty = bNewDirty;
	}

	auto DPackage::ClearDirty() -> void
	{
		bDirty = false;
	}

	auto DPackage::GetTopLevelAssets() const -> std::span<DObject* const>
	{
		if (!IsAssetPackage()) return {};
		const uint64 Epoch = GDObjectArray.ReachabilityEpoch;
		if (ExportEpoch == Epoch) return SortedExports;
		if (!ExportEpoch)
		{
			SortedExports.clear();
			for (auto* Child : GDObjectArray.ChildrenOf(this))
				if (!Child->HasAnyObjectFlags(DObject::NonExportFlags) && !Child->IsGarbage()) SortedExports.push_back(Child);
			std::ranges::sort(SortedExports, [](FName A, FName B) {
				if (!A.HasNumber() && !B.HasNumber()) return A.GetPlainNameView() < B.GetPlainNameView();
				return A.ToString() < B.ToString();
			}, &DObject::GetFName);
		}
		else if (Private::IsObjectRetirementPending())
		{
			// Mark closure can only hide exports. Compact once, preserving name order.
			// After retirement, every affected view has already been invalidated.
			std::erase_if(SortedExports, [](const DObject* Asset) { return Asset->IsGarbage(); });
		}
		ExportEpoch = Epoch;
		return SortedExports;
	}

	auto DPackage::IsFullyLoaded() const -> bool
	{
		const uint64 Epoch = GDObjectArray.ReachabilityEpoch;
		if (!FullyLoadedEpoch) return false;
		if (FullyLoadedEpoch == Epoch || DiskExports.empty()) return true;
		if (!Private::IsObjectRetirementPending())
		{
			FullyLoadedEpoch = Epoch;
			return true;
		}

		// Only a query ahead of retirement needs to inspect the closed mark.
		// Explicit deletion and moving an export are edits, not lost residency.
		for (const auto Key : DiskExports)
		{
			if (Key.IsNull()) continue;
			const auto* Item = GDObjectArray.FindSlot(Key);
			if (!Item) continue;
			const auto Flags = GDObjectArray.GetInternalFlags(*Item);
			if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Unreachable)
				&& !EnumHasAnyFlags(Flags, EObjectInternalFlags::Garbage) && Item->Object->GetPackage() == this)
			{
				FullyLoadedEpoch = 0;
				return false;
			}
		}
		FullyLoadedEpoch = Epoch;
		return true;
	}

	auto DPackage::RetireDiskExport(const FDObjectItem& Item) -> void
	{
		// A checked image already accounts for all losses in this closed mark.
		if (!FullyLoadedEpoch || FullyLoadedEpoch == GDObjectArray.ReachabilityEpoch || DiskExports.empty()) return;
		if (HasDiskExport(FDObjectArray::MakeKey(Item))) FullyLoadedEpoch = 0;
	}

	auto DPackage::FindTopLevelAsset(FName Name) const -> DObject*
	{
		auto* Object = GDObjectArray.FindObjectWithOuter(this, Name, EObjectQueryScope::IncludeUnpublished);
		return Object && Object->GetExportPackage() == this ? Object : nullptr;
	}

	auto DPackage::RegisterTopLevelAsset(DObject* InAsset) -> bool
	{
		check(InAsset && InAsset->GetExportPackage() == this);
		if (InAsset->GetFName().IsNone() || !GDObjectArray.IsObjectNameAvailable(this, InAsset->GetFName(), InAsset)) return false;
		if (InAsset->IsMapAsset())
		{
			if (ContainsMap()) return false;
			MapAsset = InAsset;
		}
		ExportEpoch = 0;
		return true;
	}

	auto DPackage::UnregisterTopLevelAsset(DObject* InAsset, bool bUnreachable) -> void
	{
		if (MapAsset == InAsset) MapAsset = nullptr;
		// A view read since mark closure already excludes every retiring object.
		if (!bUnreachable || ExportEpoch != GDObjectArray.ReachabilityEpoch) ExportEpoch = 0;
	}

	auto DPackage::NotifyExportsChanged() const -> void
	{
		if (!bGraphPrivate) OnAssetPackagesChanged().Broadcast(&PackagePath);
	}

	auto GetLiveAssetPackages() -> std::vector<DPackage*>
	{
		if (!Private::IsObjectOwnerThread()) return {};
		std::vector<DPackage*> Result;
		for (const auto& [Path, Package] : GetPackageRegistry())
			if (Package->IsAssetPackage() && !Package->IsGraphPrivate() && !Package->IsGarbage()) Result.push_back(Package);
		return Result;
	}

	auto GetTransientPackage() -> DPackage*
	{
		static DPackage* const Package = [] {
			auto* Result = NewObject<DPackage>(nullptr, "/Engine/Transient", EObjectFlags::Transient);
			Result->PackageFlags = EPackageFlags::Transient;
			Result->RegisteredPath = Result->GetName();
			RegisterPackage(Result, Result->RegisteredPath);
			AddToRoot(Result);
			return Result;
		}();
		return Package;
	}

	auto Private::GetTransientPackageAsObject() -> DObject*
	{
		return GetTransientPackage();
	}

	auto CreatePackage(const FPackagePath& Path, EPackageFlags Flags) -> DPackage*
	{
		if (!Path.IsValid() || (Flags != EPackageFlags::None && Flags != EPackageFlags::CookGenerated)) return nullptr;
		if (!Private::IsObjectOwnerThread() || FPackageLoadScope::IsClaimed(Path)) return nullptr;
		if (auto* Existing = FindPackage(Path.GetView()))
			return Flags == EPackageFlags::None && Existing->IsAssetPackage() && !Existing->IsGarbage() ? Existing : nullptr;
		if (!IsRootNameAvailable(FName(Path.GetView()))) return nullptr;

		DPackage* Package = NewObject<DPackage>(
			nullptr, FName(Path.GetView()));
		Package->InitializeAssetPackage(Path, Flags);
		return Package;
	}

	auto FindPackage(std::string_view PackagePath) -> DPackage*
	{
		if (!Private::IsObjectOwnerThread()) return nullptr;
		auto It = GetPackageRegistry().find(std::string(PackagePath));
		return It == GetPackageRegistry().end() || It->second->IsGraphPrivate() ? nullptr : It->second;
	}

	auto FindOrCreateCppPackage(FName ModuleName) -> DPackage*
	{
		const std::string Path = "/Cpp/" + ModuleName.ToString();
		if (DPackage* Existing = FindPackage(Path))
		{
			check(Existing->IsCppPackage() && "Package path is already used by a non-C++ package.");
			return Existing;
		}

		DPackage* Package = NewObject<DPackage>(nullptr, FName(Path));
		Package->InitializeCppPackage(ModuleName);
		AddToRoot(Package);
		return Package;
	}

	auto RegisterCompiledInPackage(const char* ModuleName) -> void
	{
		check(ModuleName && ModuleName[0] != '\0');
		for (const std::string& Existing : GetPendingCppPackages()) if (Existing == ModuleName) return;
		GetPendingCppPackages().emplace_back(ModuleName);
	}

	auto ProcessRegisteredCppPackages() -> void
	{
		for (const std::string& ModuleName : GetPendingCppPackages()) FindOrCreateCppPackage(FName(ModuleName));
		GetPendingCppPackages().clear();
	}

	auto AttachCoreIntrinsicTypesToCppPackage() -> void
	{
		DPackage* CorePackage = FindOrCreateCppPackage("CoreDObject");
		const std::pair<DClass*, FName> IntrinsicClasses[] = {
			{DObject::StaticClass(), FName("Durin::DObject")},
			{DType::StaticClass(), FName("Durin::DType")},
			{DStructBase::StaticClass(), FName("Durin::DStructBase")},
			{DClass::StaticClass(), FName("Durin::DClass")},
			{DStruct::StaticClass(), FName("Durin::DStruct")},
			{DEnum::StaticClass(), FName("Durin::DEnum")}
		};
		for (const auto& [Class, QualifiedName] : IntrinsicClasses)
		{
			DObjectForceRegistration(Class);
			Class->SetQualifiedName(QualifiedName);
		}
		for (auto* Object : GDObjectArray.GetObjectsOfClass<DType>(EObjectQueryScope::IncludeTemplates))
		{
			if (Object->GetOuter() == nullptr && EnumHasAnyFlags(Object->GetObjectFlags(), EObjectFlags::Intrinsic))
			{
				Object->SetOuterPrivate(CorePackage);
			}
		}
	}
}

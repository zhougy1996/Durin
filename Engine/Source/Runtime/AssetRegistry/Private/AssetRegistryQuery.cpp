#include "AssetRegistryStateInternal.h"
#include "Misc/PackageFilePath.h"
#include "AssetRegistryScanInternal.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/ObjectKey.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Package.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	auto IsMapAssetClass(std::string_view Name) -> std::optional<bool>
	{
		if (Name == "Durin::DWorld") return true;
		// Worker scans use persisted flags. Reflected project types are registered on GameThread.
		if (GIsGameThreadIdInitialized && !IsInGameThread()) return std::nullopt;
		const auto* Class = FindClassByQualifiedName(FName(Name));
		const auto* World = FindClassByQualifiedName("Durin::DWorld");
		if (!Class || !World) return std::nullopt;
		return Class->IsChildOf(World);
	}

	auto FAssetData::IsMapAsset() const -> bool
	{
		return GetStandaloneExtension() == EPackageExtension::Map;
	}

	namespace
	{
		auto PackageFilename(const FPackagePath& Path) -> std::string
		{
			const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetView());
			if (!Resolved) return {};
			return PackageFiles::ExistingOrDestination(Resolved->PhysicalPath, LivePackageExtension(Path)).value_or(std::filesystem::path{}).generic_string();
		}

		auto ReadLiveAsset(DObject& Asset) -> FAssetData
		{
			FAssetData Data;
			require(FTopLevelAssetPath::TryCreate(Asset.GetObjectPath(), Data.AssetPath));
			Data.AssetClassName = Asset.GetClass()->GetQualifiedName().ToString();
			Data.PrimaryAssetId = Asset.GetPrimaryAssetId();
			Data.AssetBundleData = Asset.GetAssetBundleData();
			Asset.GetAssetRegistryTags(FAssetRegistryTagsContext(Data.TagsAndValues));
			if (Data.AssetClassName == "Durin::DAssetRedirector")
			{
				const auto* Property = static_cast<FObjectProperty*>(Asset.GetClass()->FindPropertyByName("DestinationObject"));
				if (auto* Target = Property->GetObjectPropertyValue(&Asset))
					require(FSoftObjectPath::TryCreate(Target->GetObjectPath(), Data.RedirectDestination));
			}
			return Data;
		}

		auto DiskUpdatedDelegate() -> FAssetUpdatedEvent&
		{
			static FAssetUpdatedEvent Event;
			return Event;
		}

		// The asset runtime can close publication before the first metadata query.
		struct FQueryPublicationState
		{
			std::mutex Mutex;
			Tasks::FTask QueuedTask;
			bool bEnabled = true;
		};

		auto GetPublicationState() -> FQueryPublicationState&
		{
			static FQueryPublicationState State;
			return State;
		}

		// Value metadata and stable, non-owning identities only. Residency stays in CoreDObject.
		struct FAssetQueryState
		{
			struct FPendingChanges
			{
				std::vector<FAssetData> RescannedAssets;
				bool bScanAllPackages = false;
				FContentChangeBatch Catalog;
				std::unordered_set<FPackagePath> EditedPackages;
			};
			FPendingChanges Pending{.bScanAllPackages = true, .Catalog = {.bFullRefresh = true}};
			std::atomic_bool Dirty = true;
			auto SchedulePublicationLocked() -> void
			{
				Dirty = true;
				auto& Publication = GetPublicationState();
				if (Publication.bEnabled && IsTaskSchedulerRunning() && IsGameThreadAcceptingTasks() && !Publication.QueuedTask.IsValid())
				{
					Publication.QueuedTask = Tasks::Launch("AssetRegistry.QueryEvents", [this] {
						{
							auto& Publication = GetPublicationState();
							std::lock_guard Lock(Publication.Mutex);
							Publication.QueuedTask = {};
						}
						Synchronize();
					}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
				}
			}
			FDelegateHandle PackagesChanged, CatalogChanged, MountsChanged;
			FAssetQueryState()
			{
				MountsChanged = FMountPaths::OnMountPointsChanged().AddLambda([this] {
					std::lock_guard Lock(GetPublicationState().Mutex);
					Pending.Catalog.bFullRefresh = true;
					Pending.bScanAllPackages = true;
					SchedulePublicationLocked();
				});
				PackagesChanged = OnAssetPackagesChanged().AddLambda([this](const FPackagePath* Path) {
					std::lock_guard Lock(GetPublicationState().Mutex);
					if (Path) Pending.EditedPackages.insert(*Path);
					else Pending.bScanAllPackages = true;
					SchedulePublicationLocked();
				});
				CatalogChanged = OnAssetCatalogChanged().AddLambda([this](const FContentChangeBatch& Batch) {
					std::lock_guard Lock(GetPublicationState().Mutex);
					if (!Pending.Catalog.ToRevision) Pending.Catalog.FromRevision = Batch.FromRevision;
					else if (Pending.Catalog.ToRevision != Batch.FromRevision) Pending.bScanAllPackages = true;
					Pending.Catalog.ToRevision = Batch.ToRevision;
					Pending.Catalog.bFullRefresh |= Batch.bFullRefresh;
					Pending.Catalog.Changes.insert(Pending.Catalog.Changes.end(), Batch.Changes.begin(), Batch.Changes.end());
					SchedulePublicationLocked();
				});
			}
			~FAssetQueryState()
			{
				FMountPaths::OnMountPointsChanged().Remove(MountsChanged);
				OnAssetPackagesChanged().Remove(PackagesChanged);
				OnAssetCatalogChanged().Remove(CatalogChanged);
			}
			FAssetQuerySnapshot Snapshot;
			uint64 DiskRevision = 0;
			std::unordered_map<FObjectKey, FAssetData> Live;
			using FPackageExports = std::unordered_map<FTopLevelAssetPath, FObjectKey>;
			std::unordered_map<FPackagePath, FPackageExports> LivePackages;
			struct FQueryPublication
			{
				FContentChangeBatch Batch;
				std::vector<FAssetData> Updated;
				std::vector<FAssetData> Rescanned;
			};
			FAssetUpdatedEvent AssetUpdated;
			std::vector<FQueryPublication> PendingEvents;
			bool Publishing = false;

			auto Publish(FQueryPublication Event) -> void
			{
				if (Event.Batch.Changes.empty() && !Event.Batch.bFullRefresh && Event.Rescanned.empty()) return;
				PendingEvents.push_back(std::move(Event));
				if (!Publishing)
				{
					Publishing = true;
					struct FGuard { bool& Flag; ~FGuard() { Flag = false; } } Guard{Publishing};
					while (!PendingEvents.empty())
					{
						auto Next = std::move(PendingEvents.front()); PendingEvents.erase(PendingEvents.begin());
						if (!Next.Batch.Changes.empty() || Next.Batch.bFullRefresh)
							OnAssetQueryChanged().Broadcast(Next.Batch);
						for (const auto& Asset : Next.Updated) AssetUpdated.Broadcast(Asset);
						for (const auto& Asset : Next.Rescanned) DiskUpdatedDelegate().Broadcast(Asset);
					}
				}
			}

			auto RefreshPackage(const FPackagePath& Path, FQueryPublication& Event, FAssetPackageMap* DiskUpdate) -> void
			{
				auto OldPackage = LivePackages.extract(Path);
				auto* Package = FindPackage(Path.GetView());
				const bool bResident = Package && Package->IsAssetPackage() && !Package->IsGarbage()
					&& !Package->IsPlayInEditor() && (OldPackage || FMountPaths::FindMountForVirtualPath(Path.GetView()));
				if (!OldPackage && !bResident && !DiskUpdate) return;
				const auto* Disk = Snapshot.FindPackageExact(Path);
				FPackageExports Previous;
				if (OldPackage)
					Previous = std::move(OldPackage.mapped());
				else if (Disk)
					for (const auto& Asset : Disk->TopLevelAssets) Previous.emplace(Asset.AssetPath, FObjectKey{});

				if (DiskUpdate)
				{
					auto Saved = DiskUpdate->extract(Path);
					if (Saved) Snapshot.Packages.insert_or_assign(Path, std::move(Saved.mapped()));
					else Snapshot.Packages.erase(Path);
					Disk = Snapshot.FindPackageExact(Path);
				}

				// A null key identifies a disk row. Switching sources modifies an existing path
				// even when both sources report identical metadata.
				auto Update = [&](const FAssetData& Data, FObjectKey Key) {
					const auto& AssetPath = Data.AssetPath;
					auto Old = Previous.extract(AssetPath);
					if (Old)
					{
						const bool bMetadataChanged = Snapshot.Assets.at(AssetPath) != Data;
						if (!DiskUpdate && Old.mapped() == Key && !bMetadataChanged) return;
						if (bMetadataChanged && AssetUpdated.IsBound()) Event.Updated.push_back(Data);
					}
					if (Old && !Old.mapped().IsNull()) Live.erase(Old.mapped());
					if (!Key.IsNull()) Live.insert_or_assign(Key, Data);
					Snapshot.Assets.insert_or_assign(AssetPath, Data);
					const auto File = PackageFilename(Path);
					const auto Name = AssetPath.ToString();
					if (Old) Event.Batch.Changes.push_back({EContentChangeKind::Modified, File, File, Name, Name});
					else Event.Batch.Changes.push_back({EContentChangeKind::Added, {}, File, {}, Name});
				};
				if (bResident)
				{
					auto& Exports = LivePackages[Path];
					for (auto* Asset : Package->GetTopLevelAssets())
					{
						if (Asset->IsGarbage() || Asset->IsTemplateObject() || Asset->HasAnyObjectFlags(EObjectFlags::Transient)) continue;
						auto Data = ReadLiveAsset(*Asset);
						const FObjectKey Key(Asset);
						Exports.emplace(Data.AssetPath, Key);
						Update(Data, Key);
					}
				}
				else if (Disk)
				{
					for (const auto& Asset : Disk->TopLevelAssets) Update(Asset, {});
				}
				for (const auto& [AssetPath, Key] : Previous)
				{
					if (!Key.IsNull()) Live.erase(Key);
					Snapshot.Assets.erase(AssetPath);
					Event.Batch.Changes.push_back({EContentChangeKind::Removed, PackageFilename(Path), {}, AssetPath.ToString(), {}});
				}
			}

			auto Synchronize() -> void
			{
				if (GIsGameThreadIdInitialized) CheckGameThread();
				if (!Dirty.load()) return;
				FPendingChanges Changes;
				{
					std::lock_guard Lock(GetPublicationState().Mutex);
					Dirty = false;
					Changes = std::exchange(Pending, {});
				}
				FQueryPublication Event{.Rescanned = std::move(Changes.RescannedAssets)};
				std::unordered_set<FPackagePath> DiskPackages;
				for (const auto& Change : Changes.Catalog.Changes)
					for (const auto* Path : {&Change.OldAssetPath, &Change.NewAssetPath})
					{
						FPackagePath Package; if (FPackagePath::TryCreate(*Path, Package)) DiskPackages.insert(Package);
					}
				std::optional<FAssetPackageMap> DiskUpdate;
				if (Changes.Catalog.ToRevision && !Changes.bScanAllPackages && !Changes.Catalog.bFullRefresh)
				{
					if (Changes.Catalog.FromRevision == DiskRevision)
						DiskUpdate = TryCaptureAssetPackagesAtRevision(DiskPackages, Changes.Catalog.ToRevision);
					if (DiskUpdate) Changes.EditedPackages.insert(DiskPackages.begin(), DiskPackages.end());
					else Changes.bScanAllPackages = true;
				}
				if (!Changes.bScanAllPackages && !Changes.Catalog.bFullRefresh)
				{
					for (const auto& Path : Changes.EditedPackages)
						RefreshPackage(Path, Event, DiskUpdate && DiskPackages.contains(Path) ? &*DiskUpdate : nullptr);
					if (DiskUpdate) DiskRevision = Changes.Catalog.ToRevision;
					Publish(std::move(Event));
					return;
				}
				std::unordered_map<FObjectKey, FAssetData> Current;
				decltype(LivePackages) CurrentPackages;
				for (auto* Package : GetLiveAssetPackages())
				{
					if (Package->IsPlayInEditor()) continue;
					if (!FMountPaths::FindMountForVirtualPath(Package->GetPackagePath())) continue;
					auto& Exports = CurrentPackages[Package->GetPackagePathIdentity()];
					for (auto* Asset : Package->GetTopLevelAssets())
					{
						if (Asset->IsGarbage() || Asset->IsTemplateObject() || Asset->HasAnyObjectFlags(EObjectFlags::Transient)) continue;
						auto Data = ReadLiveAsset(*Asset);
						const FObjectKey Key(Asset);
						Exports.emplace(Data.AssetPath, Key);
						Current.emplace(Key, std::move(Data));
					}
				}

				auto& Batch = Event.Batch;
				Batch.bFullRefresh = Changes.Catalog.bFullRefresh;
				const auto Disk = CaptureAssetCatalogSnapshot();
				FAssetQuerySnapshot Next{.Packages = Disk.Assets};
				for (const auto& [Path, Package] : Next.Packages)
					if (!CurrentPackages.contains(Path)) for (const auto& Asset : Package.TopLevelAssets) Next.Assets.emplace(Asset.AssetPath, Asset);
				for (const auto& [Key, Asset] : Current) Next.Assets.insert_or_assign(Asset.AssetPath, Asset);
				auto Append = [&](EContentChangeKind Kind, const FAssetData* Before, const FAssetData* After) {
					Batch.Changes.push_back({Kind,
						Before ? PackageFilename(Before->AssetPath.GetPackagePath()) : std::string{},
						After ? PackageFilename(After->AssetPath.GetPackagePath()) : std::string{},
						Before ? Before->AssetPath.ToString() : std::string{}, After ? After->AssetPath.ToString() : std::string{}});
				};
				std::unordered_set<FTopLevelAssetPath> RenamedFrom, RenamedTo, ResidencyChanged;
				for (const auto& [Key, Before] : Live)
				{
					const auto Found = Current.find(Key);
					if (Found == Current.end()) ResidencyChanged.insert(Before.AssetPath);
					else if (Before.AssetPath != Found->second.AssetPath)
					{
						Append(EContentChangeKind::Renamed, &Before, &Found->second);
						RenamedFrom.insert(Before.AssetPath); RenamedTo.insert(Found->second.AssetPath);
					}
				}
				for (const auto& [Key, After] : Current) if (!Live.contains(Key)) ResidencyChanged.insert(After.AssetPath);
				for (const auto& [Path, Before] : Snapshot.Assets)
				{
					if (RenamedFrom.contains(Path)) continue;
					const auto* After = Next.FindAssetExact(Path);
					if (!After) Append(EContentChangeKind::Removed, &Before, nullptr);
					else if (Before != *After || ResidencyChanged.contains(Path) || DiskPackages.contains(Path.GetPackagePath()))
					{
						Append(EContentChangeKind::Modified, &Before, After);
						if (Before != *After && AssetUpdated.IsBound()) Event.Updated.push_back(*After);
					}
				}
				for (const auto& [Path, After] : Next.Assets)
					if (!RenamedTo.contains(Path) && !Snapshot.Assets.contains(Path)) Append(EContentChangeKind::Added, nullptr, &After);
				Live = std::move(Current); LivePackages = std::move(CurrentPackages);
				DiskRevision = Disk.Revision;
				Snapshot = std::move(Next);
				Publish(std::move(Event));
			}
		};

		auto GetQueryState() -> FAssetQueryState&
		{
			static FAssetQueryState State;
			return State;
		}

		auto QueryState() -> FAssetQueryState&
		{
			auto& State = GetQueryState();
			State.Synchronize();
			return State;
		}
	}

	auto OnAssetUpdated() -> FAssetUpdatedEvent&
	{
		auto& State = GetQueryState();
		if (!State.DiskRevision) State.Synchronize();
		return State.AssetUpdated;
	}
	auto OnAssetUpdatedOnDisk() -> FAssetUpdatedEvent&
	{
		(void)GetQueryState();
		return DiskUpdatedDelegate();
	}

	auto AssetPrivate::QueueRescannedAssetUpdates(const FAssetRegistryScanCandidate& Candidate) -> void
	{
		if (Candidate.ReparsedPackages.empty() || !DiskUpdatedDelegate().IsBound()) return;
		auto& State = GetQueryState();
		std::lock_guard Lock(GetPublicationState().Mutex);
		for (const auto& Path : Candidate.ReparsedPackages)
		{
			const auto& Assets = Candidate.Assets.at(Path).TopLevelAssets;
			State.Pending.RescannedAssets.insert(State.Pending.RescannedAssets.end(), Assets.begin(), Assets.end());
		}
		State.SchedulePublicationLocked();
	}

	auto OnAssetQueryChanged() -> TMulticastDelegate<void(const FContentChangeBatch&)>& { static TMulticastDelegate<void(const FContentChangeBatch&)> Event; return Event; }

	auto SetAssetQueryPublicationEnabled(bool bEnabled) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto& Publication = GetPublicationState();
		Tasks::FTask Pending;
		{
			std::lock_guard Lock(Publication.Mutex);
			if (Publication.bEnabled == bEnabled) return;
			Publication.bEnabled = bEnabled;
			if (!bEnabled) Pending = std::move(Publication.QueuedTask);
		}
		if (Pending.IsValid()) Pending.Wait(std::numeric_limits<double>::infinity());
	}

	auto FlushAssetQueryChanges() -> bool { return !QueryState().Publishing; }

	auto GetAssetPathsInFolders(std::span<const std::string> PhysicalFolders) -> std::vector<FTopLevelAssetPath>
	{
		std::vector<FTopLevelAssetPath> Result;
		for (const auto& [Identity, Asset] : QueryState().Snapshot.Assets)
		{
			const auto Mount = FMountPaths::FindMountForVirtualPath(Identity.GetPackagePath().GetView());
			if (!Mount) continue;
			const auto File = Mount->Mount->GetContentDir() / Mount->RelativePath;
			if (std::ranges::any_of(PhysicalFolders, [&](const auto& Root) {
				return FPaths::IsLexicalDescendantPath(File, Root, true);
			})) Result.push_back(Identity);
		}
		return Result;
	}

	auto GetRedirectorsUnderPath(std::string_view VirtualPrefix) -> std::vector<FTopLevelAssetPath>
	{
		std::vector<FTopLevelAssetPath> Result;
		for (const auto& [Identity, Asset] : QueryState().Snapshot.Assets)
		{
			if (Asset.IsRedirector() && Identity.GetPackagePath().GetView().starts_with(VirtualPrefix))
				Result.push_back(Identity);
		}
		return Result;
	}

	auto CaptureAssetQuerySnapshot(EAssetQuerySource Source) -> FAssetQuerySnapshot
	{
		if (Source == EAssetQuerySource::OnDisk)
		{
			auto Disk = CaptureAssetCatalogSnapshot();
			FAssetQuerySnapshot Result{.Packages = std::move(Disk.Assets)};
			for (const auto& [Path, Package] : Result.Packages)
				for (const auto& Asset : Package.TopLevelAssets) Result.Assets.emplace(Asset.AssetPath, Asset);
			return Result;
		}
		auto& State = QueryState();
		auto Result = State.Snapshot;
		if (Source == EAssetQuerySource::InMemory)
		{
			Result.Assets.clear();
			for (const auto& [Key, Asset] : State.Live) Result.Assets.emplace(Asset.AssetPath, Asset);
		}
		return Result;
	}

	auto CaptureAssetQuerySnapshotForPackages(const std::unordered_set<FPackagePath>& Paths) -> FAssetQuerySnapshot
	{
		auto& State = QueryState();
		FAssetQuerySnapshot Result;
		for (const auto& Path : Paths)
		{
			const auto* Disk = State.Snapshot.FindPackageExact(Path);
			if (Disk) Result.Packages.emplace(Path, *Disk);
			const auto Live = State.LivePackages.find(Path);
			if (Live != State.LivePackages.end())
			{
				for (const auto& [AssetPath, Key] : Live->second)
					Result.Assets.emplace(AssetPath, State.Snapshot.Assets.at(AssetPath));
			}
			else if (Disk)
			{
				for (const auto& Asset : Disk->TopLevelAssets) Result.Assets.emplace(Asset.AssetPath, Asset);
			}
		}
		return Result;
	}

	auto FindAssetExact(const FTopLevelAssetPath& Path, EAssetQuerySource Source) -> FAssetCatalogEntry
	{
		if (Source == EAssetQuerySource::OnDisk) return AssetPrivate::GetAssetRegistryState().FindAssetExact(Path);
		auto& State = QueryState();
		const auto* Asset = State.Snapshot.FindAssetExact(Path);
		if (Source == EAssetQuerySource::InMemory && !State.LivePackages.contains(Path.GetPackagePath())) Asset = nullptr;
		FAssetCatalogEntry Result{.Revision = State.DiskRevision};
		if (Asset) Result.Asset = *Asset;
		if (const auto* Package = State.Snapshot.FindPackageExact(Path.GetPackagePath())) Result.Package = *Package;
		return Result;
	}

}

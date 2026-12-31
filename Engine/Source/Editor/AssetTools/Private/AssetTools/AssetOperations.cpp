#include "Asset/References.h"
#include "Serialization/BinaryArchiveFormatter.h"
#include "Misc/PackageFilePath.h"
#include "AssetTools/AssetRenameManager.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPaths.h"
#include "Templates/GuardValue.h"
#include "DObject/ReferencerInformation.h"
#include "AssetTools/IAssetTools.h"
#include "AssetTools/AssetRenameReferences.h"
#include "FileHelpers.h"
#include "Asset/Load.h"
#include "Asset/PackageEditing.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Redirector.h"
#include "Asset/RegistryOperations.h"
#include "AssetRegistry/Publication.h"
#include "AssetRegistry/References.h"
#include "DObject/Archive.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Import/AssetDestinationValidation.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	using AssetToolsPrivate::FProjectReferences;
	FAssetRenameData::FAssetRenameData(TWeakObjectPtr<DObject> Object, std::string_view Directory,
		std::string_view Name, bool OnlySoft)
		: Asset(Object), NewPackagePath(Directory), NewName(Name), bOnlyFixSoftReferences(OnlySoft) {}
	FAssetRenameData::FAssetRenameData(const FSoftObjectPath& Old, const FSoftObjectPath& New, bool OnlySoft)
		: OldObjectPath(Old), NewObjectPath(New), bOnlyFixSoftReferences(OnlySoft) {}

	namespace
	{
		auto Reject(std::string_view Message) -> bool
		{
			static thread_local bool Reporting = false;
			if (Reporting) return false;
			Reporting = true;
			struct FReset { bool& Value; ~FReset() { Value = false; } } Reset{Reporting};
			FFeedbackContext::Get().Error(Message);
			return false;
		}
		auto KeepPackage(DPackage* Package, std::vector<TStrongObjectPtr<DObject>>& Owners) -> void
		{
			Owners.emplace_back(Package);
			for (auto* Object : Package->GetTopLevelAssets()) Owners.emplace_back(Object);
		}
		// The registry already answers package queries. Only sibling exports need an exact disk read.
		auto HasPersistentAliasReferences(const FSoftObjectPath& Alias, const FAssetReferencerQuery& Snapshot,
			const DPackage* OnlySource = nullptr) -> bool
		{
			const auto* Target = Snapshot.FindExact(Alias.GetPackagePath());
			FPackagePath Previous;
			for (const auto& Edge : Snapshot.Incoming.at(Alias.GetPackagePath()))
			{
				if (Edge.SourcePackage == Previous) continue;
				if (OnlySource && OnlySource->GetPackagePathIdentity() != Edge.SourcePackage) continue;
				Previous = Edge.SourcePackage;
				if (!Target || Target->TopLevelAssets.size() <= 1) return true;
				const auto* Source = Snapshot.FindExact(Edge.SourcePackage);
				if (!Source) return true;
				const auto Read = ReadAssetPackageReferences(Source->PhysicalPath, Edge.SourcePackage);
				if (!Read) { Reject(Read.error().ToString()); return true; }
				if (std::ranges::any_of(Read->Edges, [&](const auto& Occurrence) {
					return Occurrence.TargetPath.GetAssetPath() == Alias.GetAssetPath();
				})) return true;
			}
			return false;
		}

		auto CanEdit(DPackage* Package) -> bool
		{
			const auto& Path = Package->GetPackagePathIdentity();
			const auto Destination = FMountPaths::ResolveAssetPath(Path.GetView());
			if (!Destination || !Destination->Mount->bContentWritable) return false;
			const auto File = PackageFiles::FindExisting(Destination->PhysicalPath);
			if (!File) return File.error() == std::errc::no_such_file_or_directory && Package->IsNewlyCreated();
			std::error_code Error;
			const auto Status = std::filesystem::status(*File, Error);
			if (Status.type() == std::filesystem::file_type::not_found) return Package->IsNewlyCreated();
			constexpr auto WriteBits = std::filesystem::perms::owner_write
				| std::filesystem::perms::group_write | std::filesystem::perms::others_write;
			if (Error || (Status.permissions() & WriteBits) == std::filesystem::perms::none) return false;
			if (Package->IsNewlyCreated() || Package->GetDiskImageDigest() == FXxHash128{}) return true;
			const auto Hash = FFileHelper::HashFileXx128(*File);
			return Hash && *Hash == Package->GetDiskImageDigest();
		}

		auto ReplacePath(const FSoftObjectPath& Path, const FAssetRenameData& Mapping) -> std::optional<FSoftObjectPath>
		{
			if (Path.GetPackagePath() != Mapping.OldObjectPath.GetPackagePath()) return {};
			const auto Text = Path.ToString(), Prefix = Mapping.OldObjectPath.ToString();
			FSoftObjectPath Head, After;
			if (Text.size() < Prefix.size() || (Text.size() > Prefix.size() && Text[Prefix.size()] != ':' && Text[Prefix.size()] != '.')
				|| !FSoftObjectPath::TryCreate(Text.substr(0, Prefix.size()), Head) || Head != Mapping.OldObjectPath) return {};
			const auto Replacement = Mapping.NewObjectPath.ToString() + Text.substr(Prefix.size());
			if (Replacement == Text || !FSoftObjectPath::TryCreate(Replacement, After)) return {};
			return After;
		}

		// Reflected hard fields can still hold a live redirector. Native serializers
		// also expose soft paths that are invisible to reflected property traversal.
		class FRedirectArchive final : public FObjectArchive
		{
		public:
			FRedirectArchive(DPackage* InOwner, std::span<const FAssetRenameData> InMappings)
				: FObjectArchive({.Purpose = EArchivePurpose::Discovery,
					.Capabilities = EArchiveCapability::RawBytes
						| EArchiveCapability::CustomVersions, .bPersistent = true}), Owner(InOwner), Mappings(InMappings) {}

			auto SerializeRawBytes(FMutableByteView) -> void override {}
			auto SerializeBulkData(FArchiveBulkDataValue&, const FArchiveBulkDataParameters&) -> void override {}
			auto SerializeWeakObjectReference(FWeakObjectPtr& Reference) -> void override
			{
				const auto* Field = std::exchange(ReflectedWeak, nullptr);
				auto* Value = Reference.Get();
				auto* Before = Value;
				SerializeObjectReference(Value);
				if (Value == Before) return;
				if (Field && !Value->IsA(Field->GetReferencedClass()))
				{ SetError("Invalid weak reference destination."); return; }
				Reference.SetObject(Value);
			}
			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				auto* Alias = Cast<DAssetRedirector>(Value);
				if (!Alias) return;
				for (const auto& Mapping : Mappings)
				{
					if (Mapping.bOnlyFixSoftReferences || Mapping.Asset.Get()) continue;
					if (Alias->GetObjectPath() != Mapping.OldObjectPath.ToString()) continue;
					if (!CanReplace()) return;
					auto* Package = FindResidentPackage(Mapping.NewObjectPath.GetPackagePath());
					auto* Destination = Package ? Package->FindTopLevelAsset(Mapping.NewObjectPath.GetAssetPath().GetAssetName()) : nullptr;
					if (!Destination) { SetError("Missing hard reference destination."); return; }
					Value = Destination;
					return;
				}
			}
			auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void override
			{
				// Reflected serialization passes a copy. Native serializers pass the path itself.
				auto* Field = std::exchange(ReflectedSoft, nullptr);
				if (!Value.IsValid()) return;
				for (const auto& Mapping : Mappings)
					if (auto New = ReplacePath(Value, Mapping))
					{
						if (!CanReplace()) return;
						if (Field) *Field = *New;
						else Value = *New;
						return;
					}
			}
			auto OnReflectedPropertyValue(FProperty& Property, const void* Container, uint32 Index) -> void override
			{
				if (Property.GetKind() == DurinCodeGen::EPropertyGenFlags::SoftObject)
				{
					ReflectedSoft = static_cast<FSoftObjectProperty&>(Property).GetSoftObjectPtr(const_cast<void*>(Container), Index);
					return;
				}
				if (const auto* Weak = CastField<FWeakObjectProperty>(&Property))
				{
					ReflectedWeak = Weak;
					return;
				}
				if (Property.GetKind() != DurinCodeGen::EPropertyGenFlags::Object) return;
				auto& Field = static_cast<FObjectProperty&>(Property);
				auto* Value = Field.GetObjectPropertyValue(Container, Index);
				auto* Before = Value;
				SerializeObjectReference(Value);
				if (Value == Before) return;
				if (!Value->IsA(Field.GetReferencedClass()) || !Field.HasObjectValueWriter())
				{ SetError("Invalid hard reference destination."); return; }
				Field.SetObjectPropertyValue(const_cast<void*>(Container), Value, Index);
			}

			bool bMatched = false;
			bool bWritable = false;
		private:
			auto CanReplace() -> bool
			{
				if (std::ranges::contains(GetSerializedPropertyChain().GetSegments(),
					EPropertyVisitorSegmentKind::MapKey, &FPropertyVisitorSegment::Kind))
				{
					SetError("Cannot redirect a map key in place.");
					return false;
				}
				// Check the disk image once, immediately before the first replacement.
				if (!bMatched)
				{
					bWritable = CanEdit(Owner);
					bMatched = true;
				}
				return bWritable;
			}

			DPackage* Owner;
			std::span<const FAssetRenameData> Mappings;
			FSoftObjectPtr* ReflectedSoft = nullptr;
			const FWeakObjectProperty* ReflectedWeak = nullptr;
		};
	}

	static auto LoadReferencingPackages(std::span<const FAssetRenameData> Mappings, const FAssetReferencerQuery& Snapshot,
		std::vector<TStrongObjectPtr<DObject>>& Owners) -> std::vector<std::vector<DPackage*>>
	{
		std::vector<std::vector<DPackage*>> Candidates(Mappings.size());
		std::unordered_map<FPackagePath, std::vector<size_t>> Requests;
		std::vector<FPackagePath> Order;
		for (size_t Index = 0; Index < Mappings.size(); ++Index)
		{
			const auto& Mapping = Mappings[Index];
			for (const auto& Edge : Snapshot.Incoming.at(Mapping.OldObjectPath.GetPackagePath()))
			{
				if (Edge.Kind == EAssetReferenceKind::Redirect) continue;
				if (Mapping.bOnlyFixSoftReferences && Edge.Kind != EAssetReferenceKind::SoftObject) continue;
				auto& Items = Requests[Edge.SourcePackage];
				if (Items.empty()) Order.push_back(Edge.SourcePackage);
				if (Items.empty() || Items.back() != Index) Items.push_back(Index);
			}
		}
		for (const auto& Path : Order)
		{
			const auto& Items = Requests.at(Path);
			// Only defer an unopened map when every request can leave a redirector.
			const auto* Source = Snapshot.FindExact(Path);
			if (Source && Source->ContainsMap() && !IsPackageLoading(Path) && !FindResidentPackage(Path)
				&& std::ranges::all_of(Items, [&](size_t Index) {
					const auto& Mapping = Mappings[Index];
					return Mapping.Asset.Get() && !Mapping.bOnlyFixSoftReferences && Mapping.OldObjectPath != Mapping.NewObjectPath;
				})) continue;
			auto* Package = LoadPackage(Path);
			if (Package) KeepPackage(Package, Owners);
			else FFeedbackContext::Get().Warning(std::format("Could not load {} while repairing references to {}.",
				Path.ToString(), Mappings[Items.front()].OldObjectPath.ToString()));
			for (auto Index : Items) Candidates[Index].push_back(Package);
		}
		return Candidates;
	}

	static auto CollectDirtyPackages(std::vector<TStrongObjectPtr<DObject>>& Owners) -> std::vector<DPackage*>
	{
		auto Dirty = FEditorFileUtils::GetDirtyPackages(true, true);
		std::erase_if(Dirty, [](auto* Package) { return Package->IsPlayInEditor() || !Package->IsFullyLoaded(); });
		for (auto* Package : Dirty) KeepPackage(Package, Owners);
		return Dirty;
	}

	static auto ReferencerRepairPaths(std::span<const FAssetRenameData> Mappings) -> std::string
	{
		std::string Paths;
		for (const auto& Mapping : Mappings)
		{
			if (!Paths.empty()) Paths += ", ";
			Paths += Mapping.OldObjectPath.ToString();
		}
		return Paths;
	}

	static auto RepairReferences(std::span<const FAssetRenameData> Mappings, const FAssetReferencerQuery& Snapshot,
		std::span<const std::vector<DPackage*>> Candidates, std::span<DPackage* const> Dirty,
		std::vector<DPackage*>& ToSave) -> bool
	{
		bool Ready = true;
		const bool SoftOnly = std::ranges::all_of(Mappings, &FAssetRenameData::bOnlyFixSoftReferences);
		std::unordered_set<DPackage*> Indexed;
		for (const auto& Packages : Candidates)
			for (auto* Package : Packages)
			{
				if (!Package) Ready = false;
				else if (Indexed.insert(Package).second) ToSave.push_back(Package);
			}
		for (auto* Package : Dirty)
			if (!Indexed.contains(Package)) ToSave.push_back(Package);

		std::erase_if(ToSave, [&](DPackage* Package) {
			FRedirectArchive Archive(Package, Mappings);
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::LiveOnly))
			{
				if (Object == Package || Object->HasAnyObjectFlags(EObjectFlags::Transient) || Cast<DAssetRedirector>(Object)) continue;
				{
					auto Scope = Archive.EnterObject(*Object);
					Durin::FBinaryArchiveFormatter Formatter(Archive);
					Durin::SerializeObject(Formatter, *Object);
				}
				if (Archive.IsError())
				{
					if (Archive.bWritable) Package->MarkDirty();
					Ready = false;
					Reject(std::format("Cannot repair {}: {}", Object->GetObjectPath(), Archive.GetError()));
					return true;
				}
			}
			if (Archive.bWritable)
			{
				Package->MarkDirty();
				return false;
			}
			// Loading can resolve a hard import without leaving a live path to replace.
			if (!Archive.bMatched)
			{
				if (SoftOnly || !Indexed.contains(Package)) return true;
				// A package edge can refer only to a sibling. Dirty or migrated values may
				// differ from disk even when the archive found nothing to replace.
				const auto* Source = Snapshot.FindExact(Package->GetPackagePathIdentity());
				if (Source && !Package->IsDirty() && !Package->IsCanonicalResaveRecommended())
				{
					bool OnlySiblings = false;
					for (const auto& Mapping : Mappings)
					{
						const auto& Path = Mapping.OldObjectPath.GetPackagePath();
						const bool Hard = std::ranges::contains(Source->Dependencies, Path);
						if (!Hard && !std::ranges::contains(Source->SoftDependencies, Path)) continue;
						const auto* Target = Snapshot.FindExact(Path);
						OnlySiblings = !Hard && Target && Target->TopLevelAssets.size() > 1;
						if (!OnlySiblings) break;
					}
					if (OnlySiblings) return true;
				}
				if (CanEdit(Package)) return false;
			}
			if (Archive.bMatched || std::ranges::any_of(Mappings, [&](const auto& Mapping) {
				return HasPersistentAliasReferences(Mapping.OldObjectPath, Snapshot, Package);
			}))
			{
				Ready = false;
				FFeedbackContext::Get().Warning(std::format("Skipped unwritable or stale referencer {} during repair of {}.",
					Package->GetPackagePath(), ReferencerRepairPaths(Mappings)));
			}
			return true;
		});
		return Ready;
	}

	static auto SaveReferencingPackages(std::span<DPackage* const> Packages, std::span<const FAssetRenameData> Mappings) -> bool
	{
		std::vector<DPackage*> Failed;
		const auto Result = FEditorFileUtils::PromptForCheckoutAndSave(Packages, {.OutFailedPackages = &Failed});
		if (!Failed.empty())
		{
			const auto Paths = ReferencerRepairPaths(Mappings);
			for (auto* Package : Failed)
				FFeedbackContext::Get().Warning(std::format("Referencer {} still needs persistence during repair of {}.",
					Package->GetPackagePath(), Paths));
		}
		return Result == FEditorFileUtils::PR_Success;
	}

	static auto SaveRenamed(std::span<DObject* const> Assets, std::vector<DPackage*> Referencers = {},
		std::span<const FAssetRenameData> Mappings = {}) -> bool
	{
		std::unordered_set<DPackage*> Saved, Uncommitted;
		bool Success = true;
		for (auto* Asset : Assets)
		{
			auto* Package = Asset->GetPackage();
			if (!Saved.insert(Package).second) continue;
			if (Package->IsDirty() || Package->IsNewlyCreated())
			{
				const auto Result = SavePackageDetailed(Package);
				if (!Result)
				{
					FFeedbackContext::Get().Error(Package->GetPackagePath() + ": " + Result.Error->ToString());
					if (!Result.IsCommitted()) Uncommitted.insert(Package);
					Success = false;
				}
			}
			if (IsAssetRegistryProjectionFenced(Package->GetPackagePathIdentity())) Success = false;
		}

		// An old package may hold several aliases. Never publish it before all their targets exist.
		if (!Assets.empty())
		{
			std::vector<TStrongObjectPtr<DObject>> Owners;
			std::vector<DPackage*> Aliases;
			std::unordered_set<DObject*> Targets(Assets.begin(), Assets.end());
			for (auto* Alias : GDObjectArray.GetObjectsOfClass<DAssetRedirector>(EObjectQueryScope::LiveOnly))
			{
				auto* Package = Alias->GetPackage();
				if (!Targets.contains(Alias->GetDestinationObject()) || !Package->IsDirty() || !Saved.insert(Package).second) continue;
				if (std::ranges::any_of(Package->GetTopLevelAssets(), [&](auto* Export) {
					auto* Redirector = Cast<DAssetRedirector>(Export);
					auto* Destination = Redirector ? Redirector->GetDestinationObject() : nullptr;
					if (!Destination) return false;
					auto* Target = Destination->GetPackage();
					// A retry may select only the sibling whose destination already saved.
					return Target && Target != Package && (Uncommitted.contains(Target) || !Target->HasDiskExport(FObjectKey(Destination)));
				}))
				{
					FFeedbackContext::Get().Warning(Package->GetPackagePath() + ": Deferred redirectors until their destinations are saved.");
					Success = false;
					continue;
				}
				Aliases.push_back(Package);
				KeepPackage(Package, Owners);
			}
			if (!DEditorLoadingAndSavingUtils::SavePackages(Aliases, false)) Success = false;
		}
		// Repaired paths point directly at the destinations, independent of old alias writes.
		if (!Uncommitted.empty()) return false;
		std::erase_if(Referencers, [&](auto* Package) { return Saved.contains(Package); });
		if (!Referencers.empty()) Success &= SaveReferencingPackages(Referencers, Mappings);
		return Success;
	}

	auto AssetToolsPrivate::FAssetRenameManager::RenameAssets(std::span<const FAssetRenameData> Input) -> bool
	{
		check(IsInGameThread());
		if (bRenaming || bFixing) return Reject("An asset identity operation is already running.");
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Reject(Guard.error().ToString());
		TGuardValue Guard(bRenaming, true);
		std::vector<FAssetRenameData> Items(Input.begin(), Input.end());
		std::vector<TStrongObjectPtr<DObject>> Owners;
		for (auto& Data : Items)
		{
			auto* Object = Data.Asset.Get();
			Owners.emplace_back(Object);
			if (!Data.OldObjectPath.IsValid() && Object) FSoftObjectPath::TryCreate(Object->GetObjectPath(), Data.OldObjectPath);
		}
		bool Success = true;
		std::vector<FAssetRenameData> Completed;
		std::vector<DObject*> Destinations;
		std::vector<DPackage*> Referencers;
		std::unordered_set<DPackage*> Queued;
		std::optional<FProjectReferences> Settings;
		std::vector<FPackagePath> ProjectPackages;
		FTopLevelAssetPath SelectedData;
		std::unordered_map<std::string, std::filesystem::path> MountedPaths;
		std::unordered_map<DPackage*, FXxHash128> Fingerprints;
		std::unordered_map<DPackage*, bool> WasDirty;
		std::vector<FAssetRenameData> Prepared;
		Prepared.reserve(Items.size());
		auto Prepare = [&](FAssetRenameData& Data) -> bool
		{
			DObject* Object = Data.Asset.Get();
			if (!Data.NewObjectPath.IsValid())
			{
				std::string Directory = Data.NewPackagePath;
				if (!Directory.ends_with('/')) Directory += '/';
				if (!FSoftObjectPath::TryCreate(Directory + Data.NewName + "." + Data.NewName, Data.NewObjectPath)) return Reject("The new asset identity is invalid.");
			}
			if (!Data.OldObjectPath.IsValid()) return Reject("Rename requires a live object or an explicit old object path.");
			if (Data.NewPackagePath.empty()) { const auto Text = Data.NewObjectPath.GetPackagePath().ToString(); Data.NewPackagePath = Text.substr(0, Text.find_last_of('/')); }
			if (Data.NewName.empty()) Data.NewName = Data.NewObjectPath.GetAssetPath().GetAssetName();
			const auto OldPackagePath = Data.OldObjectPath.GetPackagePath();
			const auto NewPackagePath = Data.NewObjectPath.GetPackagePath();
			DPackage* SourcePackage = Object ? Object->GetPackage() : nullptr;
			if (!Data.bOnlyFixSoftReferences)
			{
				if (!Data.OldObjectPath.IsTopLevelAsset() || !Data.NewObjectPath.IsTopLevelAsset())
					return Reject("Physical rename requires top-level assets.");
				if (!Object)
				{
					std::optional<UnifiedError::FError> Error;
					Object = LoadObject(Data.OldObjectPath, nullptr, &Error);
					if (!Object) return Reject(Error ? Error->ToString() : "The rename source is unavailable.");
					Owners.emplace_back(Object);
					Data.Asset = TWeakObjectPtr<DObject>(Object);
					SourcePackage = Object->GetPackage();
				}
				if (!SourcePackage || Cast<DAssetRedirector>(Object)) return Reject("Rename requires a packaged asset.");
				if (Object->GetObjectPath() == Data.NewObjectPath.ToString())
				{
					Destinations.push_back(Object);
					return true;
				}
				if (Object->GetObjectPath() != Data.OldObjectPath.ToString()) return Reject("The rename source identity changed.");
				if (SourcePackage->FindTopLevelAsset(Object->GetFName()) != Object) return Reject("Rename requires a registered top-level object.");

				const auto SourceDestination = InspectAssetDestination(OldPackagePath.GetView());
				const auto Destination = InspectAssetDestination(NewPackagePath.GetView());
				if (!SourceDestination.bMountedDestination || !SourceDestination.bContentWritable
					|| !Destination.bMountedDestination || !Destination.bContentWritable)
					return Reject("Rename requires writable mounted source and destination packages.");
				MountedPaths.try_emplace(OldPackagePath.ToString(), SourceDestination.PhysicalPath);
				MountedPaths.try_emplace(NewPackagePath.ToString(), Destination.PhysicalPath);
				if (!SourcePackage->IsNewlyCreated() && !Fingerprints.contains(SourcePackage))
				{
					const auto Fingerprint = FFileHelper::HashFileXx128(SourceDestination.PhysicalPath);
					if (!Fingerprint) return Reject(Fingerprint.error().GetMessage());
					const auto Base = SourcePackage->GetDiskImageDigest();
					if (Base != FXxHash128{} && Base != *Fingerprint) return Reject("The saved source changed outside the loaded package; reload it before renaming.");
					Fingerprints.emplace(SourcePackage, *Fingerprint);
				}
				std::error_code Error;
				if (NewPackagePath != OldPackagePath && (FindResidentPackage(NewPackagePath) || FindPackageExact(NewPackagePath)
					|| std::filesystem::exists(Destination.PhysicalPath, Error) || Error))
					return Reject("The rename destination package is occupied.");
			}
			if (SourcePackage && (Object->IsTemplateObject() || Object->HasAnyObjectFlags(EObjectFlags::Transient)
				|| SourcePackage->IsGraphPrivate() || SourcePackage->IsPlayInEditor()
				|| !SourcePackage->IsFullyLoaded() || IsPackageLoading(OldPackagePath)))
				return Reject("Rename requires a published fully loaded source.");
			if (SourcePackage && WasDirty.emplace(SourcePackage, SourcePackage->IsDirty()).second)
				KeepPackage(SourcePackage, Owners);
			Prepared.push_back(std::move(Data));
			return true;
		};
		for (auto& Item : Items) Success &= Prepare(Item);

		// Load the union while every old identity still resolves. Keep the index stable for this pass.
		std::vector<FPackagePath> Targets;
		for (const auto& Item : Prepared)
		{
			Targets.push_back(Item.OldObjectPath.GetPackagePath());
			Targets.push_back(Item.NewObjectPath.GetPackagePath());
		}
		auto Snapshot = CaptureAssetReferencers(Targets, EAssetReferencerRecords::TargetsAndSources);
		const auto Candidates = LoadReferencingPackages(Prepared, Snapshot, Owners);
		auto Dirty = Prepared.empty() ? std::vector<DPackage*>{} : CollectDirtyPackages(Owners);
		std::erase_if(WasDirty, [](const auto& Entry) { return Entry.first->IsDirty() != Entry.second; });

		auto PerformAssetRename = [&](size_t Index) -> bool
		{
			auto& Data = Prepared[Index];
			auto* Object = Data.Asset.Get();
			if (Object && !WasDirty.contains(Object->GetPackage())) return Reject("The source changed while rename was preparing.");
			std::vector<DPackage*> ToSave;
			auto Repair = [&] {
				const bool Ready = RepairReferences(std::span{&Data, 1}, Snapshot, std::span{&Candidates[Index], 1}, Dirty, ToSave);
				for (auto* Package : ToSave)
				{
					if (Queued.insert(Package).second) Referencers.push_back(Package);
					// A later mapping can match a path written by this repair.
					if (Package->IsDirty() && !std::ranges::contains(Dirty, Package)) Dirty.push_back(Package);
				}
				return Ready;
			};
			if (Data.bOnlyFixSoftReferences)
			{
				if (Snapshot.Revision != GetAssetCatalogRevision() && !RevalidateAssetReferencers(Snapshot))
					return Reject("Soft repair participants changed.");
				const bool Ready = Repair();
				if (Ready) Completed.push_back(Data);
				return Ready;
			}

			if (!Object || Object->GetObjectPath() != Data.OldObjectPath.ToString()) return Reject("The rename source identity changed.");
			auto* SourcePackage = Object->GetPackage();
			const auto OldPackagePath = Data.OldObjectPath.GetPackagePath();
			const auto NewPackagePath = Data.NewObjectPath.GetPackagePath();
			const bool CaseOnly = Data.OldObjectPath == Data.NewObjectPath;
			DPackage* DestinationPackage = nullptr;
			if (!Settings)
			{
				Settings.emplace();
				if (auto Read = Settings->Read(); !Read)
				{
					Settings.reset();
					return Reject(Read.error().ToString());
				}
			}
			const bool ProjectReference = Settings->DefaultData == Data.OldObjectPath
				|| Settings->DefaultLevel == OldPackagePath || Settings->StartupMap == OldPackagePath;
			const bool CreateRedirector = !CaseOnly && (!SourcePackage->IsNewlyCreated()
				|| !Snapshot.Incoming.at(OldPackagePath).empty() || ProjectReference);
			{
				if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Reject(Guard.error().ToString());
				if (Snapshot.Revision != GetAssetCatalogRevision() && !RevalidateAssetReferencers(Snapshot))
					return Reject("Rename participants changed during preparation.");
				const auto CurrentSource = InspectAssetDestination(OldPackagePath.GetView()), CurrentTarget = InspectAssetDestination(NewPackagePath.GetView());
				if (!CurrentSource.bContentWritable || !CurrentTarget.bContentWritable || CurrentSource.PhysicalPath != MountedPaths.at(OldPackagePath.ToString())
					|| CurrentTarget.PhysicalPath != MountedPaths.at(NewPackagePath.ToString()))
					return Reject("A source or destination mount changed while rename was preparing.");
				std::error_code Error;
				if (IsAssetRegistryProjectionFenced(OldPackagePath) || IsAssetRegistryProjectionFenced(NewPackagePath))
					return Reject("The rename source or destination requires registry reconciliation.");
				if (NewPackagePath != OldPackagePath && (CurrentTarget.bRegistryAssetExists
					|| std::filesystem::exists(CurrentTarget.PhysicalPath, Error) || Error))
					return Reject("The rename destination package is occupied.");
				if (const auto It = Fingerprints.find(SourcePackage); It != Fingerprints.end())
				{
					const auto Current = FFileHelper::HashFileXx128(CurrentSource.PhysicalPath);
					if (!Current) return Reject(Current.error().GetMessage());
					if (*Current != It->second) return Reject("The source file changed while rename was preparing.");
				}
			}
			if (CaseOnly || (!CreateRedirector && SourcePackage->GetTopLevelAssets().size() == 1))
			{
				if (SourcePackage->GetTopLevelAssets().size() != 1 && OldPackagePath.ToString() != NewPackagePath.ToString()) return Reject("A package spelling change cannot silently rename sibling assets.");
				if (!SourcePackage->RelocateAssetPackage(NewPackagePath)) return Reject("The package identity could not be updated.");
				DestinationPackage = SourcePackage;
			}
			else if (NewPackagePath == OldPackagePath) DestinationPackage = SourcePackage;
			else if (!FindPackage(NewPackagePath.GetView()))
			{
				DestinationPackage = CreatePackage(NewPackagePath);
				if (DestinationPackage) DestinationPackage->MarkAsNewlyCreated();
			}
			else return Reject("The rename destination package is occupied.");
			if (!DestinationPackage) return Reject("The destination package could not be created.");
			KeepPackage(DestinationPackage, Owners);
			const auto PreviousName = Object->GetFName();
			if (!Object->Rename(FName(Data.NewObjectPath.GetAssetPath().GetAssetName()), DestinationPackage)) return Reject("The object identity could not be updated.");
			Object->SetFlags(EObjectFlags::Public | EObjectFlags::Standalone);
			// The index still names the old package if a later item is referenced by this asset.
			const auto* Source = Snapshot.FindExact(OldPackagePath);
			if ((!Source || !Source->SoftDependencies.empty() || std::ranges::contains(Dirty, SourcePackage))
				&& !std::ranges::contains(Dirty, DestinationPackage)) Dirty.push_back(DestinationPackage);
			const bool Ready = Repair();
			// A new, unsaved asset may have only live referencers. Decide after the single repair pass.
			if (CreateRedirector || (!CaseOnly && (!ToSave.empty() || !Ready)))
			{
				auto* AliasPackage = SourcePackage->GetPackagePathIdentity() == OldPackagePath ? SourcePackage : CreatePackage(OldPackagePath);
				if (!AliasPackage) return Reject("The old identity package could not be created.");
				auto* Alias = NewObject<DAssetRedirector>(AliasPackage, PreviousName, EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional);
				if (!Alias) return Reject("The old identity redirector could not be created.");
				Alias->SetDestinationObject(Object);
				Owners.emplace_back(Alias);
			}
			PublishAssetRenamed(*Object, Data.OldObjectPath);
			Completed.push_back(Data);

			Destinations.push_back(Object);
			if (Ready && CreateRedirector && ProjectReference)
			{
				if (Settings->DefaultData == Data.OldObjectPath) SelectedData = Data.OldObjectPath.GetAssetPath();
				if (Settings->DefaultLevel == OldPackagePath || Settings->StartupMap == OldPackagePath)
				{
					if (std::ranges::all_of(SourcePackage->GetTopLevelAssets(), [&](auto* Export) {
						auto* Redirector = Cast<DAssetRedirector>(Export);
						return Redirector && Redirector->GetDestinationObject() && Redirector->GetDestinationObject()->GetPackage() == Object->GetPackage();
					})) ProjectPackages.push_back(OldPackagePath);
				}
			}
			return true;
		};
		for (size_t Index = 0; Index < Prepared.size(); ++Index) Success &= PerformAssetRename(Index);

		// Live identities are committed. Persistence failures can be retried without replaying events.
		if (SaveRenamed(Destinations, std::move(Referencers), Completed) && (!ProjectPackages.empty() || SelectedData.IsValid()))
			if (auto Failure = Settings->Fixup(ProjectPackages, SelectedData)) Reject(Failure->ToString());
		if (!Completed.empty()) PostRename.Broadcast(Completed);
		return Success;
	}
	using FRedirectorSelection = std::vector<TStrongObjectPtr<DObject>>;

	// Redirector chains and packages referring to multiple aliases share one publication.
	static auto GroupRedirectors(const FRedirectorSelection& Selection) -> std::vector<FRedirectorSelection>
	{
		if (Selection.size() < 2) return {Selection};
		std::vector<FPackagePath> Targets;
		for (const auto& Owner : Selection) Targets.push_back(Owner.Get()->GetPackage()->GetPackagePathIdentity());
		const auto References = CaptureAssetReferencers(Targets,
			EAssetReferencerRecords::None, EAssetReferencerScope::UpstreamRedirectors);
		// Union selections that touch the same owner without copying the registry graph.
		std::vector<size_t> Parent;
		std::unordered_map<FPackagePath, size_t> FirstOwner;
		std::unordered_set<FPackagePath> Visited;
		auto Root = [&](size_t Index) {
			while (Parent[Index] != Index)
			{
				Parent[Index] = Parent[Parent[Index]];
				Index = Parent[Index];
			}
			return Index;
		};
		for (size_t Index = 0; Index < Selection.size(); ++Index)
		{
			Parent.push_back(Index);
			auto Include = [&](const FPackagePath& Path) {
				const auto [It, Added] = FirstOwner.emplace(Path, Index);
				if (!Added) Parent[Root(Index)] = Root(It->second);
			};
			std::vector<FPackagePath> Pending{Targets[Index]};
			while (!Pending.empty())
			{
				const auto Path = Pending.back();
				Pending.pop_back();
				Include(Path);
				if (!Visited.insert(Path).second) continue;
				for (const auto& Edge : References.Incoming.at(Path))
				{
					if (Edge.Kind == EAssetReferenceKind::Redirect) Pending.push_back(Edge.SourcePackage);
					else Include(Edge.SourcePackage);
				}
			}
		}
		std::vector<FRedirectorSelection> Groups(Selection.size());
		for (size_t Index = 0; Index < Selection.size(); ++Index)
			Groups[Root(Index)].push_back(Selection[Index]);
		std::erase_if(Groups, [](const auto& Group) { return Group.empty(); });
		return Groups;
	}

	static auto FixupRedirectorGroup(FRedirectorSelection& Selection, ERedirectFixupMode Mode) -> void
	{
		std::vector<TStrongObjectPtr<DObject>> SiblingOwners;
		std::vector<FPackagePath> Paths;
		std::vector<FAssetRenameData> Repairs;
		std::vector<std::vector<FSoftObjectPath>> Chains;
		auto ResolveRepair = [&](const FSoftObjectPath& Old) {
			auto Resolved = ResolveAssetObjectPathForOperation(Old);
			if (!Resolved || !Resolved.FinalPath.IsTopLevelAsset() || Resolved.FinalPath == Old)
				return Reject("Cannot resolve redirector " + Old.ToString());
			Repairs.emplace_back(Old, Resolved.FinalPath);
			Chains.push_back(std::move(Resolved.RedirectChain));
			return true;
		};
		for (const auto& Owner : Selection)
		{
			auto* Alias = static_cast<DAssetRedirector*>(Owner.Get());
			auto* Package = Alias->GetPackage();
			auto* Destination = Alias->GetDestinationObject();
			if (!Package || !Destination) { Reject("A selected redirector has no live destination."); return; }
			FSoftObjectPath Old;
			if (!FSoftObjectPath::TryCreate(Alias->GetObjectPath(), Old)) { Reject("Invalid redirector path."); return; }
			for (auto* Export : Package->GetTopLevelAssets())
				if (std::ranges::none_of(Selection, [&](const auto& Selected) { return Selected.Get() == Export; })) SiblingOwners.emplace_back(Export);
			if (!SaveRenamed(std::span{&Destination, 1})) return;
			if (!ResolveRepair(Old)) return;
			const auto Exports = Package->GetTopLevelAssets();
			const bool WholeAliasPackage = std::ranges::all_of(Exports, [&](auto* Export) {
				auto* Other = Cast<DAssetRedirector>(Export);
				return Other && Other->GetDestinationObject() && Other->GetDestinationObject()->GetPackage() == Destination->GetPackage()
					&& std::ranges::any_of(Selection, [&](const auto& Selected) { return Selected.Get() == Export; });
			});
			if (WholeAliasPackage && !std::ranges::contains(Paths, Old.GetPackagePath())) Paths.push_back(Old.GetPackagePath());
		}

		// Include upstream package aliases before loading referencers. Shared owners save once.
		std::vector<FPackagePath> Targets;
		for (const auto& Repair : Repairs) Targets.push_back(Repair.OldObjectPath.GetPackagePath());
		auto Snapshot = CaptureAssetReferencers(Targets,
			EAssetReferencerRecords::TargetsAndSources, EAssetReferencerScope::UpstreamRedirectors);
		for (size_t Index = 0; Index < Paths.size(); ++Index)
		{
			for (const auto& Edge : Snapshot.Incoming.at(Paths[Index]))
			{
				if (Edge.Kind != EAssetReferenceKind::Redirect) continue;
				const auto& Upstream = Edge.SourcePackage;
				if (std::ranges::contains(Paths, Upstream)) continue;
				const auto* Data = Snapshot.FindExact(Upstream);
				if (!Data || !std::ranges::all_of(Data->TopLevelAssets, &FAssetData::IsRedirector))
				{ Reject("A mixed upstream package still needs repair: " + Upstream.ToString()); return; }
				Paths.push_back(Upstream);
				for (const auto& Asset : Data->TopLevelAssets)
				{
					const FSoftObjectPath Old(Asset.AssetPath);
					if (!ResolveRepair(Old)) return;
				}
			}
		}
		auto MatchesResolution = [&](size_t Index, uint64 Revision) {
			const auto Resolution = ResolveAssetObjectPathForOperation(Repairs[Index].OldObjectPath);
			return Resolution && Resolution.CatalogRevision == Revision
				&& Resolution.FinalPath == Repairs[Index].NewObjectPath && Resolution.RedirectChain == Chains[Index];
		};
		FProjectReferences Settings;
		{
			std::vector<TStrongObjectPtr<DObject>> Owners;
			std::vector<DPackage*> ToSave;
			const auto Candidates = LoadReferencingPackages(Repairs, Snapshot, Owners);
			if (auto Read = Settings.Read(); !Read) { Reject(Read.error().ToString()); return; }
			// Loading a referencer can run callbacks. The incoming closure and
			// forward resolutions must still describe the same repair.
			if (!RevalidateAssetReferencers(Snapshot))
			{ Reject("Redirector participants changed before repair."); return; }
			for (size_t Index = 0; Index < Repairs.size(); ++Index)
				if (!MatchesResolution(Index, Snapshot.Revision))
				{ Reject("Redirector destination changed before repair."); return; }
			const bool Ready = RepairReferences(Repairs, Snapshot, Candidates, CollectDirtyPackages(Owners), ToSave);
			if (!SaveReferencingPackages(ToSave, Repairs) || !Ready) return;
			// Publication clears each saved fence. A catalog callback can fence a package again.
			for (const auto* Package : ToSave)
				if (IsAssetRegistryProjectionFenced(Package->GetPackagePathIdentity()))
				{ Reject("Saved referencer requires a registry refresh: " + Package->GetPackagePathIdentity().ToString()); return; }
		}

		for (size_t Index = 0; Index < Selection.size(); ++Index)
		{
			auto* Alias = Selection[Index].Get();
			auto* Package = Alias->GetPackage();
			const auto& Old = Repairs[Index].OldObjectPath;
			if (std::ranges::contains(Paths, Old.GetPackagePath())) continue;
			if (Mode == ERedirectFixupMode::DeleteFixedUpRedirectors)
			{
				if (Snapshot.Revision != GetAssetCatalogRevision())
					Snapshot = CaptureAssetReferencers(Targets, EAssetReferencerRecords::TargetsAndSources);
				if (HasPersistentAliasReferences(Old, Snapshot))
				{ Reject("Persistent references still require the selected redirector; it is retained."); continue; }
			}
			const bool PackageReference = Settings.DefaultLevel == Old.GetPackagePath() || Settings.StartupMap == Old.GetPackagePath();
			// A previous settings write may still need to reload the active project.
			if (auto Failure = Settings.Fixup({}, Old.GetAssetPath())) { Reject(Failure->ToString()); return; }
			if (Mode == ERedirectFixupMode::LeaveFixedUpRedirectors) continue;
			if (PackageReference)
			{ Reject("A project map setting cannot distinguish the selected redirector from its siblings; the alias is retained."); continue; }
			FReferencerInformationList References;
			const std::array<const TStrongObjectPtr<DObject>*, 1> Retained{&Selection[Index]};
			if (Alias->HasAnyInternalFlags(EObjectInternalFlags::RootSet)
				|| FindObjectReferencers(Alias, std::span{&Alias, 1}, References, Retained)
				|| !References.ExternalReferences.empty())
			{ Reject("A selected redirector is still referenced by a live object or native owner."); continue; }
			// Settings reload or native callbacks may have published new references.
			if (Snapshot.Revision != GetAssetCatalogRevision())
			{
				Snapshot = CaptureAssetReferencers(Targets, EAssetReferencerRecords::TargetsAndSources);
				if (HasPersistentAliasReferences(Old, Snapshot))
				{ Reject("The updated catalog no longer permits redirector removal."); continue; }
			}
			if (!MatchesResolution(Index, Snapshot.Revision))
			{ Reject("Redirector destination changed before removal."); continue; }
			Alias->SetTransient(true);
			Package->MarkDirty();
			const auto Written = SavePackageDetailed(Package);
			const bool Saved = Written.Succeeded();
			if (!Written.IsCommitted())
			{
				Alias->SetTransient(false);
				Reject(Written.Error ? Written.Error->ToString() : "Could not save the remaining sibling assets.");
				continue;
			}
			MarkObjectHierarchyAsGarbage(Alias);
			RequestGarbageCollection();
			if (!Saved) Reject(Written.Error->ToString());
		}
		Selection.clear();
		SiblingOwners.clear();
		if (Paths.empty()) return;
		const auto Failure = Mode == ERedirectFixupMode::DeleteFixedUpRedirectors
			? AssetToolsPrivate::RemoveRedirectors(Paths, Settings) : Settings.Fixup(Paths);
		if (Failure) Reject(Failure->ToString());
	}
	auto AssetToolsPrivate::FAssetRenameManager::FixupReferencers(std::span<DAssetRedirector* const> Objects, ERedirectFixupMode Mode) const -> void
	{
		check(IsInGameThread());
		if (bFixing || bRenaming) { Reject("An asset identity operation is already running."); return; }
		if (Objects.empty()) return;
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) { Reject(Guard.error().ToString()); return; }
		TGuardValue Guard(bFixing, true);
		FRedirectorSelection Selection;
		for (auto* Object : Objects)
			if (Object && !Object->IsGarbage() && Object->GetPackage()
				&& std::ranges::none_of(Selection, [&](const auto& Owner) { return Owner.Get() == Object; }))
				Selection.emplace_back(Object);
		auto Groups = GroupRedirectors(Selection);
		Selection.clear();
		for (auto& Group : Groups) FixupRedirectorGroup(Group, Mode);
	}

}

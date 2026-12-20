#include "Asset/References.h"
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
#include "DObject/Archive.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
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
		auto KeepPackage(DPackage* Package, std::vector<FStrongObjectPtr>& Owners) -> void
		{
			Owners.emplace_back(Package);
			for (auto* Object : Package->GetTopLevelAssets()) Owners.emplace_back(Object);
		}
		// The registry already answers package queries. Only sibling exports need an exact disk read.
		auto HasPersistentAliasReferences(const FSoftObjectPath& Alias, const FAssetRegistrySnapshot& Snapshot,
			const DPackage* OnlySource = nullptr) -> bool
		{
			const auto* Target = Snapshot.Catalog.FindExact(Alias.GetPackagePath());
			FPackagePath Previous;
			for (const auto& Edge : Snapshot.References.FindReferencers(Alias.GetPackagePath()))
			{
				if (Edge.SourcePackage == Previous) continue;
				if (OnlySource && OnlySource->GetPackagePathIdentity() != Edge.SourcePackage) continue;
				Previous = Edge.SourcePackage;
				if (!Target || Target->TopLevelAssets.size() <= 1) return true;
				const auto* Source = Snapshot.Catalog.FindExact(Edge.SourcePackage);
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
			if (!FSoftObjectPath::TryCreate(Mapping.NewObjectPath.ToString() + Text.substr(Prefix.size()), After)) return {};
			return After;
		}

		// Reflected hard fields can still hold a live redirector. Native serializers
		// also expose soft paths that are invisible to reflected property traversal.
		class FRedirectArchive final : public FObjectArchive
		{
		public:
			FRedirectArchive(DPackage* InOwner, std::span<const FAssetRenameData> InMappings)
				: FObjectArchive({.Purpose = EArchivePurpose::Discovery,
					.Capabilities = EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
						| EArchiveCapability::ObjectReferences | EArchiveCapability::SoftObjectReferences
						| EArchiveCapability::CustomVersions, .bPersistent = true}), Owner(InOwner), Mappings(InMappings) {}

			auto SerializeRawBytes(FMutableByteView) -> void override {}
			auto SerializeBulkData(FArchiveBulkDataValue&, const FArchiveBulkDataParameters&) -> void override {}
			auto SerializeWeakObjectReference(FWeakObjectPtr&) -> void override {}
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
		};
	}

	static auto SaveRenamed(DObject* Asset) -> bool
	{
		auto* Package = Asset->GetPackage();
		FSavePackageResult Result;
		if (Package->IsDirty() || Package->IsNewlyCreated())
			Result = SavePackageDetailed(Package);
		if (!Result)
		{
			FFeedbackContext::Get().Error(Package->GetPackagePath() + ": " + Result.Error->ToString());
			if (!IsPackageSaveCommitted(Result)) return false;
		}
		bool Success = Result.Succeeded() && !IsAssetRegistryProjectionFenced(Package->GetPackagePathIdentity());
		// A retry of an already committed identity also retries its unsaved aliases.
		std::vector<FStrongObjectPtr> Owners;
		std::vector<DPackage*> Aliases;
		for (auto* Alias : GDObjectArray.GetObjectsOfClass<DAssetRedirector>(EObjectQueryScope::LiveOnly))
			if (Alias->GetDestinationObject() == Asset
				&& Alias->GetPackage() != Package && Alias->GetPackage()->IsDirty()
				&& !std::ranges::contains(Aliases, Alias->GetPackage()))
			{ Aliases.push_back(Alias->GetPackage()); KeepPackage(Alias->GetPackage(), Owners); }
		if (!DEditorLoadingAndSavingUtils::SavePackages(Aliases, false)) Success = false;
		return Success;
	}

	static auto LoadReferencingPackages(std::span<const FAssetRenameData> Mappings, const FAssetReferenceIndex& References,
		std::vector<DPackage*>& Packages, std::vector<FStrongObjectPtr>& Owners) -> bool
	{
		bool Loaded = true;
		std::unordered_set<FPackagePath> Seen;
		for (const auto& Mapping : Mappings)
			for (const auto& Edge : References.FindReferencers(Mapping.OldObjectPath.GetPackagePath()))
			{
				if (Edge.Kind == EAssetReferenceKind::Redirect) continue;
				// A source may have both hard and soft edges to the same package.
				if (Mapping.bOnlyFixSoftReferences && Edge.Kind != EAssetReferenceKind::SoftObject) continue;
				if (!Seen.insert(Edge.SourcePackage).second) continue;
				if (auto* Package = LoadPackage(Edge.SourcePackage))
				{
					Packages.push_back(Package);
					KeepPackage(Package, Owners);
				}
				else
				{
					Loaded = false;
					FFeedbackContext::Get().Warning(std::format("Could not load {} while repairing references to {}.",
						Edge.SourcePackage.ToString(), Mapping.OldObjectPath.ToString()));
				}
			}
		return Loaded;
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

	static auto RepairReferences(std::span<const FAssetRenameData> Mappings, const FAssetRegistrySnapshot& Snapshot,
		std::vector<DPackage*>& ToSave, std::vector<FStrongObjectPtr>& Owners) -> bool
	{
		const bool SoftOnly = std::ranges::all_of(Mappings, &FAssetRenameData::bOnlyFixSoftReferences);
		std::unordered_set<DPackage*> Indexed(ToSave.begin(), ToSave.end());
		for (auto* Package : FEditorFileUtils::GetDirtyPackages(true, true))
			if (!Package->IsPlayInEditor() && Package->IsFullyLoaded() && !Indexed.contains(Package))
			{
				ToSave.push_back(Package);
				KeepPackage(Package, Owners);
			}

		bool Ready = true;
		std::erase_if(ToSave, [&](DPackage* Package) {
			FRedirectArchive Archive(Package, Mappings);
			for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::LiveOnly))
			{
				if (Object == Package || Object->HasAnyObjectFlags(EObjectFlags::Transient) || Cast<DAssetRedirector>(Object)) continue;
				{
					auto Scope = Archive.EnterObject(*Object);
					Object->Serialize(Archive);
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

	static auto PerformAssetRename(FAssetRenameData& Data, std::vector<FStrongObjectPtr>& RequestOwners,
		FAssetRegistrySnapshot& Snapshot, std::vector<FAssetRenameData>& Completed) -> bool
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
		if (Snapshot.Revision != GetAssetCatalogRevision()) Snapshot = CaptureAssetRegistrySnapshot();
		if (!Snapshot.References.IsComplete()) return Reject("Rename requires complete reference indexing.");
		const auto OldPackagePath = Data.OldObjectPath.GetPackagePath();
		const auto NewPackagePath = Data.NewObjectPath.GetPackagePath();
		const bool CaseOnly = Data.OldObjectPath == Data.NewObjectPath;
		DPackage* SourcePackage = Object ? Object->GetPackage() : nullptr;
		DPackage* DestinationPackage = nullptr;
		FAssetDestinationValidation SourceDestination, Destination;
		std::optional<FXxHash128> SourceFingerprint;
		if (!Data.bOnlyFixSoftReferences)
		{
			if (!Data.OldObjectPath.IsTopLevelAsset() || !Data.NewObjectPath.IsTopLevelAsset())
				return Reject("Physical rename requires top-level assets.");
			if (!Object)
			{
				std::optional<UnifiedError::FError> Error;
				Object = LoadObject(Data.OldObjectPath, nullptr, nullptr, &Error);
				if (!Object) return Reject(Error ? Error->ToString() : "The rename source is unavailable.");
				RequestOwners.emplace_back(Object);
				Data.Asset = TWeakObjectPtr<DObject>(Object);
				SourcePackage = Object->GetPackage();
			}
			if (!SourcePackage || Cast<DAssetRedirector>(Object)) return Reject("Rename requires a packaged asset.");
			if (Object->GetObjectPath() == Data.NewObjectPath.ToString())
			{
				SaveRenamed(Object);
				return true;
			}
			if (Object->GetObjectPath() != Data.OldObjectPath.ToString()) return Reject("The rename source identity changed.");
			if (SourcePackage->FindTopLevelAsset(Object->GetFName()) != Object) return Reject("Rename requires a registered top-level object.");

			SourceDestination = InspectAssetDestination(OldPackagePath.GetView());
			Destination = InspectAssetDestination(NewPackagePath.GetView());
			if (!SourceDestination.bMountedDestination || !SourceDestination.bContentWritable
				|| !Destination.bMountedDestination || !Destination.bContentWritable)
				return Reject("Rename requires writable mounted source and destination packages.");
			if (!SourcePackage->IsNewlyCreated())
			{
				const auto Fingerprint = FFileHelper::HashFileXx128(SourceDestination.PhysicalPath);
				if (!Fingerprint) return Reject(Fingerprint.error().GetMessage());
				const auto Base = SourcePackage->GetDiskImageDigest();
				if (Base != FXxHash128{} && Base != *Fingerprint) return Reject("The saved source changed outside the loaded package; reload it before renaming.");
				SourceFingerprint = *Fingerprint;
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
		const bool bWasDirty = SourcePackage && SourcePackage->IsDirty();
		std::vector<FStrongObjectPtr> Owners;
		if (SourcePackage) KeepPackage(SourcePackage, Owners);
		const std::span<const FAssetRenameData> Mappings{&Data, 1};
		// Load while the old identity still resolves. Hard pointers survive the move.
		std::vector<DPackage*> ToSave;
		bool Ready = LoadReferencingPackages(Mappings, Snapshot.References, ToSave, Owners);
		if (SourcePackage && (Object->GetPackage() != SourcePackage || SourcePackage->IsDirty() != bWasDirty)) return Reject("The source changed while rename was preparing.");
		if (Data.bOnlyFixSoftReferences)
		{
			Ready &= RepairReferences(Mappings, Snapshot, ToSave, Owners);
			if (Ready) Completed.push_back(Data);
			SaveReferencingPackages(ToSave, Mappings);
			return Ready;
		}

		FProjectReferences Settings;
		if (auto Read = Settings.Read(); !Read) return Reject(Read.error().ToString());
		const bool ProjectReference = Settings.DefaultData == Data.OldObjectPath
			|| Settings.DefaultLevel == OldPackagePath || Settings.StartupMap == OldPackagePath;
		const bool CreateRedirector = !CaseOnly && (!SourcePackage->IsNewlyCreated()
			|| !Snapshot.References.FindReferencers(OldPackagePath).empty() || ProjectReference);
		{
			if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Reject(Guard.error().ToString());
			const auto CurrentSource = InspectAssetDestination(OldPackagePath.GetView()), CurrentTarget = InspectAssetDestination(NewPackagePath.GetView());
			if (!CurrentSource.bContentWritable || !CurrentTarget.bContentWritable || CurrentSource.PhysicalPath != SourceDestination.PhysicalPath || CurrentTarget.PhysicalPath != Destination.PhysicalPath)
				return Reject("A source or destination mount changed while rename was preparing.");
			if (SourceFingerprint)
			{
				const auto Current = FFileHelper::HashFileXx128(SourceDestination.PhysicalPath);
				if (!Current) return Reject(Current.error().GetMessage());
				if (*Current != *SourceFingerprint) return Reject("The source file changed while rename was preparing.");
			}
		}
		if (CaseOnly || (!CreateRedirector && SourcePackage->GetTopLevelAssets().size() == 1))
		{
			if (SourcePackage->GetTopLevelAssets().size() != 1 && OldPackagePath.ToString() != NewPackagePath.ToString()) return Reject("A package spelling change cannot silently rename sibling assets.");
			if (!SourcePackage->RelocateAssetPackage(NewPackagePath)) return Reject("The package identity could not be updated.");
			DestinationPackage = SourcePackage;
		}
		else if (NewPackagePath == OldPackagePath) DestinationPackage = SourcePackage;
		else if (!FindPackage(NewPackagePath.GetView())) DestinationPackage = CreatePackage(NewPackagePath);
		else return Reject("The rename destination package is occupied.");
		if (!DestinationPackage) return Reject("The destination package could not be created.");
		KeepPackage(DestinationPackage, Owners);
		const auto PreviousName = Object->GetFName();
		if (!Object->Rename(FName(Data.NewObjectPath.GetAssetPath().GetAssetName()), DestinationPackage)) return Reject("The object identity could not be updated.");
		Object->SetFlags(EObjectFlags::Public | EObjectFlags::Standalone);
		Ready &= RepairReferences(Mappings, Snapshot, ToSave, Owners);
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

		// Identity is committed. Persistence failures are reported separately and can be retried.
		if (!SaveRenamed(Object)) return true;
		std::erase_if(ToSave, [&](auto* Package) { return Package == SourcePackage || Package == Object->GetPackage(); });
		if (SaveReferencingPackages(ToSave, Mappings) && Ready && CreateRedirector && ProjectReference)
		{
			const bool WholePackage = std::ranges::all_of(SourcePackage->GetTopLevelAssets(), [&](auto* Export) {
				auto* Redirector = Cast<DAssetRedirector>(Export);
				return Redirector && Redirector->GetDestinationObject() && Redirector->GetDestinationObject()->GetPackage() == Object->GetPackage();
			});
			const auto Failure = WholePackage
				? Settings.Fixup(std::span{&OldPackagePath, 1})
				: Settings.Fixup({}, Data.OldObjectPath.GetAssetPath());
			if (Failure) Reject(Failure->ToString());
		}
		return true;
	}

	auto AssetToolsPrivate::FAssetRenameManager::RenameAssets(std::span<const FAssetRenameData> Input) -> bool
	{
		check(IsInGameThread());
		if (bRenaming || bFixing) return Reject("An asset identity operation is already running.");
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Reject(Guard.error().ToString());
		auto Snapshot = CaptureAssetRegistrySnapshot();
		TGuardValue Guard(bRenaming, true);
		std::vector<FAssetRenameData> Items(Input.begin(), Input.end());
		std::vector<FStrongObjectPtr> Owners;
		for (auto& Data : Items)
		{
			auto* Object = Data.Asset.Get();
			Owners.emplace_back(Object);
			if (!Data.OldObjectPath.IsValid() && Object) FSoftObjectPath::TryCreate(Object->GetObjectPath(), Data.OldObjectPath);
		}
		bool Success = true;
		std::vector<FAssetRenameData> Completed;
		for (auto& Item : Items) Success &= PerformAssetRename(Item, Owners, Snapshot, Completed);
		if (!Completed.empty()) PostRename.Broadcast(Completed);
		return Success;
	}
	using FRedirectorSelection = std::vector<FStrongObjectPtr>;

	// Redirector chains and packages referring to multiple aliases share one publication.
	static auto GroupRedirectors(const FRedirectorSelection& Selection, const FAssetReferenceIndex& References) -> std::vector<FRedirectorSelection>
	{
		if (Selection.size() < 2) return {Selection};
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
			std::vector<FPackagePath> Pending{Selection[Index].Get()->GetPackage()->GetPackagePathIdentity()};
			while (!Pending.empty())
			{
				const auto Path = Pending.back();
				Pending.pop_back();
				Include(Path);
				if (!Visited.insert(Path).second) continue;
				for (const auto& Edge : References.FindReferencers(Path))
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

	static auto FixupRedirectorGroup(FRedirectorSelection& Selection, ERedirectFixupMode Mode, FAssetRegistrySnapshot& Snapshot) -> void
	{
		std::vector<FStrongObjectPtr> SiblingOwners;
		std::vector<FPackagePath> Paths;
		std::vector<FAssetRenameData> Repairs;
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
			if (!SaveRenamed(Destination)) return;
			const auto Resolved = ResolveAssetObjectPathForOperation(Old);
			if (!Resolved || !Resolved.FinalPath.IsTopLevelAsset() || Resolved.FinalPath == Old)
			{ Reject("Cannot resolve redirector " + Old.ToString()); return; }
			Repairs.emplace_back(Old, Resolved.FinalPath);
			const auto Exports = Package->GetTopLevelAssets();
			const bool WholeAliasPackage = std::ranges::all_of(Exports, [&](auto* Export) {
				auto* Other = Cast<DAssetRedirector>(Export);
				return Other && Other->GetDestinationObject() && Other->GetDestinationObject()->GetPackage() == Destination->GetPackage()
					&& std::ranges::any_of(Selection, [&](const auto& Selected) { return Selected.Get() == Export; });
			});
			if (WholeAliasPackage && !std::ranges::contains(Paths, Old.GetPackagePath())) Paths.push_back(Old.GetPackagePath());
		}

		// Include upstream package aliases before loading referencers. Shared owners save once.
		if (Snapshot.Revision != GetAssetCatalogRevision()) Snapshot = CaptureAssetRegistrySnapshot();
		if (!Snapshot.References.IsComplete()) { Reject("Fix-up requires complete reference indexing."); return; }
		for (size_t Index = 0; Index < Paths.size(); ++Index)
		{
			for (const auto& Edge : Snapshot.References.FindReferencers(Paths[Index]))
			{
				if (Edge.Kind != EAssetReferenceKind::Redirect) continue;
				const auto& Upstream = Edge.SourcePackage;
				if (std::ranges::contains(Paths, Upstream)) continue;
				const auto* Data = Snapshot.Catalog.FindExact(Upstream);
				if (!Data || !std::ranges::all_of(Data->TopLevelAssets, &FAssetData::IsRedirector))
				{ Reject("A mixed upstream package still needs repair: " + Upstream.ToString()); return; }
				Paths.push_back(Upstream);
				for (const auto& Asset : Data->TopLevelAssets)
				{
					const FSoftObjectPath Old(Asset.AssetPath);
					const auto Resolved = ResolveAssetObjectPathForOperation(Old);
					if (!Resolved || !Resolved.FinalPath.IsTopLevelAsset() || Resolved.FinalPath == Old)
					{ Reject("Cannot resolve redirector " + Old.ToString()); return; }
					Repairs.emplace_back(Old, Resolved.FinalPath);
				}
			}
		}
		FProjectReferences Settings;
		{
			std::vector<FStrongObjectPtr> Owners;
			std::vector<DPackage*> ToSave;
			bool Ready = LoadReferencingPackages(Repairs, Snapshot.References, ToSave, Owners);
			if (auto Read = Settings.Read(); !Read) { Reject(Read.error().ToString()); return; }
			Ready &= RepairReferences(Repairs, Snapshot, ToSave, Owners);
			if (!SaveReferencingPackages(ToSave, Repairs) || !Ready) return;
			// Publication clears each saved fence. A catalog callback can fence a package again.
			for (const auto& Path : CaptureAssetRegistryProjectionFences())
				if (std::ranges::contains(ToSave, Path, &DPackage::GetPackagePathIdentity))
				{ Reject("Saved referencer requires a registry refresh: " + Path.ToString()); return; }
		}

		for (size_t Index = 0; Index < Selection.size(); ++Index)
		{
			auto* Alias = Selection[Index].Get();
			auto* Package = Alias->GetPackage();
			const auto& Old = Repairs[Index].OldObjectPath;
			if (std::ranges::contains(Paths, Old.GetPackagePath())) continue;
			if (Mode == ERedirectFixupMode::DeleteFixedUpRedirectors)
			{
				if (Snapshot.Revision != GetAssetCatalogRevision()) Snapshot = CaptureAssetRegistrySnapshot();
				if (!Snapshot.References.IsComplete() || HasPersistentAliasReferences(Old, Snapshot))
				{ Reject("Persistent references still require the selected redirector; it is retained."); continue; }
			}
			const bool PackageReference = Settings.DefaultLevel == Old.GetPackagePath() || Settings.StartupMap == Old.GetPackagePath();
			// A previous settings write may still need to reload the active project.
			if (auto Failure = Settings.Fixup({}, Old.GetAssetPath())) { Reject(Failure->ToString()); return; }
			if (Mode == ERedirectFixupMode::LeaveFixedUpRedirectors) continue;
			if (PackageReference)
			{ Reject("A project map setting cannot distinguish the selected redirector from its siblings; the alias is retained."); continue; }
			FReferencerInformationList References;
			const std::array<const FStrongObjectPtr*, 1> Retained{&Selection[Index]};
			if (Alias->HasAnyInternalFlags(EObjectInternalFlags::RootSet)
				|| FindObjectReferencers(Alias, std::span{&Alias, 1}, References, Retained)
				|| !References.ExternalReferences.empty())
			{ Reject("A selected redirector is still referenced by a live object or native owner."); continue; }
			// Settings reload or native callbacks may have published new references.
			if (Snapshot.Revision != GetAssetCatalogRevision())
			{
				Snapshot = CaptureAssetRegistrySnapshot();
				if (!Snapshot.References.IsComplete() || HasPersistentAliasReferences(Old, Snapshot))
				{ Reject("The updated catalog no longer permits redirector removal."); continue; }
			}
			Alias->SetTransient(true);
			Package->MarkDirty();
			const auto Written = SavePackageDetailed(Package);
			const bool Saved = Written.Succeeded();
			if (!IsPackageSaveCommitted(Written))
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
		if (Mode == ERedirectFixupMode::DeleteFixedUpRedirectors && Snapshot.Revision != GetAssetCatalogRevision())
			Snapshot = CaptureAssetRegistrySnapshot();
		const auto Failure = Mode == ERedirectFixupMode::DeleteFixedUpRedirectors
			? AssetToolsPrivate::RemoveRedirectors(Paths, Snapshot, Settings) : Settings.Fixup(Paths);
		if (Failure) Reject(Failure->ToString());
	}
	auto AssetToolsPrivate::FAssetRenameManager::FixupReferencers(std::span<DAssetRedirector* const> Objects, ERedirectFixupMode Mode) const -> void
	{
		check(IsInGameThread());
		if (bFixing || bRenaming) { Reject("An asset identity operation is already running."); return; }
		if (Objects.empty()) return;
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) { Reject(Guard.error().ToString()); return; }
		auto Snapshot = CaptureAssetRegistrySnapshot();
		const auto& References = Snapshot.References;
		if (!References.IsComplete()) { Reject("Fix-up requires complete asset discovery and reference indexing."); return; }
		TGuardValue Guard(bFixing, true);
		FRedirectorSelection Selection;
		for (auto* Object : Objects)
			if (Object && !Object->IsGarbage() && Object->GetPackage()
				&& std::ranges::none_of(Selection, [&](const auto& Owner) { return Owner.Get() == Object; }))
				Selection.emplace_back(Object);
		auto Groups = GroupRedirectors(Selection, References);
		Selection.clear();
		for (auto& Group : Groups) FixupRedirectorGroup(Group, Mode, Snapshot);
	}

}

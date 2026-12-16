#include "Asset/PackageInventory.h"
#include "Asset/References.h"
#include "AssetMutationInternal.h"
#include "AssetTools/AssetRenameReferences.h"
#include "AssetMutationStagingInternal.h"
#include "Asset/PackageEditing.h"
#include "Asset/Load.h"
#include "AssetRegistry/Publication.h"
#include "Asset/AssetWriteErrors.h"
#include "Asset/RegistryOperations.h"

#include "CoreGlobals.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Package.h"
#include "Misc/FileHelper.h"
#include "Misc/FileTime.h"
#include "HAL/PlatformFile.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	using AssetToolsPrivate::FAssetReferenceFixup;
	using AssetToolsPrivate::FSoftObjectPathFixup;
	using AssetToolsPrivate::CollectSoftObjectPathFixups;
	using AssetToolsPrivate::EAssetMutationPublicationRole;
	using AssetToolsPrivate::FAssetMutationStaging;
	using AssetToolsPrivate::FAssetMutationStagingEntry;
	using AssetToolsPrivate::InitializeMutationStaging;
	using AssetToolsPrivate::PublishRelocationFile;
	using AssetToolsPrivate::StageMutationEntry;

	namespace
	{
		auto LoadBulkClosure(std::string_view PhysicalPath,
			FByteBuffer& OutBytes) -> std::optional<UnifiedError::FError>
		{
			OutBytes.clear();
			std::filesystem::path BulkPath(PhysicalPath);
			BulkPath.replace_extension(".dbulk");
			std::error_code ErrorCode;
			if (!std::filesystem::is_regular_file(BulkPath, ErrorCode))
			{
				if (!ErrorCode || ErrorCode == std::errc::no_such_file_or_directory)
					return {};
				return ToError(FFileSystemError{std::format("Failed to inspect: {}.", FFilePath(BulkPath).generic_string()), ErrorCode});
			}
			auto Loaded = FFileHelper::LoadFileToArray(BulkPath);
			if (!Loaded) return ToError(Loaded.error());
			OutBytes = std::move(*Loaded);
			return {};
		}

		struct FFixupPackageState
		{
			FPackagePath SourcePath;
			size_t StagingEntry = 0;
			DPackage* LoadedPackage = nullptr;
		};

		struct FFixupStoreState
		{
			FAssetReferenceStoreSnapshot Snapshot;
			FAssetReferenceStoreRewriteContribution Contribution;
		};

		auto FindFixupDestination(
			const FPackagePath& Source,
			std::span<const FAssetPackageReferenceMapping> Mappings)
			-> const FPackagePath*
		{
			const auto It = std::ranges::find(
				Mappings,
				Source,
				&FAssetPackageReferenceMapping::SourcePath);
			return It == Mappings.end() ? nullptr : &It->DestinationPath;
		}
	}

	struct FAssetRedirectorFixupState
	{
		EPackageAliasFixupMode Mode = EPackageAliasFixupMode::RewriteAndDelete;
		uint64 ExpectedRegistryRevision = 0;
		uint64 ExpectedStoreRevision = 0;
		std::vector<FPackagePath> Redirectors;
		std::vector<FAssetPackageReferenceMapping> Mappings;
		std::vector<FFixupPackageState> Packages;
		std::vector<FSoftObjectPathFixup> SoftReferences;
		std::vector<FFixupStoreState> Stores;
		FAssetMutationStaging Staging;
	};

	static auto PrepareRedirectorFixupState(
		std::span<const FPackagePath> Redirectors,
		EPackageAliasFixupMode Mode, FAssetReferenceFixup& Facts,
		FAssetRedirectorFixupState& State) -> std::optional<UnifiedError::FError>
	{
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Guard.error();
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (Redirectors.empty())
			return UnifiedError::FError{AssetWriteErrors::InvalidPath,
				"Redirector Fix Up requires at least one redirector."};
		if (Mode == EPackageAliasFixupMode::RewriteAndDelete
			&& !CaptureAssetReferenceIndex().IsComplete())
			return UnifiedError::FError{AssetWriteErrors::StaleData,
				"Redirector Fix Up cannot delete aliases because the reference index is incomplete."};

		const auto& Prepared = Facts.GetRegistry();
		const auto FindPrepared = [&](const FPackagePath& Path) -> const FPackageData* {
			const auto It = Prepared.Catalog.Assets.find(Path);
			return It == Prepared.Catalog.Assets.end() ? nullptr : &It->second;
		};
		State.Mode = Mode;
		State.ExpectedRegistryRevision = Prepared.Revision;
		InitializeMutationStaging(State.Staging);

		std::unordered_set<FPackagePath> Closure;
		std::vector<FPackagePath> Pending(Redirectors.begin(), Redirectors.end());
		while (!Pending.empty())
		{
			FPackagePath Alias = std::move(Pending.back());
			Pending.pop_back();
			if (!Alias.IsValid())
				return UnifiedError::FError{AssetWriteErrors::InvalidPath,
					"Redirector Fix Up contains an invalid path."};
			if (!Closure.insert(Alias).second) continue;
			const FPackageData* Data = FindPrepared(Alias);
			if (!Data)
				return UnifiedError::FError{AssetWriteErrors::NotFound, std::format(
					"Fix Up redirector {} is not registered.", Alias.ToString())};
			if (!(!Data->TopLevelAssets.empty() && std::ranges::all_of(Data->TopLevelAssets, &FAssetData::IsRedirector)))
				return UnifiedError::FError{AssetWriteErrors::InvalidData, std::format(
					"Fix Up selection {} is not a redirector.", Alias.ToString())};
			if (IsPackageLoading(Alias))
				return UnifiedError::FError{AssetWriteErrors::InUse,
					"A selected redirector is currently loading."};
			if (Mode == EPackageAliasFixupMode::RewriteAndDelete
				&& FindResidentPackage(Alias))
				return UnifiedError::FError{AssetWriteErrors::InUse,
					"A loaded redirector must be unloaded before Fix Up deletion."};
			for (FPackagePath Upstream : FindRedirectorsTo(Alias))
				Pending.push_back(std::move(Upstream));
		}
		State.Redirectors.assign(Closure.begin(), Closure.end());
		std::ranges::sort(State.Redirectors,
			[](const FPackagePath& Left, const FPackagePath& Right) {
				return Left.GetView() < Right.GetView();
			});
		for (const FPackagePath& Alias : State.Redirectors)
		{
			const FPackagePathResolveResult Resolution = ResolvePackagePathForOperation(Alias);
			if (!Resolution)
				return UnifiedError::FError{AssetWriteErrors::InvalidData, std::format(
					"Fix Up could not resolve {} (state {}).", Alias.ToString(),
					static_cast<uint32>(Resolution.State))};
			FAssetPackageReferenceMapping Mapping{Alias, Resolution.FinalPath};
			for (const auto& Asset : FindPrepared(Alias)->TopLevelAssets)
			{
				const auto ObjectResolution = ResolveAssetObjectPathForOperation(FSoftObjectPath(Asset.AssetPath));
				if (!ObjectResolution) return UnifiedError::FError{AssetWriteErrors::InvalidData, "An exact redirector destination could not be resolved."};
				Mapping.Objects.emplace_back(Asset.AssetPath, ObjectResolution.FinalPath.GetAssetPath());
			}
			State.Mappings.push_back(std::move(Mapping));
		}
		std::vector<FAssetRenameData> ObjectRenames;
		for (const auto& Mapping : State.Mappings)
			for (const auto& [Old, New] : Mapping.Objects) ObjectRenames.emplace_back(FSoftObjectPath(Old), FSoftObjectPath(New), true);

		std::map<FPackagePath, uint64, decltype([](const FPackagePath& Left,
			const FPackagePath& Right) { return Left.GetView() < Right.GetView(); })>
			PackageRewriteCounts;
		std::unordered_set<FPackagePath> CandidatePackages;
		std::vector<FAssetReferenceEdge> CandidateEdges;
		for (const FAssetPackageReferenceEdge& Edge : Prepared.References.GetEdges())
			if (Closure.contains(Edge.TargetPath))
				CandidatePackages.insert(Edge.SourcePackage);
		for (const FPackagePath& SourcePath : CandidatePackages)
		{
			const FPackageData* Data = FindPrepared(SourcePath);
			if (!Data) return UnifiedError::FError{AssetWriteErrors::StaleData,
				"A package referencer is no longer registered."};
			const auto References = Facts.GetPackageReferences(*Data);
			if (!References) return References.error();
			CandidateEdges.append_range(*References);
		}
		std::ranges::sort(CandidateEdges, &AssetReferenceLess);
		for (const FAssetReferenceEdge& Edge : CandidateEdges)
		{
			if (!Closure.contains(Edge.TargetPath.GetPackagePath())) continue;
			if (Mode == EPackageAliasFixupMode::RewriteAndDelete
				&& Closure.contains(Edge.SourcePackage))
				continue;
			++PackageRewriteCounts[Edge.SourcePackage];
		}

		for (const auto& [SourcePath, ExpectedCount] : PackageRewriteCounts)
		{
			const FPackageData* Data = FindPrepared(SourcePath);
			if (!Data)
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"A package referencer is no longer registered."};
			if (IsPackageLoading(SourcePath))
				return UnifiedError::FError{AssetWriteErrors::InUse,
					"A package referencer is currently loading."};
			DPackage* Loaded = FindResidentPackage(SourcePath);
			if (Loaded && Loaded->IsDirty())
				return UnifiedError::FError{AssetWriteErrors::InUse,
					"A dirty loaded package blocks redirector Fix Up."};
			auto PreBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
			if (!PreBytes) return ToError(PreBytes.error());
			const auto Fingerprint = Prepared.References.GetSourceFingerprints().find(SourcePath);
			if (Fingerprint == Prepared.References.GetSourceFingerprints().end())
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"A package referencer has no complete index fingerprint."};
			FAssetPackageFingerprint CurrentFingerprint;
			if (auto Prepared = FingerprintAssetPackageBytes(Data->PhysicalPath, *PreBytes, CurrentFingerprint); !Prepared)
				return std::move(Prepared.error());
			if (CurrentFingerprint.FileSize != Fingerprint->second.FileSize
				|| CurrentFingerprint.LastWriteTimeTicks
					!= Fingerprint->second.LastWriteTimeTicks)
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"A package referencer changed after reference indexing."};
			const auto Occurrence = std::ranges::find(CandidateEdges, SourcePath, &FAssetReferenceEdge::SourcePackage);
			if (Occurrence == CandidateEdges.end() || Occurrence->SourceFingerprint.ContentHash != CurrentFingerprint.ContentHash)
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"A package referencer changed after exact reference collection."};
			FByteBuffer PostBytes;
			FByteBuffer BulkBytes;
			if (auto Error = LoadBulkClosure(Data->PhysicalPath, BulkBytes)) return Error;
			if (auto Prepared = RewriteAssetPackageReferences(
				*PreBytes, BulkBytes, SourcePath,
				State.Mappings, ExpectedCount, PostBytes); !Prepared)
				return std::move(Prepared.error());
			size_t StagingEntry = 0;
			if (auto Error = StageMutationEntry(State.Staging, {
				.PhysicalPath = Data->PhysicalPath, .RegistryPath = SourcePath,
				.bPostExists = true, .PreBytes = *PreBytes, .PostBytes = PostBytes}, StagingEntry)) return Error;
			State.Packages.push_back({SourcePath, StagingEntry, Loaded});

			if (Loaded)
				if (auto Collected = CollectSoftObjectPathFixups(Loaded, ObjectRenames, State.SoftReferences); !Collected)
					return Collected.error();
		}

		const auto CapturedStores = Facts.GetStores();
		if (!CapturedStores) return CapturedStores.error();
		// GetStores verified this revision on the owner thread.
		State.ExpectedStoreRevision = GetAssetReferenceStoreRevision();
		for (const auto& Snapshot : *CapturedStores)
		{
			FFixupStoreState StoreState{.Snapshot = Snapshot};
			if (StoreState.Snapshot.ProviderId.empty()
				|| StoreState.Snapshot.ProviderVersion == 0
				|| StoreState.Snapshot.Fingerprint.empty())
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"An asset reference store returned an invalid identity or fingerprint."};
			std::ranges::sort(StoreState.Snapshot.Occurrences,
				[](const FAssetReferenceStoreOccurrence& Left,
					const FAssetReferenceStoreOccurrence& Right) {
					if (Left.StableId != Right.StableId)
						return Left.StableId < Right.StableId;
					return Left.TargetPath.GetView() < Right.TargetPath.GetView();
				});
			std::vector<FAssetReferenceRewrite> Rewrites;
			for (const FAssetReferenceStoreOccurrence& Occurrence :
				StoreState.Snapshot.Occurrences)
			{
				if (Occurrence.ProviderId != StoreState.Snapshot.ProviderId
					|| Occurrence.StableId.empty())
					return UnifiedError::FError{AssetWriteErrors::StaleData,
						"An asset reference store returned an invalid occurrence."};
				if (const FPackagePath* Destination = FindFixupDestination(
						Occurrence.TargetPath, State.Mappings))
				{
					Rewrites.push_back({
						.StableId = Occurrence.StableId,
						.SourcePath = Occurrence.TargetPath,
						.DestinationPath = *Destination});
				}
			}
			if (!Rewrites.empty())
			{
				if (auto Checked = PrepareAssetReferenceStoreRewrite(
					StoreState.Snapshot, State.ExpectedStoreRevision, Rewrites,
					StoreState.Contribution); !Checked)
					return std::move(Checked.error());
				if (StoreState.Contribution.Fingerprint
						!= StoreState.Snapshot.Fingerprint
					|| StoreState.Contribution.Rewrites != Rewrites
					|| StoreState.Contribution.PostFingerprint.empty())
					return UnifiedError::FError{AssetWriteErrors::StaleData,
						"An asset reference store returned an incomplete rewrite contribution."};
				for (FAssetReferenceStorePackageRewrite& PackageRewrite :
					StoreState.Contribution.PackageRewrites)
				{
					const FPackageData* Data = FindPrepared(PackageRewrite.PackagePath);
					if (!PackageRewrite.PackagePath.IsValid() || !Data
						|| (!Data->TopLevelAssets.empty() && std::ranges::all_of(Data->TopLevelAssets, &FAssetData::IsRedirector)))
						return UnifiedError::FError{AssetWriteErrors::StaleData,
							"An asset reference store returned an invalid package participant."};
					if (IsPackageLoading(PackageRewrite.PackagePath))
						return UnifiedError::FError{AssetWriteErrors::InUse,
							"An asset reference-store package is currently loading."};
					DPackage* Loaded = FindResidentPackage(PackageRewrite.PackagePath);
					if (Loaded && Loaded->IsDirty())
						return UnifiedError::FError{AssetWriteErrors::InUse,
							"A dirty external-reference package blocks redirector Fix Up."};
					auto CurrentBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
					if (!CurrentBytes) return ToError(CurrentBytes.error());
					if (*CurrentBytes != PackageRewrite.PreBytes)
						return UnifiedError::FError{AssetWriteErrors::StaleData,
							"An asset reference-store package changed during rewrite preparation."};
					FByteBuffer BulkBytes;
					if (auto Error = LoadBulkClosure(Data->PhysicalPath, BulkBytes)) return Error;
					if (auto Prepared = ValidateAssetPackageBytes(
						PackageRewrite.PostBytes, PackageRewrite.PackagePath, BulkBytes); !Prepared)
						return std::move(Prepared.error());
					size_t StagingEntry = 0;
					if (auto Error = StageMutationEntry(State.Staging, {
						.PhysicalPath = Data->PhysicalPath, .RegistryPath = PackageRewrite.PackagePath,
						.bPostExists = true, .PreBytes = *CurrentBytes, .PostBytes = PackageRewrite.PostBytes}, StagingEntry)) return Error;
					State.Packages.push_back({
						PackageRewrite.PackagePath, StagingEntry, Loaded});

				}
			}
			State.Stores.push_back(std::move(StoreState));
		}
		std::ranges::sort(State.Stores,
			[](const FFixupStoreState& Left, const FFixupStoreState& Right) {
				return Left.Snapshot.ProviderId < Right.Snapshot.ProviderId;
			});
		for (size_t Index = 1; Index < State.Stores.size(); ++Index)
			if (State.Stores[Index - 1].Snapshot.ProviderId
				== State.Stores[Index].Snapshot.ProviderId)
				return UnifiedError::FError{AssetWriteErrors::AlreadyExists,
					"Asset reference store provider ids must be unique."};

		if (Mode == EPackageAliasFixupMode::RewriteAndDelete)
		{
			for (const FPackagePath& Alias : State.Redirectors)
			{
				const FPackageData& Data = Prepared.Catalog.Assets.at(Alias);
				auto PreBytes = FFileHelper::LoadFileToArray(Data.PhysicalPath);
				if (!PreBytes) return ToError(PreBytes.error());
				size_t Ignored = 0;
				if (auto Error = StageMutationEntry(State.Staging, {
					.PhysicalPath = Data.PhysicalPath, .RegistryPath = Alias,
					.Role = EAssetMutationPublicationRole::Redirector, .PreBytes = *PreBytes}, Ignored)) return Error;
			}
		}
		return {};
	}

	static auto ValidateRedirectorFixupCommit(
		const FAssetRedirectorFixupState& State) -> std::optional<UnifiedError::FError>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (GetAssetCatalogRevision() != State.ExpectedRegistryRevision)
			return UnifiedError::FError{AssetWriteErrors::StaleData,
				"The asset registry changed after redirector Fix Up analysis."};
		if (GetAssetReferenceStoreRevision() != State.ExpectedStoreRevision)
			return UnifiedError::FError{AssetWriteErrors::StaleData,
				"Asset reference store registration changed after Fix Up analysis."};
		for (const FFixupStoreState& StoreState : State.Stores)
		{
			FAssetReferenceStoreSnapshot Snapshot;
			if (auto Prepared = CaptureAssetReferenceStore(StoreState.Snapshot.Handle, State.ExpectedStoreRevision, Snapshot); !Prepared)
				return std::move(Prepared.error());
			std::ranges::sort(Snapshot.Occurrences,
				[](const FAssetReferenceStoreOccurrence& Left,
					const FAssetReferenceStoreOccurrence& Right) {
					if (Left.StableId != Right.StableId)
						return Left.StableId < Right.StableId;
					return Left.TargetPath.GetView() < Right.TargetPath.GetView();
				});
			if (Snapshot.ProviderId != StoreState.Snapshot.ProviderId
				|| Snapshot.ProviderVersion != StoreState.Snapshot.ProviderVersion
				|| Snapshot.Fingerprint != StoreState.Snapshot.Fingerprint
				|| Snapshot.Occurrences != StoreState.Snapshot.Occurrences)
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"An asset reference store changed after Fix Up analysis."};

		}
		for (const FFixupPackageState& PackageState : State.Packages)
		{
			if (PackageState.LoadedPackage)
			{
				if (FindResidentPackage(PackageState.SourcePath)
						!= PackageState.LoadedPackage
					|| PackageState.LoadedPackage->IsDirty())
					return UnifiedError::FError{AssetWriteErrors::StaleData,
						"A loaded Fix Up package changed after analysis."};
			}
		}
		for (const auto& Live : State.SoftReferences)
			if (!Live.Value || Live.Value->ToSoftObjectPath() != Live.Before)
				return UnifiedError::FError{AssetWriteErrors::StaleData, "A live soft reference changed after Fix Up analysis."};
		for (const FAssetMutationStagingEntry& Entry : State.Staging.Entries)
		{
			std::error_code ExistsError;
			if (!std::filesystem::exists(Entry.PhysicalPath, ExistsError)
				|| ExistsError)
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"A Fix Up file participant changed occupancy."};
			const auto Bytes = FFileHelper::LoadFileToArray(Entry.PhysicalPath);
			if (!Bytes) return ToError(Bytes.error());
			FAssetPackageFingerprint Fingerprint;
			if (auto Prepared = FingerprintAssetPackageBytes(
				Entry.PhysicalPath.generic_string(), *Bytes, Fingerprint); !Prepared)
				return std::move(Prepared.error());
			if (Fingerprint != Entry.ExpectedPreFingerprint)
				return UnifiedError::FError{AssetWriteErrors::StaleData,
					"A Fix Up file participant changed after analysis."};
			if (Entry.bPostExists)
			{
				const auto Hash = FFileHelper::HashFileXx128(Entry.StagedPostPath);
				if (!Hash) return ToError(Hash.error());
				if (*Hash != Entry.StagedPostHash)
					return UnifiedError::FError{AssetWriteErrors::StaleData,
						"A staged Fix Up output changed after analysis."};
			}
		}
		return {};
	}

	static auto CommitRedirectorFixup(
		FAssetRedirectorFixupState& State) -> std::optional<UnifiedError::FError>
	{
		if (auto Guard = CheckAssetPackageMutationAllowed(); !Guard) return Guard.error();
		if (auto Error = ValidateRedirectorFixupCommit(State)) return Error;

		State.Staging.bRetainBackups = true;
		bool bStoreWriteAttempted = false;
		auto PublicationFailed = [&](UnifiedError::FError Failure) {
			std::vector<FPackagePath> Paths = State.Redirectors;
			for (const FFixupPackageState& Package : State.Packages)
				Paths.push_back(Package.SourcePath);
			FenceAssetRegistryProjection(Paths);
			Failure.PushContext("operation", std::format(
				"AssetMutationFailed: operation {} stopped; inspect partial changes before preparing another operation.",
				State.Staging.OperationId));
			if (bStoreWriteAttempted) Failure.PushContext("reference store", "write attempted");
			return Failure;
		};

		for (auto& Entry : State.Staging.Entries)
		{
			if (Entry.Role == EAssetMutationPublicationRole::Redirector) continue;
			if (auto Error = PublishRelocationFile(Entry)) return PublicationFailed(std::move(*Error));
		}
		for (FFixupStoreState& Store : State.Stores)
		{
			if (Store.Contribution.Rewrites.empty()) continue;
			bStoreWriteAttempted = true;
			if (auto Applied = ApplyAssetReferenceStoreRewrite(Store.Snapshot.Handle, State.ExpectedStoreRevision, Store.Contribution); !Applied)
				return PublicationFailed(std::move(Applied.error()));
		}
		for (auto& Live : State.SoftReferences) *Live.Value = Live.After;

		std::unordered_set<FPackagePath> VerifiedPackages;
		for (const FFixupPackageState& Package : State.Packages)
		{
			if (!VerifiedPackages.insert(Package.SourcePath).second) continue;
			const FAssetMutationStagingEntry& Entry =
				State.Staging.Entries[Package.StagingEntry];
			auto Read = ReadAssetPackageReferences(Entry.PhysicalPath.generic_string(), Package.SourcePath);
			if (!Read) return PublicationFailed(std::move(Read.error()));
			for (const FAssetReferenceEdge& Edge : Read->Edges)
				if (FindFixupDestination(Edge.TargetPath.GetPackagePath(), State.Mappings))
					return PublicationFailed(UnifiedError::FError{AssetWriteErrors::IoError, std::format(
						"Fix Up verification found a remaining package occurrence at {}:{}.",
						Edge.SourcePackage.ToString(), Edge.DisplayRoute)});
		}
		for (FFixupStoreState& Store : State.Stores)
		{
			FAssetReferenceStoreSnapshot Snapshot;
			if (auto Prepared = CaptureAssetReferenceStore(Store.Snapshot.Handle, State.ExpectedStoreRevision, Snapshot); !Prepared)
				return PublicationFailed(std::move(Prepared.error()));
			if (!Store.Contribution.Rewrites.empty() && Snapshot.Fingerprint != Store.Contribution.PostFingerprint)
				return PublicationFailed(UnifiedError::FError{AssetWriteErrors::StaleData, "External store did not retain the prepared rewrite."});
			for (const auto& Rewrite : Store.Contribution.Rewrites)
				if (std::ranges::none_of(Snapshot.Occurrences, [&](const auto& Occurrence) {
					return Occurrence.StableId == Rewrite.StableId && Occurrence.TargetPath == Rewrite.DestinationPath;
				}))
					return PublicationFailed(UnifiedError::FError{AssetWriteErrors::StaleData,
						"External store did not retain the destination of a rewritten reference."});
			for (const FAssetReferenceStoreOccurrence& Occurrence : Snapshot.Occurrences)
				if (FindFixupDestination(Occurrence.TargetPath, State.Mappings))
					return PublicationFailed(UnifiedError::FError{AssetWriteErrors::IoError,
						"Fix Up verification found a remaining external occurrence."});
		}

		if (GetAssetReferenceStoreRevision() != State.ExpectedStoreRevision)
			return PublicationFailed(UnifiedError::FError{AssetWriteErrors::StaleData,
				"External reference registrations changed before redirector retirement."});
		if (State.Mode == EPackageAliasFixupMode::RewriteAndDelete)
		{
			for (auto& Entry : State.Staging.Entries)
			{
				if (Entry.Role != EAssetMutationPublicationRole::Redirector) continue;
				if (auto Error = PublishRelocationFile(Entry)) return PublicationFailed(std::move(*Error));
			}
		}

		std::vector<FPackagePath> FencedPaths = State.Redirectors;
		for (const FFixupPackageState& Package : State.Packages)
			FencedPaths.push_back(Package.SourcePath);
		if (auto Prepared = RefreshSavedPackages(FencedPaths); !Prepared)
			return PublicationFailed(std::move(Prepared.error()));
		State.Staging.bRetainBackups = false;
		return {};
	}

	auto FixupPackageAliases(std::span<const FPackagePath> Redirectors,
		EPackageAliasFixupMode Mode, FAssetReferenceFixup& Facts) -> FAssetMutationResultDetails
	{
		FAssetRedirectorFixupState State;
		FAssetMutationResultDetails Details;
		Details.Error = PrepareRedirectorFixupState(Redirectors, Mode, Facts, State);
		if (Details.Error) return Details;

		Details.Error = CommitRedirectorFixup(State);
		if (State.Staging.bRetainBackups)
			Details.BackupLocations = State.Staging.Roots;
		return Details;
	}
}

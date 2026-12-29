#include "AssetRegistryStateInternal.h"
#include "Misc/PackageFilePath.h"
#include "Misc/Paths.h"
#include "DObject/SoftObjectPathServices.h"

#include <cwctype>

namespace Durin
{
	namespace
	{
		// Match the platform case rules used by FPaths for lexical paths.
		auto CompanionKey(const std::filesystem::path& Normalized) -> std::filesystem::path
		{
#ifdef _WIN32
			auto Key = Normalized.native();
			std::ranges::transform(Key, Key.begin(), [](wchar_t C) { return static_cast<wchar_t>(std::towlower(C)); });
			return Key;
#else
			return Normalized;
#endif
		}

		// Even a package with a cached extent of zero may acquire bulk data externally.
		auto PackageCompanionKey(const FPackageData& Data) -> std::filesystem::path
		{
			return CompanionKey(PackageFiles::Bulk(std::filesystem::absolute(Data.PhysicalPath).lexically_normal()));
		}

		constexpr std::string_view RedirectorClassName =
			"Durin::DAssetRedirector";

		auto ResolveAssetObjectPathInCatalog(
			const std::unordered_map<FPackagePath, FPackageData>& Assets,
			const std::unordered_set<FPackagePath>& Fences,
			uint64 Revision, const FSoftObjectPath& Path,
			const FAssetPathQueryOptions& Options) -> FObjectPathResolveResult;

		auto ResolvePackagePathInCatalog(
			const std::unordered_map<FPackagePath, FPackageData>& Assets,
			const std::unordered_set<FPackagePath>& Fences,
			uint64 Revision, const FPackagePath& Path,
			const FAssetPathQueryOptions& Options) -> FPackagePathResolveResult
		{
			FPackagePathResolveResult Result;
			Result.CatalogRevision = Revision;
			Result.RequestedPath = Path;
			Result.FinalPath = Path;
			if (Fences.contains(Path))
			{
				Result.State = EAssetPathResolveState::ProjectionPending;
				return Result;
			}
			const auto It = Assets.find(Path);
			if (It == Assets.end()) return Result;
			const FPackageData& Data = It->second;
			if (Data.TopLevelAssets.size() != 1)
			{
				// Package lookup cannot choose a class or redirect in a multi-asset package.
				Result.FinalPackageData = Data;
				Result.State = EAssetPathResolveState::Resolved;
				return Result;
			}
			const auto& AssetPath = Data.TopLevelAssets.front().AssetPath;
			if (!AssetPath.IsValid()) return Result;
			const FObjectPathResolveResult Exact = ResolveAssetObjectPathInCatalog(
				Assets, Fences, Revision, FSoftObjectPath(AssetPath), Options);
			Result.State = Exact.State;
			Result.FinalPath = Exact.FinalPath.GetPackagePath();
			Result.FinalPackageData = Exact.FinalPackageData;
			for (const FSoftObjectPath& Redirect : Exact.RedirectChain)
				Result.RedirectChain.push_back(Redirect.GetPackagePath());
			return Result;
		}

		auto AppendRedirectedSubobjectPath(
			const FSoftObjectPath& Destination,
			FSubobjectPathView SourceSubobjects,
			FSoftObjectPath& OutPath) -> bool
		{
			if (SourceSubobjects.empty())
			{
				OutPath = Destination;
				return true;
			}
			std::vector<std::string> Components;
			for (std::string_view Component : Destination.GetSubobjectNames())
				Components.emplace_back(Component);
			for (std::string_view Component : SourceSubobjects)
				Components.emplace_back(Component);
			return FSoftObjectPath::TryCreate(
				Destination.GetAssetPath(), Components, OutPath);
		}

		auto ResolveAssetObjectPathInCatalog(
			const std::unordered_map<FPackagePath, FPackageData>& Assets,
			const std::unordered_set<FPackagePath>& Fences,
			uint64 Revision,
			const FSoftObjectPath& Path,
			const FAssetPathQueryOptions& Options) -> FObjectPathResolveResult
		{
			FObjectPathResolveResult Result;
			Result.CatalogRevision = Revision;
			Result.RequestedPath = Path;
			FSoftObjectPath Current = Path;
			std::unordered_set<FSoftObjectPath> Visited;
			while (true)
			{
				if (Fences.contains(Current.GetPackagePath()))
				{
					Result.FinalPath = Current;
					Result.State = EAssetPathResolveState::ProjectionPending;
					return Result;
				}
				const auto PackageIt = Assets.find(Current.GetPackagePath());
				if (PackageIt == Assets.end())
				{
					Result.FinalPath = Current;
					Result.State = Result.RedirectChain.empty()
						? EAssetPathResolveState::NotFound
						: EAssetPathResolveState::MissingRedirectTarget;
					return Result;
				}
				const FPackageData& Package = PackageIt->second;
				const auto AssetIt = std::ranges::find(
					Package.TopLevelAssets, Current.GetAssetPath(),
					&FAssetData::AssetPath);
				if (AssetIt == Package.TopLevelAssets.end())
				{
					Result.FinalPath = Current;
					Result.State = Result.RedirectChain.empty()
						? EAssetPathResolveState::NotFound
						: EAssetPathResolveState::MissingRedirectTarget;
					return Result;
				}
				const FAssetData& Asset = *AssetIt;
				if (!Asset.IsRedirector())
				{
					if (Asset.AssetClassName == RedirectorClassName)
					{
						Result.FinalPath = Current;
						Result.State = EAssetPathResolveState::CorruptRedirector;
						return Result;
					}
					Result.FinalPath = Current;
					Result.FinalAssetData = Asset;
					Result.FinalPackageData = Package;
					Result.State = EAssetPathResolveState::Resolved;
					return Result;
				}
				if (Asset.AssetClassName != RedirectorClassName)
				{
					Result.FinalPath = Current;
					Result.State = EAssetPathResolveState::CorruptRedirector;
					return Result;
				}
				if (!Visited.insert(Current).second)
				{
					Result.FinalPath = Current;
					Result.State = EAssetPathResolveState::RedirectCycle;
					return Result;
				}
				if (Result.RedirectChain.size() >= Options.MaximumRedirectDepth)
				{
					Result.FinalPath = Current;
					Result.State = EAssetPathResolveState::RedirectDepthExceeded;
					return Result;
				}
				Result.RedirectChain.push_back(Current);
				FSoftObjectPath Redirected;
				if (!AppendRedirectedSubobjectPath(
					Asset.RedirectDestination, Current.GetSubobjectNames(), Redirected))
				{
					Result.FinalPath = Current;
					Result.State = EAssetPathResolveState::CorruptRedirector;
					return Result;
				}
				Current = std::move(Redirected);
			}
		}

		auto ValidateMetadata(const FPackageData& Data) -> FAssetRegistryResult
		{
			const auto& Path = Data.PackagePath;
			const auto PathsCanonical = [](const std::vector<FPackagePath>& Paths) {
				return std::ranges::is_sorted(Paths,
					[](const FPackagePath& Left, const FPackagePath& Right) {
						return Left.GetView() < Right.GetView();
					}) && std::adjacent_find(Paths.begin(), Paths.end()) == Paths.end();
			};
			if (Data.ObjectCount == 0 || !PathsCanonical(Data.Dependencies)
				|| !PathsCanonical(Data.SoftDependencies)
				|| !PathsCanonical(Data.BuildDependencies)
				|| !std::ranges::is_sorted(Data.SearchableNames)
				|| std::adjacent_find(Data.SearchableNames.begin(),
					Data.SearchableNames.end()) != Data.SearchableNames.end()
				|| ((Data.BulkSegmentExtent == 0)
					!= Data.BulkSegmentDigest.IsZero()))
				return {EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::InconsistentMetadata, .Path = Path.ToString()}};
			if ((!Data.PhysicalPath.empty() && !MatchesPackageExtension(Data.PhysicalPath, Data.PackageFlags))
				|| !ValidateMapExports(Data.PackageFlags, Data.TopLevelAssets).value_or(true)
				|| !ArePackageAssetsValid(Data.TopLevelAssets, Path,
				Data.ObjectCount, Data.Dependencies))
				return {EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::InvalidPublicationAssets, .Path = Path.ToString()}};
			return {};
		}

		constexpr size_t MaximumScanReferences = 1'000'000;
	}

	auto FAssetCatalogSnapshot::ResolvePackagePath(
		const FPackagePath& Path,
		const FAssetPathQueryOptions& Options) const -> FPackagePathResolveResult
	{
		return ResolvePackagePathInCatalog(Assets, {}, Revision, Path, Options);
	}

	auto FAssetCatalogSnapshot::ResolveAssetObjectPath(const FSoftObjectPath& Path,
		const FAssetPathQueryOptions& Options) const -> FObjectPathResolveResult
	{
		return ResolveAssetObjectPathInCatalog(Assets, {}, Revision, Path, Options);
	}

	namespace AssetPrivate
	{
	FAssetRegistryState::FAssetRegistryState() = default;

	auto FAssetRegistryState::ValidateParticipants(const FAssetCatalogSnapshot& Expected,
		std::span<const FPackagePath> Participants) const -> FAssetRegistryAdmissionResult
	{
		std::shared_lock Lock(Mutex);
		for (const FPackagePath& Path : Participants)
		{
			if (ProjectionFences.contains(Path))
				return {EAssetRegistryAdmissionState::ProjectionPending, Path};
			const auto Found = Assets.find(Path);
			const FPackageData* Before = Expected.FindExact(Path);
			if (Found == Assets.end() || !Before)
				return {EAssetRegistryAdmissionState::NotFound, Path};
			if (Found->second != *Before)
				return {EAssetRegistryAdmissionState::ParticipantChanged, Path};
		}
		return {};
	}

	auto FAssetRegistryState::FindPackageReadInfo(const FPackagePath& Path, std::vector<FPackagePath>* DependencyHints) const
		-> std::optional<FPackageReadInfo>
	{
		std::shared_lock Lock(Mutex);
		const auto It = Assets.find(Path);
		if (It == Assets.end()) return std::nullopt;
		if (DependencyHints) *DependencyHints = It->second.Dependencies;
		return FPackageReadInfo{It->second.PhysicalPath, It->second.FileSize};
	}

	auto FAssetRegistryState::FindPackageExact(
		const FPackagePath& Path) const -> FPackageCatalogEntry
	{
		std::shared_lock Lock(Mutex);
		const auto It = Assets.find(Path);
		return {.Revision = Revision,
			.Data = It == Assets.end() ? std::nullopt
				: std::optional<FPackageData>(It->second)};
	}

	auto FAssetRegistryState::FindAssetExact(
		const FTopLevelAssetPath& Path) const -> FAssetCatalogEntry
	{
		std::shared_lock Lock(Mutex);
		const auto PackageIt = Assets.find(Path.GetPackagePath());
		if (PackageIt == Assets.end()) return {.Revision = Revision};
		const auto AssetIt = std::ranges::find(
			PackageIt->second.TopLevelAssets, Path, &FAssetData::AssetPath);
		if (AssetIt == PackageIt->second.TopLevelAssets.end())
			return {.Revision = Revision};
		return {.Revision = Revision, .Asset = *AssetIt, .Package = PackageIt->second};
	}

	auto FAssetRegistryState::ResolvePackagePath(const FPackagePath& Path,
		const FAssetPathQueryOptions& Options) const -> FPackagePathResolveResult
	{
		std::shared_lock Lock(Mutex);
		return ResolvePackagePathInCatalog(Assets, ProjectionFences, Revision, Path, Options);
	}

	auto FAssetRegistryState::ResolveAssetObjectPath(const FSoftObjectPath& Path,
		const FAssetPathQueryOptions& Options) const -> FObjectPathResolveResult
	{
		std::shared_lock Lock(Mutex);
		return ResolveAssetObjectPathInCatalog(Assets, ProjectionFences, Revision, Path, Options);
	}

	auto FAssetRegistryState::RemoveCompanion(const FPackageData& Data) -> void
	{
		if (Data.PhysicalPath.empty()) return;
		const auto [First, Last] = Companions.equal_range(PackageCompanionKey(Data));
		for (auto It = First; It != Last; ++It)
			if (It->second == Data.PackagePath)
			{
				Companions.erase(It);
				return;
			}
	}

	auto FAssetRegistryState::CaptureCompanionCandidates(std::span<const std::filesystem::path> NormalizedFiles,
		const std::unordered_set<FPackagePath>& Excluded) const -> FAssetCatalogSnapshot
	{
		std::shared_lock Lock(Mutex);
		FAssetCatalogSnapshot Result{.Revision = Revision};
		for (const auto& File : NormalizedFiles)
		{
			const auto [First, Last] = Companions.equal_range(CompanionKey(File));
			for (auto It = First; It != Last; ++It)
			{
				const auto& Path = It->second;
				if (Excluded.contains(Path)) continue;
				Result.Assets.try_emplace(Path, Assets.at(Path));
			}
		}
		return Result;
	}

	auto FAssetRegistryState::GetRegisteredPackageFiles(std::span<const std::string> PhysicalFolders) const -> std::vector<std::string>
	{
		std::shared_lock Lock(Mutex);
		std::vector<std::string> Result;
		if (PhysicalFolders.empty()) return Result;
		for (const auto& [Path, Data] : Assets)
			if (std::ranges::any_of(PhysicalFolders, [&](const auto& Root) {
				return FPaths::IsLexicalDescendantPath(Data.PhysicalPath, Root, true);
			})) Result.push_back(Data.PhysicalPath);
		return Result;
	}

	auto FAssetRegistryState::GetDiskRedirectorPackages() const -> std::vector<FPackagePath>
	{
		std::shared_lock Lock(Mutex);
		std::vector<FPackagePath> Result;
		for (const auto& [Path, Data] : Assets)
			if (std::ranges::any_of(Data.TopLevelAssets, &FAssetData::IsRedirector)) Result.push_back(Path);
		return Result;
	}

	auto FAssetRegistryState::CaptureCatalog() const -> FAssetCatalogSnapshot
	{
		std::shared_lock Lock(Mutex);
		return {.Revision = Revision, .Assets = Assets};
	}

	auto FAssetRegistryState::TryCapturePackagesAtRevision(const std::unordered_set<FPackagePath>& Paths, uint64 ExpectedRevision) const
		-> std::optional<FAssetPackageMap>
	{
		std::shared_lock Lock(Mutex);
		if (Revision != ExpectedRevision) return std::nullopt;
		FAssetPackageMap Result;
		for (const auto& Path : Paths)
		{
			const auto It = Assets.find(Path);
			if (It != Assets.end()) Result.emplace(It->first, It->second);
		}
		return Result;
	}

	auto FAssetRegistryState::CaptureDependencyClosure(
		const FPackagePath& Root) const -> FAssetDependencyClosureSnapshot
	{
		std::shared_lock Lock(Mutex);
		FAssetDependencyClosureSnapshot Result{.Revision = Revision};
		const auto RootIt = Assets.find(Root);
		if (RootIt == Assets.end())
		{
			Result.Result = {EAssetRegistryError::NotFound,
				{.Reason = EAssetRegistryFailure::MissingRoot, .Path = Root.ToString()}};
			return Result;
		}

		std::unordered_set<FPackagePath> Visited;
		std::vector<const FPackageData*> Pending{&RootIt->second};
		Visited.emplace(Root);
		while (!Pending.empty())
		{
			const FPackageData* Data = Pending.back();
			Pending.pop_back();
			Result.Assets.push_back(*Data);
			for (const FPackagePath& Dependency : Data->Dependencies)
			{
				if (!Visited.emplace(Dependency).second) continue;
				const auto DependencyIt = Assets.find(Dependency);
				if (DependencyIt == Assets.end())
				{
					Result.Assets.clear();
					Result.Result = {EAssetRegistryError::MissingDependency,
						{.Reason = EAssetRegistryFailure::MissingDependency, .Path = Dependency.ToString()}};
					return Result;
				}
				Pending.push_back(&DependencyIt->second);
			}
		}
		std::ranges::sort(Result.Assets,
			[](const FPackageData& Left, const FPackageData& Right) {
				return Left.PackagePath.GetView() < Right.PackagePath.GetView();
			});
		return Result;
	}

	auto FAssetRegistryState::AddReferences(FIncomingIndex& Index, const FPackageData& Data) -> size_t
	{
		size_t Added = 0;
		VisitAssetPackageReferences(Data, [&](EAssetReferenceKind Kind, const FPackagePath& Target) {
			if (Index[Target].insert({Data.PackagePath, Kind, Target}).second) ++Added;
		});
		return Added;
	}

	auto FAssetRegistryState::RemoveReferences(const FPackageData& Data) -> void
	{
		VisitAssetPackageReferences(Data, [&](EAssetReferenceKind Kind, const FPackagePath& Target) {
			auto It = Incoming.find(Target);
			if (It == Incoming.end()) return; // Several redirects can project to the same edge.
			It->second.erase(FAssetPackageReferenceEdge{Data.PackagePath, Kind, Target});
			if (It->second.empty()) Incoming.erase(It);
		});
	}

	auto FAssetRegistryState::GetReferenceCounts(const FPackagePath& Target) const -> std::optional<FPackageReferenceCounts>
	{
		std::shared_lock Lock(Mutex);
		const auto Package = Assets.find(Target);
		if (Package == Assets.end()) return std::nullopt;
		FPackageReferenceCounts Counts{
			.HardDependencies = Package->second.Dependencies.size(),
			.SoftDependencies = Package->second.SoftDependencies.size()};
		if (const auto It = Incoming.find(Target); It != Incoming.end())
			for (const auto& Edge : It->second)
				switch (Edge.Kind)
				{
				case EAssetReferenceKind::HardObject: ++Counts.HardReferencers; break;
				case EAssetReferenceKind::SoftObject: ++Counts.SoftReferencers; break;
				case EAssetReferenceKind::Redirect: ++Counts.RedirectReferencers; break;
				}
		return Counts;
	}

	auto FAssetRegistryState::GetReferencerPaths(const FPackagePath& Target) const -> std::vector<FPackagePath>
	{
		std::shared_lock Lock(Mutex);
		std::vector<FPackagePath> Result;
		const auto It = Incoming.find(Target);
		if (It == Incoming.end()) return Result;
		Result.reserve(It->second.size());
		// All categories for one source are adjacent in the incoming index.
		for (const auto& Edge : It->second)
			if (Result.empty() || Result.back() != Edge.SourcePackage) Result.push_back(Edge.SourcePackage);
		return Result;
	}

	auto FAssetRegistryState::GetReferencers(const FPackagePath& Target) const -> std::vector<FAssetPackageReferenceEdge>
	{
		std::shared_lock Lock(Mutex);
		const auto It = Incoming.find(Target);
		if (It == Incoming.end()) return {};
		return {It->second.begin(), It->second.end()};
	}

	auto FAssetRegistryState::RevalidateReferencers(FAssetReferencerQuery& Query) const -> bool
	{
		std::shared_lock Lock(Mutex);
		const bool Changed = Query.Revision != Revision;
		if (!Changed && ProjectionFences.empty()) return true;
		for (const auto& [Path, Data] : Query.Packages)
		{
			if (ProjectionFences.contains(Path)) return false;
			if (!Changed) continue;
			const auto It = Assets.find(Path);
			if (It == Assets.end() || It->second != Data) return false;
		}
		// A new source or a change to an upstream closure must change at least
		// one covered bucket, including an originally empty one.
		for (const auto& [Target, Edges] : Query.Incoming)
		{
			if (ProjectionFences.contains(Target)) return false;
			// A fenced source can have stale edges even when its record was omitted.
			if (Query.Records == EAssetReferencerRecords::TargetsAndNonSoftSources && !ProjectionFences.empty()
				&& std::ranges::any_of(Edges, [&](const auto& Edge) {
					return Edge.Kind == EAssetReferenceKind::SoftObject && ProjectionFences.contains(Edge.SourcePackage);
				})) return false;
			if (!Changed) continue;
			if (Query.Records != EAssetReferencerRecords::None
				&& !Query.Packages.contains(Target) && Assets.contains(Target)) return false;
			const auto It = Incoming.find(Target);
			if (It == Incoming.end() ? !Edges.empty() : !std::ranges::equal(Edges, It->second)) return false;
		}
		Query.Revision = Revision;
		return true;
	}

	auto FAssetRegistryState::CaptureReferencers(std::span<const FPackagePath> Targets,
		EAssetReferencerRecords Records, EAssetReferencerScope Scope) const
		-> FAssetReferencerQuery
	{
		std::shared_lock Lock(Mutex);
		FAssetReferencerQuery Result{.Revision = Revision, .Records = Records};
		auto Include = [&](const FPackagePath& Path) {
			if (const auto It = Assets.find(Path); It != Assets.end())
				Result.Packages.try_emplace(It->first, It->second);
		};
		std::vector<FPackagePath> Pending(Targets.begin(), Targets.end());
		while (!Pending.empty())
		{
			const auto Target = Pending.back();
			Pending.pop_back();
			const auto [Bucket, Added] = Result.Incoming.try_emplace(Target);
			if (!Added) continue;
			if (Records != EAssetReferencerRecords::None) Include(Target);
			const auto It = Incoming.find(Target);
			if (It == Incoming.end()) continue;
			Bucket->second.reserve(It->second.size());
			for (const auto& Edge : It->second)
			{
				Bucket->second.push_back(Edge);
				if (Records == EAssetReferencerRecords::TargetsAndSources
					|| (Records == EAssetReferencerRecords::TargetsAndNonSoftSources && Edge.Kind != EAssetReferenceKind::SoftObject))
					Include(Edge.SourcePackage);
				if (Scope == EAssetReferencerScope::UpstreamRedirectors && Edge.Kind == EAssetReferenceKind::Redirect)
					Pending.push_back(Edge.SourcePackage);
			}
		}
		return Result;
	}

	auto FAssetRegistryState::CapturePublication() const -> FAssetRegistryPublication
	{
		std::shared_lock Lock(Mutex);
		return {.ExpectedRevision = Revision, .Assets = Assets};
	}

	auto FAssetRegistryState::GetRevision() const -> uint64
	{
		std::shared_lock Lock(Mutex);
		return Revision;
	}

	auto FAssetRegistryState::CaptureChanges(uint64 FromRevision) const -> FContentChangeBatch
	{
		std::shared_lock Lock(Mutex);
		return Changes.Read(FromRevision, Revision);
	}

	auto FAssetRegistryState::Publish(
		FAssetRegistryPublication Publication, bool bFromScan) -> FAssetRegistryResult
	{
		// Build from the owned candidate. A concurrent writer wins at admission below.
		const auto InitialRevision = GetRevision();
		if (Publication.ExpectedRevision != InitialRevision)
			return {EAssetRegistryError::StaleData, {.Reason = EAssetRegistryFailure::PublicationRevision,
				.Actual = InitialRevision, .Expected = Publication.ExpectedRevision}};
		FCompanionIndex NextCompanions;
		NextCompanions.reserve(Publication.Assets.size());
		FIncomingIndex Next;
		size_t ReferenceCount = 0;
		for (const auto& [Path, Data] : Publication.Assets)
		{
			if (Path != Data.PackagePath)
				return {EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::InconsistentMetadata, .Path = Path.ToString()}};
			if (auto Result = ValidateMetadata(Data); !Result) return Result;
			if (!Data.PhysicalPath.empty()) NextCompanions.emplace(PackageCompanionKey(Data), Path);
			ReferenceCount += AddReferences(Next, Data);
			if (bFromScan && ReferenceCount > MaximumScanReferences)
				return {EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::ScanReferenceLimit,
						.Actual = ReferenceCount, .Expected = MaximumScanReferences}};
		}
		std::unique_lock Lock(Mutex);
		if (Publication.ExpectedRevision != Revision)
			return {EAssetRegistryError::StaleData, {.Reason = EAssetRegistryFailure::PublicationRevision,
				.Actual = Revision, .Expected = Publication.ExpectedRevision}};
		// Only a complete scan reconciles all paths. Listeners may fence new changes.
		if (bFromScan) ProjectionFences.clear();
		if (Assets == Publication.Assets)
		{
			Lock.unlock();
			MarkAssetRegistryCachesDirty();
			Durin::Private::InvalidateSoftObjectCaches();
			return {};
		}
		FContentChangeBatch Batch{Revision, Revision + 1};
		for (const auto& [Path, Before] : Assets)
		{
			const auto It = Publication.Assets.find(Path);
			if (It != Publication.Assets.end() && It->second == Before) continue;
			Batch.Changes.push_back({It == Publication.Assets.end()
				? EContentChangeKind::Removed : EContentChangeKind::Modified,
				Before.PhysicalPath, It == Publication.Assets.end() ? "" : It->second.PhysicalPath,
				Path.ToString(), It == Publication.Assets.end() ? "" : Path.ToString()});
		}
		for (const auto& [Path, After] : Publication.Assets)
			if (!Assets.contains(Path))
				Batch.Changes.push_back({EContentChangeKind::Added, {}, After.PhysicalPath, {}, Path.ToString()});
		Changes.Append(Batch);
		// Retire old containers after unlocking.
		Assets.swap(Publication.Assets);
		Incoming.swap(Next);
		Companions.swap(NextCompanions);
		++Revision;
		Lock.unlock();
		MarkAssetRegistryCachesDirty();
		Durin::Private::InvalidateSoftObjectCaches();
		OnAssetCatalogChanged().Broadcast(Batch);
		return {};
	}

	auto FAssetRegistryState::AssetsSaved(std::vector<FPackageData> Saved) -> void
	{
		if (!Saved.empty()) ApplyChanges(std::unique_lock(Mutex), Saved);
	}

	auto FAssetRegistryState::PublishDelta(FAssetRegistryDelta Delta) -> FAssetRegistryResult
	{
		std::unique_lock Lock(Mutex);
		if (Delta.ExpectedRevision != Revision)
			return {EAssetRegistryError::StaleData, {.Reason = EAssetRegistryFailure::DeltaRevision,
				.Actual = Revision, .Expected = Delta.ExpectedRevision}};
		// Validate the changed packages as a self-contained projection before mutating state.
		std::unordered_set<FPackagePath> Touched;
		auto Touch = [&](const FPackagePath& Path) -> bool {
			return Path.IsValid() && Touched.insert(Path).second;
		};
		for (FPackageData& Data : Delta.Adds)
		{
			if (!Touch(Data.PackagePath) || Assets.contains(Data.PackagePath))
				return {EAssetRegistryError::StaleData,
					{.Reason = EAssetRegistryFailure::InvalidAdd, .Path = Data.PackagePath.ToString()}};
			if (auto Result = ValidateMetadata(Data); !Result) return Result;
		}
		for (FPackageData& Data : Delta.Replaces)
		{
			if (!Touch(Data.PackagePath) || !Assets.contains(Data.PackagePath))
				return {EAssetRegistryError::StaleData,
					{.Reason = EAssetRegistryFailure::InvalidReplace, .Path = Data.PackagePath.ToString()}};
			if (auto Result = ValidateMetadata(Data); !Result) return Result;
		}
		for (const FPackagePath& Path : Delta.Removes)
		{
			if (!Touch(Path) || !Assets.contains(Path))
				return {EAssetRegistryError::StaleData,
					{.Reason = EAssetRegistryFailure::InvalidRemove, .Path = Path.ToString()}};
		}
		for (const FPackagePath& Path : Delta.ReferenceInvalidations)
			if (!Path.IsValid())
				return {EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::InvalidInvalidation, .Path = Path.ToString()}};

		Delta.Adds.append_range(std::views::as_rvalue(Delta.Replaces));
		ApplyChanges(std::move(Lock), Delta.Adds, Delta.Removes, Delta.ReferenceInvalidations);
		return {};
	}

	auto FAssetRegistryState::ApplyChanges(std::unique_lock<std::shared_mutex> Lock,
		std::span<FPackageData> Updates, std::span<const FPackagePath> Removes,
		std::span<const FPackagePath> Invalidations) -> void
	{
		FContentChangeBatch Batch{Revision, Revision + 1};
		for (auto& Data : Updates)
		{
			const auto Path = Data.PackagePath;
			ProjectionFences.erase(Path);
			const auto Before = Assets.find(Path);
			if (Before != Assets.end() && Before->second == Data) continue;
			Batch.Changes.push_back({Before == Assets.end() ? EContentChangeKind::Added : EContentChangeKind::Modified,
				Before == Assets.end() ? "" : Before->second.PhysicalPath, Data.PhysicalPath,
				Before == Assets.end() ? "" : Path.ToString(), Path.ToString()});

			if (Before == Assets.end() || Before->second.PhysicalPath != Data.PhysicalPath
				|| Before->first.GetView() != Path.GetView())
			{
				if (Before != Assets.end()) RemoveCompanion(Before->second);
				if (!Data.PhysicalPath.empty()) Companions.emplace(PackageCompanionKey(Data), Path);
			}
			if (Before != Assets.end()) RemoveReferences(Before->second);
			AddReferences(Incoming, Data);
			if (Before != Assets.end() && Before->first.GetView() == Path.GetView())
				Before->second = std::move(Data);
			else
			{
				// Replace the key as well on a case-only rename.
				if (Before != Assets.end()) Assets.erase(Before);
				Assets.emplace(Path, std::move(Data));
			}
		}
		for (const auto& Path : Removes)
		{
			const auto& Data = Assets.at(Path);
			Batch.Changes.push_back({EContentChangeKind::Removed, Data.PhysicalPath, {}, Path.ToString(), {}});
			RemoveReferences(Data);
			RemoveCompanion(Data);
			Assets.erase(Path);
			ProjectionFences.erase(Path);
		}
		const bool Changed = !Batch.Changes.empty();
		if (Changed)
		{
			Changes.Append(Batch);
			++Revision;
		}
		for (const FPackagePath& Path : Invalidations) ProjectionFences.erase(Path);
		Lock.unlock();
		MarkAssetRegistryCachesDirty();
		Durin::Private::InvalidateSoftObjectCaches();
		if (Changed) OnAssetCatalogChanged().Broadcast(Batch);
	}

	auto FAssetRegistryState::Fence(std::span<const FPackagePath> Paths) -> void
	{
		std::unique_lock Lock(Mutex);
		ProjectionFences.insert(Paths.begin(), Paths.end());
	}

	auto FAssetRegistryState::ClearFence(std::span<const FPackagePath> Paths) -> void
	{
		std::unique_lock Lock(Mutex);
		for (const FPackagePath& Path : Paths) ProjectionFences.erase(Path);
	}

	auto FAssetRegistryState::IsFenced(const FPackagePath& Path) const -> bool
	{
		std::shared_lock Lock(Mutex);
		return ProjectionFences.contains(Path);
	}

	auto FAssetRegistryState::CaptureFences() const -> std::vector<FPackagePath>
	{
		std::shared_lock Lock(Mutex);
		std::vector<FPackagePath> Result(ProjectionFences.begin(), ProjectionFences.end());
		std::ranges::sort(Result, [](const FPackagePath& Left, const FPackagePath& Right) {
			return Left.GetView() < Right.GetView();
		});
		return Result;
	}

	auto GetAssetRegistryState() -> FAssetRegistryState&
	{
		static FAssetRegistryState State;
		return State;
	}
	}

	auto ValidateAssetRegistryParticipants(const FAssetCatalogSnapshot& Expected,
		std::span<const FPackagePath> Participants) -> FAssetRegistryAdmissionResult
	{
		return AssetPrivate::GetAssetRegistryState().ValidateParticipants(Expected, Participants);
	}

	FPackageSourceReadScope::FPackageSourceReadScope()
		: Lock(AssetPrivate::GetAssetRegistryState().Mutex) {}

	auto FPackageSourceReadScope::GetRevision() const -> uint64
	{
		return AssetPrivate::GetAssetRegistryState().Revision;
	}

	auto FPackageSourceReadScope::Matches(const FPackageData& Expected) const -> bool
	{
		const auto& Assets = AssetPrivate::GetAssetRegistryState().Assets;
		const auto It = Assets.find(Expected.PackagePath);
		return It != Assets.end() && It->second == Expected;
	}

	auto FPackageSourceReadScope::FindExternalNonSoftReferencer(const FPackagePath& Target,
		const std::unordered_set<FPackagePath>& Selection) const -> std::optional<FPackagePath>
	{
		const auto& Incoming = AssetPrivate::GetAssetRegistryState().Incoming;
		if (const auto It = Incoming.find(Target); It != Incoming.end())
			for (const auto& Edge : It->second)
				if (Edge.Kind != EAssetReferenceKind::SoftObject && !Selection.contains(Edge.SourcePackage))
					return Edge.SourcePackage;
		return std::nullopt;
	}

	auto FPackageSourceReadScope::Matches(const FPackagePath& Path, std::string_view File) const -> bool
	{
		const auto& Assets = AssetPrivate::GetAssetRegistryState().Assets;
		const auto It = Assets.find(Path);
		return It != Assets.end() && It->second.PhysicalPath == File;
	}

	auto FindPackageReadInfo(const FPackagePath& Path, std::vector<FPackagePath>* DependencyHints)
		-> std::optional<FPackageReadInfo>
	{
		return AssetPrivate::GetAssetRegistryState().FindPackageReadInfo(Path, DependencyHints);
	}

	auto FindPackageExact(const FPackagePath& Path) -> FPackageCatalogEntry
	{
		return AssetPrivate::GetAssetRegistryState().FindPackageExact(Path);
	}

	auto ResolvePackagePath(const FPackagePath& Path,
		const FAssetPathQueryOptions& Options) -> FPackagePathResolveResult
	{
		return AssetPrivate::GetAssetRegistryState().ResolvePackagePath(Path, Options);
	}

	auto ResolveAssetObjectPath(const FSoftObjectPath& Path,
		const FAssetPathQueryOptions& Options) -> FObjectPathResolveResult
	{
		return AssetPrivate::GetAssetRegistryState().ResolveAssetObjectPath(Path, Options);
	}

	auto CaptureCompanionCandidates(std::span<const std::filesystem::path> NormalizedFiles,
		const std::unordered_set<FPackagePath>& Excluded) -> FAssetCatalogSnapshot
	{
		return AssetPrivate::GetAssetRegistryState().CaptureCompanionCandidates(NormalizedFiles, Excluded);
	}

	auto GetRegisteredPackageFiles(std::span<const std::string> PhysicalFolders) -> std::vector<std::string>
	{
		return AssetPrivate::GetAssetRegistryState().GetRegisteredPackageFiles(PhysicalFolders);
	}

	auto GetDiskRedirectorPackages() -> std::vector<FPackagePath>
	{
		return AssetPrivate::GetAssetRegistryState().GetDiskRedirectorPackages();
	}

	auto CaptureAssetCatalogSnapshot() -> FAssetCatalogSnapshot
	{
		return AssetPrivate::GetAssetRegistryState().CaptureCatalog();
	}

	auto CaptureAssetDependencyClosure(
		const FPackagePath& Root) -> FAssetDependencyClosureSnapshot
	{
		return AssetPrivate::GetAssetRegistryState().CaptureDependencyClosure(Root);
	}

	auto CaptureAssetCatalogChanges(uint64 FromRevision) -> FContentChangeBatch
	{
		return AssetPrivate::GetAssetRegistryState().CaptureChanges(FromRevision);
	}

	auto OnAssetRenamed() -> TMulticastDelegate<void(const FAssetData&, const FSoftObjectPath&)>&
	{ static TMulticastDelegate<void(const FAssetData&, const FSoftObjectPath&)> Event; return Event; }
	auto OnAssetCatalogChanged() -> TThreadSafeMulticastDelegate<void(const FContentChangeBatch&)>& { static TThreadSafeMulticastDelegate<void(const FContentChangeBatch&)> Event; return Event; }

	auto GetAssetCatalogRevision() -> uint64
	{
		return AssetPrivate::GetAssetRegistryState().GetRevision();
	}

	auto TryCaptureAssetPackagesAtRevision(const std::unordered_set<FPackagePath>& Paths, uint64 ExpectedRevision)
		-> std::optional<FAssetPackageMap>
	{
		return AssetPrivate::GetAssetRegistryState().TryCapturePackagesAtRevision(Paths, ExpectedRevision);
	}

	auto GetPackageReferenceCounts(const FPackagePath& Target) -> std::optional<FPackageReferenceCounts>
	{
		return AssetPrivate::GetAssetRegistryState().GetReferenceCounts(Target);
	}

	auto GetAssetReferencerPaths(const FPackagePath& Target) -> std::vector<FPackagePath>
	{
		return AssetPrivate::GetAssetRegistryState().GetReferencerPaths(Target);
	}

	auto GetAssetReferencers(const FPackagePath& Target) -> std::vector<FAssetPackageReferenceEdge>
	{
		return AssetPrivate::GetAssetRegistryState().GetReferencers(Target);
	}

	auto RevalidateAssetReferencers(FAssetReferencerQuery& Query) -> bool
	{
		return AssetPrivate::GetAssetRegistryState().RevalidateReferencers(Query);
	}

	auto CaptureAssetReferencers(std::span<const FPackagePath> Targets,
		EAssetReferencerRecords Records, EAssetReferencerScope Scope)
		-> FAssetReferencerQuery
	{
		return AssetPrivate::GetAssetRegistryState().CaptureReferencers(Targets, Records, Scope);
	}

	auto CaptureAssetRegistryPublication() -> FAssetRegistryPublication
	{
		return AssetPrivate::GetAssetRegistryState().CapturePublication();
	}

	auto PublishAssetRegistryPublication(
		FAssetRegistryPublication Publication) -> FAssetRegistryResult
	{
		return AssetPrivate::GetAssetRegistryState().Publish(std::move(Publication));
	}

	auto AssetsSaved(std::vector<FPackageData> Assets) -> void
	{
		AssetPrivate::GetAssetRegistryState().AssetsSaved(std::move(Assets));
	}

	auto PublishAssetRegistryDelta(FAssetRegistryDelta Delta) -> FAssetRegistryResult
	{
		return AssetPrivate::GetAssetRegistryState().PublishDelta(std::move(Delta));
	}

	auto FenceAssetRegistryProjection(std::span<const FPackagePath> Paths) -> void
	{
		AssetPrivate::GetAssetRegistryState().Fence(Paths);
		Durin::Private::InvalidateSoftObjectCaches();
	}

	auto ClearAssetRegistryProjectionFence(std::span<const FPackagePath> Paths) -> void
	{
		AssetPrivate::GetAssetRegistryState().ClearFence(Paths);
		Durin::Private::InvalidateSoftObjectCaches();
	}

	auto IsAssetRegistryProjectionFenced(const FPackagePath& Path) -> bool
	{
		return AssetPrivate::GetAssetRegistryState().IsFenced(Path);
	}

	auto CaptureAssetRegistryProjectionFences() -> std::vector<FPackagePath>
	{
		return AssetPrivate::GetAssetRegistryState().CaptureFences();
	}

}

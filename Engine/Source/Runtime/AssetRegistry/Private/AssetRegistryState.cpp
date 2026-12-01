#include "AssetRegistryStateInternal.h"
#include "DObject/SoftObjectPathServices.h"


namespace Durin
{
	namespace
	{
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
			FSoftObjectPath ObjectPath;
			if (!FSoftObjectPath::TryCreate(Data.TopLevelAssets.front().AssetPath,
				std::span<const std::string>{}, ObjectPath)) return Result;
			const FObjectPathResolveResult Exact = ResolveAssetObjectPathInCatalog(
				Assets, Fences, Revision, ObjectPath, Options);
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

		auto ValidatePublication(
			const FAssetRegistryPublication& Publication) -> FAssetRegistryResult
		{
			if (!Publication.bReferenceIndexComplete
				|| !Publication.ReferenceErrors.empty()
				|| Publication.ReferenceFingerprints.size() != Publication.Assets.size())
				return {EAssetRegistryError::StaleData,
					{.Reason = EAssetRegistryFailure::IncompleteProjection}};
			const auto PathsCanonical = [](const std::vector<FPackagePath>& Paths) {
				return std::ranges::is_sorted(Paths,
					[](const FPackagePath& Left, const FPackagePath& Right) {
						return Left.GetView() < Right.GetView();
					}) && std::adjacent_find(Paths.begin(), Paths.end()) == Paths.end();
			};
			std::vector<FAssetPackageReferenceEdge> ExpectedEdges;
			for (const auto& [Path, Data] : Publication.Assets)
			{
				if (Path != Data.PackagePath
					|| !Publication.ReferenceFingerprints.contains(Path)
					|| Data.ObjectCount == 0 || !PathsCanonical(Data.Dependencies)
					|| !PathsCanonical(Data.SoftDependencies)
					|| !PathsCanonical(Data.BuildDependencies)
					|| !std::ranges::is_sorted(Data.SearchableNames)
					|| std::adjacent_find(Data.SearchableNames.begin(),
						Data.SearchableNames.end()) != Data.SearchableNames.end()
					|| ((Data.BulkSegmentExtent == 0)
						!= Data.BulkSegmentDigest.IsZero()))
					return {EAssetRegistryError::CorruptFile,
						{.Reason = EAssetRegistryFailure::InconsistentMetadata, .Path = Path.ToString()}};
				if (!ArePackageAssetsValid(Data.TopLevelAssets, Path,
					Data.ObjectCount, Data.Dependencies))
					return {EAssetRegistryError::CorruptFile,
						{.Reason = EAssetRegistryFailure::InvalidPublicationAssets, .Path = Path.ToString()}};
				const FAssetPackageFingerprint ExpectedFingerprint{
					.FileSize = Data.FileSize,
					.LastWriteTimeTicks = Data.LastWriteTimeTicks,
					.ReaderVersion = Data.FormatVersion};
				if (Publication.ReferenceFingerprints.at(Path) != ExpectedFingerprint)
					return {EAssetRegistryError::CorruptFile,
						{.Reason = EAssetRegistryFailure::FingerprintMismatch, .Path = Path.ToString()}};
				auto Add = [&](EAssetReferenceKind Kind, const FPackagePath& Target) {
					ExpectedEdges.push_back({.SourcePackage = Path,
						.SourceFingerprint = ExpectedFingerprint, .Kind = Kind,
						.TargetPath = Target});
				};
				VisitAssetPackageReferences(Data, Add);
			}
			std::ranges::sort(ExpectedEdges,
				[](const FAssetPackageReferenceEdge& Left,
					const FAssetPackageReferenceEdge& Right) {
					return std::tuple(Left.TargetPath.GetView(),
						Left.SourcePackage.GetView(), Left.Kind)
						< std::tuple(Right.TargetPath.GetView(),
							Right.SourcePackage.GetView(), Right.Kind);
				});
			ExpectedEdges.erase(std::unique(ExpectedEdges.begin(), ExpectedEdges.end(),
				[](const FAssetPackageReferenceEdge& Left,
					const FAssetPackageReferenceEdge& Right) {
					return Left.SourcePackage == Right.SourcePackage
						&& Left.TargetPath == Right.TargetPath && Left.Kind == Right.Kind;
				}), ExpectedEdges.end());
			if (Publication.ReferenceEdges != ExpectedEdges)
				return {EAssetRegistryError::CorruptFile,
					{.Reason = EAssetRegistryFailure::EdgeMismatch}};
			return {};
		}
	}

	auto FAssetReferenceIndex::FindReferencers(
		const FPackagePath& Target) const -> std::vector<FAssetPackageReferenceEdge>
	{
		// Snapshot edges are ordered by target, source, and kind at capture.
		const auto Range = std::ranges::equal_range(Edges, Target.GetView(), {},
			[](const auto& Edge) { return Edge.TargetPath.GetView(); });
		return {Range.begin(), Range.end()};
	}

	auto FAssetReferenceIndex::FindTargets(
		const FPackagePath& Source) const -> std::vector<FPackagePath>
	{
		std::vector<FPackagePath> Result;
		for (const FAssetPackageReferenceEdge& Reference : Edges)
			if (Reference.SourcePackage == Source) Result.push_back(Reference.TargetPath);
		std::ranges::sort(Result, [](const FPackagePath& Left, const FPackagePath& Right) {
			return Left.GetView() < Right.GetView();
		});
		Result.erase(std::unique(Result.begin(), Result.end()), Result.end());
		return Result;
	}

	auto FAssetRegistrySnapshot::ResolvePackagePath(
		const FPackagePath& Path,
		const FAssetPathQueryOptions& Options) const -> FPackagePathResolveResult
	{
		return ResolvePackagePathInCatalog(Catalog.Assets, {}, Revision, Path, Options);
	}

	auto FAssetRegistrySnapshot::ResolveAssetObjectPath(const FSoftObjectPath& Path,
		const FAssetPathQueryOptions& Options) const -> FObjectPathResolveResult
	{
		return ResolveAssetObjectPathInCatalog(Catalog.Assets, {}, Revision, Path, Options);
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

	auto FAssetRegistryState::FindRedirectorsTo(
		const FPackagePath& Destination) const -> std::vector<FPackagePath>
	{
		std::shared_lock Lock(Mutex);
		std::vector<FPackagePath> Result;
		for (const auto& [Path, Data] : Assets)
			if (std::ranges::any_of(Data.TopLevelAssets,
				[&](const FAssetData& Asset) {
					return Asset.IsRedirector()
						&& Asset.RedirectDestination.GetPackagePath() == Destination;
				}))
				Result.push_back(Path);
		std::ranges::sort(Result, [](const FPackagePath& Left, const FPackagePath& Right) {
			return Left.GetView() < Right.GetView();
		});
		return Result;
	}

	auto FAssetRegistryState::CaptureCatalog() const -> FAssetCatalogSnapshot
	{
		std::shared_lock Lock(Mutex);
		return {.Revision = Revision, .Assets = Assets};
	}

	auto FAssetRegistryState::TryCapturePackagesAtRevision(const std::unordered_set<FPackagePath>& Paths, uint64 ExpectedRevision) const
		-> std::optional<FAssetCatalogSnapshot>
	{
		std::shared_lock Lock(Mutex);
		if (Revision != ExpectedRevision) return std::nullopt;
		FAssetCatalogSnapshot Result{.Revision = Revision};
		for (const auto& Path : Paths)
		{
			const auto It = Assets.find(Path);
			if (It != Assets.end()) Result.Assets.emplace(It->first, It->second);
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

	auto FAssetRegistryState::CaptureReferenceEdgesLocked() const
		-> std::vector<FAssetPackageReferenceEdge>
	{
		std::vector<FAssetPackageReferenceEdge> Result;
		for (const auto& [Source, Edges] : ReferenceEdgesBySource)
			Result.insert(Result.end(), Edges.begin(), Edges.end());
		std::ranges::sort(Result, [](const auto& Left, const auto& Right) {
			return std::tuple(Left.TargetPath.GetView(), Left.SourcePackage.GetView(), Left.Kind)
				< std::tuple(Right.TargetPath.GetView(), Right.SourcePackage.GetView(), Right.Kind);
		});
		return Result;
	}

	auto FAssetRegistryState::CaptureReferences() const -> FAssetReferenceIndex
	{
		std::shared_lock Lock(Mutex);
		FAssetReferenceIndex Result = References;
		Result.Revision = Revision;
		Result.Edges = CaptureReferenceEdgesLocked();
		return Result;
	}

	auto FAssetRegistryState::CaptureSnapshot() const -> FAssetRegistrySnapshot
	{
		std::shared_lock Lock(Mutex);
		FAssetRegistrySnapshot Result{
			.Revision = Revision,
			.Catalog = {.Revision = Revision, .Assets = Assets},
			.References = References};
		Result.References.Revision = Revision;
		Result.References.Edges = CaptureReferenceEdgesLocked();
		return Result;
	}

	auto FAssetRegistryState::CapturePublication() const -> FAssetRegistryPublication
	{
		std::shared_lock Lock(Mutex);
		return {.ExpectedRevision = Revision, .Assets = Assets,
			.ReferenceEdges = CaptureReferenceEdgesLocked(),
			.ReferenceFingerprints = References.SourceFingerprints,
			.ReferenceErrors = References.Errors,
			.bReferenceIndexComplete = References.bComplete};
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
		FAssetRegistryPublication Publication) -> FAssetRegistryResult
	{
		std::unique_lock Lock(Mutex);
		if (Publication.ExpectedRevision != Revision)
			return {EAssetRegistryError::StaleData, {.Reason = EAssetRegistryFailure::PublicationRevision,
				.Actual = Revision, .Expected = Publication.ExpectedRevision}};
		if (FAssetRegistryResult Validation = ValidatePublication(Publication); !Validation)
			return Validation;
		if (Assets == Publication.Assets
			&& CaptureReferenceEdgesLocked() == Publication.ReferenceEdges
			&& References.SourceFingerprints == Publication.ReferenceFingerprints
			&& References.bComplete == Publication.bReferenceIndexComplete)
		{
			References.Errors = std::move(Publication.ReferenceErrors);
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
		Assets = std::move(Publication.Assets);
		ReferenceEdgesBySource.clear();
		for (auto& Edge : Publication.ReferenceEdges)
			ReferenceEdgesBySource[Edge.SourcePackage].push_back(std::move(Edge));
		References.SourceFingerprints = std::move(Publication.ReferenceFingerprints);
		References.Errors = std::move(Publication.ReferenceErrors);
		References.bComplete = Publication.bReferenceIndexComplete;
		++Revision;
		Lock.unlock();
		OnAssetCatalogChanged().Broadcast(Batch);
		return {};
	}

	auto FAssetRegistryState::PublishDelta(FAssetRegistryDelta Delta) -> FAssetRegistryResult
	{
		std::unique_lock Lock(Mutex);
		if (Delta.ExpectedRevision != Revision)
			return {EAssetRegistryError::StaleData, {.Reason = EAssetRegistryFailure::DeltaRevision,
				.Actual = Revision, .Expected = Delta.ExpectedRevision}};
		// Validate the changed packages as a self-contained projection before mutating state.
		FAssetRegistryPublication Publication;
		std::unordered_set<FPackagePath> Touched;
		auto Touch = [&](const FPackagePath& Path) -> bool {
			return Path.IsValid() && Touched.insert(Path).second;
		};
		for (FPackageData& Data : Delta.Adds)
		{
			if (!Touch(Data.PackagePath) || Assets.contains(Data.PackagePath))
				return {EAssetRegistryError::StaleData,
					{.Reason = EAssetRegistryFailure::InvalidAdd, .Path = Data.PackagePath.ToString()}};
			Publication.Assets.emplace(Data.PackagePath, std::move(Data));
		}
		for (FPackageData& Data : Delta.Replaces)
		{
			if (!Touch(Data.PackagePath) || !Assets.contains(Data.PackagePath))
				return {EAssetRegistryError::StaleData,
					{.Reason = EAssetRegistryFailure::InvalidReplace, .Path = Data.PackagePath.ToString()}};
			Publication.Assets.insert_or_assign(Data.PackagePath, std::move(Data));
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

		for (const auto& [Path, Data] : Publication.Assets)
		{
			const FAssetPackageFingerprint Fingerprint{
				.FileSize = Data.FileSize,
				.LastWriteTimeTicks = Data.LastWriteTimeTicks,
				.ReaderVersion = Data.FormatVersion};
			Publication.ReferenceFingerprints.emplace(Path, Fingerprint);
			auto AddEdge = [&](EAssetReferenceKind Kind, const FPackagePath& Target) {
				Publication.ReferenceEdges.push_back({.SourcePackage = Path,
					.SourceFingerprint = Fingerprint, .Kind = Kind, .TargetPath = Target});
			};
			VisitAssetPackageReferences(Data, AddEdge);
		}
		std::ranges::sort(Publication.ReferenceEdges,
			[](const FAssetPackageReferenceEdge& Left,
				const FAssetPackageReferenceEdge& Right) {
				return std::tuple(Left.TargetPath.GetView(), Left.SourcePackage.GetView(), Left.Kind)
					< std::tuple(Right.TargetPath.GetView(), Right.SourcePackage.GetView(), Right.Kind);
			});
		Publication.ReferenceEdges.erase(std::unique(Publication.ReferenceEdges.begin(),
			Publication.ReferenceEdges.end()), Publication.ReferenceEdges.end());
		Publication.bReferenceIndexComplete = true;
		if (FAssetRegistryResult Validation = ValidatePublication(Publication); !Validation)
			return Validation;

		FContentChangeBatch Batch{Revision, Revision + 1};
		for (const FPackagePath& Path : Touched)
		{
			const auto Before = Assets.find(Path);
			const auto After = Publication.Assets.find(Path);
			if (Before != Assets.end() && After != Publication.Assets.end()
				&& Before->second == After->second) continue;
			Batch.Changes.push_back({Before == Assets.end() ? EContentChangeKind::Added
				: After == Publication.Assets.end() ? EContentChangeKind::Removed
				: EContentChangeKind::Modified,
				Before == Assets.end() ? "" : Before->second.PhysicalPath,
				After == Publication.Assets.end() ? "" : After->second.PhysicalPath,
				Before == Assets.end() ? "" : Path.ToString(),
				After == Publication.Assets.end() ? "" : Path.ToString()});
		}
		const bool Changed = !Batch.Changes.empty();
		if (!Batch.Changes.empty())
		{
			for (const FPackagePath& Path : Touched)
			{
				ReferenceEdgesBySource.erase(Path);
				References.SourceFingerprints.erase(Path);
				Assets.erase(Path);
			}
			for (auto& [Path, Data] : Publication.Assets)
				Assets.emplace(Path, std::move(Data));
			for (const auto& [Path, Fingerprint] : Publication.ReferenceFingerprints)
				References.SourceFingerprints.emplace(Path, Fingerprint);
			for (auto& Edge : Publication.ReferenceEdges)
				ReferenceEdgesBySource[Edge.SourcePackage].push_back(std::move(Edge));
			Changes.Append(Batch);
			++Revision;
		}
		for (const FPackagePath& Path : Touched) ProjectionFences.erase(Path);
		for (const FPackagePath& Path : Delta.ReferenceInvalidations)
			ProjectionFences.erase(Path);
		Lock.unlock();
		if (Changed) OnAssetCatalogChanged().Broadcast(Batch);
		return {};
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

	auto CaptureAssetReferenceIndex() -> FAssetReferenceIndex
	{
		return AssetPrivate::GetAssetRegistryState().CaptureReferences();
	}

	auto CaptureAssetRegistrySnapshot() -> FAssetRegistrySnapshot
	{
		return AssetPrivate::GetAssetRegistryState().CaptureSnapshot();
	}

	auto CaptureAssetRegistryPublication() -> FAssetRegistryPublication
	{
		return AssetPrivate::GetAssetRegistryState().CapturePublication();
	}

	auto PublishAssetRegistryPublication(
		FAssetRegistryPublication Publication) -> FAssetRegistryResult
	{
		FAssetRegistryResult Result = AssetPrivate::GetAssetRegistryState().Publish(
			std::move(Publication));
		if (Result)
		{
			AssetPrivate::MarkAssetRegistryCachesDirty();
			Durin::Private::InvalidateSoftObjectCaches();
		}
		return Result;
	}

	auto AssetsSaved(
		std::vector<FPackageData> Assets, const FAssetRegistryPublication& Expected) -> FAssetRegistryResult
	{
		if (Assets.empty()) return {};
		std::unordered_set<FPackagePath> SeenPaths;
		for (const FPackageData& Data : Assets)
		{
			if (!Data.PackagePath.IsValid()
				|| !SeenPaths.insert(Data.PackagePath).second)
				return {EAssetRegistryError::InvalidPath, {.Reason = EAssetRegistryFailure::InvalidBatch, .Path = Data.PackagePath.ToString()}};
		}
		FAssetRegistryDelta Delta{.ExpectedRevision = Expected.ExpectedRevision};
		for (FPackageData& Data : Assets)
		{
			const FPackagePath Path = Data.PackagePath;
			if (Expected.Assets.contains(Path))
				Delta.Replaces.push_back(std::move(Data));
			else
				Delta.Adds.push_back(std::move(Data));
			Delta.ReferenceInvalidations.push_back(Path);
		}
		return PublishAssetRegistryDelta(std::move(Delta));
	}

	auto PublishAssetRegistryDelta(FAssetRegistryDelta Delta) -> FAssetRegistryResult
	{
		FAssetRegistryResult Result = AssetPrivate::GetAssetRegistryState().PublishDelta(
			std::move(Delta));
		if (Result)
		{
			AssetPrivate::MarkAssetRegistryCachesDirty();
			Durin::Private::InvalidateSoftObjectCaches();
		}
		return Result;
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

	auto FindRedirectorsTo(const FPackagePath& Destination) -> std::vector<FPackagePath>
	{
		return AssetPrivate::GetAssetRegistryState().FindRedirectorsTo(Destination);
	}
}

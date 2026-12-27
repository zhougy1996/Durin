#include "AssetLoadAuditInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "DObject/PackagePersistence.h"
#include "PackageLoadTransaction.h"
#include "DObject/SoftObjectPathServices.h"
#include "Asset/RegistryOperations.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetObjectLoadTiming.h"
#include "Asset/StreamableHandle.h"
#include "AssetLiveLoadGuard.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "AssetRegistry/Publication.h"
#include "Asset/PackageResource.h"
#include "AssetPackageTaggedCodec.h"
#include "AssetPackageLinker.h"
#include "CookedArchiveTarget.h"
#include "CookedAssetRegistry.h"
#include "Asset/Redirector.h"
#include "AssetPackageArchive.h"
#include "Profiling/Profiling.h"

#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/Archive.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Misc/FileHelper.h"

#include "Misc/Paths.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"

namespace Durin::AssetPrivate
{
	std::atomic_uint64_t FAssetLiveLoadGuard::ActiveCount = 0;
	std::atomic_uint64_t FAssetLiveLoadGuard::Rejections = 0;

	thread_local FAssetLiveLoadGuard* FAssetLiveLoadGuard::WorkerGuard = nullptr;

	FAssetLiveLoadGuard::FAssetLiveLoadGuard(bool bInEnabled, bool bWorker)
		: bWorker(bWorker), bEnabled(bInEnabled)
	{
		if (bWorker)
		{
			Previous = std::exchange(WorkerGuard, this);
			return;
		}
		if (bEnabled)
		{
			InitialRejections = Rejections.load();
			++ActiveCount;
		}
	}

	FAssetLiveLoadGuard::~FAssetLiveLoadGuard()
	{
		if (bWorker) WorkerGuard = Previous;
		else if (bEnabled) --ActiveCount;
	}

	auto FAssetLiveLoadGuard::Check() -> bool
	{
		if (WorkerGuard)
		{
			for (auto* Guard = WorkerGuard; Guard; Guard = Guard->Previous) Guard->bRejected = true;
			return false;
		}
		if (ActiveCount.load() == 0) return true;
		++Rejections;
		return false;
	}

	auto FAssetLiveLoadGuard::WasRejected() const -> bool
	{
		if (bWorker) return bRejected;
		return bEnabled && Rejections.load() != InitialRejections;
	}

	auto FAssetLiveLoadGuard::RejectionError(std::string_view Operation, std::string_view Path) -> UnifiedError::FError
	{
		if (Operation.empty())
			return UnifiedError::FError{AssetLoadErrors::InUse, "A live operation was rejected during guarded package loading."};
		return UnifiedError::FError{AssetLoadErrors::InUse, Path.empty()
			? std::format("Implicit live {} is forbidden during guarded package loading.", Operation)
			: std::format("Implicit live {} for '{}' is forbidden during guarded package loading.", Operation, Path)};
	}
}

namespace Durin
{
	using AssetPrivate::FAssetLiveLoadGuard;
	namespace
	{
		// The owner may synchronously load another graph from PostLoad. Track
		// the whole notifying SCC, including ancestors of nested flushes.
		struct FNotificationScope
		{
			std::span<const FPackageLoadGraph::FVertex> Members;
			const FNotificationScope* Parent;
			static thread_local const FNotificationScope* Current;
			explicit FNotificationScope(std::span<const FPackageLoadGraph::FVertex> Members)
				: Members(Members), Parent(std::exchange(Current, this)) {}
			~FNotificationScope() { Current = Parent; }

			static auto Contains(const FPackagePath& Path) -> bool
			{
				for (auto* Scope = Current; Scope; Scope = Scope->Parent)
					if (std::ranges::find(Scope->Members, Path, &FPackageLoadGraph::FVertex::Path) != Scope->Members.end())
						return true;
				return false;
			}
		};
		thread_local const FNotificationScope* FNotificationScope::Current = nullptr;

		thread_local FAssetLoadAudit* GActiveAssetLoadAudit = nullptr;
		thread_local std::vector<TWeakObjectPtr<DPackage>>* GOwnedLoadPackages = nullptr;

		auto CheckSoftObjectThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}

		auto Error(UnifiedError::FErrorId Id, std::string_view Message) -> std::unexpected<UnifiedError::FError>
		{
			return std::unexpected(UnifiedError::FError{Id, Message});
		}

		auto ProjectionPendingError(const FPackagePath& Path) -> std::unexpected<UnifiedError::FError>
		{
			return Error(AssetLoadErrors::ProjectionPending, std::format("Registry projection for package {} is pending synchronization.", Path.ToString()));
		}

		auto CheckObject(DObject* Object, const DClass* ExpectedClass) -> FAssetLoadService::FLoadResult
		{
			if (!Object) return Error(AssetLoadErrors::NotFound, "The object is not present in its loaded package.");
			if (ExpectedClass && !Object->IsA(ExpectedClass))
				return Error(AssetLoadErrors::TypeMismatch, std::format(
					"The loaded object does not match expected class {}.", ExpectedClass->GetQualifiedName()));
			return Object;
		}

		auto ObjectPathResolutionError(
			const FObjectPathResolveResult& Resolution) -> std::unexpected<UnifiedError::FError>
		{
			auto RedirectError = [&](UnifiedError::FErrorId Id, std::string_view Message) {
				auto Result = Error(Id, Message);
				if (Resolution.FinalPath.IsValid() && Resolution.FinalPath != Resolution.RequestedPath)
					Result.error().PushContext("redirect path", Resolution.FinalPath.ToString());
				return Result;
			};
			switch (Resolution.State)
			{
			case EAssetPathResolveState::Resolved:
				break;
			case EAssetPathResolveState::ProjectionPending:
				return ProjectionPendingError(Resolution.FinalPath.GetPackagePath());
			case EAssetPathResolveState::NotFound:
				return Error(AssetLoadErrors::NotFound, "The object is not present in the registry.");
			case EAssetPathResolveState::MissingRedirectTarget:
				return RedirectError(AssetLoadErrors::NotFound, "The object redirect target is missing.");
			case EAssetPathResolveState::RedirectCycle:
				return RedirectError(AssetLoadErrors::CircularDependency, "The object redirect contains a cycle.");
			case EAssetPathResolveState::RedirectDepthExceeded:
				return RedirectError(AssetLoadErrors::CircularDependency, "The object redirect exceeds the maximum depth.");
			case EAssetPathResolveState::UnknownTargetClass:
				return RedirectError(AssetLoadErrors::UnknownClass, "The target's reflected class is unavailable.");
			case EAssetPathResolveState::RedirectTypeMismatch:
				return RedirectError(AssetLoadErrors::TypeMismatch, "The target has an incompatible class.");
			case EAssetPathResolveState::CorruptRedirector:
				return RedirectError(PackageReadErrors::CorruptFile, "CorruptRedirector: invalid object redirect metadata.");
			}
			return Error(Durin::PackageReadErrors::CorruptFile, "Object resolution returned an unknown state.");
		}
	}

	auto FPackageLoadTransaction::LoadPackageDetailed(const FPackagePath& Path)
		-> std::expected<DPackage*, UnifiedError::FError>
	{
		CheckSoftObjectThread();
		auto& Loader = FAssetRuntimeState::Get().GetLoadService();
		if (!Loader.IsIdle())
			return Error(AssetLoadErrors::InUse, "A load scope requires a top-level load invocation.");
		TGuardValue Owner(GOwnedLoadPackages, &Packages);
		return Loader.LoadPackageDetailed(Path);
	}

	FScopedAssetLoadAudit::FScopedAssetLoadAudit(FAssetLoadAudit& Output)
		: Previous(GActiveAssetLoadAudit)
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		Output = {};
		GActiveAssetLoadAudit = &Output;
	}
	FScopedAssetLoadAudit::~FScopedAssetLoadAudit()
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		GActiveAssetLoadAudit = Previous;
	}
	auto AssetPrivate::GetActiveAssetLoadAudit() -> FAssetLoadAudit* { return GActiveAssetLoadAudit; }

	auto ReportAssetLoadMutation(DObject* Object, std::string HandlerId,
		std::string Summary, EAssetLoadMutationKind Kind) -> void
	{
		if (!Object) return;
		if (!GActiveAssetLoadAudit) return;
		DPackage* Package = Object->GetPackage();
		FPackagePath PackagePath;
		if (Package) FPackagePath::TryCreate(Package->GetPackagePath(), PackagePath);
		GActiveAssetLoadAudit->Mutations.push_back({
			.PackagePath = std::move(PackagePath), .ObjectPath = Object->GetObjectPath(),
			.HandlerId = std::move(HandlerId), .Summary = std::move(Summary), .Kind = Kind});
	}

	auto FAssetRuntimeState::Get() -> FAssetRuntimeState&
	{
		static FAssetRuntimeState Instance;
		return Instance;
	}

	FAssetRuntimeState::FAssetRuntimeState()
		: Loader(RuntimeConfiguration)
		, Mutations(Loader, RuntimeConfiguration)
		, PackageRetirement([this](DObject& Object) {
			// Retirement follows actual graph teardown, not release of a user's references.
			auto* Package = Cast<DPackage>(&Object);
			if (State == EState::Stopped || !Package || !Package->IsGarbage() || !Package->IsAssetPackage()
				|| !Package->OwnsPackageRegistration()) return;
			GetPackageResourceManager().RetirePackage(Package->GetPackagePath());
			Durin::Private::InvalidateSoftObjectCaches();
		})
	{
	}

	auto FAssetLoadService::CheckPackage(const FPackagePath& Path, bool bImport) const -> FPackageResult
	{
		if (IsAssetRegistryProjectionFenced(Path)) return ProjectionPendingError(Path);
		if (FNotificationScope::Contains(Path))
			return Error(AssetLoadErrors::CircularDependency, std::format("Nested load requires notifying package '{}'.", Path.GetView()));
		if (IsPackageLoading(Path) && !FPackageLoadBatch::IsSuspended(Path))
			return Error(AssetLoadErrors::InUse, "The package is not ready for loading.");
		if (DPackage* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded()) return Resident;
		if (!Durin::FindPackageExact(Path))
			return Error(bImport ? AssetLoadErrors::MissingDependency : AssetLoadErrors::NotFound,
				"The package is not present in the registry.");
		return nullptr;
	}

	auto FAssetLoadService::FindResidentObject(const FObjectPathResolveResult& Resolution) const -> DObject*
	{
		// An uncatalogued live object is valid, but a broken redirect or a fence must not be bypassed.
		if (!Resolution && Resolution.State != EAssetPathResolveState::NotFound) return nullptr;
		const auto& Path = Resolution.FinalPath;
		auto* Object = Private::FindPackageObject(FindResidentPackage(Path.GetPackagePath()), Path);
		return IsValid(Object) && !Object->IsA<DAssetRedirector>() ? Object : nullptr;
	}

	auto FAssetLoadService::ResolveTarget(const FSoftObjectPath& Path, const DClass* ExpectedClass,
		FSoftObjectPath& FinalPath) -> FLoadResult
	{
		FinalPath = Path;
		if (!FAssetLiveLoadGuard::Check())
			return std::unexpected(FAssetLiveLoadGuard::RejectionError(Path.IsPackage() ? "package load" : "object load", Path.ToString()));
		if (!Path.IsValid()) return Error(AssetLoadErrors::InvalidPath, "A load requires a valid package or object path.");
		if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
			return std::unexpected(std::move(Admission.error()));
		if (Path.IsPackage())
		{
			if (ExpectedClass && !DPackage::StaticClass()->IsChildOf(ExpectedClass))
				return Error(AssetLoadErrors::TypeMismatch, "The expected class cannot accept a package.");
			return CheckPackage(Path.GetPackagePath());
		}
		if (ExpectedClass && !ExpectedClass->IsChildOf(DObject::StaticClass()))
			return Error(AssetLoadErrors::TypeMismatch, "An object load requires a DObject class.");
		const auto Resolution = ResolveAssetObjectPathForOperation(Path, {.ExpectedClass = ExpectedClass});
		auto* Object = FindResidentObject(Resolution);
		if (!Object && !Resolution) return ObjectPathResolutionError(Resolution);
		FinalPath = Resolution.FinalPath;
		if (Object) return CheckObject(Object, ExpectedClass);
		auto Package = CheckPackage(FinalPath.GetPackagePath());
		if (!Package || *Package) return FinishTarget(FinalPath, ExpectedClass, Package);
		return nullptr;
	}

	auto FAssetLoadService::FinishTarget(const FSoftObjectPath& FinalPath,
		const DClass* ExpectedClass, const FPackageResult& Package) -> FLoadResult
	{
		if (FinalPath.IsPackage()) return Package;
		if (!Package)
		{
			auto Failure = Package.error();
			Failure.PushContext("requested package", FinalPath.GetPackagePath().ToString());
			return std::unexpected(std::move(Failure));
		}
		return CheckObject(Private::FindPackageObject(*Package, FinalPath), ExpectedClass);
	}

	// One owner continuation per execution. Cyclic groups complete inline, so
	// only a singleton retains its own flight pointer across a yield.
	struct FPackageApplication
	{
		FPackageLoadBatch Batch;
		struct FCandidate
		{
			FPackageLoadGraph::FVertex Vertex;
			DPackage* Package = nullptr;
			DPackage* Existing = nullptr;
			std::unordered_set<DObject*> ExistingObjects;
			AssetPrivate::FBoundImports BoundImports;
			std::vector<TStrongObjectPtr<DObject>> ImportPins;
			std::shared_ptr<AssetPrivate::FLinkerEvents> Linker;
		};
		std::vector<FCandidate> Group;
		enum class EPhase { CreateAndBind, Preload, Validate, PostLoad, DeferredPostLoad };
		EPhase Phase = EPhase::CreateAndBind;
		bool bPublished = false;

		auto CanAdvance() const -> bool
		{
			return Group.empty() || !Group.front().Linker || AssetPrivate::CanAdvanceExports(*Group.front().Linker);
		}

		~FPackageApplication()
		{
			if (bPublished) return;
			Batch.SetSuspended(false);
			for (auto& Member : Group) Member.Linker.reset();
			for (auto& Member : Group)
				if (Member.Package && Member.Existing)
					for (auto* Object : GDObjectArray.GetObjectHierarchy(Member.Existing, EObjectQueryScope::IncludeUnpublished))
						if (!Object->IsGarbage() && !Member.ExistingObjects.contains(Object))
							MarkObjectHierarchyAsGarbage(Object);
		}
	};

	auto FInFlightPackage::CanAdvance() const -> bool
	{
		return !Application || Application->CanAdvance();
	}

	auto FAssetLoadService::Advance(FPackageSchedule& Schedule) -> std::optional<FPackageResult>
	{
		Schedule.bWaiting = false;
		if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
			return std::unexpected(std::move(Admission.error()));
		if (Schedule.CatalogRevision != GetAssetCatalogRevision())
			return Error(AssetLoadErrors::StaleData, "Asset catalog changed during loading. Retry the request.");

		const FPackagePath* Current = &Schedule.Root;
		std::vector<FPackageLoadGraph::FVertex> Component;
		auto Fail = [&](UnifiedError::FError Failure) -> FPackageResult {
			if (!Component.empty()) Component.front().Flight->Application.reset();
			for (const auto& Member : Component)
				if (!Member.Flight->Failure) Member.Flight->Failure = Failure;
			if (*Current != Schedule.Root) Failure.PushContext("dependency package", Current->ToString());
			return std::unexpected(std::move(Failure));
		};
		try
		{
			if (Schedule.Ready.empty())
			{
				if (auto* Node = Schedule.NextSummary())
				{
					Current = &Node->Path;
					auto Existing = CheckPackage(*Current, *Current != Schedule.Root);
					if (!Existing) return Fail(std::move(Existing.error()));
					if (*Existing)
					{
						Schedule.Publish(*Node);
						if (*Current == Schedule.Root) return Existing;
						return std::nullopt;
					}
					auto& Flight = *Node->Flight;
					if (Flight.Failure) return Fail(*Flight.Failure);
					if (!Flight.Linker && !Flight.Application)
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("Asset.Load");
						DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={} execution={} revision={} {}", Schedule.RequestId,
							Flight.ExecutionId, Schedule.CatalogRevision, Current->GetView()));
						if (auto Result = PrepareSummary(*Current, Flight); !Result)
						{
							Flight.Failure = Result.error();
							return Fail(std::move(Result.error()));
						}
					}
					Schedule.Discover(*Node);
					return std::nullopt;
				}
			}
			if (!Schedule.Ready.empty()) Schedule.Pipeline.Reap();
			auto& Applying = Schedule.Applying;
			auto Runnable = std::ranges::find_if(Applying, [](auto* Node) {
				return Node->Flight->CanAdvance();
			});
			if (Runnable != Applying.end())
			{
				auto* Node = *Runnable;
				Component.push_back({Node->Path, 0, Node->Flight.get()});
				Applying.erase(Runnable);
			}
			else if (Applying.size() < 8) Component = Schedule.NextComponent();
			if (Component.empty())
			{
				if (Applying.empty() && Schedule.Reading.empty() && Schedule.Pending.empty())
					return Error(AssetLoadErrors::InvalidObjectGraph, "No runnable package component remains.");
				Schedule.bWaiting = true;
				return std::nullopt;
			}
			Current = &Component.front().Path;
			// A previously prepared job can rejoin here without another summary.
			// This edge fails only the nested request, never the outer execution.
			for (const auto& Member : Component)
				if (FNotificationScope::Contains(Member.Path))
					return Error(AssetLoadErrors::CircularDependency, std::format("Nested load requires notifying package '{}'.", Member.Path.GetView()));
			auto Result = ApplyComponent(Component, Schedule);
			if (!Result) return Fail(std::move(Result.error()));
			if (!*Result)
			{
				auto& Node = Schedule.Nodes.at(*Current);
				Node.State = FPackageSchedule::FNode::EState::Applying;
				Applying.push_back(&Node);
				return std::nullopt;
			}
			Component.front().Flight->Application.reset();
			// Do not enqueue peers through internal edges of an already committed cycle.
			for (const auto& Member : Component)
				Schedule.Nodes.at(Member.Path).State = FPackageSchedule::FNode::EState::Published;
			for (const auto& Member : Component)
			{
				Schedule.Publish(Schedule.Nodes.at(Member.Path));
				if (Member.Flight->Work) Member.Flight->Work->ReleaseStorage();
			}
			if (*Current == Schedule.Root) return Result;
			return std::nullopt;
		}
		catch (const std::exception& Exception)
		{
			return Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph,
				std::format("Package '{}': load callback failed: {}", Current->ToString(), Exception.what())});
		}
		catch (...)
		{
			return Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph, "Package load callback threw an exception."});
		}
	}

	auto FAssetLoadService::PrepareSummary(const FPackagePath& Path, FInFlightPackage& Flight) -> FStepResult
	{
		using namespace AssetPrivate;
		FScopedObjectLoadPhase LoadPhase(Path, EObjectLoadPhase::LoadPackage);
		if (!Flight.Work) return Error(AssetLoadErrors::StaleData, "Resident dependency retired during loading.");
		auto& Work = *Flight.Work;
		if (!Work.Result)
		{
			if (FindResidentPackage(Path) && (Work.Result.error().Is(AssetLoadErrors::NotFound)
				|| Work.Result.error().Is(PackageReadErrors::CorruptFile)))
				return Error(AssetLoadErrors::StaleData, "Package closure changed. Reload the full package.");
			return Work.Result;
		}
		if (!Work.Tables) return Error(AssetLoadErrors::StaleData, "Prepared package was retired.");
		const bool bCooked = RuntimeConfiguration.IsCooked();
		if (bCooked)
			if (auto Valid = FAssetRuntimeState::Get().ValidateCookedPackage(Path, Work.Digest); !Valid) return Valid;
		const auto& Metadata = Work.Tables->Metadata;
		if (!ValidateMapExports(Metadata.Summary.PackageFlags, Metadata.TopLevelAssets).value_or(true))
			return Error(PackageReadErrors::CorruptFile, "Invalid map exports.");
		auto Linker = MakeLinkerEvents();
		const FLinkerLoadOptions Admission{
			.bCooked = bCooked, .Target = bCooked ? CookedArchiveTarget(RuntimeConfiguration) : FArchiveTarget{}};
		if (auto Result = PrepareLinker(*Linker, std::move(*Work.Tables), Admission); !Result) return Result;
		Work.Tables.reset();

		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ProcessDependencies");
		FScopedObjectLoadPhase Timing(Path, EObjectLoadPhase::ResolveImports);
		auto& Dependencies = Flight.Dependencies;
		const auto& Tables = GetLinkerTables(*Linker);
		if (bCooked) Dependencies.append_range(Tables.Metadata.HardPackageDependencies);
		// Top-level native fields and retired reflected tags share the wire format.
		// Schedule available imports, but diagnose missing authored targets on use.
		for (const auto& Entry : Tables.Imports)
		{
			const auto& Import = Entry.ObjectPath;
			if (Flight.Imports.contains(Import)) continue;
			const auto Resolution = ResolveAssetObjectPathForOperation(Import);
			if (!Resolution && !(Resolution.State == EAssetPathResolveState::NotFound
				&& FindResidentPackage(Import.GetPackagePath())))
			{
				if (!bCooked && Resolution.State == EAssetPathResolveState::NotFound) continue;
				auto Result = ObjectPathResolutionError(Resolution);
				Result.error().PushContext("dependency object", Import.ToString());
				Result.error().PushContext("dependency package", Import.GetPackagePath().ToString());
				return std::unexpected(std::move(Result.error()));
			}
			const auto& Target = Resolution ? Resolution.FinalPath : Import;
			Flight.Imports.emplace(Import, Target);
			Dependencies.push_back(Target.GetPackagePath());
		}
		std::ranges::sort(Dependencies);
		Dependencies.erase(std::ranges::unique(Dependencies).begin(), Dependencies.end());
		Flight.Linker = std::move(Linker);
		return {};
	}

	auto FAssetLoadService::ApplyComponent(std::span<const FPackageLoadGraph::FVertex> Component,
		FPackageSchedule& Schedule) -> FPackageResult
	{
		using namespace AssetPrivate;
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ApplyComponent");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("request={} size={} {}", Schedule.RequestId,
			Component.size(), Component.front().Path.GetView()));
		auto& Saved = Component.front().Flight->Application;
		if (Saved && !Saved->CanAdvance()) return nullptr;
		const bool bStarting = !Saved;
		if (bStarting) Saved = std::make_shared<FPackageApplication>();
		auto& State = *Saved;
		auto& Batch = State.Batch;
		auto& Group = State.Group;
		if (!bStarting) Batch.SetSuspended(false);
		if (bStarting)
		{
			Group.reserve(Component.size());
			// A second root may have published this component since summary processing.
			for (const auto& Vertex : Component)
			{
				if (Vertex.Flight->Failure) return std::unexpected(*Vertex.Flight->Failure);
				auto Existing = CheckPackage(Vertex.Path, true);
				if (!Existing) return Existing;
				if (*Existing) continue;
				if (!Vertex.Flight->Linker || !Vertex.Flight->Work)
					return Error(AssetLoadErrors::StaleData, "Published dependency retired during loading. Retry the request.");
				auto& Member = Group.emplace_back(Vertex);
				Member.Existing = FindResidentPackage(Vertex.Path);
				if (Member.Existing)
				{
					const auto Digest = Member.Existing->GetDiskImageDigest();
					if (Digest != Vertex.Flight->Work->Digest)
						return Error(AssetLoadErrors::StaleData, "Captured package image is stale. Reload the full package.");
					const auto Objects = GDObjectArray.GetObjectHierarchy(Member.Existing, EObjectQueryScope::IncludeUnpublished);
					Member.ExistingObjects.insert(Objects.begin(), Objects.end());
				}
			}
			if (Group.empty()) return FindResidentPackage(Component.front().Path);

			std::vector<FPackagePath> Paths;
			Paths.reserve(Group.size());
			for (const auto& Member : Group) Paths.push_back(Member.Vertex.Path);
			if (!Batch.TryClaim(Paths)) return Error(AssetLoadErrors::InUse, "A package identity is already claimed.");

			for (auto& Member : Group)
			{
				Member.Package = Batch.Reserve(Member.Vertex.Path, Member.Existing);
				if (!Member.Package) return Error(AssetLoadErrors::AlreadyExists, "Package identity changed before export creation.");
				Member.Linker = std::move(Member.Vertex.Flight->Linker);
			}
		}
		// Recursive preload within a cycle needs every peer on the owner.
		const auto& Execution = *Component.front().Flight;
		FExportLanes Lanes{Batch, Schedule.Pipeline.Progress, Execution.ExecutionId, Execution.Priority};
		auto* Slice = Component.size() == 1 && !Group.front().Existing ? &Lanes : nullptr;
		auto SuspendExports = [&]() -> FPackageResult {
			Batch.SetSuspended(true);
			return nullptr;
		};
		const bool bCooked = RuntimeConfiguration.IsCooked();
		using EPhase = FPackageApplication::EPhase;
		if (State.Phase == EPhase::CreateAndBind)
		{
			std::unordered_map<FPackagePath, DPackage*> Peers;
			for (auto& Member : Group)
			{
				const auto& Flight = *Member.Vertex.Flight;
				DURIN_PROFILE_CPU_ZONE_NAMED("Asset.CreateExports");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("execution={}", Flight.ExecutionId));
				if (bStarting)
					if (auto Valid = Flight.Work->CheckGeneration(); !Valid)
						return std::unexpected(std::move(Valid.error()));
				FLinkerLoadOptions Options{
					.MainDigest = Flight.Work->Digest,
					.ValidatedBulk = Flight.Work->Bulk ? &*Flight.Work->Bulk : nullptr,
					.ExistingPackage = Member.Existing, .ExistingObjects = Member.Existing ? &Member.ExistingObjects : nullptr};
				if (auto Result = CreateExports(*Member.Linker, Member.Package, Options, Member.BoundImports, Slice); !Result)
					return std::unexpected(std::move(Result.error()));
				if (HasPendingExports(*Member.Linker)) return SuspendExports();
				if (Group.size() > 1) Peers.emplace(Member.Vertex.Path, Member.Package);
			}
			for (auto& Member : Group)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Asset.BindImports");
				for (const auto& [Import, Target] : Member.Vertex.Flight->Imports)
				{
					const auto& Path = Target.GetPackagePath();
					DPackage* Package = nullptr;
					if (Path == Member.Vertex.Path) Package = Member.Package;
					else if (auto Peer = Peers.find(Path); Peer != Peers.end()) Package = Peer->second;
					else Package = FindResidentPackage(Path);
					auto* Object = Package ? Private::FindPackageObject(Package, Target) : nullptr;
					if (Object)
					{
						Member.BoundImports.emplace(Import, Object);
						// Other request interests can disappear while an export is suspended.
						if (Slice) Member.ImportPins.emplace_back(Object);
					}
					else if (bCooked)
						return Error(AssetLoadErrors::MissingDependency, std::format("Missing cooked dependency '{}'.", Target.ToString()));
				}
			}
			State.Phase = EPhase::Preload;
		}
		// Each pass finishes for the entire component before its successor.
		// Only a singleton can suspend, with its cursor owned by the linker.
		auto RunPass = [&](auto&& Members, auto Pass, EPhase Next) -> FPackageResult {
			for (auto& Member : Members)
			{
				if (auto Result = Pass(*Member.Linker, Slice); !Result)
					return std::unexpected(std::move(Result.error()));
				if (HasPendingExports(*Member.Linker)) return SuspendExports();
			}
			State.Phase = Next;
			return Group.front().Package;
		};
		if (State.Phase == EPhase::Preload)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.PreloadExports");
			auto Result = RunPass(Group | std::views::reverse, PreloadExports, EPhase::Validate);
			if (!Result || !*Result) return Result;
		}
		if (State.Phase == EPhase::Validate)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ValidateComponent");
			auto Result = RunPass(Group, ValidateExports, EPhase::PostLoad);
			if (!Result || !*Result) return Result;
		}
		if (State.Phase == EPhase::PostLoad)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.PostLoadComponent");
			auto Result = RunPass(Group | std::views::reverse, PostLoadExports, EPhase::DeferredPostLoad);
			if (!Result || !*Result) return Result;
		}
		if (GOwnedLoadPackages)
		{
			GOwnedLoadPackages->reserve(GOwnedLoadPackages->size() + Group.size());
			for (const auto& Member : Group)
				if (!Member.Existing) GOwnedLoadPackages->emplace_back(Member.Package);
		}
		{
			FNotificationScope Notifications(Component);
			for (auto& Member : Group | std::views::reverse)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Asset.DeferredPostLoadComponent");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("execution={}", Member.Vertex.Flight->ExecutionId));
				DeferredPostLoadExports(*Member.Linker);
			}
		}
		if (Schedule.CatalogRevision != GetAssetCatalogRevision())
			return Error(AssetLoadErrors::StaleData, "Asset catalog changed during component notification. Retry the request.");
		for (const auto& Member : Group)
			if (auto Valid = Member.Vertex.Flight->Work->CheckGeneration(); !Valid)
				return std::unexpected(std::move(Valid.error()));
		// Transfer the skeleton's pins without a second object hierarchy walk.
		for (auto& Member : Group)
			Member.Vertex.Flight->PublishedPins = TakeExportPins(*Member.Linker);
		// Publication observers can reenter the loader. Retire all archive routes first.
		for (auto& Member : Group) Member.Linker.reset();
		State.bPublished = true;
		Batch.Publish();
		return Group.front().Vertex.Flight == Component.front().Flight ? Group.front().Package
			: FindResidentPackage(Component.front().Path);
	}

	auto FAssetLoadService::FindResidentPackage(const FPackagePath& Path) const -> DPackage*
	{
		if (IsPackageLoading(Path)) return nullptr;
		DPackage* Package = FindPackage(Path.GetView());
		return Package && !Package->IsGarbage() && Package->IsAssetPackage()
			? Package : nullptr;
	}

	auto FAssetRuntimeState::TrackCookedTextureLoad(const std::shared_ptr<FPackageResourceRequest>& Request,
		Tasks::FTask Completion, std::function<void()> Cancel) -> void
	{
		CheckGameThread();
		check(IsAcceptingRequests());
		// Without a Game queue the owner may still need to publish a completed decode.
		if (CookedTextureLoads.size() == CookedTextureLoads.capacity())
			std::erase_if(CookedTextureLoads, [](const auto& Load) { return Load.Request.expired() && Load.Completion.IsCompleted(); });
		CookedTextureLoads.push_back({Request, std::move(Completion), std::move(Cancel)});
	}

	auto FAssetRuntimeState::Shutdown() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!FAssetLiveLoadGuard::Check()) return;
		if (State == EState::Uninitialized || State == EState::Stopped)
		{
			SetAssetQueryPublicationEnabled(false);
			return;
		}
		StopAcceptingRequests();
		for (auto& Load : CookedTextureLoads) Load.Cancel();
		// Timed waits claim only the target dependency chain, never unrelated Game work.
		for (auto& Load : CookedTextureLoads)
			Load.Completion.Wait(std::numeric_limits<double>::infinity());
		CookedTextureLoads.clear();
		CancelAsyncLoading();
		PackageSavePrivate::SetAsyncSaveAdmission(false);
		std::optional<UnifiedError::FError> DrainError;
		if (!DPackage::DrainAsyncSaves(&DrainError))
		{ DURIN_ERROR("Asset shutdown could not drain saves: {}", DrainError->ToString()); return; }
		SetAssetQueryPublicationEnabled(false);
		FlushAssetRegistryCaches();
		GetPackageResourceManager().RetireAllPackages();
		CookedPackageIndex.Store(nullptr);
		State = EState::Stopped;
		Durin::Private::InvalidateSoftObjectCaches();
	}

	auto FAssetRuntimeState::FindCookedPackage(const FPackagePath& Path) const -> std::optional<AssetPrivate::FCookedPackageIdentity>
	{
		const auto Index = CookedPackageIndex.Load();
		if (!Index) return {};
		const auto Found = Index->find(Path);
		if (Found == Index->end()) return {};
		return Found->second;
	}

	auto FAssetRuntimeState::ValidateCookedPackage(const FPackagePath& Path, FXxHash128 Digest) const -> std::expected<void, UnifiedError::FError>
	{
		const auto Identity = FindCookedPackage(Path);
		if (!Identity || Identity->Digest != Digest)
			return Error(PackageReadErrors::CorruptFile, "Cooked package differs from CookManifest: " + Path.ToString());
		return {};
	}

	auto FAssetRuntimeState::Initialize(FAssetRuntimeConfiguration Configuration)
		-> std::expected<void, UnifiedError::FError>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!FAssetLiveLoadGuard::Check())
			return std::unexpected(FAssetLiveLoadGuard::RejectionError("Initialize"));
		if (State == EState::Running)
		{
			if (RuntimeConfiguration == Configuration) return {};
			return Error(AssetLoadErrors::InUse,
				"Asset runtime configuration cannot be replaced while Engine Asset is initialized.");
		}
		if (State == EState::Stopping)
			return Error(AssetLoadErrors::InUse, "Asset shutdown must complete before initialization.");
		// First initialization must not touch reflected types before InitializeDObjectClasses.
		if (!Loader.IsIdle() || (State == EState::Stopped && !GetLiveAssetPackages().empty()))
			return Error(AssetLoadErrors::InUse, "Asset loading or resident package cleanup is incomplete.");
		std::shared_ptr<const AssetPrivate::FCookedPackageIndex> PackageIndex;
		if (Configuration.IsCooked())
			if (auto Result = AssetPrivate::InitializeCookedAssetRegistry(Configuration, PackageIndex); !Result) return Result;
		CookedPackageIndex.Store(std::move(PackageIndex));
		RuntimeConfiguration = std::move(Configuration);
		PackageSavePrivate::SetAsyncSaveAdmission(true);
		State = EState::Running;
		SetAssetQueryPublicationEnabled(true);
		return {};
	}

	auto FAssetRuntimeState::CheckRequestAdmission() const -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (State == EState::Uninitialized)
			return Error(AssetLoadErrors::NotInitialized, "Asset loading requires InitializeAssetRuntime before use.");
		if (!IsAcceptingRequests())
			return Error(Durin::AssetLoadErrors::ShuttingDown, "Asset requests are closed for shutdown.");
		return {};
	}

	auto FAssetRuntimeState::StopAcceptingRequests() -> void
	{
		if (!FAssetLiveLoadGuard::Check()) return;
		if (!IsAcceptingRequests()) return;
		State = EState::Stopping;
		DURIN_DEBUG("Asset manager stopped accepting new requests");
	}

	auto FAssetLoadService::FindLoadedObject(const FSoftObjectPath& Path,
		const DClass* ExpectedClass, DObject* Cached) -> DObject*
	{
		if (!FAssetLiveLoadGuard::Check()) return nullptr;
		CheckSoftObjectThread();
		if (!FAssetRuntimeState::Get().IsAcceptingRequests()) return nullptr;
		// Catalog, fence, and object-identity changes invalidate the private cache epoch.
		if (Cached)
		{
			const auto* Package = Cached->GetPackage();
			return Package && !IsPackageLoading(Package->GetPackagePathIdentity()) ? Cached : nullptr;
		}
		return FindResidentObject(ResolveAssetObjectPathForOperation(Path, {.ExpectedClass = ExpectedClass}));
	}
}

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
#include "AssetRegistry/PackageReadInfo.h"
#include "AssetRegistry/Scan.h"
#include "AssetRegistry/Publication.h"
#include "Asset/PackageResource.h"
#include "AssetPackageTaggedCodec.h"
#include "AssetPackageLinker.h"
#include "LoosePackageBinding.h"
#include "CookedArchiveTarget.h"
#include "CookedAssetRegistry.h"
#include "Asset/Redirector.h"
#include "AssetPackageArchive.h"
#include "Profiling/Profiling.h"

#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/Archive.h"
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
	thread_local FAssetLiveLoadGuard* FAssetLiveLoadGuard::Current = nullptr;

	FAssetLiveLoadGuard::FAssetLiveLoadGuard()
		: Previous(std::exchange(Current, this))
	{}

	FAssetLiveLoadGuard::~FAssetLiveLoadGuard()
	{
		Current = Previous;
	}

	auto FAssetLiveLoadGuard::Check() -> bool
	{
		for (auto* Scope = Current; Scope; Scope = Scope->Previous) Scope->bRejected = true;
		return Current == nullptr;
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
			std::span<FAsyncPackage* const> Members;
			const FNotificationScope* Parent;
			static thread_local const FNotificationScope* Current;
			explicit FNotificationScope(std::span<FAsyncPackage* const> Members)
				: Members(Members), Parent(std::exchange(Current, this)) {}
			~FNotificationScope() { Current = Parent; }

			static auto Contains(const FPackagePath& Path) -> bool
			{
				for (auto* Scope = Current; Scope; Scope = Scope->Parent)
					if (std::ranges::find(Scope->Members, Path, &FAsyncPackage::Path) != Scope->Members.end())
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

	auto FAssetLoadService::CheckPackage(const FPackagePath& Path, bool bImport, std::string_view Source) const -> FPackageResult
	{
		if (IsAssetRegistryProjectionFenced(Path)) return ProjectionPendingError(Path);
		if (FNotificationScope::Contains(Path))
			return Error(AssetLoadErrors::CircularDependency, std::format("Nested load requires notifying package '{}'.", Path.GetView()));
		if (DPackage* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded()) return Resident;
		const auto Entry = FindPackageReadInfo(Path);
		if (!Source.empty() && (!Entry || Entry->PhysicalPath != Source))
			return Error(AssetLoadErrors::StaleData, "Package source changed during loading.");
		if (!Entry)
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

	struct FPackageCandidate
	{
		FPackageLoadScope Scope;
		bool bPhaseComplete = false;
		AssetPrivate::FBoundImports BoundImports;
		std::vector<TStrongObjectPtr<DObject>> ImportPins;
		FPackageResourceHandle BulkResource;
		FPackageResourceHandle CreatedBulk;

		~FPackageCandidate()
		{
			if (CreatedBulk)
				AssetPrivate::FLoosePackageBinding::Withdraw(GetPackageResourceManager(), Scope.GetPackage()->GetPackagePathIdentity().ToString(), CreatedBulk);
		}
	};

	auto FAssetPackageState::CanAdvance() const -> bool
	{
		return !Linker || AssetPrivate::CanAdvanceExports(*Linker);
	}

	auto FAssetLoadService::Advance(FAssetPackageLoader& Loader, std::chrono::steady_clock::time_point Deadline) -> bool
	{
		using namespace AssetPrivate;
		using EState = FAssetPackageLoader::EState;
		using EPhase = FAssetPackageLoader::EPhase;
		Loader.Reap();
		auto Members = Loader.NextComponent();
		if (Members.empty())
		{
			auto* Node = Loader.NextSummary();
			if (!Node) return false;
			Members.push_back(Node);
		}
		auto& Current = *Members.front();
		const bool Summary = Current.Phase == EPhase::Setup && (!Current.Linker || HasPendingExports(*Current.Linker));
		for (auto* Member : Members) Member->State = EState::Executing;
		auto* Source = &Current;
		auto Fail = [&](UnifiedError::FError Failure) {
			Loader.Fail(*Source, std::move(Failure));
			return true;
		};
		try
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.Load");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("execution={} {}", Current.ExecutionId, Current.Path.GetView()));
			if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
				return Fail(std::move(Admission.error()));
			if (Summary)
			{
				if (!Current.Linker)
				{
					auto Existing = CheckPackage(Current.Path, !Current.RootCount,
						Current.Work ? std::string_view(Current.Work->File) : std::string_view{});
					if (!Existing) return Fail(std::move(Existing.error()));
					if (*Existing)
					{
						Loader.AdvanceTo(Members, EPhase::Done);
						if (Current.Work) Current.Work->ReleaseStorage();
						return true;
					}
					if (Current.Failure) return Fail(*Current.Failure);
				}
				std::vector<FPackagePath> Dependencies;
				if (auto Result = PrepareSummary(Current.Path, Current, Dependencies, Deadline); !Result)
					return Fail(std::move(Result.error()));
				if (HasPendingExports(*Current.Linker)) Loader.Resume(Current);
				else if (Current.Work->bCookedInput)
				{
					if (!std::ranges::equal(Dependencies, Current.Dependencies, {}, std::identity{}, &FAsyncPackage::Path))
						return Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Cooked imports disagree with the registry."});
					Loader.FinishSummary(Current);
				}
				else if (Loader.LinkDependencies(Current, Dependencies)) Loader.FinishSummary(Current);
				return true;
			}

			const auto Phase = Current.Phase;
			if (Phase == EPhase::Setup)
			{
				Loader.AdvanceTo(Members, EPhase::Create);
				return true;
			}
			if (Phase == EPhase::Publish)
			{
				// A cyclic reference must never escape to a peer that can still fail validation.
				for (auto* Member : Members)
				{
					Source = Member;
					if (auto Valid = Member->Work->CheckGeneration(); !Valid) return Fail(std::move(Valid.error()));
				}
				if (GOwnedLoadPackages) GOwnedLoadPackages->reserve(GOwnedLoadPackages->size() + Members.size());
				// A concurrent catalog publication can remap a path without touching its old files.
				// Keep IO, cleanup, failure propagation and notifications outside the read lock.
				auto Commit = [&]() -> bool {
					FPackageSourceReadScope Sources;
					for (auto* Member : Members)
					{
						Source = Member;
						if (!Sources.Matches(Member->Path, Member->Work->File)) return false;
					}
					for (auto* Member : Members)
					{
						auto& Scope = Member->Candidate->Scope;
						Member->PublishedPins = CommitExports(*Member->Linker);
						if (GOwnedLoadPackages && !Scope.GetExistingObjects())
							GOwnedLoadPackages->emplace_back(Scope.GetPackage());
						Scope.Publish();
					}
					return true;
				};
				if (!Commit()) return Fail(UnifiedError::FError{AssetLoadErrors::StaleData, "Package source changed during loading."});
				for (auto* Member : Members)
				{
					Member->Linker.reset();
					Member->Work->ReleaseStorage();
					Member->Candidate->CreatedBulk.reset();
					Member->Candidate.reset();
				}
				Loader.AdvanceTo(Members, EPhase::Done);
				for (auto* Member : Members) OnAssetPackagesChanged().Broadcast(&Member->Path);
				return true;
			}
			std::optional<FNotificationScope> Notifications;
			if (Phase == EPhase::Deferred) Notifications.emplace(Members);
			for (size_t Index = 0; Index < Members.size(); ++Index)
			{
				auto* Member = Members[Notifications ? Members.size() - 1 - Index : Index];
				Source = Member;
				if (Phase == EPhase::Create && !Member->Candidate)
				{
					if (auto Result = ReservePackage(*Member); !Result) return Fail(std::move(Result.error()));
				}
				auto& Candidate = *Member->Candidate;
				if (Candidate.bPhaseComplete) continue;
				auto& Linker = *Member->Linker;
				FExportLanes Lanes{Members.size() == 1 ? &Candidate.Scope : nullptr,
					Loader.Progress, Member->ExecutionId, Member->Priority, Deadline};
				FStepResult Result;
				switch (Phase)
				{
				case EPhase::Create:
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Asset.CreateExports");
					const FExportDestination Destination{
						.Package = *Candidate.Scope.GetPackage(), .MainDigest = Member->Work->Digest,
						.BulkResource = Candidate.BulkResource,
						.ExistingObjects = Candidate.Scope.GetExistingObjects()};
					Result = CreateExports(Linker, Destination, Candidate.BoundImports, &Lanes);
					break;
				}
				case EPhase::Bind: Result = BindImports(*Member); break;
				case EPhase::Serialize: Result = PreloadExports(Linker, &Lanes); break;
				case EPhase::Validate: Result = ValidateExports(Linker, &Lanes); break;
				case EPhase::PostLoad: Result = PostLoadExports(Linker, &Lanes); break;
				case EPhase::Deferred:
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Asset.DeferredPostLoadComponent");
					DeferredPostLoadExports(Linker, Deadline);
					break;
				}
				default: require(false);
				}
				if (!Result) return Fail(std::move(Result.error()));
				Candidate.bPhaseComplete = !HasPendingExports(Linker);
				if (!Candidate.bPhaseComplete || (Index + 1 < Members.size() && std::chrono::steady_clock::now() >= Deadline))
				{
					Loader.Resume(*Member);
					return true;
				}
			}

			for (auto* Member : Members) Member->Candidate->bPhaseComplete = false;
			Loader.AdvanceTo(Members, static_cast<EPhase>(static_cast<int>(Phase) + 1));
			return true;
		}
		catch (const std::exception& Exception)
		{
			return Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph,
				std::format("Package '{}': load callback failed: {}", Source->Path.ToString(), Exception.what())});
		}
		catch (...)
		{
			return Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph, "Package load callback threw an exception."});
		}
	}

	auto FAssetLoadService::PrepareSummary(const FPackagePath& Path, FAsyncPackage& Flight,
		std::vector<FPackagePath>& Dependencies, std::chrono::steady_clock::time_point Deadline) -> FStepResult
	{
		using namespace AssetPrivate;
		FScopedObjectLoadPhase LoadPhase(Path, EObjectLoadPhase::LoadPackage);
		if (!Flight.Work) return Error(AssetLoadErrors::StaleData, "Resident dependency retired during loading.");
		auto& Work = *Flight.Work;
		const bool bCooked = Work.bCookedInput;
		if (!Flight.Linker)
		{
			if (bCooked && (Work.Result || !Work.Digest.IsZero()))
				if (auto Valid = FAssetRuntimeState::Get().ValidateCookedPackage(Path, Work.Digest); !Valid) return Valid;
			if (!Work.Result)
			{
				if (FindResidentPackage(Path) && (Work.Result.error().Is(AssetLoadErrors::NotFound)
					|| Work.Result.error().Is(PackageReadErrors::CorruptFile)))
					return Error(AssetLoadErrors::StaleData, "Package closure changed. Reload the full package.");
				return Work.Result;
			}
			if (!Work.Tables) return Error(AssetLoadErrors::StaleData, "Prepared package was retired.");
			const auto& Metadata = Work.Tables->Metadata;
			if (!ValidateMapExports(Metadata.Summary.PackageFlags, Metadata.TopLevelAssets).value_or(true))
				return Error(PackageReadErrors::CorruptFile, "Invalid map exports.");
			Flight.Linker = PrepareLinker(std::move(*Work.Tables),
				{.bCooking = bCooked, .Target = bCooked ? CookedArchiveTarget(RuntimeConfiguration) : FArchiveTarget{}});
			Work.Tables.reset();
		}
		FLinkerImports Imports;
		if (auto Result = ValidateSummary(*Flight.Linker, Imports, Deadline); !Result) return Result;
		if (HasPendingExports(*Flight.Linker)) return {};

		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ProcessDependencies");
		FScopedObjectLoadPhase Timing(Path, EObjectLoadPhase::ResolveImports);
		Flight.Imports.reserve(Imports.size());
		for (const auto& Import : Imports)
		{
			const auto Resolution = ResolveAssetObjectPathForOperation(Import);
			if (!Resolution && !(Resolution.State == EAssetPathResolveState::NotFound
				&& FindResidentPackage(Import.GetPackagePath())))
			{
				// Authored archives report missing references at the consuming field.
				if (!bCooked && Resolution.State == EAssetPathResolveState::NotFound) continue;
				auto Result = ObjectPathResolutionError(Resolution);
				Result.error().PushContext("dependency object", Import.ToString());
				Result.error().PushContext("dependency package", Import.GetPackagePath().ToString());
				return std::unexpected(std::move(Result.error()));
			}
			const auto& Target = Resolution ? Resolution.FinalPath : Import;
			Flight.Imports.emplace_back(Import, Target);
			Dependencies.push_back(Target.GetPackagePath());
		}
		std::ranges::sort(Dependencies);
		Dependencies.erase(std::ranges::unique(Dependencies).begin(), Dependencies.end());
		return {};
	}

	auto FAssetLoadService::ReservePackage(FAsyncPackage& Member) -> FStepResult
	{
		if (auto Valid = Member.Work->CheckGeneration(); !Valid) return Valid;
		auto Resident = CheckPackage(Member.Path, true, Member.Work->File);
		if (!Resident) return std::unexpected(std::move(Resident.error()));
		if (*Resident) return Error(AssetLoadErrors::StaleData, "Package became resident during loading.");
		auto* Existing = FindPackage(Member.Path.GetView());
		if (Existing && Existing->GetDiskImageDigest() != Member.Work->Digest)
			return Error(AssetLoadErrors::StaleData, "Captured package image is stale. Reload the full package.");

		Member.Candidate = std::make_shared<FPackageCandidate>();
		auto& Candidate = *Member.Candidate;
		if (!Candidate.Scope.Reserve(Member.Path, Existing))
			return Error(AssetLoadErrors::InUse, "Package identity is unavailable for loading.");
		if (auto& Bulk = Member.Work->Bulk)
		{
			auto Registration = Bulk->Register(GetPackageResourceManager(), Member.Path.ToString(),
				!Existing, &Candidate.CreatedBulk);
			if (!Registration)
			{
				const auto& Failure = Registration.error();
				if (Failure.Code == EPackageResourceRegistrationError::InvalidGeneration)
					return Error(AssetLoadErrors::StaleData, Failure.Message);
				return Error(Failure.Code == EPackageResourceRegistrationError::ShuttingDown
					? AssetLoadErrors::ShuttingDown : PackageReadErrors::CorruptFile, FormatPackageResourceRegistrationError(Failure));
			}
			Candidate.BulkResource = std::move(*Registration);
		}
		return {};
	}

	auto FAssetLoadService::BindImports(FAsyncPackage& Node) -> FStepResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.BindImports");
		auto& Candidate = *Node.Candidate;
		for (const auto& [Import, Target] : Node.Imports)
		{
			// PrepareSummary sorted and deduplicated these exact resolved paths.
			const auto& Path = Target.GetPackagePath();
			const auto It = std::ranges::lower_bound(Node.Dependencies, Path, {}, &FAsyncPackage::Path);
			require(It != Node.Dependencies.end() && (*It)->Path == Path);
			auto* Package = (*It)->Candidate ? (*It)->Candidate->Scope.GetPackage() : FindResidentPackage(Path);
			if (auto* Object = Private::FindPackageObject(Package, Target))
			{
				Candidate.BoundImports.emplace(Import, Object);
				Candidate.ImportPins.emplace_back(Object);
			}
			else if (Node.Work->bCookedInput)
				return Error(AssetLoadErrors::MissingDependency, std::format("Missing cooked dependency '{}'.", Target.ToString()));
		}
		return {};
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
		return Index ? Index->Find(Path) : std::nullopt;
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

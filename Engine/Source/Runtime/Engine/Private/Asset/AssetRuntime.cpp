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

	FAssetLiveLoadGuard::FAssetLiveLoadGuard(bool bInEnabled) : bEnabled(bInEnabled)
	{
		if (bEnabled)
		{
			InitialRejections = Rejections.load();
			++ActiveCount;
		}
	}

	FAssetLiveLoadGuard::~FAssetLiveLoadGuard()
	{
		if (bEnabled) --ActiveCount;
	}

	auto FAssetLiveLoadGuard::Check() -> bool
	{
		if (ActiveCount.load() == 0) return true;
		++Rejections;
		return false;
	}

	auto FAssetLiveLoadGuard::WasRejected() const -> bool
	{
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
				|| Package->IsGraphPrivate() || FindPackage(Package->GetPackagePath()) != Package) return;
			GetPackageResourceManager().RetirePackage(Package->GetPackagePath());
			Durin::Private::InvalidateSoftObjectCaches();
		})
	{
	}

	auto FAssetLoadService::CheckPackage(const FPackagePath& Path, FPendingLoad* Owner) const -> FPackageResult
	{
		if (IsAssetRegistryProjectionFenced(Path)) return ProjectionPendingError(Path);
		if (const auto It = PendingLoads.find(Path); It != PendingLoads.end())
		{
			// Only an import edge can join an unpublished component.
			const auto& Target = *It->second;
			if (!Owner || !Target.Package || Target.Phase == ELoadPhase::PostLoading || Target.Phase == ELoadPhase::Failed)
				return Error(AssetLoadErrors::InUse, "The package is not ready for loading.");
			Owner->LowLink = std::min(Owner->LowLink, Target.Index);
			return Target.Package.Get();
		}
		if (DPackage* Resident = FindResidentPackage(Path); Resident && Resident->IsFullyLoaded()) return Resident;
		if (!Durin::FindPackageExact(Path))
			return Error(Owner ? AssetLoadErrors::MissingDependency : AssetLoadErrors::NotFound,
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

	auto FAssetLoadService::ApplyPackage(const FPackagePath& Path, FPackageLoadInputs& Inputs,
		FPendingLoad* Owner) -> FPackageResult
	{
		// An earlier root may have published this package, or PostLoad may have closed admission.
		if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
			return std::unexpected(std::move(Admission.error()));
		auto Existing = CheckPackage(Path, Owner);
		if (!Existing || *Existing) return Existing;

		AssetPrivate::FScopedObjectLoadPhase LoadPhase(Path, AssetPrivate::EObjectLoadPhase::LoadPackage);
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.Load");
		TGuardValue Depth(LoadDepth, LoadDepth + 1);
		auto Record = std::make_shared<FPendingLoad>();
		Record->Path = Path;
		if (DPackage* Resident = FindResidentPackage(Path))
		{
			Record->bRestoring = true;
			Record->Package.Reset(Resident);
			const auto Objects = GDObjectArray.GetObjectHierarchy(Resident, EObjectQueryScope::IncludeUnpublished);
			Record->ExistingObjects.insert(Objects.begin(), Objects.end());
		}
		Record->Index = Record->LowLink = NextLoadIndex++;
		bool bCompleted = false;
		struct FDiscardScope
		{
			std::function<void()> Cleanup;
			~FDiscardScope() { Cleanup(); }
		} CandidateScope{[&] { if (!bCompleted) DiscardIncomplete(Record->Index); }};
		try
		{
			CompletionStack.push_back(Record);
			PendingLoads.emplace(Path, Record);
			if (auto Load = LoadPackageInternal(*Record, Inputs); !Load)
				return std::unexpected(std::move(Load.error()));
			if (Record->LowLink == Record->Index)
			{
				if (auto Complete = CompleteComponent(*Record); !Complete)
					return std::unexpected(std::move(Complete.error()));
			}
			else if (Owner)
				Owner->LowLink = std::min(Owner->LowLink, Record->LowLink);
			bCompleted = true;
			return Record->Package.Get();
		}
		catch (const std::exception& Exception)
		{
			return Error(Durin::AssetLoadErrors::InvalidObjectGraph, std::format("Package '{}': load callback failed: {}", Path.ToString(), Exception.what()));
		}
		catch (...)
		{
			return Error(Durin::AssetLoadErrors::InvalidObjectGraph, std::format("Package '{}': load callback threw an exception.", Path.ToString()));
		}
	}

	auto FAssetLoadService::ResolveDependencyPackage(FPendingLoad& Owner, FPackageLoadInputs& Inputs,
		const FPackagePath& Path, DPackage*& OutPackage) -> std::expected<void, Durin::UnifiedError::FError>
	{
		auto Result = ApplyPackage(Path, Inputs, &Owner);
		OutPackage = Result.value_or(nullptr);
		if (!Result)
		{
			Result.error().PushContext("dependency package", Path.ToString());
			return std::unexpected(std::move(Result.error()));
		}
		return {};
	}

	auto FAssetLoadService::ResolveDependencyObject(FPendingLoad& Owner, FPackageLoadInputs& Inputs,
		const FSoftObjectPath& Path, DObject*& OutObject) -> std::expected<void, Durin::UnifiedError::FError>
	{
		OutObject = nullptr;
		const auto Resolution = Durin::ResolveAssetObjectPathForOperation(Path);
		if (!Resolution)
		{
			// Match the public object loader's resident fallback without bypassing load phases
			// or projection fences. A catalog refresh need not evict completed objects.
			if (Resolution.State == EAssetPathResolveState::NotFound
				&& (IsPackageLoading(Path.GetPackagePath()) || FindResidentPackage(Path.GetPackagePath())))
			{
				DPackage* Resident = nullptr;
				if (auto Result = ResolveDependencyPackage(Owner, Inputs, Path.GetPackagePath(), Resident); !Result)
					return Result;
				if (DObject* Object = Private::FindPackageObject(Resident, Path))
				{
					OutObject = Object;
					return {};
				}
			}
			auto Result = ObjectPathResolutionError(Resolution);
			Result.error().PushContext("dependency object", Path.ToString());
			return Result;
		}
		DPackage* Package = nullptr;
		if (auto Result = ResolveDependencyPackage(Owner, Inputs, Resolution.FinalPath.GetPackagePath(), Package); !Result)
			return Result;
		OutObject = Private::FindPackageObject(Package, Resolution.FinalPath);
		if (!OutObject) return Error(AssetLoadErrors::MissingDependency,
			std::format("Dependency object '{}' is absent from its package.", Resolution.FinalPath.ToString()));
		return {};
	}

	auto FAssetLoadService::CompleteComponent(FPendingLoad& Root) -> std::expected<void, Durin::UnifiedError::FError>
	{
		// Pending DFS suffix is exactly this strongly connected component. Copy it
		// because PostLoad may synchronously complete an independent component.
		std::vector<std::shared_ptr<FPendingLoad>> Group;
		for (auto It = CompletionStack.rbegin(); It != CompletionStack.rend(); ++It)
		{
			Group.push_back(*It);
			if (It->get() == &Root) break;
		}
		for (const auto& Member : Group)
		{
			if (Member->Phase != ELoadPhase::ValuesRestored || !Member->Validate || !Member->PostLoad)
				return Error(Durin::AssetLoadErrors::InvalidObjectGraph, "Load component contains unrestored values.");
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ValidateComponent");
			if (auto Result = Member->Validate(); !Result) return Result;
		}
		// Allocate the explicit operation's ownership entries before notifications.
		if (GOwnedLoadPackages)
		{
			GOwnedLoadPackages->reserve(GOwnedLoadPackages->size() + Group.size());
			for (const auto& Member : Group)
				if (!Member->bRestoring) GOwnedLoadPackages->emplace_back(Member->Package.Get());
		}
		for (const auto& Member : Group) Member->Phase = ELoadPhase::PostLoading;
		for (const auto& Member : Group)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.PostLoadComponent");
			Member->PostLoad();
		}
		for (const auto& Member : Group)
		{
			PendingLoads.erase(Member->Path);
			CompletionStack.pop_back();
		}
		// Publication adds no cache owner and does not schedule global collection.
		return {};
	}

	auto FAssetLoadService::DiscardIncomplete(uint64 FirstIndex) noexcept -> void
	{
		// Hide every candidate first. Physical retirement can run object callbacks.
		for (const auto& Record : CompletionStack)
			if (Record->Index >= FirstIndex)
			{
				Record->Phase = ELoadPhase::Failed;
				if (DPackage* Package = Record->Package.Get())
				{
					if (Record->bRestoring)
					{
						for (auto* Object : GDObjectArray.GetObjectHierarchy(Package, EObjectQueryScope::IncludeUnpublished))
							if (!Object->IsGarbage() && !Record->ExistingObjects.contains(Object))
								MarkObjectHierarchyAsGarbage(Object);
					}
					else
					{
						MarkObjectHierarchyAsGarbage(Package);
						Package->RetireGarbageRegistration();
					}
				}
			}
		while (!CompletionStack.empty() && CompletionStack.back()->Index >= FirstIndex)
		{
			PendingLoads.erase(CompletionStack.back()->Path);
			CompletionStack.pop_back();
		}
	}

	auto FAssetLoadService::LoadPackageInternal(FPendingLoad& Record, FPackageLoadInputs& Inputs)
		-> std::expected<void, UnifiedError::FError>
	{
		const auto& Path = Record.Path;
		AssetPrivate::FScopedObjectLoadPhase LoadPhase(Path, AssetPrivate::EObjectLoadPhase::ReadPackage);
		DURIN_PROFILE_CPU_ZONE_NAMED("Asset.LoadPackage");
		auto Read = Inputs.Get(Path);
		if (!Read) return std::unexpected(std::move(Read.error()));
		const auto& Input = **Read;
		if (!Input.Result)
		{
			if (Record.bRestoring && Input.Result.error().Is(AssetLoadErrors::NotFound))
				return Error(AssetLoadErrors::StaleData, "Package image is missing. Reload the full package.");
			return Input.Result;
		}
		const auto& PhysicalPath = Input.PhysicalPath;
		const FByteView Bytes = Input.Bytes;
		const auto MainDigest = FXxHash128::HashBuffer(Bytes);
		if (RuntimeConfiguration.IsCooked())
		{
			if (auto Valid = FAssetRuntimeState::Get().ValidateCookedPackage(Path, MainDigest); !Valid) return Valid;
		}
		if (Record.bRestoring)
		{
			const auto Expected = Record.Package->GetDiskImageDigest();
			if (MainDigest != Expected)
				return Error(Durin::AssetLoadErrors::StaleData, "Package image changed. Reload the full package.");
			auto Current = FFileHelper::HashFileXx128(PhysicalPath);
			if (!Current || *Current != Expected)
				return Error(AssetLoadErrors::StaleData, "Captured package image is stale. Reload the full package.");
		}
		AssetPrivate::FAssetPackageReadContext ReadContext{
			.PackageBytes = Bytes, .PackagePath = Path,
			.PhysicalBulkBytes = Input.BulkBytes,
			.bResourceBackedBulk = true,
			.bCooked = RuntimeConfiguration.IsCooked(),
			.MainDigest = MainDigest, .PhysicalPath = PhysicalPath};
		{
			ReadContext.ExistingPackage = Record.bRestoring ? Record.Package.Get() : nullptr;
			ReadContext.ExistingObjects = Record.bRestoring ? &Record.ExistingObjects : nullptr;
			ReadContext.DependencyLoadPolicy = AssetPrivate::FAssetPackageDependencyLoadPolicy{
				.ResolvePackage = [this, &Record, &Inputs](const FPackagePath& Dependency, DPackage*& Out) {
					return ResolveDependencyPackage(Record, Inputs, Dependency, Out);
				},
				.ResolveObject = [this, &Record, &Inputs](const FSoftObjectPath& Object, DObject*& Out) {
					return ResolveDependencyObject(Record, Inputs, Object, Out);
				},
			};
			ReadContext.DeferCompletion = [&Record](std::function<std::expected<void, Durin::UnifiedError::FError>()> Validate, std::function<void()> Notify) {
				Record.Validate = std::move(Validate);
				Record.PostLoad = std::move(Notify);
				Record.Phase = ELoadPhase::ValuesRestored;
			};
			DPackage* Package = nullptr;
			return AssetPrivate::TaggedPackage::Load(
				ReadContext, Package,
				[&](DPackage* LoadedPackage) -> std::expected<void, Durin::UnifiedError::FError> {
					if (!LoadedPackage || FindPackage(Path.GetView()) != LoadedPackage || (Record.Package && Record.Package.Get() != LoadedPackage))
						return Error(Durin::AssetLoadErrors::AlreadyExists, "The package skeleton is already resident.");
					Record.Package.Reset(LoadedPackage);
					Record.Phase = ELoadPhase::Skeleton;
					return {};
				},
				{});
		}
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

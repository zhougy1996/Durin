#include "Asset/Testing/PackageReloadTesting.h"
#include "Materials/MaterialPackageReloadDiagnostic.h"
#include "CoreGlobals.h"
#include "Materials/MaterialFunctionValidation.h"
#include "PackageLoadTransaction.h"
#include "Asset/PackageReload.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Asset/PackageResource.h"
#include "Asset/RegistryOperations.h"
#include "AssetPackageLinker.h"
#include "Components/PrimitiveComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Components/SkyLightComponent.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/MountPaths.h"
#include "DynamicRHI.h"
#include "RenderResource.h"
#include "RenderingThread.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		using Status = EPackageReloadStatus;
		using Failure = EPackageReloadFailure;
		using Stage = EPackageReloadStage;
		enum class EReloadDiagnosticCode : uint8
		{
			None, FileInspection, MissingOperation, AlreadyActive, Cancelled, CookedRuntime, EmptyRequest,
			InvalidPackage, PackageBudget, InvalidIdentity, UnsavedPackage, MissingFile, InjectedQuiesceFailure,
			InjectedMainReadFailure, InjectedBulkReadFailure, InjectedRuntimeFailure, InjectedReferenceFailure,
			InjectedDiskRevalidationFailure, InjectedFinalValidationFailure, ObserverException, Allocation,
			CallbackException, TextureBudget, VolumeBudget, FunctionPreparation, TexturePreparation,
			MaterialPreparation, UnsupportedClass, ResourceRead, GraphPreparation, Replacement,
			ResourceRevalidation, DependencyRelease,
		};

		using Reason = EReloadDiagnosticCode;
		bool GPackageReloadActive = false;
		thread_local const Testing::FPackageReloadFault* GPackageReloadFault = nullptr;
		auto DescribeFailure(Reason Code, const FPackageReloadDiagnostic& Diagnostic) -> std::string;

		auto MakeMaterialDetails(std::optional<FMaterialCompileStatus> Status,
			std::span<const FMaterialProgramDiagnostic> Diagnostics)
			-> std::shared_ptr<const FPackageReloadDiagnosticDetails>
		{
			auto Details = std::make_shared<FMaterialPackageReloadDiagnosticDetails>();
			Details->CompileStatus = std::move(Status);
			Details->Diagnostics.assign(Diagnostics.begin(), Diagnostics.end());
			return Details;
		}

		auto MakeResult(Status InStatus, Failure InFailure, Stage InStage,
			const FPackagePath& Path, Reason Code, FPackageReloadDiagnostic Diagnostic = {}) -> FPackageReloadResult
		{
			FPackageReloadResult Result{.Status = InStatus, .Failure = InFailure};
			Diagnostic.PackagePath = Path;
			Diagnostic.Stage = InStage;
			if (Diagnostic.Message.empty() && !Diagnostic.Cause) Diagnostic.Message = DescribeFailure(Code, Diagnostic);
			Result.Diagnostics.push_back(std::move(Diagnostic));
			return Result;
		}

		auto IsCancelled(const FPackageReloadRequest& Request) -> bool
		{
			return Request.IsCancelled && Request.IsCancelled();
		}

		auto Injected(Testing::EPackageReloadFaultPoint Point, uint64 Package = 0, uint64 Object = 0) -> bool
		{
			return GPackageReloadFault && *GPackageReloadFault && (*GPackageReloadFault)(Point, Package, Object);
		}


		auto GatherHierarchy(DObject* Root, EObjectQueryScope Scope,
			std::vector<DObject*>& Out) -> void
		{
			if (!Root) return;
			Out.push_back(Root);
			for (DObject* Child : GDObjectArray.GetObjectsWithOuter(Root, Scope))
				GatherHierarchy(Child, Scope, Out);
		}

		auto IsSupportedTopLevel(const DObject& Object) -> bool
		{
			const DClass* Class = Object.GetClass();
			return Class == DTexture2D::StaticClass()
				|| Class == DVolumeTexture::StaticClass()
				|| Class == DMaterial::StaticClass()
				|| Class == DMaterialInstanceConstant::StaticClass()
				|| Class == DMaterialParameterCollection::StaticClass()
				|| Object.IsA(DMaterialFunctionInterface::StaticClass());
		}

		auto MakeAdmittedClasses() -> std::vector<const DClass*>
		{
			std::vector<const DClass*> Result{
				DTexture2D::StaticClass(), DVolumeTexture::StaticClass(),
				DMaterial::StaticClass(), DMaterialInstanceConstant::StaticClass()};
			// Inner asset objects (for example import provenance) are admitted by
			// exact registered class after the top-level family has been checked.
			for (DClass* Class : GetDerivedClasses(DObject::StaticClass(), true))
				if (Class && !std::ranges::contains(Result, Class))
					Result.push_back(Class);
			return Result;
		}

		auto MapGraphFailure(AssetPrivate::EPackageGraphPrepareStatus Value) -> Failure
		{
			using S = AssetPrivate::EPackageGraphPrepareStatus;
			switch (Value)
			{
			case S::Unsupported: return Failure::Unsupported;
			case S::BudgetExceeded: return Failure::BudgetExceeded;
			case S::Stale: return Failure::Stale;
			case S::Busy: return Failure::Busy;
			case S::MissingDependency: return Failure::InvalidClosure;
			case S::InvalidClosure: return Failure::InvalidClosure;
			case S::Cancelled: return Failure::None;
			case S::ValuesPrepared: return Failure::None;
			}
			return Failure::InvalidClosure;
		}

		auto MapReplacementFailure(EObjectReplacementError Value) -> Failure
		{
			switch (Value)
			{
			case EObjectReplacementError::IncompatibleType: return Failure::IncompatibleGraph;
			case EObjectReplacementError::UnmappedReference: return Failure::UnmappedReference;
			case EObjectReplacementError::BudgetExceeded:
			case EObjectReplacementError::AllocationFailure: return Failure::BudgetExceeded;
			case EObjectReplacementError::Stale: return Failure::Stale;
			case EObjectReplacementError::Busy: return Failure::Busy;
			case EObjectReplacementError::ParticipantRejected: return Failure::ParticipantRejected;
			case EObjectReplacementError::Unsupported: return Failure::Unsupported;
			case EObjectReplacementError::InvalidGraph:
			case EObjectReplacementError::MapCollision: return Failure::IncompatibleGraph;
			case EObjectReplacementError::None: return Failure::None;
			}
			return Failure::IncompatibleGraph;
		}

		auto AddBytes(uint64 Value, uint64 Limit, uint64& Total) -> bool
		{
			if (Value > Limit - Total) return false;
			Total += Value;
			return true;
		}

		auto PrepareRuntimeProducts(std::span<AssetPrivate::FPreparedPackageGraph> Graphs,
			const FPackageReloadBudget& Budget, uint64 ClosureBytes,
			FPackageReloadResult& OutResult) -> bool
		{
			uint64 CpuBytes = ClosureBytes;
			uint64 GpuBytes = 0;
			for (auto& Graph : Graphs)
			{
				std::vector<DObject*> Objects;
				GatherHierarchy(Graph.GetPackage(), EObjectQueryScope::IncludeUnpublished, Objects);
				for (size_t Reverse = Objects.size(); Reverse > 1; --Reverse)
				{
					DObject* Object = Objects[Reverse - 1];
					Object->PostLoad();
					Object->ClearLoadedCustomVersions();
					Object->ClearLoadedDeprecatedProperties();
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
				for (DObject* Object : Objects)
				{
					if (auto* Collection = Cast<DMaterialParameterCollection>(Object))
						if (const auto Layout = Collection->BuildLayout(); !Layout)
						{
							OutResult = MakeResult(Status::Failed, Failure::ResourcePreparationFailed,
								Stage::PrepareRuntimeProducts, {}, Reason::MaterialPreparation,
								{.ObjectPath = Object->GetObjectPath(), .Message = Layout.error().Message});
							return false;
						}
					// Selected compilation must leave installed CPU data; do not retry failed work.
					if (auto* Texture = Cast<DTexture>(Object);
						Texture && (!Texture->IsAsyncCacheComplete() || !Texture->HasPlatformData()))
					{
						OutResult = MakeResult(Status::Failed, Failure::ResourcePreparationFailed,
							Stage::PrepareRuntimeProducts, {},
							Reason::TexturePreparation, {.ObjectPath = Object->GetObjectPath()});
						return false;
					}
				}
				if (GDynamicRHI && std::ranges::any_of(Objects, [](DObject* Object) {
					const auto* Texture = Cast<DTexture>(Object);
					return Texture && Texture->HasPendingRenderResourceInitialization();
				}))
				{
					// All selected uploads precede this fence. No GameThread callbacks or GPU idle wait.
					FRenderCommandFence ResourceFence;
					ResourceFence.BeginFence();
					ResourceFence.Wait();
				}
				for (DObject* Object : Objects)
				{
					if (auto* Function = Cast<DMaterialFunctionInterface>(Object))
					{
						const std::array<DMaterialFunctionInterface*, 1> Roots{Function};
						std::vector<FMaterialFunctionOwnerStamp> Closure;
						const auto Validation = ValidateMaterialFunctionDependencies(Roots, Closure);
						if (!Validation)
						{
							OutResult = MakeResult(Status::Failed, Failure::ResourcePreparationFailed,
								Stage::PrepareRuntimeProducts, {}, Reason::FunctionPreparation,
								{.ObjectPath = Object->GetObjectPath(), .Details = MakeMaterialDetails({}, Validation.Diagnostics)});
							return false;
						}
					}
					if (auto* Texture = Cast<DTexture>(Object);
						GDynamicRHI && Texture
						&& (!Texture->GetResource() || !Texture->GetResource()->GetTextureRHI_GameThread()))
					{
						OutResult = MakeResult(Status::Failed, Failure::ResourcePreparationFailed,
							Stage::PrepareRuntimeProducts, {},
							Reason::TexturePreparation, {.ObjectPath = Object->GetObjectPath()});
						return false;
					}
					if (auto* Material = Cast<DMaterialInterface>(Object);
						GDynamicRHI && Material
						&& Material->GetMaterialCompileStatus().State == EMaterialCompileState::Failed)
					{
						OutResult = MakeResult(Status::Failed, Failure::ResourcePreparationFailed,
							Stage::PrepareRuntimeProducts, {},
							Reason::MaterialPreparation, {.ObjectPath = Object->GetObjectPath(),
							.Details = MakeMaterialDetails(Material->GetMaterialCompileStatus(), Material->GetMaterialCompileDiagnostics())});
						return false;
					}
					if (auto* Texture2D = Cast<DTexture2D>(Object))
					{
						for (const auto& Mip : Texture2D->GetPlatformData()->Mips)
							if (!AddBytes(Mip.Pixels.size(), Budget.MaximumRetainedCpuBytes, CpuBytes)
								|| !AddBytes(Mip.Pixels.size(), Budget.MaximumCandidateGpuBytes, GpuBytes))
							{
								OutResult = MakeResult(Status::Failed, Failure::BudgetExceeded,
									Stage::PrepareRuntimeProducts, {},
									Reason::TextureBudget);
								return false;
							}
					}
					else if (auto* Volume = Cast<DVolumeTexture>(Object))
					{
						for (const auto& Mip : Volume->GetPlatformData()->Mips)
							if (!AddBytes(Mip.Voxels.size(), Budget.MaximumRetainedCpuBytes, CpuBytes)
								|| !AddBytes(Mip.Voxels.size(), Budget.MaximumCandidateGpuBytes, GpuBytes))
							{
								OutResult = MakeResult(Status::Failed, Failure::BudgetExceeded,
									Stage::PrepareRuntimeProducts, {},
									Reason::VolumeBudget);
								return false;
							}
					}
				}
			}
			return true;
		}

		auto CaptureExternalRenderConsumers(std::span<DObject* const> OldObjects, bool bTextures, bool bMaterials)
			-> std::vector<FObjectKey>
		{
			if (!bTextures && !bMaterials) return {};
			const std::unordered_set<DObject*> Replaced(OldObjects.begin(), OldObjects.end());
			std::vector<FObjectKey> Consumers;
			const auto Gather = [&](const DClass* Type) {
				for (auto* Object : GDObjectArray.GetObjectsOfClass(Type, EObjectQueryScope::LiveOnly))
					if (!Replaced.contains(Object)) Consumers.emplace_back(Object);
			};
			if (bTextures)
			{
				Gather(DVolumetricCloudComponent::StaticClass());
				Gather(DSkyLightComponent::StaticClass());
			}
			Gather(DMaterialInterface::StaticClass());
			if (bMaterials) Gather(DPrimitiveComponent::StaticClass());
			return Consumers;
		}

		auto RefreshExternalBindings(std::span<const FObjectKey> Consumers, bool bTextures) -> void
		{
			// Compilation and reload callbacks can invalidate a captured consumer.
			for (const auto& Key : Consumers)
			{
				auto* Object = Key.ResolveObjectPtr();
				if (auto* Material = Cast<DMaterialInterface>(Object))
				{
					if (bTextures) Material->RefreshReloadedAssetBindings();
					// Rewritten parent references require retained parameter rows to reread their values.
					else Material->GetParameterChanges().Broadcast();
				}
				else if (auto* Primitive = Cast<DPrimitiveComponent>(Object))
					Primitive->MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::MaterialBinding);
				else if (auto* Cloud = Cast<DVolumetricCloudComponent>(Object))
					Cloud->RefreshReloadedAssetBindings();
				else if (auto* SkyLight = Cast<DSkyLightComponent>(Object))
					SkyLight->RefreshReloadedAssetBindings();
			}
		}
	}

	namespace
	{
		auto DescribeFailure(Reason Code, const FPackageReloadDiagnostic& Diagnostic) -> std::string
		{
			if (Diagnostic.Details)
				if (auto Summary = Diagnostic.Details->GetSummary(); !Summary.empty()) return Summary;
			switch (Code)
			{
			case Reason::None: return {};
			case Reason::MissingOperation: return "Reload operation has no state.";
			case Reason::AlreadyActive: return "Another package reload is active.";
			case Reason::Cancelled: return "Package reload was cancelled.";
			case Reason::CookedRuntime: return "Authored package reload is unavailable in a cooked runtime.";
			case Reason::EmptyRequest: return "Package reload requires at least one package.";
			case Reason::InvalidPackage: return "Reload accepts only resident authored asset packages.";
			case Reason::PackageBudget: return "Package reload count exceeds the request budget.";
			case Reason::InvalidIdentity: return "Resident package identity is invalid.";
			case Reason::UnsavedPackage: return "A never-saved package has no disk baseline.";
			case Reason::FileInspection: return std::format("Could not inspect package file {}: {}", Diagnostic.File.generic_string(), Diagnostic.SystemError.message());
			case Reason::MissingFile: return "The saved package file is missing.";
			case Reason::InjectedQuiesceFailure: return "Injected selected-compilation quiesce failure.";
			case Reason::InjectedMainReadFailure: return "Injected main package read failure.";
			case Reason::InjectedBulkReadFailure: return "Injected bulk closure read failure.";
			case Reason::InjectedRuntimeFailure: return "Injected runtime product failure.";
			case Reason::InjectedReferenceFailure: return "Injected reference preparation failure.";
			case Reason::InjectedDiskRevalidationFailure: return "Injected disk revalidation failure.";
			case Reason::InjectedFinalValidationFailure: return "Injected final reload validation failure.";
			case Reason::ObserverException: return "A post-publication refresh threw; the replacement remains committed.";
			case Reason::Allocation: return "Allocation failed while preparing package reload.";
			case Reason::CallbackException: return "A package reload callback threw.";
			case Reason::TextureBudget: return "Texture runtime products exceed the reload memory budget.";
			case Reason::VolumeBudget: return "Volume runtime products exceed the reload memory budget.";
			case Reason::UnsupportedClass: return std::format("Asset class {} has no reload participant.", Diagnostic.ClassName);
			case Reason::FunctionPreparation: return std::format("Function preparation failed for {}.", Diagnostic.ObjectPath);
			case Reason::TexturePreparation: return std::format("Runtime product preparation failed for {}.", Diagnostic.ObjectPath);
			case Reason::MaterialPreparation: return std::format("Material preparation failed for {}.", Diagnostic.ObjectPath);
			default: return "Package reload failed.";
			}
		}
	}

	auto FormatPackageReloadDiagnostic(const FPackageReloadDiagnostic& Diagnostic) -> std::string
	{
		if (!Diagnostic.Message.empty()) return Diagnostic.Message;
		if (Diagnostic.Cause) return Diagnostic.Cause->ToString();
		return Diagnostic.Details ? Diagnostic.Details->GetSummary() : std::string{};
	}

	auto FMaterialPackageReloadDiagnosticDetails::GetSummary() const -> std::string
	{
		return Diagnostics.empty() ? std::string{} : Diagnostics.front().Message;
	}

	Testing::FScopedPackageReloadFault::FScopedPackageReloadFault(FPackageReloadFault InFault)
		: Fault(std::move(InFault)), Previous(GPackageReloadFault)
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		GPackageReloadFault = &Fault;
	}
	Testing::FScopedPackageReloadFault::~FScopedPackageReloadFault()
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		GPackageReloadFault = Previous;
	}

	struct FPackageReloadOperation::FState
	{
		FPackageReloadResult Result;
		std::unique_ptr<FObjectGraphReplacement> Replacement;
		std::atomic_bool bCancelRequested = false;
	};

	auto FPackageReloadResourceReceipt::GetState() const -> EPackageReloadReceiptState
	{
		std::lock_guard Lock(Mutex); return State;
	}
	auto FPackageReloadResourceReceipt::SetReady() -> bool
	{
		std::lock_guard Lock(Mutex);
		if (State != EPackageReloadReceiptState::Pending) return false;
		State = EPackageReloadReceiptState::Ready; return true;
	}
	auto FPackageReloadResourceReceipt::SetFailed(FPackageReloadDiagnostic InError) -> bool
	{
		std::lock_guard Lock(Mutex);
		if (State != EPackageReloadReceiptState::Pending || (InError.Message.empty() && !InError.Cause && !InError.Details)) return false;
		State = EPackageReloadReceiptState::Failed; Error = std::move(InError); return true;
	}
	auto FPackageReloadResourceReceipt::SetRetired() -> bool
	{
		std::lock_guard Lock(Mutex);
		if (State != EPackageReloadReceiptState::Ready) return false;
		State = EPackageReloadReceiptState::Retired; return true;
	}
	auto FPackageReloadResourceReceipt::GetFailure() const -> FPackageReloadDiagnostic
	{
		std::lock_guard Lock(Mutex); return Error;
	}

	FPackageReloadOperation::FPackageReloadOperation()
		: State(std::make_shared<FState>()) {}
	FPackageReloadOperation::~FPackageReloadOperation() = default;
	FPackageReloadOperation::FPackageReloadOperation(FPackageReloadOperation&&) noexcept = default;
	auto FPackageReloadOperation::operator=(FPackageReloadOperation&&) noexcept
		-> FPackageReloadOperation& = default;
	auto FPackageReloadOperation::Poll() -> FPackageReloadResult
	{
		if (!State) return MakeResult(Status::Failed, Failure::Busy, Stage::Retire, {}, Reason::MissingOperation);
		if (State->Result.Status == Status::Pending && State->Replacement
			&& State->Replacement->Retire())
		{
			State->Replacement.reset();
			State->Result.Status = Status::Succeeded;
			GPackageReloadActive = false;
		}
		return State->Result;
	}
	auto FPackageReloadOperation::Wait() -> FPackageReloadResult
	{
		// Retirement is deliberately non-blocking with respect to arbitrary
		// consumers; synchronous callers receive Pending and may poll next frame.
		return Poll();
	}
	auto FPackageReloadOperation::Cancel() -> void
	{
		if (State) State->bCancelRequested = true;
	}
	auto FPackageReloadOperation::GetResult() const -> FPackageReloadResult
	{
		return State ? State->Result
			: MakeResult(Status::Failed, Failure::Busy, Stage::Retire, {}, Reason::MissingOperation);
	}

	auto ReloadPackages(const FPackageReloadRequest& Request) -> FPackageReloadOperation
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto State = std::make_shared<FPackageReloadOperation::FState>();
		FPackageReloadOperation Operation(State);
		if (GPackageReloadActive)
		{
			State->Result = MakeResult(Status::Failed, Failure::Busy, Stage::Preflight, {},
				Reason::AlreadyActive);
			return Operation;
		}
		GPackageReloadActive = true;
		auto Finish = [&](FPackageReloadResult Result) {
			State->Result = std::move(Result);
			if (State->Result.Status != Status::Pending) GPackageReloadActive = false;
			return std::move(Operation);
		};
		auto Cancelled = [&] { return State->bCancelRequested || IsCancelled(Request); };
		if (Cancelled()) return Finish(MakeResult(Status::Cancelled, Failure::None,
			Stage::Preflight, {}, Reason::Cancelled));
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
			return Finish(MakeResult(Status::Failed, Failure::Unsupported, Stage::Preflight, {},
				Reason::CookedRuntime));
		if (Request.Packages.empty()) return Finish(MakeResult(Status::Failed,
			Failure::Unsupported, Stage::Preflight, {}, Reason::EmptyRequest));

		std::vector<DPackage*> Packages;
		Packages.reserve(Request.Packages.size());
		for (DPackage* Package : Request.Packages)
		{
			if (!IsValid(Package) || !Package->IsAssetPackage() || Package->IsGraphPrivate())
				return Finish(MakeResult(Status::Failed, Failure::Unsupported, Stage::Preflight, {},
					Reason::InvalidPackage));
			if (!std::ranges::contains(Packages, Package)) Packages.push_back(Package);
		}
		if (Injected(Testing::EPackageReloadFaultPoint::PreflightBudget)
			|| Packages.size() > Request.Budget.MaximumPackages)
			return Finish(MakeResult(Status::Failed, Failure::BudgetExceeded, Stage::Preflight, {},
				Reason::PackageBudget, {.Actual = Packages.size(), .Maximum = Request.Budget.MaximumPackages}));

		std::vector<FPackagePath> Paths;
		std::vector<std::filesystem::path> Files;
		std::vector<DObject*> OldObjects;
		bool bTextures = false, bMaterials = false;
		for (DPackage* Package : Packages)
		{
			FPackagePath Path;
			if (const auto Validation = FPackagePath::TryCreateWithDiagnostic(Package->GetPackagePath(), Path); !Validation)
				return Finish(MakeResult(Status::Failed, Failure::Unsupported, Stage::Preflight, {},
					Reason::InvalidIdentity, {.Message = ToString(Validation.error())}));
			if (Package->IsNewlyCreated())
				return Finish(MakeResult(Status::Failed, Failure::Unsaved, Stage::Preflight, Path,
					Reason::UnsavedPackage));
			const auto Resolved = FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
			if (!Resolved)
				return Finish(MakeResult(Status::Failed, Failure::IoError, Stage::Preflight, Path,
					Reason::InvalidIdentity, {.Message = ToString(FObjectPathError{
						.Code = EObjectPathError::MountLookupFailed, .Part = EObjectPathPart::Package,
						.Subject = Path.ToString(), .MountError = Resolved.error().Code})}));
			const std::filesystem::path File(Resolved->PhysicalPath.generic_string() + ".dasset");
			std::error_code FileError;
			const bool bExists = std::filesystem::exists(File, FileError);
			if (FileError || !bExists)
				return Finish(MakeResult(Status::Failed, Failure::IoError, Stage::Preflight, Path,
					FileError ? Reason::FileInspection : Reason::MissingFile, {.File = File, .SystemError = FileError}));
			std::vector<DObject*> Objects;
			GatherHierarchy(Package, EObjectQueryScope::LiveOnly, Objects);
			for (DObject* Object : Objects)
			{
				if (Object->GetOuter() == Package && !IsSupportedTopLevel(*Object))
					return Finish(MakeResult(Status::Failed, Failure::Unsupported, Stage::Preflight, Path,
						Reason::UnsupportedClass, {.ObjectPath = Object->GetObjectPath(), .ClassName = Object->GetClass()->GetQualifiedName().ToString()}));
				bTextures |= Object->IsA(DTexture::StaticClass());
				bMaterials |= Object->IsA(DMaterialInterface::StaticClass());
			}
			OldObjects.insert(OldObjects.end(), Objects.begin(), Objects.end());
			Paths.push_back(Path); Files.push_back(File);
		}
		const auto ExternalRenderConsumers = CaptureExternalRenderConsumers(OldObjects, bTextures, bMaterials);

		if (Injected(Testing::EPackageReloadFaultPoint::QuiesceSelected))
			return Finish(MakeResult(Status::Failed, Failure::Busy, Stage::Quiesce, {},
				Reason::InjectedQuiesceFailure));
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(OldObjects);
		FAssetCompilingManager::Get().FinishCompilationForObjects(OldObjects);
		if (Cancelled()) return Finish(MakeResult(Status::Cancelled, Failure::None,
			Stage::Quiesce, {}, Reason::Cancelled));

		try
		{
			std::vector<AssetPrivate::FPackageGraphSource> Sources(Paths.size());
			uint64 RemainingBytes = Request.Budget.MaximumRetainedCpuBytes;
			for (size_t Index = 0; Index < Paths.size(); ++Index)
			{
				if (Injected(Testing::EPackageReloadFaultPoint::ReadMain, Index))
					return Finish(MakeResult(Status::Failed, Failure::IoError,
						Stage::ReadAndPrepare, Paths[Index], Reason::InjectedMainReadFailure));
				auto Read = FPreparedPackageResource::Read(Paths[Index], Files[Index], RemainingBytes, Cancelled);
				if (Read) { Sources[Index].Storage = std::move(*Read); }
				if (!Read)
				{
					const bool bCancelled = Read.error().Code == EPreparedPackageResourceError::Cancelled;
					const Failure Code = Read.error().Code == EPreparedPackageResourceError::BudgetExceeded
						? Failure::BudgetExceeded : Read.error().Code == EPreparedPackageResourceError::InvalidClosure
						? Failure::InvalidClosure : Read.error().Code == EPreparedPackageResourceError::Stale
						? Failure::Stale : Failure::IoError;
					return Finish(MakeResult(bCancelled ? Status::Cancelled : Status::Failed,
						bCancelled ? Failure::None : Code, Stage::ReadAndPrepare, Paths[Index], Reason::ResourceRead, {.Message = FormatPreparedPackageResourceError(Read.error())}));
				}
				Sources[Index].PackagePath = Paths[Index];
				RemainingBytes -= Sources[Index].Storage.GetRetainedBytes();
				if (Injected(Testing::EPackageReloadFaultPoint::ReadBulk, Index))
					return Finish(MakeResult(Status::Failed, Failure::IoError,
						Stage::ReadAndPrepare, Paths[Index], Reason::InjectedBulkReadFailure));
			}

			FPackageLoadTransaction DependencyScope;
			std::vector<AssetPrivate::FPreparedPackageGraph> Graphs;
			AssetPrivate::FPackageGraphPrepareOptions Options;
			Options.AdmittedClasses = MakeAdmittedClasses();
			Options.MaximumPackages = Request.Budget.MaximumPackages;
			Options.MaximumObjects = Request.Budget.MaximumObjects;
			Options.MaximumRetainedBytes = Request.Budget.MaximumRetainedCpuBytes;
			Options.DependencyLoadScope = &DependencyScope;
			Options.IsCancelled = Cancelled;
			Options.ShouldFail = [&](uint64 Package, AssetPrivate::ELinkerLoadPhase Phase, uint64 Object) {
				using L = AssetPrivate::ELinkerLoadPhase;
				Testing::EPackageReloadFaultPoint Point = Testing::EPackageReloadFaultPoint::ApplyValues;
				switch (Phase)
				{
				case L::CreateSkeleton: Point = Testing::EPackageReloadFaultPoint::CreateSkeleton; break;
				case L::ResolveDependency: Point = Testing::EPackageReloadFaultPoint::ResolveDependency; break;
				case L::ApplyValues: Point = Testing::EPackageReloadFaultPoint::ApplyValues; break;
				case L::RestoreLedger: Point = Testing::EPackageReloadFaultPoint::RestoreLedger; break;
				case L::PostLoad: Point = Testing::EPackageReloadFaultPoint::PreparePostLoad; break;
				case L::Publish: Point = Testing::EPackageReloadFaultPoint::BeforeCommit; break;
				}
				return Injected(Point, Package, Object);
			};
			const auto Prepared = AssetPrivate::PreparePackageGraphs(Sources, Options, Graphs);
			if (!Prepared)
			{
				Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				(void)DependencyScope.Unload(Ignore);
				const bool bCancelled = Prepared.Status == AssetPrivate::EPackageGraphPrepareStatus::Cancelled;
				return Finish(MakeResult(bCancelled ? Status::Cancelled : Status::Failed,
					bCancelled ? Failure::None : MapGraphFailure(Prepared.Status),
					Stage::ReadAndPrepare, Prepared.PackagePath, Reason::GraphPreparation, {.Actual = Prepared.Actual, .Maximum = Prepared.Maximum,
						.Message = Prepared.Cause ? std::string{} : FormatPackageGraphPrepareError(Prepared), .Cause = Prepared.Cause}));
			}

			uint64 ClosureBytes = 0;
			for (const auto& Source : Sources) ClosureBytes += Source.Storage.GetRetainedBytes();
			FPackageReloadResult RuntimeResult;
			if (Injected(Testing::EPackageReloadFaultPoint::PreparePostLoad)
				|| Injected(Testing::EPackageReloadFaultPoint::PrepareRuntimeProduct)
				|| !PrepareRuntimeProducts(Graphs, Request.Budget, ClosureBytes, RuntimeResult))
			{
				Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				(void)DependencyScope.Unload(Ignore);
				if (RuntimeResult.Status == Status::Pending)
					RuntimeResult = MakeResult(Status::Failed, Failure::ResourcePreparationFailed,
						Stage::PrepareRuntimeProducts, {}, Reason::InjectedRuntimeFailure);
				return Finish(std::move(RuntimeResult));
			}

			std::vector<FObjectReplacementPackagePair> Pairs;
			for (size_t Index = 0; Index < Packages.size(); ++Index)
				Pairs.push_back({Packages[Index], Graphs[Index].GetPackage()});
			auto Participants = Request.Participants;
			Participants.push_back(MakeMaterialReferenceReplacementParticipant());
			if (Injected(Testing::EPackageReloadFaultPoint::PrepareReferences)
				|| Injected(Testing::EPackageReloadFaultPoint::PrepareNativeParticipant)
				|| Injected(Testing::EPackageReloadFaultPoint::PrepareHistory)
				|| Injected(Testing::EPackageReloadFaultPoint::ReserveRenderPublish))
			{
				Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				(void)DependencyScope.Unload(Ignore);
				return Finish(MakeResult(Status::Failed, Failure::ParticipantRejected,
					Stage::PrepareReferences, {}, Reason::InjectedReferenceFailure));
			}
			auto Replacement = std::make_unique<FObjectGraphReplacement>();
			const FObjectReplacementBudget ReplacementBudget{
				Request.Budget.MaximumPackages, Request.Budget.MaximumObjects,
				Request.Budget.MaximumReferenceSlots};
			auto ReplaceResult = Replacement->Prepare(Pairs, Participants, ReplacementBudget);
			if (!ReplaceResult)
			{
				Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				(void)DependencyScope.Unload(Ignore);
				return Finish(MakeResult(Status::Failed, MapReplacementFailure(ReplaceResult.error().Code),
					Stage::PrepareReferences, {}, Reason::Replacement, {.Message = ToString(ReplaceResult.error())}));
			}
			for (size_t SourceIndex = 0; SourceIndex < Sources.size(); ++SourceIndex)
			{
				const auto& Source = Sources[SourceIndex];
				if (Injected(Testing::EPackageReloadFaultPoint::RevalidateDisk, SourceIndex))
				{
					Replacement->Abort(); Graphs.clear();
					std::vector<TWeakObjectPtr<DPackage>> Ignore;
					for (DPackage* Package : Packages) Ignore.emplace_back(Package);
					(void)DependencyScope.Unload(Ignore);
					return Finish(MakeResult(Status::Failed, Failure::Stale,
						Stage::Revalidate, Paths[SourceIndex], Reason::InjectedDiskRevalidationFailure));
				}
				if (auto Revalidate = Source.Storage.Revalidate(Cancelled); !Revalidate)
				{
					Replacement->Abort(); Graphs.clear();
					std::vector<TWeakObjectPtr<DPackage>> Ignore;
					for (DPackage* Package : Packages) Ignore.emplace_back(Package);
					(void)DependencyScope.Unload(Ignore);
					const bool bCancelled = Revalidate.error().Code == EPreparedPackageResourceError::Cancelled;
					return Finish(MakeResult(bCancelled ? Status::Cancelled : Status::Failed,
						bCancelled ? Failure::None : Failure::Stale, Stage::Revalidate, {}, Reason::ResourceRevalidation, {.Message = FormatPreparedPackageResourceError(Revalidate.error())}));
				}
			}
			if (Injected(Testing::EPackageReloadFaultPoint::RevalidateReferencers)
				|| Injected(Testing::EPackageReloadFaultPoint::BeforeCommit))
			{
				Replacement->Abort(); Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				(void)DependencyScope.Unload(Ignore);
				return Finish(MakeResult(Status::Failed, Failure::Stale,
					Stage::Revalidate, {}, Reason::InjectedFinalValidationFailure));
			}
			ReplaceResult = Replacement->TryCommit();
			if (!ReplaceResult)
			{
				Replacement->Abort(); Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				(void)DependencyScope.Unload(Ignore);
				return Finish(MakeResult(Status::Failed, MapReplacementFailure(ReplaceResult.error().Code),
					Stage::Commit, {}, Reason::Replacement, {.Message = ToString(ReplaceResult.error())}));
			}

			State->Result = {.Status = Status::Pending};
			State->Replacement = std::move(Replacement);
			if (Request.OnPublished)
			{
				try { Request.OnPublished(); }
				catch (...)
				{
					State->Result.Diagnostics.push_back({.Stage = Stage::Publish,
						.Message = DescribeFailure(Reason::ObserverException, {})});
				}
			}
			try
			{
				Graphs.clear();
				std::vector<TWeakObjectPtr<DPackage>> Ignore;
				Ignore.reserve(Packages.size());
				for (DPackage* Package : Packages) Ignore.emplace_back(Package);
				const auto ReleaseResult = DependencyScope.Unload(Ignore);
				if (!ReleaseResult)
				{
					// Publication is already committed. Dependency retention is safe and
					// cannot be represented as an ordinary rollback failure.
					State->Result.Diagnostics.push_back({.Stage = Stage::Retire,
						.Cause = ReleaseResult.error()});
				}
				RefreshExternalBindings(ExternalRenderConsumers, bTextures);
#if DURIN_WITH_EDITORONLY_DATA
				RefreshMaterialGraphObservers();
#endif
				for (const auto& Path : Paths)
				{
					if (auto* Package = FindResidentPackage(Path))
					{
						for (DObject* Object : Package->GetTopLevelAssets())
						{
							if (auto* Function = Cast<DMaterialFunctionInterface>(Object)) NotifyMaterialFunctionChanged(*Function);
							else if (auto* Collection = Cast<DMaterialParameterCollection>(Object)) NotifyMaterialParameterCollectionChanged(*Collection);
						}
					}
				}
			}
			catch (...)
			{
				// Commit cannot be rolled back. Keep the operation successful/pending
				// and retain dependencies if a best-effort observer refresh throws.
				State->Result.Diagnostics.push_back({.Stage = Stage::Publish,
					.Message = DescribeFailure(Reason::ObserverException, {})});
			}
			return Operation;
		}
		catch (const std::bad_alloc&)
		{
			return Finish(MakeResult(Status::Failed, Failure::BudgetExceeded,
				Stage::ReadAndPrepare, {}, Reason::Allocation));
		}
		catch (...)
		{
			return Finish(MakeResult(Status::Failed, Failure::InvalidClosure,
				Stage::ReadAndPrepare, {}, Reason::CallbackException));
		}
	}
}

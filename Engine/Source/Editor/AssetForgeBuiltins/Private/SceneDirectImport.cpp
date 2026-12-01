#include "Misc/FeedbackContext.h"
#include "DObject/StrongObjectPtr.h"
#include "Asset/Testing/PackageSaveTesting.h"
#include "Physics/BodySetup.h"
#include "Physics/PhysicsMeshCompilation.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "StaticMesh/StaticMeshImportSettings.h"
#include "AssetForge/Builtins/AssetImport.h"
#include "AssetTools/AssetImportAdapter.h"
#include "AssetImportTask.h"
#include "Import/AsyncAssetImportResult.h"
#include "AssetForge/Builtins/SceneImportOptions.h"
#include "DObject/WeakObjectPtr.h"
#include "AssetForge/Builtins/SceneImportData.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "Hash/XxHash.h"
#include "Threading/Task.h"
#include <coroutine>

#include "Asset/Asset.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/AssetImportData.h"
#include "Asset/PackageSerialization.h"
#include "Asset/SourceHint.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialInstance.h"
#include "Misc/MountPaths.h"
#include "Misc/Paths.h"
#include "SceneImportInternal.h"
#include "Import/AssetDestinationValidation.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMeshImportAdapter.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"

namespace Durin::AssetForge::Builtins
{
namespace
{
auto ResolveImportedMaterialSlot(const DStaticMesh &Mesh, uint32 SourceMaterialIndex, uint32 &OutSlotIndex,
                                 std::string &OutError) -> bool
{
	const auto Slots = Mesh.GetMaterialSlots();
	const auto Slot =
	    std::ranges::find(Slots, SourceMaterialIndex, &FMeshMaterialSlotDefinition::SourceMaterialIndex);
	if (Slot == Slots.end())
	{
		OutError = std::format("Static mesh has no slot for source material {}.", SourceMaterialIndex);
		return false;
	}
	if (std::find_if(std::next(Slot), Slots.end(), [&](const auto &Other)
	                 { return Other.SourceMaterialIndex == SourceMaterialIndex; }) != Slots.end())
	{
		OutError =
		    std::format("Static mesh has ambiguous slots for source material {}.", SourceMaterialIndex);
		return false;
	}
	OutSlotIndex = static_cast<uint32>(std::distance(Slots.begin(), Slot));
	OutError.clear();
	return true;
}

struct FPreparedSceneOutput
{
	const FSceneOutputData *Descriptor = nullptr;
	FPackagePath AssetPath;
	FStaticMeshSource StaticMeshSource;
	std::vector<FMeshMaterialSlotDefinition> StaticMeshMaterialSlots;
	std::unique_ptr<FStaticMeshRenderData> StaticMesh;
	FSceneTextureBuildProduct Texture;
	DObject *Candidate = nullptr;
	DPackage *Package = nullptr;
	TStrongObjectPtr<DObject> CandidatePin;
};

auto AddError(FAssetImportResult &Result, EImportDiagnosticCategory Category, std::string Phase,
              std::string Message, std::string OutputIdentity = {}) -> FAssetImportResult
{
	if (!OutputIdentity.empty())
		if (auto Output = std::ranges::find(Result.Outputs, OutputIdentity, &FImportOutputSummary::StableIdentity);
			Output != Result.Outputs.end()) Output->State = EImportOutputState::Failed;
	Result.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Error,
	                              .Category = Category,
	                              .Phase = std::move(Phase),
	                              .OutputIdentity = std::move(OutputIdentity),
	                              .Message = Message});
	Result.Message = std::move(Message);
	return std::move(Result);
}

auto MakeStableOutputOrder(const FAssetImportPlan &Data, std::vector<size_t> &OutOrder, std::string &OutError)
    -> bool
{
	std::unordered_map<std::string, size_t> Indices;
	for (size_t Index = 0; Index < Data.Outputs.size(); ++Index)
		if (!Indices.emplace(Data.Outputs[Index].StableIdentity, Index).second)
		{
			OutError = "Scene output identities are not unique.";
			return false;
		}
	std::vector<std::vector<size_t>> Dependents(Data.Outputs.size());
	std::vector<size_t> RemainingDependencies(Data.Outputs.size(), 0);
	for (size_t Index = 0; Index < Data.Outputs.size(); ++Index)
	{
		const FSceneOutputData &Output = Data.Outputs[Index];
		std::vector<std::string> Dependencies = Output.Dependencies;
		std::ranges::sort(Dependencies);
		Dependencies.erase(std::unique(Dependencies.begin(), Dependencies.end()), Dependencies.end());
		for (const std::string &Identity : Dependencies)
		{
			const auto Found = Indices.find(Identity);
			if (Found == Indices.end())
			{
				OutError = std::format("Scene output '{}' depends on missing output '{}'.",
				                       Output.StableIdentity, Identity);
				return false;
			}
			++RemainingDependencies[Index];
			Dependents[Found->second].push_back(Index);
		}
	}
	OutOrder.clear();
	OutOrder.reserve(Data.Outputs.size());
	while (OutOrder.size() != Data.Outputs.size())
	{
		const auto Ready = std::ranges::find(RemainingDependencies, 0u);
		if (Ready == RemainingDependencies.end())
		{
			OutError = "Scene output dependencies contain a cycle.";
			return false;
		}
		const size_t Index = static_cast<size_t>(Ready - RemainingDependencies.begin());
		RemainingDependencies[Index] = std::numeric_limits<size_t>::max();
		OutOrder.push_back(Index);
		for (const size_t Dependent : Dependents[Index])
			--RemainingDependencies[Dependent];
	}
	OutError.clear();
	return true;
}

auto Abandon(std::vector<FPreparedSceneOutput> &Outputs) -> void
{
	std::vector<DObject *> Objects;
	for (const auto &Output : Outputs)
		if (Output.Candidate && Output.Package->IsGraphPrivate())
			Objects.push_back(Output.Candidate);
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(Objects);
	for (auto* Object : Objects)
		if (auto* Mesh = Cast<DStaticMesh>(Object))
		{
			AssetPrivate::CancelPhysicsMeshCompilationForOwner(*Mesh);
			if (auto* Body = Mesh->GetBodySetup()) Body->AbortPhysicsMeshAsyncCreation();
		}
	FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
	for (auto* Object : Objects)
		if (auto* Mesh = Cast<DStaticMesh>(Object))
		{
			AssetPrivate::FinishPhysicsMeshCompilationForOwner(*Mesh);
			if (auto* Body = Mesh->GetBodySetup()) Body->FinishPhysicsMeshes();
		}
	for (FPreparedSceneOutput &Output : Outputs)
	{
		if (Output.Package && IsValid(Output.Package) && Output.Package->IsGraphPrivate())
			MarkObjectHierarchyAsGarbage(Output.Package);
		Output.Candidate = nullptr;
		Output.Package = nullptr;
	}
}

template <typename T>
auto ConstructSceneCandidate(const FTopLevelAssetPath &AssetPath, T *&OutAsset, std::string &OutError) -> bool
{
	OutAsset = nullptr;
	DPackage *Package = CreatePreparedPackage(AssetPath.GetPackagePath());
	if (!Package)
	{
		OutError = "The scene candidate package could not be created.";
		return false;
	}
	const TStrongObjectPtr<DPackage> CreationOwner(Package);
	FStaticConstructObjectParameters Parameters{T::StaticClass(), Package, FName(AssetPath.GetAssetName()),
	                                            sizeof(T), (Durin::EObjectFlags::Public | Durin::EObjectFlags::Standalone | Durin::EObjectFlags::Transactional)};
	DObject *Object = StaticConstructObject(Parameters);
	DObjectForceRegistration(Object);
	OutAsset = Cast<T>(Object);
	if (!OutAsset || Package->FindTopLevelAsset(OutAsset->GetFName()) != OutAsset)
	{
		MarkObjectHierarchyAsGarbage(Package);
		RequestGarbageCollection();
		OutAsset = nullptr;
		OutError = "The scene candidate could not be registered as a top-level asset.";
		return false;
	}
	Package->MarkDirty();
	Package->MarkAsNewlyCreated();
	return true;
}

// Scene candidates stay private until the complete peer set is
// dependency-bound, validated, and ready for per-package publication.
auto CreateCandidate(FPreparedSceneOutput &Output, std::string &OutError) -> bool
{
	bool bCreated = false;
	FTopLevelAssetPath AssetPath;
	if (!FTopLevelAssetPath::TryCreate(Output.AssetPath, Output.AssetPath.GetPackageName(), AssetPath))
	{
		OutError = "The scene output top-level asset path is invalid.";
		return false;
	}
	const ESceneOutputKind Kind = Output.Descriptor->Kind;
	if (Kind == ESceneOutputKind::StaticMesh)
	{
		DStaticMesh *Value = nullptr;
		bCreated = ConstructSceneCandidate(AssetPath, Value, OutError);
		Output.Candidate = Value;
	}
	else if (Kind == ESceneOutputKind::Material)
	{
		DMaterial *Value = nullptr;
		bCreated = ConstructSceneCandidate(AssetPath, Value, OutError);
		Output.Candidate = Value;
	}
	else if (Kind == ESceneOutputKind::MaterialInstance)
	{
		DMaterialInstanceConstant *Value = nullptr;
		bCreated = ConstructSceneCandidate(AssetPath, Value, OutError);
		Output.Candidate = Value;
	}
	else if (Kind == ESceneOutputKind::Texture2D)
	{
		DTexture2D *Value = nullptr;
		bCreated = ConstructSceneCandidate(AssetPath, Value, OutError);
		Output.Candidate = Value;
	}
	if (!bCreated || !Output.Candidate)
	{
		if (OutError.empty())
			OutError = "Scene candidate could not be created.";
		return false;
	}
	Output.CandidatePin = TStrongObjectPtr<DObject>(Output.Candidate);
	Output.Package = Output.Candidate->GetPackage();
	return Output.Package != nullptr;
}

auto ValidateCandidate(const FPreparedSceneOutput &Output, std::string &OutError) -> bool
{
	if (const auto *Mesh = Cast<DStaticMesh>(Output.Candidate))
		return Mesh->GetRenderData() != nullptr;
	if (const auto *Texture = Cast<DTexture2D>(Output.Candidate))
		return Texture->GetPlatformData() != nullptr && Texture->HasPlatformData();
	return Cast<DMaterialInterface>(Output.Candidate) != nullptr;
}
} // namespace

namespace
{
struct FSceneRoutine
{
	struct promise_type
	{
		FAssetImportResult Result;
		auto get_return_object()
		{
			return FSceneRoutine{std::coroutine_handle<promise_type>::from_promise(*this)};
		}
		auto initial_suspend() noexcept
		{
			return std::suspend_always{};
		}
		auto final_suspend() noexcept
		{
			return std::suspend_always{};
		}
		auto return_value(FAssetImportResult Value) -> void
		{
			Result = std::move(Value);
		}
		auto unhandled_exception() -> void
		{
			try
			{
				throw;
			}
			catch (const std::exception &Error)
			{
				Result.Message = Error.what();
			}
			catch (...)
			{
				Result.Message = "Scene import task failed.";
			}
		}
	};
	std::coroutine_handle<promise_type> Handle;
	FSceneRoutine() = default;
	explicit FSceneRoutine(std::coroutine_handle<promise_type> In) : Handle(In)
	{
	}
	FSceneRoutine(FSceneRoutine &&Other) noexcept : Handle(std::exchange(Other.Handle, {}))
	{
	}
	~FSceneRoutine()
	{
		if (Handle)
			Handle.destroy();
	}
};
auto MaterialWorkPending(std::span<DObject *const> Objects) -> bool
{
	return std::ranges::any_of(Objects,
	                           [](DObject *Object)
	                           {
		                           const auto *Material = Cast<DMaterialInterface>(Object);
		                           if (!Material)
			                           return false;
		                           return HasPendingMaterialCompilation(*Material);
	                           });
}
} // namespace

struct FPreparedSceneImport
{
	std::string SourceFile;
	std::string RootFilename;
	FPackagePath DestinationDirectory;
	FStaticMeshImportSettings Settings;
	FAssetImportOptions ImportOptions;
	std::shared_ptr<const FSourceSnapshot> Snapshot;
	FAssetImportPlan Data;
	std::vector<FImportOutputSummary> BaseOutputs;
	std::vector<FImportDiagnostic> SourceDiagnostics;

	FPreparedSceneImport(std::string Source, FPackagePath Destination, FStaticMeshImportSettings MeshSettings,
		FAssetImportOptions Options)
		: SourceFile(std::move(Source)), DestinationDirectory(std::move(Destination)),
		  Settings(std::move(MeshSettings)), ImportOptions(std::move(Options)) {}
	auto PrepareSource(FAssetImportResult& Result, const std::function<bool()>& IsCancellationRequested) -> void;
	auto PlanOutputs(const FSceneMaterialImportOptions& MaterialOptions) -> FAssetImportPreview;
	auto ResolveOutputs(FAssetImportResult& Result, std::vector<FSceneMaterialPreview>& Materials,
		const FSceneMaterialImportOptions& MaterialOptions) -> bool;
	auto Rebase(const FPackagePath &Destination) -> bool
	{
		const auto Prefix = DestinationDirectory.ToString();
		auto Rebased = BaseOutputs;
		for (auto &Output : Rebased)
		{
			FPackagePath NewPath;
			if (!FPackagePath::TryCreate(
			        Destination.ToString() + Output.AssetPath.ToString().substr(Prefix.size()), NewPath))
				return false;
			Output.AssetPath = std::move(NewPath);
		}
		BaseOutputs = std::move(Rebased);
		DestinationDirectory = Destination;
		return true;
	}
};

struct FSceneImportState final : IAsyncAssetImportResult, FPreparedSceneImport
{
	using FPreparedSceneImport::FPreparedSceneImport;
	explicit FSceneImportState(const FPreparedSceneImport& PreparedSource) : FPreparedSceneImport(PreparedSource) {}
	std::shared_ptr<FSceneImportStatus> Status = std::make_shared<FSceneImportStatus>();
	FAssetImportProgress& Progress = Status->Progress;
	FAssetImportResult& Result = Status->Result;
	const std::function<bool()> IsCancellationRequested = [this] { return Status->IsCanceled(); };
	std::vector<TStrongObjectPtr<DObject>> OutputOwners;
	FPackagePath TaskDestination;
	std::string DestinationName;
	FSceneMaterialImportOptions MaterialOptions;
	std::optional<FAssetPackageSaveArgs> SaveArgs;
	Testing::FPackageSaveFault SaveFault;
	std::vector<FPreparedSceneOutput> Prepared;
	std::function<bool()> ReadyToResume;
	std::optional<FSceneRoutine> Routine;
	bool bCleaning = false;
	std::atomic<size_t> BuiltCount = 0;

	static auto Accept(const DAssetImportTask& Inputs) -> std::shared_ptr<FSceneImportState>;
	auto Advance() -> bool override;
	auto TakeImportedObjects() -> std::vector<TStrongObjectPtr<DObject>> override
	{
		check(Progress.Phase == EAssetImportPhase::Completed);
		return std::move(OutputOwners);
	}
	auto Cancel() -> void override { Status->Cancel(); }
	auto WaitUntil(std::function<bool()> Ready) -> std::suspend_always
	{
		ReadyToResume = std::move(Ready);
		return {};
	}

	auto WaitForTask(Tasks::FTask Task) -> std::suspend_always
	{
		return WaitUntil([Task = std::move(Task)] { return Task.IsCompleted(); });
	}

	auto Work(auto Body)
	{
		struct FPreparationWait : std::suspend_always
		{
			Tasks::TTask<std::exception_ptr> Task;
			auto await_resume() const -> void
			{
				if (auto Error = Task.GetResult()) std::rethrow_exception(Error);
			}
		};

		// Keep worker exceptions inside the task and report them through the import coroutine.
		auto Task = Tasks::LaunchTask("Scene.ImportPreparation", [Body = std::move(Body)]() -> std::exception_ptr {
			try { Body(); }
			catch (...) { return std::current_exception(); }
			return {};
		});
		return FPreparationWait{WaitForTask(Task), std::move(Task)};
	}

	auto Compilation(const std::vector<DObject *> &Objects) -> std::suspend_always
	{
		for (auto *Object : Objects)
			if (auto *Material = Cast<DMaterialInterface>(Object);
			    Material && Material->GetMaterialCompileStatus().HasScheduledEdits())
				RequestMaterialRecompile(*Material);
		return WaitUntil(
		    [this, Objects]
		    {
			    Progress.Total = Objects.size();
			    Progress.Completed =
			        std::ranges::count_if(Objects,
			                              [](DObject *Object)
			                              {
				                              const auto *Material = Cast<DMaterialInterface>(Object);
				                              return !Material || !HasPendingMaterialCompilation(*Material);
			                              });
			    return Progress.Completed == Progress.Total;
		    });
	}
	auto Tick() -> void;
	auto Run() -> FSceneRoutine;
	auto BuildProducts(FAssetImportResult &Result) -> void;
};

auto FPreparedSceneImport::ResolveOutputs(FAssetImportResult& Result,
	std::vector<FSceneMaterialPreview>& Materials, const FSceneMaterialImportOptions& MaterialOptions) -> bool
{
	const auto Directory = InspectContentDirectory(DestinationDirectory.ToString());
	if (!Directory) { Result.Message = FormatContentDirectoryValidation(Directory); return false; }
	if (!ConfigureSceneMaterials(Data, Result.Outputs, DestinationDirectory,
		MaterialOptions, Materials, Result.Message))
	{
		for (const auto& Row : Materials)
			if (!Row.bCompatible)
			{
				if (auto Summary = std::ranges::find(Result.Outputs, Row.StableIdentity, &FImportOutputSummary::StableIdentity);
					Summary != Result.Outputs.end()) Summary->Disposition = EImportOutputDisposition::Conflict;
				Result.Diagnostics.push_back({.Category = EImportDiagnosticCategory::InvalidPlan,
					.Phase = "asset-preflight", .OutputIdentity = Row.StableIdentity, .Message = Row.Message});
			}
		return false;
	}
	if (!ImportOptions.bIncludeUnusedResources)
	{
		std::unordered_set<std::string> RequiredTextures;
		for (const auto& Output : Data.Outputs)
			if (IsSceneMaterial(Output.Kind))
				for (const auto& Identity : Output.Dependencies) RequiredTextures.insert(Identity);
		std::unordered_set<std::string> Omitted;
		std::erase_if(Data.Outputs, [&](const auto& Output) {
			const bool bOmit = Output.Kind == ESceneOutputKind::Texture2D && !RequiredTextures.contains(Output.StableIdentity);
			if (bOmit) Omitted.insert(Output.StableIdentity);
			return bOmit;
		});
		std::erase_if(Result.Outputs, [&](const auto& Output) { return Omitted.contains(Output.StableIdentity); });
	}
	if (Result.Outputs.empty()) { Result.Message = "No asset outputs are selected."; return false; }
	bool bValid = true;
	std::unordered_set<std::string> Destinations;
	for (auto& Summary : Result.Outputs)
	{
		auto Descriptor = std::ranges::find(Data.Outputs, Summary.StableIdentity, &FSceneOutputData::StableIdentity);
		std::string Error;
		if (Descriptor->bExistingMaterialMapping)
		{
			auto* Material = Descriptor->PreservedMaterial.Get();
			Summary.Disposition = EImportOutputDisposition::Preserve;
			Descriptor->PreviousRevision = Material->GetMaterialContentRevision();
			Descriptor->MappedName = Material->GetFName().ToString();
			continue;
		}
		const auto Destination = InspectAssetDestination(Summary.AssetPath.ToString());
		if (!Destination) Error = FormatAssetDestinationValidation(Destination);
		if (!Destinations.insert(Summary.AssetPath.ToString()).second) Error = "Two outputs resolve to the same destination.";
		if (!Error.empty())
		{
			if (auto Row = std::ranges::find(Materials, Summary.StableIdentity, &FSceneMaterialPreview::StableIdentity);
				Row != Materials.end())
			{
				Row->bCompatible = false;
				Row->Message = Error;
			}
			bValid = false;
			Summary.Disposition = EImportOutputDisposition::Conflict;
			Result.Diagnostics.push_back({.Category = EImportDiagnosticCategory::Collision, .Phase = "asset-preflight",
				.SourceIdentity = "root", .OutputIdentity = Summary.StableIdentity, .Message = Error});
			if (Result.Message.empty()) Result.Message = Error;
		}
	}
	return bValid;
}

auto FPreparedSceneImport::PrepareSource(FAssetImportResult &Result, const std::function<bool()>& IsCancellationRequested) -> void
{
	Private::FScopedSceneImportCancellation CancellationScope(IsCancellationRequested);
	RootFilename = std::filesystem::absolute(SourceFile).lexically_normal().generic_string();
	FSourceSnapshotBuilder SnapshotBuilder(IsCancellationRequested);
	if (!SnapshotBuilder.CaptureRootFilename(RootFilename, Result.Diagnostics) ||
	    !SnapshotBuilder.DiscoverSourceDependencies(
	        [](std::span<const FSourceSnapshotEntry> Sources, FDependencyRequestSink &Sink,
	           std::vector<FImportDiagnostic> &Diagnostics)
	        { return DiscoverSceneImportDependencies(Sources, Sink, Diagnostics); },
	        Result.Diagnostics))
	{
		Result = AddError(Result, EImportDiagnosticCategory::InvalidSource, "scene-capture",
		                  "Scene source closure could not be captured.");
		return;
	}
	Snapshot = SnapshotBuilder.Freeze(Result.Diagnostics);
	if (!Snapshot)
	{
		Result = AddError(Result, EImportDiagnosticCategory::InvalidSource, "scene-capture",
		                  "Scene source closure could not be finalized.");
		return;
	}
	if (IsCancellationRequested())
	{
		Result = AddError(Result, EImportDiagnosticCategory::Canceled, "scene-translation",
		                  "Scene import was canceled before translation.");
		return;
	}

	if (!BuildScenePlan(*Snapshot, DestinationDirectory, Settings, Data, Result.Outputs, Result.Diagnostics,
	                    Result.Message, ImportOptions))
	{
		if (Result.Message.empty() && !Result.Diagnostics.empty() && !Result.Diagnostics.back().Message.empty())
			Result.Message = Result.Diagnostics.back().Message;
		return;
	}
}

auto FSceneImportState::BuildProducts(FAssetImportResult &Result) -> void
{
	Private::FScopedSceneImportCancellation CancellationScope(IsCancellationRequested);
	std::vector<size_t> OutputOrder;
	if (!MakeStableOutputOrder(Data, OutputOrder, Result.Message))
	{
		Result = AddError(Result, EImportDiagnosticCategory::DependencyCycle, "scene-order", Result.Message);
		return;
	}
	Prepared.reserve(Data.Outputs.size());
	const FSourceSnapshotEntry *Root = Snapshot->FindSource("root");
	if (!Root)
	{
		Result = AddError(Result, EImportDiagnosticCategory::InvalidSource, "scene-build",
		                  "Scene root source is unavailable.");
		return;
	}
	for (const size_t Index : OutputOrder)
	{
		if (IsCancellationRequested())
		{
			Result = AddError(Result, EImportDiagnosticCategory::Canceled, "scene-build",
			                  "Scene import was canceled during product construction.");
			return;
		}
		const FSceneOutputData &Descriptor = Data.Outputs[Index];
		const auto Summary = std::ranges::find(Result.Outputs, Descriptor.StableIdentity,
		                                       &FImportOutputSummary::StableIdentity);
		if (Summary == Result.Outputs.end())
		{
			Result = AddError(Result, EImportDiagnosticCategory::InvalidPlan, "scene-build",
			                  "Scene output mapping is incomplete.", Descriptor.StableIdentity);
			return;
		}
		FPreparedSceneOutput &Output = Prepared.emplace_back();
		Output.Descriptor = &Descriptor;
		Output.AssetPath = Summary->AssetPath;
		std::string Error;
		if (Descriptor.Kind == ESceneOutputKind::Texture2D)
		{
			if (!BuildSceneImportTextureProduct(*Snapshot, Data, Descriptor, IsCancellationRequested,
			                                    Output.Texture, Error))
			{
				Result = AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-build",
				                  std::move(Error), Descriptor.StableIdentity);
				return;
			}
		}
		else if (Descriptor.Kind == ESceneOutputKind::StaticMesh)
		{
			FImportedSceneData Selected;
			if (!Descriptor.bCombinedMesh && !SelectImportedMeshResource(*Data.Document, Descriptor.SourceIndex, Selected, Error))
			{
				Result = AddError(Result, EImportDiagnosticCategory::InvalidPlan, "asset-build", Error, Descriptor.StableIdentity);
				return;
			}
			auto Geometry = MakeMeshDescription(Descriptor.bCombinedMesh ? *Data.Scene : Selected);
			Output.StaticMeshMaterialSlots = ReconcileStaticMeshMaterialSlots({}, Geometry.PolygonGroups);
			if (const auto Initialized =
			        Output.StaticMeshSource.Initialize(std::move(Geometry));
			    !Initialized)
			{
				Result = AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-build",
				                  FormatStaticMeshSourceError(Initialized.error()), Descriptor.StableIdentity);
				return;
			}
			FStaticMeshBuildRequest Request{.Settings = MakeStaticMeshBuildSettings(Output.StaticMeshMaterialSlots),
				.Source = Output.StaticMeshSource};
			if (IsCancellationRequested())
			{
				Result = AddError(Result, EImportDiagnosticCategory::Canceled, "scene-build",
				    "Scene mesh build was cancelled.", Descriptor.StableIdentity);
				return;
			}
			auto Outcome = BuildStaticMeshRenderData(std::move(Request));
			if (IsCancellationRequested() || !Outcome)
			{
				Result = AddError(Result,
				                  IsCancellationRequested()
				                      ? EImportDiagnosticCategory::Canceled
				                      : EImportDiagnosticCategory::CandidateFailure,
				                  "scene-build", IsCancellationRequested() ? "Scene mesh build was cancelled." : Outcome.error(),
				                  Descriptor.StableIdentity);
				return;
			}
			Output.StaticMesh = std::move(*Outcome);
		}
		++BuiltCount;
	}
}

auto FSceneImportState::Run() -> FSceneRoutine
{
	FAssetImportResult Result;
	try
	{
		if (IsCancellationRequested())
			co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-request",
			                   "Scene import canceled.");
		if (SourceFile.empty() || !DestinationDirectory.IsValid() || !Settings.Validate())
			co_return AddError(Result, EImportDiagnosticCategory::InvalidRequest, "scene-request",
			                   "Scene import request is invalid.");
		if (!Snapshot)
		{
			Progress = {EAssetImportPhase::Reading, "Reading scene and dependencies"};
			co_await Work([&] { PrepareSource(Result, IsCancellationRequested); });
			if (!Result.Message.empty() || !Snapshot) co_return std::move(Result);
			BaseOutputs = Result.Outputs;
		}
		else Result.Diagnostics = SourceDiagnostics;
		if (!Rebase(TaskDestination))
			co_return AddError(Result, EImportDiagnosticCategory::InvalidRequest, "asset-preview",
				"The scene outputs could not be mapped to the requested destination.");
		if (!DestinationName.empty())
		{
			std::vector<FImportOutputSummary*> Meshes;
			for (auto& Output : BaseOutputs) if (Output.Role == "StaticMesh") Meshes.push_back(&Output);
			FPackagePath Path;
			FTopLevelAssetPath Identity;
			if (Meshes.size() != 1 || !FPackagePath::TryCreate(TaskDestination.ToString() + "/Meshes/" + DestinationName, Path)
				|| !FTopLevelAssetPath::TryCreate(Path, DestinationName, Identity))
				co_return AddError(Result, EImportDiagnosticCategory::InvalidRequest, "asset-preview",
					"An explicit scene destination name requires one mesh and a valid name.");
			Meshes.front()->AssetPath = Path;
		}
		{
			auto Plan = PlanOutputs(MaterialOptions);
			Result.Outputs = std::move(Plan.Outputs);
			if (!Plan.bSucceeded)
			{
				Result.Diagnostics = std::move(Plan.Diagnostics);
				Result.Message = std::move(Plan.Message);
				co_return Result;
			}
		}
		Progress = {EAssetImportPhase::Building, "Building textures and mesh", 0, Data.Outputs.size()};
		co_await Work([&] { BuildProducts(Result); });
		if (IsCancellationRequested())
			co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-build",
			                   "Scene import canceled.");
		if (!Result.Message.empty())
			co_return std::move(Result);

		for (auto &Output : Prepared)
			Output.AssetPath = std::ranges::find(Result.Outputs, Output.Descriptor->StableIdentity,
			                                     &FImportOutputSummary::StableIdentity)
			                       ->AssetPath;
		if (IsCancellationRequested())
			co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-publication",
			                   "Scene import was canceled before publication.");
		Progress = {EAssetImportPhase::Preparing, "Preparing assets", 0, Prepared.size()};
		for (FPreparedSceneOutput &Output : Prepared)
		{
			Progress.Activity = Output.AssetPath.ToString();
			Progress.Completed = static_cast<size_t>(&Output - Prepared.data());
			co_await std::suspend_always{};
			if (IsCancellationRequested())
				co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-prepare",
				                   "Scene import canceled.");
			std::string Error;
			if (Output.Descriptor->PreservedMaterial.Get())
			{
				Output.Candidate = Output.Descriptor->PreservedMaterial.Get();
				Output.Package = Output.Candidate->GetPackage();
				std::ranges::find(Result.Outputs, Output.Descriptor->StableIdentity,
					&FImportOutputSummary::StableIdentity)->State = EImportOutputState::Preserved;
				continue;
			}
			if (!CreateCandidate(Output, Error))
			{
				co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure,
				                   "scene-materialization", std::move(Error),
				                   Output.Descriptor->StableIdentity);
			}
			const FSceneOutputData &Descriptor = *Output.Descriptor;
			if (Descriptor.Kind == ESceneOutputKind::Texture2D)
			{
				const FXxHash128 SourceHash = Output.Texture.EncodedSourceHash;
				const std::string SourcePhysicalPath = Output.Texture.SourceFilename;
				const auto PackageResolution = FMountPaths::ResolveAssetPath(
				    Output.AssetPath.GetView(), EMountPathExistence::AllowMissing);
				if (!PackageResolution)
				{
					co_return AddError(
					    Result, EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
					    (PackageResolution ? std::string{} : ToString(PackageResolution.error())),
					    Descriptor.StableIdentity);
				}
				std::filesystem::path PackagePath = PackageResolution->PhysicalPath;
				PackagePath += ".dasset";
				std::string SourceHint;
				ESourceHintBase HintBase;
				if (auto Hint = MakeSourceHint(SourcePhysicalPath, PackagePath.generic_string()); !Hint)
				{
					co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure,
					                   "scene-materialization", FormatSourceHintError(Hint.error()),
					                   Descriptor.StableIdentity);
				}
				else
				{
					HintBase = Hint->Base;
					SourceHint = std::move(Hint->Hint);
				}
				auto *Texture = Cast<DTexture2D>(Output.Candidate);
				FTexturePlatformData &Product = Output.Texture.PlatformData;
				const FTexture2DBuildSettings &Settings = Output.Texture.Settings;
				auto PlatformData = std::make_unique<FTexturePlatformData>(std::move(Product));
				if (!PlatformData->IsValid())
				{
					co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure,
					                   "scene-materialization", "Texture platform data is invalid.",
					                   Descriptor.StableIdentity);
				}
				if (const auto Validation = ValidateTexture2DBuildSettings(Settings); !Validation)
				{
					co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure,
					                   "scene-materialization", FormatTexture2DInputError(Validation.error()),
					                   Descriptor.StableIdentity);
				}
				Texture->SetSource(Output.Texture.SourceData);
				Texture->SetBuildSettings(Settings.Usage, ResolveTexture2DSRGB(Settings),
				                          Settings.MaxResolution, Settings.CompressionQuality,
				                          Settings.AlphaMipMode, Settings.AlphaCoverageThreshold);
				Texture->SetPlatformData(std::move(PlatformData));
				Texture->UpdateResource();
				Texture->MarkPackageDirty();
				FAssetImportDataState ImportState;
				ImportState.SourceData.Sources.push_back(
				    {.Role = "source",
				     .DisplayLabel = std::filesystem::path(SourcePhysicalPath).filename().generic_string(),
				     .Hint = SourceHint,
				     .HintBase = HintBase,
				     .ContentHashLow = SourceHash.HashLow,
				     .ContentHashHigh = SourceHash.HashHigh,
				     .ByteCount = Output.Texture.SourceFileSize});
				auto *ImportData = NewObject<DSceneImportData>(Output.Candidate, "AssetImportData");
				ImportState.SourceData.Normalize();
				const auto Validation = ImportState.Validate();
				if (!ImportData || !Validation)
				{
					co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure,
					                   "scene-materialization",
					                   !ImportData ? "Scene texture import data could not be published."
					                               : FormatAssetImportDataError(Validation.error()),
					                   Descriptor.StableIdentity);
				}
				ImportData->SourceIdentity = RootFilename;
				ImportData->OutputIdentity = Descriptor.StableIdentity;
				ImportData->SetState(std::move(ImportState));
				Texture->SetAssetImportData(*ImportData);
				Output.Candidate->MarkPackageDirty();
			}
			else if (Descriptor.Kind == ESceneOutputKind::StaticMesh)
			{
				auto *Mesh = Cast<DStaticMesh>(Output.Candidate);
				auto *ImportData = NewObject<DSceneImportData>(Mesh, "AssetImportData");
				if (!ImportData)
				{
					co_return AddError(
					    Result, EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
					    "Scene mesh import data could not be created.", Descriptor.StableIdentity);
				}
				ImportData->SourceIdentity = RootFilename;
				ImportData->OutputIdentity = Descriptor.StableIdentity;
				if (const auto Applied = CommitStaticMeshBuild(
				        *Mesh, std::move(Output.StaticMesh), Output.StaticMeshSource, CaptureStaticMeshReconciliation(*Mesh), true,
				        ImportData, &Output.StaticMeshMaterialSlots);
				    !Applied)
				{
					co_return AddError(
					    Result, EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
					    Applied.error(), Descriptor.StableIdentity);
				}
			}
		}

		auto FindOutput = [&](std::string_view Identity) -> FPreparedSceneOutput *
		{
			const auto It = std::ranges::find_if(Prepared, [&](const FPreparedSceneOutput &Value)
			                                     { return Value.Descriptor->StableIdentity == Identity; });
			return It == Prepared.end() ? nullptr : &*It;
		};

		for (FPreparedSceneOutput &Output : Prepared)
		{
			Progress.Activity = Output.AssetPath.ToString();
			Progress.Completed = static_cast<size_t>(&Output - Prepared.data());
			co_await std::suspend_always{};
			if (IsCancellationRequested())
				co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-prepare",
				                   "Scene import canceled.");
			const FSceneOutputData &Descriptor = *Output.Descriptor;
			std::string Error;
			if (Descriptor.PreservedMaterial.Get())
				continue;
			if (IsSceneMaterial(Descriptor.Kind))
			{
				const auto Imported = std::ranges::find(Data.Scene->Materials, Descriptor.SourceIndex,
				                                        &FImportedMaterial::SourceMaterialIndex);
				const auto Roles = MakeSceneSurfaceRoles(Data, Descriptor);
				auto Recipe = MakeImportedSurfaceRecipe(Roles);
				const auto StandardDefinitions = GetPBRMaterialParameterDefinitions();
				if (Descriptor.bStandardPBRParent)
				{
					Recipe.Owners.clear();
					for (uint32 Role = 0; Role < Roles.size(); ++Role)
						for (uint32 Kind = 0; Kind < MaterialParameters::BuiltinParameterKindCount; ++Kind)
						{
							const auto Surface = MaterialParameters::PBRMaterialProperties.at(Role);
							const auto ParameterKind =
							    static_cast<MaterialParameters::EMaterialBuiltinParameterKind>(Kind);
							const auto Id = GetMaterialSurfaceParameterId(Surface, ParameterKind);
							const auto It = std::ranges::find(StandardDefinitions, Id, &FMaterialParameterDefinition::Id);
							require(It != StandardDefinitions.end());
							Recipe.Owners.push_back({Surface, ParameterKind, It->GetParameterInfo()});
						}
				}
				auto *Standard = Descriptor.Kind == ESceneOutputKind::Material
				                     ? Cast<DMaterial>(Output.Candidate)
				                     : Descriptor.Parent.Get();
				if (Descriptor.Kind == ESceneOutputKind::Material && Standard)
				{
					std::unordered_map<FGuid, FGuid> ParameterIds;
					for (const auto& Expression : Recipe.Graph.Expressions)
						if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()))
						{
							auto [Binding, Inserted] = ParameterIds.try_emplace(Parameter->Metadata.Id);
							if (Inserted) Binding->second = FGuid::NewGuid();
							Parameter->Metadata.Id = Binding->second;
						}
					Standard->SetEditCompileMode(EMaterialEditCompileMode::Manual);
					if (!Recipe.Graph.Apply(*Standard))
					{
						co_return AddError(Result, EImportDiagnosticCategory::ValidationFailure,
						                   "scene-material-graph",
						                   "Could not create the imported material graph.");
					}
				}
				if (Imported == Data.Scene->Materials.end() || !Standard)
				{
					co_return AddError(
					    Result, EImportDiagnosticCategory::MissingDependency, "scene-dependency-binding",
					    Error.empty() ? "Scene material dependency is unavailable." : std::move(Error),
					    Descriptor.StableIdentity);
				}
				auto *Material = Cast<DMaterialInterface>(Output.Candidate);
				auto *Instance = Cast<DMaterialInstanceConstant>(Material);
				FMaterialPropertyOverrides Overrides;
				Overrides.bOverrideBlendMode = true;
				Overrides.bOverrideOpacityMaskThreshold = true;
				Overrides.bOverrideTwoSided = true;
				auto &Properties = Overrides.Values;
				Properties.BlendMode =
				    Imported->AlphaMode == EImportedAlphaMode::Mask    ? EMaterialBlendMode::Masked
				    : Imported->AlphaMode == EImportedAlphaMode::Blend ? EMaterialBlendMode::Translucent
				                                                       : EMaterialBlendMode::Opaque;
				Properties.bTwoSided = Imported->bDoubleSided;
				Properties.OpacityMaskThreshold = Imported->AlphaCutoff;
				if (!Material || !(Instance ? Instance->SetParentAndPropertyOverrides(Standard, Overrides)
				                            : Material == Standard && static_cast<bool>(Standard->SetStaticProperties(Properties))))
				{
					co_return AddError(
					    Result, EImportDiagnosticCategory::MissingDependency, "scene-dependency-binding",
					    "Scene material parent could not be applied.", Descriptor.StableIdentity);
				}
				FMaterialImportProvenance Receipt{.RecipeId = "Durin.ImportedSurface",
				                                  .RecipeVersion = 1,
				                                  .StructuralKey = Recipe.CanonicalKey,
				                                  .SourceIdentity = RootFilename,
				                                  .OutputIdentity = Descriptor.StableIdentity};
				for (const auto &Owner : Recipe.Owners)
				{
					using Kind = MaterialParameters::EMaterialBuiltinParameterKind;
					const auto StandardDefinition = std::ranges::find(StandardDefinitions, Owner.ParameterInfo.Name,
					                                                  &FMaterialParameterDefinition::Name);
					require(StandardDefinition != StandardDefinitions.end());
					const auto* Definition = Standard->FindParameterDefinitionByInfo(Owner.ParameterInfo);
					if (!Definition || Definition->Type != StandardDefinition->Type)
						co_return AddError(Result, EImportDiagnosticCategory::ValidationFailure, "scene-material-parameters",
						                   "The material no longer exposes the expected PBR parameter.", Descriptor.StableIdentity);
					const auto &Role = Roles[static_cast<uint32>(Owner.Role)];
					const auto *Sample = Role.Sample ? &*Role.Sample : nullptr;
					// The full template reads opacity from alpha, while compact imports use
					// the derived red-channel mask. Alpha is unaffected by the source's sRGB view.
					if (Descriptor.bStandardPBRParent && Owner.Role == EMaterialProperty::MP_Opacity &&
					    Sample)
						Sample = &*Roles[0].Sample;
					FMaterialParameterValue Value;
					if (Descriptor.bStandardPBRParent && Owner.Kind != Kind::Value && !Sample)
						Value = StandardDefinition->Value;
					else if (Owner.Kind == Kind::Texture)
					{
						auto *Texture = FindOutput(Sample->ResourceIdentity);
						require(Texture && Cast<DTexture2D>(Texture->Candidate));
						Value = FMaterialParameterValue::MakeTexture(
						    Cast<DTexture2D>(Texture->Candidate), Sample->Sampler,
						    Definition->Value.GetTexture().TextureFallback);
					}
					else
					{
						const auto Literal =
						    Owner.Kind == Kind::Value
						        ? (Descriptor.bStandardPBRParent &&
						                   Owner.Role == EMaterialProperty::MP_EmissiveColor && Sample
						               ? FMaterialProgramLiteral{}
						               : Role.Value)
						    : Owner.Kind == Kind::UVChannel ? Sample->UVChannel
						    : Owner.Kind == Kind::UVScale   ? Sample->UVScale
						    : Owner.Kind == Kind::UVOffset  ? Sample->UVOffset
						                                    : Sample->UVRotation;
						Value = Definition->Type == EMaterialParameterType::Vector4
						            ? FMaterialParameterValue::MakeVector4(
						                  {Literal.X, Literal.Y, Literal.Z, Literal.W})
						            : FMaterialParameterValue::MakeScalar(Literal.X);
					}
					if (const auto Applied = Instance ? Instance->SetParameterValueByInfo(Definition->GetParameterInfo(), Value)
					                                  : Standard->SetParameterValueByInfo(Definition->GetParameterInfo(), Value);
					    !Applied)
					{
						co_return AddError(Result, EImportDiagnosticCategory::ValidationFailure,
						                   "scene-material-parameters", Applied.error(),
						                   Descriptor.StableIdentity);
					}
				}
				if (!Material->SetImportProvenance(std::move(Receipt)))
				{
					co_return AddError(
					    Result, EImportDiagnosticCategory::ValidationFailure, "scene-material-parameters",
					    "Scene material import receipt is invalid.", Descriptor.StableIdentity);
				}
			}
			else if (Descriptor.Kind == ESceneOutputKind::StaticMesh)
			{
				auto *Mesh = Cast<DStaticMesh>(Output.Candidate);
				for (const FSceneOutputData &Candidate : Data.Outputs)
					if (IsSceneMaterial(Candidate.Kind) && std::ranges::contains(Descriptor.Dependencies, Candidate.StableIdentity))
					{
						FPreparedSceneOutput *Material = FindOutput(Candidate.StableIdentity);
						uint32 SlotIndex = 0;
						if (!Material ||
						    !ResolveImportedMaterialSlot(*Mesh, Candidate.SourceIndex, SlotIndex, Error))
						{
							co_return AddError(Result, EImportDiagnosticCategory::MissingDependency,
							                   "scene-dependency-binding",
							                   Error.empty() ? "Scene material dependency is unavailable."
							                                 : std::move(Error),
							                   Descriptor.StableIdentity);
						}
						Mesh->SetMaterialSlotDefaultMaterial(SlotIndex,
						                                     Cast<DMaterialInterface>(Material->Candidate));

					}
			}
			Output.Candidate->MarkPackageDirty();
			if (!ValidateCandidate(Output, Error))
			{
				co_return AddError(Result, EImportDiagnosticCategory::ValidationFailure, "scene-validation",
				                   Error.empty() ? "Scene candidate has no validated runtime data."
				                                 : std::move(Error),
				                   Descriptor.StableIdentity);
			}
		}

		Progress = {EAssetImportPhase::Compiling, "Compiling materials"};
		std::vector<DObject *> Materials;
		for (const auto &Output : Prepared)
		{
			if (Output.Descriptor->PreservedMaterial.Get())
				continue;
			auto *Material = Cast<DMaterialInterface>(Output.Candidate);
			if (!Material)
				continue;
			const bool bCompiled = Cast<DMaterial>(Material) ? Cast<DMaterial>(Material)->CompileEdits()
			                                                 : RequestMaterialRecompile(*Material);
			if (!bCompiled)
			{
				co_return AddError(Result, EImportDiagnosticCategory::ValidationFailure,
				                   "scene-material-compile",
				                   "Private material candidate could not be compiled.");
			}
			Materials.push_back(Material);
		}
		co_await Compilation(Materials);
		for (auto *Object : Materials)
			if (auto *Material = Cast<DMaterial>(Object))
				Material->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
		for (auto *Object : Materials)
		{
			auto *Material = Cast<DMaterialInterface>(Object);
			if (Material->GetMaterialCompileStatus().IsCurrent() && Material->GetAcceptedCompiledProgram())
				continue;
			const auto Diagnostics = Material->GetMaterialCompileDiagnostics();
			const std::string Message =
			    Diagnostics.empty()
			        ? std::format("Scene material variant is not ready: {} (state {}).",
			                      Material->GetObjectPath(),
			                      static_cast<uint32>(Material->GetMaterialCompileStatus().State))
			        : Diagnostics.front().Message;
			co_return AddError(Result, EImportDiagnosticCategory::ValidationFailure, "scene-material-compile",
			                   Message);
		}

		std::vector<FObjectReplacementPackagePair> Pairs;
		for (const auto& Output : Prepared)
			if (!Output.Descriptor->bExistingMaterialMapping)
				Pairs.push_back({nullptr, Output.Package});

		for (;;)
		{
			if (IsCancellationRequested())
				co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-publication",
					"Scene import was canceled before applying assets.");

			for (const auto& Output : Prepared)
			{
				const auto& Descriptor = *Output.Descriptor;
				if (Descriptor.bExistingMaterialMapping)
				{
					auto* Package = FindResidentPackage(Output.AssetPath);
					auto* Material = Descriptor.PreservedMaterial.Get();
					if (!Material || !Package || Package->FindTopLevelAsset(FName(Descriptor.MappedName)) != Material
						|| Material->GetMaterialContentRevision() != Descriptor.PreviousRevision)
						co_return AddError(Result, EImportDiagnosticCategory::Collision, "asset-mapping",
							std::format("Mapped material changed after preflight: {}", Output.AssetPath.ToString()),
							Descriptor.StableIdentity);
				}
				else if (const auto Destination = InspectAssetDestination(Output.AssetPath.ToString()); !Destination)
					co_return AddError(Result, EImportDiagnosticCategory::Collision, "scene-publication",
						std::format("{}: {}", Output.AssetPath.ToString(), FormatAssetDestinationValidation(Destination)),
						Descriptor.StableIdentity);
			}
			if (Pairs.empty()) break;
			Progress = {EAssetImportPhase::Applying, "Applying imported assets"};
			FObjectGraphReplacement Publication;
			const std::array Participants{MakeMaterialReferenceReplacementParticipant()};
			const auto Admission = Publication.Prepare(Pairs, Participants);
			if (!Admission)
			{
				if (Admission.error().Reason != EObjectReplacementReason::AlreadyActive)
					co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-apply",
						ToString(Admission.error()));

				Progress.Activity = "Waiting for another asset publication";
				co_await WaitUntil([this] {
					return IsCancellationRequested() || IAsyncAssetImportResult::IsInBlockingWait()
						|| !FObjectGraphReplacement::IsActive();
				});
				if (IsCancellationRequested())
					co_return AddError(Result, EImportDiagnosticCategory::Canceled, "scene-publication",
						"Scene import was canceled while waiting for publication.");
				if (IAsyncAssetImportResult::IsInBlockingWait() && FObjectGraphReplacement::IsActive())
					co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-publication",
						"A synchronous import cannot wait for another active asset publication. Retry after it completes.");
				continue;
			}
			auto Applied = Publication.TryCommit();
			if (!Applied)
			{
				Publication.Abort();
				co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-apply",
				                   ToString(Applied.error()));
			}
			for (const auto& Pair : Pairs)
			{
				Pair.Prepared->MarkDirty();
				Result.ImportedPackages.push_back(Pair.Prepared->GetPackagePathIdentity());
				std::ranges::find(Result.Outputs, Pair.Prepared->GetPackagePathIdentity(),
					&FImportOutputSummary::AssetPath)->State = EImportOutputState::Imported;
			}
			if (!Publication.Retire())
				co_await WaitUntil([&] { return Publication.Retire(); });
			break;
		}
		Result.bSucceeded = true;

		if (SaveArgs)
		{
			auto& Batch = Result.SaveResult.emplace();
			for (size_t Index = 0; Index < Pairs.size(); ++Index)
			{
				auto* Package = Pairs[Index].Prepared;
				Progress = {EAssetImportPhase::Saving, Package->GetPackagePath(), Index, Pairs.size()};
				if (IsCancellationRequested())
					Batch.Result = {.Error = UnifiedError::FError{AssetWriteErrors::Cancelled, "Save was cancelled after importing assets."}};
				else
				{
					const auto Fault = [Captured = SaveFault, Index](Testing::EPackageSaveFaultPoint Phase, size_t) {
						return Captured && Captured(Phase, Index);
					};
					Tasks::TTask<FSavePackageResult> Task;
					{
						Testing::FScopedPackageSaveFault Scope(Fault);
						Task = SavePackageAsync(Package, *SaveArgs, IsCancellationRequested);
					}
					co_await WaitForTask(Task);
					Batch.Result = Task.GetResult();
				}
				if (!Batch.Result)
				{
					Batch.FailedPackage = Package->GetPackagePathIdentity();
					const std::string_view Disposition = IsPackageSaveCommitted(Batch.Result)
						? "Current package content was saved; the asset catalog requires synchronization. "
						: Batch.Result.Effect == ESavePackageEffect::None ? ""
						: "Current package files may have changed; inspect recovery details. ";
					Result.Message = std::format("Import complete; saved {} of {} packages; save failed for {}: {}{}",
						Batch.SavedPackages.size(), Pairs.size(), Batch.FailedPackage.ToString(), Disposition,
						Batch.Result.Error ? Batch.Result.Error->ToString() : std::string{});
					Result.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Error,
						.Category = EImportDiagnosticCategory::PersistenceFailure, .Phase = "scene-save",
						.Message = Result.Message});
					break;
				}
				Batch.SavedPackages.push_back(Package->GetPackagePathIdentity());
			}
		}
		co_return Result;
	}
	catch (const std::exception &Error)
	{
		co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-task", Error.what());
	}
	catch (...)
	{
		co_return AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-task",
		                   "Scene task failed.");
	}
}

auto FSceneImportState::Tick() -> void
{
	if (Progress.Phase == EAssetImportPhase::Building)
		Progress.Completed = BuiltCount.load();
	if (Progress.Phase == EAssetImportPhase::Completed)
		return;
	if (!Routine)
		Routine.emplace(Run());
	if (!Routine->Handle.done())
	{
		if (ReadyToResume && !ReadyToResume())
			return;
		ReadyToResume = {};
		Routine->Handle.resume();
	}
	if (!Routine->Handle.done())
		return;
	if (!bCleaning)
	{
		Result = std::move(Routine->Handle.promise().Result);
		bCleaning = true;
		Progress = {EAssetImportPhase::Finishing, "Releasing import resources"};
		std::vector<DObject *> Objects;
		for (const auto &Output : Prepared)
			if (Output.Package && IsValid(Output.Package) && Output.Package->IsGraphPrivate())
				Objects.push_back(Output.Candidate);
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(Objects);
	}
	std::vector<DObject *> Objects;
	for (const auto &Output : Prepared)
		if (Output.Package && IsValid(Output.Package) && Output.Package->IsGraphPrivate())
			Objects.push_back(Output.Candidate);
	if (MaterialWorkPending(Objects))
		return;
	for (const auto& Output : Prepared)
		if (Output.Package && IsValid(Output.Candidate) && !Output.Package->IsGraphPrivate()
			&& std::ranges::contains(Result.ImportedPackages, Output.AssetPath))
		OutputOwners.emplace_back(Output.Candidate);
	Abandon(Prepared);
	Prepared.clear();
	Data = {};
	Snapshot.reset();
	Routine.reset();
	Progress = {EAssetImportPhase::Completed, Result.Message.empty() ? "Import complete" : Result.Message};
}

struct FScenePreviewState
{
	std::shared_ptr<FPreparedSceneImport> Plan;
	Tasks::TTask<FAssetImportResult> Worker;
};

FSceneImportPreview::FSceneImportPreview(std::string SourceFile, FPackagePath Destination,
	FStaticMeshImportSettings Settings, FAssetImportOptions Options) : Impl(std::make_unique<FScenePreviewState>())
{
	Impl->Plan = std::make_shared<FPreparedSceneImport>(std::move(SourceFile), std::move(Destination),
		std::move(Settings), std::move(Options));
}

FSceneImportPreview::~FSceneImportPreview()
{
	if (Impl->Worker.IsValid())
	{
		Cancel();
		Impl->Worker.Wait();
	}
}

auto FSceneImportPreview::Tick() -> void
{
	if (Progress.Phase == EAssetImportPhase::Completed) return;
	if (IsCanceled() && (!Impl->Worker.IsValid() || Impl->Worker.IsCompleted()))
	{
		Result = AddError(Result, EImportDiagnosticCategory::Canceled, "asset-preview", "Asset import preview canceled.");
		Progress = {EAssetImportPhase::Completed, Result.Message};
		Progress.bCancellationRequested = true;
		return;
	}
	if (Progress.Phase != EAssetImportPhase::Reading) return;
	if (!Impl->Worker.IsValid())
	{
		if (Impl->Plan->SourceFile.empty() || !Impl->Plan->DestinationDirectory.IsValid() || !Impl->Plan->Settings.Validate())
		{
			Result = AddError(Result, EImportDiagnosticCategory::InvalidRequest, "asset-preview", "Scene import request is invalid.");
			Progress = {EAssetImportPhase::Completed, Result.Message};
			return;
		}
		Impl->Worker = Tasks::LaunchTask("Scene.ImportPreview", [this, Plan = Impl->Plan] {
			FAssetImportResult Prepared;
			const std::function<bool()> Canceled = [this] { return IsCanceled(); };
			try
			{
				if (!Plan->Snapshot) Plan->PrepareSource(Prepared, Canceled);
				else
				{
					Private::FScopedSceneImportCancellation Scope(Canceled);
					BuildScenePlan(*Plan->Snapshot, Plan->DestinationDirectory, Plan->Settings, Plan->Data,
						Prepared.Outputs, Prepared.Diagnostics, Prepared.Message, Plan->ImportOptions, Plan->Data.Document);
				}
			}
			catch (const std::exception& Error) { Prepared.Message = Error.what(); }
			catch (...) { Prepared.Message = "Scene preview preparation failed."; }
			return Prepared;
		});
	}
	if (!Impl->Worker.IsCompleted()) return;
	Result = std::move(Impl->Worker.GetResult());
	Impl->Worker = {};
	if (!Result.Message.empty() || !Impl->Plan->Snapshot)
		Progress = {EAssetImportPhase::Completed, Result.Message};
	else
	{
		Impl->Plan->BaseOutputs = Result.Outputs;
		Impl->Plan->SourceDiagnostics = Result.Diagnostics;
		Progress = {EAssetImportPhase::Ready, "Configure asset outputs"};
	}
}

auto FSceneImportPreview::GetSourceMeshes() const -> std::vector<FAssetImportSourceMesh>
{
	std::vector<FAssetImportSourceMesh> Result;
	if (Progress.Phase == EAssetImportPhase::Ready)
		for (uint32 Index = 0; Index < Impl->Plan->Data.Document->Meshes.size(); ++Index)
		{
			const auto& Mesh = Impl->Plan->Data.Document->Meshes[Index];
			Result.push_back({Index, Mesh.SourceName, static_cast<uint32>(Mesh.Primitives.size()),
				std::ranges::contains(Impl->Plan->Data.SelectedMeshes, Index)});
		}
	return Result;
}
auto FSceneImportPreview::GetSourceScenes() const -> std::vector<FAssetImportSourceScene>
{
	std::vector<FAssetImportSourceScene> Result;
	if (Progress.Phase == EAssetImportPhase::Ready)
		for (uint32 Index = 0; Index < Impl->Plan->Data.Document->Scenes.size(); ++Index)
			Result.push_back({Index, Impl->Plan->Data.Document->Scenes[Index].SourceName,
				Index == Impl->Plan->Data.Document->DefaultSceneIndex});
	return Result;
}
auto FSceneImportPreview::SetOptions(FAssetImportOptions Options) -> bool
{
	if (Progress.Phase != EAssetImportPhase::Ready || IsCanceled()) return false;
	auto Plan = std::make_shared<FPreparedSceneImport>(Impl->Plan->SourceFile, Impl->Plan->DestinationDirectory,
		Impl->Plan->Settings, std::move(Options));
	Plan->Snapshot = Impl->Plan->Snapshot;
	Plan->RootFilename = Impl->Plan->RootFilename;
	Plan->Data.Document = Impl->Plan->Data.Document;
	Impl->Plan = std::move(Plan);
	Progress = {EAssetImportPhase::Reading, "Resolving selected resources"};
	return true;
}

auto FSceneImportPreview::PreviewOutputs(const FPackagePath& Destination,
	const FSceneMaterialImportOptions& Options) -> FAssetImportPreview
{
	if (Progress.Phase != EAssetImportPhase::Ready || IsCanceled())
		return {.Message = "Import preparation is not ready."};
	auto Plan = *Impl->Plan;
	if (!Destination.IsValid() || !Plan.Rebase(Destination)) return {.Message = "Invalid import destination."};
	return Plan.PlanOutputs(Options);
}

auto FPreparedSceneImport::PlanOutputs(const FSceneMaterialImportOptions& MaterialOptions) -> FAssetImportPreview
{
	FAssetImportPreview Preview;
	FAssetImportResult Plan;
	Plan.Outputs = BaseOutputs;
	Preview.bSucceeded = ResolveOutputs(Plan, Preview.Materials, MaterialOptions);
	Preview.Outputs = std::move(Plan.Outputs);
	Preview.Diagnostics = std::move(Plan.Diagnostics);
	for (const auto& Warning : Data.Warnings)
		Preview.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Warning,
			.Category = EImportDiagnosticCategory::TranslationFailure, .Phase = "source", .SourceIdentity = "root", .Message = Warning});
	Preview.Message = std::move(Plan.Message);
	return Preview;
}

auto FSceneImportPreview::ConfigureTask(DAssetImportTask& Task, const FPackagePath& Destination,
	FSceneMaterialImportOptions Options) -> bool
{
	if (!Task.IsAsyncImportComplete() || IsCanceled() || Progress.Phase != EAssetImportPhase::Ready || !Destination.IsValid()) return false;
	auto* Inputs = NewObject<DSceneImportOptions>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	Inputs->Prepared = Impl->Plan;
	Inputs->MeshSettings = Impl->Plan->Settings;
	Inputs->Assets = Impl->Plan->ImportOptions;
	Inputs->Materials = std::move(Options);
	Task.Filename = Impl->Plan->SourceFile;
	Task.DestinationPath = Destination.ToString();
	Task.Options = Inputs;
	return true;
}

auto FSceneImportState::Accept(const DAssetImportTask& Inputs) -> std::shared_ptr<FSceneImportState>
{
	FPackagePath Destination;
	if (!FPackagePath::TryCreate(Inputs.DestinationPath, Destination))
	{ FFeedbackContext::Get().Error("The scene destination is invalid."); return {}; }
	auto* Options = Cast<DSceneImportOptions>(Inputs.Options.Get());
	if (Inputs.Options && !Options)
	{ FFeedbackContext::Get().Error("Scene import requires scene import options."); return {}; }
	std::shared_ptr<FSceneImportState> State;
	if (Options && Options->Prepared)
	{
		const auto& Prepared = Options->Prepared;
		if (Prepared->SourceFile != Inputs.Filename)
		{ FFeedbackContext::Get().Error("The prepared scene belongs to another source."); return {}; }
		if (Options->MeshSettings != Prepared->Settings || Options->Assets != Prepared->ImportOptions)
		{ FFeedbackContext::Get().Error("Prepared scene settings changed; refresh the preview before importing."); return {}; }
		State = std::make_shared<FSceneImportState>(*Prepared);
		Options->Prepared.reset();
	}
	else State = std::make_shared<FSceneImportState>(Inputs.Filename, Destination,
		Options ? Options->MeshSettings : FStaticMeshImportSettings::MakeYUpNegativeZForward(),
		Options ? Options->Assets : FAssetImportOptions{});
	if (Options) Options->Execution = State->Status;
	State->TaskDestination = std::move(Destination);
	State->DestinationName = Inputs.DestinationName;
	if (Options) State->MaterialOptions = Options->Materials;
	if (Inputs.bSave) State->SaveArgs.emplace();
	State->SaveFault = Testing::CapturePackageSaveFault();
	return State;
}

auto FSceneImportState::Advance() -> bool
{
	PumpGameThreadDeferredWork();
	FAssetCompilingManager::Get().ProcessAsyncTasks(false);
	Tick();
	Progress.bCancellationRequested = Status->IsCanceled();
	if (Progress.Phase != EAssetImportPhase::Completed) return false;
	if (!Result.Message.empty()) FFeedbackContext::Get().Error(Result.Message);
	return true;
}

auto MakeSceneImportAdapter() -> std::unique_ptr<FAssetImportAdapterRegistration>
{
	return std::make_unique<FAssetImportAdapterRegistration>(
		[](const DAssetImportTask& Task, bool Scene) {
			return !Task.Factory && IsOneTimeModelSource(Task.Filename)
				&& (Scene || !Task.Options || Cast<DSceneImportOptions>(Task.Options.Get()));
		},
		FSceneImportState::Accept);
}

} // namespace Durin::AssetForge::Builtins

#include "Misc/FeedbackContext.h"
#include "Texture2DPreparation.h"
#include "TextureSourceImport.h"
#include "DObject/StrongObjectPtr.h"
#include "Asset/Load.h"
#include "Physics/BodySetup.h"
#include "Physics/PhysicsMeshCompilation.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "StaticMesh/StaticMeshImportSettings.h"
#include "AssetForge/Builtins/AssetImport.h"
#include "AssetTools/AssetImportAdapter.h"
#include "AssetImportTask.h"
#include "Import/AssetImportOperation.h"
#include "AssetForge/Builtins/SceneImportOptions.h"
#include "DObject/WeakObjectPtr.h"
#include "AssetForge/Builtins/SceneImportData.h"
#include "Asset/SceneAssetImportData.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "Tasks/Task.h"
#include "Templates/GuardValue.h"
#include "Tasks/TaskScheduler.h"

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

auto AddError(FAssetImportReport &Result, EImportDiagnosticCategory Category, std::string Phase,
              std::string Message, std::string OutputIdentity = {}) -> void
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

auto Abandon(std::vector<FPreparedSceneOutput>& Outputs, std::span<DObject* const> Objects) -> void
{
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

struct FSceneImportState final : IAssetImportOperation
{
	FPreparedSceneImport Input;
	FAssetImportPlan Data;
	FPackagePath DestinationDirectory;
	std::string DestinationName;
	FSceneMaterialImportOptions MaterialOptions;
	std::optional<FAssetPackageSaveArgs> SaveArgs;
	std::vector<FPreparedSceneOutput> Prepared;
	Tasks::TTask<std::expected<bool, std::exception_ptr>> PreparationTask;
	enum class EStage
	{
		Source, Build, CreateCandidates, BindDependencies, Compile, Publish, Save, Cleanup, Finish
	};
	size_t OutputIndex = 0;
	EStage Stage = EStage::Source;
	FAssetImportReport Report;
	std::vector<DMaterialInterface*> Materials;
	std::vector<FObjectReplacementPackagePair> Pairs;
	std::unique_ptr<FObjectGraphReplacement> Publication;
	Tasks::TTask<FSavePackageResult> SaveTask;
	std::vector<DObject*> CleanupObjects;
	std::atomic<size_t> BuiltCount = 0;

	static auto Accept(const FAssetImportInputs& Inputs) -> std::expected<std::unique_ptr<IAssetImportOperation>, std::string>;
	auto Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled, bool bBlockingWait) -> std::optional<FCompletion> override;
	~FSceneImportState() override
	{
		if (PreparationTask.IsValid()) PreparationTask.Wait();
	}

	// The worker has exclusive access to its report and products until the owner observes completion.
	auto LaunchPreparation(const char* Name, auto Body) -> void
	{
		PreparationTask = Tasks::Launch(Name, [Body = std::move(Body)]() -> std::expected<bool, std::exception_ptr> {
			try { return Body(); }
			catch (...) { return std::unexpected(std::current_exception()); }
		});
	}

	auto ReceivePreparation() -> bool
	{
		auto Result = PreparationTask.GetResult();
		PreparationTask = {};
		if (!Result) std::rethrow_exception(Result.error());
		return *Result;
	}

	auto StartBuild(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> void;
	auto MaterializeOutput(FPreparedSceneOutput& Output) -> void;
	auto BindOutputDependencies(FPreparedSceneOutput& Output) -> void;
	auto UpdateOutputProgress(FAssetImportProgress& Progress) -> void;
	auto StartCompilation(FAssetImportProgress& Progress) -> void;
	auto ValidateCompiledMaterials() -> void;
	auto Publish(FAssetImportProgress& Progress) -> void;
	auto AdvanceSave(FAssetImportProgress& Progress, bool bCanceled) -> void;
	auto BeginCleanup(FAssetImportProgress& Progress) -> void;
	auto Finish() -> FCompletion;
	auto Fail(EImportDiagnosticCategory Category, std::string Phase, std::string Message,
		std::string OutputIdentity = {}) -> void;
	auto BuildProducts(FAssetImportReport& Result, const std::atomic<bool>& bCanceled) -> bool;
};

static auto ResolveOutputs(FAssetImportPlan& Data, FAssetImportReport& Result,
	const FPackagePath& DestinationDirectory, bool bIncludeUnusedResources,
	const FSceneMaterialImportOptions& MaterialOptions, std::string_view DestinationName) -> bool
{
	if (!DestinationName.empty())
	{
		const auto Mesh = std::ranges::find(Result.Outputs, "StaticMesh", &FImportOutputSummary::Role);
		FPackagePath Path;
		FTopLevelAssetPath Identity;
		if (std::ranges::count(Result.Outputs, "StaticMesh", &FImportOutputSummary::Role) != 1
			|| !FPackagePath::TryCreate(std::format("{}/Meshes/{}", DestinationDirectory.ToString(), DestinationName), Path)
			|| !FTopLevelAssetPath::TryCreate(Path, DestinationName, Identity))
		{
			AddError(Result, EImportDiagnosticCategory::InvalidRequest, "asset-preview",
				"An explicit scene destination name requires one mesh and a valid name.");
			return false;
		}
		Mesh->AssetPath = std::move(Path);
	}
	const auto Directory = InspectContentDirectory(DestinationDirectory.ToString());
	if (!Directory) { Result.Message = FormatContentDirectoryValidation(Directory); return false; }
	if (!ConfigureSceneMaterials(Data, Result, DestinationDirectory, MaterialOptions)) return false;
	if (!bIncludeUnusedResources)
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
		if (Descriptor->bExistingMaterialMapping) continue;
		const auto Destination = InspectAssetDestination(Summary.AssetPath.ToString());
		if (!Destination) Error = FormatAssetDestinationValidation(Destination);
		if (!Destinations.insert(Summary.AssetPath.ToString()).second) Error = "Two outputs resolve to the same destination.";
		if (!Error.empty())
		{
			bValid = false;
			RecordOutputConflict(Result, Summary, EImportDiagnosticCategory::Collision, std::move(Error), "root");
		}
	}
	return bValid;
}

auto FSceneImportState::BuildProducts(FAssetImportReport& Result, const std::atomic<bool>& bCanceled) -> bool
{
	const TGuardValue CancellationScope(Private::GSceneImportCancellation, &bCanceled);
	std::vector<size_t> OutputOrder;
	if (!MakeStableOutputOrder(Data, OutputOrder, Result.Message))
	{
		AddError(Result, EImportDiagnosticCategory::DependencyCycle, "scene-order", Result.Message);
		return false;
	}
	Prepared.reserve(Data.Outputs.size());
	for (const size_t Index : OutputOrder)
	{
		if (bCanceled)
		{
			AddError(Result, EImportDiagnosticCategory::Canceled, "scene-build",
			         "Scene import was canceled during product construction.");
			return false;
		}
		const FSceneOutputData &Descriptor = Data.Outputs[Index];
		const auto Summary = std::ranges::find(Result.Outputs, Descriptor.StableIdentity,
		                                       &FImportOutputSummary::StableIdentity);
		if (Summary == Result.Outputs.end())
		{
			AddError(Result, EImportDiagnosticCategory::InvalidPlan, "scene-build",
			         "Scene output mapping is incomplete.", Descriptor.StableIdentity);
			return false;
		}
		FPreparedSceneOutput &Output = Prepared.emplace_back();
		Output.Descriptor = &Descriptor;
		Output.AssetPath = Summary->AssetPath;
		std::string Error;
		if (Descriptor.Kind == ESceneOutputKind::Texture2D)
		{
			auto Product = BuildSceneImportTextureProduct(Data, Descriptor, bCanceled);
			if (!Product)
			{
				AddError(Result, Product.error().Category, "scene-build",
				         std::move(Product.error().Message), Descriptor.StableIdentity);
				return false;
			}
			Output.Texture = std::move(*Product);
		}
		else if (Descriptor.Kind == ESceneOutputKind::StaticMesh)
		{
			FImportedGeometry Selected;
			if (!Descriptor.bCombinedMesh && !SelectImportedMeshResource(*Data.Document, Descriptor.SourceIndex, Selected, Error))
			{
				AddError(Result, EImportDiagnosticCategory::InvalidPlan, "asset-build", Error, Descriptor.StableIdentity);
				return false;
			}
			auto Geometry = MakeMeshDescription(Descriptor.bCombinedMesh ? *Input.CombinedGeometry : Selected);
			Output.StaticMeshMaterialSlots = ReconcileStaticMeshMaterialSlots({}, Geometry.PolygonGroups);
			if (const auto Initialized =
			        Output.StaticMeshSource.Initialize(std::move(Geometry));
			    !Initialized)
			{
				AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-build",
				         FormatStaticMeshSourceError(Initialized.error()), Descriptor.StableIdentity);
				return false;
			}
			FStaticMeshBuildRequest Request{.Settings = MakeStaticMeshBuildSettings(Output.StaticMeshMaterialSlots),
				.Source = Output.StaticMeshSource};
			if (bCanceled)
			{
				AddError(Result, EImportDiagnosticCategory::Canceled, "scene-build",
				    "Scene mesh build was cancelled.", Descriptor.StableIdentity);
				return false;
			}
			auto Outcome = BuildStaticMeshRenderData(std::move(Request));
			if (bCanceled)
			{
				AddError(Result, EImportDiagnosticCategory::Canceled, "scene-build",
				         "Scene mesh build was cancelled.", Descriptor.StableIdentity);
				return false;
			}
			if (!Outcome)
			{
				AddError(Result, EImportDiagnosticCategory::CandidateFailure, "scene-build",
				         Outcome.error(), Descriptor.StableIdentity);
				return false;
			}
			Output.StaticMesh = std::move(*Outcome);
		}
		++BuiltCount;
	}
	return true;
}

auto FSceneImportState::StartBuild(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> void
{
	if (!ResolveOutputs(Data, Report, DestinationDirectory, Input.ImportOptions.bIncludeUnusedResources,
		MaterialOptions, DestinationName))
	{
		Stage = EStage::Cleanup;
		return;
	}
	Progress = {EAssetImportPhase::Building, "Building textures and mesh", 0, Data.Outputs.size()};
	LaunchPreparation("Scene.BuildProducts", [this, &bCanceled] { return BuildProducts(Report, bCanceled); });
	Stage = EStage::Build;
}

auto FSceneImportState::UpdateOutputProgress(FAssetImportProgress& Progress) -> void
{
	Progress.Completed = OutputIndex;
	Progress.Activity = Prepared[OutputIndex].AssetPath.ToString();
}

auto FSceneImportState::MaterializeOutput(FPreparedSceneOutput& Output) -> void
{
	std::string Error;
	if (Output.Descriptor->PreservedMaterial.Get())
	{
		Output.Candidate = Output.Descriptor->PreservedMaterial.Get();
		Output.Package = Output.Candidate->GetPackage();
		std::ranges::find(Report.Outputs, Output.Descriptor->StableIdentity,
			&FImportOutputSummary::StableIdentity)->State = EImportOutputState::Preserved;
		return;
	}
	if (!CreateCandidate(Output, Error))
	{
		return Fail(EImportDiagnosticCategory::CandidateFailure,
		                   "scene-materialization", std::move(Error),
		                   Output.Descriptor->StableIdentity);
	}
	const FSceneOutputData &Descriptor = *Output.Descriptor;
	if (Descriptor.Kind == ESceneOutputKind::Texture2D)
	{
		auto Failed = [&](std::string Message) {
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
			            std::move(Message), Descriptor.StableIdentity);
		};
		auto& TextureInput = Output.Texture.Input;
		auto PackagePath = TexturePackageFilename(*Output.Package);
		if (!PackagePath) return Failed(std::move(PackagePath.error()));
		auto Hint = MakeSourceHint(TextureInput.Filename, *PackagePath);
		if (!Hint) return Failed(FormatSourceHintError(Hint.error()));
		if (!Output.Texture.PlatformData.IsValid()) return Failed("Texture platform data is invalid.");

		auto* Texture = Cast<DTexture2D>(Output.Candidate);
		auto* ImportData = NewObject<DSceneAssetImportData>(Texture, "AssetImportData");
		if (!ImportData) return Failed("Scene texture import data could not be published.");
		ImportData->SourceIdentity = Data.RootSource().SourcePath;
		ImportData->OutputIdentity = Descriptor.StableIdentity;
		Texture->SetAssetImportData(*ImportData);
		auto State = MakeTexture2DImportState(TextureInput, std::move(*Hint));
		if (auto Applied = Texture->SetImportedSource(std::move(TextureInput.Source), Output.Texture.Settings, std::move(State)); !Applied)
			return Failed(std::move(Applied.error()));

		// The scene owns this private candidate and already built its platform data.
		Texture->Filter = Descriptor.Filter;
		Texture->AddressX = Descriptor.AddressX;
		Texture->AddressY = Descriptor.AddressY;
		Texture->SetPlatformData(std::make_unique<FTexturePlatformData>(std::move(Output.Texture.PlatformData)));
		Texture->UpdateResource();
	}
	else if (Descriptor.Kind == ESceneOutputKind::StaticMesh)
	{
		auto *Mesh = Cast<DStaticMesh>(Output.Candidate);
		auto *ImportData = NewObject<DSceneAssetImportData>(Mesh, "AssetImportData");
		if (!ImportData)
		{
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
			    "Scene mesh import data could not be created.", Descriptor.StableIdentity);
		}
		ImportData->SourceIdentity = Data.RootSource().SourcePath;
		ImportData->OutputIdentity = Descriptor.StableIdentity;
		if (const auto Applied = CommitStaticMeshBuild(
		        *Mesh, std::move(Output.StaticMesh), Output.StaticMeshSource, CaptureStaticMeshReconciliation(*Mesh), true,
		        ImportData, &Output.StaticMeshMaterialSlots);
		    !Applied)
		{
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
			    Applied.error(), Descriptor.StableIdentity);
		}
	}
}

auto FSceneImportState::BindOutputDependencies(FPreparedSceneOutput& Output) -> void
{
	auto FindOutput = [&](std::string_view Identity) -> FPreparedSceneOutput *
	{
		const auto It = std::ranges::find_if(Prepared, [&](const FPreparedSceneOutput &Value)
		                                     { return Value.Descriptor->StableIdentity == Identity; });
		return It == Prepared.end() ? nullptr : &*It;
	};
	const FSceneOutputData &Descriptor = *Output.Descriptor;
	std::string Error;
	if (Descriptor.PreservedMaterial.Get())
		return;
	if (IsSceneMaterial(Descriptor.Kind))
	{
		const auto Imported = std::ranges::find(Data.Document->Materials, Descriptor.SourceIndex,
		                                        &FImportedMaterial::SourceMaterialIndex);
		const auto Roles = MakeSceneSurfaceRoles(Data, Descriptor);
		auto* Parent = Descriptor.Parent.Get();
		const auto StandardDefinitions = GetPBRMaterialParameterDefinitions();
		auto *Standard = Descriptor.Kind == ESceneOutputKind::Material
		                     ? Cast<DMaterial>(Output.Candidate)
		                     : Parent;
		std::vector<FImportedSurfaceOwner> Owners;
		if (Descriptor.Kind == ESceneOutputKind::Material && Standard)
		{
			auto Recipe = MakeImportedSurfaceRecipe(Roles);
			Owners = std::move(Recipe.Owners);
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
				return Fail(EImportDiagnosticCategory::ValidationFailure,
				                   "scene-material-graph",
				                   "Could not create the imported material graph.");
			}
		}
		if (Imported == Data.Document->Materials.end() || !Standard)
		{
			return Fail(EImportDiagnosticCategory::MissingDependency, "scene-dependency-binding",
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
			return Fail(EImportDiagnosticCategory::MissingDependency, "scene-dependency-binding",
			    "Scene material parent could not be applied.", Descriptor.StableIdentity);
		}
		const auto Reachability = Instance ? Instance->GetParameterReachability() : nullptr;
		const size_t ParameterCount = Instance ? StandardDefinitions.size() : Owners.size();
		for (size_t Index = 0; Index < ParameterCount; ++Index)
		{
			using Kind = MaterialParameters::EMaterialBuiltinParameterKind;
			FImportedSurfaceOwner Owner;
			const FMaterialParameterDefinition* StandardDefinition;
			if (Instance)
			{
				StandardDefinition = &StandardDefinitions[Index];
				// The standard table groups all parameter kinds for each surface role.
				constexpr auto KindsPerRole = MaterialParameters::BuiltinParameterKindCount;
				Owner = {MaterialParameters::PBRMaterialProperties.at(Index / KindsPerRole),
					static_cast<Kind>(Index % KindsPerRole), StandardDefinition->GetParameterInfo()};
			}
			else
			{
				Owner = Owners[Index];
				const auto It = std::ranges::find(StandardDefinitions, Owner.ParameterInfo.Name, &FMaterialParameterDefinition::Name);
				require(It != StandardDefinitions.end());
				StandardDefinition = &*It;
			}
			const auto* Definition = Standard->FindParameterDefinitionByInfo(Owner.ParameterInfo);
			if (Instance && (!Definition || !Definition->Value.HasSameType(StandardDefinition->Value) ||
			    !Reachability->ParameterNames.contains(Definition->Name)))
				continue;
			if (!Definition || Definition->Type != StandardDefinition->Type)
				return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-parameters",
				                   "The material no longer exposes the expected PBR parameter.", Descriptor.StableIdentity);
			const auto &Role = Roles[static_cast<uint32>(Owner.Role)];
			const auto *Sample = Role.Sample ? &*Role.Sample : nullptr;
			// Instance opacity uses base-color alpha, while editable imports use
			// the derived red-channel mask. Alpha is unaffected by the source's sRGB view.
			if (Instance && Owner.Role == EMaterialProperty::MP_Opacity &&
			    Sample)
				Sample = &*Roles[0].Sample;
			FMaterialParameterValue Value;
			if (Instance && Owner.Kind != Kind::Value && !Sample)
				Value = StandardDefinition->Value;
			else if (Owner.Kind == Kind::Texture)
			{
				auto *Texture = FindOutput(Sample->ResourceIdentity);
				require(Texture && Cast<DTexture2D>(Texture->Candidate));
				Value = FMaterialParameterValue::MakeTexture(
				    Cast<DTexture2D>(Texture->Candidate), ESamplerSourceMode::FromTextureAsset,
				    Definition->Value.GetTexture().TextureFallback);
			}
			else
			{
				const auto Literal =
				    Owner.Kind == Kind::Value
				        ? (Instance &&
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
				return Fail(EImportDiagnosticCategory::ValidationFailure,
				                   "scene-material-parameters", Applied.error(),
				                   Descriptor.StableIdentity);
			}
		}
		const auto& Source = Data.RootSource();
		FAssetImportDataState ImportState;
		ImportState.SourceData.Sources.push_back({.Role = "source",
			.DisplayLabel = std::filesystem::path(Source.SourcePath).filename().generic_string(),
			.Hint = Source.SourcePath, .HintBase = ESourceHintBase::Absolute,
			.ContentHashLow = Source.ContentHash.HashLow, .ContentHashHigh = Source.ContentHash.HashHigh,
			.ByteCount = Source.ByteCount});
		if (const auto Validation = ImportState.Validate(); !Validation)
			return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-parameters",
				FormatAssetImportDataError(Validation.error()), Descriptor.StableIdentity);
		auto* ImportData = NewObject<DSceneAssetImportData>(Material, "AssetImportData");
		if (!ImportData || !Material->SetAssetImportData(*ImportData))
		{
			return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-parameters",
			    "Scene material import data could not be attached.", Descriptor.StableIdentity);
		}
		ImportData->SourceIdentity = Source.SourcePath;
		ImportData->OutputIdentity = Descriptor.StableIdentity;
		ImportData->SetState(std::move(ImportState));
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
					return Fail(EImportDiagnosticCategory::MissingDependency,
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
		return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-validation",
		                   Error.empty() ? "Scene candidate has no validated runtime data."
		                                 : std::move(Error),
		                   Descriptor.StableIdentity);
	}
}

auto FSceneImportState::Fail(EImportDiagnosticCategory Category, std::string Phase, std::string Message,
	std::string OutputIdentity) -> void
{
	AddError(Report, Category, std::move(Phase), std::move(Message), std::move(OutputIdentity));
	Stage = EStage::Cleanup;
}

auto FSceneImportState::StartCompilation(FAssetImportProgress& Progress) -> void
{
	Progress = {EAssetImportPhase::Compiling, "Compiling materials"};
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
			return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-compile",
				"Private material candidate could not be compiled.");
		Materials.push_back(Material);
	}
	for (auto* Material : Materials)
		if (Material->GetMaterialCompileStatus().HasScheduledEdits()) RequestMaterialRecompile(*Material);
	Stage = EStage::Compile;
}

auto FSceneImportState::ValidateCompiledMaterials() -> void
{
	for (auto *Object : Materials)
		if (auto *Material = Cast<DMaterial>(Object))
			Material->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
	for (auto* Material : Materials)
	{
		if (Material->GetMaterialCompileStatus().IsCurrent() && Material->GetGameThreadShaderMap())
			continue;
		const auto Diagnostics = Material->GetMaterialCompileDiagnostics();
		const std::string Message =
		    Diagnostics.empty()
		        ? std::format("Scene material variant is not ready: {} (state {}).",
		                      Material->GetObjectPath(),
		                      static_cast<uint32>(Material->GetMaterialCompileStatus().State))
		        : Diagnostics.front().Message;
		return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-compile", Message);
	}
	for (const auto& Output : Prepared)
		if (!Output.Descriptor->bExistingMaterialMapping) Pairs.push_back({nullptr, Output.Package});
	Stage = EStage::Publish;
}

auto FSceneImportState::Publish(FAssetImportProgress& Progress) -> void
{
	for (const auto& Output : Prepared)
	{
		const auto& Descriptor = *Output.Descriptor;
		if (Descriptor.bExistingMaterialMapping)
		{
			auto* Package = FindResidentPackage(Output.AssetPath);
			auto* Material = Descriptor.PreservedMaterial.Get();
			if (!Material || !Package || Package->FindTopLevelAsset(FName(Descriptor.MappedName)) != Material)
				return Fail(EImportDiagnosticCategory::Collision, "asset-mapping",
					std::format("Mapped material changed after preflight: {}", Output.AssetPath.ToString()),
					Descriptor.StableIdentity);
		}
		else if (const auto Destination = InspectAssetDestination(Output.AssetPath.ToString()); !Destination)
			return Fail(EImportDiagnosticCategory::Collision, "scene-publication",
				std::format("{}: {}", Output.AssetPath.ToString(), FormatAssetDestinationValidation(Destination)),
				Descriptor.StableIdentity);
	}
	if (!Pairs.empty())
	{
		Progress = {EAssetImportPhase::Applying, "Applying imported assets"};
		auto Transaction = std::make_unique<FObjectGraphReplacement>();
		const std::array Participants{MakeMaterialReferenceReplacementParticipant()};
		if (const auto Admission = Transaction->Prepare(Pairs, Participants); !Admission)
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-apply", ToString(Admission.error()));
		if (const auto Applied = Transaction->TryCommit(); !Applied)
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-apply", ToString(Applied.error()));
		Publication = std::move(Transaction);
	}
	Stage = SaveArgs ? EStage::Save : EStage::Cleanup;
	Report.bSucceeded = true;
	for (const auto& Pair : Pairs)
	{
		Pair.Prepared->MarkDirty();
		const auto& Path = Pair.Prepared->GetPackagePathIdentity();
		Report.ImportedPackages.push_back(Path);
		std::ranges::find(Report.Outputs, Path, &FImportOutputSummary::AssetPath)->State = EImportOutputState::Imported;
	}
}

auto FSceneImportState::AdvanceSave(FAssetImportProgress& Progress, bool bCanceled) -> void
{
	if (!Report.SaveResult) Report.SaveResult.emplace();
	auto& Batch = *Report.SaveResult;
	const size_t Index = Batch.SavedPackages.size();
	if (Index == Pairs.size())
	{
		Stage = EStage::Cleanup;
		return;
	}
	auto* Package = Pairs[Index].Prepared;
	if (SaveTask.IsValid())
	{
		if (!SaveTask.IsCompleted()) return;
		Batch.Result = SaveTask.GetResult();
		SaveTask = {};
	}
	else
	{
		Progress = {EAssetImportPhase::Saving, Package->GetPackagePath(), Index, Pairs.size()};
		if (!bCanceled)
		{
			SaveTask = SavePackageAsync(Package, *SaveArgs);
			return;
		}
		Batch.Result = {.Error = UnifiedError::FError{AssetWriteErrors::Cancelled, "Save was cancelled after importing assets."}};
	}
	if (!Batch.Result)
	{
		Batch.FailedPackage = Package->GetPackagePathIdentity();
		const std::string_view Disposition = Batch.Result.State == EPackageWriteState::Committed || Batch.Result.State == EPackageWriteState::NotCommitted ? ""
			: "Current package files may have changed; inspect recovery details. ";
		Report.Message = std::format("Import complete; saved {} of {} packages; save failed for {}: {}{}",
			Batch.SavedPackages.size(), Pairs.size(), Batch.FailedPackage.ToString(), Disposition,
			Batch.Result.Error ? Batch.Result.Error->ToString() : std::string{});
		Report.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Error,
			.Category = EImportDiagnosticCategory::PersistenceFailure, .Phase = "scene-save",
			.Message = Report.Message});
		Stage = EStage::Cleanup;
		return;
	}
	Batch.SavedPackages.push_back(Package->GetPackagePathIdentity());
}

auto FSceneImportState::BeginCleanup(FAssetImportProgress& Progress) -> void
{
	Progress = {EAssetImportPhase::Finishing, "Releasing import resources"};
	for (const auto& Output : Prepared)
		if (Output.Package && IsValid(Output.Package) && Output.Package->IsGraphPrivate())
			CleanupObjects.push_back(Output.Candidate);
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(CleanupObjects);
	Stage = EStage::Finish;
}

auto FSceneImportState::Finish() -> FCompletion
{
	std::vector<TStrongObjectPtr<DObject>> OutputOwners;
	for (const auto& Output : Prepared)
		if (Output.Package && IsValid(Output.Candidate) && !Output.Package->IsGraphPrivate()
			&& std::ranges::contains(Report.ImportedPackages, Output.AssetPath))
			OutputOwners.emplace_back(Output.Candidate);
	Abandon(Prepared, CleanupObjects);
	Prepared.clear();
	Data = {};
	Input = {};
	if (!Report || (Report.SaveResult && !*Report.SaveResult))
		FFeedbackContext::Get().Error(Report.Message);
	return {std::move(Report), std::move(OutputOwners)};
}

auto FSceneImportState::Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled, bool bBlockingWait) -> std::optional<FCompletion>
{
	ProcessThreadUntilIdle();
	FAssetCompilingManager::Get().ProcessAsyncTasks(false);
	try
	{
		// A worker owns the report and candidates until joined, even after cancellation.
		if (PreparationTask.IsValid())
		{
			if (Stage == EStage::Build) Progress.Completed = BuiltCount.load();
			if (!PreparationTask.IsCompleted()) return std::nullopt;
			if (!ReceivePreparation()) Stage = EStage::Cleanup;
		}

		while (Stage != EStage::Finish)
		{
			// Once published, cancellation applies only to the remaining saves.
			if (bCanceled && Stage != EStage::Save && Stage != EStage::Cleanup)
			{
				const char* Phase = "scene-prepare";
				if (Stage == EStage::Source) Phase = "scene-request";
				else if (Stage == EStage::Build) Phase = "scene-build";
				else if (Stage == EStage::Compile || Stage == EStage::Publish) Phase = "scene-publication";
				Fail(EImportDiagnosticCategory::Canceled, Phase, "Scene import canceled.");
			}
			if (Publication)
			{
				if (!Publication->Retire()) return std::nullopt;
				Publication.reset();
			}
			switch (Stage)
			{
			case EStage::Source:
				if (Input.SourceFile.empty() || !Input.Settings.Validate())
					Fail(EImportDiagnosticCategory::InvalidRequest, "scene-request", "Scene import request is invalid.");
				else if (!Data.Document)
				{
					Progress = Input.Document
						? FAssetImportProgress{EAssetImportPhase::Building, "Planning scene outputs"}
						: FAssetImportProgress{EAssetImportPhase::Reading, "Reading scene and dependencies"};
					LaunchPreparation("Scene.PrepareSource", [this, &bCanceled] {
						return Input.Prepare(DestinationDirectory, Data, Report, bCanceled);
					});
					return std::nullopt;
				}
				else StartBuild(Progress, bCanceled);
				if (PreparationTask.IsValid()) return std::nullopt;
				break;
			case EStage::Build:
				// ResolveOutputs rejects an empty plan. BuildProducts prepares every output.
				Progress = {EAssetImportPhase::Preparing, "Preparing assets", 0, Prepared.size()};
				Stage = EStage::CreateCandidates;
				UpdateOutputProgress(Progress);
				return std::nullopt;
			case EStage::CreateCandidates:
			case EStage::BindDependencies:
				if (Stage == EStage::CreateCandidates) MaterializeOutput(Prepared[OutputIndex]);
				else BindOutputDependencies(Prepared[OutputIndex]);
				if (Stage == EStage::Cleanup) break;
				++OutputIndex;
				if (OutputIndex == Prepared.size() && Stage == EStage::BindDependencies)
				{
					StartCompilation(Progress);
					if (Stage == EStage::Cleanup) break;
					return std::nullopt;
				}
				if (OutputIndex == Prepared.size())
				{
					OutputIndex = 0;
					Stage = EStage::BindDependencies;
				}
				UpdateOutputProgress(Progress);
				return std::nullopt;
			case EStage::Compile:
				Progress.Total = Materials.size();
				Progress.Completed = std::ranges::count_if(Materials, [](const auto* Material) {
					return !HasPendingMaterialCompilation(*Material);
				});
				if (Progress.Completed != Progress.Total) return std::nullopt;
				ValidateCompiledMaterials();
				break;
			case EStage::Publish:
				if (Pairs.empty() || !FObjectGraphReplacement::IsActive()) Publish(Progress);
				else if (bBlockingWait)
					Fail(EImportDiagnosticCategory::CandidateFailure, "scene-publication",
						"A synchronous import cannot wait for another active asset publication. Retry after it completes.");
				else
				{
					Progress = {EAssetImportPhase::Applying, "Waiting for another asset publication"};
					return std::nullopt;
				}
				break;
			case EStage::Save:
				AdvanceSave(Progress, bCanceled);
				if (SaveTask.IsValid()) return std::nullopt;
				break;
			case EStage::Cleanup:
				BeginCleanup(Progress);
				break;
			case EStage::Finish:
				break;
			}
		}
	}
	catch (const std::exception& Error)
	{
		Fail(EImportDiagnosticCategory::CandidateFailure, "scene-task", Error.what());
	}
	catch (...)
	{
		Fail(EImportDiagnosticCategory::CandidateFailure, "scene-task", "Scene task failed.");
	}
	if (Stage != EStage::Finish || MaterialWorkPending(CleanupObjects)) return std::nullopt;
	return Finish();
}

struct FScenePreviewState
{
	FPreparedSceneImport Input;
	FPackagePath Destination;
	FAssetImportPlan Data;
	struct FPreparation
	{
		bool bPrepared = false;
		FAssetImportReport Report;
	};
	Tasks::TTask<FPreparation> Worker;
};

FSceneImportPreview::FSceneImportPreview(std::string SourceFile, FPackagePath Destination,
	FStaticMeshImportSettings Settings, FAssetImportOptions Options) : Impl(std::make_unique<FScenePreviewState>())
{
	Impl->Input = {.SourceFile = std::move(SourceFile), .Settings = std::move(Settings), .ImportOptions = std::move(Options)};
	Impl->Destination = std::move(Destination);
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
	if (IsDone()) return;
	if (IsCanceled() && (!Impl->Worker.IsValid() || Impl->Worker.IsCompleted()))
	{
		AddError(Result, EImportDiagnosticCategory::Canceled, "asset-preview", "Asset import preview canceled.");
		Progress = {EAssetImportPhase::Completed, Result.Message};
		return;
	}
	if (Progress.Phase != EAssetImportPhase::Reading) return;
	if (!Impl->Worker.IsValid())
	{
		if (Impl->Input.SourceFile.empty() || !Impl->Destination.IsValid() || !Impl->Input.Settings.Validate())
		{
			AddError(Result, EImportDiagnosticCategory::InvalidRequest, "asset-preview", "Scene import request is invalid.");
			Progress = {EAssetImportPhase::Completed, Result.Message};
			return;
		}
		Impl->Worker = Tasks::Launch("Scene.ImportPreview", [this] {
			FScenePreviewState::FPreparation Preparation;
			auto& Prepared = Preparation.Report;
			try
			{
				Preparation.bPrepared = Impl->Input.Prepare(Impl->Destination, Impl->Data, Prepared, bCanceled);
			}
			catch (const std::exception& Error) { Prepared.Message = Error.what(); }
			catch (...) { Prepared.Message = "Scene preview preparation failed."; }
			return Preparation;
		});
	}
	if (!Impl->Worker.IsCompleted()) return;
	auto Preparation = std::move(Impl->Worker.GetResult());
	Result = std::move(Preparation.Report);
	Impl->Worker = {};
	if (!Preparation.bPrepared)
		Progress = {EAssetImportPhase::Completed, Result.Message};
	else Progress = {EAssetImportPhase::Ready, "Configure asset outputs"};
}

auto FSceneImportPreview::GetSourceMeshes() const -> std::vector<FAssetImportSourceMesh>
{
	std::vector<FAssetImportSourceMesh> Result;
	if (Progress.Phase == EAssetImportPhase::Ready)
		for (uint32 Index = 0; Index < Impl->Data.Document->Meshes.size(); ++Index)
		{
			const auto& Mesh = Impl->Data.Document->Meshes[Index];
			Result.push_back({Index, Mesh.SourceName, static_cast<uint32>(Mesh.Primitives.size()),
				std::ranges::contains(Impl->Data.SelectedMeshes, Index)});
		}
	return Result;
}
auto FSceneImportPreview::GetSourceScenes() const -> std::vector<FAssetImportSourceScene>
{
	std::vector<FAssetImportSourceScene> Result;
	if (Progress.Phase == EAssetImportPhase::Ready)
		for (uint32 Index = 0; Index < Impl->Data.Document->Scenes.size(); ++Index)
			Result.push_back({Index, Impl->Data.Document->Scenes[Index].SourceName,
				Index == Impl->Data.Document->DefaultSceneIndex});
	return Result;
}
auto FSceneImportPreview::IsReady() const -> bool
{
	return Progress.Phase == EAssetImportPhase::Ready && !IsCanceled();
}

auto FSceneImportPreview::SetOptions(FAssetImportOptions Options) -> bool
{
	if (!IsReady()) return false;
	Impl->Input.ImportOptions = std::move(Options);
	Impl->Input.CombinedGeometry.reset();
	Progress = {EAssetImportPhase::Reading, "Resolving selected resources"};
	return true;
}

auto FSceneImportPreview::PreviewOutputs(const FPackagePath& Destination,
	const FSceneMaterialImportOptions& Options, std::string_view DestinationName) -> FAssetImportPreview
{
	if (!IsReady()) return {.Message = "Import preparation is not ready."};
	if (!Destination.IsValid()) return {.Message = "Invalid import destination."};
	auto Data = Impl->Data;
	FAssetImportPreview Preview;
	FAssetImportReport Report;
	Report.Diagnostics = Result.Diagnostics;
	Report.Outputs = Result.Outputs;
	if (Destination != Impl->Destination)
	{
		const auto Prefix = Impl->Destination.ToString().size();
		for (auto& Output : Report.Outputs)
			if (!FPackagePath::TryCreate(Destination.ToString() + Output.AssetPath.ToString().substr(Prefix), Output.AssetPath))
				return {.Message = "Invalid import destination."};
	}
	const size_t FirstPlanningDiagnostic = Report.Diagnostics.size();
	Preview.bSucceeded = ResolveOutputs(Data, Report, Destination,
		Impl->Input.ImportOptions.bIncludeUnusedResources, Options, DestinationName);
	if (Preview.bSucceeded || std::ranges::contains(Report.Outputs, EImportOutputDisposition::Conflict, &FImportOutputSummary::Disposition))
	{
		const auto PlanningDiagnostics = std::span(Report.Diagnostics).subspan(FirstPlanningDiagnostic);
		Preview.Materials = MakeSceneMaterialPreview(Data, Report.Outputs, PlanningDiagnostics, Options);
	}
	Preview.Outputs = std::move(Report.Outputs);
	Preview.Diagnostics = std::move(Report.Diagnostics);
	Preview.Message = std::move(Report.Message);
	return Preview;
}

auto FSceneImportPreview::ConfigureTask(DAssetImportTask& Task, const FPackagePath& Destination,
	FSceneMaterialImportOptions Options) -> bool
{
	if (!Task.IsAsyncImportComplete() || !IsReady() || !Destination.IsValid()) return false;
	auto* SceneOptions = NewObject<DSceneImportOptions>(GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	SceneOptions->Prepared = std::make_shared<const FPreparedSceneImport>(Impl->Input);
	SceneOptions->Materials = std::move(Options);
	Task.Inputs.Filename = Impl->Input.SourceFile;
	Task.Inputs.DestinationPath = Destination.ToString();
	Task.Inputs.Options = SceneOptions;
	return true;
}

auto FSceneImportState::Accept(const FAssetImportInputs& Inputs) -> std::expected<std::unique_ptr<IAssetImportOperation>, std::string>
{
	FPackagePath Destination;
	if (!FPackagePath::TryCreate(Inputs.DestinationPath, Destination))
		return std::unexpected("The scene destination is invalid.");
	auto* Options = Cast<DSceneImportOptions>(Inputs.Options.Get());
	if (Inputs.Options && !Options)
		return std::unexpected("Scene import requires scene import options.");
	auto State = std::make_unique<FSceneImportState>();
	if (Options && Options->Prepared)
	{
		if (Options->Prepared->SourceFile != Inputs.Filename)
			return std::unexpected("The prepared scene belongs to another source.");
		State->Input = *Options->Prepared;
	}
	else State->Input = {.SourceFile = Inputs.Filename,
		.Settings = Options ? Options->MeshSettings : FStaticMeshImportSettings::MakeYUpNegativeZForward(),
		.ImportOptions = Options ? Options->Assets : FAssetImportOptions{}};
	State->DestinationDirectory = std::move(Destination);
	State->DestinationName = Inputs.DestinationName;
	if (Options) State->MaterialOptions = Options->Materials;
	if (Inputs.bSave) State->SaveArgs.emplace();
	return State;
}

auto MakeSceneImportAdapter() -> std::unique_ptr<FAssetImportAdapterRegistration>
{
	return std::make_unique<FAssetImportAdapterRegistration>(
		[](const FAssetImportInputs& Inputs, bool Scene) {
			return !Inputs.Factory && IsOneTimeModelSource(Inputs.Filename)
				&& (Scene || !Inputs.Options || Cast<DSceneImportOptions>(Inputs.Options.Get()));
		},
		FSceneImportState::Accept);
}

} // namespace Durin::AssetForge::Builtins

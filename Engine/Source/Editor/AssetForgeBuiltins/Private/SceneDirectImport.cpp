#include "Misc/FeedbackContext.h"
#include "Profiling/Profiling.h"
#include "Texture2DPreparation.h"
#include "TextureSourceImport.h"
#include "DObject/StrongObjectPtr.h"
#include "Asset/Load.h"
#include "Physics/BodySetup.h"
#include "Physics/PhysicsMeshCompilation.h"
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
#include "Asset/PackageSaveBatch.h"
#include "Asset/SourceHint.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Asset/AssetBuildTask.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "SceneImportInternal.h"
#include "ImportedSceneInternal.h"
#include "Math/TransformDecomposition.h"
#include "Import/AssetDestinationValidation.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"

namespace Durin::AssetForge::Builtins
{
struct FSceneMeshBuildProduct
{
	FStaticMeshSource Source;
	std::vector<FMeshMaterialSlotDefinition> MaterialSlots;
	std::vector<size_t> MaterialOutputs;
	std::unique_ptr<FStaticMeshRenderData> RenderData;
};

namespace
{
auto AddError(FAssetImportReport &Result, EImportDiagnosticCategory Category, std::string Phase,
              std::string Message, FSceneOutputData* Output = nullptr) -> void
{
	if (Output) Output->Summary.State = EImportOutputState::Failed;
	Result.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Error,
	                              .Category = Category,
	                              .Phase = std::move(Phase),
	                              .OutputIdentity = Output ? Output->Summary.StableIdentity : std::string{},
	                              .Message = Message});
	Result.Message = std::move(Message);
}

auto Abandon(std::span<DObject* const> Objects) -> void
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
	for (auto* Object : Objects)
		MarkObjectHierarchyAsGarbage(Object->GetPackage());
}

template <typename T>
auto ConstructSceneCandidate(const FTopLevelAssetPath& AssetPath, TStrongObjectPtr<DObject>& Asset, std::string& OutError) -> bool
{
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
	auto* Candidate = Cast<T>(Object);
	if (!Candidate || Package->FindTopLevelAsset(Candidate->GetFName()) != Candidate)
	{
		MarkObjectHierarchyAsGarbage(Package);
		RequestGarbageCollection();
		OutError = "The scene candidate could not be registered as a top-level asset.";
		return false;
	}
	Asset.Reset(Object);
	return true;
}

auto CreateCandidate(FSceneOutputData &Output, std::string &OutError) -> bool
{
	FTopLevelAssetPath AssetPath;
	const auto& Path = Output.Summary.AssetPath;
	if (!FTopLevelAssetPath::TryCreate(Path, Path.GetPackageName(), AssetPath))
	{
		OutError = "The scene output top-level asset path is invalid.";
		return false;
	}
	switch (Output.Kind)
	{
	case ESceneOutputKind::StaticMesh:
		return ConstructSceneCandidate<DStaticMesh>(AssetPath, Output.Asset, OutError);
	case ESceneOutputKind::MaterialParent:
	case ESceneOutputKind::Material:
		return ConstructSceneCandidate<DMaterial>(AssetPath, Output.Asset, OutError);
	case ESceneOutputKind::MaterialInstance:
		return ConstructSceneCandidate<DMaterialInstanceConstant>(AssetPath, Output.Asset, OutError);
	case ESceneOutputKind::Texture2D:
		return ConstructSceneCandidate<DTexture2D>(AssetPath, Output.Asset, OutError);
	}
	OutError = "Unknown scene output kind.";
	return false;
}

auto ValidateCandidate(DObject* Asset) -> bool
{
	if (const auto* Mesh = Cast<DStaticMesh>(Asset)) return Mesh->GetRenderData() != nullptr;
	if (const auto* Texture = Cast<DTexture2D>(Asset)) return Texture->HasPlatformData();
	return Cast<DMaterialInterface>(Asset) != nullptr;
}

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
	auto PrepareSource(const std::atomic<bool>& bCanceled) -> bool
	{
		const bool FromPreview = Input.Document != nullptr;
		if (!Input.Prepare(DestinationDirectory, Data, Report, bCanceled)) return false;
		if (!FromPreview) return true;
		for (const auto& Source : Data.Document->Dependencies)
		{
			if (bCanceled)
			{
				AddError(Report, EImportDiagnosticCategory::Canceled, "scene-source", "Scene import canceled.");
				return false;
			}
			// Each texture worker checks the bytes it actually decodes.
			if (Source.Role == EImportedDependencyRole::Image) continue;
			const auto Hash = FFileHelper::HashFileXx128(Source.SourcePath);
			if (Hash && *Hash == Source.ContentHash) continue;
			AddError(Report, EImportDiagnosticCategory::InvalidSource, "scene-source",
				"Scene input changed after preview: " + Source.SourcePath);
			return false;
		}
		return true;
	}
	FPackagePath DestinationDirectory;
	std::string DestinationName;
	FSceneMaterialImportOptions MaterialOptions;
	std::optional<FAssetPackageSaveArgs> SaveArgs;
	struct FNode
	{
		std::vector<size_t> Dependencies;
		std::vector<size_t> Consumers;
		size_t Pending = 0;
		std::unique_ptr<FAssetBuildTask> Build;
		std::expected<void, std::string> Result;
	};
	std::vector<FNode> Nodes;
	std::unordered_map<uint32, size_t> MaterialRows;
	std::deque<size_t> ReadyBuilds, ReadyBindings, ReadyMaterials;
	std::vector<size_t> Building, Compiling, PublishedRows;
	size_t Completed = 0;
	bool HadFailure = false;
	Tasks::TTask<std::expected<bool, std::exception_ptr>> PreparationTask;
	enum class EStage { Source, Produce, Save, Cleanup, Finish };
	EStage Stage = EStage::Source;
	FAssetImportReport Report;
	std::unique_ptr<FAssetSaveBatch> SaveBatch;
	std::vector<DObject*> CleanupObjects;

	static auto Accept(const FAssetImportInputs& Inputs) -> std::expected<std::unique_ptr<IAssetImportOperation>, std::string>;
	auto Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> std::optional<FCompletion> override;
	~FSceneImportState() override
	{
		if (PreparationTask.IsValid()) PreparationTask.Wait();
		for (auto Row : Building) Nodes[Row].Build.reset();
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

	auto StartProduction(FAssetImportProgress& Progress) -> void;
	auto Queue(size_t Row) -> void;
	auto BuildProduct(size_t Row, const std::atomic<bool>& bCanceled) -> std::expected<void, std::string>;
	auto MaterializeOutput(FSceneOutputData& Output) -> void;
	auto CheckBindings(size_t Row) -> bool;
	auto Complete(size_t Row) -> void;
	auto Produce(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> void;
	auto Publish(FSceneOutputData& Output) -> void;
	auto AdvanceSave(FAssetImportProgress& Progress, bool bCanceled) -> void;
	auto BeginCleanup(FAssetImportProgress& Progress) -> void;
	auto Finish() -> FCompletion;
	auto Fail(EImportDiagnosticCategory Category, std::string Phase, std::string Message,
		FSceneOutputData* Output = nullptr) -> void;
};

static auto ResolveOutputs(FAssetImportPlan& Data, FAssetImportReport& Result,
	const FPackagePath& DestinationDirectory, bool bIncludeUnusedResources,
	const FSceneMaterialImportOptions& MaterialOptions, std::string_view DestinationName,
	std::unordered_set<FPackagePath>& Destinations) -> bool
{
	if (!DestinationName.empty())
	{
		const auto Mesh = std::ranges::find(Data.Outputs, ESceneOutputKind::StaticMesh, &FSceneOutputData::Kind);
		FPackagePath Path;
		FTopLevelAssetPath Identity;
		if (std::ranges::count(Data.Outputs, ESceneOutputKind::StaticMesh, &FSceneOutputData::Kind) != 1
			|| !FPackagePath::TryCreate(std::format("{}/Meshes/{}", DestinationDirectory.ToString(), DestinationName), Path)
			|| !FTopLevelAssetPath::TryCreate(Path, DestinationName, Identity))
		{
			AddError(Result, EImportDiagnosticCategory::InvalidRequest, "asset-preview",
				"An explicit scene destination name requires one mesh and a valid name.");
			return false;
		}
		Mesh->Summary.AssetPath = std::move(Path);
	}
	const auto Directory = InspectContentDirectory(DestinationDirectory.ToString());
	if (!Directory) { Result.Message = FormatContentDirectoryValidation(Directory); return false; }
	if (!ConfigureSceneMaterials(Data, Result, DestinationDirectory, MaterialOptions, bIncludeUnusedResources)) return false;
	if (Data.Outputs.empty()) { Result.Message = "No asset outputs are selected."; return false; }
	bool bValid = true;
	for (auto& Output : Data.Outputs)
	{
		auto& Summary = Output.Summary;
		if (Summary.Disposition == EImportOutputDisposition::Preserve) continue;
		std::string Error;
		const auto Destination = InspectAssetDestination(Summary.AssetPath.ToString());
		if (auto Ready = Destination.CheckNewPackage(); !Ready) Error = Ready.error();
		if (!Destinations.insert(Summary.AssetPath).second) Error = "Two outputs resolve to the same destination.";
		if (!Error.empty())
		{
			bValid = false;
			RecordOutputConflict(Result, Summary, EImportDiagnosticCategory::Collision,
				std::format("{}: {}", Summary.AssetPath.ToString(), Error), "root");
		}
	}
	return bValid;
}

auto FSceneImportState::StartProduction(FAssetImportProgress& Progress) -> void
{
	std::unordered_set<FPackagePath> Destinations;
	if (!ResolveOutputs(Data, Report, DestinationDirectory, Input.ImportOptions.bIncludeUnusedResources,
		MaterialOptions, DestinationName, Destinations))
	{
		Stage = EStage::Cleanup;
		return;
	}

	if (auto Conflict = ClaimDestinations(std::move(Destinations)))
		return Fail(EImportDiagnosticCategory::Collision, "asset-preflight",
			"Destination is reserved: " + Conflict->ToString());
	Nodes = std::vector<FNode>(Data.Outputs.size());
	std::unordered_map<std::string_view, size_t> TextureRows;
	for (size_t Row = 0; Row < Nodes.size(); ++Row)
	{
		auto& Output = Data.Outputs[Row];
		const auto& Summary = Output.Summary;
		if (Output.Kind == ESceneOutputKind::Texture2D)
			TextureRows.emplace(Summary.StableIdentity, Row);
		else if (IsSceneMaterial(Output.Kind) && Output.Kind != ESceneOutputKind::MaterialParent)
			MaterialRows.emplace(Output.SourceIndex, Row);
	}

	// Meshes depend only on their selected material slots. Instances also depend on
	// their generated parent. Filtering is complete at this point.
	for (size_t Row = 0; Row < Nodes.size(); ++Row)
	{
		auto& Output = Data.Outputs[Row];
		auto& Node = Nodes[Row];
		for (auto& Binding : Output.TextureBindings)
		{
			Binding.TextureOutput = TextureRows.at(Binding.TextureIdentity);
			Node.Dependencies.push_back(Binding.TextureOutput);
		}
		if (Output.ParentOutput) Node.Dependencies.push_back(*Output.ParentOutput);
		for (auto Index : Output.MaterialIndices) Node.Dependencies.push_back(MaterialRows.at(Index));
		for (auto Dependency : Node.Dependencies) Nodes[Dependency].Consumers.push_back(Row);
		Node.Pending = Node.Dependencies.size();
		if (!Node.Pending) Queue(Row);
	}
	Progress = {EAssetImportPhase::Preparing, "Producing scene assets", 0, Nodes.size()};
	Stage = EStage::Produce;
}

auto FSceneImportState::Queue(size_t Row) -> void
{
	const auto& Output = Data.Outputs[Row];
	if (Output.Asset) ReadyBindings.push_back(Row);
	else if (IsSceneMaterial(Output.Kind)) ReadyMaterials.push_back(Row);
	else ReadyBuilds.push_back(Row);
}

auto FSceneImportState::BuildProduct(size_t Row, const std::atomic<bool>& bCanceled)
	-> std::expected<void, std::string>
{
	DURIN_PROFILE_CPU_ZONE_NAMED("Scene.Import.BuildProduct");
	const TGuardValue CancellationScope(Private::GSceneImportCancellation, &bCanceled);
	auto& Output = Data.Outputs[Row];
	if (Output.Kind == ESceneOutputKind::Texture2D)
	{
		auto Product = BuildSceneImportTextureProduct(Data, Output, bCanceled);
		if (!Product) return std::unexpected(std::move(Product.error().Message));
		Output.Texture = std::make_shared<FSceneTextureBuildProduct>(std::move(*Product));
		return {};
	}
	auto Geometry = Input.ImportOptions.MeshMode == EAssetImportMeshMode::Combined
		? ExpandImportedDocument(*Data.Document, Input.ImportOptions.SelectedScenes, Input.ImportOptions.SelectedMeshes)
		: SelectImportedMeshResource(*Data.Document, Output.SourceIndex);
	if (!Geometry) return std::unexpected(std::move(Geometry.error()));
	if (auto Applied = Output.MeshTransform.ApplyToGeometry(*Geometry); !Applied) return Applied;
	Output.Mesh = std::make_shared<FSceneMeshBuildProduct>();
	auto& Product = *Output.Mesh;
	Product.MaterialSlots = ReconcileStaticMeshMaterialSlots({}, Geometry->PolygonGroups);
	if (Input.ImportOptions.bCreateMaterials)
		for (const auto& Slot : Product.MaterialSlots)
		{
			const auto Index = Input.ImportOptions.MeshMode == EAssetImportMeshMode::Combined
				? Slot.SourceMaterialIndex : Data.Document->Meshes[Output.SourceIndex].MaterialIndex(Slot.SourceMaterialIndex);
			Product.MaterialOutputs.push_back(MaterialRows.at(Index));
		}
	if (auto Initialized = Product.Source.Initialize(std::move(*Geometry)); !Initialized)
		return std::unexpected(FormatStaticMeshSourceError(Initialized.error()));
	if (bCanceled) return std::unexpected("Scene mesh build cancelled.");
	FStaticMeshBuildRequest Request{.Settings = MakeStaticMeshBuildSettings(Product.MaterialSlots),
		.Source = Product.Source};
	auto Outcome = BuildStaticMeshRenderData(std::move(Request));
	if (!Outcome) return std::unexpected(Outcome.error());
	Product.RenderData = std::move(*Outcome);
	return {};
}

auto FSceneImportState::Complete(size_t Row) -> void
{
	auto& Output = Data.Outputs[Row];
	++Completed;
	if (Output.Summary.State == EImportOutputState::Imported)
	{
		PublishedRows.push_back(Row);
		Report.ImportedPackages.push_back(Output.Summary.AssetPath);
	}
	for (size_t Consumer : Nodes[Row].Consumers)
	{
		auto& Next = Data.Outputs[Consumer];
		if (Next.Summary.State == EImportOutputState::Blocked) continue;
		if (Output.Summary.State == EImportOutputState::Failed || Output.Summary.State == EImportOutputState::Blocked)
		{
			Next.Summary.State = EImportOutputState::Blocked;
			Complete(Consumer);
		}
		else if (!--Nodes[Consumer].Pending) Queue(Consumer);
	}
}

auto FSceneImportState::CheckBindings(size_t Row) -> bool
{
	auto& Output = Data.Outputs[Row];
	const auto Valid = [&](const FSceneOutputData& Dependency) {
		auto* Asset = Dependency.Asset.Get();
		const auto& Summary = Dependency.Summary;
		auto* Package = FindResidentPackage(Summary.AssetPath);
		if (!IsValid(Asset) || !Package || Package->FindTopLevelAsset(Asset->GetFName()) != Asset) return false;
		return Asset->GetFName() == FName(Summary.GetAssetName());
	};
	if (Output.Parent && (!IsValid(Output.Parent.Get()) || Output.Parent->GetPackage()->IsGraphPrivate()
		|| Output.Parent->GetPackage()->FindTopLevelAsset(Output.Parent->GetFName()) != Output.Parent.Get()))
		return false;
	if (Output.Asset && !Output.Asset->GetPackage()->IsGraphPrivate() && !Valid(Output)) return false;
	return std::ranges::all_of(Nodes[Row].Dependencies, [&](size_t Index) { return Valid(Data.Outputs[Index]); });
}

auto FSceneImportState::MaterializeOutput(FSceneOutputData& Output) -> void
{
	DURIN_PROFILE_CPU_ZONE_NAMED("Scene.Import.MaterializeOutput");
	std::string Error;
	if (!CreateCandidate(Output, Error))
		return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization", std::move(Error), &Output);

	if (Output.Kind == ESceneOutputKind::Texture2D)
	{
		auto Failed = [&](std::string Message) {
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
			            std::move(Message), &Output);
		};
		auto Product = std::move(Output.Texture);
		auto& TextureInput = Product->Input;
		auto PackagePath = TexturePackageFilename(*Output.Asset->GetPackage());
		if (!PackagePath) return Failed(std::move(PackagePath.error()));
		auto Hint = MakeSourceHint(TextureInput.Filename, *PackagePath);
		if (!Hint) return Failed(FormatSourceHintError(Hint.error()));
		if (!Product->PlatformData.IsValid()) return Failed("Texture platform data is invalid.");

		auto* Texture = Cast<DTexture2D>(Output.Asset.Get());
		auto* ImportData = NewObject<DSceneAssetImportData>(Texture, "AssetImportData");
		if (!ImportData) return Failed("Scene texture import data could not be published.");
		ImportData->SourceIdentity = Data.RootSource().SourcePath;
		ImportData->OutputIdentity = Output.Summary.StableIdentity;
		Texture->SetAssetImportData(*ImportData);
		auto State = MakeTexture2DImportState(TextureInput, std::move(*Hint));
		if (auto Applied = Texture->SetImportedSource(std::move(TextureInput.Source), Product->Settings, std::move(State)); !Applied)
			return Failed(std::move(Applied.error()));

		// The scene owns this private candidate and already built its platform data.
		Texture->Filter = Output.Filter;
		Texture->AddressX = Output.AddressX;
		Texture->AddressY = Output.AddressY;
		Texture->SetPlatformData(std::make_unique<FTexturePlatformData>(std::move(Product->PlatformData)));
		Texture->UpdateResource();
	}
	else if (Output.Kind == ESceneOutputKind::StaticMesh)
	{
		auto Product = std::move(Output.Mesh);
		auto *Mesh = Cast<DStaticMesh>(Output.Asset.Get());
		auto *ImportData = NewObject<DSceneAssetImportData>(Mesh, "AssetImportData");
		if (!ImportData)
		{
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
			    "Scene mesh import data could not be created.", &Output);
		}
		ImportData->SourceIdentity = Data.RootSource().SourcePath;
		ImportData->OutputIdentity = Output.Summary.StableIdentity;
		for (size_t I = 0; I < Product->MaterialOutputs.size(); ++I)
		{
			const auto& Material = Data.Outputs[Product->MaterialOutputs[I]];
			Product->MaterialSlots[I].DefaultMaterial = Cast<DMaterialInterface>(Material.Asset.Get());
		}
		if (const auto Applied = CommitStaticMeshBuild(
		        *Mesh, std::move(Product->RenderData), Product->Source, CaptureStaticMeshReconciliation(*Mesh), true,
		        ImportData, &Product->MaterialSlots);
		    !Applied)
		{
			return Fail(EImportDiagnosticCategory::CandidateFailure, "scene-materialization",
			    Applied.error(), &Output);
		}
	}
	else if (auto Applied = BuildSceneMaterial(Data, Output); !Applied)
	{
		auto& Error = Applied.error();
		return Fail(Error.Category, std::move(Error.Phase), std::move(Error.Message), &Output);
	}
	if (!ValidateCandidate(Output.Asset.Get()))
		return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-validation",
			"Scene candidate has no validated runtime data.", &Output);

}

auto FSceneImportState::Fail(EImportDiagnosticCategory Category, std::string Phase, std::string Message,
	FSceneOutputData* Output) -> void
{
	AddError(Report, Category, std::move(Phase), std::move(Message), Output);
	HadFailure = true;
	if (!Output) Stage = EStage::Cleanup;
}

auto FSceneImportState::Produce(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> void
{
	using Clock = std::chrono::steady_clock;
	const auto Deadline = Clock::now() + std::chrono::milliseconds(2);
	while (!bCanceled && Completed < Nodes.size() && Clock::now() < Deadline)
	{
		while (!ReadyBuilds.empty() && Building.size() < 4)
		{
			const auto Row = ReadyBuilds.front();
			auto& Node = Nodes[Row];
			ReadyBuilds.pop_front();
			Node.Build = std::make_unique<FAssetBuildTask>(Data.Outputs[Row].BuildBytes, [this, Row, &bCanceled] {
				auto& Result = Nodes[Row].Result;
				try { Result = BuildProduct(Row, bCanceled); }
				catch (const std::exception& Error) { Result = std::unexpected(Error.what()); }
				catch (...) { Result = std::unexpected("Scene product construction failed."); }
			});
			Building.push_back(Row);
		}
		const auto Built = std::ranges::find_if(Building, [&](size_t Row) { return Nodes[Row].Build->IsCompleted(); });
		const auto Compiled = std::ranges::find_if(Compiling, [&](size_t Row) {
			return !HasPendingMaterialCompilation(*Cast<DMaterialInterface>(Data.Outputs[Row].Asset.Get()));
		});
		size_t Row;
		if (Compiled != Compiling.end())
		{
			Row = *Compiled;
			Compiling.erase(Compiled);
			auto& Output = Data.Outputs[Row];
			auto* Material = Cast<DMaterialInterface>(Output.Asset.Get());
			if (auto* Base = Cast<DMaterial>(Material)) Base->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
			if (!Material->GetMaterialCompileStatus().IsCurrent() || !Material->GetGameThreadShaderMap())
			{
				const auto Diagnostics = Material->GetMaterialCompileDiagnostics();
				Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-compile",
					Diagnostics.empty() ? "Material shader map is not current." : Diagnostics.front().Message, &Output);
			}
		}
		else if (!ReadyMaterials.empty() && Compiling.size() < 8)
		{
			Row = ReadyMaterials.front();
			ReadyMaterials.pop_front();
		}
		else if (!ReadyBindings.empty())
		{
			Row = ReadyBindings.front();
			ReadyBindings.pop_front();
		}
		else if (Built != Building.end())
		{
			Row = *Built;
			Building.erase(Built);
			auto& Node = Nodes[Row];
			Node.Build.reset();
			if (!Node.Result) Fail(EImportDiagnosticCategory::CandidateFailure, "scene-build", Node.Result.error(), &Data.Outputs[Row]);
		}
		else break;

		auto& Output = Data.Outputs[Row];
		auto& Summary = Output.Summary;
		Progress.Activity = Summary.AssetPath.ToString();
		if (Summary.State != EImportOutputState::Failed && !CheckBindings(Row))
			Fail(EImportDiagnosticCategory::Collision, "asset-mapping",
				"Dependency changed after preflight: " + Summary.AssetPath.ToString(), &Output);
		if (Summary.State == EImportOutputState::Unexecuted && !Output.Asset)
		{
			MaterializeOutput(Output);
			if (IsSceneMaterial(Output.Kind) && Summary.State != EImportOutputState::Failed)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Scene.Import.StartCompilation");
				auto* Material = Cast<DMaterialInterface>(Output.Asset.Get());
				const bool Accepted = Cast<DMaterial>(Material) ? Cast<DMaterial>(Material)->CompileEdits()
					: RequestMaterialRecompile(*Material);
				if (Accepted)
				{
					if (Material->GetMaterialCompileStatus().HasScheduledEdits()) RequestMaterialRecompile(*Material);
					Compiling.push_back(Row);
					continue;
				}
				Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-compile",
					"Private material candidate could not be compiled.", &Output);
			}
		}
		if (Summary.State == EImportOutputState::Unexecuted)
		{
			if (Summary.Disposition == EImportOutputDisposition::Preserve) Summary.State = EImportOutputState::Preserved;
			else Publish(Output);
		}
		Complete(Row);
	}

	Progress.Completed = Completed;
	Progress.Phase = Compiling.empty() ? EAssetImportPhase::Preparing : EAssetImportPhase::Compiling;
	if (Completed != Nodes.size()) return;
	Report.bSucceeded = !HadFailure;
	Stage = SaveArgs && Report ? EStage::Save : EStage::Cleanup;
}

auto FSceneImportState::Publish(FSceneOutputData& Output) -> void
{
	DURIN_PROFILE_CPU_ZONE_NAMED("Scene.Import.Publish");
	const auto& Path = Output.Summary.AssetPath;
	if (auto Ready = InspectAssetDestination(Path.GetView()).CheckNewPackage(); !Ready)
		return Fail(EImportDiagnosticCategory::Collision, "scene-publication",
			std::format("{}: {}", Path.ToString(), Ready.error()), &Output);
	auto* Package = Output.Asset->GetPackage();
	if (auto Published = PublishNewPackages(std::span{&Package, 1}); !Published)
		return Fail(Published.error().Is(PackagePublicationErrors::Occupied)
			? EImportDiagnosticCategory::Collision : EImportDiagnosticCategory::CandidateFailure,
			"scene-publication", Published.error().ToString(), &Output);
	Output.Summary.State = EImportOutputState::Imported;
}

auto FSceneImportState::AdvanceSave(FAssetImportProgress& Progress, bool bCanceled) -> void
{
	if (!SaveBatch)
	{
		std::vector<DPackage*> Packages;
		for (auto Row : PublishedRows)
		{
			auto* Package = Data.Outputs[Row].Asset->GetPackage();
			if (Package->IsDirty()) Packages.push_back(Package);
		}
		SaveBatch = std::make_unique<FAssetSaveBatch>(Packages, *SaveArgs);
		Progress = {EAssetImportPhase::Saving, "Saving imported packages", 0, Packages.size()};
	}
	if (bCanceled) SaveBatch->Cancel();
	const bool Done = SaveBatch->Tick();
	Progress.Completed = SaveBatch->NumCompleted();
	if (!Done) return;
	Report.SaveResult = SaveBatch->Finish();
	SaveBatch.reset();
	Stage = EStage::Cleanup;
	if (const auto* Failed = Report.SaveResult->FirstFailure())
	{
		const auto Saved = std::ranges::count_if(Report.SaveResult->Outcomes,
			[](const auto& Row) { return IsPackageSaveCommitted(Row.Result); });
		const bool Uncertain = Failed->Result.State == EPackageWriteState::RecoveryRequired
			|| Failed->Result.State == EPackageWriteState::Unknown;
		Report.Message = std::format("Import complete; saved {} of {} packages; save failed for {}: {}{}",
			Saved, Report.SaveResult->Outcomes.size(), Failed->Path.ToString(), Uncertain ? "Inspect recovery files. " : "",
			Failed->Result.Error->ToString());
		Report.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Error,
			.Category = EImportDiagnosticCategory::PersistenceFailure, .Phase = "scene-save",
			.Message = Report.Message});
	}
	else if (!Report.SaveResult->Succeeded())
		Report.Message = "Import complete. Saving cancelled. Unsaved packages remain dirty.";
}

auto FSceneImportState::BeginCleanup(FAssetImportProgress& Progress) -> void
{
	Progress = {EAssetImportPhase::Finishing, "Releasing import resources"};
	for (auto& Output : Data.Outputs)
		if (Output.Asset && Output.Asset->GetPackage()->IsGraphPrivate())
			CleanupObjects.push_back(Output.Asset.Get());
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(CleanupObjects);
	Stage = EStage::Finish;
}

auto FSceneImportState::Finish() -> FCompletion
{
	std::vector<TStrongObjectPtr<DObject>> OutputOwners;
	for (const auto Row : PublishedRows) OutputOwners.push_back(std::move(Data.Outputs[Row].Asset));
	for (auto& Output : Data.Outputs)
		if (Output.Summary.State == EImportOutputState::Unexecuted)
			Output.Summary.State = Output.Summary.Disposition == EImportOutputDisposition::Conflict
				? EImportOutputState::Failed : EImportOutputState::Skipped;
	Abandon(CleanupObjects);
	Report.Outputs = Data.TakeSummaries();
	if (!Report || (Report.SaveResult && Report.SaveResult->FirstFailure()))
		FFeedbackContext::Get().Error(Report.Message);
	return {std::move(Report), std::move(OutputOwners)};
}

auto FSceneImportState::Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> std::optional<FCompletion>
{
	try
	{
		// A worker owns the report and candidates until joined, even after cancellation.
		if (PreparationTask.IsValid())
		{
			if (!PreparationTask.IsCompleted()) return std::nullopt;
			if (!ReceivePreparation()) Stage = EStage::Cleanup;
		}

		while (Stage != EStage::Finish)
		{
			if (bCanceled && Stage != EStage::Save && Stage != EStage::Cleanup)
				Fail(EImportDiagnosticCategory::Canceled, Stage == EStage::Source ? "scene-request" : "scene-production",
					"Scene import canceled.");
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
						return PrepareSource(bCanceled);
					});
					return std::nullopt;
				}
				else StartProduction(Progress);
				return std::nullopt;
			case EStage::Produce:
				Produce(Progress, bCanceled);
				if (Stage == EStage::Produce) return std::nullopt;
				break;
			case EStage::Save:
				AdvanceSave(Progress, bCanceled);
				if (SaveBatch) return std::nullopt;
				break;
			case EStage::Cleanup:
				for (auto Row : Building)
				{
					auto& Build = Nodes[Row].Build;
					if (Build && !Build->IsRunning()) Build.reset();
				}
				if (std::ranges::any_of(Building, [&](size_t Row) { return Nodes[Row].Build != nullptr; }))
					return std::nullopt;
				Building.clear();
				Nodes.clear();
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
				std::ranges::binary_search(Impl->Data.SelectedMeshes, Index)});
		}
	return Result;
}
auto FSceneImportPreview::GetMeshInstances() const
	-> std::expected<std::vector<FSceneMeshInstance>, std::string>
{
	if (!IsReady()) return std::unexpected("Scene preparation is not ready.");
	const auto& Options = Impl->Input.ImportOptions;
	if (!Options.bCreateMeshes || Options.MeshMode != EAssetImportMeshMode::Split)
		return std::unexpected("Scene placement requires separate mesh outputs.");

	const auto& Document = *Impl->Data.Document;
	auto Nodes = Private::CollectSceneNodes(Document, Options.SelectedScenes);
	if (!Nodes) return std::unexpected(std::move(Nodes.error()));
	std::vector<const FSceneOutputData*> MeshOutputs(Document.Meshes.size());
	std::vector<std::string_view> Materials(Document.Materials.size());
	std::vector<std::vector<uint32>> Slots(Document.Meshes.size());
	for (const auto& Output : Impl->Data.Outputs)
	{
		if (Output.Kind == ESceneOutputKind::StaticMesh) MeshOutputs[Output.SourceIndex] = &Output;
		else if (IsSceneMaterial(Output.Kind)) Materials[Output.SourceIndex] = Output.Summary.StableIdentity;
	}

	std::vector<FSceneMeshInstance> Instances;
	for (const auto Index : *Nodes)
	{
		const auto& Node = Document.Nodes[Index];
		for (const auto Mesh : Node.MeshIndices)
		{
			const auto* Output = MeshOutputs[Mesh];
			if (!Output) continue;
			const auto Matrix = Output->MeshTransform.PlacementMatrix(Node.GlobalTransform);
			FTransform Transform;
			if (!TryMakeTransformFromMatrix(Matrix, Transform))
				return std::unexpected(std::format("Cannot decompose transform of node '{}'.", Node.SourceName));
			// An Actor cannot encode shear introduced by a scaled parent and a rotated child.
			const auto Rebuilt = Transform.ToMatrix();
			for (int Column = 0; Column < 4; ++Column)
				for (int Row = 0; Row < 4; ++Row)
					if (std::abs(Rebuilt[Column][Row] - Matrix[Column][Row]) > 1.e-5 * std::max(1.0, std::abs(Matrix[Column][Row])))
						return std::unexpected(std::format("Node '{}' requires shear. Use Combined import.", Node.SourceName));
			auto& Instance = Instances.emplace_back(FSceneMeshInstance{Output->Summary.StableIdentity, Transform});
			if (!Options.bCreateMaterials || Node.SlotMaterials.empty()) continue;
			const auto& Resource = Document.Meshes[Mesh];
			auto& SourceSlots = Slots[Mesh];
			if (SourceSlots.empty()) SourceSlots = Private::CollectMaterialSlots(Resource.Primitives);
			for (uint32 Slot = 0; Slot < SourceSlots.size(); ++Slot)
			{
				const auto SourceSlot = SourceSlots[Slot];
				const auto Index = Resource.MaterialIndex(SourceSlot, Node.SlotMaterials);
				if (Index != Resource.MaterialIndex(SourceSlot))
					Instance.MaterialOverrides.push_back({Slot, std::string(Materials[Index])});
			}
		}
	}
	return Instances;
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
	if (Impl->Input.ImportOptions.bBistroSurface != Options.bBistroSurface) Impl->Input.Document.reset();
	Impl->Input.ImportOptions = std::move(Options);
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
	Preview.SourceMetersPerUnit = Data.Document->MetersPerUnit;
	FAssetImportReport Report;
	Report.Diagnostics = Result.Diagnostics;
	if (Destination != Impl->Destination)
	{
		const auto Prefix = Impl->Destination.ToString().size();
		for (auto& Output : Data.Outputs)
		{
			auto& Path = Output.Summary.AssetPath;
			if (!FPackagePath::TryCreate(Destination.ToString() + Path.ToString().substr(Prefix), Path))
				return {.Message = "Invalid import destination."};
		}
	}
	const size_t FirstPlanningDiagnostic = Report.Diagnostics.size();
	std::unordered_set<FPackagePath> Destinations;
	Preview.bSucceeded = ResolveOutputs(Data, Report, Destination,
		Impl->Input.ImportOptions.bIncludeUnusedResources, Options, DestinationName, Destinations);
	if (Preview.bSucceeded || std::ranges::any_of(Data.Outputs, [](const auto& Output) {
		return Output.Summary.Disposition == EImportOutputDisposition::Conflict;
	}))
	{
		const auto PlanningDiagnostics = std::span(Report.Diagnostics).subspan(FirstPlanningDiagnostic);
		Preview.Materials = MakeSceneMaterialPreview(Data, PlanningDiagnostics, Options);
	}
	Preview.Outputs = Data.TakeSummaries();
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

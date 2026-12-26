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
	Package->MarkDirty();
	Package->MarkAsNewlyCreated();
	Asset.Reset(Object);
	return true;
}

// Scene candidates stay private until the complete peer set is
// dependency-bound, validated, and ready for per-package publication.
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
	FPackagePath DestinationDirectory;
	std::string DestinationName;
	FSceneMaterialImportOptions MaterialOptions;
	std::optional<FAssetPackageSaveArgs> SaveArgs;
	std::vector<size_t> DependencyOrder;
	Tasks::TTask<std::expected<bool, std::exception_ptr>> PreparationTask;
	enum class EStage
	{
		Source, Build, Materialize, Compile, Publish, Save, Cleanup, Finish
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
	auto MaterializeOutput(FSceneOutputData& Output) -> void;
	auto UpdateOutputProgress(FAssetImportProgress& Progress) -> void;
	auto StartCompilation(FAssetImportProgress& Progress) -> void;
	auto ValidateCompiledMaterials() -> void;
	auto Publish(FAssetImportProgress& Progress) -> void;
	auto AdvanceSave(FAssetImportProgress& Progress, bool bCanceled) -> void;
	auto BeginCleanup(FAssetImportProgress& Progress) -> void;
	auto Finish() -> FCompletion;
	auto Fail(EImportDiagnosticCategory Category, std::string Phase, std::string Message,
		FSceneOutputData* Output = nullptr) -> void;
	auto BuildProducts(const std::atomic<bool>& bCanceled) -> bool;
};

static auto ResolveOutputs(FAssetImportPlan& Data, FAssetImportReport& Result,
	const FPackagePath& DestinationDirectory, bool bIncludeUnusedResources,
	const FSceneMaterialImportOptions& MaterialOptions, std::string_view DestinationName) -> bool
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
	if (!ConfigureSceneMaterials(Data, Result, DestinationDirectory, MaterialOptions)) return false;
	if (!bIncludeUnusedResources)
	{
		std::unordered_set<std::string> RequiredTextures;
		for (const auto& Output : Data.Outputs)
			for (const auto& Binding : Output.TextureBindings)
				RequiredTextures.insert(Binding.Sample.ResourceIdentity);
		std::erase_if(Data.Outputs, [&](const auto& Output) {
			return Output.Kind == ESceneOutputKind::Texture2D && !RequiredTextures.contains(Output.Summary.StableIdentity);
		});
	}
	if (Data.Outputs.empty()) { Result.Message = "No asset outputs are selected."; return false; }
	bool bValid = true;
	std::unordered_set<std::string> Destinations;
	for (auto& Output : Data.Outputs)
	{
		auto& Summary = Output.Summary;
		if (Summary.Disposition == EImportOutputDisposition::Preserve) continue;
		std::string Error;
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

auto FSceneImportState::BuildProducts(const std::atomic<bool>& bCanceled) -> bool
{
	const TGuardValue CancellationScope(Private::GSceneImportCancellation, &bCanceled);
	// Filtering is complete. Resolve dependencies to plan rows before creating any objects.
	std::unordered_map<std::string_view, size_t> TextureRows;
	std::unordered_map<uint32, size_t> MaterialRows;
	DependencyOrder.reserve(Data.Outputs.size());
	for (size_t I = 0; I < Data.Outputs.size(); ++I)
		if (Data.Outputs[I].Kind == ESceneOutputKind::Texture2D) DependencyOrder.push_back(I);
	for (size_t I = 0; I < Data.Outputs.size(); ++I)
		if (IsSceneMaterial(Data.Outputs[I].Kind)) DependencyOrder.push_back(I);
	for (size_t I = 0; I < Data.Outputs.size(); ++I)
		if (Data.Outputs[I].Kind == ESceneOutputKind::StaticMesh) DependencyOrder.push_back(I);

	for (const size_t Row : DependencyOrder)
	{
		auto& Output = Data.Outputs[Row];
		if (bCanceled)
		{
			AddError(Report, EImportDiagnosticCategory::Canceled, "scene-build",
			         "Scene import was canceled during product construction.");
			return false;
		}
		if (Output.Kind == ESceneOutputKind::Texture2D)
		{
			auto Product = BuildSceneImportTextureProduct(Data, Output, bCanceled);
			if (!Product)
			{
				AddError(Report, Product.error().Category, "scene-build",
				         std::move(Product.error().Message), &Output);
				return false;
			}
			Output.Texture = std::make_shared<FSceneTextureBuildProduct>(std::move(*Product));
			TextureRows.emplace(Output.Summary.StableIdentity, Row);
		}
		else if (IsSceneMaterial(Output.Kind))
		{
			for (auto& Binding : Output.TextureBindings)
				Binding.TextureOutput = TextureRows.at(Binding.Sample.ResourceIdentity);
			MaterialRows.emplace(Data.Document->Materials[Output.SourceIndex].SourceMaterialIndex, Row);
		}
		else if (Output.Kind == ESceneOutputKind::StaticMesh)
		{
			auto Geometry = Input.ImportOptions.MeshMode == EAssetImportMeshMode::Combined
				? ExpandImportedDocument(*Data.Document, Input.ImportOptions.SelectedScenes, Input.ImportOptions.SelectedMeshes)
				: SelectImportedMeshResource(*Data.Document, Output.SourceIndex);
			if (!Geometry)
			{
				AddError(Report, bCanceled ? EImportDiagnosticCategory::Canceled : EImportDiagnosticCategory::InvalidPlan,
					"asset-build", std::move(Geometry.error()), &Output);
				return false;
			}
			Output.Mesh = std::make_shared<FSceneMeshBuildProduct>();
			auto& Product = *Output.Mesh;
			Product.MaterialSlots = ReconcileStaticMeshMaterialSlots({}, Geometry->PolygonGroups);
			if (Input.ImportOptions.bCreateMaterials)
				for (const auto& Slot : Product.MaterialSlots)
					Product.MaterialOutputs.push_back(MaterialRows.at(Slot.SourceMaterialIndex));
			if (const auto Initialized =
			        Product.Source.Initialize(std::move(*Geometry));
			    !Initialized)
			{
				AddError(Report, EImportDiagnosticCategory::CandidateFailure, "scene-build",
				         FormatStaticMeshSourceError(Initialized.error()), &Output);
				return false;
			}
			FStaticMeshBuildRequest Request{.Settings = MakeStaticMeshBuildSettings(Product.MaterialSlots),
				.Source = Product.Source};
			if (bCanceled)
			{
				AddError(Report, EImportDiagnosticCategory::Canceled, "scene-build",
				    "Scene mesh build was cancelled.", &Output);
				return false;
			}
			auto Outcome = BuildStaticMeshRenderData(std::move(Request));
			if (bCanceled)
			{
				AddError(Report, EImportDiagnosticCategory::Canceled, "scene-build",
				         "Scene mesh build was cancelled.", &Output);
				return false;
			}
			if (!Outcome)
			{
				AddError(Report, EImportDiagnosticCategory::CandidateFailure, "scene-build",
				         Outcome.error(), &Output);
				return false;
			}
			Product.RenderData = std::move(*Outcome);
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
	LaunchPreparation("Scene.BuildProducts", [this, &bCanceled] { return BuildProducts(bCanceled); });
	Stage = EStage::Build;
}

auto FSceneImportState::UpdateOutputProgress(FAssetImportProgress& Progress) -> void
{
	Progress.Completed = OutputIndex;
	Progress.Activity = Data.Outputs[DependencyOrder[OutputIndex]].Summary.AssetPath.ToString();
}

auto FSceneImportState::MaterializeOutput(FSceneOutputData& Output) -> void
{
	std::string Error;
	if (Output.Summary.Disposition == EImportOutputDisposition::Preserve)
	{
		Output.Summary.State = EImportOutputState::Preserved;
		return;
	}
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
	else
	{
		const auto& Imported = Data.Document->Materials[Output.SourceIndex];
		auto* Material = Cast<DMaterialInterface>(Output.Asset.Get());
		const auto Roles = MakeSceneSurfaceRoles(Imported, Output);
		auto* Parent = Output.Parent.Get();
		const auto StandardDefinitions = GetPBRMaterialParameterDefinitions();
		auto *Standard = Output.Kind == ESceneOutputKind::Material
		                     ? Cast<DMaterial>(Output.Asset.Get())
		                     : Parent;
		std::vector<FImportedSurfaceOwner> Owners;
		if (Output.Kind == ESceneOutputKind::Material && Standard)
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
				                   "Could not create the imported material graph.", &Output);
			}
		}
		if (!Standard)
		{
			return Fail(EImportDiagnosticCategory::MissingDependency, "scene-dependency-binding",
			    "Scene material dependency is unavailable.",
			    &Output);
		}
		auto *Instance = Cast<DMaterialInstanceConstant>(Material);
		FMaterialPropertyOverrides Overrides;
		Overrides.bOverrideBlendMode = true;
		Overrides.bOverrideOpacityMaskThreshold = true;
		Overrides.bOverrideTwoSided = true;
		auto &Properties = Overrides.Values;
		Properties.BlendMode =
		    Imported.AlphaMode == EImportedAlphaMode::Mask    ? EMaterialBlendMode::Masked
		    : Imported.AlphaMode == EImportedAlphaMode::Blend ? EMaterialBlendMode::Translucent
		                                                       : EMaterialBlendMode::Opaque;
		Properties.bTwoSided = Imported.bDoubleSided;
		Properties.OpacityMaskThreshold = Imported.AlphaCutoff;
		if (!Material || !(Instance ? Instance->SetParentAndPropertyOverrides(Standard, Overrides)
		                            : Material == Standard && static_cast<bool>(Standard->SetStaticProperties(Properties))))
		{
			return Fail(EImportDiagnosticCategory::MissingDependency, "scene-dependency-binding",
			    "Scene material parent could not be applied.", &Output);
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
				                   "The material no longer exposes the expected PBR parameter.", &Output);
			const auto &Role = Roles[static_cast<uint32>(Owner.Role)];
			auto SampleRole = static_cast<uint32>(Owner.Role);
			// Instance opacity uses base-color alpha, while editable imports use
			// the derived red-channel mask. Alpha is unaffected by the source's sRGB view.
			if (Instance && Owner.Role == EMaterialProperty::MP_Opacity && Role.Sample) SampleRole = 0;
			const auto& Sample = Roles[SampleRole].Sample;
			FMaterialParameterValue Value;
			if (Instance && Owner.Kind != Kind::Value && !Sample)
				Value = StandardDefinition->Value;
			else if (Owner.Kind == Kind::Texture)
			{
				const auto Link = std::ranges::find_last(Output.TextureBindings, SampleRole,
					&FSceneMaterialTextureBinding::MaterialRole);
				require(!Link.empty());
				Value = FMaterialParameterValue::MakeTexture(
				    Cast<DTexture2D>(Data.Outputs[Link.front().TextureOutput].Asset.Get()), ESamplerSourceMode::FromTextureAsset,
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
				                   &Output);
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
				FormatAssetImportDataError(Validation.error()), &Output);
		auto* ImportData = NewObject<DSceneAssetImportData>(Material, "AssetImportData");
		if (!ImportData || !Material->SetAssetImportData(*ImportData))
		{
			return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-parameters",
			    "Scene material import data could not be attached.", &Output);
		}
		ImportData->SourceIdentity = Source.SourcePath;
		ImportData->OutputIdentity = Output.Summary.StableIdentity;
		ImportData->SetState(std::move(ImportState));
	}
	Output.Asset->MarkPackageDirty();
	if (!ValidateCandidate(Output.Asset.Get()))
		return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-validation",
			"Scene candidate has no validated runtime data.", &Output);
	Pairs.push_back({nullptr, Output.Asset->GetPackage()});
}

auto FSceneImportState::Fail(EImportDiagnosticCategory Category, std::string Phase, std::string Message,
	FSceneOutputData* Output) -> void
{
	AddError(Report, Category, std::move(Phase), std::move(Message), Output);
	Stage = EStage::Cleanup;
}

auto FSceneImportState::StartCompilation(FAssetImportProgress& Progress) -> void
{
	Progress = {EAssetImportPhase::Compiling, "Compiling materials"};
	for (auto& Output : Data.Outputs)
	{
		if (Output.Summary.Disposition == EImportOutputDisposition::Preserve) continue;
		auto *Material = Cast<DMaterialInterface>(Output.Asset.Get());
		if (!Material)
			continue;
		const bool bCompiled = Cast<DMaterial>(Material) ? Cast<DMaterial>(Material)->CompileEdits()
		                                                 : RequestMaterialRecompile(*Material);
		if (!bCompiled)
			return Fail(EImportDiagnosticCategory::ValidationFailure, "scene-material-compile",
				"Private material candidate could not be compiled.", &Output);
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
	Stage = EStage::Publish;
}

auto FSceneImportState::Publish(FAssetImportProgress& Progress) -> void
{
	for (auto& Output : Data.Outputs)
	{
		const auto& Path = Output.Summary.AssetPath;
		if (Output.Summary.Disposition == EImportOutputDisposition::Preserve)
		{
			auto* Package = FindResidentPackage(Path);
			auto* Material = Output.Asset.Get();
			if (!Material || !Package || Package->FindTopLevelAsset(FName(Output.MappedName)) != Material)
				return Fail(EImportDiagnosticCategory::Collision, "asset-mapping",
					std::format("Mapped material changed after preflight: {}", Path.ToString()),
					&Output);
		}
		else if (const auto Destination = InspectAssetDestination(Path.ToString()); !Destination)
			return Fail(EImportDiagnosticCategory::Collision, "scene-publication",
				std::format("{}: {}", Path.ToString(), FormatAssetDestinationValidation(Destination)),
				&Output);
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
	for (const auto Row : DependencyOrder)
	{
		auto& Output = Data.Outputs[Row];
		if (Output.Summary.State == EImportOutputState::Preserved) continue;
		Output.Asset->GetPackage()->MarkDirty();
		Report.ImportedPackages.push_back(Output.Summary.AssetPath);
		Output.Summary.State = EImportOutputState::Imported;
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
	for (auto& Output : Data.Outputs)
		if (Output.Asset && Output.Asset->GetPackage()->IsGraphPrivate())
			CleanupObjects.push_back(Output.Asset.Get());
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(CleanupObjects);
	Stage = EStage::Finish;
}

auto FSceneImportState::Finish() -> FCompletion
{
	std::vector<TStrongObjectPtr<DObject>> OutputOwners;
	for (const auto Row : DependencyOrder)
		if (Data.Outputs[Row].Summary.State == EImportOutputState::Imported)
			OutputOwners.push_back(std::move(Data.Outputs[Row].Asset));
	Abandon(CleanupObjects);
	Report.Outputs = Data.TakeSummaries();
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
				Progress = {EAssetImportPhase::Preparing, "Preparing assets", 0, Data.Outputs.size()};
				Stage = EStage::Materialize;
				UpdateOutputProgress(Progress);
				return std::nullopt;
			case EStage::Materialize:
				MaterializeOutput(Data.Outputs[DependencyOrder[OutputIndex]]);
				if (Stage == EStage::Cleanup) break;
				if (++OutputIndex == DependencyOrder.size()) StartCompilation(Progress);
				else UpdateOutputProgress(Progress);
				if (Stage == EStage::Cleanup) break;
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
	Preview.bSucceeded = ResolveOutputs(Data, Report, Destination,
		Impl->Input.ImportOptions.bIncludeUnusedResources, Options, DestinationName);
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

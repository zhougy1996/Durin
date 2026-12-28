#include "Workspace/LevelEditorCommands.h"

#include "AssetForge/Builtins/AssetImport.h"
#include "Asset/Load.h"
#include "Materials/MaterialInterface.h"
#include "DObject/StrongObjectPtr.h"
#include "Subsystems/PlacementSubsystem.h"
#include "Actors/ActorHierarchyQuery.h"
#include "Actors/EditorActorSubsystem.h"
#include "Components/ActorComponent.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/StringHelper.h"
#include "Editor/EditorEngine.h"
#include "Engine/Level.h"
#include "Panels/WorldOutlinerHierarchy.h"
#include "Panels/WorldOutlinerPresentation.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Transactions/Transactor.h"

namespace Durin::LevelEditor
{
	auto FLevelEditorCommands::CanEditLevel(const FLevelEditorContext& Context, const DLevel* Level) -> bool
	{
		return Context.IsCurrentLevel(Level) && !Context.IsReadOnly()
			&& Context.EditorHost && Context.EditorHost->GetCapabilities().bEditWorld;
	}

	auto FLevelEditorCommands::PlaceSceneInstances(const FLevelEditorContext& Context, TObjectKey<DLevel> TargetLevel,
		std::span<const AssetForge::Builtins::FSceneMeshInstance> Instances, const FAssetImportReport& Report) -> void
	{
		auto* Level = TargetLevel.ResolveObjectPtr();
		if (!CanEditLevel(Context, Level))
			return Context.SetError("Assets imported. The original level is no longer editable or current. No Actors placed.");
		auto* Placement = Context.EditorHost->GetEditorSubsystem<DPlacementSubsystem>();
		if (!Placement) return Context.SetError("Assets imported. The placement subsystem is unavailable.");

		std::unordered_map<std::string_view, FAssetData> Meshes;
		std::unordered_map<std::string_view, TStrongObjectPtr<DMaterialInterface>> Materials;
		for (const auto& Instance : Instances)
			for (const auto& Override : Instance.MaterialOverrides)
				Materials.try_emplace(Override.MaterialIdentity);
		for (const auto& Output : Report.Outputs)
		{
			const auto Material = Materials.find(Output.StableIdentity);
			if (Output.Role != "StaticMesh" && Material == Materials.end()) continue;
			FTopLevelAssetPath Path;
			if (!FTopLevelAssetPath::TryCreate(Output.AssetPath, Output.GetAssetName(), Path))
				return Context.SetError("Assets imported. Invalid asset path. No Actors placed.");
			if (Output.Role == "StaticMesh")
			{
				auto& Asset = Meshes[Output.StableIdentity];
				Asset.AssetPath = std::move(Path);
				Asset.AssetClassName = Output.AssetClassName;
			}
			else Material->second.Reset(LoadObject<DMaterialInterface>(FSoftObjectPath(Path)));
		}
		std::vector<FAssetPlacementInfo> Requests;
		Requests.reserve(Instances.size());
		for (const auto& Instance : Instances)
		{
			const auto Mesh = Meshes.find(Instance.MeshIdentity);
			if (Mesh == Meshes.end())
				return Context.SetError("Assets imported. A referenced mesh was missing. No Actors placed.");
			auto& Request = Requests.emplace_back(FAssetPlacementInfo{Mesh->second, Level, {Context.IsReadOnly()}, Instance.WorldTransform});
			for (const auto& Override : Instance.MaterialOverrides)
			{
				auto* Material = Materials.at(Override.MaterialIdentity).Get();
				if (!Material)
					return Context.SetError("Assets imported. A mesh material binding is unavailable. No Actors placed.");
				Request.MaterialOverrides.push_back({Override.Slot, Material});
			}
		}
		std::string Error;
		const auto Placed = Placement->PlaceAssets(Requests, &Error);
		if (!Error.empty() || Placed.size() != Requests.size())
			Context.SetError(std::format("Assets imported. Placed {} of {} Actors. {}", Placed.size(), Requests.size(), Error));
	}

	auto FOutlinerActorTargets::Capture(const FLevelEditorContext& Context) -> FOutlinerActorTargets
	{
		FOutlinerActorTargets Result{TObjectKey<DLevel>(Context.GetLevel())};
		Result.Actors.reserve(Context.GetSelectedActors().size());
		for (const auto& Actor : Context.GetSelectedActors()) Result.Actors.emplace_back(Actor.Get());
		return Result;
	}

	auto FOutlinerActorTargets::Matches(const FLevelEditorContext& Context) const -> bool
	{
		auto* Current = Level.ResolveObjectPtr();
		return FLevelEditorCommands::CanEditLevel(Context, Current) && std::ranges::equal(Actors, Context.GetSelectedActors(),
			[Current](const auto& Key, const auto& Selected) {
				auto* Actor = Key.ResolveObjectPtr();
				return Actor && Actor == Selected.Get() && Current->ContainsActor(Actor);
			});
	}

	auto FLevelEditorCommands::ActorTypes(std::string_view Filter) -> std::vector<FActorType>
	{
		std::vector<FActorType> Types;
		for (auto* Class : GetDerivedClasses(AActor::StaticClass(), true))
		{
			if (!CanConstructObjectOfClass(Class, AActor::StaticClass())) continue;
			auto Name = Class->GetDisplayName();
			if (StringUtils::ContainsInsensitive(Name, Filter)) Types.push_back({TObjectKey<DClass>(Class), std::move(Name)});
		}
		return Types;
	}

	auto FLevelEditorCommands::CreateActor(FLevelEditorContext& Context, TObjectKey<DLevel> Level, TObjectKey<DClass> Class) const -> void
	{
		if (!CanEditLevel(Context, Level.ResolveObjectPtr()) || (BeforeEdit && !BeforeEdit())) return;
		if (!CanEditLevel(Context, Level.ResolveObjectPtr())) return;
		auto* Editor = Context.GetActorEditor();
		auto* Type = Class.ResolveObjectPtr();
		auto* Actor = Editor && Type && CanConstructObjectOfClass(Type, AActor::StaticClass())
			? Editor->SpawnActor(*Context.GetLevel(), Type, FName(), FTransform{}, {false}) : nullptr;
		if (Actor) Context.GetMutableSelectionSet().SelectActor(Actor);
		else Context.SetError("Could not create the Actor.");
	}

	static auto ApplyActorEdit(FLevelEditorContext& Context, EActorSelectionEdit Edit, const FOutlinerActorTargets& Targets,
		const std::function<bool()>& Before) -> void
	{
		if (!Targets.Matches(Context) || (Edit != EActorSelectionEdit::Paste && Targets.Actors.empty())) return;
		if (Before && (!Before() || !Targets.Matches(Context))) return;
		if (!EditActorSelection(Edit, Context.GetActorEditor(), *Context.GetLevel(), Context.GetMutableSelectionSet()))
			Context.SetError(Edit == EActorSelectionEdit::Paste ? "Could not paste Actors." : "Actor edit failed.");
	}

	auto FLevelEditorCommands::ConfirmDelete(FLevelEditorContext& Context, const FOutlinerActorTargets& Targets) const -> void
	{
		ApplyActorEdit(Context, EActorSelectionEdit::Delete, Targets, BeforeEdit);
	}

	auto FLevelEditorCommands::BindActorEdits(FLevelEditorContext& Context) -> void
	{
		for (const auto& Command : {Copy, Paste, Duplicate})
		{
			const auto Edit = *ResolveActorEdit(Command);
			Outliner.MapAction(Command, {
				[&Context, Edit, Before = BeforeEdit] { ApplyActorEdit(Context, Edit, FOutlinerActorTargets::Capture(Context), Before); },
				[&Context, Edit] {
					return CanEditLevel(Context, Context.GetLevel())
						&& (Edit == EActorSelectionEdit::Paste || !Context.GetSelectedActors().empty());
				}});
		}
	}

	auto FLevelEditorCommands::CreateFolder(FLevelEditorContext& Context, FWorldOutlinerHierarchy& Hierarchy,
		FWorldOutlinerRowSelection& Rows, FOutlinerRowKey Source) const -> FGuid
	{
		const auto Targets = FOutlinerActorTargets::Capture(Context);
		auto Current = [&] {
			if (Hierarchy.GetLevelKey() != Targets.Level || !Targets.Matches(Context)) return false;
			if (const auto* Key = std::get_if<TObjectKey<AActor>>(&Source))
				return std::ranges::contains(Targets.Actors, *Key);
			const auto Folder = std::get<FGuid>(Source);
			return Folder.IsValid() ? Rows.GetSelectedFolder() == Folder && ActorHierarchy::HasFolder(*Context.GetLevel(), Folder)
				: Rows.IsLevelSelected();
		};
		if (!Current() || (BeforeEdit && (!BeforeEdit() || !Current()))) return {};

		auto& Level = *Context.GetLevel();
		FGuid Parent;
		std::vector<AActor*> Actors;
		if (const auto* Key = std::get_if<TObjectKey<AActor>>(&Source))
		{
			// The clicked Actor determines the parent even if another selection member is primary.
			Parent = ActorHierarchy::GetEffectiveFolder(Level, *Key->ResolveObjectPtr());
			for (const auto& Actor : Targets.Actors) Actors.push_back(Actor.ResolveObjectPtr());
		}
		else Parent = std::get<FGuid>(Source);

		auto* Editor = Context.GetActorEditor();
		const auto Created = Editor ? Editor->CreateActorFolder(Level, Parent, Actors, {false}) : FGuid{};
		if (!Created.IsValid())
		{
			Context.SetError("Could not create the folder.");
			return {};
		}
		Rows.Select(Created);
		Hierarchy.SetExpanded(Parent.IsValid() ? FWorldOutlinerHierarchyModel::FKey{Parent}
			: FWorldOutlinerHierarchyModel::LevelRootKey, true);
		return Created;
	}

	auto FLevelEditorCommands::DeleteFolder(FLevelEditorContext& Context, TObjectKey<DLevel> Level,
		FWorldOutlinerRowSelection& Rows, FGuid Folder) const -> void
	{
		auto Current = [&] {
			return Folder.IsValid() && Rows.GetSelectedFolder() == Folder && Context.GetSelectedActors().empty()
				&& CanEditLevel(Context, Level.ResolveObjectPtr()) && ActorHierarchy::HasFolder(*Context.GetLevel(), Folder);
		};
		if (!Current() || (BeforeEdit && (!BeforeEdit() || !Current()))) return;
		auto* Editor = Context.GetActorEditor();
		if (Editor && Editor->DeleteActorFolder(*Context.GetLevel(), Folder, {false})) Rows.Reset();
		else Context.SetError("Could not delete the folder.");
	}

	auto FLevelRenameTarget::Selected(const FLevelEditorContext& Context, const FWorldOutlinerRowSelection& Rows) -> FOutlinerRowKey
	{
		if (auto* Actor = Context.GetPrimarySelectedActor()) return TObjectKey<AActor>(Actor);
		if (Rows.IsLevelSelected() || Rows.GetSelectedFolder().IsValid()) return Rows.GetSelectedFolder();
		return TObjectKey<AActor>{};
	}

	auto FLevelRenameTarget::Title() const -> const char*
	{
		if (!Component.IsNull()) return "Rename Component";
		if (const auto* Folder = std::get_if<FGuid>(&Item)) return Folder->IsValid() ? "Rename Folder" : "Rename Level";
		return "Rename Actor";
	}

	auto FLevelRenameTarget::CurrentName(const FLevelEditorContext& Context) const -> std::optional<std::string>
	{
		auto* Current = Level.ResolveObjectPtr();
		if (!FLevelEditorCommands::CanEditLevel(Context, Current)) return {};
		if (const auto* Key = std::get_if<TObjectKey<AActor>>(&Item))
		{
			auto* Actor = Key->ResolveObjectPtr();
			if (!Actor || !Current->ContainsActor(Actor)) return {};
			if (Component.IsNull()) return Actor->GetActorLabel();
			auto* Part = Component.ResolveObjectPtr();
			if (!IsValid(Part) || Part->GetOwner() != Actor || !Actor->OwnsComponent(Part)
				|| Part->IsTemplateObject() || Part->GetCreationMethod() == EComponentCreationMethod::Generated) return {};
			return Part->GetName();
		}
		const auto Id = std::get<FGuid>(Item);
		if (!Id.IsValid()) return LevelDisplayName(Current);
		const auto& Folders = Current->GetActorFolders();
		if (const auto It = std::ranges::find(Folders, Id, &FActorFolder::Id); It != Folders.end()) return It->Name;
		return {};
	}

	auto FLevelEditorCommands::CommitRename(FLevelEditorContext& Context, FLevelRenameTarget Target, std::string_view Name,
		const FComponentCreation* Creation) const -> std::string
	{
		if (Name.empty() || (!Target.Component.IsNull() && Name.find_first_not_of(" \t\n\r") == std::string_view::npos))
			return "Name cannot be empty.";
		const auto Current = Target.CurrentName(Context);
		if (!Current) return "The rename target is no longer available.";
		if (*Current == Name) return {};
		if (BeforeEdit && !BeforeEdit()) return "Finish the pending edit before renaming.";
		if (Target.CurrentName(Context) != Current) return "The target changed. Retry the rename.";

		auto* Editor = Context.GetActorEditor();
		if (const auto* Key = std::get_if<TObjectKey<AActor>>(&Target.Item))
		{
			if (!Target.Component.IsNull())
				return Editor && Editor->RenameComponent(*Key->ResolveObjectPtr(), Target.Component.ResolveObjectPtr(), FName(Name), {false}, Creation)
					? std::string{} : "Could not rename the component.";
			return Editor && Editor->SetActorLabel(*Context.GetLevel(), Key->ResolveObjectPtr(), std::string(Name), {false})
				? std::string{} : "Could not rename the Actor.";
		}
		const auto Folder = std::get<FGuid>(Target.Item);
		if (Folder.IsValid())
			return Editor && Editor->RenameActorFolder(*Context.GetLevel(), Folder, Name, {false})
				? std::string{} : "Use a unique folder name without slashes.";
		return RenameLevel ? RenameLevel(Name) : "Level rename is unavailable.";
	}

	auto FLevelEditorCommands::IsSelectionHidden(const FLevelEditorContext& Context) -> bool
	{
		const auto& Selected = Context.GetSelectedActors();
		return !Selected.empty() && std::ranges::all_of(Selected, [](const auto& Actor) {
			return IsValid(Actor.Get()) && Actor->IsHidden();
		});
	}

	auto FLevelEditorCommands::ToggleActorVisibility(FLevelEditorContext& Context, AActor& Actor) const -> void
	{
		ApplyVisibility(Context, EVisibilityAction::Toggle, &Actor);
	}

	auto FLevelEditorCommands::ApplyVisibility(FLevelEditorContext& Context, EVisibilityAction Action, AActor* Clicked) const -> void
	{
		auto* Level = Context.GetLevel();
		if (!CanEditLevel(Context, Level)) return;
		const bool All = Action == EVisibilityAction::ShowAll;
		const bool Single = Clicked && !Context.IsActorSelected(Clicked);
		std::vector<TObjectPtr<AActor>> Actors;
		if (Single) Actors.emplace_back(Clicked);
		else Actors = All ? Level->GetActors() : Context.GetSelectedActors();
		const TObjectKey<AActor> Key(Clicked);
		if (BeforeEdit && !BeforeEdit()) return;
		if (Level != Context.GetLevel() || !CanEditLevel(Context, Level) || !Context.EditorHost->CanTransact()) return;
		if (!Single && !All && Actors != Context.GetSelectedActors()) return;
		if (Clicked && (Key.ResolveObjectPtr() != Clicked || !Level->ContainsActor(Clicked))) return;
		// The clicked eye determines the direction even in a mixed selection.
		const bool Hide = Clicked ? !Clicked->IsHidden() : !All && !IsSelectionHidden(Context);
		std::erase_if(Actors, [Level, Hide](const auto& Actor) {
			return !IsValid(Actor.Get()) || Actor->GetLevel() != Level || Actor->IsHidden() == Hide;
		});
		if (Actors.empty()) return;
		FScopedTransaction Transaction(Hide ? "Hide actors" : "Show actors");
		if (!Transaction.IsRecording()) return;
		for (const auto& Actor : Actors)
			if (Actor->Modify(false)) Actor->SetActorHiddenInGame(Hide);
	}

	auto FLevelEditorCommands::BindVisibility(FLevelEditorContext& Context) -> void
	{
		auto CanEdit = [&Context] { return CanEditLevel(Context, Context.GetLevel()); };
		Outliner.MapAction(ToggleVisibility, {[this, &Context] { ApplyVisibility(Context, EVisibilityAction::Toggle); },
			[&Context, CanEdit] { return CanEdit() && !Context.GetSelectedActors().empty(); }});
		Outliner.MapAction(ShowAll, {[this, &Context] { ApplyVisibility(Context, EVisibilityAction::ShowAll); }, CanEdit});
	}
}

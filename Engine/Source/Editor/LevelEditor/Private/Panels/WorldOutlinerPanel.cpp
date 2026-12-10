#include "Panels/WorldOutlinerPanel.h"
#include "EditorSupportDelegates.h"

#include "Profiling/Profiling.h"

#include "DObject/Package.h"
#include "Panels/WorldOutlinerPresentation.h"

#include "Actors/CameraActor.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Framework/TabLayout.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transactor.h"
#include "Icons/FontAwesomeIcons.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorHelpers.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "Misc/StringHelper.h"
#include "MonaImGui.h"
#include "Actors/EditorActorSubsystem.h"

namespace Durin::LevelEditor
{
	namespace
	{
		using Helpers::ClassDisplayName;
		using StringUtils::ContainsInsensitive;

		constexpr auto ActorPayloadType = "DURIN_OUTLINER_ACTOR";
		constexpr auto FolderPayloadType = "DURIN_OUTLINER_FOLDER";

		auto AttachmentRuleName(EAttachmentTransformRule Rule) -> const char*
		{
			switch (Rule)
			{
			case EAttachmentTransformRule::KeepWorld: return "Keep World";
			case EAttachmentTransformRule::KeepRelative: return "Keep Relative";
			case EAttachmentTransformRule::SnapToTarget: return "Snap to Target";
			}
			return "Unknown";
		}

		auto DetachmentRuleName(EDetachmentTransformRule Rule) -> const char*
		{
			switch (Rule)
			{
			case EDetachmentTransformRule::KeepWorld: return "Keep World";
			case EDetachmentTransformRule::KeepRelative: return "Keep Relative";
			}
			return "Unknown";
		}

		auto LevelDisplayName(const DLevel* Level) -> std::string
		{
			if (!Level) return "No Level";
			if (const DPackage* Package = Level->GetPackage())
			{
				FPackagePath Path;
				if (FPackagePath::TryCreate(Package->GetPackagePath(), Path)) return std::string(Path.GetPackageName());
			}
			return Level->GetName().empty() ? "Transient Level" : Level->GetName();
		}

		auto IconGlyph(EWorldOutlinerIcon Icon) -> const char*
		{
			switch (Icon)
			{
			case EWorldOutlinerIcon::Camera: return Icons::Camera;
			case EWorldOutlinerIcon::DirectionalLight: return Icons::Sun;
			case EWorldOutlinerIcon::Level: return Icons::House;
			case EWorldOutlinerIcon::PlayerStart: return Icons::Flag;
			case EWorldOutlinerIcon::StaticMesh: return Icons::Cube;
			case EWorldOutlinerIcon::Actor:
			default: return Icons::Circle;
			}
		}

		auto DrawSelectionSummary(size_t ActorCount, size_t SelectedCount) -> void
		{
			const std::string FullSummary = std::format("{} actors | {} selected", ActorCount, SelectedCount);
			const std::string CompactSummary = std::format("{} selected", SelectedCount);
			ImGui::SameLine();
			const float MinimumX = ImGui::GetCursorPosX();
			const float RightX = ImGui::GetWindowContentRegionMax().x;
			const bool bUseCompactSummary = ImGui::CalcTextSize(FullSummary.c_str()).x > RightX - MinimumX;
			const std::string& Summary = bUseCompactSummary ? CompactSummary : FullSummary;
			ImGui::SetCursorPosX(std::max(MinimumX, RightX - ImGui::CalcTextSize(Summary.c_str()).x));
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("%s", Summary.c_str());
			if (bUseCompactSummary && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
				ImGui::SetTooltip("%s", FullSummary.c_str());
		}

	} // namespace

	FWorldOutlinerPanel::FWorldOutlinerPanel(FLevelEditorContext& Context, std::function<std::string(std::string_view)> InRenameLevel,
		std::function<void(const AActor*)> InFocusActor)
		: RangeSelection(Context.GetMutableSelectionSet()), RowSelection(Context.GetMutableSelectionSet()),
		  RenameLevel(std::move(InRenameLevel)), FocusActor(std::move(InFocusActor))
	{
		HierarchyChangedHandle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([this](DLevel& Level) {
			if (DisplayedLevel.Get() == &Level) bHierarchyDirty = true;
		});
	}

	FWorldOutlinerPanel::~FWorldOutlinerPanel()
	{
		FEditorSupportDelegates::ActorHierarchyChanged.Remove(HierarchyChangedHandle);
	}

	auto FWorldOutlinerPanel::ResetHierarchyCache() -> void
	{
		HierarchyModel.Reset();
		VisibleActors.clear();
		LastVisibleActors.clear();
	}

	auto FWorldOutlinerPanel::RebuildHierarchyCache(DLevel* Level) -> void
	{
		VisibleActors.clear();
		LastVisibleActors.clear();
		if (!Level)
		{
			HierarchyModel.Reset();
			return;
		}

		std::vector<FWorldOutlinerHierarchyModel::FInput> Inputs;
		Inputs.reserve(Level->GetActors().size() + Level->GetActorFolders().size());
		for (const FActorFolder& Folder : Level->GetActorFolders())
		{
			Inputs.push_back({.Key = Folder.Id, .ParentKey = Folder.ParentId, .Name = Folder.Name, .TypeLabel = "Folder"});
		}
		for (const TObjectPtr<AActor>& ActorPtr : Level->GetActors())
		{
			if (AActor* Actor = ActorPtr.Get())
			{
				const AActor* Parent = Actor->GetAttachParentActor();
				const auto ParentKey = Parent && Parent->GetOuter() == Level
					? FWorldOutlinerHierarchyModel::FKey(Parent) : FWorldOutlinerHierarchyModel::FKey(Actor->GetFolderId());
				Inputs.push_back({
					.Key = Actor,
					.ParentKey = ParentKey,
					.Name = Actor->GetActorLabel(),
					.TypeLabel = ClassDisplayName(Actor->GetClass())});
			}
		}
		HierarchyModel.Rebuild(Inputs);
		if (const FGuid FolderId = RowSelection.GetSelectedFolder(); FolderId.IsValid() && !HierarchyModel.Contains(FolderId))
			RowSelection.Reset();
	}

	auto FWorldOutlinerPanel::RebuildFilterCache(std::string_view Filter) -> void
	{
		HierarchyModel.SetFilter(Filter);
	}

	auto FWorldOutlinerPanel::IsNodeVisible(uint32 NodeIndex) const -> bool
	{
		return HierarchyModel.IsNodeVisible(NodeIndex);
	}

	auto FWorldOutlinerPanel::IsDescendantOf(const AActor* Actor, const AActor* CandidateAncestor) const -> bool
	{
		return HierarchyModel.IsDescendantOf(Actor, CandidateAncestor);
	}

	auto FWorldOutlinerPanel::DuplicateSelectedActors(FLevelEditorContext& Context) -> void
	{
		std::vector<AActor*> Actors;
		for (const auto& Actor : Context.GetSelectedActors()) Actors.push_back(Actor.Get());
		const auto Result = (Context.GetActorEditor() ? Context.GetActorEditor()->DuplicateActors(*Context.GetLevel(), Actors, {Context.IsReadOnly()}) : std::vector<TObjectPtr<AActor>>{});
		if (Result.empty()) { Context.SetError("Actor duplication failed."); return; }
		Actors.clear();
		for (const auto& Actor : Result) Actors.push_back(Actor.Get());
		Context.GetMutableSelectionSet().SetSelectedActors(Actors);
	}

	auto FWorldOutlinerPanel::SetActorVisibility(FLevelEditorContext& Context, const std::vector<TObjectPtr<AActor>>& TargetActors, bool bHidden) -> void
	{
		FScopedTransaction Transaction(bHidden ? "Hide actors" : "Show actors");
		for (const TObjectPtr<AActor>& Actor : TargetActors)
		{
			if (!Actor || Actor->IsHidden() == bHidden) continue;
			(void)Actor->Modify(false);
			Actor->SetActorHiddenInGame(bHidden);
		}
	}

	auto FWorldOutlinerPanel::ShowAllActors(FLevelEditorContext& Context) -> void
	{
		SetActorVisibility(Context, Context.GetLevel()->GetActors(), false);
	}

	auto FWorldOutlinerPanel::AreAllActorsHidden(const std::vector<TObjectPtr<AActor>>& Actors) const -> bool
	{
		return std::ranges::all_of(Actors, [](const TObjectPtr<AActor>& Actor) { return Actor && Actor->IsHidden(); });
	}

	auto FWorldOutlinerPanel::HasSelectedAncestor(const std::vector<TObjectPtr<AActor>>& Actors, AActor* Candidate) const -> bool
	{
		return std::ranges::any_of(Actors, [this, Candidate](const TObjectPtr<AActor>& Other) {
			return Other.Get() != Candidate && IsDescendantOf(Candidate, Other.Get());
		});
	}

	auto FWorldOutlinerPanel::BeginActorRename(AActor* Actor) -> void
	{
		if (!Actor) return;
		RenamingActor = Actor;
		RenamingFolder = {};
		RenameDialog.Open(Actor->GetActorLabel());
	}

	auto FWorldOutlinerPanel::BeginLevelRename(std::string_view LevelName) -> void
	{
		RenamingActor = nullptr;
		RenamingFolder = {};
		RenameDialog.Open(LevelName);
	}

	auto FWorldOutlinerPanel::BeginFolderRename(FGuid FolderId, std::string_view Name) -> void
	{
		RenamingActor = nullptr;
		RenamingFolder = FolderId;
		RenameDialog.Open(Name);
	}

	auto FWorldOutlinerPanel::CreateFolder(FLevelEditorContext& Context, FGuid ParentId, bool bMoveSelection) -> void
	{
		std::vector<AActor*> Actors;
		if (bMoveSelection)
			for (const auto& Selected : Context.GetSelectedActors()) Actors.push_back(Selected.Get());
		auto* Editor = Context.GetActorEditor();
		auto* Level = Context.GetLevel();
		const FGuid Created = Editor ? Editor->CreateActorFolder(*Level, ParentId, Actors, {Context.IsReadOnly()}) : FGuid{};
		if (!Created.IsValid())
		{
			Context.SetError("Could not create the folder.");
			return;
		}
		RowSelection.Select(Created);
		if (ParentId.IsValid()) HierarchyModel.SetExpanded(ParentId, true);
		const auto Folders = Level->GetActorFolders();
		if (const auto Folder = std::ranges::find(Folders, Created, &FActorFolder::Id); Folder != Folders.end())
			BeginFolderRename(Created, Folder->Name);
	}

	auto FWorldOutlinerPanel::DeleteFolder(FLevelEditorContext& Context, FGuid FolderId) -> void
	{
		auto* Editor = Context.GetActorEditor();
		if (!Editor || !Editor->DeleteActorFolder(*Context.GetLevel(), FolderId, {Context.IsReadOnly()}))
			Context.SetError("Could not delete the folder.");
	}

	auto FWorldOutlinerPanel::DrawActorContextMenu(FLevelEditorContext& Context, AActor* Actor, bool bPrimaryCamera, bool& bRequestDelete) -> void
	{
		if (!ImGui::BeginPopupContextItem("ActorContext")) return;
		if (!Context.IsActorSelected(Actor)) Context.GetMutableSelectionSet().SelectActor(Actor);
		if (ImGui::MenuItem("Focus", "F")) FocusActor(Actor);
		if (Context.IsReadOnly())
		{
			ImGui::Separator();
			ImGui::TextDisabled("Runtime actor");
		}
		else
		{
			ImGui::Separator();
			const bool bAllSelectedHidden = AreAllActorsHidden(Context.GetSelectedActors());
			if (ImGui::MenuItem(bAllSelectedHidden ? "Show Selected" : "Hide Selected", "H")) SetActorVisibility(Context, Context.GetSelectedActors(), !bAllSelectedHidden);
			if (ImGui::MenuItem("Show All Actors", "Ctrl+H")) ShowAllActors(Context);
			ImGui::Separator();
			if (auto* Camera = Cast<ACameraActor>(Actor))
			{
				if (bPrimaryCamera)
				{
					ImGui::BeginDisabled();
					ImGui::MenuItem("Primary Camera", nullptr, true);
					ImGui::EndDisabled();
				}
				else if (ImGui::MenuItem("Set as Primary Camera"))
				{
					FScopedTransaction Transaction("Set primary camera");
					(void)Context.GetLevel()->Modify(false);
					if (!Context.GetLevel()->SetPrimaryCameraActor(Camera))
						Context.SetError("Failed to set the primary camera.");
				}
			}
			if (ImGui::MenuItem("Rename", "F2")) BeginActorRename(Actor);
			if (ImGui::MenuItem("Duplicate", "Ctrl+D")) DuplicateSelectedActors(Context);
			if (ImGui::MenuItem("Create Folder from Selection"))
			{
				const AActor* Root = Actor;
				while (const AActor* Parent = Root->GetAttachParentActor())
				{
					if (Parent->GetOuter() != Context.GetLevel()) break;
					Root = Parent;
				}
				const auto Folders = Context.GetLevel()->GetActorFolders();
				const FGuid FolderId = Root->GetFolderId();
				CreateFolder(Context, std::ranges::contains(Folders, FolderId, &FActorFolder::Id) ? FolderId : FGuid{}, true);
			}
			if (ImGui::MenuItem("Delete", "Del")) bRequestDelete = true;
		}
		ImGui::EndPopup();
	}

	auto FWorldOutlinerPanel::DrawActorDragDrop(FLevelEditorContext& Context, AActor* Actor) -> void
	{
		if (!Context.IsReadOnly() && ImGui::BeginDragDropSource())
		{
			if (!Context.IsActorSelected(Actor)) Context.GetMutableSelectionSet().SelectActor(Actor);
			AActor* PayloadActor = Actor;
			ImGui::SetDragDropPayload(ActorPayloadType, &PayloadActor, sizeof(PayloadActor));
			ImGui::Text("Move %zu actor(s)", Context.GetSelectedActors().size());
			ImGui::EndDragDropSource();
		}
		if (!Context.IsReadOnly() && ImGui::BeginDragDropTarget())
		{
			if (ImGui::AcceptDragDropPayload(ActorPayloadType))
			{
				std::vector<AActor*> MoveActors;
				for (const TObjectPtr<AActor>& Selected : Context.GetSelectedActors())
				{
					AActor* Candidate = Selected.Get();
					if (!Candidate || Candidate == Actor || IsDescendantOf(Actor, Candidate)) continue;
					if (HasSelectedAncestor(Context.GetSelectedActors(), Candidate)) continue;
					MoveActors.push_back(Candidate);
				}
				if (!MoveActors.empty())
				{
					const auto Result = Context.GetActorEditor()
						? Context.GetActorEditor()->AttachActors(*Context.GetLevel(), MoveActors, Actor, AttachmentRule, {Context.IsReadOnly()})
						: false;
					if (!Result) Context.SetError("Actor or component edit failed.");
				}
			}
			ImGui::EndDragDropTarget();
		}
	}

	auto FWorldOutlinerPanel::RecordExpansionToggle(const FWorldOutlinerHierarchyModel::FKey& Key, bool bExpanded) -> void
	{
		if (ImGui::IsItemToggledOpen() && HierarchyModel.GetFilter().empty())
			HierarchyModel.SetExpanded(Key, bExpanded);
	}

	auto FWorldOutlinerPanel::DrawHierarchyNode(FLevelEditorContext& Context, uint32 NodeIndex, bool& bRequestDelete) -> void
	{
		if (!IsNodeVisible(NodeIndex)) return;
		const FWorldOutlinerHierarchyModel::FNode& Node = HierarchyModel.GetNodes()[NodeIndex];
		if (const auto* FolderId = std::get_if<FGuid>(&Node.Key))
		{
			DrawFolderNode(Context, Node, *FolderId, bRequestDelete);
			return;
		}
		auto* Actor = const_cast<AActor*>(static_cast<const AActor*>(std::get<const void*>(Node.Key)));
		if (!Actor) return;
		VisibleActors.push_back(Actor);
		const bool bHasVisibleChildren = std::ranges::any_of(Node.Children, [this](uint32 ChildIndex) { return IsNodeVisible(ChildIndex); });
		ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
		if (!bHasVisibleChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
		if (Context.IsActorSelected(Actor)) Flags |= ImGuiTreeNodeFlags_Selected;
		ImGui::PushID(Actor);
		const bool bPrimaryCamera = Context.GetLevel()->GetPrimaryCameraActor() == Actor;
		const std::string VisibilityIcon = Actor->IsHidden() ? std::format("{}  ", Icons::EyeSlash) : std::string();
		const char* ActorIcon = IconGlyph(ClassifyWorldOutlinerActorIcon(Actor));
		const std::string Label = bPrimaryCamera ? std::format("{}{}  {}  [Primary]", VisibilityIcon, ActorIcon, Actor->GetActorLabel()) : std::format("{}{}  {}", VisibilityIcon, ActorIcon, Actor->GetActorLabel());
		if (Actor->IsHidden()) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		ImGui::SetNextItemOpen(HierarchyModel.IsExpanded(Node.Key), ImGuiCond_Always);
		const bool bOpen = MonaImGui::CompactTreeNode("ActorNode", Flags, "%s", Label.c_str());
		RecordExpansionToggle(Node.Key, bOpen);
		if (Actor->IsHidden()) ImGui::PopStyleColor();
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nObject name: %s", Actor->GetClass()->GetName().c_str(), Actor->GetName().c_str());
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
		{
			const ImGuiIO& IO = ImGui::GetIO();
			if (IO.KeyShift)
				RangeSelection.SelectRange(Actor, LastVisibleActors.empty() ? VisibleActors : LastVisibleActors);
			else if (IO.KeyCtrl)
				Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
			else if (!Context.IsActorSelected(Actor) || Context.GetSelectedActors().size() == 1)
				Context.GetMutableSelectionSet().SelectActor(Actor);
		}
		if (ImGui::IsItemDeactivated() && ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left)
			&& !ImGui::GetDragDropPayload() && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift
			&& Context.IsActorSelected(Actor) && Context.GetSelectedActors().size() > 1)
			Context.GetMutableSelectionSet().SelectActor(Actor);
		DrawActorContextMenu(Context, Actor, bPrimaryCamera, bRequestDelete);
		DrawActorDragDrop(Context, Actor);
		if (bOpen && bHasVisibleChildren)
		{
			for (uint32 ChildIndex : Node.Children) DrawHierarchyNode(Context, ChildIndex, bRequestDelete);
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	auto FWorldOutlinerPanel::DrawFolderNode(FLevelEditorContext& Context, const FWorldOutlinerHierarchyModel::FNode& Node,
		FGuid FolderId, bool& bRequestDelete) -> void
	{
		const std::string StableId = FolderId.ToString();
		ImGui::PushID(StableId.c_str());
		const bool bHasChildren = std::ranges::any_of(Node.Children, [this](uint32 Index) { return IsNodeVisible(Index); });
		ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
		if (!bHasChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
		if (RowSelection.GetSelectedFolder() == FolderId) Flags |= ImGuiTreeNodeFlags_Selected;
		const bool bExpanded = HierarchyModel.IsExpanded(Node.Key);
		ImGui::SetNextItemOpen(bExpanded, ImGuiCond_Always);
		const bool bOpen = MonaImGui::CompactTreeNode("FolderNode", Flags, "%s  %s",
			bHasChildren && bExpanded ? Icons::FolderOpen : Icons::Folder, Node.Name.c_str());
		RecordExpansionToggle(Node.Key, bOpen);
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
			RowSelection.Select(FolderId);
		if (!Context.IsReadOnly() && ImGui::BeginDragDropSource())
		{
			ImGui::SetDragDropPayload(FolderPayloadType, &FolderId, sizeof(FolderId));
			ImGui::TextUnformatted(Node.Name.c_str());
			ImGui::EndDragDropSource();
		}
		DrawFolderDropTarget(Context, FolderId);
		if (ImGui::BeginPopupContextItem("FolderContext"))
		{
			if (ImGui::IsWindowAppearing()) RowSelection.Select(FolderId);
			ImGui::BeginDisabled(Context.IsReadOnly());
			if (ImGui::MenuItem("New Folder")) CreateFolder(Context, FolderId, false);
			if (ImGui::MenuItem("Rename", "F2")) BeginFolderRename(FolderId, Node.Name);
			if (ImGui::MenuItem("Delete Folder", "Del")) DeleteFolder(Context, FolderId);
			ImGui::EndDisabled();
			ImGui::EndPopup();
		}
		if (bOpen && bHasChildren)
		{
			for (uint32 ChildIndex : Node.Children) DrawHierarchyNode(Context, ChildIndex, bRequestDelete);
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	auto FWorldOutlinerPanel::DrawFolderDropTarget(FLevelEditorContext& Context, FGuid FolderId) -> void
	{
		if (Context.IsReadOnly() || !ImGui::BeginDragDropTarget()) return;
		auto* Editor = Context.GetActorEditor();
		auto& Level = *Context.GetLevel();
		if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(ActorPayloadType);
			Payload && Payload->DataSize == sizeof(AActor*))
		{
			AActor* Dragged = nullptr;
			std::memcpy(&Dragged, Payload->Data, sizeof(Dragged));
			if (Level.ContainsActor(Dragged) && Context.IsActorSelected(Dragged))
			{
				std::vector<AActor*> Actors;
				for (const auto& Selected : Context.GetSelectedActors())
					if (Selected) Actors.push_back(Selected.Get());
				const auto Rule = FolderId.IsValid() ? EDetachmentTransformRule::KeepWorld : DetachmentRule;
				if (!Editor || !Editor->MoveActorsToFolder(Level, Actors, FolderId, Rule, {Context.IsReadOnly()}))
					Context.SetError("Could not move the selected actors to the folder.");
				else if (FolderId.IsValid()) HierarchyModel.SetExpanded(FolderId, true);
			}
		}
		if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(FolderPayloadType);
			Payload && Payload->DataSize == sizeof(FGuid))
		{
			FGuid MovingFolder;
			std::memcpy(&MovingFolder, Payload->Data, sizeof(MovingFolder));
			if (!Editor || !Editor->MoveActorFolder(Level, MovingFolder, FolderId, {Context.IsReadOnly()}))
				Context.SetError("Could not move the folder. Check the destination and folder name.");
			else if (FolderId.IsValid()) HierarchyModel.SetExpanded(FolderId, true);
		}
		ImGui::EndDragDropTarget();
	}

	auto FWorldOutlinerPanel::DrawLevelNode(FLevelEditorContext& Context, std::string_view LevelName, bool& bRequestDelete) -> void
	{
		const auto& Key = FWorldOutlinerHierarchyModel::LevelRootKey;
		ImGui::PushID(Context.GetLevel());
		const std::string LevelLabel = std::format("{}  {}", IconGlyph(EWorldOutlinerIcon::Level), LevelName);
		ImGuiTreeNodeFlags LevelFlags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
		if (RowSelection.IsLevelSelected()) LevelFlags |= ImGuiTreeNodeFlags_Selected;
		ImGui::SetNextItemOpen(HierarchyModel.IsExpanded(Key), ImGuiCond_Always);
		const bool bLevelOpen = MonaImGui::CompactTreeNode("LevelNode", LevelFlags, "%s", LevelLabel.c_str());
		RecordExpansionToggle(Key, bLevelOpen);
		if (ImGui::IsItemHovered() && Context.GetLevel()->GetPackage()) ImGui::SetTooltip("%s", Context.GetLevel()->GetPackage()->GetPackagePath().c_str());
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
			RowSelection.Select(FWorldOutlinerRowSelection::FLevelRoot{});
		if (ImGui::BeginPopupContextItem("LevelContext"))
		{
			if (ImGui::IsWindowAppearing())
			{
				RowSelection.Select(FWorldOutlinerRowSelection::FLevelRoot{});
				ActorTypeSearchText.fill(0);
			}
			if (Context.IsReadOnly()) ImGui::BeginDisabled();
			if (ImGui::BeginMenu("Add Actors"))
			{
				ImGui::SetNextItemWidth(std::min(MonaImGui::ScaleUI(240.0f), ImGui::GetContentRegionAvail().x));
				ImGui::InputTextWithHint("###ActorTypeSearch", "Search actor types...", ActorTypeSearchText.data(), ActorTypeSearchText.size());
				for (DClass* Class : GetDerivedClasses(AActor::StaticClass(), true))
				{
					if (!CanConstructObjectOfClass(Class, AActor::StaticClass())) continue;
					const std::string DisplayName = ClassDisplayName(Class);
					if (!ContainsInsensitive(DisplayName, ActorTypeSearchText.data())) continue;
					if (ImGui::MenuItem(DisplayName.c_str()))
					{
						const auto Result = (Context.GetActorEditor() ? Context.GetActorEditor()->SpawnActor(*Context.GetLevel(), Class, FName(), FTransform{}, {Context.IsReadOnly()}) : nullptr);
						if (Result)
							Context.GetMutableSelectionSet().SelectActor(Result);
						else
							Context.SetError("Actor or component edit failed.");
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Show All Actors", "Ctrl+H")) ShowAllActors(Context);
			if (ImGui::MenuItem("New Folder")) CreateFolder(Context, {}, false);
			ImGui::Separator();
			if (ImGui::MenuItem("Rename", "F2")) BeginLevelRename(LevelName);
			if (Context.IsReadOnly()) ImGui::EndDisabled();
			ImGui::EndPopup();
		}
		DrawFolderDropTarget(Context, {});
		if (bLevelOpen)
		{
			const auto Roots = HierarchyModel.GetRootNodeIndices();
			for (uint32 RootIndex : Roots) DrawHierarchyNode(Context, RootIndex, bRequestDelete);
			if (std::ranges::none_of(Roots, [this](uint32 Index) { return IsNodeVisible(Index); }))
				ImGui::TextDisabled(HierarchyModel.GetFilter().empty() ? "No actors or folders in this level." : "No actors or folders match '%s'.", SearchText.data());
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	auto FWorldOutlinerPanel::DrawShortcuts(FLevelEditorContext& Context, std::string_view LevelName, bool& bRequestDelete) -> void
	{
		const ImGuiIO& IO = ImGui::GetIO();
		const bool bOutlinerFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (bOutlinerFocused && !IO.WantTextInput && IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) Context.GetMutableSelectionSet().SetSelectedActors(VisibleActors);
		if (bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F, false))
		{
			if (AActor* Actor = Context.GetPrimarySelectedActor(); Actor) FocusActor(Actor);
		}
		if (!Context.IsReadOnly() && bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F2, false))
		{
			if (AActor* Actor = Context.GetPrimarySelectedActor())
				BeginActorRename(Actor);
			else if (const FGuid FolderId = RowSelection.GetSelectedFolder(); FolderId.IsValid())
			{
				const auto Folders = Context.GetLevel()->GetActorFolders();
				if (const auto Folder = std::ranges::find(Folders, FolderId, &FActorFolder::Id); Folder != Folders.end())
					BeginFolderRename(FolderId, Folder->Name);
			}
			else if (RowSelection.IsLevelSelected())
				BeginLevelRename(LevelName);
		}
		if (!Context.IsReadOnly() && bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_H, false))
		{
			if (IO.KeyCtrl)
				ShowAllActors(Context);
			else if (!Context.GetSelectedActors().empty())
				SetActorVisibility(Context, Context.GetSelectedActors(), !AreAllActorsHidden(Context.GetSelectedActors()));
		}
		if (!Context.IsReadOnly() && bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
		{
			if (!Context.GetSelectedActors().empty())
				bRequestDelete = true;
			else if (const FGuid FolderId = RowSelection.GetSelectedFolder(); FolderId.IsValid())
				DeleteFolder(Context, FolderId);
		}
		if (!Context.IsReadOnly() && !Context.GetSelectedActors().empty() && bOutlinerFocused && !IO.WantTextInput && IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
			DuplicateSelectedActors(Context);
	}

	auto FWorldOutlinerPanel::DrawRenameDialog(FLevelEditorContext& Context, std::string_view LevelName) -> void
	{
		const bool bRenameActor = RenamingActor.IsValid();
		const auto Folders = Context.GetLevel()->GetActorFolders();
		const auto Folder = std::ranges::find(Folders, RenamingFolder, &FActorFolder::Id);
		const bool bRenameFolder = RenamingFolder.IsValid() && Folder != Folders.end();
		if (RenamingFolder.IsValid() && !bRenameFolder)
		{
			RenamingFolder = {};
			RenameDialog.Cancel();
		}
		const char* RenamePopupTitle = bRenameActor ? "Rename Actor###OutlinerRename"
			: bRenameFolder ? "Rename Folder###OutlinerRename" : "Rename Level###OutlinerRename";
		const std::string CurrentRenameName = bRenameActor ? RenamingActor->GetActorLabel()
			: bRenameFolder ? Folder->Name : std::string(LevelName);
		const EEditorRenameDialogResult RenameResult = RenameDialog.Draw(RenamePopupTitle, CurrentRenameName, [&](std::string_view NewName) -> std::string {
			if (bRenameFolder)
			{
				auto* Editor = Context.GetActorEditor();
				return Editor && Editor->RenameActorFolder(*Context.GetLevel(), RenamingFolder, NewName, {Context.IsReadOnly()})
					? std::string{} : "Use a unique folder name without slashes.";
			}
			if (bRenameActor)
			{
				return (Context.GetActorEditor() ? Context.GetActorEditor()->SetActorLabel(*Context.GetLevel(), RenamingActor.Get(), std::string(NewName), {Context.IsReadOnly()}) : false) ? std::string{} : "Rename failed.";
			}
			return RenameLevel(NewName);
		});
		if (RenameResult != EEditorRenameDialogResult::None)
		{
			RenamingActor = nullptr;
			RenamingFolder = {};
		}
	}

	auto FWorldOutlinerPanel::DrawDeletePopup(FLevelEditorContext& Context) -> void
	{
		if (ImGui::BeginPopupModal("Delete Actors?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings))
		{
			ImGui::Text("Delete %zu actor(s)?", PendingDeleteActors.size());
			for (size_t Index = 0; Index < std::min<size_t>(PendingDeleteActors.size(), 5); ++Index)
				if (PendingDeleteActors[Index]) ImGui::BulletText("%s", PendingDeleteActors[Index]->GetActorLabel().c_str());
			if (PendingDeleteActors.size() > 5) ImGui::TextDisabled("... and %zu more", PendingDeleteActors.size() - 5);
			ImGui::TextDisabled("This action can be undone.");
			if (ImGui::Button("Delete"))
			{
				std::vector<AActor*> Actors;
				for (const auto& Actor : PendingDeleteActors) Actors.push_back(Actor.Get());
				const auto Result = (Context.GetActorEditor() ? Context.GetActorEditor()->DestroyActors(*Context.GetLevel(), Actors, {Context.IsReadOnly()}) : false);
				if (!Result) Context.SetError("Actor or component edit failed.");
				else Context.GetMutableSelectionSet().ClearSelection();
				PendingDeleteActors.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::SameLine();
			if (ImGui::Button("Cancel"))
			{
				PendingDeleteActors.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
	}

	auto FWorldOutlinerPanel::DrawAttachmentRuleMenu() -> void
	{
		if (ImGui::Button(Icons::Link)) ImGui::OpenPopup("OutlinerAttachmentRules");
		const ImVec2 PopupAnchor = {ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + ImGui::GetStyle().ItemSpacing.y};
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
			ImGui::SetTooltip("Transform rules\nAttach: %s\nDetach: %s",
				AttachmentRuleName(AttachmentRule), DetachmentRuleName(DetachmentRule));
		ImGui::SetNextWindowPos(PopupAnchor, ImGuiCond_Appearing);
		if (!ImGui::BeginPopup("OutlinerAttachmentRules")) return;

		ImGui::TextDisabled("Attachment Transform");
		if (ImGui::RadioButton("Keep World", AttachmentRule == EAttachmentTransformRule::KeepWorld))
			AttachmentRule = EAttachmentTransformRule::KeepWorld;
		if (ImGui::RadioButton("Keep Relative", AttachmentRule == EAttachmentTransformRule::KeepRelative))
			AttachmentRule = EAttachmentTransformRule::KeepRelative;
		if (ImGui::RadioButton("Snap to Target", AttachmentRule == EAttachmentTransformRule::SnapToTarget))
			AttachmentRule = EAttachmentTransformRule::SnapToTarget;
		ImGui::Separator();
		ImGui::TextDisabled("Detachment Transform");
		if (ImGui::RadioButton("Keep World##Detach", DetachmentRule == EDetachmentTransformRule::KeepWorld))
			DetachmentRule = EDetachmentTransformRule::KeepWorld;
		if (ImGui::RadioButton("Keep Relative##Detach", DetachmentRule == EDetachmentTransformRule::KeepRelative))
			DetachmentRule = EDetachmentTransformRule::KeepRelative;
		ImGui::EndPopup();
	}

	auto FWorldOutlinerPanel::Draw(FLevelEditorContext& Context) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.WorldOutliner");
		RangeSelection.PruneAnchor();
		if (!TabLayout::BeginDockablePanel(Workspace::Type, "World Outliner", "WorldOutliner", GetOpenPtr()))
		{
			ImGui::End();
			return;
		}
		if (Context.IsReadOnly())
		{
			ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Warning), "Runtime World (read-only)");
			ImGui::Separator();
		}
		if (Context.GetLevel() == nullptr)
		{
			DisplayedLevel = nullptr;
			ResetHierarchyCache();
			RowSelection.Reset();
			RenamingFolder = {};
			RenamingActor = nullptr;
			RenameDialog.Cancel();
		}
		else
		{
			if (DisplayedLevel.Get() != Context.GetLevel())
			{
				ResetHierarchyCache();
				DisplayedLevel = Context.GetLevel();
				bHierarchyDirty = true;
				RowSelection.Reset();
				RenamingFolder = {};
				RenamingActor = nullptr;
				RenameDialog.Cancel();
			}
			if (std::exchange(bHierarchyDirty, false))
				RebuildHierarchyCache(Context.GetLevel());
		}

		if (ImGui::Button(Icons::Expand)) HierarchyModel.SetAllExpanded(true);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Expand all");
		ImGui::SameLine();
		if (ImGui::Button(Icons::Compress)) HierarchyModel.SetAllExpanded(false);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Collapse all");
		ImGui::SameLine();
		DrawAttachmentRuleMenu();
		DrawSelectionSummary(Context.GetLevel() ? Context.GetLevel()->GetActors().size() : 0, Context.GetSelectedActors().size());

		ImGui::SetNextItemWidth(-1.0f);
		ImGui::InputTextWithHint("###OutlinerSearch", "Search actors, folders or types...", SearchText.data(), SearchText.size());
		ImGui::Separator();

		if (Context.GetLevel() == nullptr)
		{
			if (ImGui::BeginChild("OutlinerHierarchy", ImVec2(0.0f, 0.0f)))
				ImGui::TextDisabled("No level is open.");
			ImGui::EndChild();
			ImGui::End();
			return;
		}
		const std::string_view Filter(SearchText.data());
		if (HierarchyModel.GetFilter() != Filter) RebuildFilterCache(Filter);

		VisibleActors.clear();
		bool bRequestDelete = false;

		const std::string LevelName = LevelDisplayName(Context.GetLevel());
		bool bHierarchyBlankClicked = false;
		if (ImGui::BeginChild("OutlinerHierarchy", ImVec2(0.0f, 0.0f)))
		{
			DrawLevelNode(Context, LevelName, bRequestDelete);
			bHierarchyBlankClicked = ImGui::IsWindowHovered()
				&& ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered();
		}
		ImGui::EndChild();

		DrawShortcuts(Context, LevelName, bRequestDelete);
		DrawRenameDialog(Context, LevelName);
		if (bRequestDelete)
		{
			PendingDeleteActors = Context.GetSelectedActors();
			ImGui::OpenPopup("Delete Actors?");
		}
		DrawDeletePopup(Context);

		if (bHierarchyBlankClicked) RowSelection.Select({});
		LastVisibleActors.swap(VisibleActors);
		ImGui::End();
	}
} // namespace Durin::LevelEditor

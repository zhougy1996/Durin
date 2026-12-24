#include "Panels/WorldOutlinerPanel.h"
#include "Workspace/ActorHierarchyDropTarget.h"

#include "Profiling/Profiling.h"

#include "Panels/WorldOutlinerPresentation.h"
#include "Panels/WorldOutlinerDragSnapshot.h"

#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Framework/TabLayout.h"
#include "Editor/EditorEngine.h"
#include "Icons/FontAwesomeIcons.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "MonaImGui.h"
#include "MonaImGuiCommands.h"

namespace Durin::LevelEditor
{
	namespace
	{
		constexpr auto OutlinerPayloadType = "DURIN_OUTLINER_ITEMS";

		auto ReadOutlinerOperation() -> std::shared_ptr<FSceneOutlinerDragDropOp>
		{
			const auto* Payload = ImGui::AcceptDragDropPayload(OutlinerPayloadType);
			if (!Payload || Payload->DataSize <= 0) return {};
			return FWorldOutlinerDragSnapshot::Decode(Payload->Data, Payload->DataSize);
		}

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

	FWorldOutlinerPanel::FWorldOutlinerPanel(FLevelEditorContext& Context,
		std::shared_ptr<const FLevelEditorCommands> InCommands, std::function<void(const AActor*)> InFocusActor)
		: RangeSelection(Context.GetMutableSelectionSet()), RowSelection(Context.GetMutableSelectionSet()),
		  Commands(std::move(InCommands)), FocusActor(std::move(InFocusActor))
	{
	}

	auto FWorldOutlinerPanel::IsNodeVisible(uint32 NodeIndex) const -> bool
	{
		return Hierarchy.GetModel().IsNodeVisible(NodeIndex);
	}

	auto FWorldOutlinerPanel::BeginRename(FLevelEditorContext& Context, FOutlinerRowKey Item) -> void
	{
		FOutlinerRenameTarget Target{Hierarchy.GetLevelKey(), Item};
		if (auto Name = Target.CurrentName(Context))
		{
			Renaming = Target;
			RenameDialog.Open(*Name);
		}
	}

	auto FWorldOutlinerPanel::CreateFolder(FLevelEditorContext& Context, FOutlinerRowKey Source) -> void
	{
		const auto Created = Commands->CreateFolder(Context, Hierarchy, RowSelection, Source);
		if (Created.IsValid()) BeginRename(Context, Created);
	}

	auto FWorldOutlinerPanel::DrawActorContextMenu(FLevelEditorContext& Context, AActor* Actor, bool& bRequestDelete) -> void
	{
		if (!ImGui::BeginPopupContextItem("ActorContext")) return;
		if (!Context.IsActorSelected(Actor)) Context.GetMutableSelectionSet().SelectActor(Actor);
		if (ImGui::MenuItem("Focus", MonaImGui::GetCommandShortcut(Commands->FocusSelection))) FocusActor(Actor);
		if (Context.IsReadOnly())
		{
			ImGui::Separator();
			ImGui::TextDisabled("Runtime actor");
		}
		else
		{
			ImGui::Separator();
			const bool bAllSelectedHidden = Commands->IsSelectionHidden(Context);
			if (ImGui::MenuItem(bAllSelectedHidden ? "Show Selected" : "Hide Selected", MonaImGui::GetCommandShortcut(Commands->ToggleVisibility)))
				Commands->Outliner.TryExecuteAction(Commands->ToggleVisibility);
			if (ImGui::MenuItem("Show All Actors", MonaImGui::GetCommandShortcut(Commands->ShowAll))) Commands->Outliner.TryExecuteAction(Commands->ShowAll);
			ImGui::Separator();
			if (ImGui::MenuItem("Rename", MonaImGui::GetCommandShortcut(Commands->Rename))) BeginRename(Context, TObjectKey<AActor>(Actor));
			if (ImGui::MenuItem("Copy", MonaImGui::GetCommandShortcut(Commands->Copy))) Commands->Outliner.TryExecuteAction(Commands->Copy);
			if (ImGui::MenuItem("Paste", MonaImGui::GetCommandShortcut(Commands->Paste))) Commands->Outliner.TryExecuteAction(Commands->Paste);
			if (ImGui::MenuItem("Duplicate", MonaImGui::GetCommandShortcut(Commands->Duplicate))) Commands->Outliner.TryExecuteAction(Commands->Duplicate);
			if (ImGui::MenuItem("Create Folder from Selection")) CreateFolder(Context, TObjectKey<AActor>(Actor));
			if (ImGui::MenuItem("Delete", MonaImGui::GetCommandShortcut(Commands->DeleteSelection))) bRequestDelete = true;
		}
		ImGui::EndPopup();
	}

	auto FWorldOutlinerPanel::DrawActorDragDrop(FLevelEditorContext& Context, AActor* Actor) -> void
	{
		if (Context.IsReadOnly()) return;
		if (ImGui::BeginDragDropSource())
		{
			if (!ImGui::GetDragDropPayload())
			{
				if (!Context.IsActorSelected(Actor)) Context.GetMutableSelectionSet().SelectActor(Actor);
				const auto Bytes = FWorldOutlinerDragSnapshot::CaptureActors(Context);
				ImGui::SetDragDropPayload(OutlinerPayloadType, Bytes.data(), Bytes.size(), ImGuiCond_Once);
			}
			else ImGui::SetDragDropPayload(OutlinerPayloadType, nullptr, 0, ImGuiCond_Once);
			ImGui::Text("Move %zu actor(s)", FWorldOutlinerDragSnapshot::ActorCount(ImGui::GetDragDropPayload()->DataSize));
			ImGui::EndDragDropSource();
		}
		if (ImGui::BeginDragDropTarget())
		{
			if (auto Operation = ReadOutlinerOperation())
			{
				FActorHierarchyDropTarget Target(Context, TObjectKey<AActor>(Actor));
				Target.AttachmentRule = AttachmentRule;
				Target.Deliver(*Operation, Hierarchy, Commands->BeforeEdit);
			}
			ImGui::EndDragDropTarget();
		}
	}

	auto FWorldOutlinerPanel::RecordExpansionToggle(const FWorldOutlinerHierarchyModel::FKey& Key, bool bExpanded) -> void
	{
		if (ImGui::IsItemToggledOpen() && Hierarchy.GetModel().GetFilter().empty())
			Hierarchy.SetExpanded(Key, bExpanded);
	}

	auto FWorldOutlinerPanel::DrawHierarchyNode(FLevelEditorContext& Context, uint32 NodeIndex, bool& bRequestDelete) -> void
	{
		if (!IsNodeVisible(NodeIndex)) return;
		const FWorldOutlinerHierarchyModel::FNode& Node = Hierarchy.GetModel().GetNodes()[NodeIndex];
		if (const auto* FolderId = std::get_if<FGuid>(&Node.Key))
		{
			DrawFolderNode(Context, Node, *FolderId, bRequestDelete);
			return;
		}
		auto* Actor = Hierarchy.Resolve(std::get<uint64>(Node.Key));
		if (!Actor) return;
		VisibleActors.push_back(Actor);
		const bool bHasVisibleChildren = std::ranges::any_of(Node.Children, [this](uint32 ChildIndex) { return IsNodeVisible(ChildIndex); });
		ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
		if (!bHasVisibleChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
		if (Context.IsActorSelected(Actor)) Flags |= ImGuiTreeNodeFlags_Selected;
		ImGui::PushID(Actor);
		const std::string VisibilityIcon = Actor->IsHidden() ? std::format("{}  ", Icons::EyeSlash) : std::string();
		const char* ActorIcon = IconGlyph(ClassifyWorldOutlinerActorIcon(Actor));
		const std::string Label = std::format("{}{}  {}", VisibilityIcon, ActorIcon, Actor->GetActorLabel());
		if (Actor->IsHidden()) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		ImGui::SetNextItemOpen(Hierarchy.GetModel().IsExpanded(Node.Key), ImGuiCond_Always);
		const bool bOpen = MonaImGui::CompactTreeNode("ActorNode", Flags, "%s", Label.c_str());
		RecordExpansionToggle(Node.Key, bOpen);
		if (Actor->IsHidden()) ImGui::PopStyleColor();
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nObject name: %s", Actor->GetClass()->GetName().c_str(), Actor->GetName().c_str());
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
		{
			const ImGuiIO& IO = ImGui::GetIO();
			if (IO.KeyShift)
				RangeSelection.RequestRange(Actor);
			else if (IO.KeyCtrl)
				Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
			else if (!Context.IsActorSelected(Actor) || Context.GetSelectedActors().size() == 1)
				Context.GetMutableSelectionSet().SelectActor(Actor);
		}
		if (ImGui::IsItemDeactivated() && ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left)
			&& !ImGui::GetDragDropPayload() && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift
			&& Context.IsActorSelected(Actor) && Context.GetSelectedActors().size() > 1)
			Context.GetMutableSelectionSet().SelectActor(Actor);
		DrawActorContextMenu(Context, Actor, bRequestDelete);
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
		const bool bExpanded = Hierarchy.GetModel().IsExpanded(Node.Key);
		ImGui::SetNextItemOpen(bExpanded, ImGuiCond_Always);
		const bool bOpen = MonaImGui::CompactTreeNode("FolderNode", Flags, "%s  %s",
			bHasChildren && bExpanded ? Icons::FolderOpen : Icons::Folder, Node.Name.c_str());
		RecordExpansionToggle(Node.Key, bOpen);
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
			RowSelection.Select(FolderId);
		if (!Context.IsReadOnly() && ImGui::BeginDragDropSource())
		{
			const FWorldOutlinerDragSnapshot Data{Hierarchy.GetLevelKey(), FolderId};
			ImGui::SetDragDropPayload(OutlinerPayloadType, &Data, sizeof(Data), ImGuiCond_Once);
			ImGui::TextUnformatted(Node.Name.c_str());
			ImGui::EndDragDropSource();
		}
		DrawFolderDropTarget(Context, FolderId);
		if (ImGui::BeginPopupContextItem("FolderContext"))
		{
			if (ImGui::IsWindowAppearing()) RowSelection.Select(FolderId);
			ImGui::BeginDisabled(Context.IsReadOnly());
			if (ImGui::MenuItem("New Folder")) CreateFolder(Context, FolderId);
			if (ImGui::MenuItem("Rename", MonaImGui::GetCommandShortcut(Commands->Rename))) BeginRename(Context, FolderId);
			if (ImGui::MenuItem("Delete Folder", MonaImGui::GetCommandShortcut(Commands->DeleteSelection)))
				Commands->DeleteFolder(Context, Hierarchy.GetLevelKey(), RowSelection, FolderId);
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
		if (auto Operation = ReadOutlinerOperation())
		{
			FActorHierarchyDropTarget Target(Context, FolderId);
			Target.DetachmentRule = DetachmentRule;
			Target.Deliver(*Operation, Hierarchy, Commands->BeforeEdit);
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
		ImGui::SetNextItemOpen(Hierarchy.GetModel().IsExpanded(Key), ImGuiCond_Always);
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
				for (const auto& Type : Commands->ActorTypes(ActorTypeSearchText.data()))
					if (ImGui::MenuItem(Type.Label.c_str())) Commands->CreateActor(Context, Hierarchy.GetLevelKey(), Type.Class);
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Show All Actors", MonaImGui::GetCommandShortcut(Commands->ShowAll))) Commands->Outliner.TryExecuteAction(Commands->ShowAll);
			if (ImGui::MenuItem("Paste", MonaImGui::GetCommandShortcut(Commands->Paste))) Commands->Outliner.TryExecuteAction(Commands->Paste);
			if (ImGui::MenuItem("New Folder")) CreateFolder(Context, FGuid{});
			ImGui::Separator();
			if (ImGui::MenuItem("Rename", MonaImGui::GetCommandShortcut(Commands->Rename))) BeginRename(Context, FGuid{});
			if (Context.IsReadOnly()) ImGui::EndDisabled();
			ImGui::EndPopup();
		}
		DrawFolderDropTarget(Context, {});
		if (bLevelOpen)
		{
			const auto Roots = Hierarchy.GetModel().GetRootNodeIndices();
			for (uint32 RootIndex : Roots) DrawHierarchyNode(Context, RootIndex, bRequestDelete);
			if (std::ranges::none_of(Roots, [this](uint32 Index) { return IsNodeVisible(Index); }))
				ImGui::TextDisabled(Hierarchy.GetModel().GetFilter().empty() ? "No actors or folders in this level." : "No actors or folders match '%s'.", SearchText.data());
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	auto FWorldOutlinerPanel::DrawShortcuts(FLevelEditorContext& Context, bool& bRequestDelete) -> void
	{
		if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) return;
		using MonaImGui::IsCommandPressed;
		if (IsCommandPressed(Commands->SelectAll)) Context.GetMutableSelectionSet().SetSelectedActors(VisibleActors);
		if (IsCommandPressed(Commands->FocusSelection)) Commands->Viewport.TryExecuteAction(Commands->FocusSelection);
		if (Context.IsReadOnly()) return;
		if (IsCommandPressed(Commands->Rename))
			BeginRename(Context, FOutlinerRenameTarget::Selected(Context, RowSelection));
		if (IsCommandPressed(Commands->ShowAll)) Commands->Outliner.TryExecuteAction(Commands->ShowAll);
		if (IsCommandPressed(Commands->ToggleVisibility)) Commands->Outliner.TryExecuteAction(Commands->ToggleVisibility);
		if (IsCommandPressed(Commands->DeleteSelection))
		{
			if (!Context.GetSelectedActors().empty())
				bRequestDelete = true;
			else if (const FGuid FolderId = RowSelection.GetSelectedFolder(); FolderId.IsValid())
				Commands->DeleteFolder(Context, Hierarchy.GetLevelKey(), RowSelection, FolderId);
		}
		if (IsCommandPressed(Commands->Paste)) Commands->Outliner.TryExecuteAction(Commands->Paste);
		else if (!Context.GetSelectedActors().empty())
		{
			if (IsCommandPressed(Commands->Copy)) Commands->Outliner.TryExecuteAction(Commands->Copy);
			if (IsCommandPressed(Commands->Duplicate)) Commands->Outliner.TryExecuteAction(Commands->Duplicate);
		}
	}

	auto FWorldOutlinerPanel::DrawRenameDialog(FLevelEditorContext& Context) -> void
	{
		if (!Renaming) return;
		const auto Name = Renaming->CurrentName(Context);
		if (!Name) RenameDialog.Cancel();
		const auto Title = std::format("{}###OutlinerRename", Renaming->Title());
		const auto Result = RenameDialog.Draw(Title.c_str(), Name.value_or(""), [&](std::string_view NewName) {
			return Commands->CommitRename(Context, *Renaming, NewName);
		});
		if (!Name || Result != EEditorRenameDialogResult::None) Renaming.reset();
	}

	auto FWorldOutlinerPanel::DrawDeletePopup(FLevelEditorContext& Context) -> void
	{
		if (ImGui::BeginPopupModal("Delete Actors?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings))
		{
			const auto& Actors = PendingDelete.Actors;
			bool Close = !PendingDelete.Matches(Context);
			if (!Close)
			{
				ImGui::Text("Delete %zu actor(s)?", Actors.size());
				for (size_t Index = 0; Index < std::min<size_t>(Actors.size(), 5); ++Index)
					ImGui::BulletText("%s", Actors[Index].ResolveObjectPtr()->GetActorLabel().c_str());
				if (Actors.size() > 5) ImGui::TextDisabled("... and %zu more", Actors.size() - 5);
				ImGui::TextDisabled("This action can be undone.");
				if (ImGui::Button("Delete"))
				{
					Commands->ConfirmDelete(Context, PendingDelete);
					Close = true;
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) Close = true;
			}
			if (Close)
			{
				PendingDelete = {};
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
		const auto PreviousLevel = Hierarchy.GetLevelKey();
		Hierarchy.Refresh(Context.GetLevel());
		if (PreviousLevel != Hierarchy.GetLevelKey())
		{
			VisibleActors.clear();
			PendingDelete = {};
			RowSelection.Reset();
			if (Renaming) DrawRenameDialog(Context);
		}
		if (const FGuid FolderId = RowSelection.GetSelectedFolder(); FolderId.IsValid() && !Hierarchy.GetModel().Contains(FolderId))
			RowSelection.Reset();

		if (ImGui::Button(Icons::Expand)) Hierarchy.SetAllExpanded(true);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Expand all");
		ImGui::SameLine();
		if (ImGui::Button(Icons::Compress)) Hierarchy.SetAllExpanded(false);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Collapse all");
		ImGui::SameLine();
		DrawAttachmentRuleMenu();
		DrawSelectionSummary(Context.GetLevel() ? Context.GetLevel()->GetActors().size() : 0, Context.GetSelectedActors().size());

		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput
			&& MonaImGui::IsCommandPressed(Commands->Search)) ImGui::SetKeyboardFocusHere();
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
		Hierarchy.SetFilter(Filter);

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

		RangeSelection.ApplyPendingRange(VisibleActors);
		DrawShortcuts(Context, bRequestDelete);
		DrawRenameDialog(Context);
		if (bRequestDelete)
		{
			PendingDelete = FOutlinerActorTargets::Capture(Context);
			ImGui::OpenPopup("Delete Actors?");
		}
		DrawDeletePopup(Context);

		if (bHierarchyBlankClicked) RowSelection.Select({});
		ImGui::End();
	}
} // namespace Durin::LevelEditor

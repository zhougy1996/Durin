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

	FWorldOutlinerPanel::FWorldOutlinerPanel(FLevelEditorContext& Context, std::function<bool(std::string_view)> InRenameLevel)
		: RangeSelection(Context.GetMutableSelectionSet()), RenameLevel(std::move(InRenameLevel))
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
		ExpandedActors.clear();
	}

	auto FWorldOutlinerPanel::RebuildHierarchyCache(DLevel* Level) -> void
	{
		VisibleActors.clear();
		LastVisibleActors.clear();
		if (!Level)
		{
			HierarchyModel.Reset();
			ExpandedActors.clear();
			return;
		}

		std::vector<FWorldOutlinerHierarchyModel::FInput> Inputs;
		Inputs.reserve(Level->GetActors().size());
		for (const TObjectPtr<AActor>& ActorPtr : Level->GetActors())
		{
			if (AActor* Actor = ActorPtr.Get())
			{
				Inputs.push_back({
					.Key = Actor,
					.ParentKey = Actor->GetAttachParentActor(),
					.Name = Actor->GetActorLabel(),
					.TypeLabel = ClassDisplayName(Actor->GetClass())});
			}
		}
		HierarchyModel.Rebuild(Inputs);
		std::erase_if(ExpandedActors, [this](const auto& Entry) { return !HierarchyModel.Contains(Entry.first); });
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
		std::vector<TObjectPtr<AActor>> AllActors;
		AllActors.reserve(HierarchyModel.GetNodes().size());
		for (const FWorldOutlinerHierarchyModel::FNode& Node : HierarchyModel.GetNodes())
			AllActors.push_back(static_cast<AActor*>(Node.Key));
		SetActorVisibility(Context, AllActors, false);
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
		bRenamingLevel = false;
		RenameDialog.Open(Actor->GetActorLabel());
	}

	auto FWorldOutlinerPanel::BeginLevelRename(std::string_view LevelName) -> void
	{
		RenamingActor = nullptr;
		bRenamingLevel = true;
		RenameDialog.Open(LevelName);
	}

	auto FWorldOutlinerPanel::DrawActorContextMenu(FLevelEditorContext& Context, AActor* Actor, bool bPrimaryCamera, bool& bRequestDelete) -> void
	{
		if (!ImGui::BeginPopupContextItem("ActorContext")) return;
		bLevelSelected = false;
		if (!Context.IsActorSelected(Actor)) Context.GetMutableSelectionSet().SelectActor(Actor);
		if (ImGui::MenuItem("Focus", "F") && Context.Viewport && Context.Viewport->FocusActor) Context.Viewport->FocusActor(Actor);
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

	auto FWorldOutlinerPanel::DrawActorNode(FLevelEditorContext& Context, uint32 NodeIndex, std::string_view Filter, bool bRestoreExpansion, bool& bRequestDelete) -> void
	{
		if (!IsNodeVisible(NodeIndex)) return;
		const FWorldOutlinerHierarchyModel::FNode& Node = HierarchyModel.GetNodes()[NodeIndex];
		AActor* Actor = static_cast<AActor*>(Node.Key);
		if (!Actor) return;
		VisibleActors.push_back(Actor);
		const bool bHasVisibleChildren = std::ranges::any_of(Node.Children, [this](uint32 ChildIndex) { return IsNodeVisible(ChildIndex); });
		ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
		if (!bHasVisibleChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
		if (Context.IsActorSelected(Actor)) Flags |= ImGuiTreeNodeFlags_Selected;
		if (!Filter.empty() || ExpandRequest != 0)
			ImGui::SetNextItemOpen(!Filter.empty() || ExpandRequest > 0, ImGuiCond_Always);
		else if (bRestoreExpansion)
		{
			if (const auto It = ExpandedActors.find(Actor); It != ExpandedActors.end()) ImGui::SetNextItemOpen(It->second, ImGuiCond_Always);
		}
		ImGui::PushID(Actor);
		const bool bPrimaryCamera = Context.GetLevel()->GetPrimaryCameraActor() == Actor;
		const std::string VisibilityIcon = Actor->IsHidden() ? std::format("{}  ", Icons::EyeSlash) : std::string();
		const char* ActorIcon = IconGlyph(ClassifyWorldOutlinerActorIcon(Actor));
		const std::string Label = bPrimaryCamera ? std::format("{}{}  {}  [Primary]", VisibilityIcon, ActorIcon, Actor->GetActorLabel()) : std::format("{}{}  {}", VisibilityIcon, ActorIcon, Actor->GetActorLabel());
		if (Actor->IsHidden()) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		const bool bOpen = MonaImGui::CompactTreeNode("ActorNode", Flags, "%s", Label.c_str());
		if (Actor->IsHidden()) ImGui::PopStyleColor();
		if (Filter.empty()) ExpandedActors[Actor] = bOpen;
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nObject name: %s", Actor->GetClass()->GetName().c_str(), Actor->GetName().c_str());
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
		{
			bLevelSelected = false;
			const ImGuiIO& IO = ImGui::GetIO();
			if (IO.KeyShift)
				RangeSelection.SelectRange(Actor, LastVisibleActors.empty() ? VisibleActors : LastVisibleActors);
			else if (IO.KeyCtrl)
				Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
			else
				Context.GetMutableSelectionSet().SelectActor(Actor);
		}
		DrawActorContextMenu(Context, Actor, bPrimaryCamera, bRequestDelete);
		DrawActorDragDrop(Context, Actor);
		if (bOpen && bHasVisibleChildren)
		{
			for (uint32 ChildIndex : Node.Children) DrawActorNode(Context, ChildIndex, Filter, bRestoreExpansion, bRequestDelete);
			ImGui::TreePop();
		}
		ImGui::PopID();
	}

	auto FWorldOutlinerPanel::DrawLevelDragDrop(FLevelEditorContext& Context) -> void
	{
		if (Context.IsReadOnly() || !ImGui::BeginDragDropTarget()) return;
		if (ImGui::AcceptDragDropPayload(ActorPayloadType))
		{
			std::vector<AActor*> Actors;
			for (const auto& Selected : Context.GetSelectedActors())
			{
				auto* Actor = Selected.Get();
				if (!Actor || !Actor->GetAttachParentActor() || HasSelectedAncestor(Context.GetSelectedActors(), Actor)) continue;
				Actors.push_back(Actor);
			}
			if (!Actors.empty())
			{
				const auto Result = Context.GetActorEditor()
					? Context.GetActorEditor()->DetachActors(*Context.GetLevel(), Actors, DetachmentRule, {Context.IsReadOnly()})
					: false;
				if (!Result) Context.SetError("Actor or component edit failed.");
			}
		}
		ImGui::EndDragDropTarget();
	}

	auto FWorldOutlinerPanel::DrawLevelNode(FLevelEditorContext& Context, std::string_view LevelName, std::string_view Filter, bool bRestoreExpansion, bool& bRequestDelete) -> void
	{
		if (!Filter.empty() || ExpandRequest != 0)
			ImGui::SetNextItemOpen(!Filter.empty() || ExpandRequest > 0, ImGuiCond_Always);
		else
			ImGui::SetNextItemOpen(true, ImGuiCond_Once);
		ImGui::PushID(Context.GetLevel());
		const std::string LevelLabel = std::format("{}  {}", IconGlyph(EWorldOutlinerIcon::Level), LevelName);
		ImGuiTreeNodeFlags LevelFlags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
		if (bLevelSelected) LevelFlags |= ImGuiTreeNodeFlags_Selected;
		const bool bLevelOpen = MonaImGui::CompactTreeNode("LevelNode", LevelFlags, "%s", LevelLabel.c_str());
		if (ImGui::IsItemHovered() && Context.GetLevel()->GetPackage()) ImGui::SetTooltip("%s", Context.GetLevel()->GetPackage()->GetPackagePath().c_str());
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
		{
			Context.GetMutableSelectionSet().ClearSelection();
			bLevelSelected = true;
		}
		if (ImGui::BeginPopupContextItem("LevelContext"))
		{
			Context.GetMutableSelectionSet().ClearSelection();
			bLevelSelected = true;
			if (Context.IsReadOnly()) ImGui::BeginDisabled();
			if (ImGui::IsWindowAppearing()) ActorTypeSearchText.fill(0);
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
						{
							Context.GetMutableSelectionSet().SelectActor(Result);
							bLevelSelected = false;
						}
						else
							Context.SetError("Actor or component edit failed.");
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::MenuItem("Show All Actors", "Ctrl+H")) ShowAllActors(Context);
			ImGui::Separator();
			if (ImGui::MenuItem("Rename", "F2")) BeginLevelRename(LevelName);
			if (Context.IsReadOnly()) ImGui::EndDisabled();
			ImGui::EndPopup();
		}
		DrawLevelDragDrop(Context);
		if (bLevelOpen)
		{
			for (uint32 RootIndex : HierarchyModel.GetRootNodeIndices()) DrawActorNode(Context, RootIndex, Filter, bRestoreExpansion, bRequestDelete);
			if (VisibleActors.empty()) ImGui::TextDisabled(Filter.empty() ? "No actors in this level." : "No actors match '%s'.", SearchText.data());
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
			if (AActor* Actor = Context.GetPrimarySelectedActor(); Actor && Context.Viewport && Context.Viewport->FocusActor) Context.Viewport->FocusActor(Actor);
		}
		if (!Context.IsReadOnly() && bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F2, false))
		{
			if (AActor* Actor = Context.GetPrimarySelectedActor())
				BeginActorRename(Actor);
			else if (bLevelSelected)
				BeginLevelRename(LevelName);
		}
		if (!Context.IsReadOnly() && bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_H, false))
		{
			if (IO.KeyCtrl)
				ShowAllActors(Context);
			else if (!Context.GetSelectedActors().empty())
				SetActorVisibility(Context, Context.GetSelectedActors(), !AreAllActorsHidden(Context.GetSelectedActors()));
		}
		if (!Context.IsReadOnly() && !Context.GetSelectedActors().empty() && bOutlinerFocused && !IO.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false))
			bRequestDelete = true;
		if (!Context.IsReadOnly() && !Context.GetSelectedActors().empty() && bOutlinerFocused && !IO.WantTextInput && IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
			DuplicateSelectedActors(Context);
	}

	auto FWorldOutlinerPanel::DrawRenameDialog(FLevelEditorContext& Context, std::string_view LevelName) -> void
	{
		const bool bRenameActor = RenamingActor.IsValid();
		const char* RenamePopupTitle = bRenameActor ? "Rename Actor###OutlinerRename" : "Rename Level###OutlinerRename";
		const std::string CurrentRenameName = bRenameActor ? RenamingActor->GetActorLabel() : std::string(LevelName);
		const EEditorRenameDialogResult RenameResult = RenameDialog.Draw(RenamePopupTitle, CurrentRenameName, [&](std::string_view NewName) -> std::string {
			if (bRenameActor)
			{
				return (Context.GetActorEditor() ? Context.GetActorEditor()->SetActorLabel(*Context.GetLevel(), RenamingActor.Get(), std::string(NewName), {Context.IsReadOnly()}) : false) ? std::string{} : "Rename failed.";
			}
			return RenameLevel(NewName) ? std::string() : "Failed to rename level.";
		});
		if (RenameResult != EEditorRenameDialogResult::None)
		{
			RenamingActor = nullptr;
			bRenamingLevel = false;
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
			bLevelSelected = false;
			bRenamingLevel = false;
			RenamingActor = nullptr;
			RenameDialog.Cancel();
		}
		else
		{
			if (DisplayedLevel.Get() != Context.GetLevel())
			{
				DisplayedLevel = Context.GetLevel();
				bHierarchyDirty = true;
				bLevelSelected = false;
				bRenamingLevel = false;
				RenamingActor = nullptr;
				RenameDialog.Cancel();
			}
			if (std::exchange(bHierarchyDirty, false))
				RebuildHierarchyCache(Context.GetLevel());
		}

		if (ImGui::Button(Icons::Expand)) ExpandRequest = 1;
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Expand all");
		ImGui::SameLine();
		if (ImGui::Button(Icons::Compress)) ExpandRequest = -1;
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Collapse all");
		ImGui::SameLine();
		DrawAttachmentRuleMenu();
		DrawSelectionSummary(HierarchyModel.GetNodes().size(), Context.GetSelectedActors().size());

		ImGui::SetNextItemWidth(-1.0f);
		ImGui::InputTextWithHint("###OutlinerSearch", "Search actors or types...", SearchText.data(), SearchText.size());
		ImGui::Separator();

		if (Context.GetLevel() == nullptr)
		{
			if (ImGui::BeginChild("OutlinerHierarchy", ImVec2(0.0f, 0.0f)))
				ImGui::TextDisabled("No level is open.");
			ImGui::EndChild();
			ExpandRequest = 0;
			ImGui::End();
			return;
		}
		const std::string_view Filter(SearchText.data());
		if (HierarchyModel.GetFilter() != Filter) RebuildFilterCache(Filter);
		const bool bRestoreExpansion = bWasSearching && Filter.empty();

		VisibleActors.clear();
		bool bRequestDelete = false;

		const std::string LevelName = LevelDisplayName(Context.GetLevel());
		bool bHierarchyBlankClicked = false;
		if (ImGui::BeginChild("OutlinerHierarchy", ImVec2(0.0f, 0.0f)))
		{
			DrawLevelNode(Context, LevelName, Filter, bRestoreExpansion, bRequestDelete);
			bHierarchyBlankClicked = ImGui::IsWindowHovered()
				&& ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered();
		}
		ImGui::EndChild();
		ExpandRequest = 0;
		bWasSearching = !Filter.empty();

		DrawShortcuts(Context, LevelName, bRequestDelete);
		DrawRenameDialog(Context, LevelName);
		if (bRequestDelete)
		{
			PendingDeleteActors = Context.GetSelectedActors();
			ImGui::OpenPopup("Delete Actors?");
		}
		DrawDeletePopup(Context);

		if (bHierarchyBlankClicked)
		{
			Context.GetMutableSelectionSet().ClearSelection();
			bLevelSelected = false;
		}
		LastVisibleActors.swap(VisibleActors);
		ImGui::End();
	}
} // namespace Durin::LevelEditor

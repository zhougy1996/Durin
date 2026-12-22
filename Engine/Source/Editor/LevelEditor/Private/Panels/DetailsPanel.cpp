#include "LevelDetailCustomization.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "Panels/DetailsPanel.h"

#include "Profiling/Profiling.h"
#include "Panels/DetailsPanelTargeting.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "Components/ActorComponent.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Workspace/LevelEditorContext.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"
#include "Editor/EditorEngine.h"
#include "Framework/TabLayout.h"
#include "ILevelEditor.h"
#include "LevelEditorSelectionSet.h"
#include "Workspace/LevelEditorHelpers.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "LevelEditorCustomizations.h"
#include "Settings/LevelEditorWorkspaceSettings.h"
#include "Math/Color.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto DrawCenteredEmptyState(const char* Message) -> void
		{
			const ImVec2 Cursor = ImGui::GetCursorPos();
			const ImVec2 Available = ImGui::GetContentRegionAvail();
			const ImVec2 TextSize = ImGui::CalcTextSize(Message);
			ImGui::SetCursorPos({
				Cursor.x + FMath::Max((Available.x - TextSize.x) * 0.5f, 0.0f),
				Cursor.y + FMath::Max((Available.y - TextSize.y) * 0.5f, 0.0f),
			});
			ImGui::TextDisabled("%s", Message);
		}

		auto ApplyPanelContentPadding() -> void
		{
			ImGui::SetCursorPos(ImGui::GetCursorPos() + ImGui::GetStyle().WindowPadding);
		}

		auto DrawObjectIdentity(const DObject* Object) -> void
		{
			if (!Object) return;

			const std::string TypeName = Helpers::ClassDisplayName(Object->GetClass());
			if (const auto* Actor = Cast<AActor>(Object))
			{
				ImGui::TextUnformatted(Actor->GetActorLabel().c_str());
				ImGui::SameLine();
				ImGui::TextDisabled("(%s)", TypeName.c_str());
				return;
			}
			const bool bUsesDefaultName = Object->GetClass()
				&& Object->GetName() == Object->GetClass()->GetDefaultObjectName();
			if (bUsesDefaultName) ImGui::TextUnformatted(TypeName.c_str());
			else MonaImGui::TextName(Object->GetFName());
			if (!bUsesDefaultName)
			{
				ImGui::SameLine();
				ImGui::TextDisabled("(%s)", TypeName.c_str());
			}
		}
	} // namespace

	FDetailsPanel::FDetailsPanel(ILevelEditor& InEditor, FLevelEditorWorkspaceSettings& InWorkspaceSettings, FDetailsAssetActions InAssetActions,
		std::function<bool()> InPrepareDelete)
		: Editor(InEditor)
		, WorkspaceSettings(InWorkspaceSettings)
		, AssetActions(std::move(InAssetActions))
		, ComponentTree(std::move(InPrepareDelete))
		, ComponentPaneRatio(InWorkspaceSettings.GetDetailsPaneRatio())
	{
	}

	FDetailsPanel::~FDetailsPanel()
	{
		DetailsView->FinishActiveEdit({.ReportPropertyError = [](std::string Error) {
			DURIN_ERROR("Could not finish the property edit: {}", Error);
		}}, true);
	}

	auto FDetailsPanel::Draw(FLevelEditorContext& Context) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.Details");
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		const bool bPanelVisible = TabLayout::BeginDockablePanel(
			Workspace::Type, "Details", "Details", GetOpenPtr());
		ImGui::PopStyleVar();
		if (!bPanelVisible)
		{
			if (!RequestDeactivate()) SetOpen(true);
			ImGui::End();
			return;
		}

		auto* Selection = Editor.GetMutableSelectionSet();
		AActor* Actor = Selection ? Selection->GetPrimarySelectedActor() : nullptr;
		if (Actor == nullptr)
		{
			auto* World = Context.GetWorld();
			auto* Partition = World ? World->GetWorldPartition() : nullptr;
			if ((PropertyActor || !Partition) && !RequestDeactivate())
			{
				ApplyPanelContentPadding();
				ImGui::TextDisabled("The active property preview must be restored before changing selection.");
				ImGui::End();
				return;
			}
			PropertyActor = nullptr;
			if (Selection) Selection->SelectComponent(nullptr);
			ComponentTree.ResetRenameState();
			if (Partition)
			{
				ApplyPanelContentPadding();
				ImGui::TextUnformatted("World Partition");
				ImGui::SameLine();
				if (ImGui::Button(bShowPartitionBudget ? "Grid settings" : "Streaming budgets") && RequestDeactivate())
					bShowPartitionBudget = !bShowPartitionBudget;
				DrawReflectedProperties(bShowPartitionBudget ? static_cast<DObject*>(Partition) : Partition->GetRuntimePartition());
			}
			else DrawCenteredEmptyState("Select an actor to view its details.");
			ImGui::End();
			return;
		}

		if (PropertyActor.Get() != Actor)
		{
			if (!RequestDeactivate())
			{
				Actor = PropertyActor.Get();
			}
			else
			{
				PropertyActor = Actor;
				Selection->SelectComponent(DetailsPanelTargeting::ResolveDefaultComponent(Actor));
				ComponentTree.ResetRenameState();
			}
		}
		if (!Actor)
		{
			ImGui::End();
			return;
		}
		Selection->SelectComponent(DetailsPanelTargeting::ResolveSelectedComponent(Actor, Selection->GetSelectedComponent()));

		if (Editor.IsReadOnly()) ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Warning), "Runtime values (read-only)");
		if (Selection->GetSelectedActors().size() > 1)
		{
			const auto& Actors = Selection->GetSelectedActors();
			if (const auto State = DetailsPanelTargeting::GetVolumeSelection(Actors))
			{
				ImGui::TextDisabled("%zu volumes selected. Other fields edit the primary actor.", Actors.size());
				ImGui::BeginDisabled(Editor.IsReadOnly());
				const auto Flag = [&](const char* Label, FName Name, bool Value, bool Mixed) {
					if (ImGui::Checkbox(Label, &Value)) DetailsPanelTargeting::SetVolumeFlag(Actors, Name, Value);
					if (Mixed) { ImGui::SameLine(); ImGui::TextDisabled("(mixed)"); }
				};
				Flag("Enabled##AllVolumes", "bEnabled", State->Enabled, State->MixedEnabled);
				Flag("Infinite Extent (Unbound)##AllVolumes", "bUnbound", State->Unbound, State->MixedUnbound);
				ImGui::EndDisabled();
			}
			else ImGui::TextDisabled("%zu actors selected. Editing primary actor only.", Actors.size());
		}
		const float SplitterThickness = MonaImGui::GetUIStyleMetrics().SplitterThickness;
		const float AvailableHeight = ImGui::GetContentRegionAvail().y;
		const float UsableHeight = FMath::Max(AvailableHeight - SplitterThickness, 0.0f);
		float ComponentHeight = UsableHeight * ComponentPaneRatio;
		if (WorkspaceSettings.IsDetailsPaneAutoSized())
		{
			const float ComponentRowCount = static_cast<float>(Actor->GetComponents().size() + 1);
			const float PreferredHeight = ImGui::GetStyle().WindowPadding.y * 2.0f
				+ ImGui::GetFrameHeightWithSpacing()
				+ ComponentRowCount * ImGui::GetTextLineHeightWithSpacing();
			const float MinimumHeight = FMath::Min(MonaImGui::ScaleUI(90.0f), UsableHeight);
			const float MaximumHeight = FMath::Max(MinimumHeight, FMath::Min(
				UsableHeight * 0.30f, UsableHeight - MonaImGui::ScaleUI(120.0f)));
			ComponentHeight = std::clamp(PreferredHeight, MinimumHeight, MaximumHeight);
			if (UsableHeight > 0.0f) ComponentPaneRatio = ComponentHeight / UsableHeight;
		}
		if (UsableHeight >= MonaImGui::ScaleUI(220.0f))
		{
			ComponentHeight = std::clamp(ComponentHeight, MonaImGui::ScaleUI(90.0f), UsableHeight - MonaImGui::ScaleUI(120.0f));
		}

		if (ImGui::BeginChild("DetailsComponents", ImVec2(0.0f, ComponentHeight),
			ImGuiChildFlags_AlwaysUseWindowPadding))
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.Details.ComponentTree");
			ComponentTree.Draw(Editor, Actor);
		}
		ImGui::EndChild();

		if (MonaImGui::DrawSplitter("DetailsSplitter", MonaImGui::EUISplitterAxis::Y, ImGui::GetContentRegionAvail().x, UsableHeight, MonaImGui::ScaleUI(90.0f), MonaImGui::ScaleUI(120.0f), ComponentPaneRatio))
		{
			WorkspaceSettings.SetDetailsPaneRatio(ComponentPaneRatio);
			WorkspaceSettings.SetDetailsPaneAutoSized(false);
		}
		if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			WorkspaceSettings.SetDetailsPaneAutoSized(true);
		MonaImGui::PropertyEdit::ShowLabelTooltip("Drag to resize. Double-click to fit components.");

		if (ImGui::BeginChild("DetailsProperties", ImVec2(0.0f, 0.0f),
			ImGuiChildFlags_AlwaysUseWindowPadding,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
		{
			DObject* InspectedObject = Selection->GetSelectedComponent() ? static_cast<DObject*>(Selection->GetSelectedComponent()) : static_cast<DObject*>(Actor);
			const bool bGeneratedSelection = Selection->GetSelectedComponent()
				&& Selection->GetSelectedComponent()->GetCreationMethod() == EComponentCreationMethod::Generated;
			if (bGeneratedSelection) ImGui::TextDisabled("Generated component diagnostics (read-only)");
			if (Editor.IsReadOnly() || bGeneratedSelection) ImGui::BeginDisabled();
			DrawReflectedProperties(InspectedObject);
			if (Editor.IsReadOnly() || bGeneratedSelection) ImGui::EndDisabled();
		}
		ImGui::EndChild();
		ImGui::End();
	}

	auto FDetailsPanel::DrawReflectedProperties(DObject* Object) -> void
	{
		const FPropertyViewContext ViewContext = MakePropertyViewContext();
		DetailsView->SetObject(Object);
		if (!DetailsView->PrepareToDraw(ViewContext))
		{
			return;
		}
		if (!Object)
		{
			ImGui::TextDisabled("Nothing to inspect.");
			return;
		}

		DrawObjectIdentity(Object);
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputTextWithHint("##PropertySearch", "Search properties...", PropertySearchText.data(), PropertySearchText.size());
		if (!ImGui::BeginChild("DetailsPropertyRows", ImVec2(0.0f, 0.0f)))
		{
			DetailsView->EndInteractionFrame(ViewContext);
			ImGui::EndChild();
			return;
		}

		FLevelDetailHostContext Host(Editor);
		DetailsView->Draw(ViewContext, {
			.SearchText = PropertySearchText.data(),
			.PropertyTableId = "DetailsPropertyTable",
			.HostContext = &Host,
			.bCacheLayout = true});
		ImGui::EndChild();
	}

	auto FDetailsPanel::MakePropertyViewContext() const -> FPropertyViewContext
	{
		const auto* Selection = Editor.GetSelectionSet();
		const auto* Component = Selection ? Selection->GetSelectedComponent() : nullptr;
		return {
			.ReportError = [this](std::string Error) { Editor.ReportEditError(std::move(Error)); },
			.RevealAsset = AssetActions.RevealAsset,
			.OpenAsset = AssetActions.OpenAsset,
			.bReadOnly = Editor.IsReadOnly() || (Component && Component->GetCreationMethod() == EComponentCreationMethod::Generated),
		};
	}

	auto FDetailsPanel::RequestDeactivate() -> bool
	{
		return DetailsView->FinishActiveEdit(MakePropertyViewContext(), true);
	}
} // namespace Durin::LevelEditor

#pragma once

#include "CoreMinimal.h"

#include "Toolkits/AssetEditorTypes.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "Framework/TabLayout.h"
#include "Widgets/MonaImGuiWidgets.h"

namespace Durin::MaterialEditor::Workspace
{
	inline const FAssetEditorToolkitId Type("MaterialEditor");
	inline constexpr std::string_view RootKey = "MaterialEditor";
	inline const FAssetEditorToolkitId CollectionType(
		"MaterialParameterCollectionEditor");
	inline constexpr std::string_view CollectionRootKey =
		"MaterialParameterCollectionEditor";
	inline constexpr uint32 LayoutVersion = 4;
	inline constexpr uint32 FunctionLayoutVersion = 5;
	// Preserve the persisted layout slot across view renames.
	inline constexpr std::string_view EditorViewLayoutSlot = "Document";

	// Isolates panel docking and persisted layouts for each material view.
	inline auto MakeDockType(std::string_view PresentationKey)
		-> FAssetEditorToolkitId
	{
		return FAssetEditorToolkitId(std::format("MaterialEditor.{}", PresentationKey));
	}

	inline auto BuildDefaultLayout(
		const FAssetEditorToolkitId& DockType, const ImVec2& Size, bool bFunction = false) -> void
	{
		const ImGuiID DockSpaceId = TabLayout::MakeDockSpaceId(DockType, bFunction ? FunctionLayoutVersion : LayoutVersion);
		ImGui::DockBuilderRemoveNode(DockSpaceId);
		ImGui::DockBuilderAddNode(DockSpaceId, ImGuiDockNodeFlags_DockSpace);
		ImGui::DockBuilderSetNodeSize(DockSpaceId, Size);
		ImGui::DockBuilderGetNode(DockSpaceId)->WindowClass = TabLayout::MakeWindowClass(DockType);

		ImGuiID GraphId = DockSpaceId;
		ImGuiID PreviewId = GraphId;
		ImGuiID DetailsId = GraphId;
		ImGuiID DiagnosticsId = GraphId;
		if (Size.x >= MonaImGui::ScaleUI(980.0f))
		{
			ImGuiID LeftId = ImGui::DockBuilderSplitNode(GraphId, ImGuiDir_Left, 0.30f, nullptr, &GraphId);
			PreviewId = ImGui::DockBuilderSplitNode(LeftId, ImGuiDir_Up, 0.42f, nullptr, &LeftId);
			DetailsId = LeftId;
			DiagnosticsId = DetailsId;
		}
		// Small initial windows use real dock tabs; resizing never overwrites the user's arrangement.
		const auto DockPanel = [&](const char* Label, const char* Key, ImGuiID NodeId) {
			const auto Name = TabLayout::MakePanelWindowName(Label, DockType, Key);
			ImGui::DockBuilderDockWindow(Name.c_str(), NodeId);
		};
		DockPanel("Material Graph", "Graph", GraphId);
		DockPanel("Preview", "Preview", PreviewId);
		DockPanel("Details", "Details", DetailsId);
		if (bFunction) DockPanel("Inputs", "Inputs", DetailsId);
		else
		{
			DockPanel("Parameters", "Parameters", DetailsId);
			DockPanel("Diagnostics", "Diagnostics", DiagnosticsId);
		}
		ImGui::DockBuilderFinish(DockSpaceId);
	}

}

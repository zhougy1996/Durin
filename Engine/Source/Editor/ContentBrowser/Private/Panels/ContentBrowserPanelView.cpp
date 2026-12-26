#include "ContentBrowserItemAttributeHelpers.h"

#include "Profiling/Profiling.h"
#include "Panels/ContentBrowserPanelView.h"
#include "Misc/ContentFilesystem.h"

#include "Panels/ContentBrowserItemView.h"

#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Asset/AssetDragDrop.h"
#include "Asset/MAssetDragDrop.h"
#include "Application/MonaApplication.h"
#include "Framework/TabLayout.h"
#include "Icons/FontAwesomeIcons.h"
#include "Misc/Paths.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiWidgets.h"
#include "MonaCoreGlobals.h"
#include "MonaUIBackend.h"
#include "Math/Vector.h"

namespace Durin::ContentBrowser::Private
{
	using ContentBrowserItemView::FGridMetrics;

	namespace
	{
		using ContentStorage::Filesystem::NormalizePath;

		std::weak_ptr<const FDragSnapshot> ActiveDragSnapshot;
		uint64 DragSerial = 0;
		ImGuiID BrowserDragSource = 0, BrowserDragParent = 0;

		enum class EToolbarLayout : uint8
		{
			Narrow,
			Compact,
			Full,
		};

		auto DrawToolbarIconButton(const char* Icon, const char* Id) -> bool
		{
			return MonaImGui::ToolbarIconButton(Icon, Id);
		}

		constexpr auto ResolveToolbarLayout(
			float AvailableWidth, float CompactMinimumWidth,
			float FullMinimumWidth) -> EToolbarLayout
		{
			if (AvailableWidth >= FullMinimumWidth) return EToolbarLayout::Full;
			if (AvailableWidth >= CompactMinimumWidth) return EToolbarLayout::Compact;
			return EToolbarLayout::Narrow;
		}

		constexpr ImGuiTableFlags DetailsTableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable | ImGuiTableFlags_SortMulti | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_NoSavedSettings;
		constexpr float FullToolbarWidth = 900.0f;
		constexpr float CompactToolbarWidth = 620.0f;
		constexpr float MinimumTreeWidth = 145.0f;
		constexpr float MinimumContentWidth = 240.0f;
		constexpr float MinimumContentHeight = 80.0f;
	} // namespace

	auto FContentBrowserPanel::TickWhenHidden() -> void
	{
		if (AdmissionState != EAdmissionState::Accepting)
			return;
		// Drag payloads may stay live after the drawer dismisses.
		if (Immediate && !Immediate->HasActiveDrag())
		{
			Immediate.reset();
			ThumbnailReferences->CancelPendingRequests();
		}
		Tick();
	}

	auto FContentBrowserPanel::DrawContents(bool bInAllowAssetMutation) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting || !Retained.expired())
			return;
		bAllowAssetMutation = bInAllowAssetMutation;
		if (Immediate && !Immediate->HasActiveDrag()) Immediate->ResetDrag();
		Tick();
		if (AdmissionState != EAdmissionState::Accepting) return;
		ImmediateView().DrawBrowserContents();
		SaveViewSettings();
	}

	auto FContentBrowserPanel::DrawHostPresenters(
		bool bInAllowAssetMutation) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("ContentBrowser.HostPresenters");
		if (AdmissionState != EAdmissionState::Accepting)
			return;
		bAllowAssetMutation = bInAllowAssetMutation;
		const auto Presenters = CaptureHostPresenters();
		for (const auto& Extension : *Presenters)
			(void)DrawHostPresentation(
				Extension, bInAllowAssetMutation, {.Lifetime = ExtensionLifetime, .bHasLifetime = true, .AssetEditors = HostContext.AssetEditors});
	}

	auto FContentBrowserPanel::ImmediateView() -> FContentBrowserImGuiView&
	{
		if (!Immediate) Immediate = std::make_unique<FContentBrowserImGuiView>(*this);
		return *Immediate;
	}

	auto FContentBrowserImGuiView::HasActiveDrag() const -> bool
	{
		return DragSnapshot && ImGui::GetCurrentContext() && ImGui::GetDragDropPayload();
	}

	auto FContentBrowserImGuiView::SelectItem(size_t Index) -> void
	{
		const auto& IO = ImGui::GetIO();
		Browser.SelectItem(Index, IO.KeyShift, IO.KeyCtrl);
	}

	auto FContentBrowserImGuiView::QueueTreeAction(std::function<void()> Action) -> void
	{
		check(!DeferredTreeAction);
		if (DeferredTreeAction) return;
		DeferredTreeAction = std::move(Action);
	}

	auto FContentBrowserImGuiView::QueueContentAction(std::function<void()> Action) -> void
	{
		check(!DeferredContentAction);
		if (DeferredContentAction) return;
		DeferredContentAction = std::move(Action);
	}

	auto FContentBrowserImGuiView::ExecuteTreeAction() -> void
	{
		if (!DeferredTreeAction) return;
		auto Action = std::move(DeferredTreeAction);
		DeferredTreeAction = {};
		Action();
	}

	auto FContentBrowserImGuiView::ExecuteContentAction() -> void
	{
		if (!DeferredContentAction) return;
		auto Action = std::move(DeferredContentAction);
		DeferredContentAction = {};
		Action();
	}

	auto FContentBrowserImGuiView::DrawBrowserContents() -> void
	{
		DrawToolbar();

		const float AvailableWidth = ImGui::GetContentRegionAvail().x;
		const MonaImGui::FUIStyleMetrics Metrics = MonaImGui::GetUIStyleMetrics();
		const float SplitterWidth = Metrics.SplitterThickness;
		const float ScaledMinimumTreeWidth = MonaImGui::ScaleUI(MinimumTreeWidth);
		const float ScaledMinimumContentWidth = MonaImGui::ScaleUI(MinimumContentWidth);
		const float TreeWidth = std::clamp(AvailableWidth * Browser.DirectoryTreeWidth, ScaledMinimumTreeWidth, std::max(ScaledMinimumTreeWidth, AvailableWidth - ScaledMinimumContentWidth));
		const float ContentHeight = std::max(MonaImGui::ScaleUI(MinimumContentHeight), ImGui::GetContentRegionAvail().y);
		if (ImGui::BeginChild("ContentBrowserTree", ImVec2(TreeWidth, ContentHeight), ImGuiChildFlags_Borders)) DrawDirectoryTree();
		ImGui::EndChild();
		ExecuteTreeAction();
		ImGui::SameLine();
		MonaImGui::DrawSplitter("ContentBrowserSplitter", MonaImGui::EUISplitterAxis::X, ContentHeight, AvailableWidth, ScaledMinimumTreeWidth, ScaledMinimumContentWidth, Browser.DirectoryTreeWidth);
		Browser.DirectoryTreeWidth = std::clamp(Browser.DirectoryTreeWidth,
			FPresentationSettings::MinimumTreeRatio, FPresentationSettings::MaximumTreeRatio);
		ImGui::SameLine();
		if (ImGui::BeginChild("ContentBrowserItems", ImVec2(0.0f, ContentHeight), ImGuiChildFlags_Borders)) DrawContentArea();
		ImGui::EndChild();
		// Context-menu actions can rebuild items, so execute them only after both browser panes
		// have finished traversing their current frame snapshots.
		ExecuteContentAction();
		DrawDialogs();
	}

	auto FContentBrowserImGuiView::DrawToolbar() -> void
	{
		std::array<char, 256> SearchBuffer{};
		const auto& Search = Browser.GetModel().GetSearch();
		std::memcpy(SearchBuffer.data(), Search.data(), std::min(Search.size(), SearchBuffer.size() - 1));
		auto FocusSearch = [this] {
			if (!Browser.bFocusSearch) return;
			ImGui::SetKeyboardFocusHere();
			Browser.bFocusSearch = false;
		};
		const int32 TypeFilter = static_cast<int32>(Browser.GetModel().GetTypeFilter());
		const float ToolbarWidth = ImGui::GetContentRegionAvail().x;
		const EToolbarLayout LayoutMode = ResolveToolbarLayout(ToolbarWidth, MonaImGui::ScaleUI(CompactToolbarWidth), MonaImGui::ScaleUI(FullToolbarWidth));
		const bool bFullLayout = LayoutMode == EToolbarLayout::Full;
		const bool bCompactLayout = LayoutMode != EToolbarLayout::Narrow;

		ImGui::BeginDisabled(Browser.GetModel().GetHistoryIndex() <= 0);
		if (DrawToolbarIconButton(Icons::ArrowLeft, "ContentBrowserBack")) Browser.NavigateHistory(-1);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Back");
		ImGui::SameLine();
		ImGui::BeginDisabled(Browser.GetModel().GetHistoryIndex() < 0 || static_cast<size_t>(Browser.GetModel().GetHistoryIndex() + 1) >= Browser.GetModel().GetHistory().size());
		if (DrawToolbarIconButton(Icons::ArrowRight, "ContentBrowserForward")) Browser.NavigateHistory(1);
		ImGui::EndDisabled();
		ImGui::SameLine();
		auto CurrentVirtual=Browser.GetModel().GetCurrentVirtualPath();
		while(CurrentVirtual.size()>1 && CurrentVirtual.back()=='/') CurrentVirtual.pop_back();
		const std::filesystem::path Parent = std::filesystem::path(CurrentVirtual).parent_path();
		ImGui::BeginDisabled(Parent.empty() || Parent=="/");
		if (DrawToolbarIconButton(Icons::ArrowUp, "ContentBrowserUp")) Browser.NavigateToPhysical(Parent.generic_string());
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (DrawToolbarIconButton(Icons::Refresh, "ContentBrowserRefresh")) Browser.Execute(EBrowserCommand::Refresh);
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rescan mounted content");

		auto DrawBreadcrumb = [&](float Width) {
			if (!ImGui::BeginChild("ContentBrowserBreadcrumb", ImVec2(Width, ImGui::GetFrameHeight()), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar))
			{
				ImGui::EndChild();
				return;
			}
			ImGui::AlignTextToFramePadding();
			auto DrawPathSegment = [&](std::string_view Label, std::string_view PhysicalPath, bool bCurrent) {
				ImGui::PushID(std::string(PhysicalPath).c_str());
				ImGui::TextColored(bCurrent ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s", std::string(Label).c_str());
				if (ImGui::IsItemHovered())
				{
					ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
					const ImVec2 Min = ImGui::GetItemRectMin();
					const ImVec2 Max = ImGui::GetItemRectMax();
					ImGui::GetWindowDrawList()->AddLine(ImVec2(Min.x, Max.y), Max, ImGui::GetColorU32(ImGuiCol_TextDisabled));
				}
				if (ImGui::IsItemClicked()) Browser.NavigateToPhysical(PhysicalPath);
				ImGui::PopID();
			};
			bool bFirst = true;
			std::filesystem::path Progressive("/");
			for (const auto& Segment : std::filesystem::path(CurrentVirtual).relative_path())
			{
				if (!bFirst) { ImGui::SameLine(); ImGui::TextDisabled("/"); ImGui::SameLine(); }
				Progressive /= Segment;
				DrawPathSegment(Segment.generic_string(), Progressive.generic_string(), Progressive.generic_string()==CurrentVirtual);
				bFirst=false;
			}
			if (bFirst) ImGui::TextDisabled("No directory selected");
			ImGui::EndChild();
		};

		const char* Filters[] = {"All content", "Assets", "Files", "Levels", "Static meshes", "Materials", "Textures", "Other assets", "Redirectors"};
		auto CategoryLabel = [](const std::vector<std::string>& Path) {
			std::string Result;
			for (const auto& Part : Path) { if (!Result.empty()) Result += " / "; Result += Part; }
			return Result;
		};
		auto DrawTypeFilter = [&](const char* Id) {
			const auto& SelectedPath = Browser.GetModel().GetCategoryPath();
			const std::string Preview = SelectedPath.empty() ? Filters[TypeFilter] : CategoryLabel(SelectedPath);
			if (ImGui::BeginCombo(Id, Preview.c_str()))
			{
				for (const auto Filter : {EContentBrowserTypeFilter::All, EContentBrowserTypeFilter::Assets,
					EContentBrowserTypeFilter::Files, EContentBrowserTypeFilter::Redirectors})
					if (ImGui::Selectable(Filters[static_cast<size_t>(Filter)], SelectedPath.empty() && Browser.GetModel().GetTypeFilter() == Filter))
					{ Browser.SetFilter(Filter); }
				ImGui::Separator();
				for (const auto& Path : CaptureAssetCategoryPaths())
					if (ImGui::Selectable(CategoryLabel(Path).c_str(), SelectedPath == Path))
					{ Browser.SetFilter(EContentBrowserTypeFilter::Assets, Path); }
				ImGui::EndCombo();
			}
		};
		const float Spacing = ImGui::GetStyle().ItemSpacing.x;

		auto DrawViewControls = [&]() {
			const bool bGridView = Browser.ViewMode == EContentBrowserViewMode::Grid;
			const bool bToggleView = DrawToolbarIconButton(bGridView ? Icons::List : Icons::TableCells, "ContentBrowserView");
			if (bToggleView) Browser.ViewMode = bGridView ? EContentBrowserViewMode::Details : EContentBrowserViewMode::Grid;
			if (ImGui::IsItemHovered()) ImGui::SetTooltip(bGridView ? "Switch to list view" : "Switch to icon view");
			ImGui::SameLine();
			if (DrawToolbarIconButton(Icons::Info, "ContentBrowserDetails")) Browser.bShowSelectionDetails = !Browser.bShowSelectionDetails;
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("Toggle selection details");
			ImGui::SameLine();
			if (DrawToolbarIconButton(Icons::Gear, "ContentBrowserSettings")) ImGui::OpenPopup("ContentBrowserSettingsPopup");
			if (ImGui::IsItemHovered()) ImGui::SetTooltip("View filters and browser preferences");
			if (ImGui::BeginPopup("ContentBrowserSettingsPopup"))
			{
				if (!bFullLayout)
				{
					ImGui::TextDisabled("Type filter");
					ImGui::SetNextItemWidth(-FLT_MIN);
					DrawTypeFilter("##CompactContentTypeFilter");
					ImGui::Separator();
				}
				bool bShowRedirectors = Browser.GetModel().IsShowingRedirectors();
				if (ImGui::Checkbox("Show redirectors", &bShowRedirectors))
					Browser.SetShowRedirectors(bShowRedirectors);
				ImGui::Separator();
				if (ImGui::MenuItem("Browser Preferences..."))
					FEditorSettingsRegistry::Get().RequestOpen("editor.content-browser");
				ImGui::EndPopup();
			}
		};

		if (bFullLayout)
		{
			const float FilterWidth = MonaImGui::ScaleUI(120.0f);
			const float SearchWidth = MonaImGui::ScaleUI(210.0f);
			const float ViewControlsWidth = ImGui::GetFrameHeight() * 3.0f + Spacing * 2.0f;
			ImGui::SameLine();
			const float BreadcrumbWidth = std::max(MonaImGui::ScaleUI(160.0f), ImGui::GetContentRegionAvail().x - ViewControlsWidth - FilterWidth - SearchWidth - Spacing * 3.0f);
			DrawBreadcrumb(BreadcrumbWidth);
			ImGui::SameLine();
			DrawViewControls();
			ImGui::SameLine();
			ImGui::SetNextItemWidth(FilterWidth);
			DrawTypeFilter("##ContentTypeFilter");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(SearchWidth);
			FocusSearch();
			if (ImGui::InputTextWithHint("##ContentSearch", "Search current folder...", SearchBuffer.data(), SearchBuffer.size())) Browser.SetSearch(SearchBuffer.data());
		}
		else if (bCompactLayout)
		{
			ImGui::SameLine();
			DrawViewControls();
			ImGui::SameLine();
			ImGui::SetNextItemWidth(-FLT_MIN);
			FocusSearch();
			if (ImGui::InputTextWithHint("##ContentSearch", "Search current folder...", SearchBuffer.data(), SearchBuffer.size())) Browser.SetSearch(SearchBuffer.data());
		}

		if (!bCompactLayout)
		{
			ImGui::NewLine();
			DrawViewControls();
			ImGui::NewLine();
			ImGui::SetNextItemWidth(-FLT_MIN);
			FocusSearch();
			if (ImGui::InputTextWithHint("##ContentSearchNarrow", "Search current folder...", SearchBuffer.data(), SearchBuffer.size())) Browser.SetSearch(SearchBuffer.data());
		}
	}

	auto FContentBrowserImGuiView::DrawDirectoryTree() -> void
	{
		if (const auto Roots=Browser.GetModel().GetDirectorySnapshot("/"))
			for (const auto& Root : Roots->Children)
			{
				auto Label=Browser.PhysicalToVirtualDirectory(Root.generic_string());
				if (Label.empty()) Label=Root.generic_string();
				if (Label.starts_with('/')) Label.erase(Label.begin());
				if (Label.ends_with('/')) Label.pop_back();
				DrawDirectoryNode(Root, Label, true);
			}
		else Browser.Model.RequestDirectoryChildrenSnapshot("/");
		if (ImGui::BeginPopupContextWindow("ContentBrowserTreeBackground", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
		{
			DrawActions(Browser.BuildMenu(nullptr, Browser.GetModel().GetCurrentPhysicalPath()));
			ImGui::EndPopup();
		}
	}

	auto FContentBrowserImGuiView::DrawDirectoryNode(const std::filesystem::path& Path, std::string_view Label, bool bMountRoot) -> void
	{
		const std::string Physical = Path.lexically_normal().generic_string();
		const auto ChildrenSnapshot = Browser.GetModel().GetDirectorySnapshot(Physical);
		if (!ChildrenSnapshot)
			Browser.Model.RequestDirectoryChildrenSnapshot(Physical);
		const std::span<const std::filesystem::path> Children = ChildrenSnapshot
			? std::span<const std::filesystem::path>(ChildrenSnapshot->Children)
			: std::span<const std::filesystem::path>{};
		const bool bHasChildren = !ChildrenSnapshot
			|| std::ranges::any_of(Children, [&](const std::filesystem::path& Child) { return Browser.GetModel().IsShowingHiddenFiles() || !Child.filename().generic_string().starts_with('.'); });
		ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
		if (!bHasChildren) Flags |= ImGuiTreeNodeFlags_Leaf;
		auto CurrentVirtual=Browser.GetModel().GetCurrentVirtualPath();
		while(CurrentVirtual.size()>1 && CurrentVirtual.back()=='/') CurrentVirtual.pop_back();
		const bool Selected=Browser.GetModel().GetCurrentPhysicalPath()==Physical || (Browser.GetModel().GetCurrentPhysicalPath().empty() && CurrentVirtual==Physical);
		if (Selected) Flags |= ImGuiTreeNodeFlags_Selected;
		if (bMountRoot) Flags |= ImGuiTreeNodeFlags_DefaultOpen;
		const std::string NodeLabel = std::format("{} {}###{}", Selected ? Icons::FolderOpen : Icons::Folder, Label, Physical);
		const bool bOpen = ImGui::TreeNodeEx(NodeLabel.c_str(), Flags);
		if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
			QueueTreeAction([this, Physical] { Browser.NavigateToPhysical(Physical); });
		AcceptAssetDrop(Physical, true);
		if (ImGui::BeginPopupContextItem())
		{
			DrawActions(Browser.BuildMenu(nullptr, Physical));
			ImGui::EndPopup();
		}
		if (bOpen)
		{
			for (const std::filesystem::path& Child : Children)
			{
				const std::string Name = Child.filename().generic_string();
				if (!Browser.GetModel().IsShowingHiddenFiles() && Name.starts_with('.')) continue;
				DrawDirectoryNode(Child, Name, false);
			}
			ImGui::TreePop();
		}
	}

	auto FContentBrowserImGuiView::DrawContentArea() -> void
	{
		Browser.ThumbnailReferences->BeginFrame();
		const ImGuiIO& IO = ImGui::GetIO();
		if (Browser.ViewMode == EContentBrowserViewMode::Grid && !Browser.bIconSizeLocked && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && IO.KeyCtrl && IO.MouseWheel != 0.0f)
			Browser.IconSize = std::clamp(Browser.IconSize + IO.MouseWheel * MonaImGui::ScaleUI(8.0f),
				FPresentationSettings::MinimumIconSize,
				FPresentationSettings::MaximumIconSize);
		const bool bReserveDetails = Browser.bShowSelectionDetails && !Browser.GetSelection().Selected.empty();
		if (bReserveDetails) ImGui::BeginChild("ContentBrowserMainView", ImVec2(0.0f, -132.0f));
		if (Browser.bResetContentScroll) ImGui::SetScrollY(0.0f);
		bContentItemHovered = false;
		bRenameEditorHovered = false;
		if (Browser.PendingFolder)
		{
			const FContentBrowserItem Item{.InternalItems = {Browser.PendingFolder->Context.GetItemData()}};
			ImGui::PushID("TemporaryFolder");
			ImGui::TextUnformatted(Icons::Folder);
			ImGui::SameLine();
			DrawRenameEditor(Item);
			ImGui::PopID();
		}
		if (Browser.ViewMode == EContentBrowserViewMode::Grid)
			DrawGrid();
		else
			DrawDetails();
		Browser.bResetContentScroll = false;
		Browser.ThumbnailReferences->EndFrame();
		// Resolve outside clicks after every item has been drawn so the result does not depend on whether
		// the clicked item appears before or after the active rename editor in ImGui's submission order.
		if ((Browser.RenameTarget.IsValid() || Browser.PendingFolder.has_value()) && !Browser.bFocusRename && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !bRenameEditorHovered)
			Browser.CancelRename();
		if (Browser.GetModel().IsLoading())
			ImGui::TextDisabled("Loading content...");
		else if (!Browser.GetModel().GetEnumerationDiagnostics().empty())
			ImGui::TextWrapped("%s", Browser.GetModel().GetEnumerationDiagnostics().front().Message.c_str());
		else if (Browser.GetModel().GetItems().empty() && !Browser.PendingFolder)
		{
			ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 24.0f);
			ImGui::TextDisabled(!Browser.GetModel().GetSearch().empty() ? "No matching assets or folders." : "This folder is empty.");
		}
		if (bReserveDetails)
		{
			ImGui::EndChild();
			ImGui::SeparatorText("Selection Details");
			DrawSelectionDetails();
		}
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput)
		{
			const auto& IO = ImGui::GetIO();
			auto Shortcut = [this](EBrowserCommand Command) {
				if (!DeferredContentAction)
					QueueContentAction([this, Command] { Browser.Execute(Command); });
			};
			if (IO.KeyCtrl && IO.KeyShift && ImGui::IsKeyPressed(ImGuiKey_N, false)) Shortcut(EBrowserCommand::NewFolder);
			else if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) Shortcut(EBrowserCommand::Refresh);
			else if (ImGui::IsKeyPressed(ImGuiKey_Enter, false)) Shortcut(EBrowserCommand::Open);
			else if (ImGui::IsKeyPressed(ImGuiKey_F2, false)) Shortcut(EBrowserCommand::Rename);
			else if (IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) Shortcut(EBrowserCommand::Duplicate);
			else if (IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) Shortcut(EBrowserCommand::Copy);
			else if (IO.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) Shortcut(EBrowserCommand::Paste);
			else if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) Shortcut(EBrowserCommand::Delete);
		}
	}

	auto FContentBrowserImGuiView::DrawSelectionDetails() -> void
	{
		const auto Rows = Browser.SelectionDetails();
		if (Rows.empty() || !ImGui::BeginTable("ContentBrowserSelectionDetails", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg)) return;
		ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthFixed, 92.0f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
		for (const auto& Row : Rows)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextDisabled("%s", Row.Label.c_str());
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(Row.Value.c_str());
			if (ImGui::IsItemHovered() && ImGui::CalcTextSize(Row.Value.c_str()).x > ImGui::GetContentRegionAvail().x)
				ImGui::SetTooltip("%s", Row.Value.c_str());
		}
		ImGui::EndTable();
	}

	auto FContentBrowserImGuiView::DrawGrid() -> void
	{
		const FGridMetrics Metrics =
			FGridMetrics::FromPreviewExtent(Browser.IconSize);
		const float LayoutSentinelHeight = 1.0f;
		const int32 Columns = std::max(
			1,
			static_cast<int32>(ImGui::GetContentRegionAvail().x / Metrics.CellWidth));
		const int32 RowCount = static_cast<int32>((Browser.GetModel().GetItems().size() + static_cast<size_t>(Columns) - 1) / static_cast<size_t>(Columns));
		if (Browser.bResetContentScroll)
			ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));
		if (!ImGui::BeginTable("ContentBrowserGrid", Columns, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_ScrollY)) return;

		ImGuiListClipper Clipper;
		Clipper.Begin(RowCount, Metrics.RowHeight);
		const auto Reveal = Browser.TakeRevealIndex();
		if (Reveal) Clipper.IncludeItemByIndex(*Reveal / Columns);
		while (Clipper.Step())
		{
			Browser.ThumbnailReferences->RequestRows(Browser.GetModel().GetItems(), Columns, Clipper.DisplayStart, Clipper.DisplayEnd);

			for (int32 Row = Clipper.DisplayStart; Row < Clipper.DisplayEnd; ++Row)
			{
				ImGui::TableNextRow(ImGuiTableRowFlags_None, Metrics.RowHeight);
				for (int32 Column = 0; Column < Columns; ++Column)
				{
					const size_t Index = static_cast<size_t>(Row) * Columns + Column;
					if (Index >= Browser.GetModel().GetItems().size()) break;
					const FContentBrowserItem& Item = Browser.GetModel().GetItems()[Index];
					ImGui::TableSetColumnIndex(Column);
					ImGui::PushID(static_cast<int>(Item.GetItemKey().GetHash()));
					const ImVec2 TileSize(
						ImGui::GetContentRegionAvail().x,
						Metrics.TileHeight);
					const bool bSelected = Browser.GetSelection().Selected.contains(Item.GetItemKey());
					const ImVec2 TileStart = ImGui::GetCursorScreenPos();
					const ImVec2 PreviewMin = Metrics.PreviewMin(TileStart, TileSize);
					const ImVec2 PreviewMax = Metrics.PreviewMax(TileStart, TileSize);
					const ImVec2 NameMin = Metrics.NameMin(TileStart, TileSize);
					const ImVec2 NameMax = Metrics.NameMax(TileStart, TileSize);
					ImGui::InvisibleButton("##Tile", TileSize);
					if (Reveal && Index == static_cast<size_t>(*Reveal)) ImGui::SetScrollHereY();
					const ImVec2 CursorAfterTile = ImGui::GetCursorScreenPos();
					const bool bHovered = ImGui::IsItemHovered();
					bContentItemHovered |= bHovered;
					if (ImGui::IsItemClicked() && (!bSelected || ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift)) SelectItem(Index);
					const ImVec2 DragDelta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
					if (bHovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && DragDelta.x == 0 && DragDelta.y == 0
						&& !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift) SelectItem(Index);
					if (bHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
						QueueContentAction([this, Item] { Browser.Execute(EBrowserCommand::Open, &Item); });
					BeginAssetDragDrop(Item);
					if (Item.IsFolder()) AcceptAssetDrop(Item.GetVirtualPath());
					if (bHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
					{
						if (!bSelected)
						{
							Browser.SelectItem(Index, false, false);
						}
						ImGui::OpenPopup("ItemContext");
					}

					ImDrawList* DrawList = ImGui::GetWindowDrawList();
					const ImVec2 CardMin = Metrics.CardMin(TileStart);
					const ImVec2 CardMax = Metrics.CardMax(TileStart, TileSize);
					if (bSelected || bHovered)
					{
						const ImGuiCol BackgroundColor = bSelected ? (bHovered ? ImGuiCol_HeaderActive : ImGuiCol_Header) : ImGuiCol_HeaderHovered;
						DrawList->AddRectFilled(
							CardMin,
							CardMax,
							ImGui::GetColorU32(BackgroundColor),
							Metrics.CardRounding);
						if (bSelected)
							DrawList->AddRect(
								CardMin,
								CardMax,
								ImGui::GetColorU32(ImGuiCol_CheckMark),
								Metrics.CardRounding,
								0,
								MonaImGui::ScaleUI(1.0f));
					}

					const auto Thumbnail = Browser.ThumbnailReferences->Find(Item.GetItemKey());
					const ContentBrowserItemView::EThumbnailPresentation ThumbnailPresentation =
						ContentBrowserItemView::ResolveThumbnailPresentation(Thumbnail);
					const bool bDrewThumbnail = ContentBrowserItemView::DrawThumbnail(
						Item,
						Thumbnail,
						Metrics,
						PreviewMin,
						PreviewMax,
						CursorAfterTile);
					if (!bDrewThumbnail)
						ContentBrowserItemView::DrawFallbackIcon(
							Item,
							ThumbnailPresentation,
							Metrics,
							PreviewMin,
							PreviewMax);

					if (Browser.RenameTarget == Item.GetItemKey())
					{
						ImGui::SetCursorScreenPos(NameMin);
						ImGui::SetNextItemWidth(
							std::max(MonaImGui::ScaleUI(40.0f), NameMax.x - NameMin.x));
						DrawRenameEditor(Item);
					}
					else
						ContentBrowserItemView::DrawLabel(
							Item, Metrics, NameMin, NameMax);
					if (bHovered && Browser.RenameTarget != Item.GetItemKey() && !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
					{
						ImGui::BeginTooltip();
						ImGui::TextUnformatted(Item.GetItemName().c_str());
						ImGui::Separator();
						ImGui::TextDisabled("Type");
						ImGui::SameLine();
						ImGui::TextUnformatted(ContentBrowserItemView::TypeLabel(Item).c_str());
						if (!(Item.IsFolder()))
						{
							ImGui::TextDisabled((!Item.IsFolder() && !Item.IsAsset()) ? "Size" : "Total Size");
							ImGui::SameLine();
							ImGui::TextUnformatted(ContentBrowserItemView::FormatFileSize(ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::ItemDiskSize)).c_str());
							if (ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::BulkFileSize) > 0)
							{
								ImGui::TextDisabled("Package (%s)", std::filesystem::path(ItemAttributes::PhysicalPath(Item)).extension().string().c_str());
								ImGui::SameLine();
								ImGui::TextUnformatted(ContentBrowserItemView::FormatFileSize(ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::PackageFileSize)).c_str());
								ImGui::TextDisabled("Bulk Data (.dbulk)");
								ImGui::SameLine();
								ImGui::TextUnformatted(ContentBrowserItemView::FormatFileSize(ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::BulkFileSize)).c_str());
							}
							ImGui::TextDisabled("Modified");
							ImGui::SameLine();
							ImGui::TextUnformatted(ContentBrowserItemView::FormatFileTime(ItemAttributes::LastWriteTime(Item)).c_str());
						}
						if (Thumbnail.State == EAssetThumbnailState::Failed && !Thumbnail.Diagnostic.empty())
						{
							ImGui::TextDisabled("Preview");
							ImGui::SameLine();
							ImGui::TextWrapped("%s", Thumbnail.Diagnostic.c_str());
						}
						ImGui::TextDisabled(Item.GetVirtualPath().empty() ? "Path" : "Virtual Path");
						ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
						ImGui::TextUnformatted((ItemAttributes::PackagePath(Item).IsValid()
							? ItemAttributes::PackagePath(Item).ToString()
							: (Item.GetVirtualPath().empty() ? ItemAttributes::PhysicalPath(Item) : Item.GetVirtualPath())).c_str());
						ImGui::PopTextWrapPos();
						ImGui::EndTooltip();
					}
					if (ImGui::BeginPopup("ItemContext"))
					{
						DrawActions(Browser.BuildMenu(&Item));
						ImGui::EndPopup();
					}
					ImGui::SetCursorScreenPos(CursorAfterTile);
					// Absolute positioning keeps overlays inside the tile, but ImGui still needs a final
					// submitted item at that position to commit the table cell's layout boundary.
					ImGui::Dummy(ImVec2(LayoutSentinelHeight, LayoutSentinelHeight));
					ImGui::PopID();
				}
			}
		}
		DrawBackgroundContextMenu();
		ImGui::EndTable();
	}

	auto FContentBrowserImGuiView::DrawDetails() -> void
	{
		const ImVec2 CellPadding(MonaImGui::ScaleUI(10.0f), ImGui::GetStyle().CellPadding.y);
		ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, CellPadding);
		if (Browser.bResetContentScroll)
			ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));
		if (!ImGui::BeginTable("ContentBrowserDetails", 4, DetailsTableFlags))
		{
			ImGui::PopStyleVar();
			return;
		}
		ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_WidthStretch, 0.0f, static_cast<ImGuiID>(EContentBrowserSortColumn::Name));
		ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, MonaImGui::ScaleUI(130.0f), static_cast<ImGuiID>(EContentBrowserSortColumn::Type));
		ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, MonaImGui::ScaleUI(85.0f), static_cast<ImGuiID>(EContentBrowserSortColumn::Size));
		ImGui::TableSetupColumn("Modified", ImGuiTableColumnFlags_WidthFixed, MonaImGui::ScaleUI(145.0f), static_cast<ImGuiID>(EContentBrowserSortColumn::Modified));
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableHeadersRow();
		if (ImGuiTableSortSpecs* Specs = ImGui::TableGetSortSpecs(); Specs && Specs->SpecsDirty && Specs->SpecsCount > 0)
		{
			Browser.SetSort(
				static_cast<EContentBrowserSortColumn>(Specs->Specs[0].ColumnUserID),
				Specs->Specs[0].SortDirection != ImGuiSortDirection_Descending);
			Specs->SpecsDirty = false;
		}
		ImGuiListClipper Clipper;
		Clipper.Begin(static_cast<int32>(Browser.GetModel().GetItems().size()));
		const auto Reveal = Browser.TakeRevealIndex();
		if (Reveal) Clipper.IncludeItemByIndex(*Reveal);
		while (Clipper.Step())
		{
			for (int32 Index = Clipper.DisplayStart; Index < Clipper.DisplayEnd; ++Index)
			{
				const FContentBrowserItem& Item = Browser.GetModel().GetItems()[static_cast<size_t>(Index)];
				ImGui::PushID(static_cast<int>(Item.GetItemKey().GetHash()));
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (Browser.RenameTarget == Item.GetItemKey())
					DrawRenameEditor(Item);
				else
				{
					const std::string Label = std::format(
						"{} {}", ContentBrowserItemView::Icon(Item), Item.GetItemName());
					ImGui::Selectable(Label.c_str(), Browser.GetSelection().Selected.contains(Item.GetItemKey()), ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick);
					if (Reveal && Index == *Reveal) ImGui::SetScrollHereY();
					bContentItemHovered |= ImGui::IsItemHovered();
					if (ImGui::IsItemClicked() && (!Browser.GetSelection().Selected.contains(Item.GetItemKey())
						|| ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift)) SelectItem(static_cast<size_t>(Index));
					const ImVec2 DragDelta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
					if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && DragDelta.x == 0 && DragDelta.y == 0
						&& !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift) SelectItem(static_cast<size_t>(Index));
					if (ImGui::IsItemHovered()
						&& ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
						QueueContentAction([this, Item] { Browser.Execute(EBrowserCommand::Open, &Item); });
					BeginAssetDragDrop(Item);
					if (Item.IsFolder()) AcceptAssetDrop(Item.GetVirtualPath());
					if (ImGui::BeginPopupContextItem("ItemContext"))
					{
						if (!Browser.GetSelection().Selected.contains(Item.GetItemKey()))
						{
							Browser.SelectItem(Index, false, false);
						}
						DrawActions(Browser.BuildMenu(&Item));
						ImGui::EndPopup();
					}
				}
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(ContentBrowserItemView::TypeLabel(Item).c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(Item.IsFolder() ? "-"
					: ContentBrowserItemView::FormatFileSize(ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::ItemDiskSize)).c_str());
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(Item.IsFolder() ? "-"
					: ContentBrowserItemView::FormatFileTime(ItemAttributes::LastWriteTime(Item)).c_str());
				ImGui::PopID();
			}
		}
		DrawBackgroundContextMenu();
		ImGui::EndTable();
		ImGui::PopStyleVar();
	}

	auto FContentBrowserImGuiView::DrawActions(std::vector<FBrowserAction> Actions) -> void
	{
		auto Draw = [&](FBrowserAction& Action) {
			ImGui::PushID(static_cast<int>(&Action - Actions.data()));
			if (ImGui::MenuItem(Action.Label.c_str(), Action.Shortcut.c_str(), false, Action.Enabled))
				QueueContentAction(std::move(Action.Run));
			ImGui::PopID();
		};
		std::set<std::string> Groups;
		for (auto& Action : Actions)
		{
			if (Action.Group.empty()) Draw(Action);
			else if (Groups.insert(Action.Group).second && ImGui::BeginMenu(Action.Group.c_str()))
			{
				for (auto& Child : Actions) if (Child.Group == Action.Group) Draw(Child);
				ImGui::EndMenu();
			}
		}
	}

	auto FContentBrowserImGuiView::BeginAssetDragDrop(const FContentBrowserItem& Item) -> void
	{
		if (Item.IsRedirector() || !ImGui::BeginDragDropSource()) return;
		std::vector<FContentBrowserItem> Items;
		if (Browser.GetSelection().Selected.contains(Item.GetItemKey()))
			for (const auto& Selected : Browser.GetModel().GetItems())
				if (Browser.GetSelection().Selected.contains(Selected.GetItemKey())) Items.push_back(Selected);
		if (Items.empty()) Items.push_back(Item);
		const auto* ActivePayload = ImGui::GetDragDropPayload();
		const bool Starting = !DragSnapshot || !ActivePayload || ActivePayload->DataFrameCount == -1;
		if (Starting)
		{
			auto Snapshot = std::make_shared<FDragSnapshot>();
			Snapshot->Serial = ++DragSerial;
			Snapshot->Items = Items;
			DragSnapshot = std::move(Snapshot);
			ActiveDragSnapshot = DragSnapshot;
			if (ActivePayload)
			{
				BrowserDragSource = ActivePayload->SourceId;
				BrowserDragParent = ActivePayload->SourceParentId;
			}
		}
		if (Starting && Mona::FMonaApplication::IsInitialized())
			if (auto Operation = DragSnapshot->MakeAssetOperation([Source = std::weak_ptr(DragSnapshot)] { return !Source.expired(); }))
				Mona::FMonaApplication::Get().OfferExternalDrag(std::move(Operation));
		const auto ResourcePath = ItemAttributes::String(Item, ContentBrowserItemAttributes::AssetPath);
		if (Items.size() != 1 || (!Items.front().IsAsset() || Items.front().IsRedirector()) || ResourcePath.empty())
		{
			ImGui::SetDragDropPayload(ContentItemsDragPayloadType, &DragSnapshot->Serial, sizeof(uint64), ImGuiCond_Once);
			ImGui::Text("%zu content items", DragSnapshot->Items.size());
			ImGui::EndDragDropSource();
			return;
		}

		FAssetDragDropPayload Payload;
		std::memcpy(Payload.AssetPath.data(), ResourcePath.data(), std::min(ResourcePath.size(), Payload.AssetPath.size() - 1));
		const auto ClassName = ItemAttributes::String(Item, ContentBrowserItemAttributes::Class);
		std::memcpy(Payload.AssetClassName.data(), ClassName.data(), std::min(ClassName.size(), Payload.AssetClassName.size() - 1));
		ImGui::SetDragDropPayload(AssetDragDropPayloadType, &Payload, sizeof(Payload));
		if (const auto* Current = ImGui::GetDragDropPayload())
		{
			BrowserDragSource = Current->SourceId;
			BrowserDragParent = Current->SourceParentId;
		}
		ImGui::Text("%s %s", ContentBrowserItemView::Icon(Item).c_str(), Item.GetItemName().c_str());
		ImGui::EndDragDropSource();
	}

	auto FContentBrowserImGuiView::AcceptAssetDrop(std::string_view DestinationDirectory, bool bPhysicalDirectory) -> void
	{
		if (!Browser.bAllowAssetMutation) return;
		if (!ImGui::BeginDragDropTarget()) return;
		if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(ContentItemsDragPayloadType); Payload && Payload->IsDelivery())
		{
			auto Snapshot = ActiveDragSnapshot.lock();
			const auto Destination = bPhysicalDirectory ? Browser.PhysicalToVirtualDirectory(DestinationDirectory) : std::string(DestinationDirectory);
			if (Snapshot && Payload->DataSize == sizeof(uint64) && *static_cast<const uint64*>(Payload->Data) == Snapshot->Serial)
				QueueContentAction([this, Items = Snapshot->Items, Destination] { Browser.MoveItems(Items, Destination); });
		}
		if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(AssetDragDropPayloadType); Payload && Payload->IsDelivery() && Payload->DataSize == sizeof(FAssetDragDropPayload))
		{
			const auto Destination = bPhysicalDirectory ? Browser.PhysicalToVirtualDirectory(DestinationDirectory) : std::string(DestinationDirectory);
			if (Payload->SourceId == BrowserDragSource && Payload->SourceParentId == BrowserDragParent)
			{
				auto Snapshot = ActiveDragSnapshot.lock();
				if (Snapshot) QueueContentAction([this, Items = Snapshot->Items, Destination] { Browser.MoveItems(Items, Destination); });
			}
			else
			{
				const auto* AssetPayload = static_cast<const FAssetDragDropPayload*>(Payload->Data);
				FSoftObjectPath Path;
				if (FSoftObjectPath::TryCreate(AssetPayload->AssetPath.data(), Path))
				{
					auto Item = Browser.FindItemAtPath(Path.ToString());
					if (!Item.InternalItems.empty()) QueueContentAction([this, Item, Destination] { Browser.MoveItems({Item}, Destination); });
				}
			}
		}
		ImGui::EndDragDropTarget();
	}

	auto FContentBrowserImGuiView::DrawBackgroundContextMenu() -> void
	{
		const bool bBackgroundHovered = !bContentItemHovered && !bRenameEditorHovered && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
		if (bBackgroundHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			Browser.ClearSelection();
		}
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
		{
			// Lock the click origin before an item popup can obscure its item and make the
			// release frame look like a background interaction.
			bBackgroundContextPending = bBackgroundHovered;
			if (bBackgroundContextPending)
			{
				Browser.ClearSelection();
			}
		}
		if (ImGui::IsMouseReleased(ImGuiMouseButton_Right))
		{
			if (bBackgroundContextPending) ImGui::OpenPopup("ContentBrowserBackground");
			bBackgroundContextPending = false;
		}
		if (ImGui::BeginPopup("ContentBrowserBackground"))
		{
			DrawActions(Browser.BuildMenu());
			ImGui::EndPopup();
		}
	}

	auto FContentBrowserImGuiView::DrawRenameEditor(const FContentBrowserItem& Item) -> void
	{
		if (!Browser.bAllowAssetMutation)
		{
			Browser.CancelRename();
			return;
		}
		if (Browser.bFocusRename)
		{
			ImGui::SetKeyboardFocusHere();
			Browser.bFocusRename = false;
		}
		const std::string PreviousName = Browser.RenameBuffer.data();
		const bool bSubmit = ImGui::InputText("##Rename", Browser.RenameBuffer.data(), Browser.RenameBuffer.size(), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
		bRenameEditorHovered = ImGui::IsItemHovered();
		if (Browser.PendingFolder && PreviousName != Browser.RenameBuffer.data())
			Browser.PendingFolder->Context.ValidateItem(Browser.RenameBuffer.data(), &Browser.PendingFolder->ValidationError);
		if (Browser.PendingFolder && !Browser.PendingFolder->ValidationError.empty())
			ImGui::TextDisabled("%s", Browser.PendingFolder->ValidationError.c_str());
		if (bSubmit)
			Browser.CommitRename(Item);
		else if (ImGui::IsKeyPressed(ImGuiKey_Escape))
			Browser.CancelRename();
	}

	auto FContentBrowserImGuiView::DrawDialogs() -> void
	{

		MonaImGui::ErrorDialog("Content Browser Error", Browser.ErrorMessage);
		MonaImGui::ErrorDialog("Content Browser Warning", Browser.WarningMessage);
	}

} // namespace Durin::ContentBrowser::Private

namespace Durin::ContentBrowser
{
	auto GetDraggedAssets(uint64 Serial) -> std::vector<FAssetData>
	{
		std::vector<FAssetData> Assets;
		const auto Snapshot = Private::ActiveDragSnapshot.lock();
		if (!Snapshot || Snapshot->Serial != Serial) return Assets;
		for (const auto& Item : Snapshot->Items)
		{
			if (!Item.IsAsset() || Item.IsRedirector()) continue;
			if (auto Data = GetDraggedAssetData(Private::ItemAttributes::String(Item, ContentBrowserItemAttributes::AssetPath),
				Private::ItemAttributes::String(Item, ContentBrowserItemAttributes::Class)))
				Assets.push_back(std::move(*Data));
		}
		return Assets;
	}
}

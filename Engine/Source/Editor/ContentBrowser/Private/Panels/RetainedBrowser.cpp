#include "Framework/Application/SlateApplication.h"
#include "Widgets/MListView.h"
#include "Panels/BrowserName.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/RetainedBrowserGrid.h"
#include "Panels/ContentBrowserDrag.h"
#include "Assets/ContentBrowserThumbnailReferences.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "ContentBrowser/ContentBrowserContracts.h"
#include "Misc/MountPaths.h"
#include "Misc/StringHelper.h"
#include "ToolMenus.h"
#include "EditorSlider.h"
#include "EditorToolbar.h"
#include "Widgets/MClippingHorizontalBox.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaTypeAhead.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MTableView.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MIconTreeRow.h"

namespace Durin::ContentBrowser::Private
{
	class FRetainedBrowser;

	namespace
	{
		using FId = FMonaListItemId;
		using FIntent = MListView::ESelectionIntent;
		using FResult = MListView::EPressResult;

		using ESort = EContentBrowserSortColumn;
		using EOrder = EMonaColumnSort;
		constexpr std::array SortKeys{ESort::Name, ESort::Type, ESort::Size};

		auto ItemIcon(const FContentBrowserItem& Item) -> EEditorIcon
		{
			if (Item.IsFolder()) return EEditorIcon::Folder;
			if (Item.IsRedirector()) return EEditorIcon::Forward;
			if (Item.IsAsset())
			{
				const auto Type = FindAssetTypePresentation(ItemAttributes::String(Item, ContentBrowserItemAttributes::Class));
				if (Type)
					for (const auto& Path : Type->CategoryPaths)
					{
						if (Path.empty()) continue;
						if (Path.front() == "Meshes") return EEditorIcon::Mesh;
						if (Path.front() == "Level") return EEditorIcon::Level;
						if (Path.front() == "Texture") return EEditorIcon::Grid;
						if (Path.front() == "Material") return EEditorIcon::Actor;
					}
			}
			return EEditorIcon::File;
		}

		class MBrowserResults final : public MVerticalBox
		{
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				FMonaStyleSet::Resolve(GetStyleSet()).Dock.Well.Paint(Out, Bounds, Clip);
			}
		};

		class MBrowserRoot final : public MVerticalBox
		{
		public:
			std::weak_ptr<FRetainedBrowser> View;
			using MWidget::RequestWidgetUpdate;
			auto OnWidgetUpdate() -> void override;
			auto OnRootChanged() -> void override;
			auto OnFocusChanging(const std::shared_ptr<MWidget>&, const std::shared_ptr<MWidget>& Next) -> void override;
			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override;
			auto Styles() const -> const FMonaStyles& { return FMonaStyleSet::Resolve(GetStyleSet()); }
			std::function<bool(const FMonaInput&)> Handle;
			std::function<bool(const FMonaDragDropEvent&, bool)> Receive;
			auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override { return Receive(Event, false); }
			auto OnDrop(const FMonaDragDropEvent& Event) -> bool override { return Receive(Event, true); }
			auto OnInput(const FMonaInput& Event) -> FMonaReply override { return {Handle(Event)}; }
		};

		class MBrowserRow final : public MMultiColumnTableRow
		{
		public:
			std::shared_ptr<const FContentBrowserItem> Record;
			std::function<std::shared_ptr<FMonaDragDropOperation>(FId)> BeginDrag;
			auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
			{
				return BeginDrag ? BeginDrag(GetItemId().value_or(FId{})) : nullptr;
			}

			auto GenerateWidgetForColumn(FName Column, FId) -> std::shared_ptr<MWidget> override
			{
				const auto& Item = *Record;
				if (Column == "Name")
				{
					auto Line = MNew<MHorizontalBox>({});
					Line->AddChild(MNew<MEditorIcon>({.Icon = ItemIcon(Item)}), {}, {.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center});
					Line->AddChild(MNew<MEllipsisLabel>({.Text = Item.GetItemName()}), FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
					return Line;
				}
				if (Column == "Type")
					return MNew<MEllipsisLabel>({.Text = ContentBrowserQuery::DisplayType(Item)});
				if (Column == "Size" && !Item.IsFolder())
				{
					const auto Size = ItemAttributes::TryUnsigned(Item, ContentBrowserItemAttributes::ItemDiskSize);
					return MNew<MEllipsisLabel>({.Text = Size ? StringUtils::FormatByteSize(*Size) : "—"});
				}
				return {};
			}
		};
	}

	class FRetainedBrowser final : public IRetainedBrowser, public std::enable_shared_from_this<FRetainedBrowser>
	{
	public:
		explicit FRetainedBrowser(FContentBrowserPanel& Owner) : Browser(Owner), Lifetime(Owner.ExtensionLifetime) {}
		auto CanYield() const -> bool override { return !HasActiveDrag() && !Pending && Modal->IsCollapsed() && OpenMenu.expired(); }
		auto Content() const -> std::shared_ptr<MWidget> override { return Surface; }

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root->View = Weak;
			Modal->OnClosed = [Weak] {
				if (auto V = Weak.lock()) V->ResetModal();
			};
			Surface->AddChild(Root, 0);
			Surface->AddChild(Modal, 1);
			Root->Handle = [Weak](const FMonaInput& Event) {
				auto V = Weak.lock();
				return V && V->Live() && V->Input(Event);
			};
			Root->Receive = [Weak](const FMonaDragDropEvent& Event, bool Commit) {
				auto V = Weak.lock();
				return V && V->Live() && V->Receive(Event, Commit);
			};
			StartDrag = [Weak](FId Id) -> std::shared_ptr<FMonaDragDropOperation> {
				auto V = Weak.lock();
				return V && V->Live() ? V->BeginDrag(V->Position(Id)) : nullptr;
			};
			auto Navigation = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
			auto MenuButton = [Weak](const char* Label, EBrowserMenu Menu) {
				auto Generate = [Weak, Menu]() -> std::shared_ptr<MWidget> {
					auto V = Weak.lock();
					if (!V || !V->Live()) return {};
					return V->GetItemContextMenu(Menu == EBrowserMenu::Context ? V->Cursor : FId{}, {}, Menu);
				};
				if (Menu == EBrowserMenu::Create) return MNew<SComboButton>({.Caption = Label, .OnGetMenuContent = Generate});
				auto Row = MNew<MHorizontalBox>({});
				Row->AddChild(MNew<MEditorIcon>({.Icon = Menu == EBrowserMenu::Import ? EEditorIcon::Import : EEditorIcon::More}),
					{}, {.Vertical = EMonaAlign::Center});
				if (Menu == EBrowserMenu::Import)
				{
					auto Text = MNew<MLabel>({.Text = Label});
					Text->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
						auto V = Weak.lock();
						return !V || V->Root->GetArrangedGeometry().GetLocalSize().x < 760;
					}));
					Row->AddChild(Text, {}, {.Padding = {.Left = 4}, .Vertical = EMonaAlign::Center});
				}
				auto Button = MNew<SComboButton>({.Content = Row, .OnGetMenuContent = Generate});
				Button->SetToolTipText(Label);
				return Button;
			};
			auto Add = MenuButton("+ Add", EBrowserMenu::Create);
			Navigation->AddChild(Add, {}, {.Padding = {6, 4, 4, 4}});
			auto Import = MenuButton("Import", EBrowserMenu::Import);
			Navigation->AddChild(Import, {}, {.Padding = {0, 4, 6, 4}});
			Navigation->AddChild(MNew<MSeparator>({}), {}, {.Padding = {.Right = 4}, .Vertical = EMonaAlign::Center});
			auto History = [&](const char* Label, EEditorIcon Icon, int32 Delta) {
				Navigation->AddChild(MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(Icon).Compact(true).Entry({Label, {
					.Execute = [Weak, Delta] { if (auto V = Weak.lock(); V && V->Live()) V->Browser.NavigateHistory(Delta); },
					.CanExecute = [Weak, Delta] {
						auto V = Weak.lock();
						return V && V->Live() && V->Browser.Model.CanNavigateHistory(Delta);
					}}})));
			};
			History("Back", EEditorIcon::Back, -1);
			History("Forward", EEditorIcon::Forward, 1);
			Navigation->AddChild(MNew<MSeparator>({}), {}, {.Vertical = EMonaAlign::Center});
			Navigation->AddChild(Crumbs, FMonaBoxSize::Fill(), {.Padding = {4, 0, 4, 0}});
			auto Bar = MNew<MHorizontalBox>({});
			auto ModeButton = [&](const char* Label, EEditorIcon Icon, EContentBrowserViewMode Mode) {
				Bar->AddChild(MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(Icon).Compact(true).Entry({Label, {
					.Execute = [Weak, Mode] {
						if (auto V = Weak.lock(); V && V->Live())
						{
							V->Browser.ViewMode = Mode;
							V->SavePreferences();
						}
					},
					.IsChecked = [Weak, Mode] {
						auto V = Weak.lock();
						return V && V->Live() && V->Browser.ViewMode == Mode;
					}}})));
			};
			ModeButton("Grid", EEditorIcon::Grid, EContentBrowserViewMode::Grid);
			ModeButton("List", EEditorIcon::List, EContentBrowserViewMode::Details);
			auto Options = MNew<MEditorStrip>({.Role = &FMonaStyles::ToolBar});
			Search = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.InitialText(Browser.Model.GetSearch())
				.HintText("Search assets…")
				.OnTextChanged([Weak](std::string_view Text) {
					if (auto V = Weak.lock(); V && V->Live() && V->Browser.Model.GetSearch() != Text)
						V->Browser.SetSearch(Text);
				}));
			Search->GetInput()->SetName("Search folder and subfolders");
			Search->GetInput()->SetToolTipText("Search this folder and its subfolders");
			auto Filter = MNew<MFilterButton>(MFilterButton::FArguments{}
				.Icon(EditorIcon(EEditorIcon::Filter))
				.Labels({"All content", "Assets", "Files", "Levels", "Meshes", "Materials", "Textures", "Other", "Redirectors"})
				.ResetLabel("Clear search and filters")
				.Selection_Lambda([Weak] {
					auto V = Weak.lock();
					return V && V->Live() ? static_cast<size_t>(V->Browser.Model.GetTypeFilter()) : size_t{};
				})
				.CanReset_Lambda([Weak] {
					auto V = Weak.lock();
					return V && V->Live() && V->Browser.Model.HasFilters();
				})
				.Compact_Lambda([Weak] {
					auto V = Weak.lock();
					return V && V->Root->GetArrangedGeometry().GetLocalSize().x < 700;
				})
				.OnSelect([Weak](std::optional<size_t> Index) {
					if (auto V = Weak.lock(); V && V->Live())
					{
						if (Index) V->Browser.SetFilter(static_cast<EContentBrowserTypeFilter>(*Index));
						else V->Browser.ClearFilters();
					}
				}));
			Filter->SetName("Filter");
			Options->AddChild(Filter, {}, {.Padding = {6, 4, 6, 4}});
			Options->AddChild(Search, FMonaBoxSize::Fill(), {.Padding = {0, 4, 6, 4}});
			auto Actions = MenuButton("Actions", EBrowserMenu::Context);
			Bar->AddChild(Actions, {}, {.Padding = {.Left = 4}});
			Options->AddChild(Bar, {}, {.Padding = {0, 4, 6, 4}});
			Root->AddChild(Navigation);

			Tree = MNew<MTreeView>({.ItemHeight = 26, .OnGenerateRow = [Weak](FId Id, std::shared_ptr<MWidget> Recycled) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || V->Lifetime.expired() || !Id.Value) return {};
				auto Row = Recycled ? std::static_pointer_cast<MIconTreeRow>(Recycled) : MNew<MIconTreeRow>({.Indent = 14});
				if (Id == FavoritesGroup)
				{
					Row->SetToolTipText("Favorite folders");
					Row->Bind("Favorites", nullptr, true);
					return Row;
				}
				if (const auto* Favorite = V->FavoritePath(Id))
				{
					Row->SetToolTipText(*Favorite);
					Row->Bind(FolderName(*Favorite), &FMonaStyles::Folder);
					return Row;
				}
				if (Id.Value > V->Paths.size()) return {};
				const auto& Path = V->Paths[Id.Value - 1];
				const auto Mount = V->Browser.Model.ResolveMountPath(Path);
				auto Label = Mount ? Mount.VirtualPath : Path;
				Row->SetToolTipText(Label);
				const bool RootFolder = Id.Value <= V->RootCount;
				const bool Shared = RootFolder && Mount && (Mount.Mount->Owner == EMountOwner::Engine
					|| Mount.Mount->Owner == EMountOwner::Extension);
				Row->Bind(FolderName(Label),
					Shared ? &FMonaStyles::SharedFolder : &FMonaStyles::Folder, RootFolder);
				return Row;
			}});
			Tree->SetOnExpansionChanged([Weak](FId, bool) {
				if (auto V = Weak.lock()) { V->FoldersDirty = true; V->Root->RequestWidgetUpdate(); }
			});
			Tree->SetControlSpaceSelectionEnabled(false);
			Tree->SetSelectionMode(EMonaSelectionMode::Single);
			Tree->SetOnSelectionChanged([Weak](const FMonaListSelectionModel& Selection, EMonaSelectInfo Info) {
				if (Info == EMonaSelectInfo::Direct || Info == EMonaSelectInfo::Refresh) return;
				auto V = Weak.lock();
				const auto Id = Selection.GetSelectorItem();
				if (V && V->Live() && Id) V->OpenFolder(*Id);
			});
			List = MNew<MListView>({.ItemHeight = 24, .OnGenerateRow =
				[Weak](FId Id, std::shared_ptr<MWidget> Recycled) -> std::shared_ptr<MWidget> {
					auto V = Weak.lock();
					if (!V || V->Lifetime.expired() || !Id.Value || !V->Records || Id.Value > V->Records->Items.size()) return {};
					auto Row = std::static_pointer_cast<MBrowserRow>(Recycled);
					if (!Row) Row = MNew<MBrowserRow>({});
					Row->Record = V->Records->Items[Id.Value - 1];
					Row->BeginDrag = V->StartDrag;
					return Row;
				}, .SelectionMode = EMonaSelectionMode::Multi});
			List->SetControlSpaceSelectionEnabled(false);
			IntentHandler = [Weak](FIntent Intent, FId Id, EKeyModFlags Mods) {
				auto V = Weak.lock();
				return V && V->Live() ? V->Select(Intent, V->Position(Id), Mods) : FResult::Reject;
			};
			List->SetOnSelectionIntent(IntentHandler);
			DoubleClickHandler = [Weak](FId Id) {
				if (auto V = Weak.lock(); V && V->Live()) V->OnItemDoubleClicked(V->Position(Id));
			};
			List->SetOnMouseButtonDoubleClick(DoubleClickHandler);
			using ESize = EMonaColumnSize;
			MHeaderRow::FColumns Columns{
				{"Name", "Name", ESize::Fill, 1, true, EOrder::Ascending, {.Padding = {6, 0, 4, 0}, .Vertical = EMonaAlign::Center}, 160},
				{"Type", "Type", ESize::Manual, 160, true, EOrder::Ascending, {.Padding = {6, 0, 4, 0}, .Vertical = EMonaAlign::Center}, 76},
				{"Size", "Size", ESize::Manual, 96, true, EOrder::Ascending,
					{.Padding = {4, 0, 6, 0}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center}, 80}
			};
			std::vector<std::string> OptionsForSort;
			for (const auto& Column : Columns)
			{
				OptionsForSort.push_back(Column.Label + " ▲");
				OptionsForSort.push_back(Column.Label + " ▼");
			}
			auto Header = MNew<MHeaderRow>({.Columns = std::move(Columns), .OnSort = [Weak](FName Id, EOrder Order) {
				if (auto V = Weak.lock(); V && V->Live())
				{
					const auto& Fields = V->Details->GetHeaderRow()->GetColumns();
					const auto Column = std::ranges::find(Fields, Id, &MHeaderRow::FColumn::Id);
					if (Column != Fields.end()) V->Browser.SetSort(SortKeys[Column - Fields.begin()], Order == EOrder::Ascending);
				}
			}});
			Details = MNew<MTableView>({.Body = List, .Header = Header});
			Sort = MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(OptionsForSort)).FallbackText("Sort by…")
				.Selection_Weak(Weak, [](auto& V) -> std::optional<size_t> {
					const auto& Model = V.Browser.Model;
					const auto Key = std::ranges::find(SortKeys, Model.GetSortColumn());
					if (Key == SortKeys.end()) return {};
					const size_t Index = Key - SortKeys.begin();
					if (V.Details->GetHeaderRow()->GetColumns()[Index].bVisible) return {};
					return Index * 2 + !Model.IsSortAscending();
				})
				.OnSelect([Weak](size_t Index) {
					if (auto V = Weak.lock(); V && V->Live()) V->Browser.SetSort(SortKeys[Index / 2], Index % 2 == 0);
				}));
			Sort->SetFitOptions(true);
			Sort->SetCollapsed(true);
			const float Ratio = Browser.ManualTreeRatio.value_or(FPresentationSettings::DefaultTreeRatio);
			auto Sidebar = MNew<MVerticalBox>({});
			FolderSearch = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.HintText("Search folders…")
				.OnTextChanged([Weak](std::string_view) {
					if (auto V = Weak.lock(); V && V->Live())
					{
						V->FoldersDirty = true;
						V->Root->RequestWidgetUpdate();
					}
				}));
			FolderSearch->GetInput()->SetName("Search folders");
			FolderSearch->GetInput()->SetToolTipText("Filter loaded folders by name");
			Sidebar->AddChild(FolderSearch, {}, {.Padding = {6, 4, 6, 4}});
			Sidebar->AddChild(MNew<MTableView>({.Body = Tree}), FMonaBoxSize::Fill(), {.Padding = {.Bottom = 4}});
			auto Results = std::make_shared<MBrowserResults>();
			Results->AddChild(Options);
			Results->AddChild(Body, FMonaBoxSize::Fill());
			Panes = MNew<MSplitter>({.Orientation = EMonaOrientation::Horizontal, .Panes = {{Sidebar, Ratio, 112.f}, {Results, 1.f - Ratio, 216.f}},
				.OnResizeRequested = [Weak](size_t, float Left, size_t, float Right) {
					if (auto V = Weak.lock(); V && V->Live() && Left + Right > 0)
					{
						V->Browser.ManualTreeRatio = std::min(Left / (Left + Right), FPresentationSettings::MaximumTreeRatio);
						V->SavePreferences();
					}
				}});
			Panes->SetStyleRole(&FMonaStyles::TreeSplitter);
			Root->AddChild(Panes, FMonaBoxSize::Fill());
			auto Footer = MNew<MEditorStrip>({.Role = &FMonaStyles::ToolBar});
			auto FavoriteButton = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(EEditorIcon::Favorite).Compact(true).Entry({"Favorite current folder", {
				.Execute = [Weak] {
					if (auto V = Weak.lock(); V && V->Live())
					{
						const auto& Current = V->Browser.Model.GetCurrentVirtualPath();
						V->Browser.SetFavorite(Current, !V->Browser.IsFavorite(Current));
					}
				},
				.CanExecute = [Weak] {
					auto V = Weak.lock();
					if (!V || !V->Live()) return false;
					const auto& Current = V->Browser.Model.GetCurrentVirtualPath();
					return !Current.empty() && Current != "/";
				},
				.IsChecked = [Weak] {
					auto V = Weak.lock();
					return V && V->Live() && V->Browser.IsFavorite(V->Browser.Model.GetCurrentVirtualPath());
				}}})
					.Hint("Add to Favorites").CheckedHint("Remove from Favorites"));
			auto Locate = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(EEditorIcon::Locate).Compact(true).Entry({"Show current folder in tree", {[Weak] {
				if (auto V = Weak.lock(); V && V->Live())
				{
					V->FolderSearch->GetInput()->ResetText("");
					V->FoldersDirty = V->RevealFolder = true;
					V->Root->RequestWidgetUpdate();
					V->Tree->RequestFocus();
				}
			}}}));
			auto Collapse = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(EEditorIcon::CollapseAll).Compact(true).Entry({"Collapse all folders", {[Weak] {
				if (auto V = Weak.lock(); V && V->Live())
				{
					V->RevealFolder = false;
					V->Expanded.clear();
					V->Tree->ClearExpandedItems();
					V->Tree->RequestFocus();
				}
			}}}));
			Navigation->AddChild(FavoriteButton, {}, {.Padding = {4, 4, 6, 4}});
			Footer->AddChild(Locate);
			Footer->AddChild(Collapse);
			Footer->AddChild(MNew<MSeparator>({}), {}, {.Padding = {.Left = 4}, .Vertical = EMonaAlign::Center});
			Footer->AddChild(Status, FMonaBoxSize::Fill(), {.Padding = {7, 1, 7, 1}});
			Footer->AddChild(Sort);
			auto ZoomButton = [&](const char* Label, EEditorIcon Icon, float Delta) {
				Footer->AddChild(MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(Icon).Compact(true).Entry({Label, {
					.Execute = [Weak, Delta] { if (auto V = Weak.lock()) V->Zoom(Delta); },
					.CanExecute = [Weak, Delta] { auto V = Weak.lock(); return V && V->CanZoom(Delta); },
					.IsVisible = [Weak] {
						auto V = Weak.lock();
						return V && V->Live() && V->Grid && !V->Grid->GetTileLayout().Compact
							&& V->Root->GetArrangedGeometry().GetLocalSize().x >= 480;
					}}})));
			};
			ZoomButton("Smaller thumbnails", EEditorIcon::ZoomOut, -1);
			ZoomTrack->SetName("Thumbnail size");
			ZoomTrack->SetToolTipText("Drag to resize thumbnails");
			ZoomTrack->Commit = [Weak](float Size) {
				if (auto V = Weak.lock(); V && V->Live() && V->Grid && !V->Browser.bIconSizeLocked)
				{
					V->Browser.IconSize = Size;
					V->SavePreferences();
				}
			};
			ZoomTrack->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return !V || !V->Live() || !V->Grid || V->Grid->GetTileLayout().Compact || V->Browser.bIconSizeLocked
					|| V->Root->GetArrangedGeometry().GetLocalSize().x < 620;
			}));
			Footer->AddChild(ZoomTrack, {}, {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center});
			ZoomButton("Larger thumbnails", EEditorIcon::ZoomIn, 1);
			Root->AddChild(Footer);
		}

		auto FocusSearch() -> void override
		{
			if (Live()) Search->GetInput()->RequestFocus();
		}

		auto Suspend() -> void
		{
			ResetDrag();
			Pending = {};
			Dismiss();
			if (Grid) Grid->ReleaseImages();
			if (!Lifetime.expired()) Browser.ThumbnailReferences->CancelPendingRequests();
		}

		auto SavePreferences() -> void
		{
			Browser.SaveViewSettings();
			Root->RequestWidgetUpdate();
		}

		auto ApplyChanges() -> void
		{
			if (!Live()) return;
			UpdateDestination();
			if (!Live()) return;
			UpdateName();
			if (!Live()) return;
			auto& Model = Browser.Model;
			SyncSearchText();
			if (std::exchange(Browser.bFocusSearch, false)) FocusSearch();
			RefreshFolders();
			UpdateSplitter();
			const bool Changed = Items.begin() != Model.GetItems().begin();
			if (Changed)
			{
				// A new projection invalidates positional gestures.
				PressedKey.reset();
				FContentBrowserItemKey Previous;
				if (Cursor.Value && Cursor.Value <= Items.size()) Previous = Items[Cursor.Value - 1].GetItemKey();
				Items = Model.GetItems();
				Indices.clear();
				Indices.reserve(Items.size());
				for (size_t I = 0; I < Items.size(); ++I) Indices.emplace(Items[I].GetItemKey(), FId{I + 1});
				DetailsDirty = true;
				auto Found = Indices.find(Previous);
				Cursor = Found == Indices.end() ? FId{} : Found->second;
			}
			if (DetailsDirty || RowPresentation != Browser.PresentationRevision)
			{
				// A sort or filter changes order only. New records or presentation rules retire the old cells.
				auto Next = Items.GetRecords();
				const bool Rebind = Records != Next || RowPresentation != Browser.PresentationRevision;
				Records = std::move(Next);
				RowPresentation = Browser.PresentationRevision;
				std::vector<FId> Order;
				Order.reserve(Items.size());
				for (auto Index : Items.GetIndices()) Order.push_back({Index + 1});
				List->RefreshItems(FMonaListItemsSource::Create(Order));
				if (Rebind) List->RebuildList();
				DetailsDirty = false;
			}
			ProjectSelection();
			UpdateBody(Changed);
			ZoomTrack->SetValue(Browser.IconSize);
			PresentThumbnails();
			const auto Count = Browser.SelectionState.Selected.size();
			std::string Message = std::format("{} {}", Items.size(), Items.size() == 1 ? "item" : "items");
			if (Count) Message += std::format("    ·    {} selected", Count);
			if (const auto* Item = Primary(Cursor); Count == 1 && Item && Browser.SelectionState.Selected.contains(Item->GetItemKey()))
				Message += "    ·    " + Item->GetItemName();
			if (Model.IsLoading()) Message = "Loading content...";
			else if (!Model.GetEnumerationDiagnostics().empty()) Message = Model.GetEnumerationDiagnostics().front().Message;
			else if (Model.GetCurrentVirtualPath().empty()) Message = "Choose an available folder";
			else if (Items.empty()) Message = Model.HasFilters() ? "No matching items" : "This folder is empty";
			if (!Browser.ErrorMessage.empty()) Notice = std::exchange(Browser.ErrorMessage, {});
			else if (!Browser.WarningMessage.empty()) Notice = std::exchange(Browser.WarningMessage, {});
			if (!Notice.empty()) Message = Notice;
			Status->SetText(std::move(Message));
		}

		auto UpdateSplitter() -> void
		{
			const float Width = Panes->GetArrangedGeometry().GetLocalSize().x;
			// Remount clears geometry. Keep the last split until the new width is known.
			if (Width <= 0 && !Browser.ManualTreeRatio) return;
			const float Ratio = Browser.ManualTreeRatio ? *Browser.ManualTreeRatio
				: std::min(std::clamp(.2f * Width, 156.f, 240.f) / Width, FPresentationSettings::MaximumTreeRatio);
			if (Panes->GetShare(0) != Ratio || Panes->GetShare(1) != 1.f - Ratio)
			{
				Panes->SetShare(0, Ratio);
				Panes->SetShare(1, 1.f - Ratio);
			}
		}

		auto RequestUpdate() -> void { Root->RequestWidgetUpdate(); }

		auto PresentThumbnails() -> void
		{
			if (Live() && Grid) Grid->Present(*Browser.ThumbnailReferences);
		}

		auto AfterLayout() -> void
		{
			if (!Live()) return;
			UpdateSplitter();
			UpdateBody(false);
		}

		auto ResetTypeAhead(const std::shared_ptr<MWidget>& Next) -> void
		{
			if (!Next || !Tree->ContainsWidget(Next)) TypeAhead.Reset();
		}

		auto SyncSearchText() -> void
		{
			const auto& Input = Search->GetInput();
			const auto& Query = Browser.Model.GetSearch();
			if (Input->GetCurrentText() != Query) Input->ResetText(Query);
		}

		auto ShowDestination(bool Duplicate, std::function<void(std::string, std::string)> Submit) -> void
		{
			if (!Live() || !Modal->IsCollapsed() || !Browser.CanMutateContent()) return;
			Picker = std::make_shared<FDestinationPicker>();
			Picker->Submit = std::move(Submit);
			const auto Weak = std::weak_ptr(Picker);
			auto Box = MNew<MVerticalBox>({});
			Box->AddChild(MNew<MLabel>({.Text = Duplicate ? "Duplicate Asset To" : "Move Selection To", .Role = &FMonaStyles::Heading}),
				{}, {.Padding = {12, 8, 12, 6}});
			auto Header = MNew<MHorizontalBox>({});
			Picker->Up = MNew<MButton>({.Caption = "Up", .OnClick = [Weak] {
				if (auto P = Weak.lock()) P->Navigate(P->Parent);
			}});
			Header->AddChild(Picker->Up);
			Header->AddChild(Picker->Path, FMonaBoxSize::Fill(), {.Padding = {8, 0, 0, 0}, .Vertical = EMonaAlign::Center});
			Box->AddChild(Header, {}, {.Padding = {12, 0, 12, 6}});
			Box->AddChild(Picker->Body, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 6}});
			auto Buttons = MNew<MHorizontalBox>({});
			Picker->Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Owner = weak_from_this()] {
				if (auto V = Owner.lock()) V->Dismiss();
			}});
			Buttons->AddChild(Picker->Cancel);
			Picker->Accept = MNew<MButton>({.Caption = Duplicate ? "Duplicate" : "Move", .OnClick = [Weak, Owner = weak_from_this()] {
				if (auto V = Owner.lock()) V->Defer([Weak, Owner] {
					auto P = Weak.lock();
					auto View = Owner.lock();
					if (!P || !View || P->Next || !View->Browser.CanWriteDirectory(P->Physical, P->Virtual)) return;
					View->Dismiss();
					P->Submit(P->Physical, P->Virtual);
				});
			}});
			Picker->Accept->SetStyleRole(&FMonaStyles::Primary);
			Buttons->AddChild(Picker->Accept, {}, {.Padding = {8, 0, 0, 0}});
			Box->AddChild(Buttons, {}, {.Padding = {12, 0, 12, 8}, .Horizontal = EMonaAlign::End});
			auto Card = MNew<MSizeBox>({.Width = {.Override = 420}, .Height = {.Override = 300}, .Content = Box});
			Picker->Navigate = [Weak, Owner = weak_from_this()](std::string Path) {
				if (auto P = Weak.lock()) P->Next = std::move(Path);
				if (auto V = Owner.lock()) V->RequestUpdate();
			};
			Picker->Navigate(Browser.Model.GetCurrentPhysicalPath());
			Modal->Open(Card, Picker->Cancel, Root, Results());
		}

		~FRetainedBrowser() override
		{
			ResetModal();
			if (!Modal->IsCollapsed()) Modal->Close();
			ReleaseGrid();
		}

	private:
		auto HasActiveDrag() const -> bool { return Drag && !Operation.expired(); }
		struct FDestinationPicker
		{
			std::function<void(std::string, std::string)> Submit;
			std::shared_ptr<MButton> Up, Cancel, Accept;
			std::shared_ptr<MEllipsisLabel> Path = MNew<MEllipsisLabel>({.Text = ""});
			std::shared_ptr<MSizeBox> Body = MNew<MSizeBox>({});
			std::optional<std::string> Next;
			std::string Physical, Virtual, Parent;
			std::shared_ptr<const FContentBrowserDirectorySnapshot> Children;
			std::function<void(std::string)> Navigate;
		};
		std::shared_ptr<FDestinationPicker> Picker;

		auto UpdateDestination() -> void
		{
			if (!Picker) return;
			if (Modal->IsCollapsed() || !Browser.CanMutateContent()) return Dismiss();
			auto& P = *Picker;
			auto& Model = Browser.Model;
			if (P.Next)
			{
				const auto Resolved = Model.ResolveMountPath(*P.Next);
				P.Next.reset();
				P.Physical.clear();
				P.Virtual.clear();
				P.Parent.clear();
				P.Children.reset();
				if (Resolved && Resolved.Mount->bContentWritable)
				{
					P.Physical = Resolved.NormalizedPhysicalPath;
					P.Virtual = Browser.PhysicalToVirtualDirectory(P.Physical);
					if (Browser.CanManageFolder(P.Physical, P.Virtual))
						P.Parent = std::filesystem::path(P.Physical).parent_path().generic_string();
				}
				P.Path->SetText(P.Virtual.empty() ? "Writable content roots" : P.Virtual);
				// Keep keyboard input in the modal when navigation removes the focused row.
				P.Cancel->RequestFocus();
				P.Up->SetEnabled(!P.Virtual.empty());
				P.Accept->SetEnabled(!P.Virtual.empty() && Browser.CanWriteDirectory(P.Physical, P.Virtual));
				P.Body->SetContent(MNew<MLabel>({.Text = "Loading folders..."}));
			}
			else if (P.Virtual.empty()) return;

			if (!P.Virtual.empty())
			{
				auto Snapshot = Model.GetDirectorySnapshot(P.Physical);
				if (!Snapshot) return Model.RequestDirectoryChildrenSnapshot(P.Physical);
				if (Snapshot == P.Children) return;
				P.Children = std::move(Snapshot);
			}
			auto Rows = MNew<MVerticalBox>({});
			bool Empty = true;
			auto Add = [&](std::string Label, std::string Path) {
				Empty = false;
				auto Button = MNew<MButton>({.Caption = std::move(Label), .OnClick = [Weak = std::weak_ptr(Picker), Path = std::move(Path)] {
					if (auto State = Weak.lock()) State->Navigate(Path);
				}});
				Button->SetStyleRole(&FMonaStyles::Tool);
				Rows->AddChild(Button);
			};
			if (P.Children)
			{
				for (const auto& Child : P.Children->Children)
				{
					auto Label = Child.filename().generic_string();
					if (!Model.IsShowingHiddenFiles() && Label.starts_with('.')) continue;
					Add(std::move(Label), Child.generic_string());
				}
			}
			else for (const auto& Mount : Model.GetMounts())
				if (Mount.bContentWritable) Add(Mount.VirtualRoot, Mount.PhysicalRoot);
			if (Empty) Rows->AddChild(MNew<MLabel>({
				.Text = P.Children ? "No subfolders" : "No writable content roots"}));
			auto Scroll = MNew<MScrollBox>({});
			Scroll->AddChild(Rows);
			if (P.Body->HasFocusWithin()) P.Cancel->RequestFocus();
			P.Body->SetContent(Scroll);
		}

		auto Defer(std::function<void()> Action) -> void
		{
			if (Pending) return;
			Pending = std::move(Action);
			Mona::FSlateApplication::Get().Defer([Weak = weak_from_this()] {
				if (auto V = Weak.lock(); V && V->Live())
					if (auto Run = std::exchange(V->Pending, {})) Run();
			});
		}

		auto Dismiss() -> void
		{
			if (!Modal->IsCollapsed()) Modal->Close();
			else ResetModal();
		}

		auto ResetModal() -> void
		{
			Picker.reset();
			if (Name && !Lifetime.expired()) Browser.CancelRename();
			Name.reset();
			Issue.reset();
		}

		auto Results() const -> std::shared_ptr<MListView> { return Grid ? Grid : List; }

		auto ShowInfo() -> void
		{
			auto Rows = MNew<MScrollBox>({});
			Rows->AddChild(MNew<MLabel>({.Text = "Selection Details"}));
			for (const auto& Row : Browser.SelectionDetails())
				Rows->AddChild(MNew<MEllipsisLabel>({.Text = Row.Label + "    " + Row.Value}));
			auto Cancel = MNew<MButton>({.Caption = "Close", .OnClick = [Weak = weak_from_this()] {
				if (auto V = Weak.lock()) V->Modal->Close();
			}});
			auto Box = MNew<MVerticalBox>({});
			Box->AddChild(Rows, FMonaBoxSize::Fill());
			Box->AddChild(Cancel);
			auto Size = MNew<MSizeBox>({.Width = {.Override = 340}, .Height = {.Override = 320}, .Content = Box});
			Modal->Open(Size, Cancel, Root, Results());
		}

		// Both views use record IDs. Browser commands address the current display order.
		auto Position(FId Record) const -> FId
		{
			auto Index = List->GetItemsSource()->FindIndex(Record);
			return Index ? FId{uint64(*Index) + 1} : FId{};
		}

		auto RecordId(FId Position) const -> FId
		{
			const auto& Order = List->GetItemsSource()->GetItems();
			return Position.Value && Position.Value <= Order.size() ? Order[Position.Value - 1] : FId{};
		}

		auto Primary(FId Id) const -> const FContentBrowserItem*
		{
			return Id.Value && Id.Value <= Items.size() ? &Items[Id.Value - 1] : nullptr;
		}

		auto GenerateMenu(FName Name, std::vector<FBrowserAction> Actions) -> std::shared_ptr<MWidget>
		{
			auto* Menus = UToolMenus::Get();
			Menus->ExtendMenu(Name);
			auto Content = Menus->GenerateWidget(Name, {
				.Populate = [&](UToolMenu& Menu) {
					for (auto& Action : Actions)
					{
						auto& Section = Menu.AddSection(Action.Group, Action.Group);
						Section.AddMenuEntry({}, FMenuEntryBlock{
							.Label = std::move(Action.Label),
							.Action = {.Execute = std::move(Action.Run), .CanExecute = [Enabled = Action.Enabled] { return Enabled; }},
							.Shortcut = std::move(Action.Shortcut)});
					}
				},
				.IsCurrent = [Weak = weak_from_this()] {
					auto View = Weak.lock();
					return View && View->Live();
				}});
			OpenMenu = Content;
			return Content;
		}

		auto GetItemContextMenu(FId Id, std::string Path, EBrowserMenu Menu, std::optional<FVector2f> Point = {})
			-> std::shared_ptr<MWidget>
		{
			if (Items.begin() != Browser.Model.GetItems().begin()) return {};
			auto* Item = Primary(Id);
			const auto& Selected = Browser.SelectionState.Selected;
			if (Item && !Selected.contains(Item->GetItemKey())) Item = nullptr;
			const bool Folder = !Path.empty() || (Item && std::ranges::any_of(Selected, [](const auto& Key) {
				return Key.GetItemType() == EContentBrowserItemFlags::Type_Folder;
			}));
			const auto Where = Point.value_or(Results()->GetArrangedGeometry().Bounds.Min);
			auto Actions = Browser.BuildMenu(Item, Path, Menu, [Weak = weak_from_this(), Where](auto Results) {
				if (auto V = Weak.lock(); V && V->Live())
					V->Root->PushMenu(V->GenerateMenu("ContentBrowser.Referencers", std::move(Results)), Where);
			});
			if (Menu == EBrowserMenu::Import)
			{
				if (Actions.empty()) Actions.push_back({{}, "No importers available", {}, false, {}});
				for (auto& Action : Actions) Action.Group = "Import into " + Browser.Model.GetCurrentVirtualPath();
				return GenerateMenu("ContentBrowser.Import", std::move(Actions));
			}
			if (Menu == EBrowserMenu::Create || (!Item && !Folder))
				return GenerateMenu("ContentBrowser.AddNewContextMenu", std::move(Actions));
			if (Folder) return GenerateMenu("ContentBrowser.FolderContextMenu", std::move(Actions));
			Actions.push_back({"Common", "Selection Details", {}, true, [Weak = weak_from_this(), Current = Browser.ActionGuard()] {
				if (auto V = Weak.lock(); V && V->Live() && Current()) V->ShowInfo();
			}});
			return GenerateMenu("ContentBrowser.AssetContextMenu", std::move(Actions));
		}

		static auto Hit(const MListView& View, FVector2f Point) -> FId
		{
			for (const auto& Row : View.GetRealizedRows())
				if (Row->GetArrangedGeometry().Clip.Contains(Point)) return View.GetItemId(*Row).value_or(FId{});
			return {};
		}

		auto ResetDrag() -> void
		{
			Operation.reset();
			Drag.reset();
			DragOrder = {};
		}

		auto DragCurrent() const -> bool
		{
			if (!Live() || !Drag || !Browser.GetDataSubsystem() || DragOrder.begin() != Browser.Model.GetItems().begin()) return false;
			return std::ranges::all_of(Drag->Items, [&](const auto& Item) {
				return Indices.contains(Item.GetItemKey()) && std::ranges::all_of(Item.InternalItems,
					[](const auto& Part) { return Part.GetOwnerDataSource() != nullptr; });
			});
		}

		auto BeginDrag(FId Id) -> std::shared_ptr<FMonaDragDropOperation>
		{
			const auto* Item = Primary(Id);
			if (!Item || Item->IsRedirector() || Items.begin() != Browser.Model.GetItems().begin()
				|| !Browser.SelectionState.Selected.contains(Item->GetItemKey())) return {};
			DragOrder = Items;
			Drag = std::make_shared<FDragSnapshot>();
			Drag->Items = ContentBrowserQuery::CopySelection(Items, Browser.SelectionState.Selected);
			if (Drag->Items.size() != Browser.SelectionState.Selected.size() || !DragCurrent())
			{
				ResetDrag();
				return {};
			}
			auto Op = Drag->MakeAssetOperation([Weak = weak_from_this(), Source = std::weak_ptr(Drag)] {
				auto V = Weak.lock();
				return V && !Source.expired() && V->Drag == Source.lock() && V->DragCurrent();
			});
			if (!Op) Op = std::make_shared<FMonaDecoratedDragDropOp>(std::format("{} content items", Drag->Items.size()));
			Op->OnFinished = [Weak = weak_from_this(), Source = std::weak_ptr(Drag)] {
				if (auto V = Weak.lock(); V && V->Drag == Source.lock()) V->ResetDrag();
			};
			Operation = Op;
			return Op;
		}

		auto Receive(const FMonaDragDropEvent& Event, bool Commit) -> bool
		{
			if (Event.Pointer.bPointerOccluded || Pending || Operation.lock() != Event.Operation || !DragCurrent()) return false;
			const auto Point = Event.Pointer.Position;
			std::string Physical;
			if (Tree->GetArrangedGeometry().Clip.Contains(Point))
			{
				const auto Id = Hit(*Tree, Point);
				if (!Id.Value || Id.Value > Paths.size()) return false;
				Physical = Paths[Id.Value - 1];
			}
			else if (Results()->GetArrangedGeometry().Clip.Contains(Point))
			{
				const auto* Target = Primary(Position(Grid ? Grid->Hit(Point) : Hit(*List, Point)));
				if (Target && !Target->IsFolder()) return false;
				Physical = Target ? ItemAttributes::PhysicalPath(*Target) : Browser.Model.GetCurrentPhysicalPath();
			}
			else return false;
			const auto Destination = Browser.PhysicalToVirtualDirectory(Physical);
			if (!Browser.CanWriteDirectory(Physical, Destination)
				|| !std::ranges::all_of(Drag->Items, [&](const auto& Item) { return Item.CanMove(Destination); })) return false;
			if (Commit)
			{
				// Keep the full provider selection private to browser moves. Viewports only get paths.
				Defer([this, Source = Drag, Physical, Destination, Current = Browser.ActionGuard()] {
					if (Current() && Browser.CanWriteDirectory(Physical, Destination))
						Browser.MoveItems(Source->Items, Destination);
				});
			}
			return true;
		}

		auto Input(const FMonaInput& Event) -> bool
		{
			if (Event.Type == EMonaInput::ContextMenu)
			{
				const bool Keyboard = Event.Source == EMonaInputSource::Keyboard;
				const auto Point = Event.Position;
				if (Keyboard ? Tree->HasFocusWithin() : Tree->GetArrangedGeometry().Clip.Contains(Point))
				{
					const auto Id = Keyboard ? Tree->GetSelection().GetSelectorItem().value_or(FId{}) : Hit(*Tree, Point);
					if (Id == FavoritesGroup) return true;
					std::string Path = Browser.Model.GetCurrentPhysicalPath();
					if (const auto* Favorite = FavoritePath(Id))
					{
						const auto Resolved = FMountPaths::ResolveAssetPath(*Favorite);
						if (!Resolved) return true;
						Path = Resolved->PhysicalPath.generic_string();
					}
					else if (Id.Value && Id.Value <= Paths.size()) Path = Paths[Id.Value - 1];
					Root->PushMenu(GetItemContextMenu({}, Path, EBrowserMenu::Context, Point), Point);
				}
				else if (Keyboard ? Results()->HasFocusWithin() : Body->GetArrangedGeometry().Clip.Contains(Point))
				{
					auto Id = Keyboard ? Cursor : Position(Grid ? Grid->Hit(Point) : Hit(*List, Point));
					const auto* Item = Primary(Id);
					const bool Create = Event.Has(EKeyModFlags::Control);
					if (!Create && (!Item || !Browser.SelectionState.Selected.contains(Item->GetItemKey())))
						Select(Item ? FIntent::Press : FIntent::Clear, Id, EKeyModFlags::None);
					Root->PushMenu(GetItemContextMenu(Create ? FId{} : Id, {}, Create ? EBrowserMenu::Create : EBrowserMenu::Context, Point), Point);
				}
				else return false;
				return true;
			}
			if (const auto Codepoint = Tree->HasFocusWithin() ? TypeAhead.Read(Event) : 0)
			{
				auto Match = TypeAhead.Match(*Tree, Codepoint, [this](FId Id) {
					if (const auto* Favorite = FavoritePath(Id)) return FolderName(*Favorite);
					const auto& Path = Paths.at(Id.Value - 1);
					auto Virtual = Id.Value <= RootCount ? Browser.PhysicalToVirtualDirectory(Path) : std::string{};
					return FolderName(Virtual.empty() ? Path : Virtual);
				});
				if (Match.Value)
				{
					Tree->SetSelection(Match);
					Tree->RequestScrollIntoView(Match);
					OpenFolder(Match);
				}
				return true;
			}
			if (Event.Type != EMonaInput::KeyDown || Search->HasFocusWithin() || FolderSearch->HasFocusWithin()) return false;
			using enum EBrowserCommand;
			std::optional<EBrowserCommand> Command;
			if (Event.Mods == EKeyModFlags::None)
			{
				if (Event.Key == EKey::F2) Command = Rename;
				if (Event.Key == EKey::Delete) Command = Delete;
				if (Event.Key == EKey::F5) Command = Refresh;
			}
			if (Event.Mods == EKeyModFlags::Control)
			{
				if (Event.Key == EKey::C) Command = Copy;
				if (Event.Key == EKey::V) Command = Paste;
				if (Event.Key == EKey::D) Command = Duplicate;
			}
			if (Event.Mods == (EKeyModFlags::Control | EKeyModFlags::Shift) && Event.Key == EKey::N) Command = NewFolder;
			if (!Command) return false;
			if (Event.bRepeat || Pending || Items.begin() != Browser.Model.GetItems().begin()) return true;
			std::string Path;
			if (Tree->HasFocusWithin())
			{
				if (*Command == Copy || *Command == Duplicate) return true;
				if (*Command == Rename || *Command == Delete)
				{
					auto Id = Tree->GetSelection().GetSelectorItem();
					if (!Id || !Id->Value || Id->Value > Paths.size()) return true;
					Path = Paths[Id->Value - 1];
				}
			}
			Defer([this, Current = Browser.ActionGuard(), Key = *Command, Path] {
				if (!Current()) return;
				if (Path.empty()) Browser.Execute(Key);
				else if (Browser.CanManageFolder(Path, Browser.PhysicalToVirtualDirectory(Path)))
					Browser.FocusFolderInParent(Path, Key == EBrowserCommand::Delete);
			});
			return true;
		}

		auto UpdateName() -> void
		{
			if (Name && (Modal->IsCollapsed() || (!Browser.PendingFolder && !Browser.RenameTarget.IsValid())))
			{
				Dismiss();
				return;
			}
			if (!Name && (Browser.PendingFolder || Browser.RenameTarget.IsValid()))
			{
				auto Box = MNew<MVerticalBox>({});
				Box->AddChild(MNew<MLabel>({.Text = Browser.PendingFolder ? "New Folder" : "Rename"}));
				Name = std::make_shared<MBrowserName>(Browser.RenameBuffer.data());
				Name->Submit = [Weak = weak_from_this()] {
					if (auto V = Weak.lock()) V->Defer([Self = V.get()] { Self->SubmitName(); });
				};
				Box->AddChild(Name);
				Issue = MNew<MEllipsisLabel>({.Text = ""});
				Box->AddChild(Issue);
				Box->AddChild(MNew<MButton>({.Caption = "Confirm", .OnClick = Name->Submit}));
				Box->AddChild(MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak = weak_from_this()] {
					if (auto V = Weak.lock()) V->Modal->Close();
				}}));
				auto Size = MNew<MSizeBox>({.Width = {.Override = 340}, .Content = Box});
				Modal->Open(Size, Name, Root, Results());
			}
		}

		auto SubmitName() -> void
		{
			if (!Name) return;
			const auto Text = Name->GetCurrentText();
			const auto* Item = Browser.SelectedItem();
			if (!Browser.CanMutateContent()) Issue->SetText("Editing is currently disabled.");
			else if (Text.size() >= Browser.RenameBuffer.size()) Issue->SetText("Name is too long.");
			else if (!Browser.PendingFolder && (!Item || Item->GetItemKey() != Browser.RenameTarget)) Dismiss();
			else
			{
				Browser.RenameBuffer.fill(0);
				std::ranges::copy(Text, Browser.RenameBuffer.begin());
				if (Browser.CommitRename(Item ? *Item : FContentBrowserItem{})) Dismiss();
				else Issue->SetText(Browser.PendingFolder && !Browser.PendingFolder->ValidationError.empty()
					? Browser.PendingFolder->ValidationError : "Could not apply this name.");
			}
		}

		auto ReleaseGrid() -> void
		{
			if (!Grid) return;
			Grid->ReleaseImages();
			Body->SetContent(nullptr);
			Grid.reset();
			if (!Lifetime.expired()) Browser.ThumbnailReferences->CancelPendingRequests();
		}

		auto TileLayout(const FMonaGeometry& Geometry, float Delta = 0) const -> FBrowserTileLayout
		{
			const float Scale = Geometry.PixelScale > 0 ? Geometry.PixelScale : 1;
			const float Size = std::round(Browser.IconSize * Scale) / Scale;
			return FBrowserTileLayout::Fit(std::min(Size + 8.f * Delta, FPresentationSettings::MaximumIconSize),
				Geometry.GetLocalSize().y, Root->Styles());
		}

		auto CanZoom(float Delta) const -> bool
		{
			if (!Live() || Browser.bIconSizeLocked || !Grid) return false;
			if (Delta < 0) return Browser.IconSize > FPresentationSettings::MinimumIconSize;
			return Browser.IconSize < FPresentationSettings::MaximumIconSize && !TileLayout(Body->GetArrangedGeometry(), Delta).Compact;
		}

		auto Zoom(float Delta) -> void
		{
			if (!Live() || Browser.bIconSizeLocked || !Grid) return;
			Browser.IconSize = std::clamp(Browser.IconSize + 8.f * Delta,
				FPresentationSettings::MinimumIconSize, FPresentationSettings::MaximumIconSize);
			SavePreferences();
		}

		auto UpdateColumns() -> void
		{
			const auto Header = Details->GetHeaderRow();
			const auto& Columns = Header->GetColumns();
			const float Width = List->GetArrangedGeometry().GetLocalSize().x;
			if (Width > 0)
			{
				const float Remaining = Width - Columns[0].MinWidth;
				const bool Type = Remaining >= Columns[1].Width;
				const bool Size = Remaining >= Columns[1].Width + Columns[2].Width;
				if (Type != Columns[1].bVisible || Size != Columns[2].bVisible)
				{
					auto Next = Columns;
					Next[1].bVisible = Type;
					Next[2].bVisible = Size;
					Header->SetColumns(std::move(Next));
				}
				Sort->SetCollapsed(Size);
			}
			const auto& Model = Browser.Model;
			const auto Key = std::ranges::find(SortKeys, Model.GetSortColumn());
			if (Key == SortKeys.end()) Header->SetSort({}, EOrder::None);
			else
			{
				const size_t Index = Key - SortKeys.begin();
				const auto& Field = Header->GetColumns()[Index];
				Header->SetSort(Field.Id, Model.IsSortAscending() ? EOrder::Ascending : EOrder::Descending);
			}
		}

		auto UpdateBody(bool Changed) -> void
		{
			const bool Tiles = Browser.ViewMode == EContentBrowserViewMode::Grid;
			if (Tiles) Sort->SetCollapsed(true);
			else UpdateColumns();
			const auto Geometry = Body->GetArrangedGeometry();
			const auto Layout = Grid && !Geometry.IsArranged() ? Grid->GetTileLayout() : TileLayout(Geometry);
			const bool Replace = Tiles ? !Grid || Grid->GetTileLayout() != Layout : !Details->GetParent();
			const bool Reflow = Tiles && (Replace || Grid->GetItemsSource() != List->GetItemsSource());
			FId Target = Replace || Changed ? Cursor : FId{};
			FId Anchor;
			if (Reflow && Grid)
			{
				// Restore the first visible item by key. Only follow a cursor that was on screen.
				if (const auto It = Indices.find(Grid->FirstVisibleKey()); It != Indices.end()) Anchor = It->second;
				Target = Grid->IsCursorVisible() ? Cursor : FId{};
			}
			if (Replace)
			{
				const bool Focused = Body->HasFocusWithin();
				if (Tiles)
				{
					if (Grid) Grid->ReleaseImages();
					Grid = MNew<MBrowserGrid>({.Layout = Layout, .OnSelectionIntent = IntentHandler,
						.OnZoom = [Weak = weak_from_this()](float Delta) {
							if (auto V = Weak.lock()) V->Zoom(Delta);
						}});
					Grid->OnVisibleRowsChanged = [Weak = weak_from_this()] {
						if (auto V = Weak.lock(); V && V->Live() && V->Grid)
						{
							V->Grid->RequestThumbnails(*V->Browser.ThumbnailReferences);
							V->PresentThumbnails();
						}
					};
					Grid->SetOnMouseButtonDoubleClick(DoubleClickHandler);
					Grid->BeginDrag = StartDrag;
					Body->SetContent(MNew<MTableView>({.Body = Grid, .Visibility = EMonaTableScrollBar::Always}));
				}
				else
				{
					ReleaseGrid();
					Body->SetContent(Details);
				}
				if (Focused) (Grid ? std::static_pointer_cast<MListView>(Grid) : List)->RequestFocus();
			}
			if (Reflow)
			{
				Grid->SetItems(Items, List->GetItemsSource(), RowPresentation);
				Grid->SetSelectionProjection(List->GetSelectedItems(), RecordId(Cursor));
				if (Anchor.Value) Grid->RestoreScrollAnchor({RecordId(Anchor)});
			}
			if (!Items.empty() && !Browser.Model.IsLoading() && Geometry.IsArranged())
			{
				if (const auto Index = Browser.TakeRevealIndex()) Target = {uint64(*Index) + 1};
				else if (Browser.bResetContentScroll) Target = {1};
				Browser.bResetContentScroll = false;
			}
			if (Target.Value)
			{
				if (Grid) Grid->RequestScrollIntoView(RecordId(Target));
				else List->RequestScrollIntoView(RecordId(Target));
			}
		}

		auto Live() const -> bool { return !Lifetime.expired() && Root->IsMounted(); }
		auto OnItemDoubleClicked(FId Id) -> void
		{
			const auto* Item = Primary(Id);
			if (!Item || Items.begin() != Browser.Model.GetItems().begin() || !RepeatedPress
				|| PressedKey != Item->GetItemKey() || Browser.SelectionState.Selected.size() != 1
				|| !Browser.SelectionState.Selected.contains(*PressedKey)) return;
			PressedKey.reset();
			Browser.Execute(EBrowserCommand::Open, Item);
		}

		auto Select(FIntent Intent, FId Id, EKeyModFlags Mods) -> FResult
		{
			if (Items.begin() != Browser.Model.GetItems().begin()) return FResult::Reject;
			if (Intent == FIntent::Press)
			{
				const auto* Item = Primary(Id);
				if (!Item) return FResult::Reject;
				const auto Key = Item->GetItemKey();
				const auto& Selected = Browser.SelectionState.Selected;
				RepeatedPress = PressedKey == Key && Selected.size() == 1 && Selected.contains(Key);
				PressedKey = Key;
				if (Mods == EKeyModFlags::None && Selected.size() > 1 && Selected.contains(Key)) return FResult::Defer;
			}
			if (Intent == FIntent::Release) Mods = EKeyModFlags::None;
			if (Intent == FIntent::Clear) Browser.ClearSelection();
			else if (Intent == FIntent::SelectAll)
			{
				Browser.ClearSelection();
				if (!Items.empty())
				{
					Browser.SelectItem(0, false, false);
					Browser.SelectItem(Items.size() - 1, true, false);
				}
			}
			else
			{
				if (!Id.Value || Id.Value > Items.size()) return FResult::Reject;
				if (Intent == FIntent::Activate && Mods == EKeyModFlags::None)
				{
					Browser.Execute(EBrowserCommand::Open, &Items[Id.Value - 1]);
					return FResult::Handle;
				}
				Browser.SelectItem(Id.Value - 1, (Mods & EKeyModFlags::Shift) != EKeyModFlags::None,
					(Mods & EKeyModFlags::Control) != EKeyModFlags::None);
			}
			Cursor = Id;
			ProjectSelection();
			return FResult::Handle;
		}

		auto ProjectSelection() -> void
		{
			std::vector<FId> Visible;
			for (const auto& Key : Browser.SelectionState.Selected)
				if (auto It = Indices.find(Key); It != Indices.end()) Visible.push_back(It->second);
			if (Visible.empty()) Cursor = {};
			else if (!std::ranges::contains(Visible, Cursor)) Cursor = Visible.front();
			if (DetailsDirty) return;
			for (auto& Id : Visible) Id = RecordId(Id);
			List->SetSelectionProjection(Visible, RecordId(Cursor));
			if (Grid && Grid->GetItemsSource() == List->GetItemsSource())
				Grid->SetSelectionProjection(Visible, RecordId(Cursor));
		}

		auto BuildPath() -> void
		{
			auto Line = MNew<MHorizontalBox>({});
			auto Navigate = [Weak = weak_from_this()](const std::string& Path) {
				if (auto V = Weak.lock(); V && V->Live()) V->Browser.NavigateToPhysical(Path);
			};
			std::filesystem::path Path("/");
			auto CurrentPath = std::filesystem::path(Directory);
			if (!CurrentPath.has_filename()) CurrentPath = CurrentPath.parent_path();
			if (CurrentPath.parent_path().has_relative_path())
			{
				auto Parents = MNew<MClippingHorizontalBox>({});
				FMenuEntries Destinations;
				for (const auto& Part : CurrentPath.parent_path().relative_path())
				{
					Path /= Part;
					auto Destination = Path.generic_string();
					auto Open = [Navigate, Destination] { Navigate(Destination); };
					Destinations.push_back({std::move(Destination), {Open}});
					auto Button = MNew<MButton>({.Caption = Part.generic_string(), .OnClick = std::move(Open)});
					Button->SetStyleRole(&FMonaStyles::Tool);
					auto Group = MNew<MHorizontalBox>({});
					Group->AddChild(Button);
					Group->AddChild(MNew<MEditorIcon>({.Icon = EEditorIcon::Expand}), {}, {.Vertical = EMonaAlign::Center});
					Parents->AddCommand(Group);
				}
				auto Menu = MNew<SMenuAnchor>({.Caption = "…", .Entries = std::move(Destinations)});
				Menu->SetToolTipText("Parent folders");
				Parents->SetOverflow(Menu);
				Line->AddChild(Parents, {.Rule = EMonaSizeRule::StretchContent, .Grow = 0, .Limits = {.Min = 32}});
			}
			auto Current = MNew<MEllipsisLabel>({.Text = CurrentPath.filename().generic_string(), .Role = &FMonaStyles::Heading});
			Current->SetToolTipText(Directory);
			Line->AddChild(Current, {.Rule = EMonaSizeRule::StretchContent, .Grow = 0, .Shrink = .1f, .Limits = {.Min = 48}},
				{.Padding = {4, 0, 0, 0}, .Vertical = EMonaAlign::Center});
			Crumbs->SetContent(Line);
		}

		// Real tree IDs are one-based indices in Paths. Keep aliases outside that
		// range so file operations can never act on a bookmark by accident.
		static constexpr FId FavoritesGroup{uint64(1) << 32};

		static auto FolderName(std::string_view Path) -> std::string
		{
			while (Path.ends_with('/')) Path.remove_suffix(1);
			return std::string(Path.substr(Path.rfind('/') + 1));
		}

		auto FavoritePath(FId Id) const -> const std::string*
		{
			if (Id.Value <= FavoritesGroup.Value) return nullptr;
			const auto Index = Id.Value - FavoritesGroup.Value - 1;
			return Index < Favorites.size() ? &Favorites[Index] : nullptr;
		}

		auto OpenFolder(FId Id) -> void
		{
			const auto* Path = FavoritePath(Id);
			if (!Path && Id.Value && Id.Value <= Paths.size()) Path = &Paths[Id.Value - 1];
			if (!Path) return;
			if (!Browser.NavigateToPhysical(*Path))
			{
				Root->RequestWidgetUpdate();
				Notice = "Folder is no longer available";
				RevealFolder = FoldersDirty = true;
			}
		}

		auto RefreshFolders() -> void
		{
			auto& Model = Browser.Model;
			const auto& Current = Model.GetCurrentVirtualPath();
			const auto& Saved = Browser.PresentationSettings.FavoriteFolders;
			const bool FavoritesChanged = Favorites != Saved;
			if (!FavoritesChanged && !FoldersDirty && DirectoryRevision == Model.GetDirectoryRevision() && Current == Directory
				&& ShowHidden == Model.IsShowingHiddenFiles()) return;
			FoldersDirty = false;
			DirectoryRevision = Model.GetDirectoryRevision();
			ShowHidden = Model.IsShowingHiddenFiles();
			if (Current != Directory)
			{
				Directory = Current;
				Notice.clear();
				BuildPath();
				RevealFolder = true;
			}
			for (size_t I = 0; AppliedFilter.empty() && I < Paths.size(); ++I)
			{
				if (Tree->IsItemExpanded({I + 1})) Expanded.insert(Paths[I]);
				else Expanded.erase(Paths[I]);
			}
			std::vector<std::string> Next;
			std::vector<FMonaTreeItemsSource::FItem> Nodes;
			auto Append = [&](const std::string& Parent, FId ParentId) {
				auto Snapshot = Model.GetDirectorySnapshot(Parent);
				if (!Snapshot) { Model.RequestDirectoryChildrenSnapshot(Parent); return; }
				for (const auto& Child : Snapshot->Children)
				{
					if (!Model.IsShowingHiddenFiles() && Child.filename().generic_string().starts_with('.')) continue;
					Next.push_back(Child.lexically_normal().generic_string());
					Nodes.push_back({{Next.size()}, ParentId});
				}
			};
			Append("/", {});
			RootCount = Next.size();
			// Root IDs are positional. Prioritize project content before assigning children.
			auto Project = std::ranges::find_if(Next, [&](const auto& Path) {
				return Browser.PhysicalToVirtualDirectory(Path) == FMountPaths::ProjectContentMountRoot;
			});
			if (Project != Next.end()) std::rotate(Next.begin(), Project, std::next(Project));
			FId Selected;
			for (size_t I = 0; I < Next.size(); ++I)
			{
				const auto Path = Next[I];
				const FId Id{I + 1};
				auto Virtual = Browser.PhysicalToVirtualDirectory(Path);
				if (Virtual.empty()) Virtual = Path;
				if (!Virtual.ends_with('/')) Virtual += '/';
				if (Virtual == Current || Path == Model.GetCurrentPhysicalPath()) Selected = Id;
				if (!Nodes[I].Parent.Value || Current.starts_with(Virtual) || Expanded.contains(Next[Nodes[I].Parent.Value - 1]))
				{
					Append(Path, Id);
				}
			}
			const auto Filter = FolderSearch->GetInput()->GetCurrentText();
			if (FavoritesChanged || Next != Paths || AppliedFilter != Filter)
			{
				if (AppliedFilter.empty()) ExpandFavorites = Tree->IsItemExpanded(FavoritesGroup);
				if (Saved.size() > Favorites.size()) ExpandFavorites = true;
				AppliedFilter = Filter;
				Paths = std::move(Next);
				Favorites = Saved;
				if (!AppliedFilter.empty())
				{
					// Search cached paths without recursively scanning mounts or changing expansion.
					Nodes.clear();
					for (size_t I = 0; I < Paths.size(); ++I)
					{
						const auto Virtual = I < RootCount ? Browser.PhysicalToVirtualDirectory(Paths[I]) : std::string{};
						if (StringUtils::ContainsInsensitive(FolderName(Virtual.empty() ? Paths[I] : Virtual), AppliedFilter))
							Nodes.push_back({{I + 1}, {}});
					}
				}
				else if (!Favorites.empty())
				{
					Nodes.insert(Nodes.begin(), FMonaTreeItemsSource::FItem{FavoritesGroup, {}, false});
					for (size_t I = 0; I < Favorites.size(); ++I)
						Nodes.push_back({{FavoritesGroup.Value + I + 1}, FavoritesGroup});
				}
				Tree->RefreshTree(FMonaTreeItemsSource::Create(Nodes));
				Tree->RebuildList();
				if (AppliedFilter.empty())
				{
					if (!Favorites.empty()) Tree->SetItemExpansion(FavoritesGroup, ExpandFavorites);
					for (size_t I = 0; I < Paths.size(); ++I)
						Tree->SetItemExpansion({I + 1}, Expanded.contains(Paths[I]));
				}
			}
			if (Selected.Value && RevealFolder && AppliedFilter.empty())
			{
				Tree->RequestRevealItem(Selected);
				RevealFolder = false;
			}
			if (Selected.Value && Tree->GetItemsSource()->FindIndex(Selected)) Tree->SetSelection(Selected);
			if (FavoritesChanged && !Favorites.empty() && AppliedFilter.empty()) Tree->RequestScrollIntoView(FavoritesGroup);
		}

		FContentBrowserPanel& Browser;
		std::weak_ptr<void> Lifetime;
		std::shared_ptr<MOverlay> Surface = MNew<MOverlay>({});
		std::shared_ptr<MBrowserRoot> Root = std::make_shared<MBrowserRoot>();
		std::shared_ptr<MModalLayer> Modal = MNew<MModalLayer>({});
		std::shared_ptr<MBrowserName> Name;
		std::shared_ptr<MEllipsisLabel> Issue;
		std::function<void()> Pending;
		std::shared_ptr<MSizeBox> Crumbs = MNew<MSizeBox>({});
		std::shared_ptr<MSplitter> Panes;
		std::shared_ptr<MSizeBox> Body = MNew<MSizeBox>({});
		std::shared_ptr<MTableView> Details;
		std::shared_ptr<MComboBox> Sort;
		std::shared_ptr<MEditorSlider> ZoomTrack = MNew<MEditorSlider>({
			.Min = FPresentationSettings::MinimumIconSize, .Max = FPresentationSettings::MaximumIconSize, .Step = 1});
		std::shared_ptr<MBrowserGrid> Grid;
		MListView::FSelectionIntent IntentHandler;
		MListView::FOnMouseButtonDoubleClick DoubleClickHandler;
		std::optional<FContentBrowserItemKey> PressedKey;
		bool RepeatedPress = false;
		std::function<std::shared_ptr<FMonaDragDropOperation>(FId)> StartDrag;
		FContentBrowserItemRange DragOrder;
		std::shared_ptr<FDragSnapshot> Drag;
		std::weak_ptr<FMonaDragDropOperation> Operation;
		bool DetailsDirty = true;
		std::shared_ptr<const FContentBrowserItemRecords> Records;
		uint64 RowPresentation = 0;
		std::shared_ptr<MSearchBox> Search, FolderSearch;
		std::string AppliedFilter;
		bool ExpandFavorites = true;
		std::shared_ptr<MTreeView> Tree;
		FMonaTypeAhead TypeAhead;
		std::vector<std::string> Favorites;
		size_t RootCount = 0;
		std::shared_ptr<MListView> List;
		std::shared_ptr<MEllipsisLabel> Status = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Status});
		std::string Directory, Notice;
		uint64 DirectoryRevision = 0;
		bool FoldersDirty = true;
		bool ShowHidden = false;
		bool RevealFolder = true;
		std::vector<std::string> Paths;
		std::unordered_set<std::string> Expanded;
		FContentBrowserItemRange Items;
		std::unordered_map<FContentBrowserItemKey, FId, FContentBrowserItemKeyHash> Indices;
		std::weak_ptr<MWidget> OpenMenu;
		FId Cursor;
	};

	auto MBrowserRoot::OnRootChanged() -> void
	{
		if (IsMounted()) RequestWidgetUpdate();
		else if (auto V = View.lock()) V->Suspend();
	}

	auto MBrowserRoot::OnWidgetUpdate() -> void
	{
		if (auto V = View.lock()) V->ApplyChanges();
	}

	auto MBrowserRoot::UpdateChildrenAfterLayout() -> void
	{
		if (auto V = View.lock()) V->AfterLayout();
	}

	auto MBrowserRoot::OnFocusChanging(const std::shared_ptr<MWidget>&, const std::shared_ptr<MWidget>& Next) -> void
	{
		if (auto V = View.lock()) V->ResetTypeAhead(Next);
	}

	auto FContentBrowserPanel::RequestViewUpdate() -> void
	{
		if (auto View = Retained.lock()) View->RequestUpdate();
	}

	auto FContentBrowserPanel::PresentThumbnails() -> void
	{
		if (auto View = Retained.lock()) View->PresentThumbnails();
	}

	auto FContentBrowserPanel::ShowDestinationPicker(bool Duplicate, std::function<void(std::string, std::string)> Submit) -> void
	{
		if (auto View = Retained.lock()) View->ShowDestination(Duplicate, std::move(Submit));
	}

	auto FContentBrowserPanel::CreateRetainedBrowser() -> std::shared_ptr<IRetainedBrowser>
	{
		if (!Retained.expired() || !GetDataSubsystem() || PendingFolder || PendingItemAction || RenameTarget.IsValid()) return {};
		auto View = std::make_shared<FRetainedBrowser>(*this);
		View->Build();
		Retained = View;
		return View;
	}
}

#include "Framework/Application/SlateApplication.h"
#include "Widgets/MTreeView.h"
#include "Containers/ArrayView.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MListView.h"
#include "Panels/BrowserName.h"
#include "Panels/BrowserFolderTree.h"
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
#include "Widgets/MButton.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MFilterButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MModalLayer.h"
#include "Widgets/MScrollBox.h"
#include "Widgets/MSeparator.h"
#include "Widgets/SComboButton.h"
#include "Widgets/SMenuAnchor.h"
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
		using FFolder = FBrowserFolderTree::FFolder;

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
				MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaDockStyle>("Dock").Well.Paint(Out, Bounds, Clip);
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
			auto Styles() const -> const FMonaNamedStyleSet& { return MonaCoreStyle::Resolve(GetStyleSet()); }
			std::function<bool(const FMonaPointerEvent&)> Context;
			std::function<bool(const FMonaKeyEvent&, bool)> Key;
			std::function<bool(const FMonaTextEvent&)> Character;
			std::function<bool(const FMonaDragDropEvent&, bool)> Receive;
			auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override { return Receive(Event, false) ? FMonaReply::Handled() : FMonaReply::Unhandled(); }
			auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override { return Receive(Event, true) ? FMonaReply::Handled() : FMonaReply::Unhandled(); }
			auto OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return Context(Event) ? FMonaReply::Handled() : FMonaReply::Unhandled();
			}

			auto OnPreviewKeyDown(const FMonaGeometry&, const FMonaKeyEvent& Event) -> FMonaReply override;
			auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				return Key(Event, false) ? FMonaReply::Handled() : FMonaReply::Unhandled();
			}

			auto OnKeyUp(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				return Key(Event, true) ? FMonaReply::Handled() : FMonaReply::Unhandled();
			}

			auto OnKeyChar(const FMonaGeometry& Geometry, const FMonaTextEvent& Event) -> FMonaReply override
			{
				return Character(Event) ? FMonaReply::Handled() : FMonaReply::Unhandled();
			}
		};

		class MBrowserRow final : public MMultiColumnTableRow
		{
		public:
			FBrowserItem Record;
			std::function<std::shared_ptr<FMonaDragDropOperation>(FBrowserItem)> BeginDrag;
			auto CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation> override
			{
				return BeginDrag ? BeginDrag(Record) : nullptr;
			}

			auto GenerateWidgetForColumn(FName Column) -> std::shared_ptr<MWidget> override
			{
				const auto& Item = *Record;
				if (Column == "Name")
				{
					auto Line = MNew<MHorizontalBox>({});
					Line->AddSlot({.Content = MNew<MEditorIcon>({.Icon = ItemIcon(Item)}), .Layout = {.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center}});
					Line->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Item.GetItemName()}), .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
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
		explicit FRetainedBrowser(FContentBrowserPanel& Owner) : Browser(Owner), Lifetime(Owner.ExtensionLifetime), Items(Owner.Model.GetItems()) {}
		auto CanYield() const -> bool override { return !HasActiveDrag() && !Pending && Modal->IsCollapsed() && OpenMenu.expired(); }
		auto Content() const -> std::shared_ptr<MWidget> override { return Surface; }

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root->View = Weak;
			Browser.Model.SetOnDirectoryChanged([Weak](const std::string& Path) {
				if (auto V = Weak.lock())
				{
					V->Folders.DirectoryChanged(Path);
					if (V->Picker && (Path.empty() || Path == V->Picker->Physical)) V->Picker->Dirty = true;
					V->RequestUpdate();
				}
			});
			Modal->OnClosed = [Weak] {
				if (auto V = Weak.lock()) V->ResetModal();
			};
			Surface->AddSlot({.Content = Root, .Placement = 0});
			Surface->AddSlot({.Content = Modal, .Placement = 1});
			Root->Context = [Weak](const FMonaPointerEvent& Event) {
				auto V = Weak.lock();
				return V && V->Live() && V->OpenContext(Event);
			};
			Root->Key = [Weak](const FMonaKeyEvent& Event, bool Released) {
				auto V = Weak.lock();
				return V && V->Live() && V->OnKey(Event, Released);
			};
			Root->Character = [Weak](const FMonaTextEvent& Event) {
				auto V = Weak.lock();
				return V && V->Live() && V->Tree->HasFocusWithin() && V->FindFolder(V->TypeAhead.Read(Event));
			};
			Root->Receive = [Weak](const FMonaDragDropEvent& Event, bool Commit) {
				auto V = Weak.lock();
				return V && V->Live() && V->Receive(Event, Commit);
			};
			StartDrag = [Weak](FBrowserItem Id) -> std::shared_ptr<FMonaDragDropOperation> {
				auto V = Weak.lock();
				return V && V->Live() ? V->BeginDrag(Id) : nullptr;
			};
			auto Navigation = MNew<MEditorStrip>({.Role = "MenuBar"});
			auto MenuButton = [Weak](const char* Label, EBrowserMenu Menu) {
				auto Generate = [Weak, Menu]() -> std::shared_ptr<MWidget> {
					auto V = Weak.lock();
					if (!V || !V->Live()) return {};
					return V->GetItemContextMenu(Menu == EBrowserMenu::Context ? V->Cursor() : FBrowserItem{}, {}, Menu);
				};
				if (Menu == EBrowserMenu::Create) return MNew<SComboButton>({.Caption = Label, .OnGetMenuContent = Generate});
				auto Row = MNew<MHorizontalBox>({});
				Row->AddSlot({.Content = MNew<MEditorIcon>({.Icon = Menu == EBrowserMenu::Import ? EEditorIcon::Import : EEditorIcon::More}), .Layout = {.Vertical = EMonaAlign::Center}});
				if (Menu == EBrowserMenu::Import)
				{
					auto Text = MNew<MLabel>({.Text = Label});
					Text->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
						auto V = Weak.lock();
						return !V || V->Root->GetArrangedGeometry().GetLocalSize().x < 760;
					}));
					Row->AddSlot({.Content = Text, .Layout = {.Padding = {.Left = 4}, .Vertical = EMonaAlign::Center}});
				}
				auto Button = MNew<SComboButton>({.Content = Row, .OnGetMenuContent = Generate});
				Button->SetToolTipText(Label);
				return Button;
			};
			auto Add = MenuButton("+ Add", EBrowserMenu::Create);
			Navigation->AddSlot({.Content = Add, .Layout = {.Padding = {6, 4, 4, 4}}});
			auto Import = MenuButton("Import", EBrowserMenu::Import);
			Navigation->AddSlot({.Content = Import, .Layout = {.Padding = {0, 4, 6, 4}}});
			Navigation->AddSlot({.Content = MNew<MSeparator>({}), .Layout = {.Padding = {.Right = 4}, .Vertical = EMonaAlign::Center}});
			auto History = [&](const char* Label, EEditorIcon Icon, int32 Delta) {
				Navigation->AddSlot({.Content = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(Icon).Compact(true).Entry({Label, {
					.Execute = [Weak, Delta] { if (auto V = Weak.lock(); V && V->Live()) V->Browser.NavigateHistory(Delta); },
					.CanExecute = [Weak, Delta] {
						auto V = Weak.lock();
						return V && V->Live() && V->Browser.Model.CanNavigateHistory(Delta);
					}}}))});
			};
			History("Back", EEditorIcon::Back, -1);
			History("Forward", EEditorIcon::Forward, 1);
			Navigation->AddSlot({.Content = MNew<MSeparator>({}), .Layout = {.Vertical = EMonaAlign::Center}});
			Navigation->AddSlot({.Content = Crumbs, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {4, 0, 4, 0}}});
			auto Bar = MNew<MHorizontalBox>({});
			auto ModeButton = [&](const char* Label, EEditorIcon Icon, EContentBrowserViewMode Mode) {
				Bar->AddSlot({.Content = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(Icon).Compact(true).Entry({Label, {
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
					}}}))});
			};
			ModeButton("Grid", EEditorIcon::Grid, EContentBrowserViewMode::Grid);
			ModeButton("List", EEditorIcon::List, EContentBrowserViewMode::Details);
			auto Options = MNew<MEditorStrip>({.Role = "ToolBar"});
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
			Options->AddSlot({.Content = Filter, .Layout = {.Padding = {6, 4, 6, 4}}});
			Options->AddSlot({.Content = Search, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 4, 6, 4}}});
			auto Actions = MenuButton("Actions", EBrowserMenu::Context);
			Bar->AddSlot({.Content = Actions, .Layout = {.Padding = {.Left = 4}}});
			Options->AddSlot({.Content = Bar, .Layout = {.Padding = {0, 4, 6, 4}}});
			Root->AddSlot({.Content = Navigation});

			Tree = MNew<MTreeView<FFolder>>({.ItemHeight = 26, .TreeItemsSource = &Folders.Roots, .OnGenerateRow = [Weak](FFolder Id, const std::shared_ptr<MTableViewBase>&) {
				auto V = Weak.lock();
				require(V && Id);
				auto Row = MNew<MIconTreeRow>({.Indent = 14});
				if (Id == V->Folders.FavoritesGroup)
				{
					Row->SetToolTipText("Favorite folders");
					Row->Bind("Favorites", nullptr, true);
					return Row;
				}
				if (const auto* Favorite = V->FavoritePath(Id))
				{
					Row->SetToolTipText(*Favorite);
					Row->Bind(FBrowserFolderTree::FolderName(*Favorite), "Folder");
					return Row;
				}
				const auto& Path = Id->Path;
				if (V->Lifetime.expired())
				{
					Row->Bind(FBrowserFolderTree::FolderName(Path), "Folder", Id->Root);
					return Row;
				}
				const auto Mount = V->Browser.Model.ResolveMountPath(Path);
				auto Label = Mount ? Mount.VirtualPath : Path;
				Row->SetToolTipText(Label);
				const bool RootFolder = Id->Root;
				const bool Shared = RootFolder && Mount && (Mount.Mount->Owner == EMountOwner::Engine
					|| Mount.Mount->Owner == EMountOwner::Extension);
				Row->Bind(FBrowserFolderTree::FolderName(Label),
					Shared ? "SharedFolder" : "Folder", RootFolder);
				return Row;
			}, .OnGetChildren = [Weak](const FFolder& Node, auto& Out) {
				if (auto V = Weak.lock()) V->Folders.GetChildren(Node, Out);
			},
			.IsSelectable = [](const FFolder& Node) { return !Node->Path.empty(); },
			.OnGetParent = [](const FFolder& Node) { return Node->Parent.lock(); }});
			Tree->SetOnExpansionChanged([Weak](const FFolder& Node, bool Open) {
				if (auto V = Weak.lock(); V && V->Folders.ExpansionChanged(Node, Open)) V->RequestUpdate();
			});
			Tree->SetOnItemsProjected([Weak] {
				if (auto V = Weak.lock()) V->RestoreFolderSelection();
			});
			Tree->SetControlSpaceSelectionEnabled(false);
			Tree->SetSelectionMode(EMonaSelectionMode::Single);
			Tree->SetOnSelectionChanged([Weak](FFolder Id, EMonaSelectInfo Info) {
				if (Info == EMonaSelectInfo::Direct) return;
				auto V = Weak.lock();
				if (V && V->Live() && Id) V->OpenFolder(Id);
			});
			TMonaItemsSource<FBrowserItem> Source(&Items.Rows(), [Weak](TConstArrayView<FBrowserItem> Rows, const FBrowserItem& Item) -> std::optional<int32> {
				const auto V = Weak.lock();
				if (!V || V->Lifetime.expired()) return {};
				return ContentBrowserQuery::FRowLess{V->Browser.Model.IsSortAscending()}.Find(Rows, Item);
			});
			List = MNew<MListView<FBrowserItem>>({.ItemHeight = 24, .ListItemsSource = std::move(Source), .OnGenerateRow =
				[Drag = StartDrag](FBrowserItem Id, const std::shared_ptr<MTableViewBase>&) {
					auto Row = MNew<MBrowserRow>({});
					Row->Record = Id;
					Row->BeginDrag = Drag;
					return Row;
				}, .SelectionMode = EMonaSelectionMode::Multi});
			List->SetControlSpaceSelectionEnabled(false);
			BindResults(*List);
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
					if (auto V = Weak.lock(); V && V->Live()) V->RequestUpdate();
				}));
			FolderSearch->GetInput()->SetName("Search folders");
			FolderSearch->GetInput()->SetToolTipText("Filter loaded folders by name");
			Sidebar->AddSlot({.Content = FolderSearch, .Layout = {.Padding = {6, 4, 6, 4}}});
			Sidebar->AddSlot({.Content = MNew<MTableView>({.Body = Tree}), .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Bottom = 4}}});
			auto Results = std::make_shared<MBrowserResults>();
			Results->AddSlot({.Content = Options});
			Results->AddSlot({.Content = Body, .Placement = FMonaBoxSize::Fill()});
			Panes = MNew<MSplitter>({.Orientation = EMonaOrientation::Horizontal, .Panes = {{Sidebar, Ratio, 112.f}, {Results, 1.f - Ratio, 216.f}},
				.OnResizeRequested = [Weak](size_t, float Left, size_t, float Right) {
					if (auto V = Weak.lock(); V && V->Live() && Left + Right > 0)
					{
						V->Browser.ManualTreeRatio = std::min(Left / (Left + Right), FPresentationSettings::MaximumTreeRatio);
						V->SavePreferences();
					}
				}});
			Panes->SetStyleName("TreeSplitter");
			Root->AddSlot({.Content = Panes, .Placement = FMonaBoxSize::Fill()});
			auto Footer = MNew<MEditorStrip>({.Role = "ToolBar"});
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
					V->LocateFolder = true;
					V->Root->RequestWidgetUpdate();
					V->Tree->RequestFocus();
				}
			}}}));
			auto Collapse = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(EEditorIcon::CollapseAll).Compact(true).Entry({"Collapse all folders", {[Weak] {
				if (auto V = Weak.lock(); V && V->Live())
				{
					V->LocateFolder = false;
					V->RevealPath.clear();
					V->Folders.ClearExpansion();
					V->Tree->ClearExpandedItems();
					V->Tree->RequestFocus();
				}
			}}}));
			Navigation->AddSlot({.Content = FavoriteButton, .Layout = {.Padding = {4, 4, 6, 4}}});
			Footer->AddSlot({.Content = Locate});
			Footer->AddSlot({.Content = Collapse});
			Footer->AddSlot({.Content = MNew<MSeparator>({}), .Layout = {.Padding = {.Left = 4}, .Vertical = EMonaAlign::Center}});
			Footer->AddSlot({.Content = Status, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {7, 1, 7, 1}}});
			Footer->AddSlot({.Content = Sort});
			auto ZoomButton = [&](const char* Label, EEditorIcon Icon, float Delta) {
				Footer->AddSlot({.Content = MNew<MEditorTool>(MEditorTool::FArguments{}.Icon(Icon).Compact(true).Entry({Label, {
					.Execute = [Weak, Delta] { if (auto V = Weak.lock()) V->Zoom(Delta); },
					.CanExecute = [Weak, Delta] { auto V = Weak.lock(); return V && V->CanZoom(Delta); },
					.IsVisible = [Weak] {
						auto V = Weak.lock();
						return V && V->Live() && V->Grid && !V->Grid->GetTileLayout().Compact
							&& V->Root->GetArrangedGeometry().GetLocalSize().x >= 480;
					}}}))});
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
			Footer->AddSlot({.Content = ZoomTrack, .Layout = {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
			ZoomButton("Larger thumbnails", EEditorIcon::ZoomIn, 1);
			Root->AddSlot({.Content = Footer});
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
			const bool Changed = ItemsRevision != Model.GetItemsRevision();
			if (Changed)
			{
				// A new projection invalidates positional gestures.
				PressedKey.reset();
				ItemsRevision = Model.GetItemsRevision();
			}
			const bool Rebind = RowPresentation != Browser.PresentationRevision;
			RowPresentation = Browser.PresentationRevision;
			if (Rebind) List->RebuildList();
			else if (Changed) List->RequestListRefresh();
			UpdateBody(Changed, Rebind);
			ZoomTrack->SetValue(Browser.IconSize);
			PresentThumbnails();
			const auto Count = Browser.SelectionState.Selected.size();
			std::string Message = std::format("{} {}", Items.size(), Items.size() == 1 ? "item" : "items");
			if (Count) Message += std::format("    ·    {} selected", Count);
			if (const auto Item = Cursor(); Count == 1 && Item && Browser.SelectionState.Selected.contains(Item->GetItemKey()))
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

		auto ActivateResult(const FMonaKeyEvent& Event) -> bool
		{
			if (!Live() || Event.Mods != EKeyModFlags::None || Event.GetAction() != EMonaAction::Accept
				|| !Results()->HasFocus()) return false;
			if (!Event.bRepeat && ItemsRevision == Browser.Model.GetItemsRevision())
				if (auto Item = Cursor()) Browser.Execute(EBrowserCommand::Open, Item.get());
			return true;
		}

		auto AfterLayout() -> void
		{
			if (!Live()) return;
			UpdateSplitter();
			const auto Previous = Results();
			UpdateBody(false, false);
			if (Previous != Results()) RestoreSelection();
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
			Box->AddSlot({.Content = MNew<MLabel>({.Text = Duplicate ? "Duplicate Asset To" : "Move Selection To", .Role = "Heading"}), .Layout = {.Padding = {12, 8, 12, 6}}});
			auto Header = MNew<MHorizontalBox>({});
			Picker->Up = MNew<MButton>({.Caption = "Up", .OnClick = [Weak] {
				if (auto P = Weak.lock()) P->Navigate(P->Parent);
			}});
			Header->AddSlot({.Content = Picker->Up});
			Header->AddSlot({.Content = Picker->Path, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {8, 0, 0, 0}, .Vertical = EMonaAlign::Center}});
			Box->AddSlot({.Content = Header, .Layout = {.Padding = {12, 0, 12, 6}}});
			Box->AddSlot({.Content = Picker->Body, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {12, 0, 12, 6}}});
			auto Buttons = MNew<MHorizontalBox>({});
			Picker->Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Owner = weak_from_this()] {
				if (auto V = Owner.lock()) V->Dismiss();
			}});
			Buttons->AddSlot({.Content = Picker->Cancel});
			Picker->Accept = MNew<MButton>({.Caption = Duplicate ? "Duplicate" : "Move", .OnClick = [Weak, Owner = weak_from_this()] {
				if (auto V = Owner.lock()) V->Defer([Weak, Owner] {
					auto P = Weak.lock();
					auto View = Owner.lock();
					if (!P || !View || P->Next || !View->Browser.CanWriteDirectory(P->Physical, P->Virtual)) return;
					View->Dismiss();
					P->Submit(P->Physical, P->Virtual);
				});
			}});
			Picker->Accept->SetStyleName("Primary");
			Buttons->AddSlot({.Content = Picker->Accept, .Layout = {.Padding = {8, 0, 0, 0}}});
			Box->AddSlot({.Content = Buttons, .Layout = {.Padding = {12, 0, 12, 8}, .Horizontal = EMonaAlign::End}});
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
			bool Dirty = true;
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
				P.Dirty = true;
				if (Resolved && Resolved.Mount->bContentWritable)
				{
					P.Physical = FContentBrowserModel::DirectoryKey(Resolved.NormalizedPhysicalPath);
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
			else if (!P.Dirty) return;

			P.Dirty = false;
			const auto* Snapshot = P.Virtual.empty() ? nullptr : Model.GetDirectorySnapshot(P.Physical);
			if (!P.Virtual.empty() && !Snapshot) return Model.RequestDirectoryChildrenSnapshot(P.Physical);
			auto Rows = MNew<MVerticalBox>({});
			bool Empty = true;
			auto Add = [&](std::string Label, std::string Path) {
				Empty = false;
				auto Button = MNew<MButton>({.Caption = std::move(Label), .OnClick = [Weak = std::weak_ptr(Picker), Path = std::move(Path)] {
					if (auto State = Weak.lock()) State->Navigate(Path);
				}});
				Button->SetStyleName("Tool");
				Rows->AddSlot({.Content = Button});
			};
			if (Snapshot)
			{
				for (const auto& Child : Snapshot->Children)
				{
					auto Label = Child.filename().generic_string();
					if (!Model.IsShowingHiddenFiles() && Label.starts_with('.')) continue;
					Add(std::move(Label), Child.generic_string());
				}
			}
			else for (const auto& Mount : Model.GetMounts())
				if (Mount.bContentWritable) Add(Mount.VirtualRoot, Mount.PhysicalRoot);
			if (Empty) Rows->AddSlot({.Content = MNew<MLabel>({
				.Text = Snapshot ? "No subfolders" : "No writable content roots"})});
			auto Scroll = MNew<MScrollBox>({});
			Scroll->AddSlot({.Content = Rows});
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

		auto Results() const -> std::shared_ptr<MListView<FBrowserItem>> { return Grid ? Grid : List; }

		auto ShowInfo() -> void
		{
			auto Rows = MNew<MScrollBox>({});
			Rows->AddSlot({.Content = MNew<MLabel>({.Text = "Selection Details"})});
			for (const auto& Row : Browser.SelectionDetails())
				Rows->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Row.Label + "    " + Row.Value})});
			auto Cancel = MNew<MButton>({.Caption = "Close", .OnClick = [Weak = weak_from_this()] {
				if (auto V = Weak.lock()) V->Modal->Close();
			}});
			auto Box = MNew<MVerticalBox>({});
			Box->AddSlot({.Content = Rows, .Placement = FMonaBoxSize::Fill()});
			Box->AddSlot({.Content = Cancel});
			auto Size = MNew<MSizeBox>({.Width = {.Override = 340}, .Height = {.Override = 320}, .Content = Box});
			Modal->Open(Size, Cancel, Root, Results());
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

		auto GetItemContextMenu(FBrowserItem Id, std::string Path, EBrowserMenu Menu, std::optional<FVector2f> Point = {})
			-> std::shared_ptr<MWidget>
		{
			if (ItemsRevision != Browser.Model.GetItemsRevision()) return {};
			auto* Item = Id.get();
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

		template<typename ViewType>
		static auto Hit(const ViewType& View, FVector2f Point) -> typename ViewType::FItem
		{
			for (size_t I = 0; I < View.GetNumRealizedRows(); ++I)
			{
				const auto Row = View.GetRealizedRowAt(I);
				if (Row->GetArrangedGeometry().Clip.Contains(Point)) return View.ItemFromWidget(*Row);
			}
			return {};
		}

		auto ResetDrag() -> void
		{
			Operation.reset();
			Drag.reset();
			DragRevision = 0;
		}

		auto DragCurrent() const -> bool
		{
			if (!Live() || !Drag || !Browser.GetDataSubsystem() || DragRevision != Browser.Model.GetItemsRevision()) return false;
			return std::ranges::all_of(Drag->Items, [&](const auto& Item) {
				return Browser.Model.FindVisible(Item.GetItemKey()) && std::ranges::all_of(Item.InternalItems,
					[](const auto& Part) { return Part.GetOwnerDataSource() != nullptr; });
			});
		}

		auto BeginDrag(FBrowserItem Id) -> std::shared_ptr<FMonaDragDropOperation>
		{
			const auto* Item = Id.get();
			if (!Item || Item->IsRedirector() || ItemsRevision != Browser.Model.GetItemsRevision()
				|| !Browser.SelectionState.Selected.contains(Item->GetItemKey())) return {};
			DragRevision = ItemsRevision;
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
				if (!Id || Id->Favorite || Id == Folders.FavoritesGroup) return false;
				Physical = Id->Path;
			}
			else if (Results()->GetArrangedGeometry().Clip.Contains(Point))
			{
				const auto Target = Grid ? Grid->Hit(Point) : Hit(*List, Point);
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

		auto OpenContext(const FMonaPointerEvent& Event) -> bool
		{
			const bool Keyboard = Event.Source == EMonaInputSource::Keyboard;
			const auto Point = Event.Position;
			if (Keyboard ? Tree->HasFocusWithin() : Tree->GetArrangedGeometry().Clip.Contains(Point))
			{
				const auto Id = Keyboard ? Tree->GetSelectorItem() : Hit(*Tree, Point);
				if (Id == Folders.FavoritesGroup) return true;
				std::string Path = Browser.Model.GetCurrentPhysicalPath();
				if (const auto* Favorite = FavoritePath(Id))
				{
					const auto Resolved = FMountPaths::ResolveAssetPath(*Favorite);
					if (!Resolved) return true;
					Path = Resolved->PhysicalPath.generic_string();
				}
				else if (Id) Path = Id->Path;
				Root->PushMenu(GetItemContextMenu({}, Path, EBrowserMenu::Context, Point), Point);
			}
			else if (Keyboard ? Results()->HasFocusWithin() : Body->GetArrangedGeometry().Clip.Contains(Point))
			{
				auto Id = Keyboard ? Cursor() : (Grid ? Grid->Hit(Point) : Hit(*List, Point));
				const auto* Item = Id.get();
				const bool Create = Event.Has(EKeyModFlags::Control);
				if (!Create && (!Item || !Browser.SelectionState.Selected.contains(Item->GetItemKey())))
				{
					if (Item) Results()->SetSelection(Id, EMonaSelectInfo::MouseClick);
					else Browser.ClearSelection();
				}
				Root->PushMenu(GetItemContextMenu(Create ? FBrowserItem{} : Id, {}, Create ? EBrowserMenu::Create : EBrowserMenu::Context, Point), Point);
			}
			else return false;
			return true;
		}

		auto FindFolder(uint32 Codepoint) -> bool
		{
			if (!Codepoint) return false;
			auto Match = TypeAhead.Match(*Tree, Codepoint, [this](FFolder Id) {
				if (const auto* Favorite = FavoritePath(Id)) return FBrowserFolderTree::FolderName(*Favorite);
				const auto& Path = Id->Path;
				auto Virtual = Id->Root ? Browser.PhysicalToVirtualDirectory(Path) : std::string{};
				return FBrowserFolderTree::FolderName(Virtual.empty() ? Path : Virtual);
			});
			if (Match)
			{
				Tree->SetSelection(Match);
				Tree->RequestScrollIntoView(Match);
				OpenFolder(Match);
			}
			return true;
		}

		auto OnKey(const FMonaKeyEvent& Event, bool Released) -> bool
		{
			if (Tree->HasFocusWithin() && FindFolder(TypeAhead.Read(Event, Released))) return true;
			if (Released || Search->HasFocusWithin() || FolderSearch->HasFocusWithin()) return false;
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
			if (Event.bRepeat || Pending || ItemsRevision != Browser.Model.GetItemsRevision()) return true;
			std::string Path;
			if (Tree->HasFocusWithin())
			{
				if (*Command == Copy || *Command == Duplicate) return true;
				if (*Command == Rename || *Command == Delete)
				{
					auto Id = Tree->GetSelectorItem();
					if (!Id || Id->Favorite || Id == Folders.FavoritesGroup) return true;
					Path = Id->Path;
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
				Box->AddSlot({.Content = MNew<MLabel>({.Text = Browser.PendingFolder ? "New Folder" : "Rename"})});
				Name = MNew<MBrowserName>({Browser.RenameBuffer.data()});
				Name->Submit = [Weak = weak_from_this()] {
					if (auto V = Weak.lock()) V->Defer([Self = V.get()] { Self->SubmitName(); });
				};
				Box->AddSlot({.Content = Name});
				Issue = MNew<MEllipsisLabel>({.Text = ""});
				Box->AddSlot({.Content = Issue});
				Box->AddSlot({.Content = MNew<MButton>({.Caption = "Confirm", .OnClick = Name->Submit})});
				Box->AddSlot({.Content = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak = weak_from_this()] {
					if (auto V = Weak.lock()) V->Modal->Close();
				}})});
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

		auto UpdateBody(bool Changed, bool Rebind) -> void
		{
			const bool Tiles = Browser.ViewMode == EContentBrowserViewMode::Grid;
			if (Tiles) Sort->SetCollapsed(true);
			else UpdateColumns();
			const auto Geometry = Body->GetArrangedGeometry();
			const auto Layout = Grid && !Geometry.IsArranged() ? Grid->GetTileLayout() : TileLayout(Geometry);
			const bool Replace = Tiles ? !Grid || Grid->GetTileLayout() != Layout : !Details->GetParent();
			const bool Reflow = Tiles && (Replace || Changed);
			FBrowserItem Target = Replace || Changed ? Cursor() : FBrowserItem{};
			FBrowserItem Anchor;
			if (Reflow && Grid)
			{
				// Restore the first visible item by key. Only follow a cursor that was on screen.
				Anchor = Browser.Model.FindVisible(Grid->FirstVisibleKey());
				Target = Grid->IsCursorVisible() ? Cursor() : FBrowserItem{};
			}
			if (Replace)
			{
				const bool Focused = Body->HasFocusWithin();
				if (Tiles)
				{
					if (Grid) Grid->ReleaseImages();
					Grid = MNew<MBrowserGrid>({.Layout = Layout, .ListItemsSource = List->GetItemsSource(),
						.OnZoom = [Weak = weak_from_this()](float Delta) {
							if (auto V = Weak.lock()) V->Zoom(Delta);
						}});
					Grid->OnThumbnailWindowChanged = [Weak = weak_from_this()](TConstArrayView<FBrowserItem> Window, size_t First, size_t Count) {
						if (auto V = Weak.lock(); V && V->Live() && V->Grid)
						{
							V->Browser.ThumbnailReferences->UpdateWindow(Window, First, Count);
							V->PresentThumbnails();
						}
					};
					BindResults(*Grid);
					Grid->BeginDrag = StartDrag;
					Body->SetContent(MNew<MTableView>({.Body = Grid, .Visibility = EMonaTableScrollBar::Always}));
				}
				else
				{
					ReleaseGrid();
					Body->SetContent(Details);
				}
				if (Focused) (Grid ? std::static_pointer_cast<MListView<FBrowserItem>>(Grid) : List)->RequestFocus();
			}
			else if (Grid)
			{
				if (Rebind) Grid->RebuildList();
				else if (Changed) Grid->RequestListRefresh();
			}
			if (Anchor) PendingAnchor = Anchor;
			if (!Items.empty() && !Browser.Model.IsLoading() && Geometry.IsArranged())
			{
				if (auto Item = Browser.TakeRevealItem()) Target = std::move(Item);
				else if (Browser.bResetContentScroll) Target = Items.Rows().front();
				Browser.bResetContentScroll = false;
			}
			if (Target) PendingReveal = Target;
			if (!Results()->IsPendingRefresh()) RestoreResults();
		}

		auto RestoreResults() -> void
		{
			auto View = Results();
			if (auto Anchor = std::exchange(PendingAnchor, {})) View->RestoreScrollAnchor({Anchor});
			if (auto Item = std::exchange(PendingReveal, {})) View->RequestScrollIntoView(Item);
			RestoreSelection();
		}

		auto Live() const -> bool { return !Lifetime.expired() && Root->IsMounted(); }
		auto OnItemDoubleClicked(FBrowserItem Id) -> void
		{
			const auto* Item = Id.get();
			if (!Item || ItemsRevision != Browser.Model.GetItemsRevision()
				|| PressedKey != Item->GetItemKey() || Browser.SelectionState.Selected.size() != 1
				|| !Browser.SelectionState.Selected.contains(*PressedKey)) return;
			PressedKey.reset();
			Browser.Execute(EBrowserCommand::Open, Item);
		}

		auto BindResults(MListView<FBrowserItem>& View) -> void
		{
			const auto Weak = weak_from_this();
			View.SetOnItemsProjected([Weak, &View] {
				if (auto V = Weak.lock(); V && V->Live() && V->Results().get() == &View) V->RestoreResults();
			});
			View.SetOnSelectionChanged([Weak, &View](FBrowserItem, EMonaSelectInfo Info) {
				if (Info == EMonaSelectInfo::Direct) return;
				auto V = Weak.lock();
				if (!V || !V->Live() || V->Results().get() != &View || V->ItemsRevision != V->Browser.Model.GetItemsRevision()) return;
				FContentBrowserItemKeySet Keys;
				for (const auto& Item : View.GetSelectedItems()) Keys.insert(Item->GetItemKey());
				V->Browser.SetSelection(std::move(Keys));
			});
			View.SetOnItemClicked([Weak](const FBrowserItem& Item) {
				if (auto V = Weak.lock(); V && V->Live()) V->PressedKey = Item->GetItemKey();
			});
			View.SetOnMouseButtonDoubleClick([Weak](FBrowserItem Id) {
				if (auto V = Weak.lock(); V && V->Live()) V->OnItemDoubleClicked(Id);
			});
		}

		auto RestoreSelection() -> void
		{
			auto View = Results();
			std::vector<FBrowserItem> Visible;
			bool Changed = false;
			for (const auto& Key : Browser.SelectionState.Selected)
			{
				const auto Id = Browser.Model.FindVisible(Key);
				if (!Id) continue;
				Visible.push_back(Id);
				Changed |= !View->IsItemSelected(Id);
			}
			if (Changed || Visible.size() != size_t(View->GetNumItemsSelected())) View->SetSelection(Visible);
		}

		auto Cursor() const -> FBrowserItem
		{
			return Results()->GetSelectorItem();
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
					Button->SetStyleName("Tool");
					auto Group = MNew<MHorizontalBox>({});
					Group->AddSlot({.Content = Button});
					Group->AddSlot({.Content = MNew<MEditorIcon>({.Icon = EEditorIcon::Expand}), .Layout = {.Vertical = EMonaAlign::Center}});
					Parents->AddCommand(Group);
				}
				auto Menu = MNew<SMenuAnchor>({.Caption = "…", .Entries = std::move(Destinations)});
				Menu->SetToolTipText("Parent folders");
				Parents->SetOverflow(Menu);
				Line->AddSlot({.Content = Parents, .Placement = {.Rule = EMonaSizeRule::StretchContent, .Grow = 0, .Limits = {.Min = 32}}});
			}
			auto Current = MNew<MEllipsisLabel>({.Text = CurrentPath.filename().generic_string(), .Role = "Heading"});
			Current->SetToolTipText(Directory);
			Line->AddSlot({.Content = Current, .Placement = {.Rule = EMonaSizeRule::StretchContent, .Grow = 0, .Shrink = .1f, .Limits = {.Min = 48}},
				.Layout = {.Padding = {4, 0, 0, 0}, .Vertical = EMonaAlign::Center}});
			Crumbs->SetContent(Line);
		}

		FBrowserFolderTree Folders;

		static auto FavoritePath(const FFolder& Node) -> const std::string*
		{
			return Node && Node->Favorite ? &Node->Path : nullptr;
		}

		auto OpenFolder(const FFolder& Node) -> void
		{
			if (!Node || Node == Folders.FavoritesGroup) return;
			if (!Browser.NavigateToPhysical(Node->Path))
			{
				Root->RequestWidgetUpdate();
				Notice = "Folder is no longer available";
				LocateFolder = true;
			}
		}

		auto RefreshFolders() -> void
		{
			auto& Model = Browser.Model;
			const auto& Current = Model.GetCurrentVirtualPath();
			if (Current != Directory)
			{
				Directory = Current;
				Notice.clear();
				BuildPath();
				LocateFolder = true;
			}
			const bool Locate = std::exchange(LocateFolder, false);
			if (Locate)
			{
				CurrentFolder = FContentBrowserModel::DirectoryKey(Model.GetCurrentPhysicalPath().empty()
					? Current : Model.GetCurrentPhysicalPath());
				RevealPath = CurrentFolder;
			}
			const bool FavoritesChanged = Folders.SetFavorites(Browser.PresentationSettings.FavoriteFolders);
			const auto Change = Folders.Refresh(Model, FolderSearch->GetInput()->GetCurrentText(), FavoritesChanged, RevealPath, Locate);
			if (Change == FBrowserFolderTree::EChange::None && !Locate) return;
			if (Change == FBrowserFolderTree::EChange::Restore)
			{
				const auto Open = Folders.OpenItems();
				Tree->SetExpandedItems(Open);
			}
			else if (Change == FBrowserFolderTree::EChange::Refresh) Tree->RequestTreeRefresh();
			if (!Folders.IsFiltered())
			{
				if (FavoritesChanged && !Browser.PresentationSettings.FavoriteFolders.empty()) ScrollFavorites = true;
				if (!RevealPath.empty())
					if (auto Selected = Folders.Find(RevealPath))
					{
						Tree->RequestRevealItem(Selected);
						RevealPath.clear();
					}
			}
			if (!Tree->IsTreeRefreshPending()) RestoreFolderSelection();
		}

		auto RestoreFolderSelection() -> void
		{
			if (auto Selected = Folders.Find(CurrentFolder); Selected && Tree->IndexOfItem(Selected))
				Tree->SetSelection(Selected);
			if (std::exchange(ScrollFavorites, false)) Tree->RequestScrollIntoView(Folders.FavoritesGroup);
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
		std::optional<FContentBrowserItemKey> PressedKey;
		std::function<std::shared_ptr<FMonaDragDropOperation>(FBrowserItem)> StartDrag;
		uint64 DragRevision = 0;
		std::shared_ptr<FDragSnapshot> Drag;
		std::weak_ptr<FMonaDragDropOperation> Operation;
		uint64 ItemsRevision = 0;
		FBrowserItem PendingAnchor, PendingReveal;
		uint64 RowPresentation = 0;
		std::shared_ptr<MSearchBox> Search, FolderSearch;
		std::shared_ptr<MTreeView<FFolder>> Tree;
		FMonaTypeAhead TypeAhead;
		std::shared_ptr<MListView<FBrowserItem>> List;
		std::shared_ptr<MEllipsisLabel> Status = MNew<MEllipsisLabel>({.Text = "", .Role = "Status"});
		std::string Directory, Notice;
		std::string CurrentFolder, RevealPath;
		bool LocateFolder = true;
		bool ScrollFavorites = false;
		FContentBrowserItemRange Items;
		std::weak_ptr<MWidget> OpenMenu;
	};

	auto MBrowserRoot::OnRootChanged() -> void
	{
		if (IsMounted()) RequestWidgetUpdate();
		else if (auto V = View.lock()) V->Suspend();
	}

	auto MBrowserRoot::OnPreviewKeyDown(const FMonaGeometry&, const FMonaKeyEvent& Event) -> FMonaReply
	{
		auto V = View.lock();
		return V && V->ActivateResult(Event) ? FMonaReply::Handled() : FMonaReply::Unhandled();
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

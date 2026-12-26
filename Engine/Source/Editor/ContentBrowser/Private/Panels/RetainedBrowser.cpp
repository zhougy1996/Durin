#include "Panels/ContentBrowserPanel.h"
#include "Panels/RetainedBrowserGrid.h"
#include "Panels/ContentBrowserDrag.h"
#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Panels/ContentBrowserPanelView.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MTreeExpander.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		using FId = FMonaListItemId;
		using FIntent = MListView::ESelectionIntent;
		using FResult = MListView::EPressResult;

		class MBrowserRoot final : public MVerticalBox
		{
		public:
			std::function<bool(const FMonaInput&)> Handle;
			std::function<bool(const FMonaDragDropEvent&, bool)> Receive;
			auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override { return Receive(Event, false); }
			auto OnDrop(const FMonaDragDropEvent& Event) -> bool override { return Receive(Event, true); }
			auto OnInput(const FMonaInput& Event) -> FMonaReply override { return {Handle(Event)}; }
		};

		class MBrowserName final : public MTextEntry
		{
		public:
			explicit MBrowserName(std::string Initial) : MTextEntry(Initial, {}), Value(std::move(Initial)) {}
			std::string Value;
			std::function<void()> Submit;
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.IsCancel()) return {};
				if (Event.Type == EMonaInput::FocusReceived) BeginText(Value, true);
				if (Event.IsSubmit())
				{
					Submit();
					return {true};
				}
				return MTextEntry::OnInput(Event);
			}
			auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override
			{
				Value = Text;
				SetText(Text);
				return true;
			}
		};

		class MBrowserRow final : public MTableRow
		{
		public:
			std::function<std::shared_ptr<FMonaDragDropOperation>(FId)> BeginDrag;
			auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
			{
				return BeginDrag ? BeginDrag(GetItemId().value_or(FId{})) : nullptr;
			}
			std::shared_ptr<MEllipsisLabel> Name = std::make_shared<MEllipsisLabel>("");
			std::shared_ptr<MEllipsisLabel> Type;
			std::shared_ptr<MEllipsisLabel> Size;

			auto Build(bool Folder) -> void
			{
				auto Line = std::make_shared<MHorizontalBox>();
				if (Folder) Line->AddChild(std::make_shared<MTreeExpander>());
				Line->AddChild(Name, FMonaBoxSize::Fill(3), {.Vertical = EMonaAlign::Center});
				if (!Folder)
				{
					Type = std::make_shared<MEllipsisLabel>("");
					Size = std::make_shared<MEllipsisLabel>("");
					Line->AddChild(Type, FMonaBoxSize::Fill(2), {.Vertical = EMonaAlign::Center});
					Line->AddChild(Size, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
				}
				SetContent(Line, {.Padding = {4, 0, 4, 0}});
			}
		};
	}

	class FRetainedBrowser final : public IRetainedBrowser, public std::enable_shared_from_this<FRetainedBrowser>
	{
	public:
		explicit FRetainedBrowser(FContentBrowserPanel& Owner) : Browser(Owner), Lifetime(Owner.ExtensionLifetime) {}
		auto CanYield() const -> bool override { return !HasActiveDrag() && !Pending && Modal->IsCollapsed(); }
		auto HasActiveDrag() const -> bool override { return Drag && !Operation.expired(); }
		auto Content() const -> std::shared_ptr<MWidget> override { return Surface; }

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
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
				return V && V->Live() ? V->BeginDrag(Id) : nullptr;
			};
			auto Bar = std::make_shared<MHorizontalBox>();
			Back = MButton::Create("Back", [Weak] { if (auto V = Weak.lock(); V && V->Live()) V->Browser.NavigateHistory(-1); });
			Forward = MButton::Create("Next", [Weak] { if (auto V = Weak.lock(); V && V->Live()) V->Browser.NavigateHistory(1); });
			Bar->AddChild(Back);
			Bar->AddChild(Forward);
			Bar->AddChild(Crumbs, FMonaBoxSize::Fill());
			Bar->AddChild(MButton::Create("Grid / Details", [Weak] {
				if (auto V = Weak.lock(); V && V->Live())
				{
					auto& Mode = V->Browser.ViewMode;
					Mode = Mode == EContentBrowserViewMode::Grid ? EContentBrowserViewMode::Details : EContentBrowserViewMode::Grid;
				}
			}));
			Smaller = MButton::Create("-", [Weak] { if (auto V = Weak.lock()) V->Zoom(-1); });
			Larger = MButton::Create("+", [Weak] { if (auto V = Weak.lock()) V->Zoom(1); });
			Bar->AddChild(Smaller);
			Bar->AddChild(Larger);
			Root->AddChild(Bar);
			ResetSearch();
			auto Options = std::make_shared<MHorizontalBox>();
			Options->AddChild(std::make_shared<MLabel>("Search"), {}, {.Vertical = EMonaAlign::Center});
			Options->AddChild(SearchSlot, FMonaBoxSize::Fill(2));
			Filter = MComboBox::Create("Filter", {"All", "Assets", "Files", "Levels", "Meshes", "Materials", "Textures", "Other", "Redirectors"},
				[Weak](size_t Index) {
					if (auto V = Weak.lock(); V && V->Live()) V->Browser.SetFilter(static_cast<EContentBrowserTypeFilter>(Index));
				});
			Options->AddChild(Filter, FMonaBoxSize::Fill());
			Open = MButton::Create("Open", [Weak] {
				if (auto V = Weak.lock(); V && V->Live()) V->Browser.Execute(EBrowserCommand::Open);
			});
			Options->AddChild(Open);
			Options->AddChild(MButton::Create("Actions", [Weak] {
				if (auto V = Weak.lock(); V && V->Live()) V->ShowMenu(V->Cursor);
			}));
			Options->AddChild(MButton::Create("Info", [Weak] {
				if (auto V = Weak.lock(); V && V->Live()) V->ShowInfo();
			}));
			Root->AddChild(Options);

			auto Generate = [Weak](bool Folder) {
				return [Weak, Folder](FId Id, std::shared_ptr<MWidget> Recycled) -> std::shared_ptr<MWidget> {
					auto V = Weak.lock();
					if (!V || V->Lifetime.expired() || !Id.Value) return {};
					auto Row = std::static_pointer_cast<MBrowserRow>(Recycled);
					if (!Row)
					{
						Row = std::make_shared<MBrowserRow>();
						Row->Build(Folder);
						if (!Folder) Row->BeginDrag = V->StartDrag;
					}
					const auto Index = Id.Value - 1;
					if (Folder)
					{
						if (Index >= V->Paths.size()) return {};
						const auto& Path = V->Paths[Index];
						auto Label = V->Browser.PhysicalToVirtualDirectory(Path);
						if (Label.empty()) Label = Path;
						while (Label.size() > 1 && Label.back() == '/') Label.pop_back();
						Row->Name->SetText(std::filesystem::path(Label).filename().generic_string());
					}
					else
					{
						if (Index >= V->Items.size()) return {};
						const auto& Item = V->Items[Index];
						Row->Name->SetText(Item.GetItemName());
						Row->Type->SetText(ContentBrowserQuery::TypeLabel(Item));
						Row->Size->SetText(Item.IsFolder() ? "" : std::to_string(ItemAttributes::Unsigned(Item, ContentBrowserItemAttributes::ItemDiskSize)));
					}
					return Row;
				};
			};
			Tree = std::make_shared<MTreeView>(24.f, nullptr, Generate(true));
			Tree->SetOnExpansionChanged([Weak](FId, bool) {
				if (auto V = Weak.lock()) V->FoldersDirty = true;
			});
			Tree->SetControlSpaceSelectionEnabled(false);
			Tree->SetSelectionMode(EMonaSelectionMode::Single);
			Tree->SetOnSelectionChanged([Weak](const FMonaListSelectionModel& Selection, EMonaSelectInfo Info) {
				if (Info == EMonaSelectInfo::Direct || Info == EMonaSelectInfo::Refresh) return;
				auto V = Weak.lock();
				const auto Id = Selection.GetSelectorItem();
				if (V && V->Live() && Id && Id->Value && Id->Value <= V->Paths.size()
					&& !V->Browser.NavigateToPhysical(V->Paths[Id->Value - 1]))
				{
					V->Notice = "Folder is no longer available";
					V->RevealFolder = V->FoldersDirty = true;
				}
			});
			List = std::make_shared<MListView>(24.f, FMonaListItemsSource::Create({}), Generate(false));
			List->SetControlSpaceSelectionEnabled(false);
			List->SetSelectionMode(EMonaSelectionMode::Multi);
			IntentHandler = [Weak](FIntent Intent, FId Id, EKeyModFlags Mods) {
				auto V = Weak.lock();
				return V && V->Live() ? V->Select(Intent, Id, Mods) : FResult::Reject;
			};
			List->SetOnSelectionIntent(IntentHandler);
			DoubleClickHandler = [Weak](FId Id) {
				if (auto V = Weak.lock(); V && V->Live()) V->OnItemDoubleClicked(Id);
			};
			List->SetOnMouseButtonDoubleClick(DoubleClickHandler);
			Details = std::make_shared<MVerticalBox>();
			auto Header = std::make_shared<MHorizontalBox>();
			auto Column = [&](const char* Title, EContentBrowserSortColumn Key, float Weight) {
				Header->AddChild(MButton::Create(Title, [Weak, Key] {
					if (auto V = Weak.lock(); V && V->Live())
					{
						const auto& Model = V->Browser.Model;
						V->Browser.SetSort(Key, Model.GetSortColumn() != Key || !Model.IsSortAscending());
					}
				}), FMonaBoxSize::Fill(Weight));
			};
			Column("Name", EContentBrowserSortColumn::Name, 3);
			Column("Type", EContentBrowserSortColumn::Type, 2);
			Column("Bytes", EContentBrowserSortColumn::Size, 1);
			Details->AddChild(Header);
			Details->AddChild(MTableView::Create(List), FMonaBoxSize::Fill());
			const float Ratio = Browser.DirectoryTreeWidth;
			Panes = MSplitter::Create(EMonaOrientation::Horizontal,
				{{MTableView::Create(Tree), Ratio, 96.f}, {Body, 1.f - Ratio, 160.f}},
				[Weak](size_t, float Left, size_t, float Right) {
					if (auto V = Weak.lock(); V && V->Live() && Left + Right > 0)
						V->Browser.DirectoryTreeWidth = std::clamp(Left / (Left + Right),
							FPresentationSettings::MinimumTreeRatio, FPresentationSettings::MaximumTreeRatio);
				});
			Root->AddChild(Panes, FMonaBoxSize::Fill());
			Root->AddChild(Status);
		}

		auto Update(bool FocusSearch) -> void override
		{
			if (!Live())
			{
				ResetDrag();
				Dismiss();
				if (Lifetime.expired() || Items.begin() != Browser.Model.GetItems().begin())
					ReleaseGrid();
				else if (Grid && !Suspended)
				{
					Grid->ReleaseImages();
					Browser.ThumbnailReferences->CancelPendingRequests();
				}
				Suspended = true;
				return;
			}
			Suspended = false;
			// Retained commands consult the live host policy independently of the last ImGui frame.
			Browser.bAllowAssetMutation = true;
			if (!HasActiveDrag()) ResetDrag();
			Browser.Tick();
			if (!Live()) return;
			if (auto Run = std::exchange(Pending, {})) Run();
			if (!Live()) return;
			UpdateName();
			if (!Live()) return;
			auto& Model = Browser.Model;
			if (Model.GetSearch() != LastQuery || Browser.PendingReveal.IsValid())
			{
				if (Search->IsEditingText() && Search->GetDraft() != Model.GetSearch()) ResetSearch();
				else Search->SetText(Model.GetSearch());
			}
			else if (Search->IsEditingText() && Search->GetDraft() != Model.GetSearch()) Browser.SetSearch(Search->GetDraft());
			else if (!Search->IsEditingText() && Search->GetText() != LastQuery) Browser.SetSearch(Search->GetText());
			if (std::exchange(Browser.bFocusSearch, false) || FocusSearch) Search->RequestFocus();
			LastQuery = Model.GetSearch();
			Filter->SetSelection(static_cast<size_t>(Model.GetTypeFilter()));
			Back->SetEnabled(Model.GetHistoryIndex() > 0);
			Forward->SetEnabled(Model.GetHistoryIndex() >= 0 && size_t(Model.GetHistoryIndex() + 1) < Model.GetHistory().size());
			RefreshFolders();
			const bool Changed = Items.begin() != Model.GetItems().begin();
			if (Changed)
			{
				// A new publication may reuse every visible ID for a different item.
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
			if (DetailsDirty && Browser.ViewMode == EContentBrowserViewMode::Details)
			{
				std::vector<FId> Order(Items.size());
				for (size_t I = 0; I < Order.size(); ++I) Order[I] = {I + 1};
				List->RefreshItems(FMonaListItemsSource::Create(Order));
				List->RebuildList();
				DetailsDirty = false;
			}
			ProjectSelection();
			UpdateBody(Changed);
			std::string Message = std::format("{} items    {} selected", Items.size(), Browser.SelectionState.Selected.size());
			if (Model.IsLoading()) Message = "Loading content...";
			else if (!Model.GetEnumerationDiagnostics().empty()) Message = Model.GetEnumerationDiagnostics().front().Message;
			else if (Model.GetCurrentVirtualPath().empty()) Message = "Choose an available folder";
			else if (Items.empty()) Message = LastQuery.empty() ? "This folder is empty" : "No matching items";
			if (!Browser.ErrorMessage.empty()) Notice = std::exchange(Browser.ErrorMessage, {});
			else if (!Browser.WarningMessage.empty()) Notice = std::exchange(Browser.WarningMessage, {});
			if (!Notice.empty()) Message = Notice;
			Status->SetText(std::move(Message));
			Browser.SaveViewSettings();
			// A rejected preference write restores the previous controller value.
			const auto Ratio = Browser.DirectoryTreeWidth;
			if (Panes->GetShare(0) != Ratio || Panes->GetShare(1) != 1.f - Ratio)
			{
				Panes->SetShare(0, Ratio);
				Panes->SetShare(1, 1.f - Ratio);
			}
		}

		~FRetainedBrowser() override { Dismiss(); ReleaseGrid(); }

	private:
		auto Dismiss() -> void
		{
			Pending = {};
			Submitted = false;
			if (Name && !Lifetime.expired()) Browser.CancelRename();
			Name.reset();
			Issue.reset();
			if (!Modal->IsCollapsed()) Modal->Close();
		}

		auto Results() const -> std::shared_ptr<MListView> { return Grid ? Grid : List; }

		auto ShowCard(const std::shared_ptr<MScrollBox>& Rows, std::shared_ptr<MWidget> Focus,
			std::optional<FVector2f> Point = {}, bool Folder = false) -> void
		{
			auto Cancel = MButton::Create("Close", [Weak = weak_from_this()] {
				if (auto V = Weak.lock()) V->Modal->Close();
			});
			auto Box = std::make_shared<MVerticalBox>();
			Box->AddChild(Rows, FMonaBoxSize::Fill());
			Box->AddChild(Cancel);
			auto Size = std::make_shared<MSizeBox>();
			Size->SetConstraints({.Override = 340.f}, {.Override = 320.f});
			Size->SetContent(Box);
			// Keep drawer focus until MainFrame has processed this input batch.
			Pending = [this, Size, Initial = Focus ? Focus : Cancel, Folder, Point] {
				Modal->Open(Size, Initial, Root, Folder ? Tree : Results(), Point);
			};
		}

		auto ShowInfo() -> void
		{
			auto Rows = std::make_shared<MScrollBox>();
			Rows->AddChild(std::make_shared<MLabel>("Selection Details"));
			for (const auto& Row : Browser.SelectionDetails())
				Rows->AddChild(std::make_shared<MEllipsisLabel>(Row.Label + "    " + Row.Value));
			ShowCard(Rows, {});
		}

		auto Primary(FId Id) const -> const FContentBrowserItem*
		{
			return Id.Value && Id.Value <= Items.size() ? &Items[Id.Value - 1] : nullptr;
		}

		auto ShowMenu(FId Id, std::string Path = {}, std::optional<FVector2f> Point = {}) -> void
		{
			if (Items.begin() != Browser.Model.GetItems().begin()) return;
			auto Rows = std::make_shared<MScrollBox>();
			std::shared_ptr<MButton> First;
			for (auto& Action : Browser.BuildMenu(Primary(Id), Path))
			{
				auto Label = Action.Group.empty() ? Action.Label : Action.Group + " / " + Action.Label;
				if (!Action.Shortcut.empty()) Label += "    " + Action.Shortcut;
				auto Button = MButton::Create(Label, [Weak = weak_from_this(), Run = std::move(Action.Run)] {
					if (auto V = Weak.lock(); V && V->Live())
					{
						V->Pending = Run;
						V->Modal->Close();
					}
				});
				Button->SetEnabled(Action.Enabled);
				if (!First && Action.Enabled) First = Button;
				Rows->AddChild(Button);
			}
			ShowCard(Rows, First, Point, !Path.empty());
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
			if (Drag->Items.size() != Browser.SelectionState.Selected.size() || !DragCurrent()) return {};
			auto Op = Drag->MakeAssetOperation([Weak = weak_from_this(), Source = std::weak_ptr(Drag)] {
				auto V = Weak.lock();
				return V && !Source.expired() && V->Drag == Source.lock() && V->DragCurrent();
			});
			if (!Op) Op = std::make_shared<FMonaDecoratedDragDropOp>(std::format("{} content items", Drag->Items.size()));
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
				const auto* Target = Primary(Grid ? Grid->Hit(Point) : Hit(*List, Point));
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
				Pending = [this, Source = Drag, Physical, Destination, Current = Browser.ActionGuard()] {
					if (Current() && Browser.CanWriteDirectory(Physical, Destination))
						Browser.MoveItems(Source->Items, Destination);
				};
			}
			return true;
		}

		auto Input(const FMonaInput& Event) -> bool
		{
			if (Event.Type == EMonaInput::ContextMenu)
			{
				const auto Point = Event.Position;
				if (Tree->GetArrangedGeometry().Clip.Contains(Point))
				{
					const auto Id = Hit(*Tree, Point);
					if (Id.Value && Id.Value <= Paths.size()) ShowMenu({}, Paths[Id.Value - 1], Point);
					else ShowMenu({}, Browser.Model.GetCurrentPhysicalPath(), Point);
				}
				else if (Body->GetArrangedGeometry().Clip.Contains(Point))
				{
					auto Id = Grid ? Grid->Hit(Point) : Hit(*List, Point);
					const auto* Item = Primary(Id);
					if (!Item || !Browser.SelectionState.Selected.contains(Item->GetItemKey()))
						Select(Item ? FIntent::Press : FIntent::Clear, Id, EKeyModFlags::None);
					ShowMenu(Id, {}, Point);
				}
				else return false;
				return true;
			}
			if (Event.Type != EMonaInput::KeyDown || Search->HasFocusWithin()) return false;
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
			Pending = [this, Current = Browser.ActionGuard(), Key = *Command, Path] {
				if (!Current()) return;
				if (Path.empty()) Browser.Execute(Key);
				else if (Browser.CanManageFolder(Path, Browser.PhysicalToVirtualDirectory(Path)))
					Browser.FocusFolderInParent(Path, Key == EBrowserCommand::Delete);
			};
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
				auto Box = std::make_shared<MVerticalBox>();
				Box->AddChild(std::make_shared<MLabel>(Browser.PendingFolder ? "New Folder" : "Rename"));
				Name = std::make_shared<MBrowserName>(Browser.RenameBuffer.data());
				Name->Submit = [Weak = weak_from_this()] { if (auto V = Weak.lock()) V->Submitted = true; };
				Box->AddChild(Name);
				Issue = std::make_shared<MEllipsisLabel>("");
				Box->AddChild(Issue);
				Box->AddChild(MButton::Create("Confirm", Name->Submit));
				Box->AddChild(MButton::Create("Cancel", [Weak = weak_from_this()] {
					if (auto V = Weak.lock()) V->Modal->Close();
				}));
				auto Size = std::make_shared<MSizeBox>();
				Size->SetConstraints({.Override = 340.f}, {});
				Size->SetContent(Box);
				Modal->Open(Size, Name, Root, Results());
			}
			if (!Name || !std::exchange(Submitted, false)) return;
			const std::string Text = Name->IsEditingText() ? std::string(Name->GetDraft()) : Name->Value;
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

		auto Zoom(float Delta) -> void
		{
			if (!Live() || Browser.bIconSizeLocked || !Grid) return;
			Browser.IconSize = std::clamp(Browser.IconSize + 8.f * Delta,
				FPresentationSettings::MinimumIconSize, FPresentationSettings::MaximumIconSize);
		}

		auto UpdateBody(bool Changed) -> void
		{
			const bool Tiles = Browser.ViewMode == EContentBrowserViewMode::Grid;
			Smaller->SetEnabled(Tiles && !Browser.bIconSizeLocked && Browser.IconSize > FPresentationSettings::MinimumIconSize);
			Larger->SetEnabled(Tiles && !Browser.bIconSizeLocked && Browser.IconSize < FPresentationSettings::MaximumIconSize);
			const auto Geometry = Body->GetArrangedGeometry();
			const float Scale = Geometry.PixelScale > 0 ? Geometry.PixelScale : 1;
			const float Size = std::round(Browser.IconSize * Scale) / Scale;
			const bool Replace = Tiles ? !Grid || Grid->IconSize != Size : !Details->GetParent();
			if (Replace)
			{
				const bool Focused = Body->HasFocusWithin();
				if (Tiles)
				{
					if (Grid) Grid->ReleaseImages();
					Grid = std::make_shared<MBrowserGrid>(Size, IntentHandler, [Weak = weak_from_this()](float Delta) {
						if (auto V = Weak.lock()) V->Zoom(Delta);
					});
					Grid->SetOnMouseButtonDoubleClick(DoubleClickHandler);
					Grid->BeginDrag = StartDrag;
					Grid->IsSelected = [Weak = weak_from_this()](const FContentBrowserItemKey& Key) {
						auto V = Weak.lock();
						return V && V->Live() && V->Browser.SelectionState.Selected.contains(Key);
					};
					Body->SetContent(MTableView::Create(Grid, {}, EMonaTableScrollBar::Always));
				}
				else
				{
					ReleaseGrid();
					Body->SetContent(Details);
				}
				if (Focused) (Grid ? std::static_pointer_cast<MListView>(Grid) : List)->RequestFocus();
			}
			bool Reflow = false;
			if (Grid)
			{
				const float Width = Grid->GetArrangedGeometry().GetLocalSize().x;
				Reflow = Grid->Reflow(Items, Width > 0 ? Width : Geometry.GetLocalSize().x);
				Grid->Present(*Browser.ThumbnailReferences, Cursor);
			}
			FId Target = (Replace || Reflow || Changed) ? Cursor : FId{};
			if (!Items.empty() && !Browser.Model.IsLoading() && Geometry.IsArranged())
			{
				if (const auto Index = Browser.TakeRevealIndex()) Target = {uint64(*Index) + 1};
				else if (Browser.bResetContentScroll) Target = {1};
				Browser.bResetContentScroll = false;
			}
			if (Target.Value)
			{
				if (Grid) Grid->Reveal(Target);
				else List->RequestScrollIntoView(Target);
			}
		}

		auto ResetSearch() -> void
		{
			const auto Weak = weak_from_this();
			Search = std::make_shared<MEditableText>(Browser.Model.GetSearch(), [Weak](const std::string& Text, EMonaTextCommit) {
				if (auto V = Weak.lock(); V && V->Live()) V->Browser.SetSearch(Text);
				return true;
			});
			Search->SetBubbleUnchangedEscape(true);
			SearchSlot->SetContent(Search);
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
			if (!DetailsDirty) List->SetSelectionProjection(Visible, Cursor);
			Open->SetEnabled(Visible.size() == 1 && Browser.SelectionState.Selected.size() == 1
				&& Browser.CanExecute(EBrowserCommand::Open, &Items[Visible.front().Value - 1]));
		}

		auto RefreshFolders() -> void
		{
			auto& Model = Browser.Model;
			const auto& Current = Model.GetCurrentVirtualPath();
			if (!FoldersDirty && DirectoryRevision == Model.GetDirectoryRevision() && Current == Directory
				&& ShowHidden == Model.IsShowingHiddenFiles()) return;
			FoldersDirty = false;
			DirectoryRevision = Model.GetDirectoryRevision();
			ShowHidden = Model.IsShowingHiddenFiles();
			if (Current != Directory)
			{
				Directory = Current;
				Notice.clear();
				auto Line = std::make_shared<MHorizontalBox>();
				std::filesystem::path Path("/");
				for (const auto& Part : std::filesystem::path(Current).relative_path())
				{
					if (Part.empty()) continue;
					Path /= Part;
					Line->AddChild(MButton::Create(Part.generic_string(), [Weak = weak_from_this(), Path] {
						if (auto V = Weak.lock(); V && V->Live()) V->Browser.NavigateToPhysical(Path.generic_string());
					}), FMonaBoxSize::Fill());
				}
				Crumbs->SetContent(Line);
				RevealFolder = true;
			}
			for (size_t I = 0; I < Paths.size(); ++I)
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
			if (Next != Paths)
			{
				Paths = std::move(Next);
				RevealFolder = true;
				Tree->RefreshTree(FMonaTreeItemsSource::Create(Nodes));
				Tree->RebuildList();
				for (size_t I = 0; I < Paths.size(); ++I)
					Tree->SetItemExpansion({I + 1}, Expanded.contains(Paths[I]));
			}
			if (Selected.Value && RevealFolder)
			{
				Tree->RequestRevealItem(Selected);
				Tree->SetSelection(Selected);
				RevealFolder = false;
			}
		}

		FContentBrowserPanel& Browser;
		std::weak_ptr<void> Lifetime;
		std::shared_ptr<MOverlay> Surface = std::make_shared<MOverlay>();
		std::shared_ptr<MBrowserRoot> Root = std::make_shared<MBrowserRoot>();
		std::shared_ptr<MModalLayer> Modal = std::make_shared<MModalLayer>();
		std::shared_ptr<MBrowserName> Name;
		std::shared_ptr<MEllipsisLabel> Issue;
		std::function<void()> Pending;
		bool Submitted = false;
		std::shared_ptr<MSizeBox> Crumbs = std::make_shared<MSizeBox>();
		std::shared_ptr<MButton> Back, Forward, Open, Smaller, Larger;
		std::shared_ptr<MSplitter> Panes;
		std::shared_ptr<MSizeBox> Body = std::make_shared<MSizeBox>();
		std::shared_ptr<MVerticalBox> Details;
		std::shared_ptr<MBrowserGrid> Grid;
		bool Suspended = false;
		MListView::FSelectionIntent IntentHandler;
		MListView::FOnMouseButtonDoubleClick DoubleClickHandler;
		std::optional<FContentBrowserItemKey> PressedKey;
		bool RepeatedPress = false;
		std::function<std::shared_ptr<FMonaDragDropOperation>(FId)> StartDrag;
		FContentBrowserItemRange DragOrder;
		std::shared_ptr<FDragSnapshot> Drag;
		std::weak_ptr<FMonaDragDropOperation> Operation;
		bool DetailsDirty = true;
		std::shared_ptr<MSizeBox> SearchSlot = std::make_shared<MSizeBox>();
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MComboBox> Filter;
		std::shared_ptr<MTreeView> Tree;
		std::shared_ptr<MListView> List;
		std::shared_ptr<MEllipsisLabel> Status = std::make_shared<MEllipsisLabel>("");
		std::string Directory, LastQuery, Notice;
		uint64 DirectoryRevision = 0;
		bool FoldersDirty = true;
		bool ShowHidden = false;
		bool RevealFolder = true;
		std::vector<std::string> Paths;
		std::unordered_set<std::string> Expanded;
		FContentBrowserItemRange Items;
		std::unordered_map<FContentBrowserItemKey, FId, FContentBrowserItemKeyHash> Indices;
		FId Cursor;
	};

	auto FContentBrowserPanel::CanChangePresenter() const -> bool
	{
		if (!GetDataSubsystem() || PendingFolder || PendingItemAction || RenameTarget.IsValid()) return false;
		if (const auto View = Retained.lock()) return View->CanYield();
		return !Immediate || !Immediate->HasActiveDrag();
	}

	auto FContentBrowserPanel::CreateRetainedBrowser() -> std::shared_ptr<IRetainedBrowser>
	{
		if (!Retained.expired() || !CanChangePresenter()) return {};
		if (Immediate) ThumbnailReferences->CancelPendingRequests();
		Immediate.reset();
		auto View = std::make_shared<FRetainedBrowser>(*this);
		View->Build();
		Retained = View;
		return View;
	}
}

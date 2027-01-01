#include "Panels/MonaWorldOutliner.h"
#include "Containers/ArrayView.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Workspace/LevelEditorCommands.h"

#include "DObject/WeakObjectPtr.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Widgets/MonaAttribute.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Logging/LogMacros.h"
#include "Panels/ActorMenu.h"
#include "Panels/LevelEditorPresentation.h"
#include "Panels/WorldOutlinerTreeDragDrop.h"
#include "Panels/WorldOutlinerTreeSelection.h"
#include "Framework/Commands/UICommandList.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MModalLayer.h"
#include "Widgets/SMenuAnchor.h"
#include "Widgets/MLevelRenameEntry.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MResponsiveRow.h"
#include "Widgets/MTableView.h"
#include "Widgets/MTreeRow.h"
#include "Widgets/MWidget.h"

namespace Durin::LevelEditor
{
	namespace
	{
		// As in SceneOutliner, act on pointer down. No capture or focus survives row recycling.
		class MVisibilityCell final : public MBorder
		{
		public:
			std::function<void(FOutlinerItem)> Toggle;
			FOutlinerItem Item;

		private:
			auto ApplyStyle(const FMonaButtonStyle& Style) -> void { ApplyFrame(Style.Frame); }
			auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return OnMouseButtonDown(Geometry, Event);
			}

			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				if (!Item) return FMonaReply::Unhandled();
				Toggle(Item);
				return FMonaReply::Handled();
			}

		protected:
			auto OnStyleChanged() -> void override
			{
				ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>("Tool"));
			}
		};

		class MOutlinerRow final : public MTreeRow
		{
		public:
			struct FArguments
			{
				std::function<void(FOutlinerItem)> OnToggle;
				FMenu OnContextMenuOpening;
			};
			auto Construct(FArguments Args) -> void
			{
				Eye->Toggle = std::move(Args.OnToggle);
				Eye->SetContent(Visibility, {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
				MTreeRow::Construct({.Leading = Eye, .ColumnWidth = 148,
					.OnContextMenuOpening = std::move(Args.OnContextMenuOpening)});
			}

			auto Bind(const FWorldOutlinerHierarchy& Source, FOutlinerItem Id, const std::string& LevelName) -> void
			{
				auto* Actor = Source.Resolve(Id);
				const auto Folder = Source.ResolveFolder(Id);
				const auto& Model = Source.GetModel();
				const bool IsLevel = Folder && !Folder->IsValid();
				SetItem(EditorIcon(IsLevel ? EEditorIcon::Level : Folder ? EEditorIcon::Folder : ActorIcon(Actor)),
					IsLevel ? LevelName : Id->Name, IsLevel ? "Level" : Id->TypeLabel);
				SetHighlightText(IsLevel ? std::string_view{} : std::string_view(Model.GetFilter()));
				Eye->Item = Actor ? Id : nullptr;
				Eye->SetCollapsed(!Actor);
				using FVisibility = TAttribute<std::optional<bool>>;
				auto Visible = Actor ? FVisibility::CreateLambda([Weak = TWeakObjectPtr<AActor>(Actor)] {
					const auto* Live = Weak.Get();
					return Live && !Live->IsHidden();
				}) : FVisibility{};
				ActorVisible.Assign(*this, std::move(Visible));
			}

		private:
			auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor& override
			{
				using F = FMonaAttributeDescriptor;
				static const F Descriptor(MTreeRow::GetAttributeDescriptor(), {
					F::Member<&MOutlinerRow::ActorVisible>([](MWidget& Owner) {
						auto& Row = static_cast<MOutlinerRow&>(Owner);
						const auto Show = Row.ActorVisible.Get();
						Row.SetLabelEnabled(Show.value_or(true));
						Row.Visibility->SetBrush(Show ? EditorIcon(*Show ? EEditorIcon::Visible : EEditorIcon::Hidden) : FMonaBrush{});
					})
				});
				return Descriptor;
			}

			TMonaAttribute<std::optional<bool>> ActorVisible;
			std::shared_ptr<MVisibilityCell> Eye = std::make_shared<MVisibilityCell>();
			std::shared_ptr<MImage> Visibility = MNew<MImage>({});
		};

		class MOutlinerRoot final : public MVerticalBox
		{
		public:
			explicit MOutlinerRoot(std::weak_ptr<const FUICommandList> Workspace)
				: PanelCommands(std::make_shared<FUICommandList>(std::move(Workspace))),
				  TreeCommands(std::make_shared<FUICommandList>(PanelCommands)) {}

			std::weak_ptr<MTreeView<FOutlinerItem>> Tree;
			std::shared_ptr<FUICommandList> PanelCommands;
			std::shared_ptr<FUICommandList> TreeCommands;

			auto Button(const char* Label, const std::shared_ptr<const FUICommandInfo>& Command) -> std::shared_ptr<MButton>
			{
				return MNew<MButton>({.Caption = Label, .OnClick = [List = PanelCommands, Command] { List->TryExecuteAction(Command); }});
			}

		private:
			auto GetCommandList() const -> std::shared_ptr<const FUICommandList> override
			{
				auto Target = Tree.lock();
				return Target && Target->HasFocus() ? TreeCommands : PanelCommands;
			}
		};
	}

	struct FMonaWorldOutliner::FView : std::enable_shared_from_this<FView>
	{
		struct MSurface final : MOverlay
		{
			MSurface(std::weak_ptr<FView> InView, FMonaWorldOutliner& Owner)
				: View(std::move(InView)), Commands(Owner.Commands), Context(Owner.Context) {}

			auto CanTick() const -> bool override { return true; }
			auto Tick(const FMonaGeometry&, double, float) -> void override
			{
				auto Panel = View.lock();
				auto Set = Commands.lock();
				if (!Panel || !Set) return;
				Panel->Refresh(Context, *Set);
			}

			std::weak_ptr<FView> View;
			std::weak_ptr<const FLevelEditorCommands> Commands;
			FLevelEditorContext& Context;
		};

		FWorldOutlinerHierarchy Hierarchy;
		std::shared_ptr<FWorldOutlinerTreeSelection> Selection;
		std::shared_ptr<FWorldOutlinerTreeDragDrop> DragDrop;
		std::shared_ptr<MTreeView<FOutlinerItem>> Tree;
		std::shared_ptr<MSearchBox> Search;
		std::shared_ptr<MLabel> Status = MNew<MEllipsisLabel>({.Text = "", .Role = "Caption"});
		std::shared_ptr<MLabel> Summary = MNew<MEllipsisLabel>({.Text = "", .Role = "Caption"});
		std::shared_ptr<MLabel> Count = MNew<MEllipsisLabel>({.Text = "", .Role = "Caption"});
		std::shared_ptr<MButton> ToggleVisibility;
		std::shared_ptr<MButton> ToggleIcon;
		std::optional<bool> Hidden;
		bool RulesEditable = false;
		std::optional<FLevelRenameTarget> PendingRename;
		std::weak_ptr<MOutlinerRow> EditingRow;
		std::shared_ptr<MLevelRenameEntry> Entry = MNew<MLevelRenameEntry>({});
		std::string RenameError;
		std::shared_ptr<MLabel> Empty = MNew<MEllipsisLabel>({.Text = ""});
		std::string LevelName;

		std::shared_ptr<MOutlinerRoot> Root;
		std::weak_ptr<IMenu> ContextMenu;
		std::shared_ptr<MModalLayer> Menu = MNew<MModalLayer>({});
		FOutlinerActorTargets Targets;

		auto AskDelete(FMonaWorldOutliner& Owner) -> void
		{
			Targets = FOutlinerActorTargets::Capture(Owner.Context);
			if (Targets.Actors.empty() || !Targets.Matches(Owner.Context)) return;
			AskDeleteActors(Menu, Root, Tree, Targets, [Weak = weak_from_this(), &Owner] {
				if (auto Self = Weak.lock())
					if (auto Set = Owner.Commands.lock()) Set->ConfirmDelete(Owner.Context, Self->Targets);
			});
		}

		auto StartRename(FLevelEditorContext& Context, FOutlinerRowKey Item) -> void
		{
			FLevelRenameTarget Target{Hierarchy.GetLevelKey(), Item};
			if (Target.CurrentName(Context)) PendingRename = Target;
		}

		// Newly created folders may still be waiting for tree projection. Never edit a recycled row by index.
		auto RefreshRename(FLevelEditorContext& Context) -> void
		{
			if (auto Row = EditingRow.lock())
			{
				if (Entry->IsMounted() && Entry->IsEditingText() && Entry->Target.CurrentName(Context) == Entry->Original) return;
				if (Entry->HasFocus()) Tree->RequestFocus();
				if (Entry->IsMounted()) Row->SetEditor(nullptr);
				EditingRow.reset();
			}
			if (!PendingRename || Tree->IsTreeRefreshPending()) return;
			const auto Target = *PendingRename;
			PendingRename.reset();
			const auto Name = Target.CurrentName(Context);
			if (!Name || !Tree->HasFocus()) return;
			const auto* Folder = std::get_if<FGuid>(&Target.Item);
			const FOutlinerItem Id{Folder ? Hierarchy.FindFolder(*Folder)
				: Hierarchy.FindActor(std::get<TObjectKey<AActor>>(Target.Item).ResolveObjectPtr())};
			if (!Id) return;
			for (size_t I = 0; I < Tree->GetNumRealizedRows(); ++I)
			{
				const auto Widget = Tree->GetRealizedRowAt(I);
				auto Row = std::static_pointer_cast<MOutlinerRow>(Widget);
				if (Tree->ItemFromWidget(*Row) != Id) continue;
				EditingRow = Row;
				RenameError.clear();
				Row->SetEditor(Entry);
				Entry->Start(Target, *Name);
				return;
			}
			if (Tree->RequestRevealItem(Id)) PendingRename = Target;
		}

		template<class TRule, size_t N>
		auto RuleMenu(TRule FWorldOutlinerTreeDragDrop::* Field, const std::array<const char*, N>& Names)
			-> std::shared_ptr<FMenuEntries>
		{
			auto Rules = std::make_shared<FMenuEntries>();
			for (size_t I = 0; I < N; ++I)
				Rules->push_back({Names[I], {
					.Execute = [Weak = weak_from_this(), Field, I] {
						if (auto View = Weak.lock(); View && View->RulesEditable)
							(*View->DragDrop).*Field = static_cast<TRule>(I);
					},
					.IsChecked = [Binding = DragDrop, Field, I] { return static_cast<size_t>((*Binding).*Field) == I; }}});
			return Rules;
		}

		auto BuildOptions(const FLevelEditorCommands& Commands) -> FMenuEntries
		{
			using FDrop = FWorldOutlinerTreeDragDrop;
			auto Attach = RuleMenu(&FDrop::AttachmentRule, FDrop::AttachNames);
			auto Detach = RuleMenu(&FDrop::DetachmentRule, FDrop::DetachNames);
			FMenuEntries Items;
			for (const auto& Command : {Commands.ExpandAll, Commands.CollapseAll, Commands.ShowAll})
				Items.push_back(FMenuEntryBlock::FromCommand(Root->TreeCommands, Command));
			auto Editable = [Weak = weak_from_this()] {
				auto View = Weak.lock();
				return View && View->RulesEditable;
			};
			Items.push_back({"Attach", {.CanExecute = Editable}, Attach});
			Items.push_back({"Detach", {.CanExecute = Editable}, Detach});
			auto Toggle = FMenuEntryBlock::FromCommand(Root->TreeCommands, Commands.ToggleVisibility);
			Toggle.Label = TAttribute<std::string>::CreateLambda([Weak = weak_from_this()] {
				auto Self = Weak.lock();
				return Self ? Self->ToggleVisibility->GetCaption() : std::string{};
			});
			Toggle.IsRegistered = [Weak = weak_from_this()] {
				auto Self = Weak.lock();
				return Self && Self->Hidden.has_value() && !Self->ToggleVisibility->GetArrangedGeometry().IsArranged()
					&& !Self->ToggleIcon->GetArrangedGeometry().IsArranged();
			};
			Items.push_back(std::move(Toggle));
			return Items;
		}

		auto OpenMenu(FMonaWorldOutliner& Owner, FOutlinerItem Item, FVector2f Point) -> void
		{
			auto Set = Owner.Commands.lock();
			auto& Context = Owner.Context;
			auto Current = [&] { return Selection->Current(*Tree, Context) && Set->CanEditLevel(Context, Context.GetLevel()); };
			if (!Set || !Current()) return;
			const auto Folder = Hierarchy.ResolveFolder(Item);
			if (Owner.BeforeSelection && !Owner.BeforeSelection()) return;
			if (!Current() || !Selection->SelectContext(*Tree, Item) || !Current()) return;
			Targets = FOutlinerActorTargets::Capture(Context);
			FMenuBuilder Builder(true, Root->TreeCommands);
			auto Weak = weak_from_this();
			auto Action = [&](const char* Name, const std::shared_ptr<const FUICommandInfo>& Command) {
				auto Block = FMenuEntryBlock::FromCommand(Root->TreeCommands, Command, [Weak, &Owner, Snapshot = Targets] {
					return !Weak.expired() && !Owner.Commands.expired() && Snapshot.Matches(Owner.Context);
				});
				Block.Label = std::string(Name);
				Builder.AddMenuEntry(std::move(Block));
			};
			const auto Source = Folder ? FOutlinerRowKey{*Folder}
				: FOutlinerRowKey{TObjectKey<AActor>(Hierarchy.Resolve(Item))};
			auto NewFolder = [Weak, &Owner, Source] {
				auto Self = Weak.lock();
				if (!Self) return;
				auto Commands = Owner.Commands.lock();
				if (!Commands || !Self->Targets.Matches(Owner.Context)) return;
				const auto Created = Commands->CreateFolder(Owner.Context, Self->Hierarchy, Self->Selection->GetRowSelection(), Source);
				if (Created.IsValid()) Self->StartRename(Owner.Context, Created);
			};
			auto Rename = [Weak, &Owner, Source] {
				auto Self = Weak.lock();
				if (!Self) return;
				if (!Self->Targets.Matches(Owner.Context)) return;
				const auto& Rows = Self->Selection->GetRowSelection();
				if (const auto* Id = std::get_if<FGuid>(&Source))
				{
					if (Id->IsValid() ? Rows.GetSelectedFolder() != *Id : !Rows.IsLevelSelected()) return;
				}
				Self->StartRename(Owner.Context, Source);
			};

			if (Folder)
			{
				Builder.AddMenuEntry("New Folder", {}, {}, {NewFolder});
				Builder.AddMenuEntry("Rename", {}, {}, {Rename});
				if (!Folder->IsValid())
					AddActorPicker(Builder, [Weak, &Owner](TObjectKey<DClass> Class) {
						if (auto Self = Weak.lock())
							if (auto Commands = Owner.Commands.lock(); Commands && Self->Targets.Matches(Owner.Context))
								Commands->CreateActor(Owner.Context, Self->Targets.Level, Class);
					});
				if (Folder->IsValid())
					Builder.AddMenuEntry("Delete Folder", {}, {}, {[Weak, &Owner, Id = *Folder] {
						if (auto Self = Weak.lock())
							if (auto Commands = Owner.Commands.lock(); Commands && Self->Targets.Matches(Owner.Context))
								Commands->DeleteFolder(Owner.Context, Self->Targets.Level, Self->Selection->GetRowSelection(), Id);
					}});
				else Action("Paste", Set->Paste);
			}
			else
			{
				Action("Copy", Set->Copy);
				Builder.AddMenuEntry("Rename", {}, {}, {Rename});
				Action("Paste", Set->Paste);
				Action("Duplicate", Set->Duplicate);
				Builder.AddMenuEntry("Create Folder from Selection", {}, {}, {NewFolder});
				Action("Delete...", Set->DeleteSelection);
			}
			Tree->RequestFocus();
			ContextMenu = Tree->PushMenu(Builder.MakeWidget(), Point);
		}

		auto Build(FMonaWorldOutliner& Owner, const FLevelEditorCommands& Commands) -> std::shared_ptr<MWidget>
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MOutlinerRoot>(Commands.WorkspaceCommands);
			Tree = MNew<MTreeView<FOutlinerItem>>({.ItemHeight = MTreeRow::RegularHeight, .TreeItemsSource =
				TMonaItemsSource<FOutlinerItem>([Weak]() -> TConstArrayView<FOutlinerItem> {
					if (auto Self = Weak.lock()) return Self->Hierarchy.GetRoots();
					return {};
				}), .OnGenerateRow = [Weak, &Owner](FOutlinerItem Id, const std::shared_ptr<MTableViewBase>&) {
				auto Self = Weak.lock();
				require(Self);
				auto Row = MNew<MOutlinerRow>({.OnToggle = [Weak, &Owner](FOutlinerItem Item) {
					auto View = Weak.lock();
					auto Set = Owner.Commands.lock();
					if (!View || !Set || !View->Selection->Current(*View->Tree, Owner.Context)) return;
					if (auto* Actor = View->Hierarchy.Resolve(Item))
						Set->ToggleActorVisibility(Owner.Context, *Actor);
				}, .OnContextMenuOpening = [Weak, &Owner, Item = Id](MTreeRow&, FVector2f Point) {
					if (auto View = Weak.lock()) View->OpenMenu(Owner, Item, Point);
				}});
				Row->Bind(Self->Hierarchy, Id, Self->LevelName);
				return Row;
			}, .OnGetChildren = [Weak](const auto& Item, auto& Out) {
				if (auto Self = Weak.lock()) Self->Hierarchy.GetChildren(Item, Out);
			}, .IsSelectable = [](const auto& Item) { return !FWorldOutlinerHierarchy::ResolveFolder(Item); },
			.OnGetParent = [Weak](const auto& Item) -> FOutlinerItem {
				if (auto Self = Weak.lock()) return Self->Hierarchy.GetParent(Item);
				return {};
			}});
			Tree->SetSelectAllCommand(Commands.SelectAll);
			Selection = FWorldOutlinerTreeSelection::Bind(*Tree, Owner.Context, Hierarchy, Owner.BeforeSelection);
			Tree->SetOnMouseButtonDoubleClick([Weak, &Owner](FOutlinerItem Item) {
				auto Self = Weak.lock();
				if (!Self || !Self->Selection->Current(*Self->Tree, Owner.Context)) return;
				if (Self->Hierarchy.ResolveFolder(Item))
				{
					Self->Tree->ExpandFromInput(Item, !Self->Tree->IsItemExpanded(Item));
					return;
				}
				auto* Actor = Self->Hierarchy.Resolve(Item);
				if (auto Set = Owner.Commands.lock(); Set && Actor && Actor == Owner.Context.GetPrimarySelectedActor())
					Self->Root->TreeCommands->TryExecuteAction(Set->FocusSelection);
			});
			DragDrop = FWorldOutlinerTreeDragDrop::Bind(*Tree, Owner.Context, Hierarchy);
			DragDrop->BeforeDrop = Commands.BeforeEdit;
			Root->Tree = Tree;
			Root->PanelCommands->MapAction(Commands.Search, {[Weak] {
				if (auto Self = Weak.lock()) Self->Search->GetInput()->RequestFocus();
			}});
			Root->PanelCommands->MapAction(Commands.ClearFilter, {[Weak] {
				if (auto Self = Weak.lock()) Self->Search->GetInput()->ResetText("");
			}});
			// Import only tree commands. Text editing retains its own shortcuts.
			Root->TreeCommands->MapAction(Commands.FocusSelection, {
				[Weak, &Owner] {
					auto Self = Weak.lock();
					auto List = Owner.Commands.lock();
					if (!Self || !List) return;
					const auto Id = Self->Hierarchy.FindActor(Owner.Context.GetPrimarySelectedActor());
					if (List->Viewport.TryExecuteAction(List->FocusSelection)) Self->Tree->RequestRevealItem({Id});
				},
				[Weak, &Owner] {
					auto Self = Weak.lock();
					if (!Self || !Self->Selection->Current(*Self->Tree, Owner.Context)) return false;
					auto List = Owner.Commands.lock();
					return List && List->Viewport.CanExecuteAction(List->FocusSelection)
						&& Self->Hierarchy.FindActor(Owner.Context.GetPrimarySelectedActor());
				}});
			for (const auto& Command : {Commands.Copy, Commands.Paste, Commands.Duplicate, Commands.DeleteSelection})
				Root->TreeCommands->MapAction(Command, {[Weak, &Owner, Command] {
					auto Self = Weak.lock();
					if (!Self || !Self->Selection->Current(*Self->Tree, Owner.Context)) return;
					auto Set = Owner.Commands.lock();
					if (!Set) return;
					auto& Rows = Self->Selection->GetRowSelection();
					if (Command != Set->DeleteSelection) Set->Outliner.TryExecuteAction(Command);
					else if (const auto Id = Rows.GetSelectedFolder(); Id.IsValid())
						Set->DeleteFolder(Owner.Context, Self->Hierarchy.GetLevelKey(), Rows, Id);
					else Self->AskDelete(Owner);
				}, [Weak, &Owner, Command] {
					auto Self = Weak.lock();
					auto Set = Owner.Commands.lock();
					if (!Self || !Set || !Self->Selection->Current(*Self->Tree, Owner.Context)) return false;
					if (Command != Set->DeleteSelection) return Set->Outliner.CanExecuteAction(Command);
					return Set->CanEditLevel(Owner.Context, Owner.Context.GetLevel())
						&& (!Owner.Context.GetSelectedActors().empty()
							|| Self->Selection->GetRowSelection().GetSelectedFolder().IsValid());
				}});
			auto BeginRename = [Weak, &Owner] {
				auto Self = Weak.lock();
				if (!Self || !Self->Selection->Current(*Self->Tree, Owner.Context)) return;
				Self->StartRename(Owner.Context, FLevelRenameTarget::Selected(Owner.Context, Self->Selection->GetRowSelection()));
			};
			Root->TreeCommands->MapAction(Commands.Rename, {BeginRename});
			Entry->Commit = [Weak, &Owner](const std::string& Name) {
				auto Self = Weak.lock();
				if (!Self) return false;
				auto Set = Owner.Commands.lock();
				if (!Set) return false;
				if (Self->Entry->Target.CurrentName(Owner.Context) != Self->Entry->Original) return false;
				auto Error = Set->CommitRename(Owner.Context, Self->Entry->Target, Name);
				if (Error.empty()) return true;
				Self->RenameError = std::move(Error);
				return false;
			};
			for (bool Expand : {true, false})
			{
				const auto& Command = Expand ? Commands.ExpandAll : Commands.CollapseAll;
				Root->PanelCommands->MapAction(Command, {[Weak, Expand] {
					if (auto Self = Weak.lock()) Self->Hierarchy.SetAllExpanded(Expand);
				}});
			}
			Search = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.OnTextChanged([Weak](std::string_view Text) {
					if (auto Self = Weak.lock()) Self->Hierarchy.SetFilter(Text);
				})
				.OnEditFinished([Weak] {
					if (auto Self = Weak.lock()) Self->Tree->RequestFocus();
				}));
			Search->GetInput()->SetBubbleUnchangedEscape(false);
			Search->GetInput()->SetName("Search Outliner");
			Search->GetInput()->SetToolTipText("Search actors and folders");
			auto Items = BuildOptions(Commands);
			auto Options = MNew<SMenuAnchor>({.Caption = "Options", .Entries = Items});
			auto More = MNew<SMenuAnchor>({.Caption = "…", .Entries = std::move(Items)});
			for (auto& Button : {Options, More}) Button->SetToolTipText("Outliner options");
			Root->AddSlot({.Content = MNew<MResponsiveRow>({.Field = Search, .Choices = {{Options, 112}, {More, MSearchBox::MinWidth}}}), .Layout = {.Padding = PanelToolbarPadding}});
			Root->AddSlot({.Content = Empty, .Layout = {.Padding = {8, 0, 8, 0}}});
			Root->AddSlot({.Content = MNew<MTableView>({.Body = Tree}), .Placement = FMonaBoxSize::Fill()});
			for (const auto& Command : {Commands.ToggleVisibility, Commands.ShowAll})
			{
				auto CanExecute = [Weak, &Owner, Command] {
					auto Self = Weak.lock();
					auto Set = Owner.Commands.lock();
					return Self && Set && Self->Selection->Current(*Self->Tree, Owner.Context)
						&& Set->Outliner.CanExecuteAction(Command);
				};
				Root->TreeCommands->MapAction(Command, {[&Owner, Command] {
					if (auto Set = Owner.Commands.lock()) Set->Outliner.TryExecuteAction(Command);
				}, CanExecute});
			}
			auto Toggle = [Weak, Command = Commands.ToggleVisibility] {
				if (auto Self = Weak.lock())
				{
					Self->Root->TreeCommands->TryExecuteAction(Command);
					Self->Tree->RequestFocus();
				}
			};
			ToggleVisibility = MNew<MButton>({.Caption = "Hide selected", .OnClick = Toggle});
			ToggleVisibility->SetStyleName("Tool");
			ToggleIcon = MNew<MButton>({.OnClick = Toggle});
			ToggleIcon->SetStyleName("Tool");
			auto Footer = [](auto Text, auto Action) {
				auto Row = MNew<MHorizontalBox>({});
				Row->AddSlot({.Content = Text, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
				Row->AddSlot({.Content = Action, .Layout = {.Padding = {4, 0, 0, 0}}});
				return Row;
			};
			auto Minimal = MNew<MSizeBox>({.Width = {.Override = 0}, .Content = Count});
			Root->AddSlot({.Content = MNew<MResponsiveRow>({.Choices = {
				{Footer(Status, ToggleVisibility), 0, ToggleVisibility},
				{Footer(Summary, ToggleIcon), 0, ToggleIcon}, {Minimal, 0, More}}}), .Layout = {.Padding = {6, 2, 6, 2}}});
			auto Overlay = std::make_shared<MSurface>(Weak, Owner);
			Overlay->AddSlot({.Content = Root});
			Overlay->AddSlot({.Content = Menu, .Placement = 1});
			return Overlay;
		}

		auto Refresh(FLevelEditorContext& Context, const FLevelEditorCommands& Commands) -> void
		{
			if (Menu->IsCollapsed() && ContextMenu.expired()) Targets = {};
			else if (!Targets.Matches(Context))
			{
				if (auto Active = ContextMenu.lock()) Active->Dismiss();
				Menu->Close();
			}
			auto* Level = Context.GetLevel();
			const auto Change = Hierarchy.Refresh(Level);
			auto Name = LevelDisplayName(Level);
			const bool SourceChanged = Hierarchy.NeedsProjection();
			const bool Rebind = SourceChanged || Change != FWorldOutlinerHierarchy::ERefresh::None || Name != LevelName;
			LevelName = std::move(Name);
			if (Rebind)
			{
				for (size_t I = 0; I < Tree->GetNumRealizedRows(); ++I)
				{
					const auto Widget = Tree->GetRealizedRowAt(I);
					auto& Row = static_cast<MOutlinerRow&>(*Widget);
					if (auto Item = Tree->ItemFromWidget(Row)) Row.Bind(Hierarchy, Item, LevelName);
				}
			}
			Hierarchy.RequestTreeRefresh(*Tree);
			Selection->Update(*Tree);
			if (SourceChanged)
			{
				const auto& Model = Hierarchy.GetModel();
				Empty->SetCollapsed(std::ranges::any_of(Model.GetRootNodeIndices(), [&](auto I) { return Model.IsNodeVisible(I); }));
				Empty->SetText(!Level ? "No level is open." : Hierarchy.GetModel().GetFilter().empty()
					? "This level is empty." : "No matching actors or folders.");
			}
			const bool Editable = Commands.CanEditLevel(Context, Level);
			RefreshRename(Context);
			RulesEditable = Editable;
			const auto Selected = Context.GetSelectedActors().size();
			const auto Actors = Level ? Level->GetActors().size() : 0;
			const std::optional<bool> Next = Selected && !Entry->IsMounted()
				? std::optional(Commands.IsSelectionHidden(Context)) : std::nullopt;
			if (Next && Next != Hidden)
			{
				const char* Label = *Next ? "Show selected" : "Hide selected";
				ToggleVisibility->SetText(Label);
				ToggleIcon->SetToolTipText(Label);
				ToggleIcon->SetContent(MNew<MEditorIcon>({.Icon = *Next ? EEditorIcon::Visible : EEditorIcon::Hidden}),
					{.Padding = {5, 5, 5, 5}});
			}
			Hidden = Next;
			ToggleVisibility->SetCollapsed(!Hidden);
			ToggleIcon->SetCollapsed(!Hidden);
			if (Hidden)
			{
				const bool Enabled = Commands.Outliner.CanExecuteAction(Commands.ToggleVisibility);
				ToggleVisibility->SetEnabled(Enabled);
				ToggleIcon->SetEnabled(Enabled);
			}
			const auto Prefix = Editable ? "" : "Read only · ";
			const auto Text = Entry->IsMounted() ? (RenameError.empty() ? Entry->Target.Title() : RenameError)
				: std::format("{}{} actors · {} selected", Prefix, Actors, Selected);
			if (Text == Status->GetText()) return;
			Status->SetText(Text);
			Summary->SetText(Entry->IsMounted() ? Text : std::format("{}{} · {}", Prefix, Actors, Selected));
			Count->SetText(Entry->IsMounted() ? Text : Editable ? std::to_string(Actors) : "Read only");
			Summary->SetToolTipText(Text);
			Count->SetToolTipText(Text);
		}
	};

	FMonaWorldOutliner::~FMonaWorldOutliner() { Close(); }

	auto FMonaWorldOutliner::Content() -> std::shared_ptr<MWidget>
	{
		if (Body) return Body;
		auto Set = Commands.lock();
		if (!Set) return {};
		View = std::make_shared<FView>();
		Body = View->Build(*this, *Set);
		return Body;
	}

	auto FMonaWorldOutliner::Close() -> void
	{
		View.reset();
		Body.reset();
	}

	auto FMonaWorldOutliner::GetTree() const -> std::shared_ptr<MTreeView<FOutlinerItem>> { return View ? View->Tree : nullptr; }
	auto FMonaWorldOutliner::GetSearch() const -> std::shared_ptr<MEditableText> { return View && View->Search ? View->Search->GetInput() : nullptr; }
}

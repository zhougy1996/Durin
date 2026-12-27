#include "Panels/MonaWorldOutliner.h"
#include "Workspace/LevelEditorCommands.h"

#include "Application/MonaApplication.h"
#include "EditorIcons.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Logging/LogMacros.h"
#include "Misc/StringHelper.h"
#include "Panels/WorldOutlinerPresentation.h"
#include "Panels/WorldOutlinerTreeDragDrop.h"
#include "Panels/WorldOutlinerTreeSelection.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"
#include "Widgets/MTreeExpander.h"
#include "Widgets/MWindow.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto ActorMark(AActor* Actor) -> EEditorIcon
		{
			switch (ClassifyWorldOutlinerActorIcon(Actor))
			{
			case EWorldOutlinerIcon::Camera: return EEditorIcon::Camera;
			case EWorldOutlinerIcon::DirectionalLight: return EEditorIcon::Light;
			case EWorldOutlinerIcon::StaticMesh: return EEditorIcon::Mesh;
			case EWorldOutlinerIcon::PlayerStart: return EEditorIcon::PlayerStart;
			default: return EEditorIcon::Actor;
			}
		}

		// As in SceneOutliner, act on pointer down. No capture or focus survives row recycling.
		class MVisibilityCell final : public TMonaStyled<MBorder, &FMonaStyles::Tool>
		{
		public:
			std::function<void(FMonaListItemId)> Toggle;
			std::optional<FMonaListItemId> Item;

		private:
			auto ApplyStyle(const FMonaButtonStyle& Style) -> void override { ApplyFrame(Style.Frame); }
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (!Item || Event.Type != EMonaInput::Down) return {};
				Toggle(*Item);
				return {true};
			}
		};

		class MOutlinerColumns final : public MHorizontalBox
		{
		public:
			std::shared_ptr<MVisibilityCell> Eye = std::make_shared<MVisibilityCell>();
			std::shared_ptr<MTreeExpander> Expander = std::make_shared<MTreeExpander>();
			std::shared_ptr<MImage> Mark = std::make_shared<MImage>();
			std::shared_ptr<MSizeBox> NameCell = std::make_shared<MSizeBox>();
			std::shared_ptr<MEllipsisLabel> Name = std::make_shared<MEllipsisLabel>("");
			std::shared_ptr<MEllipsisLabel> Type = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);

			auto Build() -> void
			{
				AddChild(Eye);
				AddChild(Expander);
				AddChild(Mark, {}, {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
				NameCell->SetContent(Name);
				AddChild(NameCell, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
				AddChild(Type, {}, {.Vertical = EMonaAlign::Center});
			}

		private:
			auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
			{
				auto Cell = [&](MWidget& Child, float Width) {
					auto Slot = Bounds;
					Slot.Max.x = std::min(Bounds.Max.x, Bounds.Min.x + Width);
					Arrange(Child, Align(Child, Slot));
					Bounds.Min.x = Slot.Max.x;
				};
				// Keep the type column aligned across depths. Yield it to names on narrow hosts.
				const float TypeWidth = Bounds.Max.x - Bounds.Min.x >= 360 ? 148.f : 0.f;
				Cell(*Eye, 26);
				Cell(*Expander, Expander->GetCachedDesiredSize().x);
				Cell(*Mark, 24);
				Cell(*NameCell, std::max(0.f, Bounds.Max.x - Bounds.Min.x - TypeWidth));
				if (TypeWidth) Cell(*Type, TypeWidth);
			}
		};

		class MOutlinerRow final : public MTableRow
		{
		public:
			std::function<void(FMonaListItemId, FVector2f)> OpenMenu;

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type != EMonaInput::ContextMenu) return MTableRow::OnInput(Event);
				if (auto Id = GetItemId()) OpenMenu(*Id, Event.Position);
				return {true};
			}

			// This hierarchy is sorted. The entire row is a parent target, never an insertion gap.
			auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone, FMonaListItemId Id) const
				-> std::optional<EMonaItemDropZone> override
			{
				return MTableRow::OnCanAcceptDrop(Event, EMonaItemDropZone::OntoItem, Id);
			}

			auto Build(std::function<void(FMonaListItemId)> Toggle) -> void
			{
				Columns->Build();
				Columns->Eye->Toggle = std::move(Toggle);
				Columns->Eye->SetContent(Visibility, {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
				SetContent(Columns, {.Padding = {4, 0, 4, 0}});
			}

			auto Bind(const FWorldOutlinerHierarchy& Source, FMonaListItemId Id, const std::string& LevelName) -> void
			{
				auto* Actor = Source.Resolve(Id.Value);
				const auto Folder = Source.ResolveFolder(Id.Value);
				const auto& Model = Source.GetModel();
				const auto Index = Folder ? Model.FindIndex(*Folder) : Model.FindIndex(Id.Value);
				const bool IsLevel = Folder && !Folder->IsValid();
				const auto* Node = Index == Model.InvalidNodeIndex ? nullptr : &Model.GetNodes()[Index];
				Columns->Mark->SetBrush(EditorIcon(IsLevel ? EEditorIcon::Level : Folder ? EEditorIcon::Folder : ActorMark(Actor)));
				Columns->Name->SetText(IsLevel ? LevelName : Node ? Node->Name : "");
				Columns->Type->SetText(IsLevel ? "Level" : Node ? Node->TypeLabel : "");
				Columns->Eye->Item = Actor ? std::optional{Id} : std::nullopt;
				Columns->Eye->SetCollapsed(!Actor);
				UpdateVisibility(Actor);
			}

			auto SetEditor(const std::shared_ptr<MTextEntry>& Editor) -> void
			{
				if (Editor) Columns->NameCell->SetContent(Editor);
				else Columns->NameCell->SetContent(Columns->Name);
				Editing = bool(Editor);
			}

			auto ResetRow() -> void override
			{
				if (Editing) SetEditor(nullptr);
			}

			auto UpdateVisibility(const AActor* Actor) -> void
			{
				const bool Hidden = Actor && Actor->IsHidden();
				Columns->Name->SetEnabled(!Hidden);
				Columns->Type->SetEnabled(!Hidden);
				if (Actor && WasHidden != Hidden)
				{
					Visibility->SetBrush(EditorIcon(Hidden ? EEditorIcon::Hidden : EEditorIcon::Visible));
					WasHidden = Hidden;
				}
			}

		private:
			std::shared_ptr<MOutlinerColumns> Columns = std::make_shared<MOutlinerColumns>();
			std::shared_ptr<MImage> Visibility = std::make_shared<MImage>();
			bool Editing = false;
			std::optional<bool> WasHidden;
		};

		// The draft belongs to the panel. Scrolling can recycle the target row.
		class MRenameEntry final : public MTextEntry
		{
		public:
			MRenameEntry() : MTextEntry({}, {}) {}
			FLevelRenameTarget Target;
			std::string Original;
			std::function<bool(const std::string&)> Commit;

			auto Start(FLevelRenameTarget InTarget, const std::string& Name) -> void
			{
				Target = InTarget;
				Original = Name;
				BeginText(Name, true);
				RequestFocus();
			}

		private:
			auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool override
			{
				return Reason != EMonaTextCommit::FocusTransfer && Commit(Text);
			}
		};

		class MOutlinerRoot final : public MVerticalBox
		{
		public:
			explicit MOutlinerRoot(std::weak_ptr<const FMonaUICommandList> Workspace)
				: PanelCommands(std::make_shared<FMonaUICommandList>(std::move(Workspace))),
				  TreeCommands(std::make_shared<FMonaUICommandList>(PanelCommands)) {}

			std::weak_ptr<MTreeView> Tree;
			std::shared_ptr<FMonaUICommandList> PanelCommands;
			std::shared_ptr<FMonaUICommandList> TreeCommands;

			auto Button(const char* Label, const FMonaUICommand& Command) -> std::shared_ptr<MButton>
			{
				return MButton::Create(Label, [List = PanelCommands, Command] { List->TryExecuteAction(Command); });
			}

		private:
			auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override
			{
				auto Target = Tree.lock();
				return Target && Target->HasFocus() ? TreeCommands : PanelCommands;
			}
		};
	}

	struct FMonaWorldOutliner::FView : std::enable_shared_from_this<FView>
	{
		FWorldOutlinerHierarchy Hierarchy;
		std::shared_ptr<FWorldOutlinerTreeSelection> Selection;
		std::shared_ptr<FWorldOutlinerTreeDragDrop> DragDrop;
		std::shared_ptr<MTreeView> Tree;
		std::shared_ptr<MEditableText> Search = std::make_shared<MEditableText>("", MEditableText::FCommit{});
		std::shared_ptr<MLabel> Status = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
		std::shared_ptr<MButton> ToggleVisibility, Clear;
		std::shared_ptr<MMenuAnchor> Options;
		bool RulesEditable = false;
		std::optional<FLevelRenameTarget> PendingRename;
		std::weak_ptr<MOutlinerRow> EditingRow;
		std::shared_ptr<MRenameEntry> Entry = std::make_shared<MRenameEntry>();
		std::string RenameError;
		std::shared_ptr<MLabel> Empty = std::make_shared<MLabel>("");
		std::string LevelName;
		std::weak_ptr<const FMonaTreeItemsSource> Previous;

		std::shared_ptr<MOutlinerRoot> Root;
		std::shared_ptr<MModalLayer> Menu = std::make_shared<MModalLayer>();
		FOutlinerActorTargets Targets;
		std::weak_ptr<MEditableText> TypeSearch;
		std::vector<std::pair<std::string, std::weak_ptr<MButton>>> TypeButtons;

		auto CancelButton() -> std::shared_ptr<MButton>
		{
			return MButton::Create("Cancel", [Weak = weak_from_this()] {
				if (auto Self = Weak.lock()) Self->Menu->Close();
			});
		}

		auto AskDelete(FMonaWorldOutliner& Owner) -> void
		{
			Targets = FOutlinerActorTargets::Capture(Owner.Context);
			const auto& Actors = Targets.Actors;
			if (Actors.empty() || !Targets.Matches(Owner.Context)) return;
			auto Box = std::make_shared<MVerticalBox>();
			Box->AddChild(std::make_shared<MLabel>(std::format("Delete {} actor(s)?", Actors.size()), &FMonaStyles::Heading));
			auto Names = std::make_shared<MScrollBox>();
			for (size_t I = 0; I < std::min<size_t>(Actors.size(), 5); ++I)
				Names->AddChild(std::make_shared<MLabel>(Actors[I].ResolveObjectPtr()->GetActorLabel()));
			if (Actors.size() > 5) Names->AddChild(std::make_shared<MLabel>(std::format("... and {} more", Actors.size() - 5)));
			Box->AddChild(Names, FMonaBoxSize::Fill());
			Box->AddChild(std::make_shared<MLabel>("This action can be undone."));
			auto Actions = std::make_shared<MHorizontalBox>();
			auto Cancel = CancelButton();
			Actions->AddChild(Cancel, FMonaBoxSize::Fill());
			Actions->AddChild(MButton::Create("Delete", [Weak = weak_from_this(), &Owner] {
				if (auto Self = Weak.lock())
				{
					Self->Menu->Close();
					if (auto Set = Owner.Commands.lock()) Set->ConfirmDelete(Owner.Context, Self->Targets);
				}
			}), FMonaBoxSize::Fill());
			Box->AddChild(Actions);
			Menu->Open(Box, Cancel, Root, Tree);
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
			const FMonaListItemId Id{Folder ? Hierarchy.FindFolderId(*Folder)
				: Hierarchy.FindId(std::get<TObjectKey<AActor>>(Target.Item).ResolveObjectPtr())};
			if (!Id.Value) return;
			for (const auto& Widget : Tree->GetRealizedRows())
			{
				auto Row = std::static_pointer_cast<MOutlinerRow>(Widget);
				if (Row->GetItemId() != Id) continue;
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
			-> std::shared_ptr<FMonaMenu>
		{
			auto Rules = std::make_shared<FMonaMenu>();
			Rules->Count = N;
			Rules->Query = [Binding = DragDrop, Field, Names](size_t I) {
				return FMonaMenuEntry{Names[I], {}, true, static_cast<size_t>((*Binding).*Field) == I};
			};
			Rules->Select = [Weak = weak_from_this(), Field](size_t I) {
				if (auto View = Weak.lock(); View && View->RulesEditable)
					(*View->DragDrop).*Field = static_cast<TRule>(I);
			};
			return Rules;
		}

		auto BuildOptions(const FLevelEditorCommands& Commands) -> std::shared_ptr<MMenuAnchor>
		{
			using FDrop = FWorldOutlinerTreeDragDrop;
			auto Attach = RuleMenu(&FDrop::AttachmentRule, FDrop::AttachNames);
			auto Detach = RuleMenu(&FDrop::DetachmentRule, FDrop::DetachNames);
			const std::array Actions{Commands.ExpandAll, Commands.CollapseAll, Commands.ShowAll};
			static constexpr std::array Labels{"Expand all", "Collapse all", "Show all", "Attach", "Detach"};
			auto List = Root->TreeCommands;
			return MMenuAnchor::CreateMenu("Options", Labels.size(), [Weak = weak_from_this(), List, Actions, Attach, Detach](size_t I) {
				if (I < Actions.size()) return FMonaMenuEntry{Labels[I], {}, List->CanExecuteAction(Actions[I])};
				auto View = Weak.lock();
				return FMonaMenuEntry{Labels[I], {}, View && View->RulesEditable, false, I == Actions.size() ? Attach : Detach};
			}, [List, Actions](size_t I) {
				if (I < Actions.size()) List->TryExecuteAction(Actions[I]);
			});
		}

		auto OpenMenu(FMonaWorldOutliner& Owner, FMonaListItemId Item, FVector2f Point) -> void
		{
			auto Set = Owner.Commands.lock();
			auto& Context = Owner.Context;
			auto Current = [&] { return Selection->Current(*Tree, Context) && Set->CanEditLevel(Context, Context.GetLevel()); };
			if (!Set || !Current()) return;
			const auto Folder = Hierarchy.ResolveFolder(Item.Value);
			if (Owner.BeforeSelection && !Owner.BeforeSelection()) return;
			if (!Current() || !Selection->SelectContext(*Tree, Item) || !Current()) return;
			Targets = FOutlinerActorTargets::Capture(Context);
			auto Box = std::make_shared<MVerticalBox>();
			auto Weak = weak_from_this();
			auto Action = [&](const char* Name, FMonaUICommand Command) {
				auto Button = MButton::Create(Name, [Weak, &Owner, Command] {
					auto Self = Weak.lock();
					if (!Self) return;
					auto Commands = Owner.Commands.lock();
					if (!Commands || !Self->Targets.Matches(Owner.Context)) return Self->Menu->Close();
					if (Command != Commands->DeleteSelection) Self->Menu->Close();
					Self->Root->TreeCommands->TryExecuteAction(Command);
				});
				Button->SetEnabled(Root->TreeCommands->CanExecuteAction(Command));
				Box->AddChild(Button);
				return Button;
			};
			const auto Source = Folder ? FOutlinerRowKey{*Folder}
				: FOutlinerRowKey{TObjectKey<AActor>(Hierarchy.Resolve(Item.Value))};
			auto NewFolder = MButton::Create(Folder ? "New Folder" : "Create Folder from Selection", [Weak, &Owner, Source] {
				auto Self = Weak.lock();
				if (!Self) return;
				Self->Menu->Close();
				auto Commands = Owner.Commands.lock();
				if (!Commands || !Self->Targets.Matches(Owner.Context)) return;
				const auto Created = Commands->CreateFolder(Owner.Context, Self->Hierarchy, Self->Selection->GetRowSelection(), Source);
				if (Created.IsValid()) Self->StartRename(Owner.Context, Created);
			});
			auto Rename = MButton::Create("Rename", [Weak, &Owner, Source] {
				auto Self = Weak.lock();
				if (!Self) return;
				Self->Menu->Close();
				if (!Self->Targets.Matches(Owner.Context)) return;
				const auto& Rows = Self->Selection->GetRowSelection();
				if (const auto* Id = std::get_if<FGuid>(&Source))
				{
					if (Id->IsValid() ? Rows.GetSelectedFolder() != *Id : !Rows.IsLevelSelected()) return;
				}
				Self->StartRename(Owner.Context, Source);
			});
			std::shared_ptr<MWidget> Initial;
			if (Folder && Folder->IsValid())
			{
				Initial = NewFolder;
				Box->AddChild(NewFolder);
				Box->AddChild(Rename);
				Box->AddChild(MButton::Create("Delete Folder", [Weak, &Owner, Id = *Folder] {
					if (auto Self = Weak.lock())
					{
						Self->Menu->Close();
						if (auto Commands = Owner.Commands.lock())
							Commands->DeleteFolder(Owner.Context, Self->Targets.Level, Self->Selection->GetRowSelection(), Id);
					}
				}));
			}
			else if (Folder)
			{
				Box->AddChild(std::make_shared<MLabel>("Add Actor", &FMonaStyles::Heading));
				auto Filter = std::make_shared<MEditableText>("", MEditableText::FCommit{});
				Initial = Filter;
				TypeSearch = Filter;
				Box->AddChild(Filter);
				auto List = std::make_shared<MScrollBox>();
				TypeButtons.clear();
				for (const auto& Type : Set->ActorTypes({}))
				{
					auto Button = MButton::Create(Type.Label, [Weak, &Owner, Class = Type.Class] {
						if (auto Self = Weak.lock())
						{
							Self->Menu->Close();
							if (auto Commands = Owner.Commands.lock(); Commands && Self->Targets.Matches(Owner.Context))
								Commands->CreateActor(Owner.Context, Self->Targets.Level, Class);
						}
					});
					TypeButtons.emplace_back(Type.Label, Button);
					List->AddChild(Button);
				}
				Box->AddChild(List, FMonaBoxSize::Fill());
				Box->AddChild(NewFolder);
				Box->AddChild(Rename);
				Action("Paste", Set->Paste);
			}
			else
			{
				Initial = Action("Copy", Set->Copy);
				Box->AddChild(Rename);
				Action("Paste", Set->Paste);
				Action("Duplicate", Set->Duplicate);
				Box->AddChild(NewFolder);
				Action("Delete...", Set->DeleteSelection);
			}
			Box->AddChild(CancelButton());
			auto Size = std::make_shared<MSizeBox>();
			Size->SetConstraints({.Override = Folder ? 220.f : 260.f}, {.Limits = {0.f, 320.f}});
			Size->SetContent(Box);
			Menu->Open(Size, Initial, Root, Tree, Point);
		}

		auto Build(FMonaWorldOutliner& Owner, const FLevelEditorCommands& Commands) -> std::shared_ptr<MWidget>
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MOutlinerRoot>(Commands.WorkspaceCommands);
			Tree = std::make_shared<MTreeView>(28.f, nullptr, [Weak, &Owner](FMonaListItemId Id, std::shared_ptr<MWidget> Recycled)
				-> std::shared_ptr<MWidget> {
				auto Self = Weak.lock();
				if (!Self) return {};
				auto Row = std::static_pointer_cast<MOutlinerRow>(Recycled);
				if (!Row)
				{
					Row = std::make_shared<MOutlinerRow>();
					Row->Build([Weak, &Owner](FMonaListItemId Item) {
						auto View = Weak.lock();
						auto Set = Owner.Commands.lock();
						if (!View || !Set || !View->Selection->Current(*View->Tree, Owner.Context)) return;
						if (auto* Actor = View->Hierarchy.Resolve(Item.Value))
							Set->ToggleActorVisibility(Owner.Context, *Actor);
					});
					Row->OpenMenu = [Weak, &Owner](FMonaListItemId Item, FVector2f Point) {
						if (auto View = Weak.lock()) View->OpenMenu(Owner, Item, Point);
					};
				}
				Row->Bind(Self->Hierarchy, Id, Self->LevelName);
				return Row;
			});
			Tree->SetSelectAllCommand(Commands.SelectAll);
			Selection = FWorldOutlinerTreeSelection::Bind(*Tree, Owner.Context, Hierarchy, Owner.BeforeSelection);
			Tree->SetOnMouseButtonDoubleClick([Weak, &Owner](FMonaListItemId Item) {
				auto Self = Weak.lock();
				if (!Self || !Self->Selection->Current(*Self->Tree, Owner.Context)) return;
				if (Self->Hierarchy.ResolveFolder(Item.Value))
				{
					Self->Tree->ExpandFromInput(Item, !Self->Tree->IsItemExpanded(Item));
					return;
				}
				auto* Actor = Self->Hierarchy.Resolve(Item.Value);
				if (auto Set = Owner.Commands.lock(); Set && Actor && Actor == Owner.Context.GetPrimarySelectedActor())
					Self->Root->TreeCommands->TryExecuteAction(Set->FocusSelection);
			});
			DragDrop = FWorldOutlinerTreeDragDrop::Bind(*Tree, Owner.Context, Hierarchy);
			DragDrop->BeforeDrop = Commands.BeforeEdit;
			Root->Tree = Tree;
			Root->PanelCommands->MapAction(Commands.Search, {[Weak] {
				if (auto Self = Weak.lock()) Self->Search->RequestFocus();
			}});
			Root->PanelCommands->MapAction(Commands.ClearFilter, {[Weak] {
				if (auto Self = Weak.lock()) Self->Search->SetText("");
			}});
			// Import only tree commands. Text editing retains its own shortcuts.
			Root->TreeCommands->MapAction(Commands.FocusSelection, {
				[Weak, &Owner] {
					auto Self = Weak.lock();
					auto List = Owner.Commands.lock();
					if (!Self || !List) return;
					const auto Id = Self->Hierarchy.FindId(Owner.Context.GetPrimarySelectedActor());
					if (List->Viewport.TryExecuteAction(List->FocusSelection)) Self->Tree->RequestRevealItem({Id});
				},
				[Weak, &Owner] {
					auto Self = Weak.lock();
					if (!Self || !Self->Selection->Current(*Self->Tree, Owner.Context)) return false;
					auto List = Owner.Commands.lock();
					return List && List->Viewport.CanExecuteAction(List->FocusSelection)
						&& Self->Hierarchy.FindId(Owner.Context.GetPrimarySelectedActor());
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
			auto Filter = std::make_shared<MHorizontalBox>();
			Search->SetName("Search Outliner");
			Search->SetToolTipText("Search actors and folders");
			Filter->AddChild(std::make_shared<MImage>(EditorIcon(EEditorIcon::Search)), {},
				{.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center});
			Filter->AddChild(Search, FMonaBoxSize::Fill());
			Clear = Root->Button("", Commands.ClearFilter);
			Clear->SetContent(std::make_shared<MImage>(EditorIcon(EEditorIcon::Close)),
				{.Padding = {5, 0, 5, 0}, .Vertical = EMonaAlign::Center});
			Clear->SetName("Clear filter");
			Clear->SetToolTipText("Clear filter");
			Clear->SetStyleRole(&FMonaStyles::Tool);
			Filter->AddChild(Clear);
			Options = BuildOptions(Commands);
			Options->SetToolTipText("Expansion, visibility and drag rules");
			Filter->AddChild(Options, {}, {.Padding = {4, 0, 0, 0}});
			Root->AddChild(Filter, {}, {.Padding = {6, 3, 6, 3}});
			Root->AddChild(Empty, {}, {.Padding = {8, 0, 8, 0}});
			Root->AddChild(MTableView::Create(Tree), FMonaBoxSize::Fill());
			auto Footer = std::make_shared<MHorizontalBox>();
			Footer->AddChild(Status, FMonaBoxSize::Fill());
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
			ToggleVisibility = MButton::Create("Hide selected", [Weak, Command = Commands.ToggleVisibility] {
				if (auto Self = Weak.lock())
				{
					Self->Root->TreeCommands->TryExecuteAction(Command);
					Self->Tree->RequestFocus();
				}
			});
			ToggleVisibility->SetStyleRole(&FMonaStyles::Tool);
			Footer->AddChild(ToggleVisibility, {}, {.Padding = {4, 0, 0, 0}});
			Root->AddChild(Footer, {}, {.Padding = {6, 2, 6, 2}});
			auto Overlay = std::make_shared<MOverlay>();
			Overlay->AddChild(Root);
			Overlay->AddChild(Menu, 1);
			return Overlay;
		}

		auto Refresh(FLevelEditorContext& Context, const FLevelEditorCommands& Commands) -> void
		{
			if (Menu->IsCollapsed())
			{
				Targets = {};
				TypeButtons.clear();
			}
			else if (!Targets.Matches(Context)) Menu->Close();
			else if (auto Filter = TypeSearch.lock())
			{
				const auto Query = Filter->IsEditingText() ? Filter->GetDraft() : std::string_view(Filter->GetText());
				for (const auto& [Name, Weak] : TypeButtons)
					if (auto Button = Weak.lock()) Button->SetCollapsed(!StringUtils::ContainsInsensitive(Name, Query));
			}
			// Enter and Escape finish a draft. Pointer transfers and native focus loss already chose a destination.
			if (Search->HasFocus() && !Search->IsEditingText()) Tree->RequestFocus();
			auto* Level = Context.GetLevel();
			const auto Change = Hierarchy.Refresh(Level);
			Hierarchy.SetFilter(Search->IsEditingText() ? Search->GetDraft() : std::string_view(Search->GetText()));
			auto Name = LevelDisplayName(Level);
			const bool Rebind = Change != FWorldOutlinerHierarchy::ERefresh::None || Name != LevelName;
			LevelName = std::move(Name);
			Hierarchy.RequestTreeRefresh(*Tree);
			Selection->SynchronizeIfNeeded(*Tree);
			// A label or visibility edit can leave both the order and all mounted row IDs intact.
			for (const auto& Widget : Tree->GetRealizedRows())
			{
				auto& Row = static_cast<MOutlinerRow&>(*Widget);
				if (auto Id = Row.GetItemId())
				{
					if (Rebind) Row.Bind(Hierarchy, *Id, LevelName);
					else Row.UpdateVisibility(Hierarchy.Resolve(Id->Value));
				}
			}
			const auto Source = Hierarchy.GetTreeSource();
			if (Previous.lock() != Source)
			{
				Previous = Source;
				const auto Info = Level ? Source->GetInfo(Source->GetRoots().front()) : std::nullopt;
				Empty->SetCollapsed(Info && Info->bHasChildren);
				Empty->SetText(!Level ? "No level is open." : Hierarchy.GetModel().GetFilter().empty()
					? "This level is empty." : "No matching actors or folders.");
			}
			const bool Editable = Commands.CanEditLevel(Context, Level);
			RefreshRename(Context);
			Clear->SetCollapsed(Hierarchy.GetModel().GetFilter().empty());
			RulesEditable = Editable;
			Options->RefreshMenu();
			ToggleVisibility->SetCollapsed(Context.GetSelectedActors().empty() || Entry->IsMounted());
			ToggleVisibility->SetEnabled(Commands.Outliner.CanExecuteAction(Commands.ToggleVisibility));
			ToggleVisibility->SetText(Commands.IsSelectionHidden(Context) ? "Show selected" : "Hide selected");
			if (Entry->IsMounted()) Status->SetText(RenameError.empty() ? Entry->Target.Title() : RenameError);
			else Status->SetText(std::format("{}{} actors · {} selected", Editable ? "" : "Read only · ",
				Level ? Level->GetActors().size() : 0, Context.GetSelectedActors().size()));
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

	auto FMonaWorldOutliner::Attach(const std::shared_ptr<MWindow>& Panel) -> bool
	{
		if (!Panel || !Panel->IsRetainedSurface() || View || !Content()) return false;
		if (!Panel->SetContent(Body))
		{
			Close();
			return false;
		}
		Window = Panel;
		if (Panel->GetNativeWindow())
			Mona::FMonaApplication::Get().SetSurfaceDefaultFocus(Panel, View->Tree);
		else View->Tree->RequestFocus();
		Panel->SetCloseRequestHandler([Weak = weak_from_this()] {
			if (auto Owner = Weak.lock()) Owner->Close();
		});
		return true;
	}

	auto FMonaWorldOutliner::IsOpen() const -> bool { return View != nullptr; }

	auto FMonaWorldOutliner::Refresh() -> void
	{
		if (!View) return;
		auto Set = Commands.lock();
		if (!Set) return Close();
		if (!Body->IsMounted()) return;
		View->Refresh(Context, *Set);
	}

	auto FMonaWorldOutliner::Close() -> void
	{
		View.reset();
		Body.reset();
		auto Panel = Window.lock();
		Window.reset();
		if (!Panel) return;
		Panel->SetCloseRequestHandler({});
		Panel->SetContent(nullptr);
		if (Panel->GetNativeWindow() && Panel->IsRetainedSurface()) Panel->RequestDestroyWindow();
	}

	auto FMonaWorldOutliner::GetTree() const -> std::shared_ptr<MTreeView> { return View ? View->Tree : nullptr; }
	auto FMonaWorldOutliner::GetSearch() const -> std::shared_ptr<MEditableText> { return View ? View->Search : nullptr; }
}

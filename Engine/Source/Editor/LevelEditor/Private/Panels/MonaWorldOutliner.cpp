#include "Panels/MonaWorldOutliner.h"
#include "Workspace/LevelEditorCommands.h"

#include "Application/MonaApplication.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Logging/LogMacros.h"
#include "Panels/MonaPanelWindow.h"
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
		auto ActorMark(AActor* Actor) -> const char*
		{
			switch (ClassifyWorldOutlinerActorIcon(Actor))
			{
			case EWorldOutlinerIcon::Camera: return "◉";
			case EWorldOutlinerIcon::DirectionalLight: return "☀";
			case EWorldOutlinerIcon::StaticMesh: return "◆";
			case EWorldOutlinerIcon::PlayerStart: return "⚑";
			default: return "●";
			}
		}

		class MOutlinerRow final : public MTableRow
		{
		public:
			auto Build() -> void
			{
				auto Content = std::make_shared<MHorizontalBox>();
				Content->AddChild(std::make_shared<MTreeExpander>());
				Content->AddChild(Mark, {.Limits = {24.f, 24.f}});
				Content->AddChild(Name, FMonaBoxSize::Fill());
				Content->AddChild(Type, {.Limits = {116.f, 116.f}});
				SetContent(Content, {.Padding = {6, 0, 8, 0}});
			}

			auto Bind(const FWorldOutlinerHierarchy& Source, FMonaListItemId Id, const std::string& LevelName) -> void
			{
				auto* Actor = Source.Resolve(Id.Value);
				const auto Folder = Source.ResolveFolder(Id.Value);
				const auto& Model = Source.GetModel();
				const auto Index = Folder ? Model.FindIndex(*Folder) : Model.FindIndex(Id.Value);
				const bool IsLevel = Folder && !Folder->IsValid();
				const auto* Node = Index == Model.InvalidNodeIndex ? nullptr : &Model.GetNodes()[Index];
				Mark->SetText(IsLevel ? "▣" : Folder ? "▰" : ActorMark(Actor));
				Name->SetText(IsLevel ? LevelName : Node ? Node->Name : "");
				Type->SetText(IsLevel ? "Level" : Node ? Node->TypeLabel : "");
				UpdateVisibility(Actor);
			}

			auto UpdateVisibility(const AActor* Actor) -> void
			{
				Name->SetEnabled(!Actor || !Actor->IsHidden());
				Mark->SetEnabled(Name->IsEnabled());
			}

		private:
			std::shared_ptr<MLabel> Mark = std::make_shared<MLabel>("",
				FMonaLabelStyle{.Text = {.Foreground = 0xffe6c087}, .Padding = 3});
			std::shared_ptr<MLabel> Name = std::make_shared<MLabel>("", FMonaLabelStyle{.Padding = 3});
			std::shared_ptr<MLabel> Type = std::make_shared<MLabel>("",
				FMonaLabelStyle{.Text = {.Foreground = 0xffb7afa7}, .Padding = 3});
		};

		class MOutlinerRoot final : public MVerticalBox
		{
		public:
			std::weak_ptr<MTreeView> Tree;
			std::shared_ptr<FMonaUICommandList> PanelCommands = std::make_shared<FMonaUICommandList>();
			FMonaUICommandList TreeCommands{PanelCommands};

			auto Button(const char* Label, const FMonaUICommand& Command) -> std::shared_ptr<MButton>
			{
				return MButton::Create(Label, [List = PanelCommands, Command] { List->TryExecuteAction(Command); });
			}

		private:
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type != EMonaInput::KeyDown) return {};
				auto Target = Tree.lock();
				const auto& List = Target && Target->HasFocus() ? TreeCommands : *PanelCommands;
				return {List.ProcessCommandBindings({Event.Key, Event.Mods}, Event.bRepeat)};
			}
		};
	}

	struct FMonaWorldOutliner::FView : std::enable_shared_from_this<FView>
	{
		FWorldOutlinerHierarchy Hierarchy;
		std::shared_ptr<FWorldOutlinerTreeSelection> Selection;
		std::shared_ptr<FWorldOutlinerTreeDragDrop> DragSource;
		std::shared_ptr<MTreeView> Tree;
		std::shared_ptr<MEditableText> Search = std::make_shared<MEditableText>("", MEditableText::FCommit{});
		std::shared_ptr<MLabel> Status = std::make_shared<MLabel>("", &FMonaStyles::Caption);
		std::shared_ptr<MLabel> Empty = std::make_shared<MLabel>("");
		std::string LevelName;
		std::weak_ptr<const FMonaTreeItemsSource> Previous;

		auto Build(FMonaWorldOutliner& Owner, const FLevelEditorCommands& Commands) -> std::shared_ptr<MWidget>
		{
			const auto Weak = weak_from_this();
			Tree = std::make_shared<MTreeView>(28.f, nullptr, [Weak](FMonaListItemId Id, std::shared_ptr<MWidget> Recycled)
				-> std::shared_ptr<MWidget> {
				auto Self = Weak.lock();
				if (!Self) return {};
				auto Row = std::static_pointer_cast<MOutlinerRow>(Recycled);
				if (!Row)
				{
					Row = std::make_shared<MOutlinerRow>();
					Row->Build();
				}
				Row->Bind(Self->Hierarchy, Id, Self->LevelName);
				return Row;
			});
			Tree->SetSelectAllCommand(Commands.SelectAll);
			Selection = FWorldOutlinerTreeSelection::Bind(*Tree, Owner.Context, Hierarchy, Owner.BeforeSelection);
			DragSource = FWorldOutlinerTreeDragDrop::Bind(*Tree, Owner.Context, Hierarchy, FWorldOutlinerTreeDragDrop::EAccess::SourceOnly);
			auto Root = std::make_shared<MOutlinerRoot>();
			Root->Tree = Tree;
			Root->PanelCommands->MapAction(Commands.Search, {[Weak] {
				if (auto Self = Weak.lock()) Self->Search->RequestFocus();
			}});
			Root->PanelCommands->MapAction(Commands.ClearFilter, {[Weak] {
				if (auto Self = Weak.lock()) Self->Search->SetText("");
			}});
			// Only import framing from the workspace. Editing commands must not leak into this read-only view.
			Root->TreeCommands.MapAction(Commands.FocusSelection, {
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
			auto Toolbar = std::make_shared<MHorizontalBox>();
			Toolbar->AddChild(std::make_shared<MLabel>("World Outliner", &FMonaStyles::Heading), FMonaBoxSize::Fill());
			for (bool Expand : {true, false})
			{
				const auto& Command = Expand ? Commands.ExpandAll : Commands.CollapseAll;
				Root->PanelCommands->MapAction(Command, {[Weak, Expand] {
					if (auto Self = Weak.lock()) Self->Hierarchy.SetAllExpanded(Expand);
				}});
				Toolbar->AddChild(Root->Button(Expand ? "Expand all" : "Collapse all", Command), {}, {.Padding = {4, 0, 0, 0}});
			}
			Root->AddChild(Toolbar, {}, {.Padding = {8, 8, 8, 4}});
			auto Filter = std::make_shared<MHorizontalBox>();
			Filter->AddChild(std::make_shared<MLabel>("Search"));
			Filter->AddChild(Search, FMonaBoxSize::Fill());
			Filter->AddChild(Root->Button("Clear", Commands.ClearFilter), {}, {.Padding = {4, 0, 0, 0}});
			Root->AddChild(Filter, {}, {.Padding = {8, 4, 8, 8}});
			Root->AddChild(Empty, {}, {.Padding = {8, 0, 8, 0}});
			Root->AddChild(MTableView::Create(Tree), FMonaBoxSize::Fill());
			Root->AddChild(Status, {}, {.Padding = {8, 4, 8, 4}});
			return Root;
		}

		auto Refresh(FLevelEditorContext& Context) -> void
		{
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
			Status->SetText(std::format("{}    |    {} actors    ·    {} selected", Context.IsReadOnly() ? "Runtime · Read only" : "Read only",
				Level ? Level->GetActors().size() : 0, Context.GetSelectedActors().size()));
		}
	};

	FMonaWorldOutliner::~FMonaWorldOutliner() { Close(); }

	auto FMonaWorldOutliner::Open() -> void
	{
		if (auto Panel = Window.lock(); Panel && Panel->IsRetainedSurface())
		{
			if (Panel->IsMinimized()) Panel->RestoreWindow();
			if (auto Native = Panel->GetNativeWindow()) Native->Focus();
			return;
		}
		Close();
		auto Panel = CreateMonaPanelWindow("Mona World Outliner", {480, 720});
		if (!Panel || !Attach(Panel))
		{
			if (Panel) Panel->RequestDestroyWindow();
			Context.SetError("Could not open the Mona World Outliner.");
			return;
		}
		DURIN_INFO("Mona World Outliner opened with {} actors", Context.GetLevel() ? Context.GetLevel()->GetActors().size() : 0);
	}

	auto FMonaWorldOutliner::Attach(const std::shared_ptr<MWindow>& Panel) -> bool
	{
		auto Set = Commands.lock();
		if (!Set || !Panel || !Panel->IsRetainedSurface() || View) return false;
		auto Next = std::make_shared<FView>();
		if (!Panel->SetContent(Next->Build(*this, *Set))) return false;
		Window = Panel;
		View = std::move(Next);
		if (Panel->GetNativeWindow())
			Mona::FMonaApplication::Get().SetSurfaceDefaultFocus(Panel, View->Tree);
		else View->Tree->RequestFocus();
		Panel->SetCloseRequestHandler([Weak = weak_from_this()] {
			if (auto Owner = Weak.lock()) Owner->Close();
		});
		Refresh();
		return true;
	}

	auto FMonaWorldOutliner::IsOpen() const -> bool { return View != nullptr; }

	auto FMonaWorldOutliner::Refresh() -> void
	{
		if (!View) return;
		auto Panel = Window.lock();
		if (!Panel || !Panel->IsRetainedSurface()) return Close();
		View->Refresh(Context);
	}

	auto FMonaWorldOutliner::Close() -> void
	{
		View.reset();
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

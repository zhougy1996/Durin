#include "Docking/MDockingArea.h"

#include "Docking/MTabWell.h"
#include "Widgets/MControls.h"
#include "Widgets/MSplitter.h"

namespace Durin
{
	namespace
	{
		using namespace Dock;
		using FDrop = MDockingArea::FDrop;

		class FTabDrag final : public FMonaDragDropOperation
		{
		public:
			FKey Key;
			FDrop Send;
			std::function<bool()> Current;

			auto OnDrop(EMonaDropResult Result, const FMonaInput& Pointer) -> void override
			{
				// An unhandled drop over a widget isn't a request for a new window.
				if (Result == EMonaDropResult::Rejected && Pointer.bPointerOccluded && Pointer.DesktopPosition && Current())
					Send({EAction::Float, Key}, *Pointer.DesktopPosition);
			}
		};

		class MDockTabButton final : public MTabButton
		{
		public:
			using MTabButton::MTabButton;
			FKey Key;
			FDrop Drop;
			std::function<bool()> Current;

		private:
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type == EMonaInput::DragDetected && Drop && Current())
				{
					auto Drag = std::make_shared<FTabDrag>();
					Drag->Key = Key;
					Drag->Send = Drop;
					Drag->Current = Current;
					return {.bHandled = true, .DragDrop = Drag};
				}
				auto Reply = MPressable::OnInput(Event);
				Reply.bDetectDrag = Drop && Event.Type == EMonaInput::Down && Reply.bHandled;
				return Reply;
			}
		};

		class MDockTab final : public MTab
		{
		public:
			struct FKeyHash
			{
				auto operator()(const FKey& Key) const -> size_t
				{
					const std::hash<std::string> Hash{};
					return Hash(Key.Panel) ^ (Hash(Key.Instance) << 1);
				}
			};
			FKey Key;
			auto Initialize(const std::shared_ptr<MDockTabButton>& Select, const std::shared_ptr<MTabCloseButton>& Close) -> void
			{
				Key = Select->Key;
				SetButtons(Select, Close);
			}
		};

		// Slots may exchange bodies across native windows. Stage only ownership
		// changes; leave unaffected branches mounted through publication and rollback.
		struct FDockTransfer
		{
			struct FChange
			{
				MSizeBox* Slot;
				std::shared_ptr<MWidget> Before, After;
			};
			std::vector<FChange> Changes;
			std::vector<std::function<void()>> Commit;

			auto Replace(MSizeBox& Slot, std::shared_ptr<MWidget> Before, std::shared_ptr<MWidget> After) -> void
			{
				if (Before != After) Changes.push_back({&Slot, std::move(Before), std::move(After)});
			}

			auto Apply(const std::function<bool()>& Publish) -> bool
			{
				for (const auto& Change : Changes)
					if (Change.Before) Change.Slot->SetContent(nullptr);
				if (std::ranges::all_of(Changes, [](const FChange& Change) {
					return !Change.After || Change.Slot->SetContent(Change.After);
				}) && (!Publish || Publish()))
				{
					for (auto& Finish : Commit) Finish();
					return true;
				}
				for (const auto& Change : Changes)
					if (Change.After && Change.After->GetParent().get() == Change.Slot) Change.Slot->SetContent(nullptr);
				for (const auto& Change : Changes)
					if (Change.Before) Change.Slot->SetContent(Change.Before);
				return false;
			}
		};

		// One drop path per stack. A tab half selects insertion order. Body edges
		// split, the center stacks. Paint and commit use the same hit calculation.
		class MDockStack final : public TMonaStyled<MCompoundWidget, &FMonaStyles::Dock>
		{
			auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

		public:
			std::shared_ptr<TTabWell<MDockTab>> Well = std::make_shared<TTabWell<MDockTab>>();
			std::shared_ptr<MSizeBox> Content = std::make_shared<MSizeBox>();
			std::shared_ptr<MWidget> Body;
			FDrop Drop;

			auto Initialize(FDrop OnDropTab) -> void
			{
				Drop = std::move(OnDropTab);
				auto Box = std::make_shared<MVerticalBox>();
				Box->AddChild(Well);
				Box->AddChild(Content, FMonaBoxSize::Fill());
				ReplaceContent(Box);
			}
			auto Prepare(FDockTransfer& Tx, const FNode& Node, const MDockingArea::FResolve& Resolve,
				const auto& CreateTab) -> bool
			{
				const bool SameTabs = std::ranges::equal(Well->GetTabs(), Node.Tabs, {}, &MDockTab::Key);
				if (SameTabs && Well->GetForegroundTab() && Selected() == Node.Selected) return true;
				std::vector<std::shared_ptr<MDockTab>> Tabs;
				if (!SameTabs)
					Tabs = Well->PrepareTabs(Node.Tabs, CreateTab);
				const auto& Ordered = SameTabs ? Well->GetTabs() : Tabs;
				const auto It = std::ranges::find(Ordered, Node.Selected, &MDockTab::Key);
				if (It == Ordered.end()) return false;
				auto Foreground = *It;
				auto NextBody = Foreground == Well->GetForegroundTab() ? Body : Resolve(Node.Selected);
				if (!NextBody) return false;
				Tx.Replace(*Content, Body, NextBody);
				Tx.Commit.emplace_back([this, SameTabs, Tabs = std::move(Tabs), Foreground, NextBody]() mutable {
					const bool RestoreFocus = !SameTabs && Well->SetTabs(std::move(Tabs));
					Well->BringTabToFront(Foreground);
					Body = NextBody;
					if (RestoreFocus) Foreground->Button->RequestFocus();
				});
				return true;
			}

			auto Selected() const -> const FKey& { return Well->GetForegroundTab()->Key; }

		private:
			FMonaDockStyle Style;
			enum class EFeedback { Invalid, Insert, Area } Feedback = EFeedback::Invalid;
			FMonaRect Preview{};
			auto ApplyStyle(const FMonaDockStyle& Next) -> void override
			{
				if (Style == Next) return;
				Style = Next;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Style.Body.Paint(Out, Bounds, Clip);
				Style.Well.Paint(Out, Well->GetArrangedGeometry().Bounds, Clip);
			}
			auto Resolve(const FMonaDragDropEvent& Event) -> std::optional<FEdit>
			{
				Feedback = EFeedback::Invalid;
				Preview = Event.Pointer.Geometry.Bounds;
				const auto Drag = std::dynamic_pointer_cast<FTabDrag>(Event.Operation);
				const auto& SelectedKey = Selected();
				if (!Drop || !Drag || !Drag->Current() || Drag->Key.Scope != SelectedKey.Scope
					|| !Event.Pointer.DesktopPosition || Event.Pointer.bPointerOccluded) return {};
				const auto Point = Event.Pointer.Position;
				const auto& Geometry = Event.Pointer.Geometry;
				if (!Geometry.Clip.Contains(Point)) return {};
				FEdit Edit{EAction::Move, Drag->Key, SelectedKey};
				for (const auto& Tab : Well->GetTabs())
				{
					const auto Rect = Tab->GetArrangedGeometry().Clip;
					if (!Rect.Contains(Point)) continue;
					if (Tab->Key == Drag->Key) return {};
					Edit.Target = Tab->Key;
					Edit.bBefore = Point.x < (Rect.Min.x + Rect.Max.x) * .5f;
					Preview = Rect;
					Feedback = EFeedback::Insert;
					if (Edit.bBefore) Preview.Max.x = Rect.Min.x + Style.Insertion.Size.x;
					else Preview.Min.x = Rect.Max.x - Style.Insertion.Size.x;
					return Edit;
				}
				if (SelectedKey == Drag->Key) return {};
				Feedback = EFeedback::Area;
				const auto Size = Geometry.GetLocalSize();
				const auto UV = Geometry.SurfaceToLocal(Point) / Size;
				const float X = std::min(UV.x, 1 - UV.x), Y = std::min(UV.y, 1 - UV.y);
				if (std::min(X, Y) < .22f)
				{
					Edit.Action = EAction::Split;
					Edit.Axis = X < Y ? EKind::Horizontal : EKind::Vertical;
					Edit.bBefore = (X < Y ? UV.x : UV.y) < .5f;
					const FVector2f Half = X < Y ? FVector2f(Size.x / 2, 0) : FVector2f(0, Size.y / 2);
					if (Edit.bBefore) Preview.Max -= Half;
					else Preview.Min += Half;
				}
				return Edit;
			}
			auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override
			{
				if (!Drop || !std::dynamic_pointer_cast<FTabDrag>(Event.Operation)) return false;
				Resolve(Event);
				return true;
			}
			auto OnDrop(const FMonaDragDropEvent& Event) -> bool override
			{
				auto Edit = Resolve(Event);
				if (!Edit) return false;
				Drop(*Edit, *Event.Pointer.DesktopPosition);
				return true;
			}
			auto OnPaintDragOver(FMonaWindowElementList& Out, FMonaRect, FMonaRect Clip) const -> void override
			{
				const auto& Brush = Feedback == EFeedback::Insert ? Style.Insertion
					: Feedback == EFeedback::Area ? Style.Preview : Style.Invalid;
				Brush.Paint(Out, Preview, Clip);
			}
		};

		struct FBranch
		{
			std::shared_ptr<MDockStack> Stack;
			std::shared_ptr<MSplitter> Split;
			EKind Kind = EKind::Stack;
			std::array<std::shared_ptr<MSizeBox>, 2> Slots;
			std::array<std::shared_ptr<FBranch>, 2> Children;

			auto Widget() const -> std::shared_ptr<MWidget>
			{
				if (Stack) return Stack;
				return Split;
			}
			auto Anchor() const -> const FKey& { return Stack ? Stack->Selected() : Children[1]->Anchor(); }
		};
	}

	struct MDockingArea::FState : std::enable_shared_from_this<FState>
	{
		std::string Scope;
		std::vector<Dock::FPanel> Panels;
		FResolve Resolve, MakeTabContent;
		FRequest Request;
		FDrop Drop;
		std::shared_ptr<FBranch> Root;
		std::vector<std::shared_ptr<MDockStack>> Stacks;

		auto FindStack(const FKey& Key) const -> std::shared_ptr<MDockStack>
		{
			for (const auto& Stack : Stacks)
				if (Stack->Selected() == Key) return Stack;
			return {};
		}

		auto MakeTab(const std::shared_ptr<MDockStack>& Stack, const FKey& Key) -> std::shared_ptr<MDockTab>
		{
			const auto Panel = std::ranges::find(Panels, Key.Panel, &FPanel::Id);
			if (Panel == Panels.end() || Key.Scope != Scope || !Panel->Accepts(Key)) return {};
			auto Tab = std::make_shared<MDockTab>();
			auto Current = [Weak = weak_from_this(), Owner = std::weak_ptr(Stack), Item = std::weak_ptr(Tab)] {
				auto Self = Weak.lock();
				auto Parent = Owner.lock();
				auto Row = Item.lock();
				return Self && Parent && Row && std::ranges::contains(Self->Stacks, Parent)
					&& Row->GetParent() == Parent->Well;
			};
			auto Send = [Weak = weak_from_this(), Current, Key](EAction Action) {
				if (auto Self = Weak.lock(); Self && Self->Request && Current()) Self->Request({Action, Key});
			};
			auto Button = std::make_shared<MDockTabButton>([Send] { Send(EAction::Focus); });
			Button->Key = Key;
			Button->Stack = Stack;
			Button->Drop = Drop;
			Button->Current = Current;
			auto Caption = MakeTabContent ? MakeTabContent(Key) : nullptr;
			if (!Caption) Caption = std::make_shared<MLabel>(Key.Panel);
			if (!Button->SetContent(Caption, {.Padding = {7, 1, 7, 1}, .Vertical = EMonaAlign::Center})) return {};
			std::shared_ptr<MTabCloseButton> Close;
			if (!Panel->bRequired)
			{
				Close = std::make_shared<MTabCloseButton>([Send] { Send(EAction::Hide); });
				Close->SetName(FName(std::format("Close {}", Key.Panel)));
			}
			Tab->Initialize(Button, Close);
			return Tab;
		}

		auto MakeSplit(const FNode& Node) -> std::shared_ptr<FBranch>
		{
			auto Branch = std::make_shared<FBranch>();
			Branch->Kind = Node.Kind;
			for (auto& Slot : Branch->Slots) Slot = std::make_shared<MSizeBox>();
			const auto Axis = Node.Kind == EKind::Horizontal ? EMonaOrientation::Horizontal : EMonaOrientation::Vertical;
			Branch->Split = MSplitter::Create(Axis,
				{{Branch->Slots[0], float(Node.First), 64.f}, {Branch->Slots[1], float(1 - Node.First), 64.f}},
				[Weak = weak_from_this(), Owner = std::weak_ptr(Branch)](size_t, float Left, size_t, float Right) {
					auto Self = Weak.lock();
					auto Parent = Owner.lock();
					if (!Self || !Parent || !Self->Request || Left + Right <= 0) return;
					// The resize anchors follow the current foreground, even after tab removal.
					Self->Request({EAction::Resize, Parent->Children[0]->Anchor(), Parent->Children[1]->Anchor(),
						false, Parent->Kind, Left / (Left + Right)});
				});
			return Branch->Split ? Branch : nullptr;
		}

		struct FPlan
		{
			FDockTransfer& Tx;
			std::vector<std::shared_ptr<MDockStack>> Available, Next;

			auto TakeStack(const std::shared_ptr<FBranch>& Old, const FNode& Node) -> std::shared_ptr<MDockStack>
			{
				// Foreground switches, reorders and resizes retain the local stack.
				auto Match = Available.end();
				if (Old && Old->Stack && std::ranges::contains(Node.Tabs, Old->Stack->Selected()))
					Match = std::ranges::find(Available, Old->Stack);
				// A split can collapse or change sides. Follow surviving tabs.
				if (Match == Available.end())
					Match = std::ranges::find_if(Available, [&](const auto& Stack) {
						return Stack->Well->FindTab(Node.Selected) != nullptr;
					});
				if (Match == Available.end())
					Match = std::ranges::find_if(Available, [&](const auto& Stack) {
						return std::ranges::any_of(Node.Tabs, [&](const FKey& Key) { return Stack->Well->FindTab(Key) != nullptr; });
					});
				if (Match == Available.end()) return {};
				auto Stack = *Match;
				Available.erase(Match);
				return Stack;
			}
		};

		auto Prepare(FPlan& Plan, MSizeBox& Slot, std::shared_ptr<FBranch>& Old, const FNode* Node) -> bool
		{
			std::shared_ptr<FBranch> Next;
			if (Node && Node->Kind == EKind::Stack)
			{
				auto Stack = Plan.TakeStack(Old, *Node);
				if (!Stack)
				{
					Stack = std::make_shared<MDockStack>();
					Stack->Initialize(Drop);
				}
				if (!Stack->Prepare(Plan.Tx, *Node, Resolve, [&](const FKey& Key) { return MakeTab(Stack, Key); }))
					return false;
				Plan.Next.push_back(Stack);
				Next = Old && Old->Stack == Stack ? Old : std::make_shared<FBranch>();
				Next->Stack = Stack;
			}
			else if (Node)
			{
				if (Node->Children.size() != 2) return false;
				Next = Old && Old->Kind == Node->Kind ? Old : MakeSplit(*Node);
				if (!Next) return false;
				for (size_t I = 0; I < 2; ++I)
					if (!Prepare(Plan, *Next->Slots[I], Next->Children[I], &Node->Children[I])) return false;
				if (Next == Old && (Next->Split->GetShare(0) != float(Node->First)
					|| Next->Split->GetShare(1) != float(1 - Node->First)))
					Plan.Tx.Commit.emplace_back([Split = Next->Split, First = Node->First] {
						Split->SetShare(0, float(First));
						Split->SetShare(1, float(1 - First));
					});
			}
			if (Next == Old) return true;
			if (Old && Old->Split)
				for (size_t I = 0; I < 2; ++I)
					if (!Prepare(Plan, *Old->Slots[I], Old->Children[I], nullptr)) return false;
			Plan.Tx.Replace(Slot, Old ? Old->Widget() : nullptr, Next ? Next->Widget() : nullptr);
			Plan.Tx.Commit.emplace_back([&Old, Next] { Old = Next; });
			return true;
		}
	};

	MDockingArea::MDockingArea(const FProfile& Profile, FResolve Resolve, FRequest Request,
		FDrop Drop, FResolve MakeTabContent)
		: State(std::make_shared<FState>())
	{
		State->Scope = Profile.Scope;
		State->Panels = Profile.Panels;
		State->Resolve = std::move(Resolve);
		State->Request = std::move(Request);
		State->Drop = std::move(Drop);
		State->MakeTabContent = std::move(MakeTabContent);
	}

	auto MDockingArea::SetLayout(const FNode& Node, const std::function<bool()>& Publish) -> bool
	{
		const FTransfer Area{this, &Node};
		return Transfer({&Area, 1}, Publish);
	}

	auto MDockingArea::Transfer(std::span<const FTransfer> Areas, const std::function<bool()>& Publish,
		const std::function<bool()>& BeforeDetach) -> bool
	{
		FDockTransfer Tx;
		std::unordered_set<MDockingArea*> Seen;
		for (auto [Area, Node] : Areas)
		{
			if (!Area || !Seen.insert(Area).second) return false;
			auto State = Area->State;
			FState::FPlan Plan{Tx, State->Stacks, {}};
			if (!State->Prepare(Plan, *Area, State->Root, Node)) return false;
			for (const auto& Stack : Plan.Available) Tx.Replace(*Stack->Content, Stack->Body, nullptr);
			if (State->Stacks != Plan.Next)
				Tx.Commit.emplace_back([State, Next = std::move(Plan.Next)]() mutable { State->Stacks = std::move(Next); });
		}
		if (BeforeDetach && std::ranges::any_of(Tx.Changes, [](const auto& Change) { return bool(Change.Before); })
			&& !BeforeDetach()) return false;
		return Tx.Apply(Publish);
	}

	auto MDockingArea::Focus(const FKey& Key) const -> bool
	{
		auto Stack = State->FindStack(Key);
		if (!Stack) return false;
		Stack->Well->GetForegroundTab()->Button->RequestFocus();
		return true;
	}

	auto MDockingArea::ContainsTab(const FKey& Key) const -> bool
	{
		return std::ranges::any_of(State->Stacks, [&](const auto& Stack) { return Stack->Well->FindTab(Key) != nullptr; });
	}

	auto MDockingArea::GetFirstForegroundTab() const -> const FKey*
	{
		return State->Stacks.empty() ? nullptr : &State->Stacks.front()->Selected();
	}

	auto MDockingArea::GetStackCount() const -> size_t
	{
		return State->Stacks.size();
	}

	auto MDockingArea::IsVisible(const FKey& Key) const -> bool
	{
		return State->FindStack(Key) != nullptr;
	}
}

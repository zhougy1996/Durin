#include "Docking/MDockingArea.h"

#include "Application/MonaApplication.h"
#include "Templates/GuardValue.h"
#include "Widgets/MWindow.h"
#include "Docking/MTabWell.h"
#include "Docking/TabManager.h"
#include "Widgets/MControls.h"
#include "Widgets/MSplitter.h"

namespace Durin
{
	namespace
	{
		using namespace Dock;
		auto ManagerOf(const std::weak_ptr<MDockingArea>& Area) -> std::shared_ptr<FTabManager>
		{
			auto Owner = Area.lock();
			return Owner ? Owner->GetTabManager() : nullptr;
		}

		using FTabOwner = std::function<std::shared_ptr<FTabManager>()>;
		constexpr float MinPaneSize = 64.f;

		class FTabDrag final : public FMonaDragDropOperation
		{
		public:
			FKey Key;
			FTabOwner GetManager;

			auto QueueDrop(const std::shared_ptr<MDockingArea>& Destination, FVector2d Point,
				std::function<void(FTabManager&)> Command) const -> bool
			{
				auto Tabs = GetManager();
				if (!Tabs || !Mona::FMonaApplication::IsInitialized()) return false;
				const auto Target = Mona::FMonaApplication::Get().FindPointerWindow(Point);
				if (Destination)
				{
					if (Destination->GetTabManager() != Tabs || !Target || !Target->ContainsWidget(Destination)) return false;
				}
				else if (Target) return false;
				const auto Geometry = Target ? Target->GetWindowGeometryInScreen() : FMonaWindowGeometry{};
				Mona::FMonaApplication::Get().Defer([Target, Point, Geometry, Source = GetManager,
					View = std::weak_ptr(Destination), Command = std::move(Command)] {
					auto Owner = Source();
					if (!Owner || Mona::FMonaApplication::Get().FindPointerWindow(Point) != Target) return;
					if (Target)
					{
						auto Area = View.lock();
						if (!Area || Area->GetTabManager() != Owner || !Target->ContainsWidget(Area) || Target->IsMinimized()) return;
						const auto Now = Target->GetWindowGeometryInScreen();
						if (Geometry.Scale != Now.Scale || Geometry.Origin != Now.Origin || Geometry.ClientSize != Now.ClientSize) return;
					}
					Command(*Owner);
				});
				return true;
			}

			auto OnDrop(EMonaDropResult Result, const FMonaInput& Pointer) -> void override
			{
				if (Result != EMonaDropResult::Rejected || !Pointer.bPointerOccluded || !Pointer.DesktopPosition) return;
				QueueDrop({}, *Pointer.DesktopPosition, [Key = Key, Point = *Pointer.DesktopPosition](auto& Tabs) {
					return Tabs.FloatTabAt(Key, Point);
				});
			}
		};

		class MDockTabButton final : public MTabButton
		{
		public:
			using MTabButton::MTabButton;
			FKey Key;
			FTabOwner GetManager;

		private:
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type != EMonaInput::Down && Event.Type != EMonaInput::DragDetected)
					return MPressable::OnInput(Event);
				auto Tabs = GetManager();
				const bool Draggable = Tabs && Tabs->CanDragTabs();
				if (Event.Type == EMonaInput::DragDetected && Draggable)
				{
					auto Drag = std::make_shared<FTabDrag>();
					Drag->Key = Key;
					Drag->GetManager = GetManager;
					return {.bHandled = true, .DragDrop = Drag};
				}
				auto Reply = MPressable::OnInput(Event);
				Reply.bDetectDrag = Draggable && Event.Type == EMonaInput::Down && Reply.bHandled;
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

			auto Apply(const FTabManager::FGuard& Current = {}) -> bool
			{
				// Reject aliases before unmounting anything. A mounted body can move
				// only if its current slot participates in this same transfer.
				std::unordered_set<const MWidget*> Destinations;
				for (const auto& Change : Changes)
				{
					if (Change.Before && Change.Before->GetParent().get() != Change.Slot) return false;
					if (!Change.After) continue;
					if (!Destinations.insert(Change.After.get()).second) return false;
					if (Change.After->GetParent() && !std::ranges::contains(Changes, Change.After, &FChange::Before)) return false;
				}
				for (const auto& Change : Changes)
					if (Change.Before) Change.Slot->SetContent(nullptr);
				if (std::ranges::all_of(Changes, [](const FChange& Change) {
					return !Change.After || Change.Slot->SetContent(Change.After);
				}) && (!Current || Current()))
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
			std::weak_ptr<MDockingArea> DockArea;

			auto Initialize(const std::weak_ptr<MDockingArea>& Area, bool Documents) -> void
			{
				DockArea = Area;
				bDocumentTabs = Documents;
				auto Box = std::make_shared<MVerticalBox>();
				Box->AddChild(Well);
				Box->AddChild(Content, FMonaBoxSize::Fill());
				ReplaceContent(Box);
			}
			using FTabs = std::vector<std::shared_ptr<MDockTab>>;

			auto BringToFront(FDockTransfer& Tx, const std::shared_ptr<MDockTab>& Tab,
				const FTabManager::FResolve& Resolve, FTabs Tabs = {}) -> bool
			{
				if (!Tab) return false;
				const bool Same = Tab == Well->GetForegroundTab();
				if (Same && Tabs.empty()) return true;
				auto Next = Same ? Body : Resolve(Tab->Key);
				if (!Next) return false;
				Tx.Replace(*Content, Body, Next);
				Tx.Commit.emplace_back([this, Tabs = std::move(Tabs), Tab, Next]() mutable {
					const bool RestoreFocus = !Tabs.empty() && Well->SetTabs(std::move(Tabs));
					Well->BringTabToFront(Tab);
					Body = Next;
					if (RestoreFocus) Tab->Button->RequestFocus();
				});
				return true;
			}

			auto SetTabs(FDockTransfer& Tx, FTabs Tabs, const FKey& Selected, const FTabManager::FResolve& Resolve) -> bool
			{
				if (std::ranges::any_of(Tabs, [](const auto& Tab) { return !Tab; })) return false;
				auto It = std::ranges::find(Tabs, Selected, &MDockTab::Key);
				if (It == Tabs.end()) return false;
				auto Foreground = *It;
				return BringToFront(Tx, Foreground, Resolve, std::move(Tabs));
			}

			auto OpenTab(FDockTransfer& Tx, const std::shared_ptr<MDockTab>& Tab, const FKey& Target, bool Before,
				const FTabManager::FResolve& Resolve) -> bool
			{
				if (!Tab) return false;
				auto Tabs = Well->GetTabs();
				std::erase(Tabs, Tab);
				auto At = std::ranges::find(Tabs, Target, &MDockTab::Key);
				if (At != Tabs.end() && !Before) ++At;
				Tabs.insert(At, Tab);
				return BringToFront(Tx, Tab, Resolve, std::move(Tabs));
			}

			auto RemoveTab(FDockTransfer& Tx, const FKey& Key, const FTabManager::FResolve& Resolve) -> bool
			{
				auto Tabs = Well->GetTabs();
				std::erase(Tabs, Well->FindTab(Key));
				if (Tabs.empty())
				{
					Tx.Replace(*Content, Body, nullptr);
					return true;
				}
				auto Next = Selected() == Key ? Tabs.front() : Well->GetForegroundTab();
				return BringToFront(Tx, Next, Resolve, std::move(Tabs));
			}

			auto Selected() const -> const FKey& { return Well->GetForegroundTab()->Key; }
			auto GatherPersistentLayout() const -> FNode
			{
				FNode Node;
				Node.Selected = Selected();
				for (const auto& Tab : Well->GetTabs()) Node.Tabs.push_back(Tab->Key);
				return Node;
			}

		private:
			bool bDocumentTabs = false;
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
				if (bDocumentTabs)
				{
					FMonaStyleSet::Resolve(GetStyleSet()).MenuBar.Paint(Out, Bounds, Clip);
					return;
				}
				Style.Body.Paint(Out, Bounds, Clip);
				auto Header = Well->GetArrangedGeometry().Bounds;
				if (Style.Well.Size.y > 0)
				{
					Header.Min.x += 6;
					Header.Max.x -= 6;
					if (Header.Max.x <= Header.Min.x) return;
					auto Rule = Style.Well;
					Rule.ScaleTintOpacity(.5f);
					Rule.PaintBottom(Out, Header, Clip);
				}
				else Style.Well.Paint(Out, Header, Clip);
			}
			auto ResolveDrop(const FMonaDragDropEvent& Event, bool Commit) -> bool
			{
				Feedback = EFeedback::Invalid;
				Preview = Event.Pointer.Geometry.Bounds;
				const auto Drag = std::dynamic_pointer_cast<FTabDrag>(Event.Operation);
				const auto& SelectedKey = Selected();
				auto Area = DockArea.lock();
				auto Owner = Area ? Area->GetTabManager() : nullptr;
				if (!Drag || !Owner || Drag->GetManager() != Owner
					|| !Event.Pointer.DesktopPosition || Event.Pointer.bPointerOccluded) return false;
				const auto Point = Event.Pointer.Position;
				const auto& Geometry = Event.Pointer.Geometry;
				if (!Geometry.Contains(Point)) return false;
				const auto Desktop = *Event.Pointer.DesktopPosition;
				for (const auto& Tab : Well->GetTabs())
				{
					const auto Rect = Tab->GetArrangedGeometry().Clip;
					if (!Rect.Contains(Point)) continue;
					if (Tab->Key == Drag->Key) return false;
					const bool Before = Point.x < (Rect.Min.x + Rect.Max.x) * .5f;
					Preview = Rect;
					Feedback = EFeedback::Insert;
					if (Before) Preview.Max.x = Rect.Min.x + Style.Insertion.Size.x;
					else Preview.Min.x = Rect.Max.x - Style.Insertion.Size.x;
					if (Commit) return Drag->QueueDrop(Area, Desktop, [Key = Drag->Key, Target = Tab->Key, Before](auto& Tabs) {
						return Tabs.MoveTab(Key, Target, Before);
					});
					return true;
				}
				if (SelectedKey == Drag->Key) return false;
				const auto Size = Geometry.GetLocalSize();
				const auto UV = Geometry.SurfaceToLocal(Point) / Size;
				const float X = std::min(UV.x, 1 - UV.x), Y = std::min(UV.y, 1 - UV.y);
				if (std::min(X, Y) < .22f)
				{
					using enum EDockDirection;
					const bool Before = (X < Y ? UV.x : UV.y) < .5f;
					const auto Direction = X < Y ? (Before ? Left : Right) : (Before ? Above : Below);
					const FVector2f Half = X < Y ? FVector2f(Size.x / 2, 0) : FVector2f(0, Size.y / 2);
					if (Before) Preview.Max -= Half;
					else Preview.Min += Half;
					if (Commit) return Drag->QueueDrop(Area, Desktop, [Key = Drag->Key, SelectedKey, Direction](auto& Tabs) {
						return Tabs.PlaceNode(Key, SelectedKey, Direction, .5);
					});
				}
				else if (Commit)
					return Drag->QueueDrop(Area, Desktop, [Key = Drag->Key, SelectedKey](auto& Tabs) {
						return Tabs.MoveTab(Key, SelectedKey, false);
					});
				Feedback = EFeedback::Area;
				return true;
			}
			auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override
			{
				if (!std::dynamic_pointer_cast<FTabDrag>(Event.Operation)) return false;
				ResolveDrop(Event, false);
				return true;
			}
			auto OnDrop(const FMonaDragDropEvent& Event) -> bool override
			{
				return ResolveDrop(Event, true);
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
			double FirstShare = .5;
			std::array<std::shared_ptr<MSizeBox>, 2> Slots;
			std::array<std::shared_ptr<FBranch>, 2> Children;

			auto Widget() const -> std::shared_ptr<MWidget>
			{
				if (Stack) return Stack;
				return Split;
			}
			auto GatherPersistentLayout() const -> FNode
			{
				if (Stack) return Stack->GatherPersistentLayout();
				// Preserve the saved double until the splitter commits a resize.
				return Dock::Split(Kind, FirstShare,
					Children[0]->GatherPersistentLayout(), Children[1]->GatherPersistentLayout());
			}
			template<class Visitor>
			auto Visit(const Visitor& Fn) const -> void
			{
				if (Stack) Fn(*Stack);
				else for (const auto& Child : Children) Child->Visit(Fn);
			}

			auto Find(const FKey& Key) const -> std::shared_ptr<MDockStack>
			{
				if (Stack) return Stack->Well->FindTab(Key) ? Stack : nullptr;
				if (auto Found = Children[0]->Find(Key)) return Found;
				return Children[1]->Find(Key);
			}
		};

		using FLink = std::shared_ptr<FBranch>;

		// Record only the path to the affected well. The last two links are
		// sufficient to promote its sibling when the last tab leaves.
		struct FSlot
		{
			MSizeBox* Box;
			FLink* Link;

			auto Replace(FDockTransfer& Tx, FLink Next) const -> void
			{
				Tx.Replace(*Box, *Link ? (*Link)->Widget() : nullptr, Next ? Next->Widget() : nullptr);
				Tx.Commit.emplace_back([Slot = Link, Next] { *Slot = Next; });
			}
		};

		using FPath = std::vector<FSlot>;
		auto Locate(FPath& Path, FSlot Slot, const FKey& Key) -> bool
		{
			auto& Node = *Slot.Link;
			if (!Node) return false;
			Path.push_back(Slot);
			if (Node->Stack)
			{
				if (Key == FKey{} || Node->Stack->Well->FindTab(Key)) return true;
			}
			else
				for (size_t I = 0; I < 2; ++I)
					if (Locate(Path, {Node->Slots[I].get(), &Node->Children[I]}, Key)) return true;
			Path.pop_back();
			return false;
		}

		auto RemoveEmptyStack(FDockTransfer& Tx, const FPath& From, FLink* Wrap) -> void
		{
			if (From.size() == 1)
			{
				From.front().Replace(Tx, {});
				return;
			}
			const auto ParentSlot = From[From.size() - 2];
			const auto& Parent = *ParentSlot.Link;
			const size_t Other = From.back().Link == &Parent->Children[0] ? 1 : 0;
			const auto& Survivor = Parent->Children[Other];
			Tx.Replace(*Parent->Slots[Other], Survivor->Widget(), nullptr);
			// When splitting the sibling, promote the new splitter directly.
			if (Wrap && std::ranges::contains((*Wrap)->Children, Survivor))
				ParentSlot.Replace(Tx, std::exchange(*Wrap, {}));
			else ParentSlot.Replace(Tx, Survivor);
		}

		auto ReleaseBodies(FDockTransfer& Tx, const FLink& Node) -> void
		{
			if (!Node) return;
			if (Node->Stack) Tx.Replace(*Node->Stack->Content, Node->Stack->Body, nullptr);
			else for (const auto& Child : Node->Children) ReleaseBodies(Tx, Child);
		}
	}

	struct MDockingArea::FState
	{
		FTabManager::FResolve Resolve, MakeTabContent;
		bool bDocumentTabs = false;
		std::optional<FMonaWindowGeometry> NormalGeometry;
		std::weak_ptr<MDockingArea> DockArea;
		std::shared_ptr<FBranch> Root;

		auto Apply(FDockTransfer& Tx) const -> bool
		{
			auto Owner = ManagerOf(DockArea);
			if (!Owner || Owner->bApplyingTransfer) return false;
			if (auto Parent = Owner->Host.ParentWindow.lock(); Parent && Mona::FMonaApplication::IsInitialized()
				&& Mona::FMonaApplication::Get().IsBlockedByModal(Parent->GetNativeWindow())) return false;
			const TGuardValue Applying(Owner->bApplyingTransfer, true);
			if (!Owner->Host.BeginEdit) return Tx.Apply();
			const bool Detaching = std::ranges::any_of(Tx.Changes, [](const auto& Change) {
				return Change.Before && Change.Before->IsMounted();
			});
			auto Current = Owner->Host.BeginEdit(Detaching);
			return Current && Current() && Tx.Apply(Current);
		}

		auto FindStack(const FKey& Key) const -> std::shared_ptr<MDockStack>
		{
			return Root ? Root->Find(Key) : nullptr;
		}

		static auto DetachTab(FDockTransfer& Tx, MDockingArea& Area, const FKey& Key, FLink* Wrap = nullptr) -> bool
		{
			FPath From;
			if (!Locate(From, {&Area, &Area.State->Root}, Key)) return false;
			const auto& Stack = (*From.back().Link)->Stack;
			if (!Stack->RemoveTab(Tx, Key, Area.State->Resolve)) return false;
			if (Stack->Well->GetTabs().size() == 1) RemoveEmptyStack(Tx, From, Wrap);
			return true;
		}

		auto MakeTab(const std::shared_ptr<MDockStack>& Stack, const FKey& Key) -> std::shared_ptr<MDockTab>
		{
			auto Manager = ManagerOf(DockArea);
			if (!Manager) return {};
			const auto& Profile = Manager->GetProfile();
			const auto Panel = std::ranges::find(Profile.Panels, Key.Panel, &FPanel::Id);
			if (Panel == Profile.Panels.end() || Key.Scope != Profile.Scope || !Panel->Accepts(Key)) return {};
			auto Tab = std::make_shared<MDockTab>();
			auto GetManager = [Owner = std::weak_ptr(Stack), Item = std::weak_ptr(Tab)]() -> std::shared_ptr<FTabManager> {
				auto Parent = Owner.lock();
				auto Row = Item.lock();
				if (!Parent || !Row || Row->GetParent() != Parent->Well) return {};
				auto Area = Parent->DockArea.lock();
				if (!Area || Area->State->FindStack(Row->Key) != Parent) return {};
				return Area->GetTabManager();
			};
			auto Button = std::make_shared<MDockTabButton>([GetManager, Key] {
				Mona::FMonaApplication::Get().Defer([GetManager, Key] {
					if (auto Tabs = GetManager()) Tabs->ActivateTab(Key);
				});
			});
			Button->Key = Key;
			if (!bDocumentTabs) Button->Stack = Stack;
			Button->GetManager = GetManager;
			auto Caption = MakeTabContent ? MakeTabContent(Key) : nullptr;
			if (!Caption) Caption = std::make_shared<MLabel>(Key.Panel);
			if (!Button->SetContent(Caption, {.Padding = {7, 1, 7, 1}, .Vertical = EMonaAlign::Center})) return {};
			std::shared_ptr<MTabCloseButton> Close;
			if (!Panel->bRequired)
			{
				Close = std::make_shared<MTabCloseButton>([GetManager, Key] {
					Mona::FMonaApplication::Get().Defer([GetManager, Key] {
						if (auto Tabs = GetManager()) Tabs->CloseTab(Key);
					});
				});
				Close->SetName(FName(std::format("Close {}", Key.Panel)));
			}
			Tab->Initialize(Button, Close);
			return Tab;
		}

		auto MakeSplit(FDockTransfer& Tx, EKind Kind, double First, FLink Left, FLink Right) -> FLink
		{
			auto Branch = std::make_shared<FBranch>();
			Branch->Kind = Kind;
			Branch->FirstShare = First;
			Branch->Children = {Left, Right};
			for (size_t I = 0; I < 2; ++I)
			{
				Branch->Slots[I] = std::make_shared<MSizeBox>();
				Tx.Replace(*Branch->Slots[I], nullptr, Branch->Children[I]->Widget());
			}
			const auto Axis = Kind == EKind::Horizontal ? EMonaOrientation::Horizontal : EMonaOrientation::Vertical;
			Branch->Split = MNew<MSplitter>(Axis, {.Panes = {{Branch->Slots[0], float(First), MinPaneSize}, {Branch->Slots[1], float(1 - First), MinPaneSize}},
				.OnResizeRequested = [Area = DockArea, Owner = std::weak_ptr(Branch)](size_t A, float L, size_t B, float R) {
					auto Tabs = ManagerOf(Area);
					auto Parent = Owner.lock();
					if (!Tabs || !Parent || L + R <= 0) return;
					Parent->FirstShare = double(L) / (double(L) + R);
					Parent->Split->SetShare(A, L);
					Parent->Split->SetShare(B, R);
					Tabs->RequestSavePersistentLayout();
				}});
			return Branch->Split ? Branch : nullptr;
		}

		auto MakeStack(FDockTransfer& Tx, std::span<const FKey> Keys, const FKey& Selected) -> FLink
		{
			auto Branch = std::make_shared<FBranch>();
			auto& Stack = Branch->Stack;
			Stack = std::make_shared<MDockStack>();
			Stack->Initialize(DockArea, bDocumentTabs);
			auto Tabs = Stack->Well->PrepareTabs(Keys, [&](const FKey& Key) { return MakeTab(Stack, Key); });
			if (!Stack->SetTabs(Tx, std::move(Tabs), Selected, Resolve)) return {};
			return Branch;
		}

		auto Restore(FDockTransfer& Tx, const FNode& Node) -> FLink
		{
			if (Node.Kind == EKind::Stack) return MakeStack(Tx, Node.Tabs, Node.Selected);
			if (Node.Children.size() != 2) return {};
			auto Left = Restore(Tx, Node.Children[0]);
			auto Right = Restore(Tx, Node.Children[1]);
			if (!Left || !Right) return {};
			return MakeSplit(Tx, Node.Kind, Node.First, Left, Right);
		}
	};

	MDockingArea::MDockingArea() : State(std::make_unique<FState>()) {}
	MDockingArea::~MDockingArea() = default;

	auto MDockingArea::Create(const std::shared_ptr<FTabManager>& Owner, const FTabManager::FMountArgs& Args,
		const std::shared_ptr<MWindow>& Window, FBounds Bounds) -> std::shared_ptr<MDockingArea>
	{
		auto Area = std::shared_ptr<MDockingArea>(new MDockingArea());
		Area->Manager = Owner;
		Area->ManagedWindow = Window;
		Area->Placement = std::move(Bounds);
		Area->State->Resolve = Args.Resolve;
		Area->State->MakeTabContent = Args.MakeTabContent;
		Area->State->bDocumentTabs = Args.bDocumentTabs;
		Area->State->DockArea = Area;
		return Area;
	}

	auto MDockingArea::ShowWindow() -> void
	{
		auto Window = GetManagedWindow();
		if (!Window) return;
		Window->SetCloseRequestHandler([Weak = State->DockArea] {
			if (auto Area = Weak.lock()) Area->RequestClose();
		});
		Window->SetGeometryChangedHandler([Weak = State->DockArea] {
			auto Area = Weak.lock();
			auto Parent = Area ? Area->GetManagedWindow() : nullptr;
			if (!Parent || Parent->IsMinimized() || Parent->IsMaximized()) return;
			Area->State->NormalGeometry = Parent->GetWindowGeometryInScreen();
			if (auto Tabs = Area->GetTabManager()) Tabs->RequestSavePersistentLayout();
		});
		Window->ShowWindow();
	}

	auto MDockingArea::GatherPlacement(const FEnvironment* Env) const -> FBounds
	{
		if (!Env || !State->NormalGeometry) return Placement;
		const auto& Geometry = *State->NormalGeometry;
		return Dock::Placement(*Env, Geometry.Origin, Geometry.ClientSize).value_or(Placement);
	}

	auto MDockingArea::Unbind() -> void
	{
		Manager.reset();
		auto Window = GetManagedWindow();
		ManagedWindow.reset();
		if (!Window) return;
		Window->SetCloseRequestHandler({});
		Window->SetGeometryChangedHandler({});
		Window->SetActivationHandler({});
		Window->SetCommandSource({});
		Window->HideWindow();
		Window->RequestDestroyWindow();
	}

	auto MDockingArea::Restore(const FNode& Node) -> bool
	{
		if (State->Root) return false;
		FDockTransfer Tx;
		auto Root = State->Restore(Tx, Node);
		if (!Root) return false;
		FSlot{this, &State->Root}.Replace(Tx, Root);
		return Tx.Apply();
	}

	auto MDockingArea::Reset(const FNode& Node, std::span<const std::shared_ptr<MDockingArea>> Retiring) -> bool
	{
		FDockTransfer Tx;
		auto Root = State->Restore(Tx, Node);
		if (!Root) return false;
		ReleaseBodies(Tx, State->Root);
		FSlot{this, &State->Root}.Replace(Tx, Root);
		for (const auto& Area : Retiring)
		{
			ReleaseBodies(Tx, Area->State->Root);
			FSlot{Area.get(), &Area->State->Root}.Replace(Tx, {});
		}
		return State->Apply(Tx);
	}

	auto MDockingArea::BringTabToFront(const FKey& Key) -> bool
	{
		auto Stack = State->FindStack(Key);
		FDockTransfer Tx;
		return Stack && Stack->BringToFront(Tx, Stack->Well->FindTab(Key), State->Resolve) && State->Apply(Tx);
	}

	auto MDockingArea::CloseTab(const FKey& Key) -> bool
	{
		FDockTransfer Tx;
		return FState::DetachTab(Tx, *this, Key) && State->Apply(Tx);
	}

	auto MDockingArea::InsertTab(const FKey& Key, const FKey& Target, bool Before, MDockingArea* Source) -> bool
	{
		FPath To;
		if (!Locate(To, {this, &State->Root}, Target)) return false;
		auto Stack = (*To.back().Link)->Stack;
		auto Tab = Stack->Well->FindTab(Key);
		FDockTransfer Tx;
		if (!Tab)
		{
			Tab = State->MakeTab(Stack, Key);
			if (Source && !FState::DetachTab(Tx, *Source, Key)) return false;
		}
		return Stack->OpenTab(Tx, Tab, Target, Before, State->Resolve) && State->Apply(Tx);
	}

	auto MDockingArea::PlaceNode(const FKey& Key, const FKey& Target, EDockDirection Direction, double Share,
		MDockingArea* Source) -> bool
	{
		FPath To;
		if (!Locate(To, {this, &State->Root}, Target) || To.size() >= MaxDepth) return false;
		const auto& Existing = *To.back().Link;
		using enum EDockDirection;
		const bool Horizontal = Direction == Left || Direction == Right;
		const bool Before = Direction == Left || Direction == Above;
		const auto Size = Existing->Stack->GetArrangedGeometry().GetLocalSize();
		const auto Length = Horizontal ? Size.x : Size.y;
		if (Length > 0 && Length * std::min(Share, 1 - Share) < MinPaneSize) return false;

		FDockTransfer Tx;
		auto Added = State->MakeStack(Tx, {&Key, 1}, Key);
		if (!Added) return false;
		const auto Axis = Horizontal ? EKind::Horizontal : EKind::Vertical;
		auto Wrap = Before ? State->MakeSplit(Tx, Axis, Share, Added, Existing)
			: State->MakeSplit(Tx, Axis, 1 - Share, Existing, Added);
		if (!Wrap) return false;
		if (Source && !FState::DetachTab(Tx, *Source, Key, &Wrap)) return false;
		if (Wrap) To.back().Replace(Tx, Wrap);
		return State->Apply(Tx);
	}

	auto MDockingArea::OpenFloatingTab(const FKey& Key, MDockingArea* Source) -> bool
	{
		if (State->Root) return false;
		FDockTransfer Tx;
		auto Added = State->MakeStack(Tx, {&Key, 1}, Key);
		if (!Added || (Source && !FState::DetachTab(Tx, *Source, Key))) return false;
		FSlot{this, &State->Root}.Replace(Tx, Added);
		return State->Apply(Tx);
	}

	auto MDockingArea::AcceptArea(MDockingArea& Source) -> bool
	{
		auto Node = State->Root;
		while (!Node->Stack) Node = Node->Children[0];
		const auto& Stack = Node->Stack;
		auto Tabs = Stack->Well->GetTabs();
		Source.State->Root->Visit([&](const MDockStack& Other) {
			for (const auto& Tab : Other.Well->GetTabs())
				Tabs.push_back(State->MakeTab(Stack, Tab->Key));
		});
		FDockTransfer Tx;
		if (!Stack->SetTabs(Tx, std::move(Tabs), *Source.GetFirstForegroundTab(), State->Resolve)) return false;
		ReleaseBodies(Tx, Source.State->Root);
		FSlot{&Source, &Source.State->Root}.Replace(Tx, {});
		return State->Apply(Tx);
	}

	auto MDockingArea::GatherPersistentLayout() const -> FNode
	{
		return State->Root ? State->Root->GatherPersistentLayout() : FNode{};
	}

	auto MDockingArea::RequestClose() -> void
	{
		Mona::FMonaApplication::Get().Defer([View = State->DockArea] {
			if (auto Area = View.lock())
				if (auto Owner = Area->GetTabManager()) Owner->RedockArea(*Area);
		});
	}

	auto MDockingArea::Focus(const FKey& Key) const -> bool
	{
		auto Stack = State->FindStack(Key);
		if (!Stack || Stack->Selected() != Key) return false;
		Stack->Well->GetForegroundTab()->Button->RequestFocus();
		return true;
	}

	auto MDockingArea::ContainsTab(const FKey& Key) const -> bool
	{
		return State->FindStack(Key) != nullptr;
	}

	auto MDockingArea::GetFirstForegroundTab() const -> const FKey*
	{
		auto Node = State->Root;
		while (Node && !Node->Stack) Node = Node->Children[0];
		return Node ? &Node->Stack->Selected() : nullptr;
	}

	auto MDockingArea::HasSingleStack() const -> bool
	{
		return State->Root && State->Root->Stack;
	}

	auto MDockingArea::TabCount() const -> size_t
	{
		size_t Count = 0;
		if (State->Root) State->Root->Visit([&](const MDockStack& Stack) { Count += Stack.Well->GetTabs().size(); });
		return Count;
	}

	auto MDockingArea::FindStackOutside(const FKey& Key) const -> FKey
	{
		FKey Result;
		if (State->Root) State->Root->Visit([&](const MDockStack& Stack) {
			if (!Stack.Well->FindTab(Key)) Result = Stack.Selected();
		});
		return Result;
	}

	auto MDockingArea::IsVisible(const FKey& Key) const -> bool
	{
		auto Stack = State->FindStack(Key);
		return Stack && Stack->Selected() == Key;
	}
}

#include "Docking/MDockingArea.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"

#include "Framework/Application/SlateApplication.h"
#include "Fonts/MonaTextMetrics.h"
#include "Rendering/MonaDrawElements.h"
#include "Templates/GuardValue.h"
#include "Widgets/MWindow.h"
#include "Docking/MTabWell.h"
#include "Docking/TabManager.h"
#include "Widgets/MLabel.h"
#include "Widgets/MPressable.h"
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

		auto FitsSplit(FVector2f Size, EDockDirection Direction, double Share) -> bool
		{
			using enum EDockDirection;
			const auto Length = Direction == Left || Direction == Right ? Size.x : Size.y;
			return Share > 0 && Share < 1 && (Length == 0 || Length * std::min(Share, 1 - Share) >= MinPaneSize);
		}

		auto Matches(const std::shared_ptr<MWindow>& Window, const FMonaWindowGeometry& Expected) -> bool
		{
			if (!Window || !Window->IsMounted() || Window->IsMinimized() || !Window->GetNativeWindow()->IsVisible()) return false;
			const auto Now = Window->GetWindowGeometryInScreen();
			return Expected.Scale == Now.Scale && Expected.Origin == Now.Origin && Expected.ClientSize == Now.ClientSize;
		}

		class FTabDrag final : public FMonaDragDropOperation
		{
			FMonaPopupLayer Preview;
			FEnvironment Environment;
			bool Inline = false;

		public:
			FKey Key;
			FTabOwner Source;
			bool Group = false;
			std::optional<FVector2d> WindowOffset;
			std::function<void(const FKey&, const FTabManager&, const std::shared_ptr<MWindow>&)> Dock;

			FTabDrag(const FKey& Tab, FTabOwner Owner, const std::shared_ptr<MWidget>& Button,
				const std::shared_ptr<MWindow>& Window, const FMonaNamedStyleSet& Style)
				: Environment(GetEnvironment(*Window)), Key(Tab)
			{
				Source = [Owner = std::move(Owner), Row = std::weak_ptr(Button), Host = std::weak_ptr(Window),
					Screen = Window->GetWindowGeometryInScreen(), Bounds = Button->GetArrangedGeometry().Bounds] {
					auto Item = Row.lock();
					auto Parent = Host.lock();
					if (!Item || !Matches(Parent, Screen) || !Parent->ContainsWidget(Item)
						|| Item->GetArrangedGeometry().Bounds != Bounds) return std::shared_ptr<FTabManager>{};
					return Owner();
				};
				// Paint a caption snapshot. The live panel stays in its original slot.
				auto Elements = std::make_shared<FMonaWindowElementList>();
				const auto& Geometry = Button->GetArrangedGeometry();
				const auto Text = Mona::ShapeText(Key.Panel, Style.GetWidgetStyle<FMonaLabelStyle>("Label").Text);
				const FMonaRect Rect{{}, {std::clamp(Geometry.GetLocalSize().x, 112.f, 320.f), 30}};
				Style.GetWidgetStyle<FMonaDockStyle>("Dock").Foreground.Background.Paint(*Elements, Rect, Rect);
				Style.GetWidgetStyle<FMonaDockStyle>("Dock").Active.PaintBottom(*Elements, Rect, Rect);
				if (Text)
				{
					Elements->PushClip(Rect);
					FMonaDrawElement::MakeShapedText(*Elements, 0, Geometry.ToPaintGeometry({8, (30 - Text->Size.y) / 2}, Text->Size),
						Text, EMonaDrawEffect::None, Style.GetWidgetStyle<FMonaLabelStyle>("Label").Text.Foreground);
					Elements->PopClip();
				}
				Preview = {Rect, Elements};
			}

			auto OnDragged(const FMonaGeometry& Geometry, const FMonaPointerEvent& Pointer, bool) -> void override
			{
				auto& App = Mona::FSlateApplication::Get();
				if (!Source() || !Pointer.DesktopPosition) return App.CancelDragDrop();
				auto At = Placement(Environment, *Pointer.DesktopPosition, {1, 1});
				if (!At)
				{
					App.SetDragPreview({});
					return;
				}
				At->X += 12;
				At->Y += 16;
				At->Width = Preview.Bounds.Max.x;
				At->Height = Preview.Bounds.Max.y;
				const auto* Display = ClampPlacement(*At, Environment);
				if (!Display) return;
				const FVector2f Origin(float(Display->OriginX + At->X * Display->Scale), float(Display->OriginY + At->Y * Display->Scale));
				Inline = !App.SetDragPreview(Preview, Origin, float(Display->Scale));
			}

			auto OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void override
			{
				if (!Inline) return;
				for (auto Element : *Preview.Elements)
				{
					Element.TranslateOutput(Position + FVector2f{12, 16});
					Out.push_back(std::move(Element));
				}
			}

			auto OnDrop(EMonaDropResult Result, const FMonaPointerEvent& Pointer) -> void override
			{
				if (!Mona::FSlateApplication::IsInitialized()) return;
				auto& App = Mona::FSlateApplication::Get();
				App.SetDragPreview({});
				if (Result == EMonaDropResult::Cancelled || !Pointer.DesktopPosition || !Source()) return;
				const auto Point = *Pointer.DesktopPosition;
				auto Target = App.FindPointerWindow(Point);
				if (Target)
				{
					if (Result != EMonaDropResult::Accepted || !Dock) return;
				}
				else if (Result != EMonaDropResult::Rejected || !Pointer.bPointerOccluded) return;

				// One publication point after dispatch, whether the hit was a stack or the desktop.
				const auto Screen = Target ? Target->GetWindowGeometryInScreen() : FMonaWindowGeometry{};
				App.Defer([Source = Source, Key = Key, Point, Target, Screen, Offset = WindowOffset, Dock = std::move(Dock)] {
					auto Owner = Source();
					if (!Owner || !Owner->CanDragTab(Key) || Mona::FSlateApplication::Get().FindPointerWindow(Point) != Target) return;
					if (!Target && Offset)
					{
						auto Window = Owner->WindowFor(Key);
						if (!Window || Window->IsMaximized()) return;
						const auto Env = GetEnvironment(*Window);
						auto Bounds = Placement(Env, Point, {1, 1});
						if (!Bounds) return;
						const auto Size = Window->GetWindowGeometryInScreen().GetLogicalSize();
						Bounds->Width = Size.x;
						Bounds->Height = Size.y;
						Bounds->X -= Offset->x;
						Bounds->Y -= Offset->y;
						const auto* Display = ClampPlacement(*Bounds, Env);
						if (!Display) return;
						Window->MoveWindowTo({float(Display->OriginX + Bounds->X * Display->Scale),
							float(Display->OriginY + Bounds->Y * Display->Scale)});
					}
					else if (!Target) Owner->FloatTabAt(Key, Point);
					else if (Matches(Target, Screen)) Dock(Key, *Owner, Target);
				});
			}
		};

		class MDockTabButton final : public MTabButton
		{
		public:
			FKey Key;
			FTabOwner GetManager;

		private:
			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				auto Reply = MPressable::OnMouseButtonDown(Geometry, Event);
				if (auto Tabs = GetManager(); Reply.IsEventHandled() && Tabs && Tabs->CanDragTab(Key))
					Reply.DetectDrag(shared_from_this(), EMouseButton::Left);
				return Reply;
			}

			auto OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				auto Tabs = GetManager();
				if (!Tabs || !Tabs->CanDragTab(Key)) return FMonaReply::Unhandled();
				auto Window = Tabs->WindowFor(Key);
				if (!Window || !Mona::FSlateApplication::IsInitialized()) return FMonaReply::Unhandled();
				auto Drag = std::make_shared<FTabDrag>(Key, GetManager, shared_from_this(), Window,
					MonaCoreStyle::Resolve(GetStyleSet()));
				return FMonaReply::Handled().BeginDragDrop(Drag);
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
			FTabManager::FGuard Provider;
			struct FArguments
			{
				FKey Key;
				FTabManager::FGuard Provider;
				std::weak_ptr<MWidget> Stack;
				std::shared_ptr<MWidget> Caption;
				bool bCanClose;
				std::function<std::shared_ptr<FTabManager>(const MDockTab&)> ResolveManager;
			};
			auto Construct(FArguments Args) -> void
			{
				Key = std::move(Args.Key);
				Provider = std::move(Args.Provider);
				auto GetManager = [Weak = weak_from_this(), Resolve = std::move(Args.ResolveManager)] {
					auto Row = std::static_pointer_cast<MDockTab>(Weak.lock());
					return Row && (!Row->Provider || Row->Provider()) ? Resolve(*Row) : nullptr;
				};
				auto Select = MNew<MDockTabButton>({.OnSelect = [GetManager, Key = Key] {
					Mona::FSlateApplication::Get().Defer([GetManager, Key] {
						if (auto Tabs = GetManager()) Tabs->ActivateTab(Key);
					});
				}});
				Select->Key = Key;
				Select->Stack = std::move(Args.Stack);
				Select->GetManager = GetManager;
				if (!Args.Caption) Args.Caption = MNew<MLabel>({.Text = Key.Panel});
				require(Select->SetContent(Args.Caption, {.Padding = {7, 1, 7, 1}, .Vertical = EMonaAlign::Center}));
				std::shared_ptr<MTabCloseButton> Close;
				if (Args.bCanClose)
				{
					Close = MNew<MTabCloseButton>({.OnClose = [GetManager, Key = Key] {
						Mona::FSlateApplication::Get().Defer([GetManager, Key] {
							if (auto Tabs = GetManager()) Tabs->CloseTab(Key);
						});
					}});
					Close->SetName(FName(std::format("Close {}", Key.Panel)));
				}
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
			std::vector<FTabManager::FGuard> Providers;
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
				std::vector<std::shared_ptr<MWidget>> Focus;
				for (const auto& Change : Changes)
					if (Change.Before)
					{
						if (auto Widget = Change.Before->GetFocusedDescendant()) Focus.push_back(Widget);
						Change.Slot->SetContent(nullptr);
					}
				if (std::ranges::all_of(Changes, [](const FChange& Change) {
					return !Change.After || Change.Slot->SetContent(Change.After);
				}) && (!Current || Current()) && std::ranges::all_of(Providers, [](const auto& Valid) { return Valid(); }))
				{
					for (auto& Finish : Commit) Finish();
					return true;
				}
				for (const auto& Change : Changes)
					if (Change.After && Change.After->GetParent().get() == Change.Slot) Change.Slot->SetContent(nullptr);
				for (const auto& Change : Changes)
					if (Change.Before) Change.Slot->SetContent(Change.Before);
				for (const auto& Widget : Focus)
					if (Widget->IsMounted()) Widget->RequestFocus();
				return false;
			}
		};

		// One drop path per stack. A tab half selects insertion order. Body edges
		// split, the center stacks. Paint and commit use the same hit calculation.
		class MDockStack final : public MCompoundWidget
		{
			auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

		public:
			std::shared_ptr<TTabWell<MDockTab>> Well = MNew<TTabWell<MDockTab>>({});
			std::shared_ptr<MSizeBox> Content = MNew<MSizeBox>({});
			std::shared_ptr<MWidget> Body;
			std::weak_ptr<MDockingArea> DockArea;

			struct FArguments
			{
				std::weak_ptr<MDockingArea> Area;
				bool bDocumentTabs;
			};
			auto Construct(FArguments Args) -> void
			{
				DockArea = std::move(Args.Area);
				bDocumentTabs = Args.bDocumentTabs;
				auto Box = MNew<MVerticalBox>({.Slots = {{Well}, {Content, FMonaBoxSize::Fill()}}});
				require(ReplaceContent(Box));
			}

			using FTabs = std::vector<std::shared_ptr<MDockTab>>;

			auto BringToFront(FDockTransfer& Tx, const std::shared_ptr<MDockTab>& Tab,
				const FTabManager::FResolve& Resolve, FTabs Tabs = {}) -> bool
			{
				if (!Tab) return false;
				if (Tab->Provider)
				{
					if (!Tab->Provider()) return false;
					Tx.Providers.push_back(Tab->Provider);
				}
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
			// The unused part of a floating well is the client-side window grip.
			FVector2d GrabOffset{};
			auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return OnMouseButtonDown(Geometry, Event);
			}

			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				auto Area = DockArea.lock();
				auto Window = Area ? Area->GetManagedWindow() : nullptr;
				auto Owner = ManagerOf(DockArea);
				if (!Window || !Owner || !Well->GetForegroundTab() || !Owner->CanDragTab(Selected())) return FMonaReply::Unhandled();
				if (!Event.DesktopPosition || !Well->GetArrangedGeometry().Contains(Event.Position)) return FMonaReply::Unhandled();
				for (const auto& Tab : Well->GetTabs())
					if (Tab->GetArrangedGeometry().Contains(Event.Position)) return FMonaReply::Unhandled();
				const auto Screen = Window->GetWindowGeometryInScreen();
				GrabOffset = Screen.DesktopToClient(*Event.DesktopPosition) / double(Screen.Scale);
				return FMonaReply::Handled().CaptureMouse(shared_from_this()).DetectDrag(shared_from_this(), EMouseButton::Left);
			}

			auto OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				auto Area = DockArea.lock();
				auto Window = Area ? Area->GetManagedWindow() : nullptr;
				auto Owner = ManagerOf(DockArea);
				if (!Window || !Owner || !Well->GetForegroundTab() || !Owner->CanDragTab(Selected())) return FMonaReply::Unhandled();
				auto Layout = Area->GatherPersistentLayout();
				const bool Group = !Layout.Children.empty() || Layout.Tabs.size() > 1;
				auto Current = [Weak = DockArea, Provider = Well->GetForegroundTab()->Provider, Layout = std::move(Layout)] {
					auto Live = Weak.lock();
					return Live && (!Provider || Provider()) && Live->GatherPersistentLayout() == Layout
						? Live->GetTabManager() : nullptr;
				};
				auto Drag = std::make_shared<FTabDrag>(Selected(), std::move(Current), Well, Window,
					MonaCoreStyle::Resolve(GetStyleSet()));
				Drag->Group = Group;
				Drag->WindowOffset = GrabOffset;
				return FMonaReply::Handled().BeginDragDrop(Drag);
			}

			auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				if (!HasCapture()) return FMonaReply::Unhandled();
				return FMonaReply::Handled().ReleaseMouseCapture();
			}

			auto ApplyStyle(const FMonaDockStyle& Next) -> void
			{
				if (Style == Next) return;
				Style = Next;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				if (bDocumentTabs)
				{
					MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("MenuBar").Paint(Out, Bounds, Clip);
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
			struct FHit
			{
				std::shared_ptr<MDockTab> Row;
				EPlacement Kind;
				FMonaRect Rect;
				bool Before = false;
				EDockDirection Direction = EDockDirection::Left;
				auto operator==(const FHit&) const -> bool = default;
			};

			auto Hit(const FMonaGeometry& Geometry, FVector2f Point, const FKey& Key) const -> FHit
			{
				for (const auto& Tab : Well->GetTabs())
				{
					auto Rect = Tab->GetArrangedGeometry().Clip;
					if (!Rect.Contains(Point)) continue;
					const bool Before = Point.x < (Rect.Min.x + Rect.Max.x) * .5f;
					if (Before) Rect.Max.x = Rect.Min.x + Style.Insertion.Size.x;
					else Rect.Min.x = Rect.Max.x - Style.Insertion.Size.x;
					return {Tab, EPlacement::TabWell, Rect, Before};
				}
				// Empty well space appends after the last tab, including on global hosts.
				if (Well->GetArrangedGeometry().Contains(Point) && !Well->GetTabs().empty())
				{
					const auto& Last = Well->GetTabs().back();
					auto Rect = Last->GetArrangedGeometry().Clip;
					Rect.Min.x = Rect.Max.x - Style.Insertion.Size.x;
					return {Last, EPlacement::TabWell, Rect, false};
				}
				const auto Size = Geometry.GetLocalSize();
				const auto UV = Geometry.SurfaceToLocal(Point) / Size;
				const float X = std::min(UV.x, 1 - UV.x), Y = std::min(UV.y, 1 - UV.y);
				FHit Result{Well->GetForegroundTab(), EPlacement::Body, Geometry.Bounds};
				if (std::min(X, Y) < .22f)
				{
					using enum EDockDirection;
					const bool Before = (X < Y ? UV.x : UV.y) < .5f;
					// Anchor an active tab's split on the row that survives its removal.
					if (Result.Row && Result.Row->Key == Key && Well->GetTabs().size() > 1)
						Result.Row = Well->GetTabs()[Well->GetTabs().front() == Result.Row ? 1 : 0];
					Result.Kind = EPlacement::Split;
					Result.Direction = X < Y ? (Before ? Left : Right) : (Before ? Above : Below);
					const FVector2f Half = X < Y ? FVector2f(Size.x / 2, 0) : FVector2f(0, Size.y / 2);
					if (Before) Result.Rect.Max -= Half;
					else Result.Rect.Min += Half;
				}
				return Result;
			}

			auto Accepts(const FHit& Drop, const FKey& Key, const FTabManager& From, bool Group) const -> bool
			{
				auto Owner = ManagerOf(DockArea);
				if (!Owner || !Drop.Row) return false;
				if (Drop.Kind == EPlacement::Split && !FitsSplit(GetArrangedGeometry().GetLocalSize(), Drop.Direction, .5)) return false;
				if (Group) return Owner.get() == &From && Owner->CanDockArea(Key, Drop.Row->Key, Drop.Kind);
				return (!Drop.Row->Provider || Drop.Row->Provider()) && Owner->CanDock(Key, Drop.Row->Key, Drop.Kind, &From);
			}

			auto ResolveDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event, bool Commit) -> bool
			{
				const auto Drag = std::dynamic_pointer_cast<FTabDrag>(Event.Operation);
				if (!Drag) return false;
				const auto& Pointer = Event.Pointer;
				const auto Point = Pointer.Position;
				Feedback = EFeedback::Invalid;
				Preview = Geometry.Bounds;
				// The innermost stack owns even an invalid hit. Never retry it on an enclosing Major.
				if (!Pointer.DesktopPosition || Pointer.bPointerOccluded || !Geometry.Contains(Point)) return true;
				auto Drop = Hit(Geometry, Point, Drag->Key);
				auto Source = Drag->Source();
				if (!Source || !Accepts(Drop, Drag->Key, *Source, Drag->Group)) return true;
				Feedback = Drop.Kind == EPlacement::TabWell ? EFeedback::Insert : EFeedback::Area;
				Preview = Drop.Rect;
				if (!Commit) return true;

				Drag->Dock = [Weak = weak_from_this(), Drop, Point, Group = Drag->Group, Bounds = Geometry.Bounds](
					const FKey& Key, const FTabManager& From, const std::shared_ptr<MWindow>& Target) {
					auto Stack = std::static_pointer_cast<MDockStack>(Weak.lock());
					if (!Stack || !Target->ContainsWidget(Stack)) return;
					const auto& Now = Stack->GetArrangedGeometry();
					if (Now.Bounds != Bounds || !Now.Contains(Point) || Stack->Hit(Now, Point, Key) != Drop
						|| !Stack->Accepts(Drop, Key, From, Group)) return;
					auto Tabs = ManagerOf(Stack->DockArea);
					if (Group) Tabs->DockArea(Key, Drop.Row->Key, Drop.Kind, Drop.Before, Drop.Direction);
					else if (Drop.Kind == EPlacement::Split) Tabs->PlaceNode(Key, Drop.Row->Key, Drop.Direction);
					else Tabs->MoveTab(Key, Drop.Row->Key, Drop.Before);
				};
				return true;
			}
			auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override { return ResolveDrop(Geometry, Event, false) ? FMonaReply::Handled() : FMonaReply::Unhandled(); }
			auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override { return ResolveDrop(Geometry, Event, true) ? FMonaReply::Handled() : FMonaReply::Unhandled(); }
			auto OnPaintDragOver(FMonaWindowElementList& Out, FMonaRect, FMonaRect Clip) const -> void override
			{
				const auto& Brush = Feedback == EFeedback::Insert ? Style.Insertion
					: Feedback == EFeedback::Area ? Style.Preview : Style.Invalid;
				Brush.Paint(Out, Preview, Clip);
			}

		protected:
			auto OnStyleChanged() -> void override
			{
				ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaDockStyle>("Dock"));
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

			auto Depth() const -> size_t
			{
				return Stack ? 1 : 1 + std::max(Children[0]->Depth(), Children[1]->Depth());
			}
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
		auto Locate(FPath& Path, FSlot Slot, const FKey& Key, const FBranch* Anchor = nullptr) -> bool
		{
			auto& Node = *Slot.Link;
			if (!Node) return false;
			Path.push_back(Slot);
			if (Node.get() == Anchor) return true;
			if (Node->Stack)
			{
				if (!Anchor && (Key == FKey{} || Node->Stack->Well->FindTab(Key))) return true;
			}
			else
				for (size_t I = 0; I < 2; ++I)
					if (Locate(Path, {Node->Slots[I].get(), &Node->Children[I]}, Key, Anchor)) return true;
			Path.pop_back();
			return false;
		}

		auto LocateSplit(FPath& Path, FSlot Root, const FKey& Key) -> bool
		{
			return Locate(Path, Root, Key) && Path.size() < MaxDepth;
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

		// A closed tool may return beside the surviving subtree, or between
		// the same neighbors. A reset or tree replacement invalidates weak anchors.
		struct FReturnSlot
		{
			FKey Key;
			std::weak_ptr<FBranch> Anchor;
			FKey Neighbor;
			bool Before = false;
			EDockDirection Side{};
			double Share = 0;
		};
		std::vector<FReturnSlot> ReturnSlots;

		auto Apply(FDockTransfer& Tx) const -> bool
		{
			auto Owner = ManagerOf(DockArea);
			if (!Owner || Owner->bApplyingTransfer) return false;
			if (auto Parent = Owner->Host.ParentWindow.lock(); Parent && Mona::FSlateApplication::IsInitialized()
				&& Mona::FSlateApplication::Get().IsBlockedByModal(Parent->GetNativeWindow())) return false;
			const TGuardValue Applying(Owner->bApplyingTransfer, true);
			auto* Incoming = Owner->Incoming;
			auto Begin = Owner->Host.BeginEdit;
			if (!Begin && !Incoming) return Tx.Apply();
			const bool Detaching = std::ranges::any_of(Tx.Changes, [](const auto& Change) {
				return Change.Before && Change.Before->IsMounted();
			});
			auto Edit = Begin ? Begin(Detaching) : FTabManager::FGuard{};
			if (Begin && !Edit) return false;
			auto Current = [&] { return (!Edit || Edit()) && (!Incoming || Incoming->Current()); };
			return Current() && Tx.Apply(Current);
		}

		auto FindStack(const FKey& Key) const -> std::shared_ptr<MDockStack>
		{
			return Root ? Root->Find(Key) : nullptr;
		}

		auto RememberSlot(FDockTransfer& Tx, const FPath& Path, const FKey& Key) -> void
		{
			auto Node = *Path.back().Link;
			FReturnSlot Slot{Key, Node};
			const auto& Rows = Node->Stack->Well->GetTabs();
			if (Rows.size() > 1)
			{
				const auto Index = Node->Stack->Well->FindTab(Key)->Index;
				Slot.Before = Index == 0;
				Slot.Neighbor = Rows[Slot.Before ? 1 : Index - 1]->Key;
			}
			else if (Path.size() > 1)
			{
				const auto& Parent = *Path[Path.size() - 2].Link;
				const bool First = Parent->Children[0] == Node;
				Slot.Anchor = Parent->Children[First ? 1 : 0];
				using enum EDockDirection;
				Slot.Side = Parent->Kind == EKind::Vertical ? (First ? Above : Below) : (First ? Left : Right);
				Slot.Share = First ? Parent->FirstShare : 1 - Parent->FirstShare;
			}
			Tx.Commit.emplace_back([this, Slot] {
				std::erase_if(ReturnSlots, [&](const auto& Old) { return Old.Key == Slot.Key; });
				ReturnSlots.push_back(Slot);
			});
		}

		static auto DetachTab(FDockTransfer& Tx, MDockingArea& Area, const FKey& Key,
			FLink* Wrap = nullptr, bool Remember = false) -> bool
		{
			FPath From;
			if (!Locate(From, {&Area, &Area.State->Root}, Key)) return false;
			if (Remember) Area.State->RememberSlot(Tx, From, Key);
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
			if (!Profile.FindPanel(Key)) return {};
			// A queued action belongs to the registration that created the row.
			auto Provider = Manager->CaptureRow(Key);
			if (!Manager->Global.expired() && (!Provider || !Provider())) return {};
			auto Caption = MakeTabContent ? MakeTabContent(Key) : nullptr;
			if (Caption && !Caption->CanBeChild()) return {};
			return MNew<MDockTab>({.Key = Key, .Provider = std::move(Provider),
				.Stack = bDocumentTabs ? nullptr : Stack, .Caption = std::move(Caption),
				.bCanClose = Profile.Admit(Key, {EPlacement::Close}) != nullptr,
				.ResolveManager = [Owner = std::weak_ptr(Stack)](const MDockTab& Row) -> std::shared_ptr<FTabManager> {
					auto Parent = Owner.lock();
					if (!Parent || Row.GetParent() != Parent->Well) return {};
					auto Area = Parent->DockArea.lock();
					if (!Area || Area->State->FindStack(Row.Key) != Parent) return {};
					return Area->GetTabManager();
				}});
		}

		auto MakeSplit(FDockTransfer& Tx, EKind Kind, double First, FLink Left, FLink Right) -> FLink
		{
			auto Branch = std::make_shared<FBranch>();
			Branch->Kind = Kind;
			Branch->FirstShare = First;
			Branch->Children = {Left, Right};
			for (size_t I = 0; I < 2; ++I)
			{
				Branch->Slots[I] = MNew<MSizeBox>({});
				Tx.Replace(*Branch->Slots[I], nullptr, Branch->Children[I]->Widget());
			}
			const auto Axis = Kind == EKind::Horizontal ? EMonaOrientation::Horizontal : EMonaOrientation::Vertical;
			Branch->Split = MNew<MSplitter>({.Orientation = Axis, .Panes = {{Branch->Slots[0], float(First), MinPaneSize}, {Branch->Slots[1], float(1 - First), MinPaneSize}},
				.OnResizeRequested = [Area = DockArea, Owner = std::weak_ptr(Branch)](size_t A, float L, size_t B, float R) {
					auto Tabs = ManagerOf(Area);
					auto Parent = Owner.lock();
					if (!Tabs || !Parent || L + R <= 0) return;
					Parent->FirstShare = double(L) / (double(L) + R);
					Parent->Split->SetShare(A, L);
					Parent->Split->SetShare(B, R);
					Tabs->RequestSavePersistentLayout();
				}});
			return Branch;
		}

		auto MakeStack(FDockTransfer& Tx, std::span<const FKey> Keys, const FKey& Selected) -> FLink
		{
			auto Branch = std::make_shared<FBranch>();
			auto& Stack = Branch->Stack;
			Stack = MNew<MDockStack>({.Area = DockArea, .bDocumentTabs = bDocumentTabs});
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

	auto MDockingArea::Construct(FArguments Args) -> void
	{
		Manager = std::move(Args.Manager);
		ManagedWindow = Args.Window;
		Placement = std::move(Args.Placement);
		State->Resolve = Args.Mount.Resolve;
		State->MakeTabContent = Args.Mount.MakeTabContent;
		State->bDocumentTabs = Args.Mount.bDocumentTabs && !Args.Window;
		State->DockArea = std::static_pointer_cast<MDockingArea>(shared_from_this());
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

	auto MDockingArea::Reset(const FNode& Node, TConstArrayView<std::shared_ptr<MDockingArea>> Retiring) -> bool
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

	auto MDockingArea::HasCurrentProvider(const FKey& Key) const -> bool
	{
		auto Stack = State->FindStack(Key);
		auto Tab = Stack ? Stack->Well->FindTab(Key) : nullptr;
		return Tab && (!Tab->Provider || Tab->Provider());
	}

	auto MDockingArea::BringTabToFront(const FKey& Key) -> bool
	{
		auto Stack = State->FindStack(Key);
		FDockTransfer Tx;
		return Stack && Stack->BringToFront(Tx, Stack->Well->FindTab(Key), State->Resolve) && State->Apply(Tx);
	}

	auto MDockingArea::CloseTab(const FKey& Key, bool Remember) -> bool
	{
		FDockTransfer Tx;
		return FState::DetachTab(Tx, *this, Key, nullptr, Remember) && State->Apply(Tx);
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

	auto MDockingArea::CanSplitAt(const FKey& Target) -> bool
	{
		FPath To;
		return LocateSplit(To, {this, &State->Root}, Target);
	}

	auto MDockingArea::PlaceNode(const FKey& Key, const FKey& Target, EDockDirection Direction, double Share,
		MDockingArea* Source) -> bool
	{
		FPath To;
		const FSlot Root{this, &State->Root};
		if (Target == FKey{})
		{
			const auto It = std::ranges::find(State->ReturnSlots, Key, &FState::FReturnSlot::Key);
			if (It != State->ReturnSlots.end())
			{
				auto Anchor = It->Anchor.lock();
				if (Anchor && Locate(To, Root, {}, Anchor.get()))
				{
					if (Anchor->Stack && Anchor->Stack->Well->FindTab(It->Neighbor))
						return InsertTab(Key, It->Neighbor, It->Before, nullptr);
					if (It->Share > 0 && FitsSplit(Anchor->Widget()->GetArrangedGeometry().GetLocalSize(), It->Side, It->Share))
					{
						Direction = It->Side;
						Share = It->Share;
					}
					else To.clear();
				}
			}
			if (To.empty()) To.push_back(Root);
			const auto& Branch = *To.back().Link;
			if (To.size() + Branch->Depth() > MaxDepth) return InsertTab(Key, {}, false, nullptr);
		}
		else if (!LocateSplit(To, Root, Target)) return false;
		const auto& Existing = *To.back().Link;
		using enum EDockDirection;
		const bool Horizontal = Direction == Left || Direction == Right;
		const bool Before = Direction == Left || Direction == Above;
		const auto Size = Existing->Widget()->GetArrangedGeometry().GetLocalSize();
		if (!FitsSplit(Size, Direction, Share)) return Target == FKey{} && InsertTab(Key, {}, false, nullptr);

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

	auto MDockingArea::CanAcceptArea(const MDockingArea& Source, const FKey& Target, EPlacement Kind) -> bool
	{
		auto Owner = GetTabManager();
		if (!Owner || !Source.State->Root) return false;
		if (Kind == EPlacement::Split)
		{
			FPath Path;
			if (!Locate(Path, {this, &State->Root}, Target)
				|| Path.size() + Source.State->Root->Depth() > MaxDepth) return false;
		}
		bool Allowed = true;
		Source.State->Root->Visit([&](const MDockStack& Stack) {
			for (const auto& Tab : Stack.Well->GetTabs())
				Allowed = Allowed && (!Tab->Provider || Tab->Provider()) && Owner->CanDock(Tab->Key, Target, Kind, Owner.get());
		});
		return Allowed;
	}

	auto MDockingArea::AcceptArea(MDockingArea& Source, const FKey& Selected, const FKey& Target, bool Before,
		std::optional<EDockDirection> Side) -> bool
	{
		FPath To;
		if (!Locate(To, {this, &State->Root}, Target)) return false;
		const auto& Existing = *To.back().Link;
		const auto& Stack = Existing->Stack;
		FDockTransfer Tx;
		if (Target != FKey{})
		{
			const auto& Row = Stack->Well->FindTab(Target);
			if (Row->Provider) Tx.Providers.push_back(Row->Provider);
		}
		Source.State->Root->Visit([&](const MDockStack& Other) {
			for (const auto& Tab : Other.Well->GetTabs())
				if (Tab->Provider) Tx.Providers.push_back(Tab->Provider);
		});
		if (Side)
		{
			if (!FitsSplit(Existing->Widget()->GetArrangedGeometry().GetLocalSize(), *Side, .5)) return false;
			// Rebind row and splitter callbacks to the receiving area before publishing.
			auto Added = State->Restore(Tx, Source.GatherPersistentLayout());
			if (!Added) return false;
			using enum EDockDirection;
			const auto Axis = *Side == Left || *Side == Right ? EKind::Horizontal : EKind::Vertical;
			auto Wrap = *Side == Left || *Side == Above ? State->MakeSplit(Tx, Axis, .5, Added, Existing)
				: State->MakeSplit(Tx, Axis, .5, Existing, Added);
			if (!Wrap) return false;
			To.back().Replace(Tx, Wrap);
		}
		else
		{
			auto Tabs = Stack->Well->GetTabs();
			auto At = std::ranges::find(Tabs, Target, &MDockTab::Key);
			if (At != Tabs.end() && !Before) ++At;
			Source.State->Root->Visit([&](const MDockStack& Other) {
				for (const auto& Tab : Other.Well->GetTabs())
					At = Tabs.insert(At, State->MakeTab(Stack, Tab->Key)) + 1;
			});
			if (!Stack->SetTabs(Tx, std::move(Tabs), Selected, State->Resolve)) return false;
		}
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
		Mona::FSlateApplication::Get().Defer([View = State->DockArea] {
			if (auto Area = View.lock())
				if (auto Owner = Area->GetTabManager()) Owner->CloseArea(*Area);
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

	auto MDockingArea::IsVisible(const FKey& Key) const -> bool
	{
		auto Stack = State->FindStack(Key);
		return Stack && Stack->Selected() == Key;
	}
}

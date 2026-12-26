#include "Docking/DockProjection.h"

#include "Widgets/MControls.h"
#include "Widgets/MSplitter.h"

namespace Durin
{
	namespace
	{
		using namespace Dock;
		using FDrop = FDockProjection::FDrop;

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

		class MDockTab final : public MPressable
		{
		public:
			explicit MDockTab(bool Foreground) : bForeground(Foreground) { OnStyleChanged(); }
			FKey Key;
			std::weak_ptr<MWidget> Stack;
			const bool bForeground;
			FDockProjection::FRequest Request;
			FDrop Drop;
			std::function<bool()> Current;

		private:
			FMonaBrush Active;
			auto OnStyleChanged() -> void override
			{
				const auto& Style = FMonaStyleSet::Resolve(GetStyleSet()).Dock;
				ApplyFrame(bForeground ? Style.Foreground : Style.Tab);
				if (Active != Style.Active)
				{
					Active = Style.Active;
					Invalidate(EMonaDirty::Paint);
				}
			}
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				MPressable::OnPaint(Out, Bounds, Clip);
				if (auto Owner = Stack.lock(); bForeground && Owner && Owner->HasFocusWithin())
					Active.PaintBottom(Out, Bounds, Clip);
			}
			auto Activate(EMonaInputSource) -> void override { Request({EAction::Focus, Key}); }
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

		class MDockClose final : public MPressable
		{
		public:
			explicit MDockClose(std::function<void()> InClose) : Close(std::move(InClose)) { OnStyleChanged(); }
		private:
			FMonaBrush Icon;
			std::function<void()> Close;
			auto Activate(EMonaInputSource) -> void override { Close(); }
			auto OnStyleChanged() -> void override
			{
				const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
				ApplyFrame(Style.Tool.Frame);
				if (Icon == Style.Dock.Close) return;
				const bool Resize = Icon.Size != Style.Dock.Close.Size;
				Icon = Style.Dock.Close;
				Invalidate(Resize ? EMonaDirty::MeasureLeaf : EMonaDirty::Paint);
			}
			auto ComputeDesiredSize() const -> FVector2f override { return Icon.Size + FVector2f(6); }
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				MPressable::OnPaint(Out, Bounds, Clip);
				const auto Min = (Bounds.Min + Bounds.Max - Icon.Size) * .5f;
				Icon.Paint(Out, {Min, Min + Icon.Size}, Clip, GetSurfaceScale());
			}
		};

		// One drop path per stack. A tab half selects insertion order. Body edges
		// split, the center stacks. Paint and commit use the same hit calculation.
		class MDockStack final : public TMonaStyled<MCompoundWidget, &FMonaStyles::Dock>
		{
			auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

		public:
			std::vector<std::shared_ptr<MDockTab>> Tabs;
			std::shared_ptr<MHorizontalBox> Well;
			FKey Selected;
			FDrop Drop;
			auto SetBody(const std::shared_ptr<MWidget>& Child) -> bool { return ReplaceContent(Child); }

		private:
			FMonaDockStyle Style;
			enum class EFeedback { Invalid, Insert, Area } Feedback = EFeedback::Invalid;
			FMonaRect Preview{};
			auto ApplyStyle(const FMonaDockStyle& Next) -> void override
			{
				if (Style == Next) return;
				Style = Next;
				Invalidate(EMonaDirty::Paint);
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
				if (!Drop || !Drag || !Drag->Current() || Drag->Key.Scope != Selected.Scope
					|| !Event.Pointer.DesktopPosition || Event.Pointer.bPointerOccluded) return {};
				const auto Point = Event.Pointer.Position;
				const auto& Geometry = Event.Pointer.Geometry;
				if (!Geometry.Clip.Contains(Point)) return {};
				FEdit Edit{EAction::Move, Drag->Key, Selected};
				for (const auto& Tab : Tabs)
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
				if (Selected == Drag->Key) return {};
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
	}

	auto FDockProjection::Create(const Dock::FProfile& Profile, const Dock::FNode& Node,
		const FResolve& Resolve, FRequest Request, FDrop Drop) -> std::shared_ptr<FDockProjection>
	{
		auto View = std::make_shared<FDockProjection>();
		View->RequestDrop = std::move(Drop);
		View->RequestEdit = std::move(Request);
		View->Root = View->Build(Profile, Node, Resolve);
		return View->Root ? View : nullptr;
	}

	auto FDockProjection::Build(const Dock::FProfile& Profile, const Dock::FNode& Node,
		const FResolve& Resolve) -> std::shared_ptr<MWidget>
	{
		using namespace Dock;
		const auto Send = [Weak = weak_from_this()](FEdit Edit) {
			if (auto Self = Weak.lock(); Self && Self->bLive && Self->RequestEdit)
				Self->RequestEdit(std::move(Edit));
		};
		if (Node.Kind != EKind::Stack)
		{
			if (Node.Children.size() != 2) return {};
			auto A = Build(Profile, Node.Children[0], Resolve);
			if (!A) return {};
			const auto First = Slots.back().Key;
			auto B = Build(Profile, Node.Children[1], Resolve);
			if (!B) return {};
			const auto Second = Slots.back().Key;
			const auto Axis = Node.Kind == EKind::Horizontal ? EMonaOrientation::Horizontal : EMonaOrientation::Vertical;
			return MSplitter::Create(Axis,
				{{A, static_cast<float>(Node.First), 64.f}, {B, static_cast<float>(1 - Node.First), 64.f}},
				[Send, First, Second, Kind = Node.Kind](size_t, float Left, size_t, float Right) {
					if (Left + Right > 0)
						Send({EAction::Resize, First, Second, false, Kind, Left / (Left + Right)});
				});
		}

		auto StackBox = std::make_shared<MVerticalBox>();
		auto Tabs = std::make_shared<MHorizontalBox>();
		auto Slot = std::make_shared<MSizeBox>();
		auto Stack = std::make_shared<MDockStack>();
		Stack->Well = Tabs;
		Stack->Selected = Node.Selected;
		Stack->Drop = RequestDrop;
		std::shared_ptr<MDockTab> Selected;
		for (const auto& Key : Node.Tabs)
		{
			auto Panel = std::ranges::find(Profile.Panels, Key.Panel, &FPanel::Id);
			if (Panel == Profile.Panels.end() || Key.Scope != Profile.Scope || !Panel->Accepts(Key)) return {};
			auto Tab = std::make_shared<MDockTab>(Key == Node.Selected);
			Tab->Key = Key;
			Tab->Stack = Stack;
			Tab->Request = Send;
			Tab->Drop = RequestDrop;
			Tab->Current = [Weak = weak_from_this()] { auto View = Weak.lock(); return View && View->bLive; };
			Tab->SetContent(std::make_shared<MLabel>(Key.Panel),
				{.Padding = {7, 1, 7, 1}, .Vertical = EMonaAlign::Center});
			Stack->Tabs.push_back(Tab);
			if (Tab->bForeground) Selected = Tab;
			Tabs->AddChild(Tab, {}, {.Padding = {2, 0, 0, 0}});
			if (!Panel->bRequired)
			{
				auto Close = std::make_shared<MDockClose>([Send, Key] { Send({EAction::Hide, Key}); });
				Close->SetName(FName(std::format("Close {}", Key.Panel)));
				Tabs->AddChild(Close, {}, {.Padding = {0, 0, 4, 0}, .Vertical = EMonaAlign::Center});
			}
		}
		if (!Selected) return {};
		auto Body = Resolve(Node.Selected);
		if (!Body || std::ranges::contains(Slots, Body, &FSlot::Body)) return {};
		Slots.push_back({Node.Selected, Slot, Body, Selected});
		StackBox->AddChild(Tabs);
		StackBox->AddChild(Slot, FMonaBoxSize::Fill());
		return Stack->SetBody(StackBox) ? Stack : nullptr;
	}

	auto FDockProjection::Attach() -> bool
	{
		for (const auto& Slot : Slots)
			if (!Slot.Box->SetContent(Slot.Body)) return false;
		return true;
	}

	auto FDockProjection::Detach() -> void
	{
		bLive = false;
		for (const auto& Slot : Slots) Slot.Box->SetContent(nullptr);
	}

	auto FDockProjection::Mount(MSizeBox& Host, FDockProjection* Previous, const std::function<bool()>& Publish) -> bool
	{
		const FTransfer Area{&Host, Previous, this};
		return Transfer({&Area, 1}, Publish);
	}

	auto FDockProjection::Transfer(std::span<const FTransfer> Areas, const std::function<bool()>& Publish) -> bool
	{
		std::unordered_set<MSizeBox*> Hosts;
		std::unordered_set<FDockProjection*> Views;
		for (auto [Host, Old, Next] : Areas)
		{
			if (!Host || !Hosts.insert(Host).second || (!Old && !Next)) return false;
			if (Next && (!Views.insert(Next).second || Next->bLive || !Next->Root || Next->Root->GetParent())) return false;
			if (Old && (!Old->bLive || Old->Root->GetParent().get() != Host)) return false;
		}
		for (const auto& Area : Areas) if (Area.Previous) Area.Previous->Detach();
		const bool Attached = std::ranges::all_of(Areas, [](const FTransfer& Area) {
			return (!Area.Next || Area.Next->Attach()) && Area.Host->SetContent(Area.Next ? Area.Next->Root : nullptr);
		});
		if (Attached && (!Publish || Publish()))
		{
			for (const auto& Area : Areas) if (Area.Next) Area.Next->bLive = true;
			return true;
		}
		for (const auto& Area : Areas) if (Area.Next) Area.Next->Detach();
		for (const auto& Area : Areas)
		{
			Area.Host->SetContent(Area.Previous ? Area.Previous->Root : nullptr);
			if (Area.Previous) Area.Previous->bLive = Area.Previous->Attach();
		}
		return false;
	}

	auto FDockProjection::Focus(const Dock::FKey& Key) const -> bool
	{
		auto Slot = std::ranges::find(Slots, Key, &FSlot::Key);
		if (!bLive || Slot == Slots.end()) return false;
		Slot->Tab->RequestFocus();
		return true;
	}

	auto FDockProjection::IsVisible(const Dock::FKey& Key) const -> bool
	{
		return bLive && std::ranges::contains(Slots, Key, &FSlot::Key);
	}
}

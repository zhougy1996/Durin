#include "Widgets/MWidgetDrawer.h"

#include "Framework/Application/SlateApplication.h"
#include "EditorToolbar.h"
#include "Widgets/MWindow.h"

namespace Durin
{
	namespace
	{
		class MDrawerLayer final : public MCompoundWidget
		{
		public:
			struct FArguments { std::shared_ptr<MSizeBox> Slot; };
			auto Construct(FArguments Args) -> void
			{
				auto Background = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
				Background->AddSlot({.Content = Args.Slot, .Placement = FMonaBoxSize::Fill()});
				ReplaceContent(Background);
			}

		private:
			// A drawer overlays the workspace without contributing to its desired size.
			auto ComputeDesiredSize() const -> FVector2f override { return {}; }
			auto IsSelfHitTestVisible() const -> bool override { return false; }
			auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
			{
				Bounds.Min.y = Bounds.Max.y - std::min((Bounds.Max.y - Bounds.Min.y) * .55f, 440.f);
				Arrange(*GetChildren().front(), Bounds);
			}
		};
	}

	auto MDrawerArea::Construct(FArguments Args) -> void
	{
		StatusBar = std::move(Args.StatusBar);
		Slot = MNew<MSizeBox>({});
		Layer = MNew<MDrawerLayer>({Slot});
		Layer->SetCollapsed(true);
		Args.Workspace->AddSlot({.Content = Layer, .Placement = 1});
		AddSlot({.Content = Args.Workspace, .Placement = FMonaBoxSize::Fill()});
		AddSlot({.Content = StatusBar});
	}

	auto MDrawerArea::OpenDrawer(const std::shared_ptr<MWidgetDrawer>& Content, std::function<bool()> CanYield) -> bool
	{
		if (!Content) return false;
		auto Window = Mona::FSlateApplication::FindWidgetWindow(shared_from_this());
		if (!Window || !Window->GetNativeWindow()) return false;
		if (Content != Active)
		{
			if (CanDismiss && !CanDismiss()) return false;
			if (!Slot->SetContent(Content)) return false;
			if (!Active)
			{
				auto Focused = Mona::FSlateApplication::Get().GetFocusedWindow();
				if (Focused != Window->GetNativeWindow()) PreviousWindow = Focused;
				if (auto Target = GetFocusedDescendant(); Target && !StatusBar->ContainsWidget(Target)) ReturnTarget = Target;
			}
			Active = Content;
			CanDismiss = std::move(CanYield);
			Layer->SetCollapsed(false);
		}
		Window->BringToFront();
		return true;
	}

	auto MDrawerArea::DismissDrawer(bool RestoreFocus) -> bool
	{
		if (!Active) return true;
		if (CanDismiss && !CanDismiss()) return false;
		Active.reset();
		CanDismiss = {};
		Slot->SetContent(nullptr);
		Layer->SetCollapsed(true);
		auto Previous = std::exchange(PreviousWindow, {}).lock();
		if (!RestoreFocus) return true;
		if (Previous && Previous->IsVisible() && !Previous->IsMinimized() && !Previous->IsFocused()) Previous->Focus();
		else if (auto Target = ReturnTarget.lock(); Target && ContainsWidget(Target)) Target->RequestFocus();
		return true;
	}

	auto MDrawerArea::RequestDismiss(const std::shared_ptr<MWidgetDrawer>& Content) -> bool
	{
		if (!IsOpen(Content) || (CanDismiss && !CanDismiss())) return false;
		Mona::FSlateApplication::Get().Defer([Weak = weak_from_this(), Drawer = std::weak_ptr(Content)] {
			auto Self = std::static_pointer_cast<MDrawerArea>(Weak.lock());
			if (Self && Self->IsOpen(Drawer.lock())) Self->DismissDrawer();
		});
		return true;
	}

	auto MDrawerArea::OnFocusChanging(const std::shared_ptr<MWidget>& Previous, const std::shared_ptr<MWidget>& Next) -> void
	{
		if (!Active)
		{
			if (Previous && !StatusBar->ContainsWidget(Previous) && ContainsWidget(Previous)) ReturnTarget = Previous;
			return;
		}
		if (Active->ContainsWidget(Next) || StatusBar->ContainsWidget(Next) || !Mona::FSlateApplication::IsInitialized()) return;
		Mona::FSlateApplication::Get().Defer([Weak = weak_from_this(), Drawer = std::weak_ptr(Active)] {
			auto Self = std::static_pointer_cast<MDrawerArea>(Weak.lock());
			if (!Self || !Self->IsOpen(Drawer.lock()) || Self->Active->HasFocusWithin() || Self->StatusBar->HasFocusWithin()) return;
			Self->DismissDrawer(false);
		});
	}
}

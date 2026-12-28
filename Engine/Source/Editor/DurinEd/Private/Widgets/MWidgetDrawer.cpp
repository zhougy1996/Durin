#include "Widgets/MWidgetDrawer.h"

#include "Application/MonaApplication.h"
#include "EditorToolbar.h"
#include "Widgets/MWindow.h"

namespace Durin
{
	namespace
	{
		class MDrawerLayer final : public MCompoundWidget
		{
		public:
			auto Initialize(const std::shared_ptr<MSizeBox>& Slot) -> void
			{
				auto Background = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
				Background->AddChild(Slot, FMonaBoxSize::Fill());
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

	auto MDrawerArea::Create(const std::shared_ptr<MOverlay>& Workspace,
		const std::shared_ptr<MWidget>& InStatusBar) -> std::shared_ptr<MDrawerArea>
	{
		auto Area = std::make_shared<MDrawerArea>();
		Area->StatusBar = InStatusBar;
		Area->Slot = std::make_shared<MSizeBox>();
		auto Layer = std::make_shared<MDrawerLayer>();
		Layer->Initialize(Area->Slot);
		Layer->SetCollapsed(true);
		Area->Layer = Layer;
		Workspace->AddChild(Layer, 1);
		Area->AddChild(Workspace, FMonaBoxSize::Fill());
		Area->AddChild(InStatusBar);
		return Area;
	}

	auto MDrawerArea::OpenDrawer(const std::shared_ptr<MWidgetDrawer>& Content, std::function<bool()> CanYield) -> bool
	{
		if (!Content) return false;
		auto Window = Mona::FMonaApplication::FindWidgetWindow(shared_from_this());
		if (!Window || !Window->GetNativeWindow()) return false;
		if (Content != Active)
		{
			if (CanDismiss && !CanDismiss()) return false;
			if (!Slot->SetContent(Content)) return false;
			if (!Active)
			{
				auto Focused = Mona::FMonaApplication::Get().GetFocusedWindow();
				if (Focused != Window->GetNativeWindow()) PreviousWindow = Focused;
				if (auto Target = GetFocusedDescendant(); Target && !StatusBar->ContainsWidget(Target)) ReturnTarget = Target;
			}
			Active = Content;
			CanDismiss = std::move(CanYield);
			Layer->SetCollapsed(false);
		}
		if (Window->IsMinimized()) Window->RestoreWindow();
		auto Native = Window->GetNativeWindow();
		if (!Native->IsFocused()) Native->Focus();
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
		Mona::FMonaApplication::Get().Defer([Weak = weak_from_this(), Drawer = std::weak_ptr(Content)] {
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
		if (Active->ContainsWidget(Next) || StatusBar->ContainsWidget(Next) || !Mona::FMonaApplication::IsInitialized()) return;
		Mona::FMonaApplication::Get().Defer([Weak = weak_from_this(), Drawer = std::weak_ptr(Active)] {
			auto Self = std::static_pointer_cast<MDrawerArea>(Weak.lock());
			if (!Self || !Self->IsOpen(Drawer.lock()) || Self->Active->HasFocusWithin() || Self->StatusBar->HasFocusWithin()) return;
			Self->DismissDrawer(false);
		});
	}
}

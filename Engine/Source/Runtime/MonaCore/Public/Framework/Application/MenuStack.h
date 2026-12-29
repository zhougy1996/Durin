#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"
#include "Framework/Application/IMenu.h"

namespace Durin
{
	// Pinned for one route. Weak paths store only widget identity.
	struct FMonaArrangedWidget
	{
		std::shared_ptr<MWidget> Widget;
		FMonaGeometry Geometry;
	};

	using FWidgetPath = std::vector<FMonaArrangedWidget>;

	// Bounds are owner-local. Draw elements are relative to the popup client origin.
	struct FMonaPopupLayer
	{
		FMonaRect Bounds;
		std::shared_ptr<const FMonaWindowElementList> Elements;
		// Stable across paints, unique per menu push within the application. Zero for hints.
		uint64 MenuId = 0;
	};

	MONACORE_API auto CalculatePopupWindowPosition(FMonaRect Anchor, FVector2f Desired,
		FMonaRect WorkArea, FPopupTransitionEffect::ESlideDirection Type) -> FMonaRect;

	// One logical menu chain across all roots in an application.
	class FMenuStack
	{
		friend class MWidget;
		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
	public:
		MONACORE_API static auto FindFocus(const std::shared_ptr<MWidget>& Content) -> std::shared_ptr<MWidget>;
		MONACORE_API auto Push(const FWidgetPath& OwnerPath, const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation,
			const FPopupTransitionEffect& Effect, bool FocusImmediately = true, FVector2d SummonLocationSize = {},
			std::optional<EPopupMethod> Method = {}, bool CollapsedByParent = true,
			bool EnablePerPixelTransparency = false, int32 FocusUserIndex = -1) -> std::shared_ptr<IMenu>;
		MONACORE_API auto Push(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation,
			const FPopupTransitionEffect& Effect, bool FocusImmediately = true, FVector2d SummonLocationSize = {},
			bool CollapsedByParent = true, bool EnablePerPixelTransparency = false, int32 FocusUserIndex = -1) -> std::shared_ptr<IMenu>;
		MONACORE_API auto PushHosted(const FWidgetPath& OwnerPath, const std::shared_ptr<IMenuHost>& Host,
			const std::shared_ptr<MWidget>& Content, std::shared_ptr<MWidget>& OutWrappedContent,
			const FPopupTransitionEffect& Effect, EShouldThrottle ShouldThrottle, bool CollapsedByParent = true) -> std::shared_ptr<IMenu>;
		MONACORE_API auto PushHosted(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<IMenuHost>& Host,
			const std::shared_ptr<MWidget>& Content, std::shared_ptr<MWidget>& OutWrappedContent,
			const FPopupTransitionEffect& Effect, EShouldThrottle ShouldThrottle, bool CollapsedByParent = true) -> std::shared_ptr<IMenu>;
		auto DismissAll() -> void { Dismiss(); }
		MONACORE_API auto DismissFrom(const std::shared_ptr<IMenu>& Menu) -> void;
		MONACORE_API auto DismissMenuByWidget(const std::shared_ptr<MWidget>& Widget) -> void;
		auto GetOwner() const -> FMonaWidgetRoot* { return Owner; }
		MONACORE_API auto Dismiss(uint64 MenuId = 0) -> bool;
	private:
		struct FMenu final : IMenu, std::enable_shared_from_this<FMenu>
		{
			FMenuStack* Stack = nullptr;
			std::weak_ptr<MWindow> ParentWindow, OwnedWindow;
			std::weak_ptr<IMenuHost> Host;
			bool bHosted = false;
			bool bAttached = false;
			bool bCollapsedByParent = true;
			std::optional<EPopupMethod> RequestedMethod;
			EPopupMethod Method = EPopupMethod::UseCurrentWindow;
			FPopupTransitionEffect Effect = FPopupTransitionEffect::TopMenu;
			struct FSummon { FVector2d Location, Size; };
			std::optional<FSummon> Summon;
			FOnMenuDismissed OnDismissed;
			FMonaFocusReturn Restore;
			FMonaInputId User;
			auto GetPopupMethod() const -> EPopupMethod override { return Method; }
			auto GetParentWindow() const -> std::shared_ptr<MWindow> override { return ParentWindow.lock(); }
			auto GetOwnedWindow() const -> std::shared_ptr<MWindow> override
			{
				if (auto Owner = Host.lock()) return Owner->GetMenuWindow();
				return OwnedWindow.lock();
			}
			auto GetContent() const -> std::shared_ptr<MWidget> override { return Content; }
			auto GetOnMenuDismissed() -> FOnMenuDismissed& override { return OnDismissed; }
			auto UsingApplicationMenuStack() const -> bool override { return true; }
			auto Dismiss() -> void override;
			auto Retire() -> void;

			std::weak_ptr<MWidget> Anchor;
			std::shared_ptr<MWidget> Content;
			uint64 Id = 0;
			bool bFocusable = false;
			size_t Start = 0;
			FMonaPopupLayer Layer;
			std::optional<double> HoverOpenedAt;
		};
		std::vector<std::shared_ptr<FMenu>> Stack;
		FMonaWidgetRoot* Owner = nullptr;
		uint64 LastMenuId = 0;
		auto DismissOutside(FMonaWidgetRoot& Root, std::span<const FMonaArrangedWidget> Path, FVector2f Position) -> bool;
		auto OwnerRemoved(FMonaWidgetRoot& Root, const MWidget* Subtree) -> void;
		std::weak_ptr<MWidget> PendingRow;
		FMonaActiveTimerHandle ToggleTimer;
		auto CancelPending() -> void { ToggleTimer.Cancel(); PendingRow.reset(); }
		std::optional<double> LastScreenX;
		double DeltaX = 0;
		double MoveTime = 0;
		std::optional<double> HoverOpenTime;
		auto RequestToggle(const std::shared_ptr<MWidget>& Row, float PointerX) -> void;
		auto UpdatePending(FMonaWidgetRoot& Root, double Now) -> void;
		auto Host() const -> std::shared_ptr<MWidget> { return Stack.empty() ? nullptr : Stack.front()->Anchor.lock(); }
		auto Find(const MWidget* Anchor) const -> size_t;
		auto IsPeer(const std::shared_ptr<MWidget>& Candidate) const -> bool;
		auto InsertionIndex(const std::shared_ptr<MWidget>& Anchor) const -> std::optional<size_t>;
		auto Open(const FWidgetPath& Path, const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<FMenu>& Menu,
			const std::shared_ptr<MWidget>& InitialFocus, int32 FocusUserIndex) -> std::shared_ptr<IMenu>;
		auto Attach(FMonaWidgetRoot& Root, const std::shared_ptr<FMenu>& Menu, const std::shared_ptr<MWidget>& Anchor,
			const std::shared_ptr<MWidget>& InitialFocus, const std::shared_ptr<IMenu>& Parent) -> bool;
		auto ParentOf(const std::shared_ptr<MWidget>& Widget) const -> std::shared_ptr<IMenu>;
		auto DismissFrom(FMonaWidgetRoot& Root, size_t Depth) -> void;
		auto DismissAll(FMonaWidgetRoot& Root) -> void { DismissFrom(Root, 0); }
	};

}

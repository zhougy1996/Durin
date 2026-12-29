#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaArrangedWidget;

	enum class EMonaPopupType { Menu, SubMenu, ToolTip };

	// Bounds are owner-local. Draw elements are relative to the popup client origin.
	struct FMonaPopupLayer
	{
		FMonaRect Bounds;
		std::shared_ptr<const FMonaWindowElementList> Elements;
		// Stable across paints, unique per menu push within the application. Zero for hints.
		uint64 MenuId = 0;
	};

	MONACORE_API auto CalculatePopupWindowPosition(FMonaRect Anchor, FVector2f Desired,
		FMonaRect WorkArea, EMonaPopupType Type) -> FMonaRect;

	// One logical menu chain across all roots in an application.
	class FMonaMenuStack
	{
		friend class MWidget;
		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
	public:
		auto GetOwner() const -> FMonaWidgetRoot* { return Owner; }
		MONACORE_API auto Dismiss(uint64 MenuId = 0) -> bool;
	private:
		struct FMenu
		{
			std::weak_ptr<MWidget> Anchor;
			std::shared_ptr<MWidget> Content;
			uint64 Id = 0;
			bool bFocusable = false;
			size_t Start = 0;
			FMonaPopupLayer Layer;
			std::optional<double> HoverOpenedAt;
		};
		std::vector<FMenu> Stack;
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
		auto Host() const -> std::shared_ptr<MWidget> { return Stack.empty() ? nullptr : Stack.front().Anchor.lock(); }
		auto Find(const MWidget* Anchor) const -> size_t;
		auto IsPeer(const std::shared_ptr<MWidget>& Candidate) const -> bool;
		auto InsertionIndex(const std::shared_ptr<MWidget>& Anchor) const -> std::optional<size_t>;
		auto Push(FMonaWidgetRoot& Root, const std::shared_ptr<MWidget>& Anchor, const std::shared_ptr<MWidget>& Content, const std::shared_ptr<MWidget>& InitialFocus) -> void;
		auto DismissFrom(FMonaWidgetRoot& Root, size_t Depth) -> void;
		auto DismissAll(FMonaWidgetRoot& Root) -> void { DismissFrom(Root, 0); }
	};

}

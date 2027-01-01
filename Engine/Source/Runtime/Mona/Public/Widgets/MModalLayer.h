#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	// Center a blocking dialog above its background panel in an MOverlay.
	class MModalLayer final : public MCompoundWidget
	{
	public:
		MModalLayer() { SetCollapsed(true); }
		MONA_API auto Open(const std::shared_ptr<MWidget>& Content, const std::shared_ptr<MWidget>& InitialFocus,
			const std::shared_ptr<MWidget>& Background, const std::shared_ptr<MWidget>& ReturnFocus) -> void;
		MONA_API auto Close() -> void;
		std::function<void()> OnClosed;

	private:
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		MONA_API auto OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override
		{
			return {EMonaNavigationRule::WrapSequential};
		}

		std::weak_ptr<MWidget> Panel, PendingFocus;
		FMonaFocusReturn ReturnTarget;
	};
}

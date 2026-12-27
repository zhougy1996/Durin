#include "Widgets/MViewport.h"

namespace Durin
{
	auto MViewport::SetDesiredSize(const FVector2f& InDesiredSize) -> void
	{
		if (!CanChange() || DesiredSize == InDesiredSize) return;
		DesiredSize = InDesiredSize;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
	}

	auto MViewport::SetDisplaySource(const std::shared_ptr<IViewportDisplaySource>& InDisplaySource) -> void
	{
		if (!CanChange() || DisplaySource.lock() == InDisplaySource) return;
		DisplaySource = InDisplaySource;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MViewport::GetDisplaySource() const -> std::shared_ptr<IViewportDisplaySource>
	{
		return DisplaySource.lock();
	}
}

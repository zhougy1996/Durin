#pragma once

#include "CoreMinimal.h"

#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaWidgetUpdateFlags : uint8 { None, Paint, MeasureAndPaint };

	struct FMonaWidgetProxy
	{
		std::weak_ptr<MWidget> Widget;
		FMonaGeometry Geometry;
		FMonaInvalidationWidgetIndex Parent;
		size_t SubtreeEnd = 0;
		EMonaWidgetUpdateFlags Work = EMonaWidgetUpdateFlags::None;
	};

	struct FMonaInvalidationContext
	{
		FMonaGeometry Geometry;
		// Nearest arranged ancestor. Overflow can skip an empty interaction rectangle.
		FMonaInvalidationWidgetIndex Parent;
	};

	class FMonaInvalidationWidgetList
	{
	public:
		auto Arrange(MWidget& Widget, FMonaInvalidationContext Context) -> void;
		auto Find(const MWidget& Widget) const -> const FMonaWidgetProxy*;
		std::vector<FMonaWidgetProxy> Proxies;
	};

	struct FMonaInvalidationResult
	{
		bool bMeasure;
		bool bArrange;
	};

	// Requests accumulate until layout is consumed. Paint survives input-only layout passes.
	class FMonaInvalidationRoot
	{
	public:
		auto Invalidate(EMonaInvalidateWidgetReason Reason, MWidget* Widget = nullptr) -> void;
		auto RequestFullRebuild() -> void
		{
			DirtyLeaves.clear();
			bMeasure = bArrange = bFullPaint = true;
		}
		auto RequestFullPaint() -> void { bFullPaint = true; }
		auto NeedsLayout() const -> bool { return bArrange || !DirtyLeaves.empty(); }
		auto NeedsPaint() const -> bool { return bFullPaint || bPartialPaint; }
		auto ProcessLayout() -> FMonaInvalidationResult;
		auto ConsumeFullPaint() -> bool
		{
			bPartialPaint = false;
			return std::exchange(bFullPaint, false);
		}
		auto GetFallbackCount() const -> uint64 { return FallbackCount; }

		FMonaInvalidationWidgetList Widgets;

	private:
		auto Fallback() -> void;
		std::vector<FMonaInvalidationWidgetIndex> DirtyLeaves;
		uint64 FallbackCount = 0;
		bool bMeasure = true;
		bool bArrange = true;
		bool bFullPaint = true;
		bool bPartialPaint = false;
	};
}

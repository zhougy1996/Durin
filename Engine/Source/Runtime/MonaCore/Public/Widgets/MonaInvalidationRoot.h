#pragma once

#include "CoreMinimal.h"

#include "Widgets/MWidget.h"

namespace Durin
{
#if !DURIN_BUILD_SHIPPING
	struct FMonaWidgetInspection
	{
		FName Name;
		std::string Type;
		FMonaGeometry Geometry;
		bool Focused;
		bool Captured;
	};
#endif

	enum class EMonaWidgetUpdateFlags : uint8 { None, PaintSelf, Paint, MeasureAndPaint };

	struct FMonaWidgetProxy
	{
		std::weak_ptr<MWidget> Widget;
		FMonaGeometry Geometry;
		FMonaInvalidationWidgetIndex Parent;
		uint64 MountGeneration;
		size_t SubtreeEnd = 0;
		EMonaWidgetUpdateFlags Work = EMonaWidgetUpdateFlags::None;
		// Indices into the last publication, retained across scroll-only arrangement.
		size_t Before = SIZE_MAX, After = SIZE_MAX;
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
		auto Repair(size_t Start, const FMonaGeometry& Surface,
			const std::function<void(size_t, FMonaRect, FMonaRect)>& MoveHit) -> bool;
		auto Find(const MWidget& Widget) const -> const FMonaWidgetProxy*;
		std::vector<FMonaWidgetProxy> Proxies;
		auto BeginArrangement(bool Preserve) -> void;
		auto EndArrangement() -> void { Previous.clear(); bReusePaint = false; }
		auto Published() const -> std::span<const FMonaWidgetProxy> { return Previous.empty() ? Proxies : Previous; }

	private:
		std::vector<FMonaWidgetProxy> Previous;
		bool bReusePaint = false;
	};

	struct FMonaInvalidationResult
	{
		bool bMeasure;
		bool bArrange;
		bool bPreservePaint;
		std::vector<size_t> Repairs;
	};

	// Requests accumulate until layout is consumed. Paint survives input-only layout passes.
	class FMonaInvalidationRoot
	{
	public:
		auto Invalidate(EMonaInvalidateWidgetReason Reason, MWidget* Widget = nullptr) -> void;
		auto RequestFullRebuild() -> void
		{
			DirtyMeasures.clear();
			Repairs.clear();
			bMeasure = bArrange = bFullPaint = true;
		}
		auto RequestFullPaint() -> void { bFullPaint = true; }
		auto NeedsLayout() const -> bool { return bArrange || !Repairs.empty() || !DirtyMeasures.empty(); }
		auto NeedsPaint() const -> bool { return bFullPaint || bPartialPaint; }
		auto ProcessLayout() -> FMonaInvalidationResult;
		auto ConsumeFullPaint() -> bool
		{
			bPartialPaint = false;
			return std::exchange(bFullPaint, false);
		}

		FMonaInvalidationWidgetList Widgets;

	private:
		friend class FMonaWidgetRoot;
		friend class MWidget;
		std::vector<FMonaInvalidationWidgetIndex> DirtyMeasures;
		std::vector<size_t> Repairs;
		bool bMeasure = true;
		bool bArrange = true;
		bool bFullPaint = true;
		bool bPartialPaint = false;
	};
}

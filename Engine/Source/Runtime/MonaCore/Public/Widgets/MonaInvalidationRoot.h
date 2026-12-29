#pragma once

#include "CoreMinimal.h"

#include "Widgets/MWidget.h"

namespace Durin
{
#if !DURIN_BUILD_SHIPPING
	enum class EMonaTraceEvent : uint8
	{
		Wake, Invalidate, RequestedRebuild, StructuralChange, MissingProxy, StaleMeasure, DesiredSizeChanged
	};

	// Value snapshots may outlive both the inspected tree and its module.
	struct FMonaWidgetIdentity
	{
		uint64 Id = 0;
		uint64 Mount = 0;
		FName Name;
		std::string Type;
		std::string CreatedAt;
	};

	struct FMonaTraceEntry
	{
		EMonaTraceEvent Event;
		FMonaWidgetIdentity Widget;
		EMonaInvalidateWidgetReason Reason;
		uint64 BindingOwner;
		uint64 BindingMount;
		std::string Binding;
	};

	struct FMonaWidgetInspection
	{
		FMonaWidgetIdentity Widget;
		FMonaGeometry Geometry;
		bool Focused;
		bool Captured;
		std::vector<std::string> Bindings;
	};
#endif

	enum class EMonaWidgetUpdateFlags : uint8 { None, PaintSelf, Paint, MeasureAndPaint };

	struct FMonaWidgetProxy
	{
		std::weak_ptr<MWidget> Widget;
		FMonaGeometry Geometry;
		FMonaInvalidationWidgetIndex Parent;
		FMonaRect Allotment;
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
		std::vector<size_t> Volatile;
		auto BeginArrangement(bool Preserve) -> void;
		auto EndArrangement() -> void { Previous.clear(); }

	private:
		std::vector<FMonaWidgetProxy> Previous;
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
		auto SetVolatile(MWidget& Widget) -> void;
		auto UpdateVolatilePaint(double TimeSeconds) -> void;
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
		auto GetFallbackCount() const -> uint64 { return FallbackCount; }

		FMonaInvalidationWidgetList Widgets;

	private:
		auto Fallback() -> void;
		friend class FMonaWidgetRoot;
		friend class MWidget;
#if !DURIN_BUILD_SHIPPING
		// A binding can update a different widget, including a child in another column.
		struct FBindingSource
		{
			uint64 Owner = 0;
			uint64 Mount = 0;
			std::source_location Site;
			std::string_view Name;
		} Evaluating;
		std::unique_ptr<std::deque<FMonaTraceEntry>> Events;
		static auto Describe(const MWidget& Widget) -> FMonaWidgetIdentity;
		auto Trace(EMonaTraceEvent Event, const MWidget* Widget = nullptr,
			EMonaInvalidateWidgetReason Reason = EMonaInvalidateWidgetReason::None) -> void;
#endif
		std::vector<FMonaInvalidationWidgetIndex> DirtyMeasures;
		std::vector<size_t> Repairs;
		uint64 FallbackCount = 0;
		bool bMeasure = true;
		bool bArrange = true;
		bool bFullPaint = true;
		bool bPartialPaint = false;
	};
}

#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaTableScrollMetrics
	{
		float Offset, Viewport, Content;
		auto MaxOffset() const -> float { return std::max(0.f, Content - Viewport); }
		auto ThumbFraction() const -> float { return Content > Viewport ? Viewport / Content : 1.f; }
		auto Position() const -> float { return MaxOffset() > 0 ? std::clamp(Offset / MaxOffset(), 0.f, 1.f) : 0.f; }
	};

	// A vertical virtual viewport. Derived views map visible lines to model items and widgets.
	class MTableViewBase : public MFixedPanel
	{
	public:
		MONACORE_API virtual auto RequestListRefresh() -> void;
		virtual auto RebuildList() -> void = 0;
		using FOnScrolled = std::function<void(FMonaTableScrollMetrics)>;
		auto GetOffset() const -> float { return Offset; }
		auto GetLineHeight() const -> float { return LineHeight; }
		auto IsPendingRefresh() const -> bool { return bRefresh; }
		// Measured lists use the line height as a minimum and an offscreen estimate.
		MONACORE_API auto GetLineOffset(int32 Index) const -> float;
		MONACORE_API auto GetLineAtOffset(float Position) const -> int32;
		MONACORE_API auto GetContentHeight() const -> float;
		MONACORE_API auto GetScrollMetrics() const -> FMonaTableScrollMetrics;
		MONACORE_API auto SetScrollOffset(float Value) -> bool;
		MONACORE_API auto ScrollBy(float Delta) -> bool;
		MONACORE_API auto SetOnScrolled(FOnScrolled Callback) -> void;
		MONACORE_API auto ScrollAtEdge(FVector2f Position, float DeltaSeconds) -> bool;

	protected:
		static constexpr float DefaultItemHeight = 20;
		auto GetRefreshVersion() const -> uint64 { return Generation; }
		MONACORE_API auto LineBounds(int32 Index) const -> FMonaRect;
		virtual auto GetLineCount() const -> int32 = 0;
		virtual auto PrepareRefresh() -> void {}
		virtual auto ResolveOffset(bool Reset) -> float { return Offset; }
		virtual auto OnManualScroll() -> void {}
		virtual auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void = 0;
		MONACORE_API auto UpdateChildrenAfterLayout() -> void override;
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		MONACORE_API auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;

	private:
		auto GetClipping() const -> EMonaClipping final { return EMonaClipping::ClipToBounds; }
		auto IsVerticalScrollOwner() const -> bool final { return true; }
		MONACORE_API auto RevealRect(FMonaRect Target) -> float final;
		auto HasDynamicChildren() const -> bool final { return true; }
		auto ApplyOffset(float Value) -> bool;
		friend class MListViewBase;
		template<typename> friend class TTypedTableView;
		friend class MTableRowBase;
		// Only rows taller than the estimate contribute to subsequent offsets.
		struct FLineExtra { int32 Index; float Cumulative; };
		std::vector<FLineExtra> LineExtras;
		bool bMeasureRows = false;
		float LineHeight = DefaultItemHeight;
		float Offset = 0, PublishedOffset = 0;
		uint64 Generation = 0;
		uint64 RowInteractionRevision = 0;
		bool bRefresh = false;
		FOnScrolled OnScrolled;
	};
}

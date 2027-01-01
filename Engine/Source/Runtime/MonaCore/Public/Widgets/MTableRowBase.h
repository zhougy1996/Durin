#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MListViewBase;
	enum class EMonaItemDropZone { AboveItem, OntoItem, BelowItem };

	// Direct child of a list, tree or tile view. Selection and keyboard focus belong to the list.
	class MTableRowBase : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		auto SetContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool { return ReplaceContent(Child, Slot); }
		auto GetContent() const -> std::shared_ptr<MWidget> { return GetChildren().Num() == 0 ? nullptr : GetChildren().GetChildAt(0); }
		MONACORE_API auto GetOwnerList() const -> std::shared_ptr<MListViewBase>;
		MONACORE_API auto GetIndexInList() const -> std::optional<int32>;
		MONACORE_API auto IsItemSelected() const -> bool;
		MONACORE_API auto IsItemSelectable() const -> bool;
		MONACORE_API auto HasSelectorFocus() const -> bool;
		MONACORE_API auto GetItemDropZone() const -> std::optional<EMonaItemDropZone>;

	protected:
		// Return the proposed zone, redirect it, or reject with nullopt. Commit only in OnAcceptDrop.
		MONACORE_API virtual auto OnCanAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone) const
			-> std::optional<EMonaItemDropZone>;
		MONACORE_API virtual auto OnAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone) -> bool;
		auto OnDragLeave(const FMonaDragDropEvent&) -> void override { DropZone.reset(); }
		MONACORE_API auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void override;
		virtual auto InitializeRow() -> void {}
		virtual auto ResetRow() -> void {}
		virtual auto CanReuseRow() const -> bool { return true; }
		MONACORE_API virtual auto CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation>;
		MONACORE_API auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;

	private:
		friend class MListViewBase;
		template<typename> friend class TTypedTableView;
		MONACORE_API auto IsCaptureGeometryValid() const -> bool override;
		auto ResolveDropZone(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>;
		std::optional<EMonaItemDropZone> DropZone;
		float HoverSeconds = 0;
		std::weak_ptr<MListViewBase> Owner;
		int32 Index = -1;
		FVector2f PressPosition{};
		uint64 PressRevision = 0;
		bool bChangedSelectionOnMouseDown = false;
		bool bDragDetected = false;
	};

	// Logical units. Offset and viewport describe the scrolling body only.
}

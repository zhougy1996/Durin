#pragma once

#include "CoreMinimal.h"
#include "Widgets/MTableViewBase.h"
#include "Widgets/MTableRowBase.h"
#include "Widgets/MListTypes.h"

namespace Durin
{
	// Geometry and pointer gestures only address mounted rows. The typed owner resolves
	// the current item before selection, drag or click callbacks.
	class MListViewBase : public MTableViewBase
	{
	public:
		using FRowReleased = std::function<void(const std::shared_ptr<MTableRowBase>&)>;
		virtual auto ItemCount() const -> int32 = 0;
		MONACORE_API auto EnableMeasuredRows() -> void;
		auto SetTabThroughRows(bool Enabled) -> void { bTabThroughRows = Enabled; }
		// Display positions start at zero within the mounted window. GetVisibleRow takes a source index.
		MONACORE_API auto GetNumRealizedRows() const -> size_t;
		MONACORE_API auto GetRealizedRowAt(size_t Position) const -> std::shared_ptr<MTableRowBase>;
		MONACORE_API auto GetVisibleRow(int32 Index) const -> std::shared_ptr<MTableRowBase>;
		virtual auto ScrollToRow(int32 Index) -> void = 0;
		// Hosts may reserve Ctrl+Space for an enclosing command scope.
		auto SetControlSpaceSelectionEnabled(bool Enabled) -> void
		{
			if (CanChange()) bControlSpaceSelection = Enabled;
		}
		auto SetSelectAllCommand(std::shared_ptr<const FUICommandInfo> Command) -> void
		{
			if (CanChange()) SelectAllCommand = std::move(Command);
		}

	protected:
		MONACORE_API MListViewBase();
		MONACORE_API auto ConstructRows(float Height, FRowReleased Released) -> void;
		using FGenerateRow = std::function<std::shared_ptr<MTableRowBase>(int32, const std::shared_ptr<MTableViewBase>&)>;
		using FFindPosition = std::function<std::optional<size_t>(size_t)>;
		MONACORE_API auto ReconcileRows(int32 Begin, size_t Count, const FFindPosition& FindPosition, const FGenerateRow& Generate) -> void;
		MONACORE_API auto CanKeepRows(int32 Begin, size_t Count, bool Reset) const -> bool;
		virtual auto MatchesItem(size_t) const -> bool { return true; }
		MONACORE_API auto ResolveTileOffset(float ItemWidth, bool Reset) -> float;
		virtual auto IsTileView() const -> bool { return false; }
		MONACORE_API auto ResolveListOffset(bool Reset) -> float;
		virtual auto ConsumeScrollTarget() -> std::optional<int32> = 0;
		virtual auto FindPreviousItem(size_t) const -> std::optional<int32> { return {}; }
		auto ResolveOffset(bool Reset) -> float override { return ResolveListOffset(Reset); }
		virtual auto SelectorIndex() const -> std::optional<int32> { return {}; }
		virtual auto HasPendingReveal() const -> bool = 0;
		virtual auto RowHasSelector(int32) const -> bool { return false; }
		virtual auto BeginRowDrag(int32) -> std::shared_ptr<FMonaDragDropOperation> { return {}; }
		virtual auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, int32) const -> bool { return false; }
		virtual auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, int32) -> bool { return false; }
		virtual auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, int32, float) -> void {}
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONACORE_API auto MeasureRows() -> float;
		MONACORE_API auto BindRows() -> void;
		MONACORE_API auto ReleaseRow(std::shared_ptr<MTableRowBase> Row) -> void;
		MONACORE_API auto IsSelectAll(const FMonaKeyEvent& Event) const -> bool;
		int32 First = 0;
		int32 ItemsPerLine = 1;
		FMonaSlot ItemSlot{};
		FRowReleased OnRowReleased;
		bool Bound = false;
		bool bControlSpaceSelection = true;

	private:
		friend class MTableRowBase;
		virtual auto RowSelected(int32) const -> bool { return false; }
		virtual auto RowSelectable(int32) const -> bool { return false; }
		virtual auto HandlesClick() const -> bool { return false; }
		virtual auto PressRow(int32, const FMonaPointerEvent&) -> bool { return false; }
		virtual auto ReleasePress(int32, const FMonaPointerEvent&, bool, bool) -> void {}
		virtual auto SignalSelectionChanged(EMonaSelectInfo) -> void {}
		virtual auto NotifyDoubleClick(int32) -> void {}
		MONACORE_API auto RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest override;
		auto GetLineCount() const -> int32 override { return ItemCount() ? 1 + (ItemCount() - 1) / ItemsPerLine : 0; }
		std::shared_ptr<const FUICommandInfo> SelectAllCommand;
		bool bTabThroughRows = false;
	};
}

#pragma once

#include "CoreMinimal.h"
#include "Widgets/MListViewBase.h"

namespace Durin
{
	// Positional output has no item model. Replacing the count retires every binding.
	class MIndexListView final : public MListViewBase
	{
	public:
		struct FArguments
		{
			float ItemHeight = DefaultItemHeight;
			FGenerateRow OnGenerateRow;
			FRowReleased OnRowReleased;
		};
		MONACORE_API auto Construct(FArguments Args) -> void;
		MONACORE_API auto SetItemCount(int32 Count) -> bool;
		MONACORE_API auto RebuildList() -> void override;
		MONACORE_API auto ScrollToRow(int32 Index) -> void override;
		auto ItemCount() const -> int32 override { return NumItems; }

	private:
		MONACORE_API auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void override;
		auto OnManualScroll() -> void override { ScrollTarget.reset(); }
		auto HasPendingReveal() const -> bool override { return ScrollTarget.has_value(); }
		auto ConsumeScrollTarget() -> std::optional<int32> override { return std::exchange(ScrollTarget, {}); }

		FGenerateRow Generate;
		int32 NumItems = 0;
		std::optional<int32> ScrollTarget;
	};
}

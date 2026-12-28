#pragma once

#include "DObject/ObjectKey.h"
#include "Widgets/MControls.h"

namespace Durin
{
	class FAssetEditorToolkit;

	// The well owns presentation only. Re-resolve object keys through the current editor on activation.
	class MDocumentTabWell final : public MBorder
	{
	public:
		auto Refresh(FAssetEditorToolkit& Owner, DObject& Active, float Width) -> bool;

	private:
		struct FDocument
		{
			FObjectKey Key;
			FName Name;
			auto operator==(const FDocument&) const -> bool = default;
		};
		std::shared_ptr<const std::vector<FDocument>> Documents;
		FObjectKey Selected;
		std::vector<std::shared_ptr<MLabel>> DirtyMarkers;
		bool ReadOnly = false;
		std::shared_ptr<MSizeBox> Track;
		std::shared_ptr<MMenuAnchor> Menu;
		std::shared_ptr<MBorder> Overflow;
	};
}

#pragma once

#include "Application/MonaDecoratedDragDropOp.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	class FAssetDragDropOp final : public FMonaDecoratedDragDropOp
	{
	public:
		explicit FAssetDragDropOp(FTopLevelAssetPath InPath, std::function<bool()> InCurrent = {})
			: FMonaDecoratedDragDropOp(InPath.ToString()), Path(std::move(InPath)), Current(std::move(InCurrent)) {}
		auto IsCurrent() const -> bool { return IsSourceCurrent() && (!Current || Current()); }
		const FTopLevelAssetPath Path;
	private:
		std::function<bool()> Current;
	};
}

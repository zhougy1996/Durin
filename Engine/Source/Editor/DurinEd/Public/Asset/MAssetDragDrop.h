#pragma once

#include "Application/MonaDecoratedDragDropOp.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	// A collection cannot satisfy a single-property assignment.
	class FAssetCollectionDragDropOp final : public FMonaDecoratedDragDropOp
	{
	public:
		FAssetCollectionDragDropOp(std::vector<FTopLevelAssetPath> InPaths, std::function<bool()> InCurrent)
			: FMonaDecoratedDragDropOp(std::format("{} assets", InPaths.size())),
			  Paths(std::move(InPaths)), Current(std::move(InCurrent)) {}
		auto IsCurrent() const -> bool { return IsSourceCurrent() && Current && Current(); }
		const std::vector<FTopLevelAssetPath> Paths;
	private:
		std::function<bool()> Current;
	};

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

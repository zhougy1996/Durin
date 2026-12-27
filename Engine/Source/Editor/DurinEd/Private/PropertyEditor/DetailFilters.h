#pragma once

#include "PropertyEditor/DetailRowMenu.h"

namespace Durin::PropertyEditor
{
	class FPropertyHandleBase;

	struct FDetailFilterTarget
	{
		explicit FDetailFilterTarget(const FRetainedPropertyRow& Row);
		std::shared_ptr<FPropertyHandleBase> Handle;
		std::string Key;
		bool Advanced = false;
		auto IsFavorite() const -> bool;
		auto FavoriteAction(const FDetailWidgetContext& Context) const -> FDetailMenuItem;
	};

	struct FDetailFilters
	{
		bool Favorites = false;
		bool Modified = false;
		bool Advanced = false;
		bool Dirty = false;
		uint64 FavoritesRevision = 0;

		auto RestrictsRows() const -> bool { return Favorites || Modified; }
		auto NeedsRefresh() const -> bool;
		auto BeginProjection() -> void;
	};
}

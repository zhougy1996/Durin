#pragma once

#include "PropertyEditor/DetailRowMenu.h"

namespace Durin::PropertyEditor
{
	class FPropertyHandleBase;
	class FDetailBindingSet;

	struct FDetailFilterTarget
	{
		explicit FDetailFilterTarget(const FDetailPropertyBinding& Row, bool Inline);
		std::string Key;
		bool Advanced = false;
		auto MatchesModified(FDetailBindingSet& Rows, std::function<void()> OnChanged) const -> bool;
		auto GetHandle() const -> std::shared_ptr<IPropertyHandle>;
		auto IsFavorite() const -> bool;
		auto FavoriteAction(const FDetailWidgetContext& Context) const -> FDetailMenuItem;

	private:
		std::shared_ptr<FPropertyHandleBase> Handle;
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

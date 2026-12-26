#pragma once

#include "CoreMinimal.h"

#include "Panels/ContentBrowserQuery.h"

namespace Durin::ContentBrowser::Private
{
	// Navigation and query choices outlive individual captures and projections.
	// The panel controller keeps selection across replaceable presenters.
	struct FContentBrowserSession
	{
		std::string CurrentPhysicalPath;
		std::string CurrentVirtualPath;
		std::vector<std::string> NavigationHistory;
		int32 HistoryIndex = -1;
		uint64 NavigationRevision = 0;
		FContentBrowserQuerySettings Query;
	};
}

#pragma once

#include "Thumbnail/AssetThumbnailTypes.h"

namespace Durin::ContentBrowser::Private
{
	struct FContentBrowserThumbnailView : FAssetThumbnailView
	{
		bool bShowTransparencyGrid = false;
	};
} // namespace Durin::ContentBrowser::Private

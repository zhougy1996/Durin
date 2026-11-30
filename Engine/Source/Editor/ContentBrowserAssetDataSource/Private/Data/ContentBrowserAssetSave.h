#pragma once
#include "CoreMinimal.h"
#include "Data/ContentBrowserNativeItem.h"
#include "ContentBrowserOperationContext.h"

namespace Durin::ContentBrowser::AssetDataSource::Private
{
	auto CanSaveAsset(const FContentBrowserNativeItem& Item, EContentBrowserItemSaveFlags Flags,
		const FContentBrowserOperationContext& Host, std::string* Error) -> bool;
	auto SaveAssets(std::span<const FContentBrowserNativeItem> Items, EContentBrowserItemSaveFlags Flags,
		const FContentBrowserOperationContext& Host) -> bool;
}

#pragma once

#include "CoreMinimal.h"

#include "ContentBrowser/ContentBrowserContracts.h"

namespace Durin::TextureEditor
{
	auto MakeTextureCubeDetailsProvider() -> ContentBrowser::FDetailsProvider;
}

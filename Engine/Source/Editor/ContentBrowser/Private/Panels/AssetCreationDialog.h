#pragma once

#include "ContentBrowser/ContentBrowserContracts.h"

namespace Durin
{
	class MWindow;
	class MWidget;
}

namespace Durin::ContentBrowser::Private
{
	using FMountCreationWindow = std::function<bool(const std::shared_ptr<MWindow>&, const std::shared_ptr<MWidget>&)>;
	auto RegisterAssetCreationWithMount(FAssetCreationDescriptor Descriptor, std::string& OutError,
		FMountCreationWindow Mount) -> FScopedExtensionRegistration;
}

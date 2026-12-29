#pragma once

#include "CoreMinimal.h"

namespace Durin { class DContentBrowserDataSubsystem; }

namespace Durin::ContentBrowser::Private
{
	class FContentBrowserPanel;

	// Wait for asynchronous publication before checking the catalog.
	auto CheckBrowserHosts(DContentBrowserDataSubsystem* Data,
		const std::filesystem::path& Root, int Files, void (*Settle)(FContentBrowserPanel&)) -> void;
}

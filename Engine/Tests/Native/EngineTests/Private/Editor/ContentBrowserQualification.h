#pragma once

#include "CoreMinimal.h"

namespace Durin { class DContentBrowserDataSubsystem; }

namespace Durin::ContentBrowser::Private
{
	class FContentBrowserPanel;

	// Use the Stage 0 catalog and its normal asynchronous snapshot barrier.
	auto CompareBrowserHosts(std::ostream& Out, DContentBrowserDataSubsystem* Data,
		const std::filesystem::path& Root, int Files, void (*Settle)(FContentBrowserPanel&)) -> void;
}

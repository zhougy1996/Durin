#pragma once

#include "Widgets/MClippingHorizontalBox.h"

namespace Durin
{
	// A builder belongs to one command context. Menu and toolbar snapshots share
	// the same command descriptors. Releasing an extension revokes existing copies.
	class FMonaMultiBoxBuilder
	{
	public:
		using FExtension = std::shared_ptr<const FMonaMenu>;
		using FOverflowItems = std::vector<std::pair<std::weak_ptr<MWidget>, FMonaMenuEntry>>;
		MONA_API static auto MakeOverflow(FOverflowItems Items) -> MMenuAnchor::FOnGetMenuContent;
		using FMakeTool = std::function<std::shared_ptr<MWidget>(const FMonaMenuEntry&)>;
		MONA_API auto AddSection(std::string Hook, FMonaMenu Entries) -> bool;
		MONA_API auto Extend(std::string_view Hook, FMonaMenu Entries) -> FExtension;
		MONA_API auto MakeMenu(std::string_view Hook) const -> FMonaMenu;
		MONA_API auto MakeToolBar(FMakeTool MakeTool, MMenuAnchor::FCapture Capture = {}) const
			-> std::shared_ptr<MClippingHorizontalBox>;

	private:
		struct FSection
		{
			std::string Name;
			FMonaMenu Entries;
			std::vector<std::weak_ptr<const FMonaMenu>> Extensions;
		};
		std::vector<FSection> Sections;
	};
}

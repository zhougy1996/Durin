#pragma once

#include "CoreMinimal.h"
#include "Widgets/MClippingHorizontalBox.h"

namespace Durin
{
	// A builder belongs to one command context. Menu and toolbar snapshots share
	// the same command descriptors. Releasing an extension revokes existing copies.
	class FMultiBoxBuilder
	{
	public:
		using FExtension = std::shared_ptr<const FMenuEntries>;
		using FOverflowItems = std::vector<std::pair<std::weak_ptr<MWidget>, FMenuEntryBlock>>;
		MONA_API static auto MakeOverflow(FOverflowItems Items) -> SMenuAnchor::FOnGetEntries;
		using FMakeTool = std::function<std::shared_ptr<MWidget>(const FMenuEntryBlock&)>;
		MONA_API auto AddSection(std::string Hook, FMenuEntries Entries) -> bool;
		MONA_API auto Extend(std::string_view Hook, FMenuEntries Entries) -> FExtension;
		MONA_API auto MakeMenu(std::string_view Hook) const -> FMenuEntries;
		MONA_API auto MakeToolBar(FMakeTool MakeTool, SMenuAnchor::FCapture Capture = {}) const
			-> std::shared_ptr<MClippingHorizontalBox>;

	private:
		struct FSection
		{
			std::string Name;
			FMenuEntries Entries;
			std::vector<std::weak_ptr<const FMenuEntries>> Extensions;
		};
		std::vector<FSection> Sections;
	};

	class FExtender
	{
	public:
		auto AddMenuExtension(FName Hook, FNewMenuDelegate Populate) -> void
		{
			Entries.emplace_back(Hook, std::move(Populate));
		}
		auto Apply(FName Hook, FMenuBuilder& Menu) const -> void
		{
			for (auto& [Name, Populate] : Entries)
				if (Name == Hook && Populate) Populate(Menu);
		}
	private:
		std::vector<std::pair<FName, FNewMenuDelegate>> Entries;
	};

	class FMenuBuilder
	{
	public:
		explicit FMenuBuilder(bool CloseAfterSelection, std::shared_ptr<const FUICommandList> Commands,
			std::shared_ptr<FExtender> Extender = {}, bool CloseSelfOnly = false)
			: List(std::move(Commands)), Extensions(std::move(Extender)), bClose(CloseAfterSelection), bSelfOnly(CloseSelfOnly) {}

		MONA_API auto BeginSection(FName Hook, TAttribute<std::string> Heading = {}) -> void;
		MONA_API auto EndSection() -> void;
		MONA_API auto AddMenuSeparator(FName Hook = {}) -> void;
		MONA_API auto AddMenuEntry(const std::shared_ptr<const FUICommandInfo>& Command, FName Hook = {},
			TAttribute<std::string> Label = {}, TAttribute<std::string> ToolTip = {}, FMonaBrush Icon = {}) -> void;
		MONA_API auto AddMenuEntry(TAttribute<std::string> Label, TAttribute<std::string> ToolTip, FMonaBrush Icon,
			const FUIAction& Action, FName Hook = {}, EUserInterfaceActionType Type = EUserInterfaceActionType::Button,
			FName Tutorial = {}, TAttribute<std::string> Shortcut = {}) -> void;
		MONA_API auto AddSubMenu(TAttribute<std::string> Label, TAttribute<std::string> ToolTip, FNewMenuDelegate Populate,
			bool OpenOnClick = false, FMonaBrush Icon = {}, bool CloseAfterSelection = true) -> void;
		MONA_API auto AddMenuEntry(FMenuEntryBlock Entry) -> void;
		MONA_API auto MakeWidget() const -> std::shared_ptr<MWidget>;
		using FOnSearch = std::function<void(FMenuBuilder&, std::string_view)>;
		auto AddSearchWidget(std::string Title, FOnSearch Search = {}, std::string Empty = "No matches") -> void
		{
			SearchTitle = std::move(Title);
			OnSearch = std::move(Search);
			EmptyMessage = std::move(Empty);
		}
		auto GetEntries() const -> const FMenuEntries& { return Entries; }

	private:
		std::shared_ptr<const FUICommandList> List;
		std::shared_ptr<FExtender> Extensions;
		bool bClose, bSelfOnly;
		std::string SearchTitle, EmptyMessage;
		FOnSearch OnSearch;
		FMenuEntries Entries;
	};

	class FMenuBarBuilder
	{
	public:
		explicit FMenuBarBuilder(std::shared_ptr<const FUICommandList> Commands,
			std::shared_ptr<FExtender> Extender = {}) : List(std::move(Commands)), Extensions(std::move(Extender)) {}
		auto SetCapture(SMenuAnchor::FCapture InCapture) -> void { Capture = std::move(InCapture); }
		MONA_API auto AddPullDownMenu(TAttribute<std::string> Label, TAttribute<std::string> ToolTip,
			FNewMenuDelegate Populate, FName Hook = {}, FName Tutorial = {}) -> void;
		MONA_API auto MakeWidget() const -> std::shared_ptr<MWidget>;

	private:
		std::shared_ptr<const FUICommandList> List;
		std::shared_ptr<FExtender> Extensions;
		FMenuEntries Headings;
		SMenuAnchor::FCapture Capture;
	};
}

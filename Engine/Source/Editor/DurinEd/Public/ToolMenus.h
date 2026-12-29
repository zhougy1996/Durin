#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"

namespace Durin
{
	class UToolMenu;
	enum class EMultiBoxType { Menu, MenuBar };

	struct FToolMenuContext
	{
		std::shared_ptr<const FUICommandList> CommandList;
		std::function<void(UToolMenu&)> Populate;
		FUICommandList::FGuard IsCurrent;
	};

	struct FToolMenuEntry
	{
		FName Name;
		FMenuEntryBlock Block;
	};

	struct FToolMenuSection
	{
		FName Name;
		TAttribute<std::string> Label;
		std::vector<FToolMenuEntry> Blocks;

		DURINED_API auto AddMenuEntry(FName Name, FMenuEntryBlock Block) -> FToolMenuEntry&;
		DURINED_API auto AddMenuEntry(const std::shared_ptr<const FUICommandInfo>& Command,
			TAttribute<std::string> LabelOverride = {}, TAttribute<std::string> ToolTipOverride = {},
			FMonaBrush IconOverride = {}) -> FToolMenuEntry&;
		DURINED_API auto AddMenuEntry(FName Name, TAttribute<std::string> Label, TAttribute<std::string> ToolTip,
			FMonaBrush Icon, const FUIAction& Action, EUserInterfaceActionType Type = EUserInterfaceActionType::Button) -> FToolMenuEntry&;
	};

	class UToolMenu
	{
	public:
		DURINED_API auto AddSection(FName SectionName, TAttribute<std::string> Label = {}) -> FToolMenuSection&;
		DURINED_API auto FindOrAddSection(FName SectionName) -> FToolMenuSection&;

	private:
		friend class UToolMenus;
		FName Parent;
		std::deque<FToolMenuSection> Sections;
	};

	// Only durable definitions live here. Populate a copy for each invocation.
	class UToolMenus
	{
	public:
		DURINED_API static auto Get() -> UToolMenus*;
		DURINED_API auto RegisterMenu(FName Name, FName Parent = {}, EMultiBoxType Type = EMultiBoxType::Menu,
			bool WarnIfAlreadyRegistered = true) -> UToolMenu*;
		DURINED_API auto ExtendMenu(FName Name) -> UToolMenu*;
		DURINED_API auto GenerateWidget(FName Name, const FToolMenuContext& Context) const -> std::shared_ptr<MWidget>;
		auto UnregisterMenu(FName Name) -> void { Definitions.erase(Name); }

	private:
		std::unordered_map<FName, std::shared_ptr<UToolMenu>> Definitions;
	};
}

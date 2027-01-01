#include "ToolMenus.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	auto FToolMenuSection::AddMenuEntry(FName Key, FMenuEntryBlock Block) -> FToolMenuEntry&
	{
		if (!Key.IsNone())
		{
			auto Existing = std::ranges::find(Blocks, Key, &FToolMenuEntry::Name);
			if (Existing != Blocks.end())
			{
				Existing->Block = std::move(Block);
				return *Existing;
			}
		}
		return Blocks.emplace_back(Key, std::move(Block));
	}

	auto FToolMenuSection::AddMenuEntry(const std::shared_ptr<const FUICommandInfo>& Command,
		TAttribute<std::string> Text, TAttribute<std::string> Hint, FMonaBrush Icon) -> FToolMenuEntry&
	{
		auto Block = FMenuEntryBlock::FromCommand({}, Command);
		Block.Label = std::move(Text);
		Block.ToolTip = std::move(Hint);
		Block.Icon = std::move(Icon);
		return AddMenuEntry(Command ? FName(Command->Name) : FName{}, std::move(Block));
	}

	auto FToolMenuSection::AddMenuEntry(FName Key, TAttribute<std::string> Text, TAttribute<std::string> Hint,
		FMonaBrush Icon, const FUIAction& Action, EUserInterfaceActionType Type) -> FToolMenuEntry&
	{
		return AddMenuEntry(Key, {.Label = std::move(Text), .Action = Action, .ToolTip = std::move(Hint),
			.Icon = std::move(Icon), .bCloseAfterSelection = Type != EUserInterfaceActionType::Check});
	}

	auto UToolMenu::FindOrAddSection(FName Name) -> FToolMenuSection&
	{
		auto It = std::ranges::find(Sections, Name, &FToolMenuSection::Name);
		return It == Sections.end() ? Sections.emplace_back(Name) : *It;
	}

	auto UToolMenu::AddSection(FName Name, TAttribute<std::string> Label) -> FToolMenuSection&
	{
		auto& Section = FindOrAddSection(Name);
		Section.Label = std::move(Label);
		return Section;
	}

	auto UToolMenus::Get() -> UToolMenus*
	{
		static UToolMenus Menus;
		return &Menus;
	}

	auto UToolMenus::RegisterMenu(FName Name, FName Parent, EMultiBoxType Type, bool WarnIfAlreadyRegistered) -> UToolMenu*
	{
		if (Name.IsNone() || Type != EMultiBoxType::Menu || Name == Parent) return nullptr;
		auto& Definition = Definitions[Name];
		if (Definition)
		{
			if (WarnIfAlreadyRegistered) DURIN_WARN("Menu {} already registered", Name.ToString());
			return Definition.get();
		}
		Definition = std::make_shared<UToolMenu>();
		Definition->Parent = Parent;
		return Definition.get();
	}

	auto UToolMenus::ExtendMenu(FName Name) -> UToolMenu*
	{
		return RegisterMenu(Name, {}, EMultiBoxType::Menu, false);
	}

	auto UToolMenus::GenerateWidget(FName Name, const FToolMenuContext& Context) const -> std::shared_ptr<MWidget>
	{
		std::vector<std::weak_ptr<UToolMenu>> Chain;
		UToolMenu Open;
		for (FName Key = Name; !Key.IsNone();)
		{
			auto It = Definitions.find(Key);
			if (It == Definitions.end() || Chain.size() >= Definitions.size()) return {};
			Chain.emplace_back(It->second);
			Key = It->second->Parent;
		}
		for (const auto& Weak : Chain | std::views::reverse)
			for (const auto& Section : Weak.lock()->Sections)
			{
				auto& Target = Open.AddSection(Section.Name, Section.Label);
				for (const auto& Entry : Section.Blocks) Target.AddMenuEntry(Entry.Name, Entry.Block);
			}
		if (Chain.empty() || (Context.IsCurrent && !Context.IsCurrent())) return {};
		if (Context.Populate) Context.Populate(Open);
		FMenuBuilder Builder(true, Context.CommandList);
		for (auto& Section : Open.Sections)
		{
			Builder.BeginSection(Section.Name, Section.Label);
			for (auto& Entry : Section.Blocks)
			{
				auto& Block = Entry.Block;
				if (Block.Command && Block.CommandList.expired()) Block.CommandList = Context.CommandList;
				Block.IsRegistered = [Chain, Current = Context.IsCurrent, Registered = std::move(Block.IsRegistered)] {
					return std::ranges::none_of(Chain, [](const auto& Menu) { return Menu.expired(); })
						&& (!Registered || Registered()) && (!Current || Current());
				};
				Builder.AddMenuEntry(std::move(Block));
			}
			Builder.EndSection();
		}
		return Builder.MakeWidget();
	}
}
